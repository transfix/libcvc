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

// coef_train.cpp — see coef_train.h. Self-supervised CoefMLP training with
// hand-written reverse-mode adjoints (no libtorch). The differentiable rollout
// primitives live in detail/diff_rollout.h (shared verbatim with the CUDA
// trainer); this TU wraps them in the per-agent window loss+gradient, the Adam
// loop, the scene source and the .cvcnav bake. The rollout integrator (point-mass
// surrogate vs full bicycle) is selected by train_config::rollout; everything
// else is identical. Built without -ffast-math so the float32 forward tracks the
// deployment math; the backward is validated by a finite-difference gradcheck.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cvc/nav/coef_train.h>
#include <cvc/nav/coef_train_worlds.h>
#include <cvc/nav/detail/diff_rollout.h>
#include <cvc/nav/detail/dyn_bike.h>
#include <cvc/nav/detail/seeded_draw.h>
#include <cvc/nav/grid_nav.h>
#include <cvc/nav/world_grid.h>
#include <fstream>
#include <limits>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace cvc {
namespace nav {

namespace {
// A dynamic-rollout state from the trainer's (o, aux) and its four further components.
diff::dyn_state<float> dyn_state_of(float ox, float oy, float psi, float vx, const float *ext) {
  diff::dyn_state<float> s;
  s.x = ox;
  s.y = oy;
  s.psi = psi;
  s.vx = vx;
  s.vy = ext[0];
  s.r = ext[1];
  s.delta = ext[2];
  s.a = ext[3];
  return s;
}

// rollout == dynamic needs a vehicle whose wheelbase is the controller's.
void validate_dynamic(const train_config &c) {
  const diff::dyn_bike_params &p = c.dyn;
  const float wb = p.lf + p.lr;
  if (!(p.m > 0.0f && p.Iz > 0.0f && p.g > 0.0f && p.mu > 0.0f && p.lf > 0.0f && p.lr > 0.0f) ||
      !(std::fabs(wb - c.veh_L) <= 1e-3f * c.veh_L))
    throw std::invalid_argument(
        "cvc::nav::coef_trainer: rollout_kind::dynamic needs train_config::dyn, a vehicle whose "
        "wheelbase lf + lr is veh_L (" +
        std::to_string(c.veh_L) + "; got " + std::to_string(wb) +
        "): cvc::physics::nav_plant::dyn_bike_params_at(desc, veh_L)");
}

// rollout == jolt needs the simulation and a model whose wheelbase is the controller's.
void validate_jolt(const train_config &c) {
  if (!c.plant)
    throw std::invalid_argument("cvc::nav::coef_trainer: rollout_kind::jolt needs "
                                "train_config::plant, the vehicle simulation "
                                "(cvc::physics::jolt_rollout)");
  const diff::dyn4_params &p = c.dyn4;
  const float wb = p.lf + p.lr;
  if (!(p.m > 0.0f && p.Iz > 0.0f && p.Ix > 0.0f && p.Iy > 0.0f && p.g > 0.0f && p.lf > 0.0f &&
        p.lr > 0.0f) ||
      !(std::fabs(wb - c.veh_L) <= 1e-3f * c.veh_L) || !(c.ground_mu > 0.0f))
    throw std::invalid_argument(
        "cvc::nav::coef_trainer: rollout_kind::jolt needs train_config::dyn4, a vehicle whose "
        "wheelbase lf + lr is veh_L (" +
        std::to_string(c.veh_L) + "; got " + std::to_string(wb) +
        "), and ground_mu > 0: cvc::physics::nav_plant::dyn4_params_at(desc, veh_L)");
}

// A collision body (coll_offsets) needs the Jolt rollout and a disc radius.
void validate_body(const train_config &c) {
  if (c.coll_offsets.empty())
    return;
  if (c.rollout != rollout_kind::jolt)
    throw std::invalid_argument("cvc::nav::coef_trainer: coll_offsets needs rollout_kind::jolt");
  if (!(std::isfinite(c.coll_rr) && c.coll_rr > 0.0f) ||
      !std::all_of(c.coll_offsets.begin(), c.coll_offsets.end(),
                   [](float o) { return std::isfinite(o); }))
    throw std::invalid_argument(
        "cvc::nav::coef_trainer: coll_offsets needs coll_rr > 0 and finite offsets");
}

// One point-mass step with train_config::point_mass's integrator, and its backward.
void surr_step_with(point_mass_integrator pm, const diff::field &F, float ox, float oy, float vx,
                    float vy, float gx, float gy, float al, float be, float ga, float rr,
                    float d_hat, float vmax, float hdt, float &ox1, float &oy1, float &vx1,
                    float &vy1) {
  if (pm == point_mass_integrator::explicit_euler)
    diff::surr_step_explicit(F, ox, oy, vx, vy, gx, gy, al, be, ga, rr, d_hat, vmax, hdt, ox1, oy1,
                             vx1, vy1);
  else
    diff::surr_step(F, ox, oy, vx, vy, gx, gy, al, be, ga, rr, d_hat, vmax, hdt, ox1, oy1, vx1,
                    vy1);
}

void surr_step_bwd_with(point_mass_integrator pm, const diff::field &F, float ox, float oy,
                        float vx, float vy, float gx, float gy, float al, float be, float ga,
                        float rr, float d_hat, float vmax, float hdt, float go1x, float go1y,
                        float gv1x, float gv1y, float &gox, float &goy, float &gvx, float &gvy,
                        float &gal, float &gbe, float &gga) {
  if (pm == point_mass_integrator::explicit_euler)
    diff::surr_step_explicit_bwd(F, ox, oy, vx, vy, gx, gy, al, be, ga, rr, d_hat, vmax, hdt, go1x,
                                 go1y, gv1x, gv1y, gox, goy, gvx, gvy, gal, gbe, gga);
  else
    diff::surr_step_bwd(F, ox, oy, vx, vy, gx, gy, al, be, ga, rr, d_hat, vmax, hdt, go1x, go1y,
                        gv1x, gv1y, gox, goy, gvx, gvy, gal, gbe, gga);
}

// w_progress != 0 needs the Jolt rollout and a speed to keep.
void validate_progress(const train_config &c) {
  if (c.w_progress == 0.0f)
    return;
  if (c.rollout != rollout_kind::jolt)
    throw std::invalid_argument("cvc::nav::coef_trainer: w_progress needs rollout_kind::jolt");
  if (!(std::isfinite(c.w_progress) && c.w_progress > 0.0f && std::isfinite(c.progress_speed) &&
        c.progress_speed > 0.0f && std::isfinite(c.progress_tol) && c.progress_tol >= 0.0f &&
        std::isfinite(c.progress_decel) && c.progress_decel >= 0.0f))
    throw std::invalid_argument("cvc::nav::coef_trainer: w_progress needs w_progress > 0, "
                                "progress_speed > 0, progress_tol >= 0 and progress_decel >= 0");
}

// w_energy > 0 needs the dynamic rollout and a power model of the same vehicle, or the Jolt
// rollout and its model's price.
void validate_energy(const train_config &c) {
  if (!(std::isfinite(c.energy_ref) && c.energy_ref >= 0.0f))
    throw std::invalid_argument("cvc::nav::coef_trainer: energy_ref must be finite and >= 0");
  if (c.w_energy == 0.0f)
    return;
  if (c.rollout == rollout_kind::jolt) {
    if (!(c.dyn4_price.drive >= 0.0f && c.dyn4_price.idle >= 0.0f &&
          c.dyn4_price.drive + c.dyn4_price.idle > 0.0f))
      throw std::invalid_argument("cvc::nav::coef_trainer: w_energy on rollout_kind::jolt needs "
                                  "train_config::dyn4_price, >= 0 and not zero: "
                                  "cvc::nav::calibrate_dyn4(...).price");
    return;
  }
  if (c.rollout != rollout_kind::dynamic)
    throw std::invalid_argument(
        "cvc::nav::coef_trainer: w_energy needs rollout_kind::dynamic or jolt");
  if (!c.power.on() || !(std::fabs(c.power.m - c.dyn.m) <= 1e-4f * c.dyn.m))
    throw std::invalid_argument(
        "cvc::nav::coef_trainer: w_energy needs train_config::power, a power model of dyn's "
        "vehicle (its mass " +
        std::to_string(c.dyn.m) + "; got " + std::to_string(c.power.m) +
        "): cvc::nav::dyn_power_params_of(cvc::physics::fit_power(...).si, mass, frame)");
}

// The network as the window loss reads it: flat params, layer offsets, width, the basin's biases.
struct net_view {
  const float *p;
  const int *off_w, *off_b;
  int h;
  const float *off_bias;
};

// One step's policy activations (the forward's cache for the backward): coef_feats at o_t and
// the goal, the MLP's layers, and the coefficients.
struct policy_step {
  diff::sample cf; // coef_feats sample at o_t
  float dx, dy, gd, inv, gdx, gdy;
  float feat[5];
  std::vector<float> z0, a0, z1, a1;
  float raw[3], coef[3];
  void size_for(int h) {
    z0.resize(h);
    a0.resize(h);
    z1.resize(h);
    a1.resize(h);
  }
};

void policy_forward(const diff::field &F, const net_view &net, float ox, float oy, float gx,
                    float gy, policy_step &S) {
  const int h = net.h;
  const float *p = net.p;
  S.cf = diff::sample_fwd(F, ox, oy);
  S.dx = gx - ox;
  S.dy = gy - oy;
  S.gd = std::sqrt(S.dx * S.dx + S.dy * S.dy);
  S.inv = 1.0f / (S.gd + 1e-6f);
  S.gdx = S.dx * S.inv;
  S.gdy = S.dy * S.inv;
  S.feat[0] = S.cf.phi;
  S.feat[1] = S.gd;
  S.feat[2] = S.gdx;
  S.feat[3] = S.gdy;
  S.feat[4] = S.gdx * S.cf.nx + S.gdy * S.cf.ny;
  for (int o = 0; o < h; ++o) {
    float acc = p[net.off_b[0] + o];
    const float *w = &p[net.off_w[0] + static_cast<std::size_t>(o) * 5];
    for (int i = 0; i < 5; ++i)
      acc += w[i] * S.feat[i];
    S.z0[o] = acc;
    S.a0[o] = diff::siluf_(acc);
  }
  for (int o = 0; o < h; ++o) {
    float acc = p[net.off_b[1] + o];
    const float *w = &p[net.off_w[1] + static_cast<std::size_t>(o) * h];
    for (int i = 0; i < h; ++i)
      acc += w[i] * S.a0[i];
    S.z1[o] = acc;
    S.a1[o] = diff::siluf_(acc);
  }
  for (int o = 0; o < 3; ++o) {
    float acc = p[net.off_b[2] + o];
    const float *w = &p[net.off_w[2] + static_cast<std::size_t>(o) * h];
    for (int i = 0; i < h; ++i)
      acc += w[i] * S.a1[i];
    S.raw[o] = acc;
    S.coef[o] = diff::softplusf_(acc + net.off_bias[o]);
  }
}

// The policy's backward from d(loss)/d(alpha, beta, gamma) at one step: into the params'
// gradient gacc, and through coef_feats onto o_t, added to (god_x, god_y). e_prog_t is the priced
// energy term's gradient on |o_t - goal|.
void policy_backward(const net_view &net, const policy_step &S, float g_al, float g_be, float g_ga,
                     float e_prog_t, float *gacc, float &god_x, float &god_y) {
  const int h = net.h;
  const float *p = net.p;
  // MLP backward: (g_al,g_be,g_ga) -> gacc + grad feat
  float graw[3];
  graw[0] = g_al * diff::sigmoidf_(S.raw[0] + net.off_bias[0]);
  graw[1] = g_be * diff::sigmoidf_(S.raw[1] + net.off_bias[1]);
  graw[2] = g_ga * diff::sigmoidf_(S.raw[2] + net.off_bias[2]);
  std::vector<float> ga1(h, 0.0f);
  for (int o = 0; o < 3; ++o) {
    const std::size_t wb = net.off_w[2] + static_cast<std::size_t>(o) * h;
    for (int i = 0; i < h; ++i) {
      gacc[wb + i] += graw[o] * S.a1[i];
      ga1[i] += graw[o] * p[wb + i];
    }
    gacc[net.off_b[2] + o] += graw[o];
  }
  std::vector<float> gz1(h);
  for (int i = 0; i < h; ++i)
    gz1[i] = ga1[i] * diff::silu_grad_(S.z1[i]);
  std::vector<float> ga0(h, 0.0f);
  for (int o = 0; o < h; ++o) {
    const std::size_t wb = net.off_w[1] + static_cast<std::size_t>(o) * h;
    const float g = gz1[o];
    for (int i = 0; i < h; ++i) {
      gacc[wb + i] += g * S.a0[i];
      ga0[i] += g * p[wb + i];
    }
    gacc[net.off_b[1] + o] += g;
  }
  float gfeat[5] = {0, 0, 0, 0, 0};
  for (int o = 0; o < h; ++o) {
    const std::size_t wb = net.off_w[0] + static_cast<std::size_t>(o) * 5;
    const float g = ga0[o] * diff::silu_grad_(S.z0[o]);
    for (int i = 0; i < 5; ++i) {
      gacc[wb + i] += g * S.feat[i];
      gfeat[i] += g * p[wb + i];
    }
    gacc[net.off_b[0] + o] += g;
  }

  // coef_feats backward: gfeat -> grad on o_t (added to the rollout's)
  const float gphi_cf = gfeat[0];
  const float ggd = gfeat[1];
  const float ggdx = gfeat[2] + gfeat[4] * S.cf.nx;
  const float ggdy = gfeat[3] + gfeat[4] * S.cf.ny;
  const float gcfnx = gfeat[4] * S.gdx, gcfny = gfeat[4] * S.gdy;
  const float gd_safe = S.gd > 1e-9f ? S.gd : 1e-9f;
  const float inv2 = S.inv * S.inv;
  // |o_t - goal| = gd feeds the policy (ggd) and the priced energy term's progress.
  float g_dx = (ggd + e_prog_t) * S.dx / gd_safe;
  float g_dy = (ggd + e_prog_t) * S.dy / gd_safe;
  g_dx += ggdx * (S.inv - S.dx * S.dx * inv2 / gd_safe);
  g_dy += ggdx * (-S.dx * S.dy * inv2 / gd_safe);
  g_dy += ggdy * (S.inv - S.dy * S.dy * inv2 / gd_safe);
  g_dx += ggdy * (-S.dx * S.dy * inv2 / gd_safe);
  god_x += -g_dx;
  god_y += -g_dy;
  float cdox, cdoy;
  diff::sample_bwd(S.cf, gphi_cf, gcfnx, gcfny, cdox, cdoy);
  god_x += cdox;
  god_y += cdoy;
}

diff::field to_diff_field(const field_stack &fs) {
  diff::field F;
  F.data = fs.data;
  F.H = fs.H;
  F.W = fs.W;
  F.S = static_cast<float>(fs.S);
  F.cx = static_cast<float>(fs.cx);
  F.cy = static_cast<float>(fs.cy);
  F.mnx = static_cast<float>(fs.mnx);
  F.mny = static_cast<float>(fs.mny);
  F.mxx = static_cast<float>(fs.mxx);
  F.mxy = static_cast<float>(fs.mxy);
  return F;
}

// One window on train_config::plant (rollout == jolt; coef_trainer::loss_and_grad's contract).
// The forward steps every agent together, since the simulation does; the backward is the dynamic
// rollout's, agent by agent, with dyn4_bike_step_bwd at the states the simulation reached.
double plant_window(const training_scene &scene, const train_config &cfg, const net_view &net,
                    const float *goal, int n, int window, std::vector<float> *grad, float *o_out,
                    float *v_out, float *potential, long *dropped) {
  validate_jolt(cfg);
  validate_energy(cfg);
  validate_progress(cfg);
  validate_body(cfg);
  rollout_plant &plant = *cfg.plant;
  if (plant.size() != n)
    throw std::invalid_argument("cvc::nav::coef_trainer: train_config::plant holds " +
                                std::to_string(plant.size()) + " vehicles, the batch " +
                                std::to_string(n) + " (reset it to the batch)");
  const diff::field F = to_diff_field(scene.field());
  const diff::bike_veh bv = bike_veh_of(scene, cfg);
  const diff::flat_ground ground{cfg.ground_mu};
  const float rr = scene.rr, d_hat = scene.d_hat, hdt = scene.dt;
  // The energy term: the simulation's energy for the value, the model's price for the gradient.
  const bool energy = cfg.w_energy != 0.0f;
  const bool priced = energy && cfg.energy_ref > 0.0f;
  const float e_ref = cfg.energy_ref;
  float e_scale = 0.0f, x_width = 0.0f;
  if (energy) {
    const float full = dyn4_full_power(cfg.dyn4_price, cfg.dyn4, bv);
    e_scale = cfg.w_energy / (static_cast<float>(window) * hdt * full);
    x_width = 1e-2f * full * hdt; // the hinge's: 1% of a full-power step
  }
  const double inv_n = 1.0 / n;
  const float coll_w = cfg.w_coll / static_cast<float>(window);
  const float region_n = static_cast<float>(0.5 * (scene.max_x - scene.min_x) * scene.scale);
  const float d_safe = cfg.d_safe > 0.0f ? cfg.d_safe : d_hat;
  const float inv_d_safe = 1.0f / d_safe;
  const auto at = [n](int t, int ag) { return static_cast<std::size_t>(t) * n + ag; };
  // The collision penalty's discs (train_config::coll_offsets): their offsets along the heading
  // from the rear axle and their radius; by default one disc of the scene's rr on the axle.
  const std::vector<float> axle_only{0.0f};
  const std::vector<float> &disc_off = cfg.coll_offsets.empty() ? axle_only : cfg.coll_offsets;
  const float disc_r = cfg.coll_offsets.empty() ? rr : cfg.coll_rr;
  // The time pressure (train_config::w_progress): a step's shortfall from the progress
  // progress_speed makes, as a fraction of it. p* is the least of a step's worth, the distance
  // left to progress_tol and (progress_decel) a step at the stopping speed v_stop; `dp` is its
  // derivative in |o_t - goal| for the backward (0, 1, or hdt v_stop'). With progress_decel, a
  // step also pays for its speed over v_stop at its end, as a fraction of progress_speed.
  const bool progress = cfg.w_progress != 0.0f;
  const bool stopping = progress && cfg.progress_decel > 0.0f;
  const float p_step = cfg.progress_speed * hdt;
  const float prog_w = progress ? cfg.w_progress / (static_cast<float>(window) * p_step) : 0.0f;
  const float speed_w =
      stopping ? cfg.w_progress / (static_cast<float>(window) * cfg.progress_speed) : 0.0f;
  // v_stop(d) and its derivative (held finite as it goes to 0 at the tolerance).
  const auto v_stop = [&](float d, float &dv) {
    const float room = std::max(0.0f, d - cfg.progress_tol);
    const float v = std::sqrt(2.0f * cfg.progress_decel * room);
    dv = room > 0.0f ? cfg.progress_decel / std::max(v, 1e-3f * cfg.progress_speed) : 0.0f;
    return v;
  };
  struct shortfall {
    float value;
    float dp;
  };
  const auto progress_shortfall = [&](const diff::dyn4_state<float> &s0,
                                      const diff::dyn4_state<float> &s1, float gx, float gy) {
    const float d0 = std::hypot(s0.x - gx, s0.y - gy), d1 = std::hypot(s1.x - gx, s1.y - gy);
    float want = p_step, dp = 0.0f;
    const float left = std::max(0.0f, d0 - cfg.progress_tol);
    if (left < want) {
      want = left;
      dp = 1.0f;
    }
    if (stopping) {
      float dv;
      const float stop_step = v_stop(d0, dv) * hdt;
      if (stop_step < want) {
        want = stop_step;
        dp = dv * hdt;
      }
    }
    return shortfall{want - (d0 - d1), dp};
  };
  // Speed over v_stop at a step's end, and its derivative in |o - goal| (dv, through v_stop).
  const auto overspeed = [&](const diff::dyn4_state<float> &s1, float gx, float gy, float &dv) {
    return std::fabs(s1.vx) - v_stop(std::hypot(s1.x - gx, s1.y - gy), dv);
  };

  std::vector<policy_step> st(static_cast<std::size_t>(n) * window);
  for (policy_step &S : st)
    S.size_for(net.h);
  std::vector<diff::dyn4_state<float>> tape(static_cast<std::size_t>(window + 1) * n);
  std::vector<float> drawn(static_cast<std::size_t>(n) * window, 0.0f);
  std::vector<float> dcmd(n), acmd(n);
  for (int ag = 0; ag < n; ++ag)
    tape[at(0, ag)] = plant.state(ag);

  // ── forward window: the simulation ──
  double total_loss = 0.0;
  for (int t = 0; t < window; ++t) {
    for (int ag = 0; ag < n; ++ag) {
      const diff::dyn4_state<float> &s = tape[at(t, ag)];
      const float gx = goal[2 * ag], gy = goal[2 * ag + 1];
      policy_step &S = st[static_cast<std::size_t>(ag) * window + t];
      policy_forward(F, net, s.x, s.y, gx, gy, S);
      const float al = S.coef[0], be = S.coef[1], ga = S.coef[2];
      if (potential)
        potential[static_cast<std::size_t>(ag) * window + t] =
            diff::surr_potential(F, s.x, s.y, gx, gy, al, be, rr, d_hat).total();
      diff::bike_control(F, s.x, s.y, s.psi, s.vx, gx, gy, al, be, ga, bv, dcmd[ag], acmd[ag]);
      if (!std::isfinite(dcmd[ag]) || !std::isfinite(acmd[ag]))
        throw std::runtime_error(
            "cvc::nav::coef_trainer: rollout_kind::jolt: agent " + std::to_string(ag) + " step " +
            std::to_string(t) + ": the controller's command is not finite (coefficients " +
            std::to_string(al) + ", " + std::to_string(be) + ", " + std::to_string(ga) +
            "; state x " + std::to_string(s.x) + " y " + std::to_string(s.y) + " psi " +
            std::to_string(s.psi) + " vx " + std::to_string(s.vx) + ")");
    }
    plant.step(dcmd.data(), acmd.data());
    for (int ag = 0; ag < n; ++ag) {
      const diff::dyn4_state<float> s1 = plant.state(ag);
      tape[at(t + 1, ag)] = s1;
      const float ch = std::cos(s1.psi), sh = std::sin(s1.psi);
      for (const float off : disc_off) {
        const diff::sample cs = diff::sample_fwd(F, s1.x + off * ch, s1.y + off * sh);
        const float pen = d_safe - (cs.phi - disc_r);
        if (pen > 0.0f)
          total_loss += static_cast<double>(coll_w) * pen * inv_d_safe * inv_n;
      }
      if (progress) {
        const shortfall sf =
            progress_shortfall(tape[at(t, ag)], s1, goal[2 * ag], goal[2 * ag + 1]);
        if (sf.value > 0.0f)
          total_loss += static_cast<double>(prog_w) * sf.value * inv_n;
        if (stopping) {
          float dv;
          const float over = overspeed(s1, goal[2 * ag], goal[2 * ag + 1], dv);
          if (over > 0.0f)
            total_loss += static_cast<double>(speed_w) * over * inv_n;
        }
      }
      if (energy) {
        const float E = static_cast<float>(plant.lines(ag).drawn);
        drawn[static_cast<std::size_t>(ag) * window + t] = E;
        if (priced) {
          const float gx = goal[2 * ag], gy = goal[2 * ag + 1];
          const float prog =
              st[static_cast<std::size_t>(ag) * window + t].gd - std::hypot(s1.x - gx, s1.y - gy);
          float dh;
          total_loss += static_cast<double>(e_scale) *
                        diff::power_softplus(E - e_ref * prog, x_width, dh) * inv_n;
        } else
          total_loss += static_cast<double>(e_scale) * E * inv_n;
      }
    }
  }
  for (int ag = 0; ag < n; ++ag) {
    const diff::dyn4_state<float> &s = tape[at(window, ag)];
    const float fdx = s.x - goal[2 * ag], fdy = s.y - goal[2 * ag + 1];
    total_loss += static_cast<double>(std::sqrt(fdx * fdx + fdy * fdy) / region_n) * inv_n;
    if (o_out) {
      o_out[2 * ag] = s.x;
      o_out[2 * ag + 1] = s.y;
    }
    if (v_out) {
      v_out[2 * ag] = s.psi;
      v_out[2 * ag + 1] = s.vx;
    }
  }
  if (!grad)
    return total_loss;

  // ── backward window: the model at the simulation's states ──
  // Each agent's gradient is summed on its own and left out when it is not finite: the model's
  // reverse at a state far outside its domain (a vehicle the simulation rolled over) can be, and
  // one such agent would otherwise turn every parameter into NaN.
  grad->assign(static_cast<std::size_t>(net.off_b[2] + 3), 0.0f);
  std::vector<float> gacc(grad->size(), 0.0f), gagent(grad->size());
  for (int ag = 0; ag < n; ++ag) {
    std::fill(gagent.begin(), gagent.end(), 0.0f);
    const float gx = goal[2 * ag], gy = goal[2 * ag + 1];
    diff::dyn4_state<float> g1; // d(loss)/d(state) at the step's end
    for (int k = 0; k < diff::dyn4_state<float>::size; ++k)
      g1[k] = 0.0f;
    {
      const diff::dyn4_state<float> &s = tape[at(window, ag)];
      const float fdx = s.x - gx, fdy = s.y - gy;
      const float Lgoal = std::sqrt(fdx * fdx + fdy * fdy);
      if (Lgoal > 1e-9f) {
        g1.x = static_cast<float>(inv_n) * fdx / (Lgoal * region_n);
        g1.y = static_cast<float>(inv_n) * fdy / (Lgoal * region_n);
      }
    }
    for (int t = window - 1; t >= 0; --t) {
      const policy_step &S = st[static_cast<std::size_t>(ag) * window + t];
      const diff::dyn4_state<float> &s0 = tape[at(t, ag)], &s1 = tape[at(t + 1, ag)];
      const float al = S.coef[0], be = S.coef[1], ga = S.coef[2];
      float e_prog_t = 0.0f;
      // Each disc's centre is the axle plus off along the heading, so its gradient reaches psi too.
      const float ch = std::cos(s1.psi), sh = std::sin(s1.psi);
      for (const float off : disc_off) {
        const diff::sample cs = diff::sample_fwd(F, s1.x + off * ch, s1.y + off * sh);
        if (d_safe - (cs.phi - disc_r) > 0.0f) {
          float dox, doy;
          diff::sample_bwd(cs, -static_cast<float>(coll_w) * inv_d_safe * static_cast<float>(inv_n),
                           0.0f, 0.0f, dox, doy);
          g1.x += dox;
          g1.y += doy;
          if (off != 0.0f)
            g1.psi += off * (ch * doy - sh * dox);
        }
      }
      // The shortfall rises with |o_{t+1} - goal| and moves with |o_t - goal| as p* does, less 1:
      // that part goes on o_t's gradient below. The overspeed rises with |vx_{t+1}| and falls as
      // v_stop does with |o_{t+1} - goal|.
      float prog_g0 = 0.0f;
      if (progress) {
        const float d1 = std::hypot(s1.x - gx, s1.y - gy);
        float g_d1 = 0.0f;
        const shortfall sf = progress_shortfall(s0, s1, gx, gy);
        if (sf.value > 0.0f) {
          const float c = prog_w * static_cast<float>(inv_n);
          g_d1 += c;
          prog_g0 = c * (sf.dp - 1.0f);
        }
        if (stopping) {
          float dv;
          if (overspeed(s1, gx, gy, dv) > 0.0f) {
            const float c = speed_w * static_cast<float>(inv_n);
            g1.vx += s1.vx >= 0.0f ? c : -c;
            g_d1 -= c * dv;
          }
        }
        if (g_d1 != 0.0f && d1 > 1e-9f) {
          g1.x += g_d1 * (s1.x - gx) / d1;
          g1.y += g_d1 * (s1.y - gy) / d1;
        }
      }
      if (energy) {
        float gE[diff::dyn4_state<float>::size];
        dyn4_step_energy(cfg.dyn4, bv, cfg.ground_mu, cfg.dyn4_price, s1, gE);
        float sc = e_scale * static_cast<float>(inv_n);
        if (priced) {
          const float ex = s1.x - gx, ey = s1.y - gy;
          const float d1 = std::hypot(ex, ey);
          float dh;
          diff::power_softplus(
              drawn[static_cast<std::size_t>(ag) * window + t] - e_ref * (S.gd - d1), x_width, dh);
          sc *= dh;
          const float gp = sc * e_ref; // d(loss) / d|o_{t+1} - g|
          if (d1 > 1e-9f) {
            g1.x += gp * ex / d1;
            g1.y += gp * ey / d1;
          }
          e_prog_t = -gp;
        }
        for (int k = 0; k < diff::dyn4_state<float>::size; ++k)
          g1[k] += sc * gE[k];
      }
      diff::dyn4_state<float> gs;
      float g_al, g_be, g_ga;
      diff::dyn4_bike_step_bwd(F, s0, gx, gy, al, be, ga, bv, cfg.dyn4, ground, g1, gs, g_al, g_be,
                               g_ga);
      float god_x = gs.x, god_y = gs.y;
      policy_backward(net, S, g_al, g_be, g_ga, e_prog_t, gagent.data(), god_x, god_y);
      if (prog_g0 != 0.0f) {
        const float d0 = std::hypot(s0.x - gx, s0.y - gy);
        if (d0 > 1e-9f) {
          god_x += prog_g0 * (s0.x - gx) / d0;
          god_y += prog_g0 * (s0.y - gy) / d0;
        }
      }
      gs.x = god_x;
      gs.y = god_y;
      g1 = gs;
    }
    if (std::all_of(gagent.begin(), gagent.end(), [](float x) { return std::isfinite(x); })) {
      for (std::size_t i = 0; i < gacc.size(); ++i)
        gacc[i] += gagent[i];
    } else if (dropped)
      ++*dropped;
  }
  *grad = gacc;
  return total_loss;
}

// The batch train() and record_plant_ticks reset the plant to.
rollout_batch batch_of(const training_scene &scene, const train_config &cfg, int n, const float *o,
                       const float *psi) {
  rollout_batch b;
  b.scene = &scene;
  b.veh = bike_veh_of(scene, cfg);
  b.model = cfg.dyn4;
  b.price = cfg.dyn4_price;
  b.mu = cfg.ground_mu;
  b.n = n;
  b.o = o;
  b.psi = psi;
  return b;
}
} // namespace

diff::bike_veh bike_veh_of(const training_scene &scene, const train_config &c) {
  diff::bike_veh bv;
  bv.rr = scene.rr;
  bv.d_hat = scene.d_hat;
  bv.vmax = scene.vmax;
  bv.L = c.veh_L;
  bv.delta_max = c.veh_delta_max;
  bv.a_max = c.veh_a_max;
  bv.a_lat_max = c.veh_a_lat_max;
  bv.k_steer = c.veh_k_steer;
  bv.hdt = scene.dt;
  bv.allow_reverse = c.veh_allow_reverse ? 1 : 0;
  return bv;
}

float start_clearance_of(const train_config &cfg) {
  if (cfg.start_clearance > 0.0f || cfg.rollout != rollout_kind::jolt)
    return cfg.start_clearance;
  return 0.5f * cfg.veh_L;
}

std::vector<dyn4_ledger_tick> record_plant_ticks(const training_scene &scene,
                                                 const train_config &cfg, rollout_plant &plant,
                                                 int n, int steps, unsigned seed, float al,
                                                 float be, float ga) {
  if (n < 1 || steps < 0)
    throw std::invalid_argument("cvc::nav::record_plant_ticks: needs n >= 1 and steps >= 0");
  std::vector<float> o(2 * n), goal(2 * n), psi(n);
  scene.sample_starts_goals(n, seed, o.data(), goal.data(), cfg.goal_min, cfg.goal_max,
                            start_clearance_of(cfg));
  for (int i = 0; i < n; ++i)
    psi[i] = std::atan2(goal[2 * i + 1] - o[2 * i + 1], goal[2 * i] - o[2 * i]);
  plant.reset(batch_of(scene, cfg, n, o.data(), psi.data()));
  const diff::field F = to_diff_field(scene.field());
  const diff::bike_veh bv = bike_veh_of(scene, cfg);
  std::vector<dyn4_ledger_tick> ticks;
  ticks.reserve(static_cast<std::size_t>(n) * steps);
  std::vector<float> dcmd(n), acmd(n);
  std::vector<diff::dyn4_state<float>> s0(n);
  for (int t = 0; t < steps; ++t) {
    for (int i = 0; i < n; ++i) {
      s0[i] = plant.state(i);
      diff::bike_control(F, s0[i].x, s0[i].y, s0[i].psi, s0[i].vx, goal[2 * i], goal[2 * i + 1], al,
                         be, ga, bv, dcmd[i], acmd[i]);
    }
    plant.step(dcmd.data(), acmd.data());
    for (int i = 0; i < n; ++i) {
      dyn4_ledger_tick k;
      k.s0 = s0[i];
      k.s1 = plant.state(i);
      k.delta_cmd = dcmd[i];
      k.a_cmd = acmd[i];
      k.lines = plant.lines(i);
      k.agent = i;
      k.first = t == 0;
      ticks.push_back(k);
    }
  }
  return ticks;
}

// ── training_scene ───────────────────────────────────────────────────────────

field_stack training_scene::field() const {
  field_stack fs;
  fs.data = field_data.data();
  fs.M = 1;
  fs.H = rows;
  fs.W = cols;
  fs.mnx = min_x;
  fs.mny = min_y;
  fs.mxx = max_x;
  fs.mxy = max_y;
  fs.cx = cx;
  fs.cy = cy;
  fs.S = scale;
  return fs;
}

void training_scene::build() {
  const long hw = static_cast<long>(rows) * cols;
  // SDF field, no clip (matches coef_train.py's SDFField built straight from
  // build_sdf).
  const sdf_field f = build_sdf(occ.data(), rows, cols, min_x, min_y, max_x, max_y, scale);
  field_data.resize(3 * hw);
  for (long i = 0; i < hw; ++i) {
    field_data[i] = f.phi[i];
    field_data[hw + i] = f.normal_x[i];
    field_data[2 * hw + i] = f.normal_y[i];
  }
  // Largest 8-connected free component (starts/goals drawn from it are mutually
  // reachable — the point of coef_train's free_components pick).
  std::vector<int> label(hw, -1);
  int best_label = -1;
  std::size_t best_size = 0;
  std::vector<int> stack;
  int next = 0;
  for (long seed = 0; seed < hw; ++seed) {
    if (occ[seed] || label[seed] >= 0)
      continue;
    const int lab = next++;
    std::size_t sz = 0;
    stack.clear();
    stack.push_back(static_cast<int>(seed));
    label[seed] = lab;
    while (!stack.empty()) {
      const int cur = stack.back();
      stack.pop_back();
      ++sz;
      const int r = cur / cols, c = cur % cols;
      for (int dr = -1; dr <= 1; ++dr)
        for (int dc = -1; dc <= 1; ++dc) {
          if (dr == 0 && dc == 0)
            continue;
          const int nr = r + dr, nc = c + dc;
          if (nr < 0 || nr >= rows || nc < 0 || nc >= cols)
            continue;
          const int ni = nr * cols + nc;
          if (occ[ni] || label[ni] >= 0)
            continue;
          label[ni] = lab;
          stack.push_back(ni);
        }
    }
    if (sz > best_size) {
      best_size = sz;
      best_label = lab;
    }
  }
  free_cells.clear();
  if (best_label < 0) { // fully blocked: fall back to all cells
    for (long i = 0; i < hw; ++i)
      free_cells.push_back(static_cast<int>(i));
  } else {
    for (long i = 0; i < hw; ++i)
      if (label[i] == best_label)
        free_cells.push_back(static_cast<int>(i));
  }
}

void training_scene::sample_starts_goals(int n, unsigned seed, float *o, float *goal,
                                         float goal_min, float goal_max, float clearance) const {
  if (!(goal_min >= 0.0f) || !(goal_max >= 0.0f) || (goal_max > 0.0f && goal_min > goal_max))
    throw std::invalid_argument("cvc::nav::training_scene::sample_starts_goals: needs 0 <= "
                                "goal_min <= goal_max (goal_max 0 = anywhere)");
  if (!(clearance >= 0.0f))
    throw std::invalid_argument(
        "cvc::nav::training_scene::sample_starts_goals: clearance must be >= 0");
  // Every pick is detail::pick_below, so a seed draws the routes Linux and Windows always drew on
  // every standard library (std::uniform_int_distribution's mapping is each library's own).
  std::mt19937 rng(seed);
  const int n_free = static_cast<int>(free_cells.size());
  // The cells a start may be on: any of the component's, or those with the clearance.
  std::vector<int> clear;
  if (clearance > 0.0f) {
    for (const int c : free_cells)
      if (field_data[static_cast<std::size_t>(c)] >= clearance)
        clear.push_back(c);
    if (clear.empty())
      throw std::invalid_argument(
          "cvc::nav::training_scene::sample_starts_goals: no free cell is " +
          std::to_string(clearance) + " from an obstacle");
  }
  const int n_clear = static_cast<int>(clear.size());
  const auto pick_start = [&] {
    return clear.empty() ? free_cells[detail::pick_below(rng, n_free)]
                         : clear[detail::pick_below(rng, n_clear)];
  };
  auto to_on = [&](int cell, float &onx, float &ony) {
    const int r = cell / cols, c = cell % cols;
    const double x = min_x + static_cast<double>(c) / (cols - 1) * (max_x - min_x);
    const double y = min_y + static_cast<double>(r) / (rows - 1) * (max_y - min_y);
    onx = static_cast<float>((x - cx) * scale);
    ony = static_cast<float>((y - cy) * scale);
  };
  if (!(goal_max > 0.0f)) {
    for (int i = 0; i < n; ++i) {
      to_on(pick_start(), o[2 * i], o[2 * i + 1]);
      to_on(free_cells[detail::pick_below(rng, n_free)], goal[2 * i], goal[2 * i + 1]);
    }
    return;
  }
  // Local goals: the component's cells goal_min..goal_max from the start, found in the window
  // of cells goal_max around it.
  std::vector<std::uint8_t> in(static_cast<std::size_t>(rows) * cols, 0);
  for (const int c : free_cells)
    in[static_cast<std::size_t>(c)] = 1;
  const double sx = (max_x - min_x) / (cols - 1) * scale, sy = (max_y - min_y) / (rows - 1) * scale;
  const int wr = static_cast<int>(std::ceil(goal_max / sy)),
            wc = static_cast<int>(std::ceil(goal_max / sx));
  std::vector<int> ring;
  constexpr int kTries = 64; // starts drawn for one agent before giving up
  for (int i = 0; i < n; ++i) {
    int start = -1;
    for (int t = 0; t < kTries && ring.empty(); ++t) {
      start = pick_start();
      const int r0 = start / cols, c0 = start % cols;
      for (int r = std::max(0, r0 - wr); r <= std::min(rows - 1, r0 + wr); ++r)
        for (int c = std::max(0, c0 - wc); c <= std::min(cols - 1, c0 + wc); ++c) {
          const int cell = r * cols + c;
          const double d = std::hypot((c - c0) * sx, (r - r0) * sy);
          if (in[static_cast<std::size_t>(cell)] && d >= goal_min && d <= goal_max)
            ring.push_back(cell);
        }
    }
    if (ring.empty())
      throw std::invalid_argument("cvc::nav::training_scene::sample_starts_goals: no free cell " +
                                  std::to_string(goal_min) + ".." + std::to_string(goal_max) +
                                  " from any of " + std::to_string(kTries) + " starts drawn");
    to_on(start, o[2 * i], o[2 * i + 1]);
    to_on(ring[static_cast<std::size_t>(detail::pick_below(rng, static_cast<int>(ring.size())))],
          goal[2 * i], goal[2 * i + 1]);
    ring.clear();
  }
}

// ── scene factories ──────────────────────────────────────────────────────────

training_scene occupancy_scene(const std::uint8_t *occ, int rows, int cols, double min_x,
                               double min_y, double max_x, double max_y, double scale, float rr,
                               float d_hat, float dt, float vmax) {
  training_scene s;
  s.rows = rows;
  s.cols = cols;
  s.occ.assign(occ, occ + static_cast<long>(rows) * cols);
  s.min_x = min_x;
  s.min_y = min_y;
  s.max_x = max_x;
  s.max_y = max_y;
  s.cx = 0.0;
  s.cy = 0.0;
  s.scale = scale;
  s.rr = rr;
  s.d_hat = d_hat;
  s.dt = dt;
  s.vmax = vmax;
  s.build();
  return s;
}

training_scene grid_scene(const world_grid &g, double scale, float rr, float d_hat, float dt,
                          float vmax) {
  if (g.rows < 2 || g.cols < 2 ||
      g.occupancy.size() != static_cast<std::size_t>(g.rows) * static_cast<std::size_t>(g.cols))
    throw std::invalid_argument("cvc::nav::grid_scene: a grid of at least 2 x 2 samples with its "
                                "occupancy");
  if (!(scale > 0.0))
    throw std::invalid_argument("cvc::nav::grid_scene: needs a scale above 0");
  return occupancy_scene(g.occupancy.data(), g.rows, g.cols, g.min_x, g.min_y, g.max_x, g.max_y,
                         scale, rr, d_hat, dt, vmax);
}

training_scene city_scene(int grid) {
  // city_blocks(96, rows=3, cols=3, gap=9, margin=14), then shrunk to `grid`.
  const int base = 96, brows = 3, bcols = 3, gap = 9, margin = 14;
  const double fscale = static_cast<double>(grid) / base;
  const int span = base - 2 * margin;
  const int rp = span / brows, cp = span / bcols;
  const int rb = std::max(2, rp - gap), cb = std::max(2, cp - gap);
  std::vector<std::uint8_t> occ(static_cast<long>(grid) * grid, 0);
  auto scv = [&](int v) { return static_cast<int>(std::lround(v * fscale)); };
  for (int i = 0; i < brows; ++i)
    for (int j = 0; j < bcols; ++j) {
      const int r0 = margin + i * rp, c0 = margin + j * cp;
      const int R0 = scv(r0), R1 = scv(std::min(r0 + rb, base));
      const int C0 = scv(c0), C1 = scv(std::min(c0 + cb, base));
      for (int r = std::max(0, R0); r < std::min(grid, R1); ++r)
        for (int c = std::max(0, C0); c < std::min(grid, C1); ++c)
          occ[r * grid + c] = 1;
    }
  // The city story's meta (fog_stories.py): bounds ±100, scale 0.05, rr 0.15, etc.
  return occupancy_scene(occ.data(), grid, grid, -100.0, -100.0, 100.0, 100.0, 0.05, 0.15f, 0.35f,
                         0.06f, 0.9f);
}

// ── coef_trainer ─────────────────────────────────────────────────────────────

coef_trainer::coef_trainer(const train_config &cfg, unsigned init_seed) : cfg_(cfg) {
  hidden_ = cfg.hidden;
  const int h = hidden_;
  lrows_[0] = h;
  lcols_[0] = 5;
  lrows_[1] = h;
  lcols_[1] = h;
  lrows_[2] = 3;
  lcols_[2] = h;
  int off = 0;
  for (int L = 0; L < 3; ++L) {
    off_w_[L] = off;
    off += lrows_[L] * lcols_[L];
    off_b_[L] = off;
    off += lrows_[L];
  }
  p_.assign(off, 0.0f);
  m_.assign(off, 0.0f);
  u_.assign(off, 0.0f);
  // Kaiming-uniform-ish init, seeded: break symmetry (zero-init would leave the
  // hidden units identical forever). Biases start at 0. Weights ~ U(-k, k),
  // k = 1/sqrt(fan_in). This is NOT torch's exact init — training doesn't need
  // it (the finite-difference gradcheck, not torch-parity, is the correctness
  // gate) — only a good, deterministic starting basin.
  std::mt19937 rng(init_seed);
  for (int L = 0; L < 3; ++L) {
    const float k = 1.0f / std::sqrt(static_cast<float>(lcols_[L]));
    std::uniform_real_distribution<float> u(-k, k);
    for (int i = 0; i < lrows_[L] * lcols_[L]; ++i)
      p_[off_w_[L] + i] = u(rng);
  }
}

void coef_trainer::coeffs(const float *feat, int n, float *out) const {
  const int h = hidden_;
  std::vector<float> a(h), b(h);
  for (int s = 0; s < n; ++s) {
    const float *x = feat + static_cast<std::size_t>(s) * 5;
    for (int o = 0; o < h; ++o) {
      float acc = p_[off_b_[0] + o];
      const float *w = &p_[off_w_[0] + static_cast<std::size_t>(o) * 5];
      for (int i = 0; i < 5; ++i)
        acc += w[i] * x[i];
      a[o] = diff::siluf_(acc);
    }
    for (int o = 0; o < h; ++o) {
      float acc = p_[off_b_[1] + o];
      const float *w = &p_[off_w_[1] + static_cast<std::size_t>(o) * h];
      for (int i = 0; i < h; ++i)
        acc += w[i] * a[i];
      b[o] = diff::siluf_(acc);
    }
    float *oo = out + static_cast<std::size_t>(s) * 3;
    for (int o = 0; o < 3; ++o) {
      float acc = p_[off_b_[2] + o];
      const float *w = &p_[off_w_[2] + static_cast<std::size_t>(o) * h];
      for (int i = 0; i < h; ++i)
        acc += w[i] * b[i];
      oo[o] = diff::softplusf_(acc + std::log(std::expm1(bias_[o])));
    }
  }
}

double coef_trainer::loss_and_grad(const training_scene &scene, const float *o_in,
                                   const float *v_in, const float *goal, int n, int window,
                                   std::vector<float> *grad, float *o_out, float *v_out,
                                   const float *x_in, float *x_out, float *potential) const {
  const diff::field F = to_diff_field(scene.field());
  const int h = hidden_;
  const bool bike = cfg_.rollout == rollout_kind::bicycle;
  const bool dyn = cfg_.rollout == rollout_kind::dynamic;
  if (dyn)
    validate_dynamic(cfg_);
  validate_energy(cfg_);
  validate_progress(cfg_);
  validate_body(cfg_);
  const float rr = scene.rr, d_hat = scene.d_hat, vmax = scene.vmax, hdt = scene.dt;
  // The energy term (P8c): each step's energy as a fraction of what full power draws over it;
  // with energy_ref, only what the step's progress does not pay for (`priced`).
  const bool energy = dyn && cfg_.w_energy != 0.0f;
  const bool priced = energy && cfg_.energy_ref > 0.0f;
  const float e_ref = cfg_.energy_ref;
  float e_scale = 0.0f, e_width = 0.0f, x_width = 0.0f;
  if (energy) {
    const float full = diff::power_full(cfg_.power, cfg_.veh_a_max, vmax);
    if (!(full > 0.0f))
      throw std::invalid_argument("cvc::nav::coef_trainer: w_energy needs a power model that "
                                  "draws power at full drive (power_full > 0)");
    e_scale = cfg_.w_energy / (static_cast<float>(window) * hdt * full);
    e_width = 1e-3f * full;
    x_width = 1e-2f * full * hdt; // the hinge's: 1% of a full-power step
  }
  const diff::bike_veh bv = bike_veh_of(scene, cfg_);
  const float off_bias[3] = {std::log(std::expm1(bias_[0])), std::log(std::expm1(bias_[1])),
                             std::log(std::expm1(bias_[2]))};
  const net_view net{p_.data(), off_w_, off_b_, h, off_bias};
  if (cfg_.rollout == rollout_kind::jolt)
    return plant_window(scene, cfg_, net, goal, n, window, grad, o_out, v_out, potential,
                        &dropped_agents_);
  if (grad)
    grad->assign(p_.size(), 0.0f);

  struct Step : policy_step {
    float ox, oy, auxx, auxy; // o_t, aux_t
    float ext[4];             // the dynamic rollout's (vy, r, delta, a)_t
  };
  std::vector<Step> st(window);
  for (int L = 0; L < window; ++L)
    st[L].size_for(h);

  double total_loss = 0.0;
  const double inv_n = 1.0 / n;
  const float coll_w = cfg_.w_coll / static_cast<float>(window);
  // Both loss terms are normalized to O(1) so w_coll is a PREFERENCE and not a
  // unit conversion. Must match sdf_nav / coef_train.py's train_bicycle: a
  // native trainer optimising a different objective from the torch reference is
  // the same class of divergence the rollout parity gates exist to prevent, and
  // no gate would catch it -- both paths would be internally consistent while
  // descending different hills.
  const float region_n =
      static_cast<float>(0.5 * (scene.max_x - scene.min_x) * scene.scale); // world half-extent
  const float d_safe = cfg_.d_safe > 0.0f ? cfg_.d_safe : d_hat;
  const float inv_d_safe = 1.0f / d_safe;
  std::vector<float> gacc(grad ? p_.size() : 0, 0.0f);

  for (int ag = 0; ag < n; ++ag) {
    float ox = o_in[2 * ag], oy = o_in[2 * ag + 1];
    float ax = v_in[2 * ag], ay = v_in[2 * ag + 1]; // aux (v, or th/sp)
    float ext[4] = {0.0f, 0.0f, 0.0f, 0.0f};        // dynamic: (vy, r, delta, a)
    if (dyn && x_in)
      for (int k = 0; k < 4; ++k)
        ext[k] = x_in[4 * ag + k];
    const float gx = goal[2 * ag], gy = goal[2 * ag + 1];

    // ── forward window ──
    for (int t = 0; t < window; ++t) {
      Step &S = st[t];
      S.ox = ox;
      S.oy = oy;
      S.auxx = ax;
      S.auxy = ay;
      for (int k = 0; k < 4; ++k)
        S.ext[k] = ext[k];
      policy_forward(F, net, ox, oy, gx, gy, S);
      const float al = S.coef[0], be = S.coef[1], ga = S.coef[2];
      if (potential)
        potential[static_cast<std::size_t>(ag) * window + t] =
            diff::surr_potential(F, ox, oy, gx, gy, al, be, rr, d_hat).total();

      float ox1, oy1, ax1, ay1;
      if (dyn) {
        diff::dyn_state<float> s1;
        diff::dyn_bike_step(F, dyn_state_of(ox, oy, ax, ay, ext), gx, gy, al, be, ga, bv, cfg_.dyn,
                            0.0f, s1);
        ox1 = s1.x;
        oy1 = s1.y;
        ax1 = s1.psi;
        ay1 = s1.vx;
        ext[0] = s1.vy;
        ext[1] = s1.r;
        ext[2] = s1.delta;
        ext[3] = s1.a;
        if (energy) {
          float gE[5];
          const float E = diff::power_step_tire(cfg_.power, cfg_.dyn, s1.vx, s1.vy, s1.r, s1.delta,
                                                s1.a, hdt, e_width, gE);
          if (priced) {
            const float prog = S.gd - std::hypot(s1.x - gx, s1.y - gy);
            float dh;
            total_loss += static_cast<double>(e_scale) *
                          diff::power_softplus(E - e_ref * prog, x_width, dh) * inv_n;
          } else
            total_loss += static_cast<double>(e_scale) * E * inv_n;
        }
      } else if (bike)
        diff::bike_step(F, ox, oy, ax, ay, gx, gy, al, be, ga, bv, ox1, oy1, ax1, ay1);
      else
        surr_step_with(cfg_.point_mass, F, ox, oy, ax, ay, gx, gy, al, be, ga, rr, d_hat, vmax, hdt,
                       ox1, oy1, ax1, ay1);

      const diff::sample cs = diff::sample_fwd(F, ox1, oy1);
      // Margin shortfall, not breach depth. A breach depth is nonzero only for
      // an agent already INSIDE geometry -- ~0% of a free-space batch -- so it
      // averaged to nothing and no weight could rescue it.
      const float pen = d_safe - (cs.phi - rr);
      if (pen > 0.0f)
        total_loss += static_cast<double>(coll_w) * pen * inv_d_safe * inv_n;

      ox = ox1;
      oy = oy1;
      ax = ax1;
      ay = ay1;
    }

    const float fdx = ox - gx, fdy = oy - gy;
    const float Lgoal = std::sqrt(fdx * fdx + fdy * fdy);
    total_loss += static_cast<double>(Lgoal / region_n) * inv_n;
    if (o_out) {
      o_out[2 * ag] = ox;
      o_out[2 * ag + 1] = oy;
    }
    if (v_out) {
      v_out[2 * ag] = ax;
      v_out[2 * ag + 1] = ay;
    }
    if (dyn && x_out)
      for (int k = 0; k < 4; ++k)
        x_out[4 * ag + k] = ext[k];
    if (!grad)
      continue;

    // ── backward window ──
    float go_x = 0.0f, go_y = 0.0f, gaux_x = 0.0f, gaux_y = 0.0f; // grad on (o1, aux1)
    float gext[4] = {0.0f, 0.0f, 0.0f, 0.0f};                     // dynamic: on ext1
    if (Lgoal > 1e-9f) {
      go_x = static_cast<float>(inv_n) * fdx / (Lgoal * region_n);
      go_y = static_cast<float>(inv_n) * fdy / (Lgoal * region_n);
    }
    for (int t = window - 1; t >= 0; --t) {
      Step &S = st[t];
      const float al = S.coef[0], be = S.coef[1], ga = S.coef[2];
      float e_prog_t = 0.0f; // the priced energy term's gradient on |o_t - goal|

      // collision term at o_{t+1} = the recomputable step output; but we stored
      // only inputs, so recompute o_{t+1} via the step for its sample.
      float ox1, oy1, ax1, ay1;
      if (dyn) {
        diff::dyn_state<float> s1;
        diff::dyn_bike_step(F, dyn_state_of(S.ox, S.oy, S.auxx, S.auxy, S.ext), gx, gy, al, be, ga,
                            bv, cfg_.dyn, 0.0f, s1);
        ox1 = s1.x;
        oy1 = s1.y;
        if (energy) {  // the energy term at the step's end state: on (vx, vy, r, delta, a)_{t+1}
          float gE[5]; // dE / d(vx, vy, r, delta, a)
          const float E = diff::power_step_tire(cfg_.power, cfg_.dyn, s1.vx, s1.vy, s1.r, s1.delta,
                                                s1.a, hdt, e_width, gE);
          float sc = e_scale * static_cast<float>(inv_n);
          if (priced) {
            // d/dE of the hinge, and the progress's own: -e_ref d(prog), with d|o - g|/do =
            // (o - g) / |o - g| at o_{t+1} (+) and o_t (-, after the step's reverse).
            const float ex = s1.x - gx, ey = s1.y - gy;
            const float g1 = std::hypot(ex, ey);
            float dh;
            diff::power_softplus(E - e_ref * (S.gd - g1), x_width, dh);
            sc *= dh;
            const float gp = sc * e_ref; // d(loss) / d|o_{t+1} - g|
            if (g1 > 1e-9f) {
              go_x += gp * ex / g1;
              go_y += gp * ey / g1;
            }
            e_prog_t = -gp; // d(loss) / d|o_t - g|, taken below
          }
          gaux_y += sc * gE[0];
          gext[0] += sc * gE[1];
          gext[1] += sc * gE[2];
          gext[2] += sc * gE[3];
          gext[3] += sc * gE[4];
        }
      } else if (bike)
        diff::bike_step(F, S.ox, S.oy, S.auxx, S.auxy, gx, gy, al, be, ga, bv, ox1, oy1, ax1, ay1);
      else
        surr_step_with(cfg_.point_mass, F, S.ox, S.oy, S.auxx, S.auxy, gx, gy, al, be, ga, rr,
                       d_hat, vmax, hdt, ox1, oy1, ax1, ay1);
      const diff::sample cs = diff::sample_fwd(F, ox1, oy1);
      const float pen = d_safe - (cs.phi - rr);
      if (pen > 0.0f) {
        float dox, doy;
        // d(pen/d_safe)/d(phi) = -1/d_safe, so the seed is the old one scaled.
        diff::sample_bwd(cs, -static_cast<float>(coll_w) * inv_d_safe * static_cast<float>(inv_n),
                         0.0f, 0.0f, dox, doy);
        go_x += dox;
        go_y += doy;
      }

      // rollout backward: grad on (o1, aux1) -> grad on (o_t, aux_t) + (al,be,ga)
      float gox, goy, gauxx, gauxy, g_al, g_be, g_ga;
      if (dyn) {
        const float gn[4] = {go_x, go_y, gaux_x, gaux_y};
        diff::dyn_state<float> gs;
        diff::dyn_bike_step_bwd(
            F, dyn_state_of(S.ox, S.oy, S.auxx, S.auxy, S.ext), gx, gy, al, be, ga, bv, cfg_.dyn,
            0.0f, dyn_state_of(gn[0], gn[1], gn[2], gn[3], gext), gs, g_al, g_be, g_ga);
        gox = gs.x;
        goy = gs.y;
        gauxx = gs.psi;
        gauxy = gs.vx;
        gext[0] = gs.vy;
        gext[1] = gs.r;
        gext[2] = gs.delta;
        gext[3] = gs.a;
      } else if (bike)
        diff::bike_step_bwd(F, S.ox, S.oy, S.auxx, S.auxy, gx, gy, al, be, ga, bv, go_x, go_y,
                            gaux_x, gaux_y, gox, goy, gauxx, gauxy, g_al, g_be, g_ga);
      else
        surr_step_bwd_with(cfg_.point_mass, F, S.ox, S.oy, S.auxx, S.auxy, gx, gy, al, be, ga, rr,
                           d_hat, vmax, hdt, go_x, go_y, gaux_x, gaux_y, gox, goy, gauxx, gauxy,
                           g_al, g_be, g_ga);

      // The policy's backward, and coef_feats' onto o_t (added to the rollout's gox/goy).
      float god_x = gox, god_y = goy;
      policy_backward(net, S, g_al, g_be, g_ga, e_prog_t, gacc.data(), god_x, god_y);

      go_x = god_x;
      go_y = god_y;
      gaux_x = gauxx;
      gaux_y = gauxy;
    }
  }

  if (grad) {
    for (std::size_t i = 0; i < gacc.size(); ++i)
      (*grad)[i] = gacc[i];
  }
  return total_loss;
}

void coef_trainer::adam_step(const std::vector<float> &grad) {
  ++adam_t_;
  const float b1 = 0.9f, b2 = 0.999f, eps = 1e-8f;
  // Cosine anneal lr -> lr_min over the run (torch CosineAnnealingLR): removes the
  // late-training overshoot that collapses reach at the fixed lr. adam_total_==0 (a
  // caller driving adam_step directly, not via train()) or cosine_lr off => fixed lr.
  float lr = cfg_.lr;
  if (cfg_.cosine_lr && adam_total_ > 0) {
    const float t = std::min(1.0f, static_cast<float>(adam_t_) / static_cast<float>(adam_total_));
    lr = cfg_.lr_min + (cfg_.lr - cfg_.lr_min) * 0.5f * (1.0f + std::cos(3.14159265358979f * t));
  }
  lr *= lr_scale_; // smaller after each rollback (train_config::rollback_drop)
  double sq = 0.0;
  for (float g : grad)
    sq += static_cast<double>(g) * g;
  const float norm = static_cast<float>(std::sqrt(sq));
  last_grad_norm_ = norm;
  last_lr_ = lr;
  float gscale = 1.0f;
  if (cfg_.grad_clip > 0.0f && norm > cfg_.grad_clip)
    gscale = cfg_.grad_clip / norm;
  const float bc1 = 1.0f - std::pow(b1, static_cast<float>(adam_t_));
  const float bc2 = 1.0f - std::pow(b2, static_cast<float>(adam_t_));
  for (std::size_t i = 0; i < p_.size(); ++i) {
    const float g = grad[i] * gscale;
    m_[i] = b1 * m_[i] + (1.0f - b1) * g;
    u_[i] = b2 * u_[i] + (1.0f - b2) * g * g;
    const float mhat = m_[i] / bc1, uhat = u_[i] / bc2;
    p_[i] -= lr * mhat / (std::sqrt(uhat) + eps);
  }
}

namespace {

// The learning instruments' JSON: numbers as Python's json reads them (NaN / Infinity for a
// diverging run or a missing fitness), and plain strings.
std::string jnum(double v) {
  if (std::isnan(v))
    return "NaN";
  if (std::isinf(v))
    return v > 0 ? "Infinity" : "-Infinity";
  char buf[40];
  std::snprintf(buf, sizeof buf, "%.9g", v);
  return buf;
}

std::string jstr(const std::string &v) {
  std::string out = "\"";
  for (char ch : v) {
    if (ch == '"' || ch == '\\')
      out += '\\';
    out += ch;
  }
  return out + "\"";
}

// The policy's input at (ox, oy) toward (gx, gy): policy_forward's features.
void policy_features(const diff::field &F, float ox, float oy, float gx, float gy, float *feat) {
  const diff::sample cf = diff::sample_fwd(F, ox, oy);
  const float dx = gx - ox, dy = gy - oy;
  const float gd = std::sqrt(dx * dx + dy * dy);
  const float inv = 1.0f / (gd + 1e-6f);
  const float gdx = dx * inv, gdy = dy * inv;
  feat[0] = cf.phi;
  feat[1] = gd;
  feat[2] = gdx;
  feat[3] = gdy;
  feat[4] = gdx * cf.nx + gdy * cf.ny;
}

// sqrt(sum (a - b)^2 / sum b^2) over the index ranges; 0 for a zero `b` that did not move.
double rel_change(const std::vector<float> &a, const std::vector<float> &b,
                  const std::vector<std::pair<int, int>> &ranges) {
  double num = 0.0, den = 0.0;
  for (const auto &[off, count] : ranges)
    for (int k = off; k < off + count; ++k) {
      const double d = static_cast<double>(a[k]) - static_cast<double>(b[k]);
      num += d * d;
      den += static_cast<double>(b[k]) * b[k];
    }
  if (den > 0.0)
    return std::sqrt(num / den);
  return num > 0.0 ? std::numeric_limits<double>::infinity() : 0.0;
}

} // namespace

std::string coef_checkpoint_path(const std::string &prefix, int step) {
  char buf[32];
  std::snprintf(buf, sizeof buf, ".step%06d.cvcnav", step);
  return prefix + buf;
}

// A world-list run (train(app)): its worlds, their scenes, and what the history says of them.
struct coef_trainer::run_worlds {
  cvc::app *app = nullptr;
  world_scene_cache *scenes = nullptr;
  world_list train, heldout;
  std::vector<std::string> heldout_ids; // the held-out evaluation's worlds, in the list's order
  std::string family, split, role, heldout_role; // ids and names ("" = none)
  std::vector<std::string> plan; // the worlds `steps` batches draw, in the order first drawn
  std::shared_ptr<const training_scene> current; // the batch's
};

namespace {

std::string jstr_or_null(const std::string &v) { return v.empty() ? "null" : jstr(v); }

std::string jstrs(const std::vector<std::string> &v) {
  std::string out = "[";
  for (std::size_t i = 0; i < v.size(); ++i)
    out += (i ? "," : "") + jstr(v[i]);
  return out + "]";
}

} // namespace

void coef_trainer::train(const training_scene &scene, bool verbose,
                         const checkpoint_fitness &fitness) {
  if (!cfg_.worlds.empty())
    throw std::invalid_argument("cvc::nav::coef_trainer: train_config::worlds is set: train(app) "
                                "trains on them");
  run(&scene, nullptr, verbose, fitness);
}

void coef_trainer::train(cvc::app &app, bool verbose, const checkpoint_fitness &fitness) {
  const train_worlds &tw = cfg_.worlds;
  if (tw.empty())
    throw std::invalid_argument("cvc::nav::coef_trainer: train(app) needs train_config::worlds "
                                "(world ids, or a split and a role)");
  if (!tw.ids.empty() && tw.split)
    throw std::invalid_argument("cvc::nav::coef_trainer: train_config::worlds takes world ids or "
                                "a split, not both");
  if (!tw.heldout_ids.empty() && !tw.heldout_role.empty())
    throw std::invalid_argument("cvc::nav::coef_trainer: train_config::worlds takes heldout_ids "
                                "or a heldout_role, not both");
  if (!tw.heldout_role.empty() && !tw.split)
    throw std::invalid_argument("cvc::nav::coef_trainer: a heldout_role needs a split");
  if (tw.heldout_count < 0 || tw.heldout_agents < 1)
    throw std::invalid_argument("cvc::nav::coef_trainer: needs heldout_count >= 0 and "
                                "heldout_agents >= 1");
  const bool jolt = cfg_.rollout == rollout_kind::jolt;
  if (jolt && (!tw.heldout_ids.empty() || !tw.heldout_role.empty()))
    throw std::invalid_argument(
        "cvc::nav::coef_trainer: the held-out evaluation does not run on rollout_kind::jolt (its "
        "plant holds the batch being trained): score Jolt checkpoints with a fitness");
  run_worlds w;
  w.app = &app;
  if (tw.cache) {
    w.scenes = tw.cache.get();
  } else {
    if (!scenes_)
      scenes_ = std::make_shared<world_scene_cache>(tw.scene, tw.keep);
    w.scenes = scenes_.get();
  }
  if (tw.split) {
    if (tw.family)
      world::world_split_check(*tw.split, *tw.family);
    w.train = world_list(app, tw, tw.role);
    w.split = world::world_split_id(*tw.split);
    w.family = tw.split->family;
    w.role = tw.role;
  } else {
    w.train = world_list(app, tw.ids);
  }
  if (w.train.empty())
    throw std::invalid_argument("cvc::nav::coef_trainer: role '" + tw.role + "' lists no worlds");
  // The held-out worlds: heldout_ids, the role named, or the split's validation role.
  std::string hrole = tw.heldout_role;
  if (hrole.empty() && tw.heldout_ids.empty() && tw.split && !jolt && tw.role != "validation") {
    const auto v = tw.split->roles.find("validation");
    if (v != tw.split->roles.end() && v->second.sealed.empty())
      hrole = "validation";
  }
  if (!tw.heldout_ids.empty()) {
    w.heldout = world_list(app, tw.heldout_ids);
    for (std::uint64_t k = 0; k < w.heldout.size(); ++k)
      if (w.train.contains(w.heldout.spec(k)))
        throw std::invalid_argument("cvc::nav::coef_trainer: world " + w.heldout.id(k) +
                                    " is both trained on and held out");
  } else if (!hrole.empty()) {
    if (hrole == tw.role)
      throw std::invalid_argument("cvc::nav::coef_trainer: role '" + hrole +
                                  "' cannot be both trained on and held out");
    w.heldout = world_list(app, tw, hrole);
    w.heldout_role = hrole;
  }
  const std::uint64_t nh =
      tw.heldout_count > 0
          ? std::min<std::uint64_t>(w.heldout.size(), static_cast<std::uint64_t>(tw.heldout_count))
          : w.heldout.size();
  for (std::uint64_t k = 0; k < nh; ++k)
    w.heldout_ids.push_back(w.heldout.id(k));
  if (tw.select_heldout && w.heldout_ids.empty())
    throw std::invalid_argument("cvc::nav::coef_trainer: select_heldout needs held-out worlds "
                                "(heldout_ids, or a split with a held-out role)");
  // The worlds the run draws: a batch a step at most (fewer with episodes).
  std::set<std::uint64_t> drawn;
  for (int b = 0; b < cfg_.steps; ++b) {
    const std::uint64_t k = world_draw(cfg_.seed, static_cast<std::uint64_t>(b), w.train.size());
    if (drawn.insert(k).second)
      w.plan.push_back(w.train.id(k));
  }
  run(nullptr, &w, verbose, fitness);
}

void coef_trainer::run(const training_scene *scene, run_worlds *rw, bool verbose,
                       const checkpoint_fitness &fitness) {
  const int n = cfg_.n, horizon = cfg_.horizon, window = cfg_.window;
  const bool bike = cfg_.rollout == rollout_kind::bicycle;
  const bool dyn = cfg_.rollout == rollout_kind::dynamic;
  const bool jolt = cfg_.rollout == rollout_kind::jolt;
  if (dyn)
    validate_dynamic(cfg_);
  if (jolt)
    validate_jolt(cfg_);
  if (cfg_.episode_steps < 0 || (cfg_.episode_steps > 0 && !jolt) ||
      !(std::isfinite(cfg_.episode_tol) && cfg_.episode_tol >= 0.0f))
    throw std::invalid_argument(
        "cvc::nav::coef_trainer: episode_steps > 0 needs rollout_kind::jolt "
        "(and episode_steps >= 0, episode_tol >= 0)");
  const train_worlds &tw = cfg_.worlds;
  batch_worlds_.clear();
  heldout_.clear();
  // A world list: each fresh batch's world drawn by the seed, its scene built once and kept.
  const auto draw = [&](long batch) -> const training_scene * {
    const std::uint64_t k =
        world_draw(cfg_.seed, static_cast<std::uint64_t>(batch), rw->train.size());
    const world::world_spec s = rw->train.spec(k);
    rw->current = rw->scenes->get(*rw->app, s, tw.resolve);
    batch_worlds_.push_back(world::world_id(s));
    return rw->current.get();
  };
  const training_scene *cur = scene; // the batch's scene
  // Continuing episodes (train_config::episode_steps): the batch drives on across outer steps
  // until every agent is within episode_tol of its goal or it has driven episode_steps steps.
  const bool episodes = cfg_.episode_steps > 0;
  int driven = 0;    // steps the current batch has driven
  bool fresh = true; // the next outer step starts a fresh batch
  episodes_ = 0;
  episodes_arrived_ = 0;
  // Total adam steps = outer steps * windows-per-horizon, so the cosine anneal spans the run.
  const int nwin = (horizon + window - 1) / window;
  adam_total_ = static_cast<long>(cfg_.steps) * nwin;
  std::vector<float> o(2 * n), goal(2 * n), aux(2 * n), o2(2 * n), a2(2 * n);
  std::vector<float> x(dyn ? 4 * n : 0), x2(dyn ? 4 * n : 0); // dynamic: (vy, r, delta, a)
  std::vector<float> grad;
  // A fresh batch's aux: surrogate v=0; bicycle and dynamic (th aimed at the goal, sp=0), the
  // dynamic vehicle at rest with its wheel straight (x zero).
  const auto start_aux = [&](const float *bo, const float *bg, float *ba, int m) {
    for (int i = 0; i < m; ++i) {
      if (bike || dyn || jolt) {
        ba[2 * i] = std::atan2(bg[2 * i + 1] - bo[2 * i + 1], bg[2 * i] - bo[2 * i]);
        ba[2 * i + 1] = 0.0f;
      } else {
        ba[2 * i] = 0.0f;
        ba[2 * i + 1] = 0.0f;
      }
    }
  };
  // Checkpoint selection: score the untrained policy, then every `every` steps.
  checkpoints_.clear();
  selected_step_ = -1;
  rollbacks_.clear();
  lr_scale_ = 1.0f;
  const int every = cfg_.checkpoint_every > 0 ? cfg_.checkpoint_every : 25;
  // The held-out evaluation (a world list with held-out worlds), and selection on it.
  const bool heldout_on = rw && !rw->heldout_ids.empty();
  const bool selecting = fitness || (heldout_on && tw.select_heldout);
  std::vector<float> best, best_m, best_u;
  double best_fit = 0.0, start_fit = 0.0;
  const auto score = [&](int step, double f) {
    checkpoints_.push_back({step, f});
    if (verbose)
      std::printf("  checkpoint at step %4d: fitness %.4f\n", step, f);
    if (best.empty())
      start_fit = f;
    if (best.empty() || f > best_fit) {
      best = p_;
      best_m = m_;
      best_u = u_;
      best_fit = f;
      selected_step_ = step;
    } else if (cfg_.rollback_drop > 0.0f && best_fit > start_fit + cfg_.rollback_drop &&
               f < best_fit - cfg_.rollback_drop) {
      // Fallen past the margin: back to the best checkpoint, and on with smaller steps.
      p_ = best;
      m_ = best_m;
      u_ = best_u;
      lr_scale_ *= cfg_.rollback_lr_scale;
      rollbacks_.push_back(step);
      if (verbose)
        std::printf("  rollback at step %4d to step %d's policy, lr x%.3g\n", step, selected_step_,
                    lr_scale_);
    }
  };
  // One held-out world's loss: heldout_agents agents from heldout_seed's draw, the training loss
  // over the horizon (the windows' mean), no gradient.
  std::vector<float> ho, hg, ha, ho2, ha2, hx, hx2;
  const auto heldout_loss = [&](const training_scene &sc) {
    const int m = tw.heldout_agents;
    ho.resize(2 * static_cast<std::size_t>(m));
    hg.resize(ho.size());
    ha.resize(ho.size());
    ho2.resize(ho.size());
    ha2.resize(ho.size());
    hx.assign(dyn ? 4 * static_cast<std::size_t>(m) : 0, 0.0f);
    hx2.resize(hx.size());
    sc.sample_starts_goals(m, tw.heldout_seed, ho.data(), hg.data(), cfg_.goal_min, cfg_.goal_max,
                           start_clearance_of(cfg_));
    start_aux(ho.data(), hg.data(), ha.data(), m);
    double sum = 0.0;
    int windows = 0;
    for (int w0 = 0; w0 < horizon; w0 += window) {
      const int wl = std::min(window, horizon - w0);
      sum += loss_and_grad(sc, ho.data(), ha.data(), hg.data(), m, wl, nullptr, ho2.data(),
                           ha2.data(), dyn ? hx.data() : nullptr, dyn ? hx2.data() : nullptr);
      ++windows;
      ho.swap(ho2);
      ha.swap(ha2);
      hx.swap(hx2);
    }
    return windows > 0 ? sum / windows : 0.0;
  };
  // The learning instruments (train_config::history_path, checkpoint_prefix): they read the
  // parameters and write files, and change nothing training does.
  const bool hist_on = !cfg_.history_path.empty();
  const bool instr = hist_on || !cfg_.checkpoint_prefix.empty();
  std::ofstream hist;
  if (hist_on) {
    hist.open(cfg_.history_path, std::ios::binary);
    if (!hist)
      throw std::runtime_error("cvc::nav::coef_trainer: cannot write " + cfg_.history_path);
  }
  // Each head's parameters (its output row) and the trunk's (the hidden layers), as flat ranges.
  static const char *kHeads[3] = {"alpha", "beta", "gamma"};
  std::vector<std::pair<int, int>> head_ranges[4];
  for (int o = 0; o < 3; ++o)
    head_ranges[o] = {{off_w_[2] + o * lcols_[2], lcols_[2]}, {off_b_[2] + o, 1}};
  for (int L = 0; L < 2; ++L) {
    head_ranges[3].push_back({off_w_[L], lrows_[L] * lcols_[L]});
    head_ranges[3].push_back({off_b_[L], lrows_[L]});
  }
  std::vector<float> probe, theta0, theta_prev;
  int probe_n = 0;
  if (instr) {
    // On a world list, the probe is drawn on the first batch's world.
    std::shared_ptr<const training_scene> first;
    if (rw)
      first = rw->scenes->get(*rw->app, rw->train.spec(world_draw(cfg_.seed, 0, rw->train.size())),
                              tw.resolve);
    const training_scene &ps = rw ? *first : *scene;
    probe_n = std::max(1, cfg_.probe_agents);
    std::vector<float> po(2 * probe_n), pg(2 * probe_n);
    ps.sample_starts_goals(probe_n, cfg_.probe_seed, po.data(), pg.data(), cfg_.goal_min,
                           cfg_.goal_max, start_clearance_of(cfg_));
    const diff::field F = to_diff_field(ps.field());
    probe.resize(5 * static_cast<std::size_t>(probe_n));
    for (int i = 0; i < probe_n; ++i)
      policy_features(F, po[2 * i], po[2 * i + 1], pg[2 * i], pg[2 * i + 1], &probe[5 * i]);
    theta0 = p_;
    theta_prev = p_;
  }
  const auto line = [&](const std::string &rec) {
    if (hist_on)
      hist << rec << '\n';
  };
  // A world list's header fields: what it trains on and what it holds out.
  std::string worlds_head;
  if (hist_on && rw) {
    const world_scene_options &so = rw->scenes->options();
    worlds_head =
        ",\"family\":" + jstr_or_null(rw->family) + ",\"split\":" + jstr_or_null(rw->split) +
        ",\"role\":" + jstr_or_null(rw->role) + ",\"worlds\":" + jstrs(rw->plan) +
        ",\"heldout_role\":" + jstr_or_null(rw->heldout_role) +
        ",\"heldout_worlds\":" + jstrs(rw->heldout_ids) +
        ",\"select_heldout\":" + (heldout_on && tw.select_heldout ? "true" : "false") +
        ",\"world_scene\":{\"cell_m\":" + jnum(so.cell_m) + ",\"half_m\":" + jnum(so.half_m) +
        ",\"inflate\":" + std::to_string(so.inflate) + ",\"scale\":" + jnum(so.scale) +
        ",\"rr_m\":" + jnum(so.rr_m) + ",\"d_hat_m\":" + jnum(so.d_hat_m) +
        ",\"vmax_mps\":" + jnum(so.vmax_mps) + ",\"dt\":" + jnum(so.dt) + "}";
  }
  if (hist_on)
    line("{\"kind\":\"header\",\"schema\":\"cvc.nav.coef_train_history/v1\",\"steps\":" +
         std::to_string(cfg_.steps) + ",\"n\":" + std::to_string(n) +
         ",\"horizon\":" + std::to_string(horizon) + ",\"window\":" + std::to_string(window) +
         ",\"lr\":" + jnum(cfg_.lr) + ",\"grad_clip\":" + jnum(cfg_.grad_clip) +
         ",\"w_coll\":" + jnum(cfg_.w_coll) + ",\"checkpoint_every\":" + std::to_string(every) +
         ",\"fitness\":" + (selecting ? "true" : "false") + ",\"probe_agents\":" +
         std::to_string(probe_n) + ",\"probe_seed\":" + std::to_string(cfg_.probe_seed) +
         ",\"seed\":" + std::to_string(cfg_.seed) + ",\"heads\":[\"alpha\",\"beta\",\"gamma\"," +
         "\"trunk\"]" + worlds_head + "}");
  // A checkpoint: its numbers, blob and held-out losses from the parameters as they are, then the
  // fitness's score (which may roll them back), then the record.
  const auto checkpoint = [&](int step) {
    std::string heads, blob;
    if (instr) {
      std::vector<float> c(3 * static_cast<std::size_t>(probe_n));
      coeffs(probe.data(), probe_n, c.data());
      for (int o = 0; o < 4; ++o) {
        std::string stats;
        if (o < 3) {
          double mean = 0.0, var = 0.0;
          for (int i = 0; i < probe_n; ++i)
            mean += c[3 * i + o];
          mean /= probe_n;
          for (int i = 0; i < probe_n; ++i)
            var += (c[3 * i + o] - mean) * (c[3 * i + o] - mean);
          stats = "\"mean\":" + jnum(mean) + ",\"spread\":" + jnum(std::sqrt(var / probe_n)) + ",";
        }
        heads += std::string(o ? "," : "") + jstr(o < 3 ? kHeads[o] : "trunk") + ":{" + stats +
                 "\"dtheta_rel\":" + jnum(rel_change(p_, theta_prev, head_ranges[o])) +
                 ",\"dtheta_rel_init\":" + jnum(rel_change(p_, theta0, head_ranges[o])) + "}";
      }
      theta_prev = p_;
      if (!cfg_.checkpoint_prefix.empty()) {
        blob = coef_checkpoint_path(cfg_.checkpoint_prefix, step);
        std::string meta = "cvc::nav::coef_trainer checkpoint at step " + std::to_string(step);
        if (rw && !rw->split.empty())
          meta += ", split " + rw->split + " role " + rw->role;
        to_coef_mlp().save(blob, meta);
      }
    }
    std::string worlds_rec;
    if (heldout_on) {
      heldout_score hs{step, 0.0, {}};
      for (std::size_t k = 0; k < rw->heldout_ids.size(); ++k) {
        const std::shared_ptr<const training_scene> sc =
            rw->scenes->get(*rw->app, rw->heldout.spec(k), tw.resolve);
        const double l = heldout_loss(*sc);
        hs.worlds.push_back({rw->heldout_ids[k], l});
        hs.loss += l;
      }
      hs.loss /= static_cast<double>(hs.worlds.size());
      heldout_.push_back(hs);
      std::string each;
      for (const auto &[id, l] : hs.worlds)
        each += (each.empty() ? "{\"id\":" : ",{\"id\":") + jstr(id) + ",\"loss\":" + jnum(l) + "}";
      worlds_rec = ",\"heldout\":{\"role\":" + jstr_or_null(rw->heldout_role) +
                   ",\"loss\":" + jnum(hs.loss) + ",\"worlds\":[" + each + "]}";
    }
    if (rw)
      worlds_rec = ",\"split\":" + jstr_or_null(rw->split) + worlds_rec;
    const std::size_t rolled = rollbacks_.size();
    double f = std::numeric_limits<double>::quiet_NaN();
    if (selecting) {
      score(step, fitness ? fitness(to_coef_mlp(), step) : -heldout_.back().loss);
      f = checkpoints_.back().fitness;
    }
    if (hist_on)
      line("{\"kind\":\"checkpoint\",\"step\":" + std::to_string(step) +
           ",\"fitness\":" + (selecting ? jnum(f) : "null") +
           ",\"best\":" + (selecting && selected_step_ == step ? "true" : "false") +
           ",\"rolled_back\":" + (rollbacks_.size() > rolled ? "true" : "false") + ",\"heads\":{" +
           heads + "},\"blob\":" + (blob.empty() ? "null" : jstr(blob)) + worlds_rec + "}");
  };
  const bool checkpoints_on = selecting || instr || heldout_on;
  if (checkpoints_on)
    checkpoint(0);
  for (int step = 0; step < cfg_.steps; ++step) {
    if (fresh) {
      if (rw)
        cur = draw(episodes_);
      cur->sample_starts_goals(n, cfg_.seed + static_cast<unsigned>(step), o.data(), goal.data(),
                               cfg_.goal_min, cfg_.goal_max, start_clearance_of(cfg_));
      std::fill(x.begin(), x.end(), 0.0f);
      start_aux(o.data(), goal.data(), aux.data(), n);
      if (jolt) { // the simulation's vehicles at rest on the batch's starts, aimed at their goals
        std::vector<float> psi(n);
        for (int i = 0; i < n; ++i)
          psi[i] = aux[2 * i];
        cfg_.plant->reset(batch_of(*cur, cfg_, n, o.data(), psi.data()));
      }
      driven = 0;
      ++episodes_;
    }
    double last = 0.0;
    double loss_sum = 0.0, gn_sum = 0.0, gn_max = 0.0;
    int windows = 0, clipped = 0;
    for (int w0 = 0; w0 < horizon; w0 += window) {
      const int wl = std::min(window, horizon - w0);
      last = loss_and_grad(*cur, o.data(), aux.data(), goal.data(), n, wl, &grad, o2.data(),
                           a2.data(), dyn ? x.data() : nullptr, dyn ? x2.data() : nullptr);
      adam_step(grad);
      if (hist_on) {
        loss_sum += last;
        gn_sum += last_grad_norm_;
        gn_max = std::max(gn_max, static_cast<double>(last_grad_norm_));
        clipped += cfg_.grad_clip > 0.0f && last_grad_norm_ > cfg_.grad_clip ? 1 : 0;
        ++windows;
      }
      o.swap(o2);
      aux.swap(a2);
      x.swap(x2);
    }
    // o now holds where the batch's agents are (the last window's o_out).
    fresh = !episodes;
    if (episodes) {
      driven += horizon;
      bool all_there = true;
      for (int i = 0; i < n && all_there; ++i)
        all_there =
            std::hypot(o[2 * i] - goal[2 * i], o[2 * i + 1] - goal[2 * i + 1]) <= cfg_.episode_tol;
      if (all_there)
        ++episodes_arrived_;
      fresh = all_there || driven >= cfg_.episode_steps;
    }
    if (verbose && (step % 50 == 0 || step == cfg_.steps - 1))
      std::printf("  step %4d: window_loss %.4f\n", step, last);
    if (hist_on && windows > 0)
      line("{\"kind\":\"step\",\"step\":" + std::to_string(step + 1) +
           ",\"loss\":" + jnum(loss_sum / windows) + ",\"last_window_loss\":" + jnum(last) +
           ",\"lr\":" + jnum(last_lr_) + ",\"grad_norm\":{\"mean\":" + jnum(gn_sum / windows) +
           ",\"max\":" + jnum(gn_max) +
           ",\"clipped_frac\":" + jnum(static_cast<double>(clipped) / windows) + "}" +
           (rw ? ",\"world\":" + jstr(batch_worlds_.back()) : std::string()) + "}");
    if (checkpoints_on && ((step + 1) % every == 0 || step == cfg_.steps - 1))
      checkpoint(step + 1);
  }
  if (selecting)
    p_ = best; // end on the best checkpoint
  if (hist_on) {
    std::string rb;
    for (int r : rollbacks_)
      rb += (rb.empty() ? "" : ",") + std::to_string(r);
    std::string worlds_end;
    if (rw) {
      std::vector<std::string> trained;
      for (const std::string &id : batch_worlds_)
        if (std::find(trained.begin(), trained.end(), id) == trained.end())
          trained.push_back(id);
      worlds_end = ",\"worlds\":" + jstrs(trained);
    }
    line("{\"kind\":\"end\",\"selected_step\":" + std::to_string(selected_step_) +
         ",\"rollbacks\":[" + rb + "],\"episodes\":" + std::to_string(episodes_) +
         ",\"episodes_arrived\":" + std::to_string(episodes_arrived_) + worlds_end + "}");
    if (!hist.flush())
      throw std::runtime_error("cvc::nav::coef_trainer: cannot write " + cfg_.history_path);
  }
}

coef_mlp coef_trainer::to_coef_mlp() const {
  const int h = hidden_;
  std::vector<int> rows = {h, h, 3}, cols = {5, h, h};
  std::vector<std::uint32_t> act = {1, 1, 0};
  std::vector<std::vector<float>> w(3), b(3);
  for (int L = 0; L < 3; ++L) {
    w[L].assign(p_.begin() + off_w_[L], p_.begin() + off_w_[L] + lrows_[L] * lcols_[L]);
    b[L].assign(p_.begin() + off_b_[L], p_.begin() + off_b_[L] + lrows_[L]);
  }
  std::vector<float> ob = {bias_[0], bias_[1], bias_[2]};
  return coef_mlp::from_layers(5, 3, rows, cols, act, w, b, ob);
}

} // namespace nav
} // namespace cvc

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

// sim_world.cpp — see sim_world.h. The step() mirrors grl_snam/swarm.py Swarm.step:
// sense (gated) -> per-plane occupancy/field rebuild -> carrot FSM -> fused drive
// -> reached/park. Belief is M planes (shared M=1 / clustered / private M=N) via a
// per-agent map_id, exactly like the Python Swarm's grouped belief; sense_batch,
// sdf_sample and drive_step all take map_id, so the only per-plane bookkeeping is
// the M log-odds / occupancy / SDF blocks here.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/thread_pool.h>
#include <cvc/nav/belief_occupancy.h>
#include <cvc/nav/detail/seeded_draw.h>
#include <cvc/nav/grid_nav.h>
#include <cvc/nav/nav_units.h>
#include <cvc/nav/sim_world.h>
#include <cvc/nav/vehicle_plant.h>
#include <limits>
#include <new>
#include <random>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace cvc {
namespace nav {

namespace {

// An angle into (-pi, pi].
float wrap_angle(float a) {
  constexpr float kPi = 3.14159265358979f;
  a = std::fmod(a + kPi, 2.0f * kPi);
  if (a <= 0.0f)
    a += 2.0f * kPi;
  return a - kPi;
}

} // namespace

sim_world::sim_world(const config &cfg, const std::uint8_t *truth, const std::uint8_t *prior_occ,
                     coef_mlp model, const float *o, const float *goal, const float *color, int n,
                     const int *map_id, int n_planes)
    : cfg_(cfg), n_(n), rows_(cfg.rows), cols_(cfg.cols), model_(std::move(model)) {
  const long hw = static_cast<long>(rows_) * cols_;
  const char *prof = std::getenv("CVC_NAV_PROFILE");
  prof_.on = prof && prof[0] && prof[0] != '0';
  M_ = map_id ? std::max(1, n_planes) : 1;
  map_id_.assign(n, 0);
  if (map_id)
    for (int i = 0; i < n; ++i) {
      if (map_id[i] < 0 || map_id[i] >= M_)
        throw std::runtime_error("cvc::nav::sim_world: map_id out of range [0, n_planes)");
      map_id_[i] = map_id[i];
    }
  truth_.assign(truth, truth + hw);
  prior_.assign(prior_occ, prior_occ + hw);

  // M belief planes, each seeded from the prior map (log-odds saturated to +/-
  // l_clamp so to_occupancy(logodds) == prior_occ); they diverge as agents sense.
  const long Mhw = static_cast<long>(M_) * hw;
  logodds_.resize(Mhw);
  lastvis_.assign(Mhw, 0);
  everseen_.assign(Mhw, 0);
  for (int m = 0; m < M_; ++m)
    for (long i = 0; i < hw; ++i)
      logodds_[static_cast<long>(m) * hw + i] =
          prior_occ[i] ? static_cast<float>(cfg.l_clamp) : -static_cast<float>(cfg.l_clamp);
  version_.assign(M_, 0);
  raster_version_.assign(M_, 0);
  dyn_stamp_.assign(Mhw, -std::numeric_limits<double>::infinity());

  occ_.resize(Mhw);
  const unknown_policy pol =
      cfg.optimistic ? unknown_policy::optimistic : unknown_policy::pessimistic;
  for (int m = 0; m < M_; ++m)
    composite_occupancy(logodds_.data() + static_cast<long>(m) * hw, rows_, cols_, pol,
                        cfg.p_thresh, cfg.band, dyn_stamp_.data() + static_cast<long>(m) * hw, 0.0,
                        cfg.ttl_s, occ_.data() + static_cast<long>(m) * hw);
  field_.resize(static_cast<long>(M_) * 3 * hw);
  rebuild_all_fields();

  // SoA agent columns.
  o_.assign(o, o + 2 * n);
  goal_.assign(goal, goal + 2 * n);
  color_.assign(color, color + 3 * n);
  th_.resize(n);
  sp_.assign(n, 0.0f);
  stall_.assign(n, 0);
  mode_.assign(n, 0);
  turn_.assign(n, 1.0f);
  dhit_.assign(n, 0.0f);
  best_.resize(n);
  init_.resize(n);
  wall_entry_.assign(2 * n, 0.0f);
  we_valid_.assign(n, 0);
  tracking_.assign(n, 0);
  pos_hist_.assign(static_cast<long>(40) * 2 * n, 0.0f);
  hist_count_.assign(n, 0);
  parked_.assign(n, 0);
  reached_.assign(n, 0);
  active_.assign(n, 1);
  minclr_.assign(n, 1e30f); // no clearance measured until the first step()
  for (int i = 0; i < n; ++i) {
    const float dx = goal[2 * i] - o[2 * i], dy = goal[2 * i + 1] - o[2 * i + 1];
    th_[i] = std::atan2(dy, dx);
    const float d = std::sqrt(dx * dx + dy * dy);
    best_[i] = d;
    init_[i] = std::max(d, 1e-6f);
  }
  // Ids 1..n, and identity: no names or metadata, the secondary colour the primary.
  ids_.resize(n);
  for (int i = 0; i < n; ++i)
    ids_[i] = next_id_++;
  names_.assign(n, std::string());
  meta_.assign(n, {});
  color2_ = color_;
}

void sim_world::scatter_free(const config &cfg, const std::uint8_t *occ, int n, unsigned seed,
                             float *o, float *goal, float *color) {
  const long hw = static_cast<long>(cfg.rows) * cfg.cols;
  std::vector<int> free_cells;
  for (long i = 0; i < hw; ++i)
    if (!occ[i])
      free_cells.push_back(static_cast<int>(i));
  if (free_cells.empty())
    for (long i = 0; i < hw; ++i)
      free_cells.push_back(static_cast<int>(i));

  std::mt19937 rng(seed);
  std::uniform_real_distribution<float> col(0.2f, 1.0f);
  auto cell_to_on = [&](int cell, float &onx, float &ony) {
    const int r = cell / cfg.cols, c = cell % cfg.cols;
    const double x = cfg.min_x + (double)c / (cfg.cols - 1) * (cfg.max_x - cfg.min_x);
    const double y = cfg.min_y + (double)r / (cfg.rows - 1) * (cfg.max_y - cfg.min_y);
    onx = static_cast<float>((x - cfg.cx) * cfg.scale);
    ony = static_cast<float>((y - cfg.cy) * cfg.scale);
  };

  // Start/goal pools. `scattered` (default) draws both from every free cell.
  // `opposed` clusters starts into a band on the low-x edge and goals into the
  // high-x edge, so the swarm crosses the map instead of tangling in place; if a
  // band comes out empty (a degenerate/tiny map) it falls back to the full set.
  const std::vector<int> *starts = &free_cells;
  const std::vector<int> *goals = &free_cells;
  std::vector<int> start_band, goal_band;
  if (cfg.spawn_layout == config::spawn::opposed && cfg.cols > 1) {
    const int lo = static_cast<int>(cfg.cols * 0.30); // starts: outer ~30% low-x
    const int hi = static_cast<int>(cfg.cols * 0.70); // goals:  outer ~30% high-x
    for (int cell : free_cells) {
      const int c = cell % cfg.cols;
      if (c < lo)
        start_band.push_back(cell);
      else if (c >= hi)
        goal_band.push_back(cell);
    }
    if (!start_band.empty())
      starts = &start_band;
    if (!goal_band.empty())
      goals = &goal_band;
  }
  // The picks are detail::pick_below, the cells Linux and Windows always drew, on every standard
  // library (std::uniform_int_distribution's mapping is each library's own). The colours stay
  // std::uniform_real_distribution: one draw each everywhere, so the picks after them stay in step.
  const int n_starts = static_cast<int>(starts->size()), n_goals = static_cast<int>(goals->size());
  for (int i = 0; i < n; ++i) {
    cell_to_on((*starts)[detail::pick_below(rng, n_starts)], o[2 * i], o[2 * i + 1]);
    cell_to_on((*goals)[detail::pick_below(rng, n_goals)], goal[2 * i], goal[2 * i + 1]);
    color[3 * i] = col(rng);
    color[3 * i + 1] = col(rng);
    color[3 * i + 2] = col(rng);
  }
}

sim_world sim_world::from_occupancy(const config &cfg, const std::uint8_t *occ, coef_mlp model,
                                    int n, unsigned seed, belief_mode mode, int clusters) {
  std::vector<float> o(2 * n), goal(2 * n), color(3 * n);
  scatter_free(cfg, occ, n, seed, o.data(), goal.data(), color.data());
  if (mode == belief_mode::shared)
    return sim_world(cfg, occ, occ, std::move(model), o.data(), goal.data(), color.data(), n);

  std::vector<int> map_id(n, 0);
  int M = 1;
  if (mode == belief_mode::private_belief) {
    for (int i = 0; i < n; ++i)
      map_id[i] = i;
    M = n;
  } else { // clustered: k-means-lite on start positions, then densify labels
    const int K = std::max(1, std::min(clusters, n));
    std::mt19937 rng(seed + 1);
    std::vector<int> idx(n);
    for (int i = 0; i < n; ++i)
      idx[i] = i;
    // The first K of a written-out shuffle seed the centres: std::shuffle's algorithm is each
    // standard library's own, so it seeded other groups on Windows and macOS than on Linux.
    detail::seeded_shuffle(idx.begin(), idx.end(), rng);
    std::vector<float> cen(2 * K);
    for (int k = 0; k < K; ++k) {
      cen[2 * k] = o[2 * idx[k]];
      cen[2 * k + 1] = o[2 * idx[k] + 1];
    }
    for (int it = 0; it < 15; ++it) {
      for (int i = 0; i < n; ++i) {
        int bestk = 0;
        float bestd = std::numeric_limits<float>::infinity();
        for (int k = 0; k < K; ++k) {
          const float dx = o[2 * i] - cen[2 * k], dy = o[2 * i + 1] - cen[2 * k + 1];
          const float d = dx * dx + dy * dy;
          if (d < bestd) {
            bestd = d;
            bestk = k;
          }
        }
        map_id[i] = bestk;
      }
      std::vector<double> sx(K, 0), sy(K, 0);
      std::vector<int> cnt(K, 0);
      for (int i = 0; i < n; ++i) {
        sx[map_id[i]] += o[2 * i];
        sy[map_id[i]] += o[2 * i + 1];
        ++cnt[map_id[i]];
      }
      for (int k = 0; k < K; ++k)
        if (cnt[k]) {
          cen[2 * k] = static_cast<float>(sx[k] / cnt[k]);
          cen[2 * k + 1] = static_cast<float>(sy[k] / cnt[k]);
        }
    }
    // Densify to a gapless [0, M): a cluster may end up empty.
    std::vector<int> remap(K, -1);
    M = 0;
    for (int i = 0; i < n; ++i) {
      if (remap[map_id[i]] < 0)
        remap[map_id[i]] = M++;
      map_id[i] = remap[map_id[i]];
    }
  }
  return sim_world(cfg, occ, occ, std::move(model), o.data(), goal.data(), color.data(), n,
                   map_id.data(), M);
}

field_stack sim_world::field_view() const {
  field_stack fs;
  fs.data = field_.data();
  fs.M = M_;
  fs.H = rows_;
  fs.W = cols_;
  fs.mnx = cfg_.min_x;
  fs.mny = cfg_.min_y;
  fs.mxx = cfg_.max_x;
  fs.mxy = cfg_.max_y;
  fs.cx = cfg_.cx;
  fs.cy = cfg_.cy;
  fs.S = cfg_.scale;
  return fs;
}

void sim_world::rebuild_plane(int m) {
  const long hw = static_cast<long>(rows_) * cols_;
  // Build phi / normal_x / normal_y straight into plane m's [3,H,W] slice (no
  // temporary field + copy), then clip phi in place — AFTER the normals, which
  // build_sdf takes from the unclipped phi, exactly as before.
  float *fp = field_.data() + static_cast<long>(m) * 3 * hw;
  build_sdf(occ_.data() + static_cast<long>(m) * hw, rows_, cols_, cfg_.min_x, cfg_.min_y,
            cfg_.max_x, cfg_.max_y, cfg_.scale, fp, fp + hw, fp + 2 * hw);
  // _finalize_field: clip phi to +/- 2*region_n (region = bounds max_x).
  const float clip = static_cast<float>(2.0 * cfg_.max_x * cfg_.scale);
  for (long i = 0; i < hw; ++i)
    fp[i] = std::min(std::max(fp[i], -clip), clip);
}

void sim_world::rebuild_all_fields() {
  for (int m = 0; m < M_; ++m)
    rebuild_plane(m);
  ++field_ver_;
}

// The plant arm: the same controller, writing its command for the plant instead of
// integrating (veh_params::plant). Without a plant or terrain the drive reads cfg_.veh itself.
const veh_params &sim_world::drive_vehicle(veh_params &vplant, plant_drive &pdrive) {
  const bool own_veh = plant_ != nullptr || terrain_on_ || cfg_.stop_at_goal;
  if (!own_veh)
    return cfg_.veh;
  vplant = cfg_.veh;
  if (cfg_.stop_at_goal)
    vplant.stop_at = goal_.data(); // each agent comes to rest at its goal
  if (terrain_on_) {
    if (ter_cfg_.governors) {
      vplant.slope = &ter_slope_;
      vplant.gravity = static_cast<float>(ter_cfg_.gravity * cfg_.scale);
    }
    vplant.terrain = &ter_drive_; // the forces apply only with a weight; the slope feature reads it
  }
  if (plant_) {
    pdrive.latency = pl_latency_.data();
    pdrive.a_brake = pl_a_brake_.data();
    pdrive.steer_now = pl_steer_now_.data();
    pdrive.steer_rate = pl_steer_rate_.data();
    pdrive.max_steer = pl_max_steer_;
    pdrive.steer_cmd = pl_steer_cmd_.data();
    pdrive.accel_cmd = pl_accel_cmd_.data();
    pdrive.v_stop = pl_v_stop_.data();
    if (cfg_.plant_turns && pl_backing_.size() == static_cast<std::size_t>(n_))
      pdrive.backing = pl_backing_.data();
    if (cfg_.plant_give_way && pl_peer_.size() == static_cast<std::size_t>(4) * n_ &&
        pl_outline_.size() == static_cast<std::size_t>(3) * n_ &&
        pl_give_way_.size() == static_cast<std::size_t>(n_)) {
      pdrive.peers = pl_peer_.data();
      pdrive.outline = pl_outline_.data();
      pdrive.n_peers = n_;
      pdrive.give_way = pl_give_way_.data();
    }
    if (pl_mod_.tire_gain > 0.0f || pl_mod_.tip_gain > 0.0f)
      pdrive.gamma_scale = pl_gamma_scale_.data();
    if (pl_mod_.tip_gain > 0.0f)
      pdrive.hard_scale = pl_hard_scale_.data();
    vplant.plant = &pdrive;
    vplant.L_col = pl_L_.data();
    // Each vehicle's own envelope and size (plant_limits), where its plant gives them.
    if (pl_has_a_max_)
      vplant.a_max_col = pl_a_max_.data();
    if (pl_has_vmax_)
      vplant.vmax_col = pl_vmax_.data();
    if (pl_has_a_lat_)
      pdrive.a_lat = pl_a_lat_.data();
    if (pl_fp_) {
      vplant.n_body = kPlantDiscs;
      vplant.body_offsets = nullptr;
      vplant.body_offsets_col = pl_body_off_.data();
      vplant.body_rr_col = pl_body_rr_.data();
      vplant.body_gain = 1.0f / static_cast<float>(kPlantDiscs);
    }
  }
  return vplant;
}

float sim_world::tel_potential(const field_stack &f, const veh_params &v, const material_stack *ms,
                               int i) const {
  material_drive md;
  if (ms) {
    md.stack = ms;
    md.k_sharp = mat_cfg_.k_sharp;
    md.d_hat_m = mat_cfg_.d_hat_m;
  }
  const drive_telemetry &t = tel_[i];
  return drive_potential(f, o_[2 * i], o_[2 * i + 1], th_[i], carrot_[2 * i], carrot_[2 * i + 1], i,
                         map_id_.data(), v, t.alpha, t.beta, ms ? &md : nullptr, t.lam_soft,
                         t.lam_hard)
      .total();
}

void sim_world::step(int num_threads) {
  const long hw = static_cast<long>(rows_) * cols_;

  // Optional per-phase profiling (CVC_NAV_PROFILE=1 when the world was made): this world's
  // wall-time per phase, an averaged breakdown every 120 ticks. Zero behaviour change; the
  // clock reads are a few ns each.
  using clk = std::chrono::steady_clock;
  auto tphase = clk::now();
  const auto tstart = tphase;
  auto lap = [&](double &acc) {
    if (!prof_.on)
      return;
    const auto n = clk::now();
    acc += std::chrono::duration<double, std::milli>(n - tphase).count();
    tphase = n;
  };

  // ── THE PLANT (P4): each agent where the plant has it at the tick's start ──
  if (plant_) {
    plant_read();
    // The drive's view of the others (config::plant_give_way): a copy, as the drive writes o_.
    if (cfg_.plant_give_way && pl_peer_.size() == static_cast<std::size_t>(4) * n_)
      for (int i = 0; i < n_; ++i) {
        const plant_state &s = pl_start_[i];
        pl_peer_[4 * i] = s.x;
        pl_peer_[4 * i + 1] = s.y;
        pl_peer_[4 * i + 2] = s.heading;
        pl_peer_[4 * i + 3] = s.speed;
      }
  }

  // ── The telemetry's context work: U at each agent's pose with last tick's context (tel_'s
  // coefficients, its carrot, and the field and material planes before this tick's sense
  // rebuilds them); the drive below books the new context's U as drive_telemetry::potential ──
  tel_ctx_u_.clear();
  if (capture_tel_ && tel_prev_ && static_cast<int>(tel_.size()) == n_ &&
      carrot_.size() == static_cast<std::size_t>(2) * n_) {
    veh_params vprev;
    plant_drive pprev;
    const veh_params &vp = drive_vehicle(vprev, pprev);
    material_stack ms;
    if (mat_on_)
      ms = material_view();
    const field_stack f0 = field_view();
    tel_ctx_u_.resize(static_cast<std::size_t>(n_));
    for (int i = 0; i < n_; ++i)
      tel_ctx_u_[i] = tel_potential(f0, vp, mat_on_ ? &ms : nullptr, i);
  }

  if (!cfg_.freeze_sense && (gstep_ % cfg_.sense_every == 0)) {
    // ── SENSE (each agent into its own plane map_id[i]) ──
    std::vector<double> pos(2 * n_), head(n_), rng(n_), fov(n_);
    std::vector<int> nray(n_);
    for (int i = 0; i < n_; ++i) {
      pos[2 * i] = o_[2 * i] / cfg_.scale + cfg_.cx;
      pos[2 * i + 1] = o_[2 * i + 1] / cfg_.scale + cfg_.cy;
      head[i] = th_[i];
      rng[i] = cfg_.range_m;
      fov[i] = cfg_.fov_rad;
      nray[i] = cfg_.n_rays;
    }
    sense_agents ag;
    ag.pos = pos.data();
    ag.heading = head.data();
    ag.range_m = rng.data();
    ag.fov_rad = fov.data();
    ag.n_rays = nray.data();
    ag.agent_map = map_id_.data();
    ag.n = n_;
    belief_planes pl;
    pl.logodds = logodds_.data();
    pl.last_visible = lastvis_.data();
    pl.ever_seen = everseen_.data();
    pl.version = version_.data();
    pl.K = M_;
    std::vector<std::uint8_t> fov_changed(static_cast<std::size_t>(M_), 0);
    pl.fov_changed = fov_changed.data(); // ever_seen / last_visible dirty, per plane
    // Belief material: the material seen mask grows with the same rays (raycast), or with each
    // agent's range disc after the sense (disc). mat_changed[m]: plane m's mask grew.
    const bool mat_belief = mat_on_ && mat_belief_on_;
    std::vector<std::uint8_t> mat_changed(static_cast<std::size_t>(M_), 0);
    std::vector<double> mrange;
    if (mat_belief && mat_bp_.rule == seen_rule::raycast) {
      mrange.assign(static_cast<std::size_t>(n_), mat_bp_.material_range_m);
      ag.material_range_m = mrange.data();
      pl.material_seen = mat_seen_.data();
      pl.material_changed = mat_changed.data();
    }
    std::vector<std::int32_t> flips(n_);
    sense_batch(truth_.data(), rows_, cols_, cfg_.min_x, cfg_.min_y, cfg_.max_x, cfg_.max_y, ag,
                nullptr, 0, nullptr, 0, pl, cfg_.l_occ, cfg_.l_free, cfg_.l_clamp, flips.data(),
                num_threads, pool_, &sense_scratch_.v);
    if (mat_belief && mat_bp_.rule == seen_rule::disc) {
      const double R = mat_bp_.material_range_m > 0.0 ? mat_bp_.material_range_m : cfg_.range_m;
      for (int i = 0; i < n_; ++i)
        if (seen_disc(pos[2 * i], pos[2 * i + 1], R, rows_, cols_, cfg_.min_x, cfg_.min_y,
                      cfg_.max_x, cfg_.max_y,
                      mat_seen_.data() + static_cast<std::size_t>(map_id_[i]) * hw))
          mat_changed[map_id_[i]] = 1;
    }

    lap(prof_.sense);

    // ── REBUILD each plane whose planning surface changed ──
    const double t_now = gstep_ * static_cast<double>(cfg_.veh.dt);
    const unknown_policy pol =
        cfg_.optimistic ? unknown_policy::optimistic : unknown_policy::pessimistic;
    // Composite each plane's log-odds into an occupancy grid and, when its planning
    // surface actually changed, rebuild that plane's SDF/normals. The trigger is the
    // composited occupancy ALONE: rebuild_plane() is a pure function of occ_ plane m
    // (+ fixed cfg_ bounds/scale), so an unchanged occupancy would rebuild a
    // bit-identical field. version_[m] is deliberately NOT part of the trigger: it counts
    // log-odds sign flips (p crossing 0.5), which need not cross the planning threshold
    // (p_thresh / band / unknown policy) — e.g. a pessimistic plane whose phantom wall
    // decays to p in (0.35, 0.5) flips without changing occupancy. Rebuilding (and
    // bumping field_version) on such a flip was a full EDT pair for nothing, and a
    // spurious replan signal to field_version() consumers. Each plane m is
    // INDEPENDENT — it reads only its own log-odds/dyn-stamp/occ slice and writes only
    // its own occ_ and field_ slice — so the loop parallelizes cleanly across planes.
    // rebuild_plane() (two EDT passes over rows_*cols_) is the whole cost of step() once
    // vehicles are sensing (each with a private plane, M == N), and it is memory-bound,
    // so a borrowed pool over the planes is the single biggest win here. Each task owns
    // its own occ2 scratch; `changed[]`/`failed[]` are per-plane (disjoint writes) and
    // reduced after the fan-out.
    //
    // Exception safety: the task is noexcept — it catches any throw (realistically only
    // std::bad_alloc from occ2 / build_sdf under memory pressure) into failed[m] instead
    // of letting it escape. That matters because a throw out of a POOL WORKER would hit
    // its thread entry and std::terminate, and a throw out of the caller would unwind the
    // stack-allocated pool `job` while workers still reference it. parallel_for fully
    // drains before returning, so once it (or the serial loop) is done, no task is in
    // flight; we then surface an out-of-memory failure by throwing from the caller, which
    // unwinds cleanly exactly as the old serial loop did.
    std::vector<std::uint8_t> changed(static_cast<std::size_t>(M_), 0);
    std::vector<std::uint8_t> failed(static_cast<std::size_t>(M_), 0);
    auto composite_and_rebuild = [&](int m) noexcept {
      try {
        const long off = static_cast<long>(m) * hw;
        std::vector<std::uint8_t> occ2(hw);
        composite_occupancy(logodds_.data() + off, rows_, cols_, pol, cfg_.p_thresh, cfg_.band,
                            dyn_stamp_.data() + off, t_now, cfg_.ttl_s, occ2.data());
        if (terrain_on_ && ter_cfg_.block_infeasible) // infeasible slope plans as an obstacle
          for (long k = 0; k < hw; ++k)
            occ2[k] = static_cast<std::uint8_t>(occ2[k] | ter_.infeasible[k]);
        if (!std::equal(occ2.begin(), occ2.end(), occ_.begin() + off)) {
          std::copy(occ2.begin(), occ2.end(), occ_.begin() + off);
          changed[m] = 1; // occ_ plane m is written (even if the rebuild below throws)
          rebuild_plane(m);
        }
      } catch (...) {
        failed[m] = 1;
      }
    };
    if (pool_ && M_ > 1)
      pool_->parallel_for(M_, composite_and_rebuild);
    else
      for (int m = 0; m < M_; ++m)
        composite_and_rebuild(m);
    // One raster-version bump per plane whose published rasters changed this tick: its occupancy
    // (changed[m]) or its FoV masks (fov_changed[m]). Done before the failure check, so a plane
    // whose occ_ was written but whose rebuild then threw still reports the raster change.
    for (int m = 0; m < M_; ++m)
      if (changed[m] || fov_changed[m] || mat_changed[m])
        ++raster_version_[m];
    bool any = false;
    for (int m = 0; m < M_; ++m) {
      if (failed[m])
        throw std::bad_alloc(); // a plane's rebuild ran out of memory; propagate like the serial
                                // path
      if (changed[m])
        any = true;
    }
    if (any)
      ++field_ver_;

    // ── BELIEF MATERIAL: re-derive each plane whose mask grew or whose occupancy changed ──
    // At most once every mat_every_ sense ticks per plane; a change in between stays pending.
    // Planes are independent (each reads its own mask/occupancy, writes its own slices).
    if (mat_belief) {
      ++mat_sense_ticks_;
      std::vector<std::uint8_t> do_planes(static_cast<std::size_t>(M_), 0),
          do_gate(static_cast<std::size_t>(M_), 0);
      for (int m = 0; m < M_; ++m) {
        if (mat_changed[m])
          mat_dirty_[m] = 1;
        if (mat_changed[m] || changed[m])
          mat_gate_dirty_[m] = 1;
        if ((mat_dirty_[m] || mat_gate_dirty_[m]) &&
            mat_sense_ticks_ - mat_last_build_[m] >= mat_every_) {
          do_planes[m] = mat_dirty_[m];
          do_gate[m] = 1;
          mat_dirty_[m] = 0;
          mat_gate_dirty_[m] = 0;
          mat_last_build_[m] = mat_sense_ticks_;
        }
      }
      std::vector<std::uint8_t> mfailed(static_cast<std::size_t>(M_), 0);
      auto derive = [&](int m) noexcept {
        if (!do_planes[m] && !do_gate[m])
          return;
        try {
          derive_belief_material(m, do_planes[m] != 0, do_gate[m] != 0);
        } catch (...) {
          mfailed[m] = 1;
        }
      };
      if (pool_ && M_ > 1)
        pool_->parallel_for(M_, derive);
      else
        for (int m = 0; m < M_; ++m)
          derive(m);
      for (int m = 0; m < M_; ++m)
        if (mfailed[m])
          throw std::bad_alloc(); // as the occupancy rebuild above surfaces its failure
    }
    lap(prof_.rebuild);
    ++prof_.sense_ticks;
  }

  const field_stack fs = field_view();

  // ── SAMPLE at the start-of-tick pose (per-agent plane) for the carrot FSM ──
  std::vector<float> phi(n_), nrm(2 * n_);
  sdf_sample(fs, o_.data(), n_, map_id_.data(), phi.data(), nrm.data(), num_threads, pool_);
  lap(prof_.sdf);

  // park_hold on the kinematic arm: a parked agent's start of tick, before the FSM brakes it
  // its own way, to hold it from after the drive.
  std::vector<plant_state> hold_start;
  if (cfg_.park_hold && !plant_) {
    hold_start.resize(static_cast<std::size_t>(n_));
    for (int i = 0; i < n_; ++i)
      hold_start[i] = {o_[2 * i], o_[2 * i + 1], th_[i], sp_[i]};
  }

  // ── CARROT FSM ──
  fsm_state s;
  s.stall = stall_.data();
  s.mode = mode_.data();
  s.turn = turn_.data();
  s.dhit = dhit_.data();
  s.best = best_.data();
  s.wall_entry = wall_entry_.data();
  s.we_valid = we_valid_.data();
  s.tracking = tracking_.data();
  s.pos_hist = pos_hist_.data();
  s.hist_count = hist_count_.data();
  s.parked = parked_.data();
  s.active = active_.data();
  carrot_params cp;
  cp.reach_tol = cfg_.reach_tol;
  cp.a_max = cfg_.veh.a_max;
  cp.dt = cfg_.veh.dt;
  cp.progress_scale = cfg_.carrot_progress_scale;
  // carrot_ is a member so renderers can visualize each agent's live steering
  // target (carrots_world) — the FSM's output, not just its consequence.
  carrot_.assign(static_cast<std::size_t>(2) * n_, 0.0f);
  carrot_step(o_.data(), goal_.data(), th_.data(), sp_.data(), phi.data(), nrm.data(), s, n_, cp,
              carrot_.data(), num_threads, pool_);
  lap(prof_.carrot);

  // ── INTER-AGENT SEPARATION (optional) ──
  // Nudge each agent's carrot away from peers within sep_radius so a crowd
  // steers AROUND itself instead of driving through. Reactive and per-agent, so
  // it works in every belief mode (the shared-plane scale path can't stamp peers
  // per agent). Off unless the host opts in (sep_gain > 0); the neighbour query
  // is the one the squad uses (grid_nav.h neighbors_within_radius, a nanoflann k-d tree). The
  // foreign agents (set_foreign_agents) are peers here too, after the world's own in the tree.
  const int nf = static_cast<int>(foreign_.size() / 2);
  if (cfg_.sep_gain > 0.0f && cfg_.sep_radius > 0.0f && n_ > 0 && n_ + nf > 1) {
    // The pass-on-the-right look-ahead reaches further than the push (sep_side_radius).
    const float Rs = cfg_.sep_side > 0.0f ? std::max(cfg_.sep_radius, cfg_.sep_side_radius) : 0.0f;
    const int all = n_ + nf;
    std::vector<double> pw(static_cast<std::size_t>(2) * all);
    for (int i = 0; i < 2 * n_; ++i)
      pw[i] = o_[i]; // separation works in the normalized frame (o_/carrot_)
    for (int i = 0; i < 2 * nf; ++i)
      pw[2 * n_ + i] = foreign_[i];
    const neighbor_csr csr = neighbors_within_radius(pw.data(), all, std::max(cfg_.sep_radius, Rs));
    const float R = cfg_.sep_radius;
    for (int i = 0; i < n_; ++i) {
      float sx = 0.0f, sy = 0.0f;
      float side = 0.0f; // the strongest pass-on-the-right weight a peer ahead asks for
      // Its heading's cosine and sine, once: each peer's pass-on-the-right test reads them (a
      // crowd at a rally point has dozens of peers each).
      const float ch = Rs > 0.0f ? std::cos(th_[i]) : 0.0f;
      const float sh = Rs > 0.0f ? std::sin(th_[i]) : 0.0f;
      for (int k = csr.offsets[i]; k < csr.offsets[i + 1]; ++k) {
        const int j = csr.indices[k];
        const float jx = static_cast<float>(pw[2 * j]), jy = static_cast<float>(pw[2 * j + 1]);
        float dx = o_[2 * i] - jx, dy = o_[2 * i + 1] - jy;
        float d2 = dx * dx + dy * dy;
        if (d2 < 1e-10f) { // coincident: split deterministically by index
          dx = (i < j) ? 1.0f : -1.0f;
          dy = 0.0f;
          d2 = 1.0f;
        }
        const float d = std::sqrt(d2);
        float w = (R - d) / R; // 1 at contact -> 0 at the radius
        if (w < 0.0f)
          w = 0.0f;
        const float inv = w * w / d; // quadratic falloff along the unit separation dir
        sx += dx * inv;
        sy += dy * inv;
        // Passing on the right (sep_side): a peer ahead, within Rs and no further than R off this
        // agent's line, asks it to turn right. (dx, dy) point from the peer to this agent.
        if (Rs > 0.0f) {
          const float ahead = -(dx * ch + dy * sh), across = std::fabs(dx * sh - dy * ch);
          if (ahead > 0.0f && across < R && d < Rs)
            side = std::max(side, (Rs - d) / Rs);
        }
      }
      carrot_[2 * i] += cfg_.sep_gain * sx;
      carrot_[2 * i + 1] += cfg_.sep_gain * sy;
      // The turn: the carrot moved to the agent's right by sep_side * weight of its distance, so
      // two that meet head on both swing right and pass instead of only braking toward each other.
      if (side > 0.0f) {
        const float cx = carrot_[2 * i] - o_[2 * i], cy = carrot_[2 * i + 1] - o_[2 * i + 1];
        const float off = cfg_.sep_side * side * std::sqrt(cx * cx + cy * cy);
        carrot_[2 * i] += off * std::sin(th_[i]);
        carrot_[2 * i + 1] -= off * std::cos(th_[i]);
      }
    }
  }

  lap(prof_.sep);

  // ── YIELDING (optional): out of each other's way, from the intents each heard ──
  if (yield_cfg_.on() && n_ > 1)
    yield_tick(fs, num_threads);

  lap(prof_.yield);

  // ── MATERIAL GATE (optional): frame-wise witness per agent vs its own goal ──
  // The gate multiplies lam_soft ONLY; lam_hard is always on. Evaluated in
  // CONTINUOUS CELL coords (world computed in f32 like the Python n2w, then
  // widened) against the static gate surface (material hard | truth).
  if (mat_on_) {
    if (mat_cfg_.gate_enabled) {
      std::vector<double> pos_rc(static_cast<std::size_t>(2) * n_),
          goal_rc(static_cast<std::size_t>(2) * n_);
      const double sx = (cols_ - 1) / (cfg_.max_x - cfg_.min_x);
      const double sy = (rows_ - 1) / (cfg_.max_y - cfg_.min_y);
      for (int i = 0; i < n_; ++i) {
        const float wx = o_[2 * i] / static_cast<float>(cfg_.scale) + static_cast<float>(cfg_.cx);
        const float wy =
            o_[2 * i + 1] / static_cast<float>(cfg_.scale) + static_cast<float>(cfg_.cy);
        const float gwx =
            goal_[2 * i] / static_cast<float>(cfg_.scale) + static_cast<float>(cfg_.cx);
        const float gwy =
            goal_[2 * i + 1] / static_cast<float>(cfg_.scale) + static_cast<float>(cfg_.cy);
        pos_rc[2 * i] = (static_cast<double>(wy) - cfg_.min_y) * sy;
        pos_rc[2 * i + 1] = (static_cast<double>(wx) - cfg_.min_x) * sx;
        goal_rc[2 * i] = (static_cast<double>(gwy) - cfg_.min_y) * sy;
        goal_rc[2 * i + 1] = (static_cast<double>(gwx) - cfg_.min_x) * sx;
      }
      gate_params gp = mat_cfg_.gate;
      gp.hard_margin_m = mat_hard_margin_m_;
      std::vector<double> nom(n_), best(n_);
      std::vector<std::int32_t> cnt(n_);
      // Per-plane gate: risk/gate_hard/clear_m are [mat_planes_,H,W]; each agent
      // gates against its own material plane via map_id (nullptr => plane 0 in the
      // shared case). mat_risk_ is the contiguous channel-0 risk view.
      witness_gate_batch(mat_risk_.data(), mat_gate_hard_.data(), mat_clear_m_.data(), rows_, cols_,
                         pos_rc.data(), goal_rc.data(), n_, gp, mat_gate_active_.data(), nom.data(),
                         best.data(), cnt.data(), num_threads,
                         mat_planes_ > 1 ? map_id_.data() : nullptr);
    } else {
      // gate disabled => fail-OPEN: every agent is active, so lam_soft below is applied UNGATED
      // (always-on at full lam_soft), i.e. the gate factor is pinned to 1 in lam_soft_eff =
      // lam_soft * gate. This is intended (see material_config::gate_enabled) — NOT a way to
      // turn the soft force off (use lam_soft=0 / clear_material() for that). Do not "tidy" this
      // to 0: that would silently flip the documented contract to fail-closed.
      std::fill(mat_gate_active_.begin(), mat_gate_active_.end(), std::uint8_t(1));
    }
    for (int i = 0; i < n_; ++i) {
      // Apply the live authority scale to the FIXED lam here so a no-net run scales too; the drive
      // applies the same scale to a lam-head net's LEARNED lam (see material_drive.lam_soft_scale).
      mat_lam_soft_[i] = (mat_gate_active_[i] ? mat_cfg_.lam_soft : 0.0f) * mat_cfg_.lam_soft_scale;
      mat_lam_hard_[i] = mat_cfg_.lam_hard * mat_cfg_.lam_hard_scale;
    }
  }

  lap(prof_.gate);

  // Braking for people on the kinematic arm (people_brake): the agents' start of tick, to brake
  // from after the drive has moved them its own way.
  const bool people_on = people_cfg_.on && people_.size() >= 2 && n_ > 0;
  std::vector<plant_state> people_start;
  if (people_on && !plant_) {
    people_start.resize(static_cast<std::size_t>(n_));
    for (int i = 0; i < n_; ++i)
      people_start[i] = {o_[2 * i], o_[2 * i + 1], th_[i], sp_[i]};
  }

  // override_command on the kinematic arm: the agents' start of tick, to integrate from after
  // the drive has moved them its own way.
  std::vector<plant_state> ov_start;
  if (ov_any_ && !plant_) {
    ov_start.resize(static_cast<std::size_t>(n_));
    for (int i = 0; i < n_; ++i)
      if (ov_on_[i])
        ov_start[i] = {o_[2 * i], o_[2 * i + 1], th_[i], sp_[i]};
  }

  // ── DRIVE (fused sample -> coef_feats -> coef_mlp -> bicycle, per-agent plane) ──
  // minclr_ is a member (not a discarded local) so min_clearance() can expose it.
  minclr_.resize(n_);
  // Opt-in drive-telemetry capture: null telp (default) => the drive_step* tel arg is null and the
  // tick is byte-identical to before this feature; when on, tel_ is sized [n] and each drive fills
  // it.
  drive_telemetry *telp = nullptr;
  if (capture_tel_) {
    if (static_cast<int>(tel_.size()) != n_)
      tel_.assign(n_, {});
    telp = tel_.data();
  }
  veh_params vplant;
  plant_drive pdrive;
  const veh_params &vv = drive_vehicle(vplant, pdrive);
  // The telemetry's books read U against this tick's field and material planes.
  material_stack tel_ms;
  const material_stack *tel_mat = nullptr;
  if (telp && mat_on_) {
    tel_ms = material_view();
    tel_mat = &tel_ms;
  }
  if (!policy_of_.empty()) {
    // A policy per agent (set_policy): each policy's agents as one batch, one rollout for all.
    std::vector<const coef_mlp *> models{&model_};
    for (const policy_entry &e : policies_)
      models.push_back(e.model.get());
    coef_policies cp;
    cp.models = models.data();
    cp.count = static_cast<int>(models.size());
    cp.policy_of = policy_of_.data();
    material_stack ms;
    material_drive md;
    if (mat_on_) {
      ms = material_view();
      md.stack = &ms;
      md.lam_soft = mat_lam_soft_.data();
      md.lam_hard = mat_lam_hard_.data();
      md.k_sharp = mat_cfg_.k_sharp;
      md.d_hat_m = mat_cfg_.d_hat_m;
      md.lam_soft_scale = mat_cfg_.lam_soft_scale;
      md.lam_hard_scale = mat_cfg_.lam_hard_scale;
    }
    drive_step_policies(fs, o_.data(), th_.data(), sp_.data(), carrot_.data(), cp, n_,
                        map_id_.data(), vv, mat_on_ ? &md : nullptr, ext_.sample ? &ext_ : nullptr,
                        minclr_.data(), num_threads, pool_, telp);
  } else if (mat_on_) {
    const material_stack ms = material_view();
    material_drive md;
    md.stack = &ms;
    md.lam_soft = mat_lam_soft_.data();
    md.lam_hard = mat_lam_hard_.data();
    md.k_sharp = mat_cfg_.k_sharp;
    md.d_hat_m = mat_cfg_.d_hat_m;
    // The learned-lam path (a lam-head net) overwrites lam_soft/lam_hard with the net's per-agent
    // output; carry the live authority scale so the drive multiplies THAT learned lam, keeping the
    // force-bias slider effective with a trained policy (the fixed columns above are already
    // scaled).
    md.lam_soft_scale = mat_cfg_.lam_soft_scale;
    md.lam_hard_scale = mat_cfg_.lam_hard_scale;
    if (ext_.sample) {
      // BOTH a material stack and an external force are attached — fuse them so the learned
      // grip/risk policy AND the ext force drive the same tick, instead of material
      // silently overriding ext. drive_step_material_ext == drive_step_material with the ext force
      // also summed into the accumulator + steering bias.
      drive_step_material_ext(fs, o_.data(), th_.data(), sp_.data(), carrot_.data(), model_, n_,
                              map_id_.data(), vv, md, ext_, minclr_.data(), num_threads, telp);
    } else {
      drive_step_material(fs, o_.data(), th_.data(), sp_.data(), carrot_.data(), model_, n_,
                          map_id_.data(), vv, md, minclr_.data(), num_threads, telp);
    }
  } else if (ext_.sample) {
    // External force channel (e.g. a downstream layer's own force) summed into the
    // drive via the sanctioned ext_force port. Byte-identical to drive_step when
    // ext_.sample is null (so this branch is only taken when a force is set).
    drive_step_ext(fs, o_.data(), th_.data(), sp_.data(), carrot_.data(), model_, n_,
                   map_id_.data(), vv, ext_, minclr_.data(), num_threads, telp);
  } else {
    drive_step(fs, o_.data(), th_.data(), sp_.data(), carrot_.data(), model_, n_, map_id_.data(),
               vv, minclr_.data(), num_threads, pool_, telp);
  }

  // The telemetry's books: U where the drive left each agent (on a plant, where the plant does,
  // below), before override_command and min_gap move it (projection_work).
  std::vector<float> tel_u_moved;
  const auto tel_book_moved = [&] {
    tel_u_moved.resize(static_cast<std::size_t>(n_));
    for (int i = 0; i < n_; ++i)
      tel_u_moved[i] = tel_potential(fs, vv, tel_mat, i);
  };
  if (telp && !plant_)
    tel_book_moved();

  // ── override_command: the caller's command in place of the drive's, for this tick ──
  if (ov_any_) {
    // The caller's acceleration is held to the speeds the drive's command is held to: the agent's
    // top speed (vmax, on a plant the lower of the plant's and nav's) and, with the risk
    // governor, its cap (risk_speed_cap). A route follower commands the vehicle in the drive's
    // place at its own route speed: without this a Humvee on a route drove past nav's vmax, and
    // along a sidehill at full throttle with the governor on.
    material_stack ov_ms;
    const material_stack *ov_mat = nullptr;
    if (vv.risk_governor && mat_on_) {
      ov_ms = material_view();
      ov_mat = &ov_ms;
    }
    const auto speed_hold = [&](int i, float acc, const plant_state &s, float vmax_i, float a_b,
                                float tau) {
      const float sgn = s.speed >= 0.0f ? 1.0f : -1.0f;
      float cap = vmax_i;
      if (vv.risk_governor) {
        const int plane = (ov_mat && ov_mat->M > 1) ? map_id_[i] : 0;
        cap = std::min(
            cap, risk_speed_cap(vv, ov_mat, plane, s.x, s.y, s.heading, sgn, vmax_i, a_b, tau));
      }
      const float dt = cfg_.veh.dt;
      if (s.speed >= 0.0f)
        return std::min(acc, std::max((cap - s.speed) / dt, -a_b));
      return std::max(acc, std::min((-cap - s.speed) / dt, a_b));
    };
    for (int i = 0; i < n_; ++i) {
      if (!ov_on_[i])
        continue;
      const float L = cfg_.veh.L_col ? cfg_.veh.L_col[i] : cfg_.veh.L;
      float lock = cfg_.veh.delta_max;
      if (plant_ && pl_max_steer_ > 0.0f)
        lock = std::min(lock, pl_max_steer_);
      // A weight below 1 (plant only) blends with the drive's command; a parked agent's is its
      // park brake, as the plant step below would command it.
      const float w = ov_weight_[i];
      float accel_cmd = ov_accel_[i];
      float steer_cmd = ov_steer_[i];
      if (plant_ && w < 1.0f) {
        float drive_accel = pl_accel_cmd_[i];
        if (parked_[i]) {
          const float a_b = pl_a_brake_[i] > 0.0f ? pl_a_brake_[i] : pl_a_max_[i];
          drive_accel = std::min(std::max(-pl_start_[i].speed / cfg_.veh.dt, -a_b), pl_a_max_[i]);
        }
        steer_cmd = (1.0f - w) * pl_steer_cmd_[i] + w * steer_cmd;
        accel_cmd = (1.0f - w) * drive_accel + w * accel_cmd;
      }
      // Yielding on an override: pure pursuit's correction toward the agent's shift, forward only.
      if (yield_cfg_.on() && yield_cfg_.steer_overrides &&
          yield_need_.size() == static_cast<std::size_t>(2) * n_) {
        const std::size_t need_n = static_cast<std::size_t>(2) * n_;
        const float nx = yield_need_[2 * i], ny = yield_need_[2 * i + 1];
        const float h = plant_ ? th_[i] : ov_start[i].heading;
        const float v = plant_ ? sp_[i] : ov_start[i].speed;
        // Forward: moving ahead, or about to (its own accel, or the creep yield_accel adds).
        const float out = yield_out_.size() == need_n
                              ? std::hypot(yield_out_[2 * i], yield_out_[2 * i + 1])
                              : 0.0f;
        const float creep_need = yield_cfg_.creep_need > 0.0f ? yield_cfg_.creep_need : cfg_.veh.rr;
        const bool forward = v > 1e-3f || accel_cmd >= -1e-6f ||
                             (yield_cfg_.creep_speed > 0.0f && out >= creep_need);
        if ((nx != 0.0f || ny != 0.0f) && v >= 0.0f && forward) {
          const float C = yield_cfg_.clearance > 0.0f ? yield_cfg_.clearance : 3.0f * cfg_.veh.rr;
          const float nd = yield_cfg_.near_dist > 0.0f ? yield_cfg_.near_dist : 4.0f * C;
          const float d = std::min(std::max(std::fabs(v) * yield_cfg_.steer_look_s, 2.0f * C),
                                   std::max(nd, 2.0f * C));
          const float y = -std::sin(h) * nx + std::cos(h) * ny;
          steer_cmd += std::atan(2.0f * L * y / (d * d));
        }
      }
      const float steer = std::min(std::max(steer_cmd, -lock), lock);
      if (plant_) {
        pl_steer_cmd_[i] = steer;
        const float a_b = pl_a_brake_[i] > 0.0f ? pl_a_brake_[i] : pl_a_max_[i];
        pl_accel_cmd_[i] = speed_hold(i, accel_cmd, pl_start_[i], pl_vmax_[i], a_b, pl_latency_[i]);
        parked_[i] = 0;
      } else {
        const float vmax_i = cfg_.veh.vmax_col ? cfg_.veh.vmax_col[i] : cfg_.veh.vmax;
        const float a_max_i = cfg_.veh.a_max_col ? cfg_.veh.a_max_col[i] : cfg_.veh.a_max;
        const float sp_min = cfg_.veh.allow_reverse ? -0.25f * vmax_i : 0.0f;
        // The top speed and the risk governor's hold, then the yielding's caps on what it leaves.
        const float acc = yield_accel(i, ov_start[i].speed,
                                      speed_hold(i, accel_cmd, ov_start[i], vmax_i, a_max_i, 0.0f));
        const plant_state s = kinematic_step(ov_start[i], steer, acc, L, cfg_.veh.dt,
                                             std::max(1, cfg_.veh.nsub), sp_min, vmax_i);
        o_[2 * i] = s.x;
        o_[2 * i + 1] = s.y;
        th_[i] = s.heading;
        sp_[i] = s.speed;
      }
    }
  }

  // ── PEOPLE IN THE WAY (people_brake): an agent the drive drives brakes for a person in its
  // lane ahead within its stopping distance, keeping the drive's steering ──
  if (people_on) {
    people_braked_.assign(static_cast<std::size_t>(n_), 0);
    const float dt = cfg_.veh.dt;
    const int np = static_cast<int>(people_.size() / 2);
    for (int i = 0; i < n_; ++i) {
      if ((ov_any_ && ov_on_[i]) || parked_[i])
        continue;
      const plant_state s0 = plant_ ? pl_start_[i] : people_start[i];
      const float v = s0.speed;
      if (v < 0.0f)
        continue; // backing up: not toward what is ahead
      const float L = cfg_.veh.L_col ? cfg_.veh.L_col[i] : cfg_.veh.L;
      const float rr = cfg_.veh.rr_col ? cfg_.veh.rr_col[i] : cfg_.veh.rr;
      const float a_max_i = cfg_.veh.a_max_col ? cfg_.veh.a_max_col[i] : cfg_.veh.a_max;
      const float a_b = plant_ ? (pl_a_brake_[i] > 0.0f ? pl_a_brake_[i] : pl_a_max_[i]) : a_max_i;
      if (!(a_b > 0.0f))
        continue;
      const float t_stop = people_cfg_.reaction_s + v / a_b;
      const float reach = v * people_cfg_.reaction_s + v * v / (2.0f * a_b) + people_cfg_.gap;
      const float lane = rr + people_cfg_.person_r + people_cfg_.person_speed * t_stop;
      const float front = L + rr;
      const float ch = std::cos(s0.heading), sh = std::sin(s0.heading);
      float nearest = -1.0f; // the gap to the nearest person in the lane within reach
      for (int j = 0; j < np; ++j) {
        const float dx = people_[2 * j] - s0.x, dy = people_[2 * j + 1] - s0.y;
        const float ahead = dx * ch + dy * sh, across = std::fabs(dy * ch - dx * sh);
        if (ahead <= 0.0f || across >= lane)
          continue;
        const float gap = std::max(0.0f, ahead - front - people_cfg_.person_r);
        if (gap < reach && (nearest < 0.0f || gap < nearest))
          nearest = gap;
      }
      if (nearest < 0.0f)
        continue;
      // As hard as stopping `gap` short of the person needs, up to its braking; a stop held.
      const float room = nearest - people_cfg_.gap;
      const float need = room > 1e-4f ? v * v / (2.0f * room) : a_b;
      const float brake = -std::min(std::min(need, a_b), v / dt);
      people_braked_[i] = 1;
      if (plant_) {
        pl_accel_cmd_[i] = std::min(pl_accel_cmd_[i], brake);
        continue;
      }
      // The kinematic arm: the tick again from its start, at the drive's turn (the steer its
      // heading change took at its mean speed) and the brake in place of its acceleration.
      const float vmax_i = cfg_.veh.vmax_col ? cfg_.veh.vmax_col[i] : cfg_.veh.vmax;
      const float sp_min = cfg_.veh.allow_reverse ? -0.25f * vmax_i : 0.0f;
      const float turned = std::remainder(th_[i] - s0.heading, 6.283185307179586f);
      const float mean_v = 0.5f * (v + sp_[i]);
      float steer = 0.0f;
      if (std::fabs(mean_v) > 1e-5f && L > 0.0f)
        steer = std::atan(L * turned / (mean_v * dt));
      steer = std::min(std::max(steer, -cfg_.veh.delta_max), cfg_.veh.delta_max);
      const float acc = std::min(brake, (sp_[i] - v) / dt);
      const plant_state s1 =
          kinematic_step(s0, steer, acc, L, dt, std::max(1, cfg_.veh.nsub), sp_min, vmax_i);
      o_[2 * i] = s1.x;
      o_[2 * i + 1] = s1.y;
      th_[i] = s1.heading;
      sp_[i] = s1.speed;
    }
  } else if (!people_braked_.empty()) {
    people_braked_.clear();
  }

  // ── park_hold (kinematic arm): a parked agent brakes to a stop at a_max and holds, straight
  // ahead, in place of the drive's move (an override's command still takes its tick) ──
  if (!hold_start.empty()) {
    const float dt = cfg_.veh.dt;
    for (int i = 0; i < n_; ++i) {
      if (!parked_[i] || (ov_any_ && ov_on_[i]))
        continue;
      const plant_state &s0 = hold_start[i];
      const float L = cfg_.veh.L_col ? cfg_.veh.L_col[i] : cfg_.veh.L;
      const float vmax_i = cfg_.veh.vmax_col ? cfg_.veh.vmax_col[i] : cfg_.veh.vmax;
      const float a_max_i = cfg_.veh.a_max_col ? cfg_.veh.a_max_col[i] : cfg_.veh.a_max;
      const float sp_min = cfg_.veh.allow_reverse ? -0.25f * vmax_i : 0.0f;
      const float acc = std::min(std::max(-s0.speed / dt, -a_max_i), a_max_i);
      const plant_state s1 =
          kinematic_step(s0, 0.0f, acc, L, dt, std::max(1, cfg_.veh.nsub), sp_min, vmax_i);
      o_[2 * i] = s1.x;
      o_[2 * i + 1] = s1.y;
      th_[i] = s1.heading;
      sp_[i] = s1.speed;
    }
  }

  // ── THE PLANT: command, advance one tick, read back, and measure the drift ──
  if (plant_) {
    const float dt = cfg_.veh.dt;
    for (int i = 0; i < n_; ++i) {
      if (parked_[i] && !pl_backing_.empty())
        pl_backing_[i] = 0; // a parked one's tight turn is over
      if (parked_[i] && !pl_give_way_.empty())
        pl_give_way_[i] = give_way_state{}; // and its giving way
      if (parked_[i] && !(ov_any_ && ov_on_[i])) {
        // Parked: brake to a stop within the tick, at most at what the vehicle's brakes achieve
        // (plant_limits::a_brake; a_max without one), then hold. At a_max (2 m/s^2 on the
        // Humvee) a vehicle arriving at 7 m/s rolled ~12 m on, well past its reach_tol.
        const float a_max_i = pl_a_max_[i];
        const float a_b = pl_a_brake_[i] > 0.0f ? pl_a_brake_[i] : a_max_i;
        const float sp0 = pl_start_[i].speed;
        pl_accel_cmd_[i] = std::min(std::max(-sp0 / dt, -a_b), a_max_i);
      }
      pl_accel_cmd_[i] = yield_accel(i, pl_start_[i].speed, pl_accel_cmd_[i]);
      plant_->command(i, pl_steer_cmd_[i], pl_accel_cmd_[i]);
    }
    plant_->advance();
    const int ref_nsub = std::max(1, plant_->reference_substeps());
    for (int i = 0; i < n_; ++i) {
      const plant_state s1 = plant_->state(i);
      const plant_state &s0 = pl_start_[i];
      const float vmax_i = pl_vmax_[i];
      const float sp_min = cfg_.veh.allow_reverse ? -0.25f * vmax_i : 0.0f;
      const plant_state ref = kinematic_step(s0, pl_steer_cmd_[i], pl_accel_cmd_[i], pl_L_[i], dt,
                                             ref_nsub, sp_min, vmax_i);
      const float th1 = s0.heading + wrap_angle(s1.heading - s0.heading);
      drift_sample d;
      d.position = std::hypot(s1.x - ref.x, s1.y - ref.y);
      d.heading = wrap_angle(th1 - ref.heading);
      d.speed = s1.speed - ref.speed;
      d.a_lateral = std::fabs(ref.speed * ref.speed * std::tan(pl_steer_cmd_[i]) / pl_L_[i]);
      d.stop_speed = pl_v_stop_[i];
      pl_drift_[i] = d;
      plant_->report_drift(i, d);
      o_[2 * i] = s1.x;
      o_[2 * i + 1] = s1.y;
      th_[i] = th1;
      sp_[i] = s1.speed;
      pl_steer_now_[i] = s1.steer;
    }
    // One held at rest by another vehicle, or giving way to it, is not stalled at a wall: the
    // carrot FSM's stall count holds and its best distance is where it is, so it does not set off
    // along a wall once it has waited (or backed off) for 70 ticks.
    if (cfg_.plant_give_way && pl_give_way_.size() == static_cast<std::size_t>(n_))
      for (int i = 0; i < n_; ++i)
        if (pl_give_way_[i].held) {
          stall_[i] = 0;
          best_[i] = std::hypot(goal_[2 * i] - o_[2 * i], goal_[2 * i + 1] - o_[2 * i + 1]);
        }
    // What the plant measured of each vehicle over the tick, for the plant ledger.
    if (plant_->tracks_samples()) {
      pl_sample_.resize(static_cast<std::size_t>(n_));
      for (int i = 0; i < n_; ++i)
        pl_sample_[i] = plant_->sample(i);
    } else {
      pl_sample_.clear();
    }
    if (telp)
      tel_book_moved();
  }

  lap(prof_.drive);

  // ── HARD DE-OVERLAP (optional; cfg_.min_gap > 0) ──
  // The soft sep_radius/sep_gain above only nudge the carrot, so a forced convergence (a
  // turn-around, or a goal that moves behind the column) can still leave vehicles visibly
  // interpenetrating. This position-level relaxation runs AFTER the drive and pushes any two
  // active agents whose centres are within min_gap apart to exactly min_gap. It is pairwise and
  // self-excluding; a push that would land an agent in a truth-occupied cell is skipped, so a
  // vehicle is never shoved into a building. A few sweeps converge a short column.
  if (!plant_ && cfg_.min_gap > 0.0f && n_ > 1) { // a plant's bodies collide instead
    const double mind = cfg_.min_gap, mind2 = mind * mind;
    const double invsx = (cfg_.max_x > cfg_.min_x) ? (cols_ - 1) / (cfg_.max_x - cfg_.min_x) : 0.0;
    const double invsy = (cfg_.max_y > cfg_.min_y) ? (rows_ - 1) / (cfg_.max_y - cfg_.min_y) : 0.0;
    auto blocked = [&](double onx, double ony) -> bool {
      const double wx = onx / cfg_.scale + cfg_.cx, wy = ony / cfg_.scale + cfg_.cy;
      const long c = std::lround((wx - cfg_.min_x) * invsx),
                 r = std::lround((wy - cfg_.min_y) * invsy);
      if (r < 0 || c < 0 || r >= rows_ || c >= cols_)
        return true; // off-grid: treat as blocked so we never push agents out of the world
      return truth_[r * cols_ + c] != 0;
    };
    const bool all = cfg_.min_gap_parked; // the agents at rest too
    // The point each agent's gap is measured from: min_gap_ahead along its heading (a vehicle's
    // middle, ahead of the rear axle its position is), 0: its position. The headings do not
    // change here, so each agent's offset is taken once: the pairs below would otherwise take a
    // cosine and a sine for each of their two agents, n^2 / 2 pairs a sweep (at 240 agents most
    // of the tick, and the most of a frame in a browser).
    const double ahead = cfg_.min_gap_ahead;
    std::vector<double> off;
    if (ahead != 0.0) {
      off.resize(static_cast<std::size_t>(2) * n_);
      for (int k = 0; k < n_; ++k) {
        off[2 * k] = ahead * std::cos(th_[k]);
        off[2 * k + 1] = ahead * std::sin(th_[k]);
      }
    }
    auto ax = [&](int k) { return ahead != 0.0 ? off[2 * k] : 0.0; };
    auto ay = [&](int k) { return ahead != 0.0 ? off[2 * k + 1] : 0.0; };
    for (int it = 0; it < cfg_.min_gap_iters; ++it) {
      bool moved = false;
      for (int i = 0; i < n_; ++i) {
        if (!all && !active_[i])
          continue;
        for (int j = i + 1; j < n_; ++j) {
          if (!all && !active_[j])
            continue;
          double dx = (o_[2 * j] + ax(j)) - (o_[2 * i] + ax(i)),
                 dy = (o_[2 * j + 1] + ay(j)) - (o_[2 * i + 1] + ay(i));
          double d2 = dx * dx + dy * dy;
          if (d2 >= mind2)
            continue;
          double d = std::sqrt(d2), ux, uy;
          if (d > 1e-9) {
            ux = dx / d;
            uy = dy / d;
          } else { // exactly coincident: separate along a deterministic, index-derived axis
            const double a = 0.7853981633974483 * ((i + j) & 3);
            ux = std::cos(a);
            uy = std::sin(a);
          }
          const double gap = mind - d;
          const double hix = o_[2 * i] - ux * (0.5 * gap), hiy = o_[2 * i + 1] - uy * (0.5 * gap);
          const double hjx = o_[2 * j] + ux * (0.5 * gap), hjy = o_[2 * j + 1] + uy * (0.5 * gap);
          const bool iOk = !blocked(hix, hiy), jOk = !blocked(hjx, hjy);
          if (iOk && jOk) { // split the correction between the pair
            o_[2 * i] = hix;
            o_[2 * i + 1] = hiy;
            o_[2 * j] = hjx;
            o_[2 * j + 1] = hjy;
            moved = true;
          } else if (jOk) { // i is wall-pinned -> move j the full gap
            const double njx = o_[2 * i] + ax(i) + ux * mind - ax(j),
                         njy = o_[2 * i + 1] + ay(i) + uy * mind - ay(j);
            if (!blocked(njx, njy)) {
              o_[2 * j] = njx;
              o_[2 * j + 1] = njy;
              moved = true;
            }
          } else if (iOk) { // j is wall-pinned -> move i the full gap
            const double nix = o_[2 * j] + ax(j) - ux * mind - ax(i),
                         niy = o_[2 * j + 1] + ay(j) - uy * mind - ay(i);
            if (!blocked(nix, niy)) {
              o_[2 * i] = nix;
              o_[2 * i + 1] = niy;
              moved = true;
            }
          } // else: both pinned by walls -> leave (rare; the drive relaxes it next tick)
        }
      }
      if (!moved)
        break;
    }
  }
  lap(prof_.overlap);

  // ── The telemetry's books against U (drive_telemetry): where the tick ends, what moved the
  // agents after the drive, and the context's change since last tick ──
  if (telp) {
    const bool had_ctx = tel_ctx_u_.size() == static_cast<std::size_t>(n_);
    for (int i = 0; i < n_; ++i) {
      drive_telemetry &t = tel_[i];
      t.potential_end = tel_potential(fs, vv, tel_mat, i);
      t.projection_work = t.potential_end - tel_u_moved[i];
      t.context_work = had_ctx ? t.potential - tel_ctx_u_[i] : 0.0f;
    }
    tel_prev_ = true;
  }

  // ── TERRAIN: the ticks a footprint touched an infeasible cell ──
  if (terrain_on_) {
    st_entries_.assign(n_, 0);
    for (int i = 0; i < n_; ++i) {
      const float ox = o_[2 * i], oy = o_[2 * i + 1];
      bool hit = infeasible_at(ox, oy);
      if (plant_ && pl_fp_)
        for (int b = 0; b < kPlantDiscs && !hit; ++b) {
          const float off = pl_body_off_[static_cast<std::size_t>(kPlantDiscs) * i + b];
          hit = infeasible_at(ox + off * std::cos(th_[i]), oy + off * std::sin(th_[i]));
        }
      else if (cfg_.veh.n_body > 0 && cfg_.veh.body_offsets)
        for (int b = 0; b < cfg_.veh.n_body && !hit; ++b) {
          const float off = cfg_.veh.body_offsets[b];
          hit = infeasible_at(ox + off * std::cos(th_[i]), oy + off * std::sin(th_[i]));
        }
      if (hit) {
        ++ter_entries_[i];
        st_entries_[i] = 1;
      }
    }
  }

  // ── METRICS + REACHED/PARK (single-goal) ──
  for (int i = 0; i < n_; ++i) {
    const float dx = goal_[2 * i] - o_[2 * i], dy = goal_[2 * i + 1] - o_[2 * i + 1];
    const float dg = std::sqrt(dx * dx + dy * dy);
    const bool r = dg < cfg_.reach_tol;
    reached_[i] = r ? 1 : 0;
    if (r && !parked_[i] && active_[i] && !(ov_any_ && ov_on_[i]))
      parked_[i] = 1;
  }
  if (ov_any_) {
    std::fill(ov_on_.begin(), ov_on_.end(), 0);
    ov_any_ = false;
  }
  ++gstep_;

  // ── base nav_stats fold (opt-in internal collector; pure C++, no Python) ──
  // Everything the collector reads is final here: o_/th_/sp_ are post-drive AND
  // post hard-de-overlap, mode_ is the FSM output, reached_ was just set, and
  // minclr_ was filled by the drive. snapshot() gives the world-metre arrays;
  // clearance must be METRES-double (min_clearance_world / scale), not the raw
  // normalized minclr_.
  if (stats_.v) {
    // The feed's scratch follows the agent count (add_agent, remove_agent).
    st_pos_.resize(static_cast<std::size_t>(2) * n_);
    st_head_.resize(n_);
    st_spd_.resize(n_);
    st_mode_.resize(n_);
    st_reached_.resize(n_);
    st_clr_.resize(n_, 1e30f);
    st_clr_d_.resize(n_, 1e30);
    snapshot(st_pos_.data(), st_head_.data(), st_spd_.data(), st_mode_.data(), st_reached_.data());
    min_clearance_world(st_clr_.data()); // world metres, 1e29 sentinel preserved
    for (int i = 0; i < n_; ++i)
      st_clr_d_[i] = static_cast<double>(st_clr_[i]);
    // Terrain feeds its infeasible-slope entries.
    st_smp_.slope_entries = terrain_on_ ? st_entries_.data() : nullptr;
    // A plant that measures energy feeds it (and its static contacts) to the collector.
    st_smp_.energy_step_J = nullptr;
    st_smp_.static_contacts = nullptr;
    if (plant_ && plant_->tracks_energy()) {
      st_energy_.resize(n_);
      st_contacts_.resize(n_);
      for (int i = 0; i < n_; ++i) {
        st_energy_[i] = plant_->energy_step(i);
        st_contacts_[i] = plant_->static_contacts_step(i);
      }
      st_smp_.energy_step_J = st_energy_.data();
      st_smp_.static_contacts = st_contacts_.data();
    }
    // A plant that measures its vehicles feeds the plant ledger.
    st_smp_.plant = plant_samples();
    // A coph_driver feeds the CoPH ledger (feed_coph), for this step only.
    if (st_coph_fed_)
      st_coph_.resize(n_);
    st_smp_.coph = st_coph_fed_ ? st_coph_.data() : nullptr;
    st_coph_fed_ = false;
    stats_.v->step(st_pos_.data(), st_head_.data(), st_spd_.data(), st_mode_.data(),
                   st_reached_.data(), st_smp_);
  }

  if (prof_.on) {
    lap(prof_.rest); // the telemetry's books, the terrain, the arrivals and the plant
    step_profile &p = prof_;
    p.total += std::chrono::duration<double, std::milli>(clk::now() - tstart).count();
    if (++p.ticks >= 120) {
      const double n = static_cast<double>(p.ticks);
      const double sn = p.sense_ticks > 0 ? static_cast<double>(p.sense_ticks) : 1.0;
      std::fprintf(stderr,
                   "CVC_NAV_PROFILE n=%d M=%d grid=%dx%d | per-tick ms avg over %ld ticks "
                   "(%ld sensed): total=%.3f | sense=%.3f rebuild=%.3f(%.3f/sense) sdf=%.3f "
                   "carrot=%.3f sep=%.3f yield=%.3f gate=%.3f drive=%.3f overlap=%.3f rest=%.3f\n",
                   n_, M_, rows_, cols_, p.ticks, p.sense_ticks, p.total / n, p.sense / n,
                   p.rebuild / n, p.rebuild / sn, p.sdf / n, p.carrot / n, p.sep / n, p.yield / n,
                   p.gate / n, p.drive / n, p.overlap / n, p.rest / n);
      std::fflush(stderr);
      p = step_profile{true};
    }
  }
}

material_stack sim_world::material_view() const {
  material_stack m;
  m.data = mat_stack_.data();
  m.M = mat_planes_;
  m.H = rows_;
  m.W = cols_;
  m.mnx = cfg_.min_x;
  m.mny = cfg_.min_y;
  m.mxx = cfg_.max_x;
  m.mxy = cfg_.max_y;
  m.cx = cfg_.cx;
  m.cy = cfg_.cy;
  m.S = cfg_.scale;
  return m;
}

void sim_world::set_material(const float *risk_raw, const std::uint8_t *hard,
                             const material_config &mc, int planes) {
  mat_belief_on_ = false; // the oracle path replaces belief material
  if (!risk_raw || !hard) {
    mat_on_ = false;
    return;
  }
  if (planes < 1)
    throw std::runtime_error("cvc::nav::sim_world::set_material: planes must be >= 1");
  // With per-plane material, agents index their plane by the SAME map_id as their
  // belief plane, so every map_id must be a valid material-plane index.
  if (planes > 1)
    for (int i = 0; i < n_; ++i)
      if (map_id_[i] >= planes)
        throw std::runtime_error("cvc::nav::sim_world::set_material: agent map_id >= planes");
  mat_planes_ = planes;
  mat_cfg_ = mc;
  const double cell_w = (cfg_.max_x - cfg_.min_x) / (cols_ - 1);
  const std::size_t hw = static_cast<std::size_t>(rows_) * cols_;
  // One [1,6,H,W] derived stack + a contiguous channel-0 risk view + a gate/
  // clearance surface PER plane, concatenated. Plane m reads risk_raw/hard at
  // m*hw; its gate feasibility surface is (that plane's hard) | TRUTH occupancy
  // (the oracle setting; truth is shared across planes), and its metres clearance
  // plane is one EDT of that — computed here, at set time.
  mat_stack_.assign(static_cast<std::size_t>(planes) * 6 * hw, 0.0f);
  mat_risk_.assign(static_cast<std::size_t>(planes) * hw, 0.0f);
  mat_gate_hard_.assign(static_cast<std::size_t>(planes) * hw, 0);
  mat_clear_m_.assign(static_cast<std::size_t>(planes) * hw, 0.0f);
  for (int m = 0; m < planes; ++m) {
    const std::size_t roff = static_cast<std::size_t>(m) * hw;
    const material_planes mp =
        material_build(risk_raw + roff, hard + roff, rows_, cols_, cell_w, cfg_.scale, mc.sigma);
    const std::vector<float> stacked = mp.stacked(); // [1,6,H,W]
    std::copy(stacked.begin(), stacked.end(),
              mat_stack_.begin() + static_cast<std::size_t>(m) * 6 * hw);
    std::copy(stacked.begin(), stacked.begin() + hw, mat_risk_.begin() + roff); // ch 0 = risk
    std::uint8_t *gh = mat_gate_hard_.data() + roff;
    for (std::size_t i = 0; i < hw; ++i)
      gh[i] = (hard[roff + i] || truth_[i]) ? 1 : 0;
    const std::vector<double> d2 = edt2_squared(gh, rows_, cols_);
    float *cm = mat_clear_m_.data() + roff;
    for (std::size_t i = 0; i < hw; ++i)
      cm[i] = static_cast<float>(std::sqrt(d2[i]) * cell_w);
  }
  mat_hard_margin_m_ = mc.gate.hard_margin_m > 0.0 ? mc.gate.hard_margin_m : 2.0 * cell_w;
  mat_lam_soft_.assign(n_, 0.0f);
  mat_lam_hard_.assign(n_, 0.0f);
  mat_gate_active_.assign(n_, 0);
  mat_on_ = true;
}

void sim_world::set_risk_governor(bool on, float vmin, float onset, float lookahead, int probes) {
  const char *who = "cvc::nav::sim_world::set_risk_governor: ";
  if (!(std::isfinite(vmin) && vmin >= 0.0f))
    throw std::invalid_argument(std::string(who) + "vmin must be finite and >= 0");
  if (!(onset >= 0.0f && onset < 1.0f))
    throw std::invalid_argument(std::string(who) + "onset must be in [0, 1)");
  if (!(std::isfinite(lookahead) && lookahead >= 0.0f))
    throw std::invalid_argument(std::string(who) + "lookahead must be finite and >= 0");
  if (probes < 1)
    throw std::invalid_argument(std::string(who) + "probes must be >= 1");
  cfg_.veh.risk_governor = on;
  cfg_.veh.risk_vmin = vmin;
  cfg_.veh.risk_onset = onset;
  cfg_.veh.risk_lookahead = lookahead;
  cfg_.veh.risk_probes = probes;
}

void sim_world::set_material_belief(const float *risk_raw, const std::uint8_t *hard,
                                    const material_config &mc, const belief_material_params &bp,
                                    int material_every) {
  const char *who = "cvc::nav::sim_world::set_material_belief: ";
  if (!risk_raw || !hard)
    throw std::invalid_argument(std::string(who) + "risk_raw and hard are required");
  validate(bp);
  if (cfg_.freeze_sense)
    throw std::invalid_argument(std::string(who) + "freeze_sense is on, so nothing is ever seen");
  if (bp.material_range_m > cfg_.range_m)
    throw std::invalid_argument(std::string(who) + "material_range_m exceeds the sense range");
  if (material_every < 1)
    throw std::invalid_argument(std::string(who) + "material_every must be >= 1");
  const std::size_t hw = static_cast<std::size_t>(rows_) * cols_;
  const double cell_w = (cfg_.max_x - cfg_.min_x) / (cols_ - 1);
  mat_truth_risk_.assign(risk_raw, risk_raw + hw);
  mat_truth_hard_.assign(hard, hard + hw);
  mat_planes_ = M_; // one material + gate plane per belief plane
  mat_cfg_ = mc;
  mat_bp_ = bp;
  mat_every_ = material_every;
  mat_stack_.assign(static_cast<std::size_t>(M_) * 6 * hw, 0.0f);
  mat_risk_.assign(static_cast<std::size_t>(M_) * hw, 0.0f);
  mat_gate_hard_.assign(static_cast<std::size_t>(M_) * hw, 0);
  mat_clear_m_.assign(static_cast<std::size_t>(M_) * hw, 0.0f);
  // The ray-cast at the sense range IS ever_seen, so a plane attached mid-run starts from what it
  // has already seen. A shorter range or the disc cannot be recovered from ever_seen: it starts
  // empty and grows from the next sense tick.
  const bool as_ever_seen = bp.rule == seen_rule::raycast &&
                            (bp.material_range_m <= 0.0 || bp.material_range_m >= cfg_.range_m);
  if (as_ever_seen)
    mat_seen_ = everseen_;
  else
    mat_seen_.assign(static_cast<std::size_t>(M_) * hw, 0);
  mat_dirty_.assign(static_cast<std::size_t>(M_), 0);
  mat_gate_dirty_.assign(static_cast<std::size_t>(M_), 0);
  mat_version_.assign(static_cast<std::size_t>(M_), 0);
  mat_last_build_.assign(static_cast<std::size_t>(M_), 0);
  mat_sense_ticks_ = 0;
  for (int m = 0; m < M_; ++m)
    derive_belief_material(m, true, true);
  mat_hard_margin_m_ = mc.gate.hard_margin_m > 0.0 ? mc.gate.hard_margin_m : 2.0 * cell_w;
  mat_lam_soft_.assign(n_, 0.0f);
  mat_lam_hard_.assign(n_, 0.0f);
  mat_gate_active_.assign(n_, 0);
  mat_belief_on_ = true;
  mat_on_ = true;
}

void sim_world::derive_belief_material(int m, bool planes, bool gate) {
  const std::size_t hw = static_cast<std::size_t>(rows_) * cols_;
  const std::size_t off = static_cast<std::size_t>(m) * hw;
  const double cell_w = (cfg_.max_x - cfg_.min_x) / (cols_ - 1);
  const std::uint8_t *seen = mat_seen_.data() + off;
  std::vector<float> risk_b(hw);
  std::vector<std::uint8_t> hard_b(hw);
  belief_material_inputs(mat_truth_risk_.data(), mat_truth_hard_.data(), seen, rows_, cols_,
                         mat_bp_, risk_b.data(), hard_b.data());
  if (planes) {
    const material_planes mp = material_build(risk_b.data(), hard_b.data(), rows_, cols_, cell_w,
                                              cfg_.scale, mat_cfg_.sigma);
    const std::vector<float> stacked = mp.stacked(); // [1,6,H,W]
    std::copy(stacked.begin(), stacked.end(), mat_stack_.begin() + 6 * off);
    std::copy(stacked.begin(), stacked.begin() + hw, mat_risk_.begin() + off); // ch 0 = risk
    ++mat_version_[m];
  }
  if (gate)
    belief_gate_surface(hard_b.data(), occ_.data() + off, seen, rows_, cols_, cell_w, mat_bp_,
                        mat_gate_hard_.data() + off, mat_clear_m_.data() + off);
}

const std::uint8_t *sim_world::material_seen(int m) const {
  if (!(mat_on_ && mat_belief_on_) || m < 0 || m >= M_)
    return nullptr;
  return mat_seen_.data() + static_cast<std::size_t>(m) * rows_ * cols_;
}

const float *sim_world::material_plane_data(int m) const {
  if (!mat_on_ || m < 0 || m >= mat_planes_)
    return nullptr;
  return mat_stack_.data() + static_cast<std::size_t>(m) * 6 * rows_ * cols_;
}

const std::uint8_t *sim_world::material_gate_hard(int m) const {
  if (!mat_on_ || m < 0 || m >= mat_planes_)
    return nullptr;
  return mat_gate_hard_.data() + static_cast<std::size_t>(m) * rows_ * cols_;
}

const float *sim_world::material_clear_m(int m) const {
  if (!mat_on_ || m < 0 || m >= mat_planes_)
    return nullptr;
  return mat_clear_m_.data() + static_cast<std::size_t>(m) * rows_ * cols_;
}

std::int32_t sim_world::material_version(int m) const {
  if (!(mat_on_ && mat_belief_on_) || m < 0 || m >= M_)
    return -1;
  return mat_version_[static_cast<std::size_t>(m)];
}

void sim_world::snapshot(float *pos_world, float *heading, float *speed, int *mode,
                         std::uint8_t *reached) const {
  for (int i = 0; i < n_; ++i) {
    if (pos_world) {
      pos_world[2 * i] = o_[2 * i] / static_cast<float>(cfg_.scale) + static_cast<float>(cfg_.cx);
      pos_world[2 * i + 1] =
          o_[2 * i + 1] / static_cast<float>(cfg_.scale) + static_cast<float>(cfg_.cy);
    }
    if (heading)
      heading[i] = th_[i];
    if (speed)
      speed[i] = sp_[i] / static_cast<float>(cfg_.scale);
    if (mode)
      mode[i] = mode_[i];
    if (reached)
      reached[i] = reached_[i];
  }
}

void sim_world::goals_world(float *out) const {
  for (int i = 0; i < n_; ++i) {
    out[2 * i] = goal_[2 * i] / static_cast<float>(cfg_.scale) + static_cast<float>(cfg_.cx);
    out[2 * i + 1] =
        goal_[2 * i + 1] / static_cast<float>(cfg_.scale) + static_cast<float>(cfg_.cy);
  }
}

void sim_world::carrots_world(float *out) const {
  // Before the first step() the FSM hasn't run; fall back to the goals so a
  // renderer's first frame points somewhere sensible.
  const std::vector<float> &src = carrot_.empty() ? goal_ : carrot_;
  for (int i = 0; i < n_; ++i) {
    out[2 * i] = src[2 * i] / static_cast<float>(cfg_.scale) + static_cast<float>(cfg_.cx);
    out[2 * i + 1] = src[2 * i + 1] / static_cast<float>(cfg_.scale) + static_cast<float>(cfg_.cy);
  }
}

void sim_world::min_clearance(float *out) const {
  // Raw NORMALIZED clearance from the last step() (world metres = value / cfg.scale).
  // minclr_ is sized n_ in the ctor (sentinel until the first step()), so this is
  // always safe to read; no unit conversion here — the raw drive value is exposed.
  for (int i = 0; i < n_; ++i)
    out[i] = (i < static_cast<int>(minclr_.size())) ? minclr_[i] : 1e30f;
}

void sim_world::min_clearance_world(float *out) const {
  // World metres = normalized / cfg.scale (the goals_world()/carrots_world() convention).
  // Scale only real measurements; leave the unmeasured sentinel verbatim so a sentinel
  // guard (nav_stats' >=1e29 -> null) still recognizes it.
  const float inv = cfg_.scale > 0.0 ? static_cast<float>(1.0 / cfg_.scale) : 1.0f;
  for (int i = 0; i < n_; ++i) {
    const float c = (i < static_cast<int>(minclr_.size())) ? minclr_[i] : 1e30f;
    out[i] = (c >= 1e29f) ? c : c * inv;
  }
}

void sim_world::set_capture_drive_telemetry(bool on) {
  capture_tel_ = on;
  tel_prev_ = false; // no context to book against until a captured tick has run
  if (on)
    tel_.assign(n_, {}); // size to the current agent count; step() keeps it in sync
  else
    tel_.clear(); // drop the buffer so drive_telemetry_data() returns null and step() passes null
}

void sim_world::set_terrain(const float *height_m, const terrain_config &tc) {
  const long hw = static_cast<long>(rows_) * cols_;
  const double cell_w = (cfg_.max_x - cfg_.min_x) / std::max(1, cols_ - 1);
  if (height_m != ter_height_.data())
    ter_height_.assign(height_m, height_m + hw);
  ter_ = terrain_build(height_m, rows_, cols_, cell_w, tc);
  ter_cfg_ = tc;
  // The grade cost's material planes: its gradient pushes toward gentler ground, and the
  // infeasible cells are the hard plane.
  const material_planes mp = material_build(ter_.grade_cost.data(), ter_.infeasible.data(), rows_,
                                            cols_, cell_w, cfg_.scale, tc.sigma);
  ter_stack_ = mp.stacked();
  ter_view_ =
      material_stack{ter_stack_.data(), 1,          rows_,   cols_,   cfg_.min_x, cfg_.min_y,
                     cfg_.max_x,        cfg_.max_y, cfg_.cx, cfg_.cy, cfg_.scale};
  ter_drive_.stack = &ter_view_;
  ter_drive_.lam_soft = tc.lam_grade;
  ter_drive_.lam_hard = tc.lam_grade_hard;
  ter_drive_.k_sharp = tc.k_sharp;
  ter_drive_.d_hat_m = tc.d_hat_m;
  ter_slope_.data = ter_.slope.data();
  ter_slope_.M = 2;
  ter_slope_.H = rows_;
  ter_slope_.W = cols_;
  ter_slope_.mnx = cfg_.min_x;
  ter_slope_.mny = cfg_.min_y;
  ter_slope_.mxx = cfg_.max_x;
  ter_slope_.mxy = cfg_.max_y;
  ter_slope_.cx = cfg_.cx;
  ter_slope_.cy = cfg_.cy;
  ter_slope_.S = cfg_.scale;
  ter_entries_.assign(n_, 0);
  st_entries_.assign(n_, 0);
  terrain_on_ = true;
  // Infeasible slope plans as an obstacle in every belief plane, now and on each recomposite.
  if (tc.block_infeasible) {
    for (int m = 0; m < M_; ++m)
      for (long k = 0; k < hw; ++k)
        occ_[static_cast<long>(m) * hw + k] =
            static_cast<std::uint8_t>(occ_[static_cast<long>(m) * hw + k] | ter_.infeasible[k]);
    rebuild_all_fields();
    for (int m = 0; m < M_; ++m)
      ++raster_version_[m];
  }
}

void sim_world::set_terrain_config(const terrain_config &tc) {
  if (!terrain_on_)
    return;
  const bool blocked = ter_cfg_.block_infeasible;
  const std::vector<int> entries = ter_entries_;
  set_terrain(ter_height_.data(), tc);
  ter_entries_ = entries;
  // Cells that were infeasible and are no longer (block_infeasible off, or a looser limit) leave
  // the occupancy now, not at the next sense tick (never, on a frozen map).
  if (blocked)
    recomposite_occupancy();
}

void sim_world::recomposite_occupancy() {
  const long hw = static_cast<long>(rows_) * cols_;
  const double t_now = gstep_ * static_cast<double>(cfg_.veh.dt);
  const unknown_policy pol =
      cfg_.optimistic ? unknown_policy::optimistic : unknown_policy::pessimistic;
  std::vector<std::uint8_t> occ2(static_cast<std::size_t>(hw));
  bool any = false;
  for (int m = 0; m < M_; ++m) {
    const long off = static_cast<long>(m) * hw;
    composite_occupancy(logodds_.data() + off, rows_, cols_, pol, cfg_.p_thresh, cfg_.band,
                        dyn_stamp_.data() + off, t_now, cfg_.ttl_s, occ2.data());
    if (terrain_on_ && ter_cfg_.block_infeasible)
      for (long k = 0; k < hw; ++k)
        occ2[k] = static_cast<std::uint8_t>(occ2[k] | ter_.infeasible[k]);
    if (std::equal(occ2.begin(), occ2.end(), occ_.begin() + off))
      continue;
    std::copy(occ2.begin(), occ2.end(), occ_.begin() + off);
    rebuild_plane(m);
    ++raster_version_[m];
    if (static_cast<int>(mat_gate_dirty_.size()) > m)
      mat_gate_dirty_[m] = 1;
    any = true;
  }
  if (any)
    ++field_ver_;
}

void sim_world::clear_terrain() {
  terrain_on_ = false;
  ter_ = terrain_planes{};
  ter_height_.clear();
  ter_stack_.clear();
  ter_entries_.clear();
  st_entries_.clear();
  // The occupancy recomposites from the belief on the next sense tick; a frozen map keeps the
  // blocked cells until the world is rebuilt.
}

bool sim_world::infeasible_at(float onx, float ony) const {
  const double wx = onx / cfg_.scale + cfg_.cx, wy = ony / cfg_.scale + cfg_.cy;
  const double sx = (cols_ - 1) / (cfg_.max_x - cfg_.min_x),
               sy = (rows_ - 1) / (cfg_.max_y - cfg_.min_y);
  const long c = std::lround((wx - cfg_.min_x) * sx), r = std::lround((wy - cfg_.min_y) * sy);
  if (r < 0 || c < 0 || r >= rows_ || c >= cols_)
    return false;
  return ter_.infeasible[static_cast<std::size_t>(r * cols_ + c)] != 0;
}

float sim_world::yield_accel(int i, float v, float accel) const {
  const yield_config &yc = yield_cfg_;
  if (!yc.on() || yield_pass_.size() != static_cast<std::size_t>(n_) || i < 0 || i >= n_)
    return accel;
  const float dt = std::max(cfg_.veh.dt, 1e-3f), tau = std::max(dt, 0.5f);
  // Creep: out of another's path from a standstill, where its footprint is clear of the walls.
  const float rr = cfg_.veh.rr;
  const float need = std::hypot(yield_out_[2 * i], yield_out_[2 * i + 1]);
  const float creep = yc.creep_speed;
  const bool clear = minclr_.size() != static_cast<std::size_t>(n_) || minclr_[i] > 0.5f * rr;
  if (yc.creep_speed > 0.0f && need >= (yc.creep_need > 0.0f ? yc.creep_need : rr) && v < creep &&
      clear)
    accel = std::max(accel, (creep - v) / tau);
  // Backing: stopping short of one behind it.
  const bool backing = v < -1e-3f || (v <= 1e-3f && accel < 0.0f);
  if (backing && yc.pass_time_s > 0.0f) {
    const float h = th_[i], c = std::cos(h), s = std::sin(h);
    float behind = -1.0f;
    for (int j = 0; j < n_; ++j) {
      if (j == i)
        continue;
      const float rx = o_[2 * j] - o_[2 * i], ry = o_[2 * j + 1] - o_[2 * i + 1];
      const float along = -(rx * c + ry * s), across = std::fabs(-rx * s + ry * c);
      if (along > 0.0f && across < 2.4f * rr && (behind < 0.0f || along < behind))
        behind = along;
    }
    if (behind >= 0.0f) {
      const float cap = std::max(0.0f, behind - 2.5f * rr) / yc.pass_time_s; // reverse speed
      if (-v > cap)
        accel = std::max(accel, (-cap - v) / tau);
      else if (cap <= 0.0f)
        accel = std::max(accel, 0.0f);
    }
    return accel;
  }
  // Passing: no sooner at the one in its path than pass_time_s; unless its hold was released.
  if (yc.pass_time_s > 0.0f && yield_pass_[i] >= 0.0f &&
      !(i < static_cast<int>(yield_release_.size()) && yield_release_[i])) {
    // Stopping short of it: zero within 2.5 rr (the two bodies and a margin) of the one ahead.
    const float cap = std::max(0.0f, yield_pass_[i] - 2.5f * rr) / yc.pass_time_s;
    if (v > cap)
      accel = std::min(accel, (cap - v) / tau);
  }
  return accel;
}

std::vector<route_corridor> sim_world::yield_corridors(int i, double radius_world, double cost_path,
                                                       double cost_stand) const {
  std::vector<route_corridor> out;
  if (i < 0 || i >= n_ || yield_intents_.size() != static_cast<std::size_t>(n_))
    return out;
  const intent_channel &ch = yield_chan_ ? static_cast<const intent_channel &>(*yield_chan_)
                                         : static_cast<const intent_channel &>(yield_perfect_);
  std::vector<agent_intent> heard;
  ch.heard(i, heard);
  const agent_intent &self = yield_intents_[i];
  const auto world = [&](float v, double c) { return static_cast<double>(v) / cfg_.scale + c; };
  for (const agent_intent &a : heard) {
    route_corridor c;
    c.radius = radius_world;
    c.xy = {world(a.x, cfg_.cx), world(a.y, cfg_.cy)};
    if (a.priority > self.priority) { // its path, at full cost
      c.cost = cost_path;
      for (int k = 0; k < a.n_path; ++k) {
        c.xy.push_back(world(a.path[2 * k], cfg_.cx));
        c.xy.push_back(world(a.path[2 * k + 1], cfg_.cy));
      }
    } else { // where it stands: it will move
      c.cost = cost_stand;
    }
    if (c.cost > 0.0)
      out.push_back(std::move(c));
  }
  return out;
}

void sim_world::set_priority(int i, float priority) {
  if (i < 0 || i >= n_)
    throw std::out_of_range("cvc::nav::sim_world::set_priority: no agent " + std::to_string(i));
  yield_prio_.resize(static_cast<std::size_t>(n_), 0.0f);
  yield_prio_[i] = priority;
}

void sim_world::set_team(int i, int team) {
  if (i < 0 || i >= n_)
    throw std::out_of_range("cvc::nav::sim_world::set_team: no agent " + std::to_string(i));
  yield_team_.resize(static_cast<std::size_t>(n_), 0);
  yield_team_[i] = team;
  ++ident_rev_;
}

void sim_world::set_intent_path(int i, const float *xy, int count) {
  if (i < 0 || i >= n_)
    throw std::out_of_range("cvc::nav::sim_world::set_intent_path: no agent " + std::to_string(i));
  yield_path_.resize(static_cast<std::size_t>(n_));
  if (count <= 0 || !xy)
    yield_path_[i].clear();
  else
    yield_path_[i].assign(xy, xy + 2 * count);
}

namespace {

// Walks the polyline from (x, y) through pts[0..n) for `len`, appending its points to `a` (at most
// kIntentPathMax, the last one where the length runs out).
void intent_walk(agent_intent &a, float x, float y, const float *pts, int n, float len) {
  float ax = x, ay = y;
  for (int k = 0; k < n && len > 0.0f && a.n_path < kIntentPathMax; ++k) {
    const float bx = pts[2 * k], by = pts[2 * k + 1];
    const float d = std::hypot(bx - ax, by - ay);
    if (d < 1e-9f)
      continue;
    const float u = std::min(1.0f, len / d);
    a.path[2 * a.n_path] = ax + u * (bx - ax);
    a.path[2 * a.n_path + 1] = ay + u * (by - ay);
    ++a.n_path;
    len -= u * d;
    ax = bx;
    ay = by;
  }
}

} // namespace

void sim_world::yield_tick(const field_stack &fs, int num_threads) {
  const yield_config &yc = yield_cfg_;
  const float C = yc.clearance > 0.0f ? yc.clearance : 3.0f * cfg_.veh.rr;
  if (!(C > 0.0f))
    return;
  const float min_len = yc.min_len > 0.0f ? yc.min_len : 4.0f * C;
  const double t = static_cast<double>(gstep_) * cfg_.veh.dt;
  yield_intents_.assign(static_cast<std::size_t>(n_), agent_intent{});
  for (int i = 0; i < n_; ++i) {
    agent_intent &a = yield_intents_[i];
    a.agent = i;
    a.team = i < static_cast<int>(yield_team_.size()) ? yield_team_[i] : 0;
    a.t = t;
    a.x = o_[2 * i];
    a.y = o_[2 * i + 1];
    a.heading = th_[i];
    a.speed = sp_[i];
    a.priority = i < static_cast<int>(yield_prio_.size()) ? yield_prio_[i] : 0.0f;
    a.radius = cfg_.veh.rr;
    const float len = std::max(std::fabs(sp_[i]) * yc.horizon_s, min_len);
    const std::vector<float> *ov =
        i < static_cast<int>(yield_path_.size()) && !yield_path_[i].empty() ? &yield_path_[i]
                                                                            : nullptr;
    if (ov) { // the host's path, from the agent's nearest point on it
      const int np = static_cast<int>(ov->size() / 2);
      int k0 = 0;
      float best = 1e30f;
      for (int k = 0; k < np; ++k) {
        const float d = std::hypot((*ov)[2 * k] - a.x, (*ov)[2 * k + 1] - a.y);
        if (d < best) {
          best = d;
          k0 = k;
        }
      }
      intent_walk(a, a.x, a.y, ov->data() + 2 * k0, np - k0, len);
    } else { // toward the carrot, then on toward the goal
      const float pts[4] = {carrot_[2 * i], carrot_[2 * i + 1], goal_[2 * i], goal_[2 * i + 1]};
      intent_walk(a, a.x, a.y, pts, 2, len);
    }
    if (a.n_path == 0) { // nowhere to go: straight ahead
      a.path[0] = a.x + min_len * std::cos(a.heading);
      a.path[1] = a.y + min_len * std::sin(a.heading);
      a.n_path = 1;
    }
  }
  intent_channel &ch = yield_chan_ ? *yield_chan_ : yield_perfect_;
  ch.publish(yield_intents_.data(), n_, t);
  const yield_resolver res = yield_res_ ? yield_res_ : priority_resolver();
  yield_shift_.assign(static_cast<std::size_t>(2) * n_, 0.0f);
  yield_need_.assign(static_cast<std::size_t>(2) * n_, 0.0f);
  yield_out_.assign(static_cast<std::size_t>(2) * n_, 0.0f);
  std::vector<int> j_before = yield_pass_j_;
  yield_pass_.assign(static_cast<std::size_t>(n_), -1.0f);
  yield_pass_j_.assign(static_cast<std::size_t>(n_), -1);
  yield_held_.resize(static_cast<std::size_t>(n_), 0.0f);
  yield_release_.resize(static_cast<std::size_t>(n_), 0);
  std::vector<agent_intent> heard;
  bool any = false;
  for (int i = 0; i < n_; ++i) {
    if (!active_.empty() && !active_[i])
      continue;
    ch.heard(i, heard);
    const yield_shift sh = yield_agent(yc, C, yield_intents_[i], heard, t, res);
    yield_shift_[2 * i] = sh.dx;
    yield_shift_[2 * i + 1] = sh.dy;
    yield_out_[2 * i] = sh.out_dx;
    yield_out_[2 * i + 1] = sh.out_dy;
    yield_pass_[i] = sh.pass_s;
    yield_pass_j_[i] = sh.pass_j;
    any = any || sh.conflicts > 0;
  }
  // Holds: how long each has stood still behind the one in its path, and whether it may go. A
  // hold behind one standing still itself cannot end by waiting; after pass_hold_s it is released
  // for the higher priority (then the lower index) of the two, so a pair holding each other does
  // not both drive. Released until that one is no longer in its path.
  const float dt = cfg_.veh.dt;
  for (int i = 0; i < n_; ++i) {
    const int j = yield_pass_j_[i];
    if (j < 0 || j >= n_) {
      yield_held_[i] = 0.0f;
      yield_release_[i] = 0;
      continue;
    }
    if (static_cast<int>(j_before.size()) > i && j_before[i] != j)
      yield_release_[i] = 0; // another one: held anew
    if (std::fabs(sp_[i]) < yc.min_speed)
      yield_held_[i] += dt;
    else if (!yield_release_[i])
      yield_held_[i] = 0.0f;
    const bool other_still = std::fabs(sp_[j]) < yc.min_speed;
    const float pi = yield_intents_[i].priority, pj = yield_intents_[j].priority;
    const bool first = pi > pj || (pi == pj && i < j);
    if (yc.pass_hold_s > 0.0f && yield_held_[i] > yc.pass_hold_s && other_still &&
        (first || yield_held_[i] > 2.0f * yc.pass_hold_s))
      yield_release_[i] = 1;
  }
  if (!any)
    return;
  // Away from walls: the place each shift moves the agent toward, on its side and the other.
  std::vector<float> pts(static_cast<std::size_t>(4) * n_), phi(2 * n_), nrm(4 * n_);
  std::vector<int> mid(static_cast<std::size_t>(2) * n_);
  for (int i = 0; i < n_; ++i) {
    pts[4 * i] = o_[2 * i] + yield_shift_[2 * i];
    pts[4 * i + 1] = o_[2 * i + 1] + yield_shift_[2 * i + 1];
    pts[4 * i + 2] = o_[2 * i] - yield_shift_[2 * i];
    pts[4 * i + 3] = o_[2 * i + 1] - yield_shift_[2 * i + 1];
    mid[2 * i] = mid[2 * i + 1] = map_id_.empty() ? 0 : map_id_[i];
  }
  sdf_sample(fs, pts.data(), 2 * n_, mid.data(), phi.data(), nrm.data(), num_threads, pool_);
  const float rr = cfg_.veh.rr;
  for (int i = 0; i < n_; ++i) {
    float &dx = yield_shift_[2 * i], &dy = yield_shift_[2 * i + 1];
    if (dx == 0.0f && dy == 0.0f)
      continue;
    if (phi[2 * i] < rr) { // into a wall: the other side, if it is better
      if (phi[2 * i + 1] > phi[2 * i]) {
        dx = -dx;
        dy = -dy;
      } else {
        dx = dy = 0.0f;
      }
    }
    yield_need_[2 * i] = dx;
    yield_need_[2 * i + 1] = dy;
    // The shift is where the agent should be across the path; at the carrot, as far ahead as the
    // carrot is in clearances, so the turn it asks for does not shrink with the lookahead.
    const float ahead = std::hypot(carrot_[2 * i] - o_[2 * i], carrot_[2 * i + 1] - o_[2 * i + 1]);
    const float k = std::max(1.0f, ahead / C);
    dx *= k;
    dy *= k;
    carrot_[2 * i] += dx;
    carrot_[2 * i + 1] += dy;
  }
}

plant_kind sim_world::plant_type() const { return plant_ ? plant_->kind() : plant_kind::kinematic; }

bool sim_world::plant_plan_of(int i, plant_plan &out) const {
  if (!plant_ || i < 0 || i >= n_ || pl_a_max_.size() != static_cast<std::size_t>(n_))
    return false;
  out.a_max = pl_a_max_[i];
  out.vmax = pl_vmax_[i];
  out.a_lat = pl_a_lat_[i];
  out.body_rr = pl_body_rr_[i];
  for (int b = 0; b < kPlantDiscs; ++b)
    out.body_offsets[b] = pl_body_off_[static_cast<std::size_t>(kPlantDiscs) * i + b];
  out.footprint = pl_fp_;
  out.wheelbase = pl_L_[i];
  out.max_steer = pl_max_steer_;
  out.steer_rate = pl_steer_rate_[i];
  out.steer_now = pl_steer_now_[i];
  out.latency = pl_latency_[i];
  out.a_brake = pl_a_brake_[i];
  out.parked = parked_[i] != 0;
  out.modulated = pl_mod_.tire_gain > 0.0f || pl_mod_.tip_gain > 0.0f;
  return true;
}

void sim_world::set_plant(vehicle_plant *p) {
  plant_ = p;
  if (!p) {
    for (std::vector<float> *v : {&pl_latency_, &pl_a_brake_, &pl_steer_now_, &pl_steer_rate_,
                                  &pl_L_, &pl_steer_cmd_, &pl_accel_cmd_, &pl_v_stop_, &pl_a_max_,
                                  &pl_vmax_, &pl_a_lat_, &pl_body_rr_, &pl_body_off_})
      v->clear();
    pl_start_.clear();
    pl_drift_.clear();
    pl_sample_.clear();
    pl_backing_.clear();
    pl_peer_.clear();
    pl_outline_.clear();
    pl_give_way_.clear();
    pl_max_steer_ = 0.0f;
    pl_has_a_max_ = pl_has_vmax_ = pl_has_a_lat_ = pl_fp_ = false;
    return;
  }
  const std::size_t n = static_cast<std::size_t>(n_);
  for (std::vector<float> *v :
       {&pl_latency_, &pl_a_brake_, &pl_steer_now_, &pl_steer_rate_, &pl_L_, &pl_steer_cmd_,
        &pl_accel_cmd_, &pl_v_stop_, &pl_a_max_, &pl_vmax_, &pl_a_lat_, &pl_body_rr_})
    v->assign(n, 0.0f);
  pl_body_off_.assign(n * kPlantDiscs, 0.0f);
  pl_gamma_scale_.assign(n, 1.0f);
  pl_hard_scale_.assign(n, 1.0f);
  pl_start_.assign(n, plant_state{});
  pl_drift_.assign(n, drift_sample{});
  pl_backing_.assign(n, 0);
  pl_peer_.assign(4 * n, 0.0f);
  pl_outline_.assign(3 * n, 0.0f);
  pl_give_way_.assign(n, give_way_state{});
  pl_sample_.clear(); // filled each tick when the plant measures its vehicles
  // The plant takes the agents where they are, at rest.
  std::vector<plant_state> start(n);
  for (int i = 0; i < n_; ++i) {
    start[i].x = o_[2 * i];
    start[i].y = o_[2 * i + 1];
    start[i].heading = th_[i];
    sp_[i] = 0.0f;
  }
  p->attach(n_, start.data(), frame_of(cfg_), cfg_.veh.dt);
  plant_read();
}

void sim_world::plant_read() {
  pl_mod_ = plant_->modulation();
  float max_steer = 0.0f;
  pl_has_a_max_ = pl_has_vmax_ = pl_has_a_lat_ = pl_fp_ = false;
  for (int i = 0; i < n_; ++i) {
    const plant_state s = plant_->state(i);
    o_[2 * i] = s.x;
    o_[2 * i + 1] = s.y;
    th_[i] = th_[i] + wrap_angle(s.heading - th_[i]); // nav's heading stays continuous
    sp_[i] = s.speed;
    pl_steer_now_[i] = s.steer;
    pl_start_[i] = s;
    pl_start_[i].heading = th_[i];
    const plant_limits l = plant_->limits(i);
    pl_L_[i] = l.wheelbase > 0.0f ? l.wheelbase : (cfg_.veh.L_col ? cfg_.veh.L_col[i] : cfg_.veh.L);
    pl_latency_[i] = l.latency;
    pl_a_brake_[i] = l.a_brake;
    pl_steer_rate_[i] = l.steer_rate;
    // The vehicle's own envelope, or nav's (cfg.veh, and its per-agent columns). Nav's vmax is a
    // speed limit too (`nav.vehicle.vmax`), so the top speed is the lower of the two.
    const float a_max_nav = cfg_.veh.a_max_col ? cfg_.veh.a_max_col[i] : cfg_.veh.a_max;
    const float vmax_nav = cfg_.veh.vmax_col ? cfg_.veh.vmax_col[i] : cfg_.veh.vmax;
    pl_a_max_[i] = l.a_max > 0.0f ? l.a_max : a_max_nav;
    pl_vmax_[i] = l.vmax > 0.0f ? std::min(l.vmax, vmax_nav) : vmax_nav;
    pl_a_lat_[i] = l.a_lat > 0.0f ? l.a_lat : cfg_.veh.a_lat_max;
    pl_has_a_max_ = pl_has_a_max_ || l.a_max > 0.0f;
    pl_has_vmax_ = pl_has_vmax_ || l.vmax > 0.0f;
    pl_has_a_lat_ = pl_has_a_lat_ || l.a_lat > 0.0f;
    // Its size: kPlantDiscs discs from its tail to its nose, inset 0.7 half-widths at the ends
    // and 1.3 half-widths wide, which cover the body's corners (wider where a long body spaces
    // them out, so neighbours still overlap). A vehicle without one keeps nav's disc, as
    // kPlantDiscs coincident discs at the rear axle.
    float *off = &pl_body_off_[static_cast<std::size_t>(kPlantDiscs) * i];
    if (l.half_width > 0.0f && l.front + l.rear > 0.0f) {
      const float tail = -l.rear + 0.7f * l.half_width, nose = l.front - 0.7f * l.half_width;
      const float span = std::max(0.0f, nose - tail);
      const float step = span / static_cast<float>(kPlantDiscs - 1);
      pl_body_rr_[i] = std::max(1.3f * l.half_width, 0.55f * step);
      for (int b = 0; b < kPlantDiscs; ++b)
        off[b] = nose > tail ? tail + step * static_cast<float>(b) : 0.5f * (l.front - l.rear);
      pl_fp_ = true;
    } else {
      pl_body_rr_[i] = cfg_.veh.rr_col ? cfg_.veh.rr_col[i] : cfg_.veh.rr;
      for (int b = 0; b < kPlantDiscs; ++b)
        off[b] = 0.0f;
    }
    // Its outline for the others' lanes (config::plant_give_way); without one, its disc's square.
    if (pl_outline_.size() == static_cast<std::size_t>(3) * n_) {
      const bool has = l.half_width > 0.0f && l.front + l.rear > 0.0f;
      pl_outline_[3 * i] = has ? l.front : pl_body_rr_[i];
      pl_outline_[3 * i + 1] = has ? l.rear : pl_body_rr_[i];
      pl_outline_[3 * i + 2] = has ? l.half_width : pl_body_rr_[i];
    }
    pl_gamma_scale_[i] = 1.0f +
                         pl_mod_.tire_gain * std::max(0.0f, s.tire_use - pl_mod_.tire_onset) +
                         pl_mod_.tip_gain * std::max(0.0f, s.load_transfer - pl_mod_.tip_onset);
    pl_hard_scale_[i] =
        1.0f + pl_mod_.tip_gain * std::max(0.0f, s.load_transfer - pl_mod_.tip_onset);
    if (l.max_steer > 0.0f && (max_steer == 0.0f || l.max_steer < max_steer))
      max_steer = l.max_steer;
  }
  pl_max_steer_ = max_steer;
}

void sim_world::begin_nav_stats(const nav_stats_params &p, const budget_policy &b,
                                std::string scene_id, unsigned seed, std::string checkpoint,
                                std::function<int(double, double)> material_id) {
  st_pos_.assign(static_cast<std::size_t>(2) * n_, 0.0f);
  st_head_.assign(n_, 0.0f);
  st_spd_.assign(n_, 0.0f);
  st_mode_.assign(n_, 0);
  st_reached_.assign(n_, 0);
  st_clr_.assign(n_, 1e30f);
  st_clr_d_.assign(n_, 1e30);
  // start = CURRENT world pose, goal = goals_world() — the same world-metre frame the
  // fold feeds step(). begin_episode seeds prev_pos to start_pos (so the first segment
  // counts) and straight_m from start->goal, so arm BEFORE the first step().
  snapshot(st_pos_.data(), nullptr, nullptr, nullptr, nullptr);
  std::vector<float> goalw(static_cast<std::size_t>(2) * n_);
  goals_world(goalw.data());
  // penetration = vehicle CENTER in an occupied TRUTH cell (nav_stats.h). World (x,y):
  // x -> column via min_x/cols, y -> row via min_y/rows — the material-gate / min_gap
  // point-sample convention. Off-grid is treated as NOT occupied.
  st_smp_ = nav_samplers{};
  st_smp_.min_clearance_m = st_clr_d_.data();
  // Per-position palette id from the caller (sim_world has only a continuous risk plane, no
  // discrete palette). Empty => null => the per-material buckets stay zero (byte-unchanged).
  st_smp_.material_id = std::move(material_id);
  st_smp_.occupied = [this](double x, double y) -> bool {
    if (cfg_.max_x <= cfg_.min_x || cfg_.max_y <= cfg_.min_y || cols_ < 1 || rows_ < 1)
      return false;
    const double sx = (cols_ - 1) / (cfg_.max_x - cfg_.min_x);
    const double sy = (rows_ - 1) / (cfg_.max_y - cfg_.min_y);
    const long c = std::lround((x - cfg_.min_x) * sx);
    const long r = std::lround((y - cfg_.min_y) * sy);
    if (r < 0 || c < 0 || r >= rows_ || c >= cols_)
      return false;
    return truth_[static_cast<std::size_t>(r) * cols_ + c] != 0;
  };
  stats_.v = std::make_unique<nav_stats_collector>(p);
  stats_.v->begin_episode(n_, static_cast<double>(cfg_.veh.dt), st_pos_.data(), goalw.data(), b,
                          std::move(scene_id), seed, std::move(checkpoint));
}

episode_nav_stats sim_world::nav_stats() const {
  if (!stats_.v)
    throw std::runtime_error(
        "cvc::nav::sim_world::nav_stats: not armed (call begin_nav_stats first)");
  return stats_.v->finish();
}

void sim_world::feed_coph(std::span<const coph_sample> samples) {
  if (!stats_.v)
    return; // nav_stats is not armed: the run is untouched
  st_coph_.assign(samples.begin(), samples.end());
  st_coph_fed_ = true;
}

void sim_world::set_vehicle_radii(const float *rr, const float *body_rr, int n) {
  if (!rr || n <= 0) {
    clear_vehicle_radii();
    return;
  }
  const int m = std::min(n, n_);
  rr_col_.assign(rr, rr + m);
  rr_col_.resize(n_, cfg_.veh.rr); // pad any tail with the scalar (never a stale/garbage read)
  cfg_.veh.rr_col = rr_col_.data();
  if (body_rr) {
    body_rr_col_.assign(body_rr, body_rr + m);
    body_rr_col_.resize(n_, cfg_.veh.body_rr);
    cfg_.veh.body_rr_col = body_rr_col_.data();
  } else {
    body_rr_col_.clear();
    cfg_.veh.body_rr_col = nullptr;
  }
}

void sim_world::set_vehicle_mass(const float *mass, int n) {
  if (!mass || n <= 0) {
    mass_col_.clear();
    cfg_.veh.mass_col = nullptr;
    return;
  }
  const int m = std::min(n, n_);
  mass_col_.assign(mass, mass + m);
  mass_col_.resize(n_, cfg_.veh.mass); // pad the tail with the scalar
  cfg_.veh.mass_col = mass_col_.data();
}

void sim_world::vehicle_mass(float *out) const {
  for (int i = 0; i < n_; ++i)
    out[i] = (i < static_cast<int>(mass_col_.size())) ? mass_col_[i] : cfg_.veh.mass;
}

void sim_world::set_vehicle_dims_m(const float *width_m, const float *length_m, int n) {
  if (!width_m || n <= 0) {
    width_m_.clear();
    length_m_.clear();
    clear_vehicle_radii(); // derived footprint back to the scalar
    return;
  }
  const int m = std::min(n, n_);
  width_m_.assign(width_m, width_m + m);
  width_m_.resize(n_, 0.0f);
  if (length_m) {
    length_m_.assign(length_m, length_m + m);
    length_m_.resize(n_, 0.0f);
  } else {
    length_m_.clear();
  }
  // Derive the per-agent footprint radius from half the width, in normalized units
  // (norm = world * scale), so a wider vehicle drives with a larger clearance disc.
  rr_col_.assign(n_, cfg_.veh.rr);
  for (int i = 0; i < n_; ++i)
    if (width_m_[i] > 0.0f)
      rr_col_[i] = static_cast<float>(0.5 * width_m_[i] * cfg_.scale);
  cfg_.veh.rr_col = rr_col_.data();
}

void sim_world::vehicle_dims_m(float *w_out, float *l_out) const {
  for (int i = 0; i < n_; ++i) {
    if (w_out)
      w_out[i] = (i < static_cast<int>(width_m_.size())) ? width_m_[i] : 0.0f;
    if (l_out)
      l_out[i] = (i < static_cast<int>(length_m_.size())) ? length_m_[i] : 0.0f;
  }
}

void sim_world::set_vehicle_kinematics(const float *vmax, const float *a_max, const float *L,
                                       int n) {
  const int m = (n > 0) ? std::min(n, n_) : 0;
  auto set_col = [&](const float *src, std::vector<float> &col, const float *&cfg_ptr,
                     float scalar) {
    if (!src || m <= 0) {
      col.clear();
      cfg_ptr = nullptr;
      return;
    }
    col.assign(src, src + m);
    col.resize(n_, scalar); // pad the tail with the scalar
    cfg_ptr = col.data();
  };
  set_col(vmax, vmax_col_, cfg_.veh.vmax_col, cfg_.veh.vmax);
  set_col(a_max, a_max_col_, cfg_.veh.a_max_col, cfg_.veh.a_max);
  set_col(L, L_col_, cfg_.veh.L_col, cfg_.veh.L);
}

void sim_world::vehicle_kinematics(float *vmax_out, float *a_max_out, float *L_out) const {
  for (int i = 0; i < n_; ++i) {
    if (vmax_out)
      vmax_out[i] = (i < static_cast<int>(vmax_col_.size())) ? vmax_col_[i] : cfg_.veh.vmax;
    if (a_max_out)
      a_max_out[i] = (i < static_cast<int>(a_max_col_.size())) ? a_max_col_[i] : cfg_.veh.a_max;
    if (L_out)
      L_out[i] = (i < static_cast<int>(L_col_.size())) ? L_col_[i] : cfg_.veh.L;
  }
}

void sim_world::retarget(int i, float gx_n, float gy_n) {
  if (i < 0 || i >= n_)
    return;
  goal_[2 * i] = gx_n;
  goal_[2 * i + 1] = gy_n;
  const float dx = gx_n - o_[2 * i], dy = gy_n - o_[2 * i + 1];
  const float d = std::sqrt(dx * dx + dy * dy);
  best_[i] = std::min(best_[i], d);
  init_[i] = std::max(std::max(init_[i], d), 1e-6f);
  tracking_[i] = 1;
  reached_[i] = 0;
  parked_[i] = 0;
}

bool sim_world::set_pose(int i, float x_n, float y_n, float heading, float speed) {
  if (i < 0 || i >= n_ || plant_)
    return false;
  o_[2 * i] = x_n;
  o_[2 * i + 1] = y_n;
  th_[i] = heading;
  sp_[i] = speed;
  return true;
}

void sim_world::override_command(int i, float steer, float accel, float weight) {
  if (!(weight >= 0.0f && weight <= 1.0f))
    throw std::invalid_argument("sim_world::override_command: the weight must be in [0, 1]");
  if (weight < 1.0f && !plant_)
    throw std::invalid_argument("sim_world::override_command: a weight below 1 blends with a "
                                "plant's command; the kinematic arm has none to blend with");
  if (i < 0 || i >= n_)
    return;
  if (static_cast<int>(ov_on_.size()) != n_) {
    ov_steer_.assign(n_, 0.0f);
    ov_accel_.assign(n_, 0.0f);
    ov_weight_.assign(n_, 1.0f);
    ov_on_.assign(n_, 0);
  }
  ov_steer_[i] = steer;
  ov_accel_[i] = accel;
  ov_weight_[i] = weight;
  ov_on_[i] = 1;
  ov_any_ = true;
}

void sim_world::add_obstacle(int r0, int r1, int c0, int c1) {
  const long hw = static_cast<long>(rows_) * cols_;
  const double t_now = gstep_ * static_cast<double>(cfg_.veh.dt);
  const int rr = (r0 + r1) / 2, cc = (c0 + c1) / 2;
  const int rad = std::max(1, std::max(std::abs(r1 - r0) / 2, std::abs(c1 - c0) / 2));
  // A real obstacle enters every plane's dynamic layer (all agents route around
  // it once they sense it). It only takes effect on the sense/rebuild path.
  for (int m = 0; m < M_; ++m)
    for (int r = std::max(0, rr - rad); r < std::min(rows_, rr + rad + 1); ++r)
      for (int c = std::max(0, cc - rad); c < std::min(cols_, cc + rad + 1); ++c)
        dyn_stamp_[static_cast<long>(m) * hw + static_cast<long>(r) * cols_ + c] = t_now;
}

void sim_world::set_truth(const std::uint8_t *truth) {
  if (!truth)
    throw std::invalid_argument("cvc::nav::sim_world::set_truth: truth is null");
  truth_.assign(truth, truth + static_cast<std::size_t>(rows_) * cols_);
}

// ── agents at run time ──────────────────────────────────────────────────────

template <class F> void sim_world::each_agent_column(F &&f) {
  // f(column, stride, fill, always, feature): `always` for the columns every world keeps; the
  // others a feature keeps while it is on, sized for the agents (with no agents, `feature` says
  // whether it is on).
  f(o_, 2, 0.0f, true, true);
  f(goal_, 2, 0.0f, true, true);
  f(color_, 3, 0.8f, true, true);
  f(color2_, 3, 0.8f, true, true);
  f(th_, 1, 0.0f, true, true);
  f(sp_, 1, 0.0f, true, true);
  f(stall_, 1, 0, true, true);
  f(mode_, 1, 0, true, true);
  f(turn_, 1, 1.0f, true, true);
  f(dhit_, 1, 0.0f, true, true);
  f(best_, 1, 0.0f, true, true);
  f(init_, 1, 1e-6f, true, true);
  f(wall_entry_, 2, 0.0f, true, true);
  f(we_valid_, 1, 0, true, true);
  f(tracking_, 1, 0, true, true);
  f(pos_hist_, 80, 0.0f, true, true); // a 40-point (x, y) ring per agent
  f(hist_count_, 1, 0, true, true);
  f(parked_, 1, 0, true, true);
  f(reached_, 1, 0, true, true);
  f(active_, 1, 1, true, true);
  f(minclr_, 1, 1e30f, true, true);
  f(map_id_, 1, 0, true, true);
  f(ids_, 1, 0, true, true);
  f(names_, 1, std::string(), true, true);
  f(meta_, 1, std::map<std::string, std::string>(), true, true);

  f(carrot_, 2, 0.0f, false, false);
  f(policy_of_, 1, 0, false, false);
  f(tel_, 1, drive_telemetry{}, false, false);
  f(yield_prio_, 1, 0.0f, false, false);
  f(yield_team_, 1, 0, false, false);
  f(yield_path_, 1, std::vector<float>(), false, false);
  f(yield_intents_, 1, agent_intent{}, false, false);
  f(yield_shift_, 2, 0.0f, false, false);
  f(yield_need_, 2, 0.0f, false, false);
  f(yield_out_, 2, 0.0f, false, false);
  f(yield_pass_, 1, -1.0f, false, false);
  f(yield_pass_j_, 1, -1, false, false);
  f(yield_held_, 1, 0.0f, false, false);
  f(yield_release_, 1, 0, false, false);
  f(rr_col_, 1, cfg_.veh.rr, false, false);
  f(body_rr_col_, 1, cfg_.veh.body_rr, false, false);
  f(mass_col_, 1, cfg_.veh.mass, false, false);
  f(width_m_, 1, 0.0f, false, false); // 0: the scalar footprint
  f(length_m_, 1, 0.0f, false, false);
  f(vmax_col_, 1, cfg_.veh.vmax, false, false);
  f(a_max_col_, 1, cfg_.veh.a_max, false, false);
  f(L_col_, 1, cfg_.veh.L, false, false);
  f(ov_steer_, 1, 0.0f, false, false);
  f(ov_accel_, 1, 0.0f, false, false);
  f(ov_weight_, 1, 1.0f, false, false);
  f(ov_on_, 1, 0, false, false);
  f(mat_lam_soft_, 1, 0.0f, false, mat_on_);
  f(mat_lam_hard_, 1, 0.0f, false, mat_on_);
  f(mat_gate_active_, 1, 0, false, mat_on_);
  f(ter_entries_, 1, 0, false, terrain_on_);
  // The plant's (set_plant): plant_read() fills a new agent's from its vehicle.
  const bool plant = plant_ != nullptr;
  for (std::vector<float> *v :
       {&pl_latency_, &pl_a_brake_, &pl_steer_now_, &pl_steer_rate_, &pl_L_, &pl_steer_cmd_,
        &pl_accel_cmd_, &pl_v_stop_, &pl_a_max_, &pl_vmax_, &pl_a_lat_, &pl_body_rr_})
    f(*v, 1, 0.0f, false, plant);
  f(pl_body_off_, kPlantDiscs, 0.0f, false, plant);
  f(pl_gamma_scale_, 1, 1.0f, false, plant);
  f(pl_hard_scale_, 1, 1.0f, false, plant);
  f(pl_start_, 1, plant_state{}, false, plant);
  f(pl_drift_, 1, drift_sample{}, false, plant);
  f(pl_backing_, 1, std::uint8_t{0}, false, plant);
  f(pl_peer_, 4, 0.0f, false, plant);
  f(pl_outline_, 3, 0.0f, false, plant);
  f(pl_give_way_, 1, give_way_state{}, false, plant); // remove_agent renumbers `other`
  f(pl_sample_, 1, plant_sample{}, false, false); // filled each tick when the plant measures
}

void sim_world::refresh_columns() {
  const auto col = [this](const std::vector<float> &c) -> const float * {
    return n_ > 0 && c.size() == static_cast<std::size_t>(n_) ? c.data() : nullptr;
  };
  cfg_.veh.rr_col = col(rr_col_);
  cfg_.veh.body_rr_col = col(body_rr_col_);
  cfg_.veh.mass_col = col(mass_col_);
  cfg_.veh.vmax_col = col(vmax_col_);
  cfg_.veh.a_max_col = col(a_max_col_);
  cfg_.veh.L_col = col(L_col_);
}

long sim_world::saved_state::step_count() const { return w_ ? w_->gstep_ : 0; }
int sim_world::saved_state::size() const { return w_ ? w_->n_ : 0; }

sim_world::saved_state sim_world::save_state() const {
  if (stats_.v)
    throw std::logic_error("sim_world::save_state: nav_stats is armed (its record is not saved)");
  saved_state s;
  s.w_ = std::shared_ptr<const sim_world>(new sim_world(*this));
  return s;
}

void sim_world::restore_state(const saved_state &s) {
  if (!s.w_)
    throw std::invalid_argument("sim_world::restore_state: no saved state");
  if (stats_.v)
    throw std::logic_error("sim_world::restore_state: nav_stats is armed");
  const sim_world &from = *s.w_;
  if (from.rows_ != rows_ || from.cols_ != cols_)
    throw std::invalid_argument("sim_world::restore_state: the saved world is " +
                                std::to_string(from.rows_) + "x" + std::to_string(from.cols_) +
                                ", this one " + std::to_string(rows_) + "x" +
                                std::to_string(cols_));
  // The host's wiring, and what this world last published, stay this world's.
  cvc::thread_pool *const pool = pool_;
  vehicle_plant *const plant = plant_;
  const ext_force ext = ext_;
  intent_channel *const chan = yield_chan_;
  const step_profile prof = prof_;
  nav_samplers smp = std::move(st_smp_);
  std::string pub_prefix = std::move(pub_agents_prefix_);
  const long pub_rev = pub_agents_rev_;
  std::vector<std::uint64_t> pub_ids = std::move(pub_agents_ids_);
  *this = from;
  pool_ = pool;
  plant_ = plant;
  ext_ = ext;
  yield_chan_ = chan;
  prof_ = prof;
  st_smp_ = std::move(smp);
  pub_agents_prefix_ = std::move(pub_prefix);
  pub_agents_rev_ = pub_rev;
  pub_agents_ids_ = std::move(pub_ids);
  // The vehicle's per-agent columns point at this world's own (the saved copy's still point at the
  // world it was copied from).
  const auto repoint = [](const float *&p, const std::vector<float> &mine) {
    if (p)
      p = mine.empty() ? nullptr : mine.data();
  };
  repoint(cfg_.veh.rr_col, rr_col_);
  repoint(cfg_.veh.body_rr_col, body_rr_col_);
  repoint(cfg_.veh.mass_col, mass_col_);
  repoint(cfg_.veh.vmax_col, vmax_col_);
  repoint(cfg_.veh.a_max_col, a_max_col_);
  repoint(cfg_.veh.L_col, L_col_);
  if (terrain_on_ || ter_drive_.stack) {
    ter_view_.data = ter_stack_.data();
    ter_drive_.stack = &ter_view_;
    ter_slope_.data = ter_.slope.data();
  }
}

namespace {
void check_resizable(const vehicle_plant *plant, const char *who) {
  if (plant && !plant->resizable())
    throw std::logic_error(std::string("cvc::nav::sim_world::") + who +
                           ": this plant's vehicles are fixed when it attaches (set_plant)");
}
} // namespace

std::uint64_t sim_world::add_agent(const agent_spec &a) {
  check_resizable(plant_, "add_agent");
  if (!a.own_plane && (a.plane < 0 || a.plane >= M_))
    throw std::invalid_argument("cvc::nav::sim_world::add_agent: plane " + std::to_string(a.plane) +
                                " is outside [0, " + std::to_string(M_) + ")");
  if (a.own_plane && mat_on_ && !mat_belief_on_ && mat_planes_ > 1)
    throw std::logic_error("cvc::nav::sim_world::add_agent: set_material's per-group planes have "
                           "none for a new belief plane");
  if (!std::isfinite(a.x) || !std::isfinite(a.y) || !std::isfinite(a.goal_x) ||
      !std::isfinite(a.goal_y))
    throw std::invalid_argument("cvc::nav::sim_world::add_agent: a start or goal is not finite");
  const float dx = a.goal_x - a.x, dy = a.goal_y - a.y;
  const float heading = std::isfinite(a.heading) ? a.heading : std::atan2(dy, dx);
  if (plant_) {
    // The plant first: it is the one that can refuse (a vehicle it does not have).
    plant_state start;
    start.x = a.x;
    start.y = a.y;
    start.heading = heading;
    if (plant_->add_vehicle(start, a.vehicle) != n_)
      throw std::logic_error("cvc::nav::sim_world::add_agent: the plant's vehicles and the "
                             "world's agents are out of step");
  }
  const int plane = a.own_plane ? add_plane() : a.plane;
  const std::size_t n = static_cast<std::size_t>(n_);
  each_agent_column([n](auto &v, std::size_t stride, auto fill, bool always, bool feature) {
    using T = typename std::decay_t<decltype(v)>::value_type;
    if (always || (n > 0 ? v.size() == stride * n : feature))
      v.insert(v.end(), stride, T(fill));
  });
  const int i = n_++;
  refresh_columns();
  o_[2 * i] = a.x;
  o_[2 * i + 1] = a.y;
  goal_[2 * i] = a.goal_x;
  goal_[2 * i + 1] = a.goal_y;
  for (int k = 0; k < 3; ++k) {
    color_[3 * i + k] = a.color[k];
    color2_[3 * i + k] = a.color2[k];
  }
  const float d = std::sqrt(dx * dx + dy * dy);
  th_[i] = heading;
  sp_[i] = plant_ ? 0.0f : a.speed;
  best_[i] = d;
  init_[i] = std::max(d, 1e-6f);
  if (carrot_.size() == static_cast<std::size_t>(2) * n_) { // as carrots_world before a step
    carrot_[2 * i] = a.goal_x;
    carrot_[2 * i + 1] = a.goal_y;
  }
  map_id_[i] = plane;
  ids_[i] = next_id_++;
  names_[i] = a.name;
  // The telemetry's context work needs the last tick's books, which the new agent has none of.
  tel_prev_ = false;
  tel_ctx_u_.clear();
  if (a.team != 0)
    set_team(i, a.team);
  if (a.priority != 0.0f)
    set_priority(i, a.priority);
  if (a.policy)
    set_policy(i, a.policy, a.policy_key);
  if (plant_)
    plant_read(); // its pose, speed and limits as the plant has them
  ++ident_rev_;
  if (stats_.v) { // nav_stats counts it from here, from where it stands toward its goal
    std::vector<float> pos(static_cast<std::size_t>(2) * n_), goal(pos.size());
    snapshot(pos.data(), nullptr, nullptr, nullptr, nullptr);
    goals_world(goal.data());
    stats_.v->add_agent(&pos[static_cast<std::size_t>(2) * i],
                        &goal[static_cast<std::size_t>(2) * i]);
  }
  return ids_[i];
}

bool sim_world::remove_agent(std::uint64_t id) {
  check_resizable(plant_, "remove_agent");
  const int i = index_of(id);
  if (i < 0)
    return false;
  if (stats_.v) // nav_stats keeps its record and moves the indices after it down
    stats_.v->remove_agent(i);
  if (plant_)
    plant_->remove_vehicle(i);
  const int plane = map_id_[static_cast<std::size_t>(i)];
  const std::size_t n = static_cast<std::size_t>(n_);
  each_agent_column([n, i](auto &v, std::size_t stride, auto, bool, bool) {
    if (v.size() == stride * n)
      v.erase(v.begin() + stride * i, v.begin() + stride * (i + 1));
  });
  --n_;
  refresh_columns();
  for (int &j : yield_pass_j_) // the one each agent passes, by index
    j = j == i ? -1 : (j > i ? j - 1 : j);
  for (give_way_state &g : pl_give_way_) // the one each gives way to, by index
    if (g.other == i)
      g = give_way_state{};
    else if (g.other > i)
      --g.other;
  // The last tick's intents name agents by index: gone until the next step.
  yield_intents_.clear();
  yield_shift_.clear();
  tel_prev_ = false;
  tel_ctx_u_.clear();
  drop_unused_policies();
  if (M_ > 1 && std::find(map_id_.begin(), map_id_.end(), plane) == map_id_.end())
    remove_plane(plane);
  ++ident_rev_;
  return true;
}

// ── belief planes at run time ───────────────────────────────────────────────

int sim_world::add_plane(int copy_of) {
  const char *who = "cvc::nav::sim_world::add_plane: ";
  if (copy_of < -1 || copy_of >= M_)
    throw std::invalid_argument(std::string(who) + "copy_of " + std::to_string(copy_of) +
                                " is outside [-1, " + std::to_string(M_) + ")");
  if (mat_on_ && !mat_belief_on_ && mat_planes_ > 1)
    throw std::logic_error(std::string(who) +
                           "set_material's per-group planes have none for a new plane");
  const std::size_t hw = static_cast<std::size_t>(rows_) * cols_;
  const int m = M_;
  const std::size_t dst = static_cast<std::size_t>(m) * hw;
  const std::size_t src = copy_of >= 0 ? static_cast<std::size_t>(copy_of) * hw : 0;
  // A plane's slice of v ([M, per*hw]) appended: plane copy_of's, or `fill`.
  const auto grow = [&](auto &v, std::size_t per, auto fill) {
    using T = typename std::decay_t<decltype(v)>::value_type;
    v.resize(v.size() + per * hw, T(fill));
    if (copy_of >= 0)
      std::copy_n(v.begin() + static_cast<std::ptrdiff_t>(per * src), per * hw,
                  v.begin() + static_cast<std::ptrdiff_t>(per * dst));
  };
  grow(logodds_, 1, 0.0f);
  if (copy_of < 0) // seeded from the prior, as the constructor seeds each plane
    for (std::size_t k = 0; k < hw; ++k)
      logodds_[dst + k] =
          prior_[k] ? static_cast<float>(cfg_.l_clamp) : -static_cast<float>(cfg_.l_clamp);
  grow(lastvis_, 1, 0);
  grow(everseen_, 1, 0);
  grow(dyn_stamp_, 1, -std::numeric_limits<double>::infinity());
  grow(occ_, 1, 0);
  grow(field_, 3, 0.0f); // a copy's field is its source's, which its occupancy built
  version_.push_back(0);
  raster_version_.push_back(0);
  M_ = m + 1;
  if (copy_of < 0) {
    // Its planning raster and field, as step() composites them (now, with the terrain's).
    const unknown_policy pol =
        cfg_.optimistic ? unknown_policy::optimistic : unknown_policy::pessimistic;
    composite_occupancy(logodds_.data() + dst, rows_, cols_, pol, cfg_.p_thresh, cfg_.band,
                        dyn_stamp_.data() + dst, gstep_ * static_cast<double>(cfg_.veh.dt),
                        cfg_.ttl_s, occ_.data() + dst);
    if (terrain_on_ && ter_cfg_.block_infeasible)
      for (std::size_t k = 0; k < hw; ++k)
        occ_[dst + k] = static_cast<std::uint8_t>(occ_[dst + k] | ter_.infeasible[k]);
    rebuild_plane(m);
  }
  ++field_ver_;
  if (mat_on_ && mat_belief_on_) {
    grow(mat_stack_, 6, 0.0f);
    grow(mat_risk_, 1, 0.0f);
    grow(mat_gate_hard_, 1, 0);
    grow(mat_clear_m_, 1, 0.0f);
    grow(mat_seen_, 1, 0);
    mat_dirty_.push_back(0);
    mat_gate_dirty_.push_back(0);
    mat_version_.push_back(0);
    mat_last_build_.push_back(0);
    mat_planes_ = M_;
    derive_belief_material(m, true, true);
  }
  return m;
}

void sim_world::remove_plane(int m) {
  const char *who = "cvc::nav::sim_world::remove_plane: ";
  if (m < 0 || m >= M_)
    throw std::invalid_argument(std::string(who) + "plane " + std::to_string(m) +
                                " is outside [0, " + std::to_string(M_) + ")");
  if (M_ == 1)
    throw std::logic_error(std::string(who) + "a world keeps one plane at least");
  if (std::find(map_id_.begin(), map_id_.end(), m) != map_id_.end())
    throw std::logic_error(std::string(who) + "an agent is in plane " + std::to_string(m));
  const std::size_t hw = static_cast<std::size_t>(rows_) * cols_;
  // Plane m's slice of v ([planes, per*hw]) erased, when v holds `planes` of them.
  const auto drop = [&](auto &v, std::size_t per, int planes) {
    if (v.size() != static_cast<std::size_t>(planes) * per * hw)
      return;
    const auto at = v.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(m) * per * hw);
    v.erase(at, at + static_cast<std::ptrdiff_t>(per * hw));
  };
  const auto drop1 = [&](auto &v, int planes) {
    if (v.size() == static_cast<std::size_t>(planes))
      v.erase(v.begin() + m);
  };
  drop(logodds_, 1, M_);
  drop(lastvis_, 1, M_);
  drop(everseen_, 1, M_);
  drop(dyn_stamp_, 1, M_);
  drop(occ_, 1, M_);
  drop(field_, 3, M_);
  drop1(version_, M_);
  drop1(raster_version_, M_);
  if (mat_on_ && mat_planes_ > 1) { // one material plane per belief plane (or group)
    drop(mat_stack_, 6, mat_planes_);
    drop(mat_risk_, 1, mat_planes_);
    drop(mat_gate_hard_, 1, mat_planes_);
    drop(mat_clear_m_, 1, mat_planes_);
    drop(mat_seen_, 1, mat_planes_);
    drop1(mat_dirty_, mat_planes_);
    drop1(mat_gate_dirty_, mat_planes_);
    drop1(mat_version_, mat_planes_);
    drop1(mat_last_build_, mat_planes_);
    --mat_planes_;
  }
  --M_;
  for (int &p : map_id_)
    if (p > m)
      --p;
  ++field_ver_;
}

std::uint64_t sim_world::id_of(int i) const {
  return i >= 0 && i < n_ ? ids_[static_cast<std::size_t>(i)] : 0;
}

int sim_world::index_of(std::uint64_t id) const {
  // Ids rise with the index: add_agent appends a larger one and remove_agent keeps the order.
  const auto it = std::lower_bound(ids_.begin(), ids_.end(), id);
  return it != ids_.end() && *it == id ? static_cast<int>(it - ids_.begin()) : -1;
}

// ── identity ────────────────────────────────────────────────────────────────

void sim_world::check_index(int i, const char *who) const {
  if (i < 0 || i >= n_)
    throw std::out_of_range(std::string("cvc::nav::sim_world::") + who + ": no agent " +
                            std::to_string(i));
}

void sim_world::set_name(int i, std::string name) {
  check_index(i, "set_name");
  names_[i] = std::move(name);
  ++ident_rev_;
}

const std::string &sim_world::name(int i) const {
  check_index(i, "name");
  return names_[i];
}

int sim_world::team(int i) const {
  check_index(i, "team");
  return i < static_cast<int>(yield_team_.size()) ? yield_team_[i] : 0;
}

void sim_world::set_colors(int i, const float *primary, const float *secondary) {
  check_index(i, "set_colors");
  for (int k = 0; k < 3; ++k) {
    if (primary)
      color_[3 * i + k] = primary[k];
    if (secondary)
      color2_[3 * i + k] = secondary[k];
  }
  ++ident_rev_;
}

void sim_world::colors(int i, float *primary, float *secondary) const {
  check_index(i, "colors");
  for (int k = 0; k < 3; ++k) {
    if (primary)
      primary[k] = color_[3 * i + k];
    if (secondary)
      secondary[k] = color2_[3 * i + k];
  }
}

void sim_world::set_metadata(int i, const std::string &key, const std::string &value) {
  check_index(i, "set_metadata");
  if (value.empty())
    meta_[i].erase(key);
  else
    meta_[i][key] = value;
  ++ident_rev_;
}

const std::map<std::string, std::string> &sim_world::metadata(int i) const {
  check_index(i, "metadata");
  return meta_[i];
}

// ── a policy per agent ──────────────────────────────────────────────────────

void sim_world::set_policy(int i, std::shared_ptr<const coef_mlp> model, const std::string &key) {
  check_index(i, "set_policy");
  if (!model)
    throw std::invalid_argument("cvc::nav::sim_world::set_policy: a null model");
  int p = -1;
  for (std::size_t k = 0; k < policies_.size() && p < 0; ++k)
    if (key.empty() ? policies_[k].key.empty() && policies_[k].model == model
                    : policies_[k].key == key)
      p = static_cast<int>(k) + 1;
  if (p < 0) {
    policies_.push_back({std::move(model), key});
    p = static_cast<int>(policies_.size());
  }
  if (policy_of_.empty())
    policy_of_.assign(static_cast<std::size_t>(n_), 0);
  policy_of_[i] = p;
  drop_unused_policies();
  ++ident_rev_;
}

void sim_world::reset_policy(int i) {
  check_index(i, "reset_policy");
  if (policy_of_.empty())
    return;
  policy_of_[i] = 0;
  drop_unused_policies();
  ++ident_rev_;
}

int sim_world::policy_of(int i) const {
  check_index(i, "policy_of");
  return policy_of_.empty() ? 0 : policy_of_[i];
}

const coef_mlp &sim_world::policy(int p) const {
  if (p == 0)
    return model_;
  if (p < 0 || p > static_cast<int>(policies_.size()))
    throw std::out_of_range("cvc::nav::sim_world::policy: no policy " + std::to_string(p));
  return *policies_[static_cast<std::size_t>(p) - 1].model;
}

const std::string &sim_world::policy_key(int p) const {
  if (p == 0)
    return no_policy_key_;
  if (p < 0 || p > static_cast<int>(policies_.size()))
    throw std::out_of_range("cvc::nav::sim_world::policy_key: no policy " + std::to_string(p));
  return policies_[static_cast<std::size_t>(p) - 1].key;
}

void sim_world::drop_unused_policies() {
  if (policy_of_.empty()) {
    policies_.clear();
    return;
  }
  std::vector<int> remap(policies_.size() + 1, -1);
  remap[0] = 0;
  for (const int p : policy_of_)
    if (p > 0)
      remap[static_cast<std::size_t>(p)] = 1;
  std::vector<policy_entry> kept;
  for (std::size_t p = 1; p < remap.size(); ++p)
    if (remap[p] > 0) {
      kept.push_back(std::move(policies_[p - 1]));
      remap[p] = static_cast<int>(kept.size());
    }
  policies_ = std::move(kept);
  bool any = false;
  for (int &p : policy_of_) {
    p = remap[static_cast<std::size_t>(p)];
    any = any || p != 0;
  }
  if (!any) {
    policy_of_.clear();
    policies_.clear();
  }
}

} // namespace nav
} // namespace cvc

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

// drive.h — the torch-free reactive vehicle drive for cvc::nav.
//
// The GRL-SNAM navigation kernels (grid_nav.h) are a bit-identical numpy port;
// this header begins the DRIVE port — the per-agent inference/integration that
// today runs in Python/torch (SDFField.sample -> CoefMLP -> bicycle_rollout ->
// the carrot FSM). It is deliberately libtorch-free so a pure-C++ host (a
// renderer / game engine) can run the swarm with no Python at all.
//
// Fidelity contract (see docs/CVCNAV_CPP_PORT_ROADMAP.md §1): the boundary is
// the bilinear sample. Everything upstream (belief -> occupancy -> EDT -> the
// built SDF field) stays BIT-identical to numpy; from the sample onward the
// contract relaxes to FLOAT-EQUIVALENT (<= ~1 ULP of the torch reference), which
// is validated by a fuzz test, never wired transparently into the torch path.
// Interior arithmetic is float32 to track torch's float32; this TU inherits the
// no -ffast-math / no -ffp-contract=fast discipline of the nav kernels, and the
// design is SoA + branch-light so a CUDA drive.cu can share the same math and
// the same .cvcnav weights.

#ifndef __CVC_NAV_DRIVE_H__
#define __CVC_NAV_DRIVE_H__

#include <cstdint>
#include <cvc/nav/detail/nav_potential.h>

// Feature test for veh_params::risk_governor, drive_telemetry::v_risk and risk_speed_cap (a
// consumer that also builds against an older libcvc).
#define CVC_NAV_HAS_RISK_GOVERNOR 1

namespace cvc {
class thread_pool; // fork-join executor, injected into the batched kernels below
namespace nav {

class coef_mlp;

// A stack of M built SDF fields sampled by the drive. `data` is the borrowed
// [M][3][H][W] row-major block (channel 0 = phi, 1 = normal_x, 2 = normal_y;
// element (m,ch,r,c) at ((m*3+ch)*H + r)*W + c) — exactly the memory of the
// torch SDFField/BatchedSDFField `.field` tensor. The world<->grid constants are
// the SDFField's: a normalized (centered) position `on` maps to world via
// `w = on/S + center`, then to the [-1,1] grid via `g = 2*(w-min)/(max-min)-1`.
struct field_stack {
  const float *data = nullptr; // [M*3*H*W], borrowed
  int M = 0, H = 0, W = 0;
  double mnx = 0, mny = 0, mxx = 0, mxy = 0; // world bounds (min_x,min_y,max_x,max_y)
  double cx = 0, cy = 0;                     // world center
  double S = 1.0;                            // world -> normalized scale
};

// A single-plane grip raster (grl_snam.material.FrictionField). `mu == 1` is the
// REFERENCE DRY surface the vehicle constants are already quoted against, so a
// null `data` and a uniform-1 plane are both exactly the pre-grip rollout. Same
// [M][H][W] layout and world<->grid constants as `field_stack`, one channel:
// element (m,r,c) at (m*H + r)*W + c. Deliberately separate from the material
// stack because risk and grip are independent surface properties — ice is
// innocuous to look at and lethal to drive on, rubble is the reverse.
struct friction_field {
  const float *data = nullptr; // [M*H*W], borrowed
  int M = 0, H = 0, W = 0;
  double mnx = 0, mny = 0, mxx = 0, mxy = 0; // world bounds
  double cx = 0, cy = 0;                     // world center
  double S = 1.0;                            // world -> normalized scale
};

// Sample the field at `n` normalized positions `on` ([n*2], (x,y) interleaved,
// float32 to match torch); agent i samples plane `map_id[i]` (pass map_id ==
// nullptr for the shared case = plane 0 for all). Writes phi_out[n] and the
// L2-normalized outward normal normal_out[n*2] ((x,y) interleaved). Float-
// equivalent to SDFField.sample / BatchedSDFField.sample: torch grid_sample
// bilinear with align_corners=True and padding_mode="border", then
// nrm / (|nrm| + 1e-6). Agents are independent — threaded across `num_threads`
// workers (<=0 => hardware concurrency).
void sdf_sample(const field_stack &f, const float *on, int n, const int *map_id, float *phi_out,
                float *normal_out, int num_threads = 0, thread_pool *pool = nullptr);

// Local features for the coefficient net, float-equivalent to sdf_nav.coef_feats:
// feat = [phi, |goal-o|, gdir_x, gdir_y, gdir . unit_normal] per agent, where
// gdir = (goal-o)/(|goal-o|+1e-6). Samples the field at each `on` (agent i ->
// plane map_id[i]). `goal` is [n*2] normalized (the carrot). Writes feat_out
// [n*5] row-major.
// Passing `grip` appends a SIXTH feature (stride 6 instead of 5), matching
// sdf_nav.coef_feats(friction=...): the WORST grip between `on` and the carrot —
// min of mu over `mu_probes` samples out to `mu_lookahead`, never past the
// carrot, inclusive of `on`.
//
// It looks AHEAD, not underfoot, and that distinction is the whole feature.
// Sampling mu at `on` reports the surface the vehicle is standing ON and never
// the one it is about to hit, so it cannot support anticipation even in
// principle — measured: training learned nothing from it. The dynamics already
// react to current mu (a_max/a_lat_max scale by it); the coefficients need the
// part the dynamics cannot see yet. Min rather than mean because a short ice
// patch about to be crossed should read as ice, not as mostly-dry.
//
// A 6-feature net is not a retrain from scratch: sdf_nav.widen_coef_mlp lifts a
// trained 5-feature net to one whose mu column is zero, output-identical at init.
struct material_stack; // defined in material.h; coef_feats takes it by pointer only
struct material_drive; // defined in material.h; drive_potential takes it by pointer only

// ``risk`` (a material_stack; channel 0 = terrain risk r~) appends the WORST-risk-ahead
// column — the deployment twin of grl_snam coef_feats(material=). Order matches the net's
// input layout: base 5, then grip (if ``grip``), then risk (if ``risk``). Null risk => the
// column is not written and the stride is unchanged. ``slope`` (terrain's grade-cost plane,
// P5 H3) appends the worst grade cost ahead, the same probe on channel 0, after risk.
// ``terrain_risk`` (the terrain's grade-cost plane) is material risk too: the risk column reads
// the worse of the two at each probe point, and with ``risk`` null the terrain's alone. Null (the
// default) leaves the risk column exactly as before.
void coef_feats(const field_stack &f, const float *on, const float *goal, int n, const int *map_id,
                float *feat_out, int num_threads = 0, const friction_field *grip = nullptr,
                float mu_lookahead = 0.3f, int mu_probes = 3, const material_stack *risk = nullptr,
                float risk_lookahead = 0.3f, int risk_probes = 3, thread_pool *pool = nullptr,
                const material_stack *slope = nullptr, float slope_lookahead = 0.3f,
                int slope_probes = 3, const material_stack *terrain_risk = nullptr);

// The drive's PLANT ARM (P4, cvc/nav/vehicle_plant.h). With veh_params::plant set, the drive
// computes each agent's command for the tick and writes it here instead of integrating: o, th
// and sp are left as they are, for the plant to move. The command is held through the whole
// tick, so the governors plan with dt rather than dt / nsub, and three of them take the plant
// into account (doc 31 D14):
//   - v_stop takes off the distance the vehicle covers before it responds, |sp| x latency, and
//     plans with the vehicle's achievable deceleration a_brake when that is below the drive's
//     a_max; and to keep under it the command may brake down to -a_brake when that is above;
//   - the steering command stays within steer_rate x dt of the actuator's angle now;
//   - it stays within the plant's steering lock.
// The in-columns are borrowed [n], any may be null (none of that limit); the out-columns are
// [n] and must be set. The kinematic arm (plant null, the default) is byte-identical.

// One vehicle's way through the others (plant_drive::give_way), held from tick to tick so a
// vehicle at rest, a few mm/s either way on its springs, does not flip between ahead and astern
// (each flip an automatic gearbox's shift, with no drive). `phase` 0: driving (`t`: how long the
// vehicle in its lane, `other`, has held it at rest); 1: backing off from `other`, its wheels the
// other way, so its nose swings to `side` (+1 its left, -1 its right); 2: passing `other` on that
// side. `t` is the time in the phase. `held` (out, each tick): 1 while another vehicle holds it at
// rest or it gives way, for sim_world, whose carrot FSM then does not count it as stalled at a
// wall (a vehicle waiting in traffic, or backing off from it, is not following a wall).
struct give_way_state {
  std::uint8_t phase = 0;
  std::int8_t side = 0;
  std::uint8_t held = 0;
  std::int32_t other = -1;
  float t = 0.0f;
};

struct plant_drive {
  const float *latency = nullptr;    // s
  const float *a_brake = nullptr;    // normalized / s^2
  const float *steer_now = nullptr;  // rad
  const float *steer_rate = nullptr; // rad/s
  float max_steer = 0.0f;            // rad; 0 = the drive's delta_max alone
  // Each vehicle's cornering limit (normalized / s^2), [n], in place of veh_params::a_lat_max;
  // null keeps it.
  const float *a_lat = nullptr;
  // Measured plant state as detached modulators (doc 31 D9 H4), [n], either may be null: the
  // agent's gamma (its speed damping) and its hard barriers' weight are multiplied by these,
  // so the drive slows near tire saturation and keeps further from hazards near tipping.
  const float *gamma_scale = nullptr;
  const float *hard_scale = nullptr;
  float *steer_cmd = nullptr; // out: delta_cmd (rad)
  float *accel_cmd = nullptr; // out: a_cmd (normalized / s^2)
  float *v_stop = nullptr;    // out: the stopping speed the command respects
  // In/out, [n], may be null: each agent's tight turn (sim_world::config::plant_turns), 1 while
  // it backs up. A vehicle that must turn hard (its wanted steer at least 0.7 of the lock) with a
  // wall ahead within its stopping distance (it could not creep round at the turn's 0.08) backs
  // up at up to 0.10 with its wheels the other way, no faster than it stops short of what is
  // behind its tail, until it has a wheelbase of room ahead, the turn needs under half the lock,
  // or no wall is ahead: its next leg forward turns it on (a three-point turn). With it the
  // stopping governor takes the wall ahead whatever way the measured speed points (v_lim caps
  // only the forward speed). Null: neither, as before.
  std::uint8_t *backing = nullptr;
  // THE FLEET'S OTHER VEHICLES (sim_world::config::plant_give_way), all null without: the
  // drive keeps each vehicle from pushing into another, as it keeps it off a wall. `peers`,
  // [4 n_peers], is each agent's x, y, heading and speed at the tick's start (normalized, rad,
  // normalized / s), a copy apart from o / th / sp; `outline`, [3 n_peers], its reach ahead of
  // and behind its rear axle and its half width (normalized). A vehicle's lane is the strip ahead
  // of its nose (behind its tail, backing up) as wide as it is, and a quarter of its half width
  // more each side. Its forward speed is held to the speed from which it stops a third of its
  // wheelbase short of another's outline in its lane (half the gap when that one comes at it,
  // the gap plus that one's stopping distance when it drives away), as v_stop holds it to a
  // wall's; backing up, to the speed from which it stops that short of one behind it, and a
  // three-point turn (`backing`) ends where one is behind it.
  const float *peers = nullptr;
  const float *outline = nullptr;
  int n_peers = 0;
  // In/out, [n], with `peers` (may be null: braking alone): giving way. A vehicle held at rest by
  // another at rest in its lane (closer than two of those gaps, the walls, its corner and its
  // stop point leaving it free to go) for 1 s backs off from it: at up to 0.10, no faster than it
  // stops short of a wall or a vehicle behind it, its wheels the other way so its nose swings to
  // the side it passes on (its right: two that meet head on both swing right, as the separation
  // turns them; the other side if the one it waits for is on its right, or if the pass on its
  // right is in a wall), for at most 4 s, until that one is a wheelbase and the gap ahead or out
  // of its lane. Then it passes it: it steers for the point beside that one on its side, at up
  // to 0.15, until that one's middle is behind its rear axle, for at most 8 s, or until it is
  // held at rest again (and waits 1 s again). It does not back off from one at rest on its goal
  // (veh_params::stop_at): a crowd at a rally point waits. A parked agent's is reset.
  give_way_state *give_way = nullptr;
};

// Terrain's soft grade force and hard barrier (P5 H1, cvc/nav/terrain.h): a material_stack
// built from the grade cost (channel 0) and the infeasible cells (the phi channel), applied as
// the material force is: F = -lam_soft grad r~_g - lam_hard db grad phi, and into the steer bias.
struct terrain_drive {
  const material_stack *stack = nullptr; // one shared plane
  float lam_soft = 0.0f, lam_hard = 0.0f;
  float k_sharp = 1.25f; // 1/m
  float d_hat_m = 12.0f; // m
};

// Fixed vehicle + integration parameters for the bicycle rollout (the SdfNavigator
// VEHICLE_DEFAULTS + meta): all float32 to match torch. `nsub` substeps per tick.
//
// The three optional refinements below are each inert at their defaults — a zero
// count, a zero width, a null pointer — so an unmodified caller gets the legacy
// trace bit-for-bit and every stored .cvcnav weight stays valid. They live in
// this struct rather than behind new entry points so `bicycle_rollout`,
// `bicycle_rollout_material` and `drive_step` all pick them up unchanged.
struct veh_params {
  float rr = 0, d_hat = 0, dt = 0, vmax = 0.9f; // meta / kw
  float L = 0.035f, delta_max = 0.6f, a_max = 1.5f, a_lat_max = 1.0f, k_steer = 0.8f;
  int nsub = 1;
  bool allow_reverse = true;

  // FOOTPRINT. `n_body == 0` = the legacy single disc of radius `rr` at the
  // rear axle. Otherwise `n_body` discs of radius `body_rr` at the longitudinal
  // offsets in `body_offsets` (normalized, along the heading, from the rear
  // axle); a car is {0, L/2, L} at body_rr ~ half-width. Clearance is the MIN
  // over discs and the barrier force their SUM, so the nose is pushed off a
  // wall the rear axle cannot see. `rr` is then unused by the drive, and the
  // governor / creep / nose-blocked margins switch to `body_rr` — sizing them
  // for a body 12x too fat is what made the tighter footprint worthless.
  //
  // SET `body_gain` WITH THIS (see below). The SUM is a K-times gain on the
  // learned `al`, which was fit for one sample point; uncorrected it does not
  // break the vehicle, it makes it TIMID — more standoff, fewer collisions,
  // longer to arrive, so it misses any fixed budget.
  const float *body_offsets = nullptr; // [n_body], borrowed
  int n_body = 0;
  float body_rr = 0.0f;
  // Scales the SUMMED barrier. 1/n_body cancels the K-times gain the sum puts on
  // the learned `al` (fit for ONE sample point). USE FULL RADIUS WITH 1/n.
  // Measured on the grl-snam city story, 5 seeds x 4 agents:
  //
  //   arm                    reach@700  reach@1600  pen/agent  clearance
  //   disc 0.150 (legacy)       45%         75%        2.9      2.92 m
  //   fp3 0.150, gain 1          0%         30%        2.8      3.65 m
  //   fp3 0.150, gain 1/3       35%         60%        2.8      3.65 m
  //   fp3 0.075, gain 1/3       50%         60%        7.2      2.59 m
  //
  // Gain-corrected it keeps the lower collision rate AND ~0.7 m more standoff.
  // The last row is the trap: smaller discs look best at a tight budget, but by
  // 1600 ticks they reach the SAME as full radius with 2.5x the collisions —
  // the extra reach was only ever borrowed from safety.
  float body_gain = 1.0f;

  // PER-AGENT FOOTPRINT (heterogeneous fleet). Null (default) = every agent uses the
  // scalar `rr` / `body_rr` above — byte-identical to the homogeneous path, so all
  // existing behaviour and the CPU<->CUDA parity gates are unchanged. When set,
  // `rr_col[i]` / `body_rr_col[i]` (borrowed [n], normalized) override the scalar for
  // agent i, so a mixed convoy (a wide truck behind a scout) drives with real per-vehicle
  // clearance. Both the CPU rollout AND the batch CUDA entry points (bicycle_rollout_cuda /
  // drive_step_cuda) honor these; only the persistent sim_world_cuda path still falls back
  // to the scalar (a tracked follow-up).
  const float *rr_col = nullptr;      // [n], overrides rr for the single-disc footprint
  const float *body_rr_col = nullptr; // [n], overrides body_rr for the multi-disc footprint
  // [n * n_body], agent i's disc offsets at [i * n_body, (i + 1) * n_body), in place of the
  // shared body_offsets: each vehicle's own length (a plant's, sim_world::kPlantDiscs). The CPU
  // drive only; the CUDA entry points do not read it.
  const float *body_offsets_col = nullptr;

  // MASS (kg). The kinematic bicycle has no dynamics, so the drive itself does NOT read
  // mass; it is carried for the downstream fuel model (fuel = f(accel, mass, material))
  // and per-vehicle telemetry. `mass_col` (borrowed [n]) overrides it per agent for a
  // mixed fleet; null = the shared scalar. Default 1 keeps any mass-weighted term inert.
  float mass = 1.0f;
  const float *mass_col = nullptr;

  // PER-AGENT KINEMATICS (heterogeneous fleet). Null (default) = every agent uses the
  // scalar vmax / a_max / L above. When set, vmax_col[i] / a_max_col[i] / L_col[i]
  // (borrowed [n]) override them for agent i, so a slow heavy truck and a nimble scout
  // drive with different top speed, acceleration and turning. L feeds the steer lock and
  // curvature; the drive recomputes the L-derived thresholds per agent. A null column
  // reproduces the scalar float exactly, so the homogeneous + CPU<->CUDA parity paths are
  // unchanged. Both the CPU rollout and the batch CUDA entry points honor these (only the
  // persistent sim_world_cuda path still falls back to the scalar).
  const float *vmax_col = nullptr;
  const float *a_max_col = nullptr;
  const float *L_col = nullptr;

  // STEERING LOCK. 0 = none. The bicycle's `delta` is the virtual centre-wheel
  // angle; on a real Ackermann axle the INNER wheel reaches the mechanical lock
  // first, so the achievable virtual angle is atan(L/(L/tan(delta_max)+t/2)).
  // At t = 0.6 L that is 14% less steer and a 20% larger R_min.
  float track_width = 0.0f;

  // GRIP. Null = mu == 1 everywhere. Both actuator limits are friction-limited
  // in reality, so `a_max` and `a_lat_max` scale together with the sampled mu:
  // on ice the corner cap and the stopping governor collapse at the same time.
  // This is understeer-as-a-curvature-limit, NOT a sideslip skid — a kinematic
  // bicycle has no lateral velocity state, so the vehicle runs wide rather than
  // fishtailing, and it therefore carries MORE speed through a corner it fails
  // to take, not less. mu is sampled at the CURRENT pose, so a vehicle entering
  // ice at speed genuinely cannot brake in time; that is the intended failure
  // mode. See docs/MATERIAL_NAV.md "Grip" in the grl-snam repo.
  const friction_field *grip = nullptr;
  // Probe shape for the sixth coef_feats feature; must match
  // sdf_nav.coef_feats's defaults or native and torch see different features.
  float mu_lookahead = 0.3f;
  int mu_probes = 3;

  // THE PLANT ARM (see plant_drive above). Null (default) = the kinematic bicycle integrates.
  const plant_drive *plant = nullptr;

  // STOP POINTS. Null (default) = none, byte-identical. [n*2] normalized, borrowed: the point
  // each agent comes to rest at (its goal; a non-finite entry = none for that agent). The speed
  // toward it is held to the speed from which the vehicle stops there, as v_stop holds it to the
  // walls: braking at a_max (with a slope, as v_stop plans it), and on the plant arm covering the
  // latency first and braking at a_brake where that is gentler. Only the motion that closes on
  // it counts, so a vehicle beside or past it is not held. Without it the drive meets its goal
  // at the speed the goal's pull leaves, which grows with the trip (a Humvee 150 m out arrives
  // at ~19 m/s). The persistent sim_world_cuda path does not apply it.
  const float *stop_at = nullptr;

  // TERRAIN (P5, cvc/nav/terrain.h). Null (default) = flat, byte-identical.
  // `slope`: two planes, dz/dx then dz/dy (m/m), sampled as grip is. With it the governors
  // take gravity along the path (H2): v_stop plans with less braking downhill (and never counts
  // on gravity's help uphill), and the corner cap loses gravity's cross-slope pull. `gravity` is in
  // normalized units per s^2 (g x scale).
  const friction_field *slope = nullptr;
  float gravity = 0.0f;
  // `terrain`: the grade force and the hard barrier (H1).
  const terrain_drive *terrain = nullptr;

  // RISK GOVERNOR. Off (the default) = byte-identical. On, material risk caps the speed as grip
  // caps the actuators: the worse of the material stack's risk and the terrain's (whose risk is
  // read with or without its weights), r in [0, 1], allows
  //   v_risk(r) = vmax - (vmax - risk_vmin) s,  s = clamp((r - risk_onset) / (1 - risk_onset)),
  // s clamped to [0, 1], so nothing changes below risk_onset and risk 1 allows risk_vmin. The
  // forces steer a vehicle off risky ground but never slowed it there: a Humvee sent along a
  // 24-degree sidehill (risk 0.85) took it at full throttle and rolled. `risk_probes` points spaced
  // out to `risk_lookahead` (normalized, along the direction of travel; 0 = underfoot only) slow
  // the vehicle before it gets there: each allows the speed from which the stopping governor's
  // braking is down to that point's v_risk by the probe before it (the risk may start just past
  // that one), so within one probe spacing of risky ground the vehicle is at its v_risk. Speeds are
  // normalized; risk_vmin is clamped to [0, vmax]. The persistent sim_world_cuda path carries no
  // material or terrain and does not apply it.
  bool risk_governor = false;
  float risk_vmin = 0.0f;
  float risk_onset = 0.3f;
  float risk_lookahead = 0.0f;
  int risk_probes = 3;
};

// Kinematic-bicycle rollout — one drive tick of `v.nsub` substeps per agent,
// float-equivalent to sdf_nav.bicycle_rollout(steps=1). Each substep re-samples
// the field (unit normal) at the agent's current position for the IPC wall
// barrier; al/be/ga are the fixed per-agent coefficients (from coef_feats +
// coef_mlp). `goal` is [n*2] normalized (the carrot). Updates o[n*2], th[n],
// sp[n] IN PLACE and writes minclr_out[n] (min clearance seen). Agents are
// independent — threaded across `num_threads` workers.
// The risk governor's speed cap (veh_params::risk_governor) for an agent at (x, y) heading th,
// moving forward (motion_sign 1) or backing (-1), with top speed vmax, braking a_brake after a
// latency of tau seconds (normalized units): v_risk underfoot and from its look-ahead probes. The
// risk is the worse of `mat`'s on `plane` (null: none) and v.terrain's. vmax when the governor is
// off or has no risk to read. The drive applies it; sim_world caps override_command with it too,
// so a route follower's command is held to it as the drive's is.
float risk_speed_cap(const veh_params &v, const material_stack *mat, int plane, float x, float y,
                     float th, float motion_sign, float vmax, float a_brake, float tau);

void bicycle_rollout(const field_stack &f, float *o, float *th, float *sp, const float *goal,
                     const float *al, const float *be, const float *ga, int n, const int *map_id,
                     const veh_params &v, float *minclr_out, int num_threads = 0,
                     thread_pool *pool = nullptr);

// Per-tick drive diagnostics for ONE agent — the quantities drive_step computes and
// otherwise discards. Filled ONLY when a drive_step*/rollout caller passes a tel[n] buffer;
// a null tel is byte-identical to not asking (the ext_force null-off house pattern). Per-substep
// scalars are captured at the LAST substep (steer, curvature, mu, mrisk), EXCEPT clearance/binding
// which are the WORST (min) over the tick's substeps; the coefficient fields are the tick's
// constants. (For the default nsub == 1 these coincide.) It carries no navigation state — purely an
// out-parameter for telemetry. cvc::nav::nav_stats reduces the useful subset via drive_sample
// (nav_stats.h); keep the two PODs semantically in lockstep.
struct drive_telemetry {
  // CoefMLP policy output this tick (the al/be/ga fed to the rollout; lam_soft is the
  // effective material soft-weight, 0 on the non-material path; lam_hard is the ungated
  // hard-hazard weight — learned per-agent for a two-head sigmoid net, else the fixed dial).
  float alpha = 0, beta = 0, gamma = 0, lam_soft = 0, lam_hard = 0;
  float mu = 1;                 // underfoot grip at the agent cell (1 = dry / no grip field)
  float mrisk = 0;              // material risk at the agent cell (0 = no material stack)
  float v_risk = 0;             // the risk governor's speed cap (last substep); 0 = governor off
  float ext_fx = 0, ext_fy = 0; // applied external force in the drive frame (0 = no ext channel)
  float steer = 0;              // final steering angle delta (rad), clamped (last substep)
  float curvature = 0;          // |tan(delta)| / L (last substep)
  float clearance = 0;          // worst (min) barrier clearance over the tick (footprint: min disc)
  std::uint8_t binding = 0;     // clearance < d_hat (geometry v.d_hat): barrier active this tick
  // U_nav (detail/nav_potential.h, drive_potential) at the pose the tick starts from (the first
  // substep's), with this tick's coefficients, and the conservative force the drive made there:
  // force = F_bar + F_goal + F_mat + F_terrain = -grad U. ext_fx/fy, a port, are in neither.
  float potential = 0;
  potential_terms terms;
  float force_x = 0, force_y = 0;
  // The tick's books against U_nav (the white paper's context work, Eq. 35), filled by
  // sim_world::step while it captures telemetry; the drive_step* entry points leave them zero.
  // All three use drive_potential with this tick's coefficients and carrot unless stated.
  //   potential_end:   U at the pose the tick ends at, after the drive, override_command and the
  //                    min_gap de-overlap, against the tick's field.
  //   projection_work: U's change across override_command (on the kinematic arm, which replaces
  //                    the drive's step) and min_gap: potential_end minus U where the drive (or
  //                    the plant) left the agent.
  //   context_work:    potential minus U at the same pose with last tick's context (its
  //                    coefficients, carrot, field and material planes), evaluated as step()
  //                    begins: the sense, field rebuild, re-predicted coefficients and new goal
  //                    between the two. Zero on the first captured tick. Equal to potential minus
  //                    last tick's potential_end unless the agent was moved or the scene edited
  //                    between the ticks.
  float potential_end = 0, projection_work = 0, context_work = 0;
};

// The whole per-agent drive for one tick, fused: sample -> coef_feats ->
// coef_mlp -> bicycle_rollout(nsub substeps), given the carrot each agent is
// chasing. Equivalent to calling coef_feats + model.forward + bicycle_rollout in
// sequence (a CUDA kernel fuses these into one launch). Updates o[n*2], th[n],
// sp[n] IN PLACE and writes minclr_out[n]. Agents are independent — threaded.
// Optional tel[n]: per-agent drive_telemetry out; null (default) is byte-identical.
void drive_step(const field_stack &f, float *o, float *th, float *sp, const float *carrot,
                const coef_mlp &model, int n, const int *map_id, const veh_params &v,
                float *minclr_out, int num_threads = 0, thread_pool *pool = nullptr,
                drive_telemetry *tel = nullptr);

// U_nav, the potential the drive's conservative force descends, at agent i's pose (o, th) with
// its coefficients held fixed: al/be and the material weights the drive applied (lam_soft,
// lam_hard as drive_telemetry reports them; ignored without `mat`). The goal is the carrot the
// drive chased. Terms: beta/2 |o - g|^2; the barrier, alpha b_IPC(phi - rr), summed over the
// footprint's discs at the heading `th`; the material's lam_soft r~ and lam_hard S b_sp(phi_m);
// the terrain's two terms on its plane (veh_params::terrain, its hard weight scaled as the plant
// arm scales it). b_sp(phi_m) = softplus(k (d_hat_m - phi_m)) / k is in metres and its force reads
// grad phi per metre, so in the drive frame its potential carries the stack's S (normalized units
// per metre). drive_telemetry::potential is this, bit for bit, at the tick's start pose, and
// drive_telemetry::force is the force the drive computed there.
potential_terms drive_potential(const field_stack &f, float ox, float oy, float th, float gx,
                                float gy, int i, const int *map_id, const veh_params &v, float al,
                                float be, const material_drive *mat = nullptr,
                                float lam_soft = 0.0f, float lam_hard = 0.0f);

// ─── Generic external force channel ──────────────────────────────────────────
// A physics-AGNOSTIC hook that lets a caller add an extra per-agent force to the
// drive, summed into the SAME force accumulator that already carries the wall
// repulsion F_rep and (when present) the material force — and, when `steer`,
// into the steering bias too, exactly like material_drive. cvc::nav knows only
// "a force field evaluated at a pose"; it has NO vocabulary for what the force
// MEANS. A downstream consumer with its own domain-specific force builds an ext_force
// whose `user` carries its state and whose `sample` computes its physics, then
// calls drive_step_ext — so the open core never grows a domain-specific concept.
//
// `sample(user, i, plane, onx, ony, fx, fy)` writes the force for agent i at its
// current NORMALIZED (centered) position (onx, ony) — cvc::nav's native drive
// frame, the same coordinates material sampling receives; the consumer maps to
// world via the field it holds (w = on/S + center). The written (fx, fy) is a
// force in that same drive frame, added directly to the accumulator. `plane` is
// map_id[i] (or 0). It is invoked per agent per substep across worker threads
// (the drive parallel-for), so it MUST be reentrant.
//
// A null `sample` => NO external force: drive_step_ext / bicycle_rollout_ext
// then delegate to the plain rollout and are byte-identical to it — the same
// null-pointer default-off house pattern material_drive uses.
struct ext_force {
  void (*sample)(void *user, int i, int plane, float onx, float ony, float *fx,
                 float *fy) = nullptr;
  void *user = nullptr;
  bool steer = true; // also enter the steering bias (like material), not only F.heading
};

// Kinematic-bicycle rollout with an external force channel — 1:1 with
// bicycle_rollout, plus `ext`. A null ext.sample makes it byte-identical to
// bicycle_rollout (asserted by NavExtForce.NullExtIsByteIdentical).
void bicycle_rollout_ext(const field_stack &f, float *o, float *th, float *sp, const float *goal,
                         const float *al, const float *be, const float *ga, int n,
                         const int *map_id, const veh_params &v, const ext_force &ext,
                         float *minclr_out, int num_threads = 0);

// Fused per-tick drive with an external force channel — 1:1 with drive_step,
// plus `ext`. A null ext.sample makes it byte-identical to drive_step.
// Optional tel[n]: per-agent drive_telemetry out (captures ext_fx/fy too); null is inert.
void drive_step_ext(const field_stack &f, float *o, float *th, float *sp, const float *carrot,
                    const coef_mlp &model, int n, const int *map_id, const veh_params &v,
                    const ext_force &ext, float *minclr_out, int num_threads = 0,
                    drive_telemetry *tel = nullptr);

// ─── A policy per agent ──────────────────────────────────────────────────────
// One batch of agents driven by several policies: agent i by models[policy_of[i]]. A null
// policy_of drives every agent by models[0].
struct coef_policies {
  const coef_mlp *const *models = nullptr; // [count]
  int count = 0;
  const int *policy_of = nullptr; // [n], each in [0, count)
};

// The fused drive with a policy per agent: drive_step, drive_step_ext, drive_step_material or
// drive_step_material_ext, as `mat` and `ext` are set (null when off). Each policy computes its
// own agents' coefficients from the features its flags ask for (grip, risk, slope), and one
// rollout then runs the whole batch. When every agent has the same policy it is that drive with
// that model, bit for bit. A lam-head policy's learned lam_soft / lam_hard replace the material
// columns for its own agents only (scaled by mat's lam_*_scale, as there); the other agents keep
// the columns. Throws std::invalid_argument for no policies or a policy_of out of range, and what
// the single-model drives throw for a policy whose features the inputs lack.
void drive_step_policies(const field_stack &f, float *o, float *th, float *sp, const float *carrot,
                         const coef_policies &policies, int n, const int *map_id,
                         const veh_params &v, const material_drive *mat, const ext_force *ext,
                         float *minclr_out, int num_threads = 0, thread_pool *pool = nullptr,
                         drive_telemetry *tel = nullptr);

// ─── Carrot state machine (swarm.py._plan_carrot) ────────────────────────────

// The per-agent steering-carrot FSM state, as SoA columns (all length n; the
// pos_hist ring is n*40*2). The FSM reads and writes these in place. Each agent
// is independent (reads/writes only its own columns), so it is parallel.
struct fsm_state {
  int *stall = nullptr;                   // stall / displacement-stall counter
  int *mode = nullptr;                    // 0 = seek, 1 = wall-follow
  float *turn = nullptr;                  // wall-follow turn direction (+/-1)
  float *dhit = nullptr;                  // goal distance when wall-follow was entered
  float *best = nullptr;                  // best (closest) goal distance seen
  float *wall_entry = nullptr;            // [n*2] position where wall-follow entered
  std::uint8_t *we_valid = nullptr;       // wall_entry has been set
  const std::uint8_t *tracking = nullptr; // moving-goal (displacement-stall) mode
  float *pos_hist = nullptr;              // [n*40*2] displacement ring buffer
  int *hist_count = nullptr;              // ring fill count
  const std::uint8_t *parked = nullptr;   // braking / holding at goal
  const std::uint8_t *active = nullptr;   // agent participates this tick
};

struct carrot_params {
  float reach_tol = 0.8f; // normalized "arrived" radius
  float a_max = 1.5f;     // brake decel used by the parked branch
  float dt = 0.06f;       // world dt
  // The frame's normalized units per libcvc's default frame's (a navigator at nav scale s:
  // s / 0.05). The FSM's thresholds on an agent's progress (stalled, closing, its wall-mode exit)
  // are their 0.05-frame values times this, so they keep their size in metres: at 1/300 a Humvee
  // covers 0.08 units a second, and 0.15 units in 40 ticks took it for stalled. Its carrots stay
  // where they are, in the policy's units. 1: swarm.py's FSM, bit for bit.
  float progress_scale = 1.0f;
};

// Advance the carrot FSM one tick and place each agent's steering carrot,
// float-equivalent to swarm.py._plan_carrot. `phi`/`nrm` are the shared-field
// sample at each agent's current position (phi[n], nrm[n*2] unit normals). The
// FSM columns in `s` are updated in place (and `sp` is decremented on the parked
// branch). Writes carrot_out[n*2] (normalized). Parallel across agents.
void carrot_step(const float *o, const float *goal, const float *th, float *sp, const float *phi,
                 const float *nrm, const fsm_state &s, int n, const carrot_params &p,
                 float *carrot_out, int num_threads = 0, thread_pool *pool = nullptr);

// ─── CUDA drive (device-resident; validation on this box, bench on a GPU box) ──
// Defined in nav/drive.cu, compiled only when CVC_ENABLE_CUDA. The nav .cu is
// built WITHOUT --use_fast_math (-fmad=false, IEEE div/sqrt) so it stays
// float-equivalent to the CPU/torch reference — the deployment GPU path a
// renderer/game engine uses when N outgrows the CPU. These allocate/copy per
// call (a launcher; the fused device-resident sim_world.cu is the next step).

// GPU bilinear sample of plane 0 at `n` normalized positions, float-equivalent to
// sdf_sample. Writes phi_out[n] + unit normal_out[n*2]. Runs on the default GPU.
// True when a CUDA device is actually present, so a test or a host can skip the
// GPU path instead of dying in cudaMalloc. Mirrors
// material_rollout_cuda_available(); compiled to `false` without CVC_ENABLE_CUDA.
bool drive_cuda_available();

void sdf_sample_cuda(const field_stack &f, const float *on, int n, float *phi_out,
                     float *normal_out);

// GPU bicycle rollout with GIVEN coefficients — the device twin of the CPU
// `bicycle_rollout`, float-equivalent to it and to sdf_nav.bicycle_rollout.
// Updates o[n*2], th[n], sp[n] in place and writes minclr_out[n]. Shared field
// (plane 0). `drive_step_cuda` fuses coef_feats + the MLP + this; the unfused
// entry point exists so the vehicle math can be validated against the torch
// reference WITHOUT a trained net in the comparison — which the CPU side always
// had and the GPU side did not, leaving the device rollout unattestable.
void bicycle_rollout_cuda(const field_stack &f, float *o, float *th, float *sp, const float *goal,
                          const float *al, const float *be, const float *ga, int n,
                          const veh_params &v, float *minclr_out);

// GPU fused drive tick (sample -> coef_feats -> coef_mlp -> bicycle nsub), one
// thread per agent, float-equivalent to drive_step. Updates o[n*2], th[n], sp[n]
// in place and writes minclr_out[n]. Shared field (plane 0). It takes what drive_step
// takes: the grip, risk and slope look-ahead columns (a risk net reads the terrain's risk),
// the terrain's grade force and barrier (veh_params::terrain) and the slope governors
// (veh_params::slope). drive_step_material_cuda adds the material stack and the learned lam
// heads. Optional tel[n]: drive_telemetry as drive_step fills it; null (default) is inert. Not
// ported: the plant arm (veh_params::plant, refused) and the per-agent disc offsets
// (body_offsets_col, not read).
void drive_step_cuda(const field_stack &f, float *o, float *th, float *sp, const float *carrot,
                     const coef_mlp &model, int n, const veh_params &v, float *minclr_out,
                     drive_telemetry *tel = nullptr);

// drive_step_material on the GPU: drive_step_cuda plus the material force (soft and hard,
// into F and the steering bias), the risk look-ahead on the material stack (the worse of it
// and the terrain's at each probe), and a lam-head net's learned lam_soft / lam_hard (col 3 /
// col 4, sigmoid-scaled for kFlagLamSigmoid, times mat.lam_soft_scale / lam_hard_scale).
// Material plane 0 (no map_id). Float-equivalent to drive_step_material with map_id null.
void drive_step_material_cuda(const field_stack &f, float *o, float *th, float *sp,
                              const float *carrot, const coef_mlp &model, int n,
                              const veh_params &v, const material_drive &mat, float *minclr_out,
                              drive_telemetry *tel = nullptr);

} // namespace nav
} // namespace cvc

#endif // __CVC_NAV_DRIVE_H__

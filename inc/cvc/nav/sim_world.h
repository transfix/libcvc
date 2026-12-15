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

// sim_world.h — the pure-C++ reactive swarm runtime (port P6).
//
// The owning aggregate that runs the whole GRL-SNAM swarm with NO libtorch and
// NO Python: it holds the shared belief, the SDF field, the coefficient policy
// and the struct-of-arrays agent columns, and its step() ties together the
// already-ported pieces — the belief sense (grid_nav sense_batch), the
// occupancy/field rebuild (belief_occupancy + build_sdf), the carrot FSM
// (drive.carrot_step) and the fused drive (drive.drive_step). This is what a
// renderer / game engine embeds to draw thousands of vehicles reacting to a live
// map. Belief is M planes via a per-agent map_id — shared (M=1, the
// thousands-of-agents path), clustered (K groups), or private (M=N, the
// fog-of-war twin) — mirroring the Python Swarm's belief_mode. Float-equivalent
// to the torch Swarm; gated behaviorally, not bit-for-bit
// (docs/CVCNAV_CPP_PORT_ROADMAP.md P6).

#ifndef __CVC_NAV_SIM_WORLD_H__
#define __CVC_NAV_SIM_WORLD_H__

#include <cstdint>
#include <cvc/nav/belief_material.h>
#include <cvc/nav/coef_mlp.h>
#include <cvc/nav/drive.h>
#include <cvc/nav/grid_nav.h> // sense_scratch
#include <cvc/nav/intent.h>
#include <cvc/nav/material.h>
#include <cvc/nav/nav_stats.h>
#include <cvc/nav/plant_types.h>
#include <cvc/nav/terrain.h>
#include <cvc/nav/vehicle_route.h> // route_corridor
#include <cvc/nav/yield.h>
#include <limits>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace cvc {
class app;         // the state tree's owner (pull / publish)
class thread_pool; // injected fork-join executor for step()
namespace nav {

class sim_world {
public:
  // How belief is grouped across agents (the C++ counterpart of the Python
  // Swarm's belief_mode). shared = one plane all agents sense into / sample from
  // (M == 1, the thousands-of-agents deployment path); clustered = K groups, one
  // belief plane each; private = one plane per agent (M == N, the fog-of-war
  // twin). Agents in different planes are isolated — one's sensing never touches
  // another's map.
  enum class belief_mode { shared, clustered, private_belief };

  struct config {
    int rows = 0, cols = 0;
    double min_x = 0, min_y = 0, max_x = 0, max_y = 0, cx = 0, cy = 0, scale = 1.0;
    double range_m = 60.0; // sensor
    int n_rays = 240;
    double fov_rad = 6.283185307179586;
    veh_params veh;         // vehicle + integration params (rr/d_hat/dt/vmax/... /nsub)
    float reach_tol = 0.8f; // normalized "arrived" radius (also drives park)
    // The carrot FSM's progress thresholds, in units of libcvc's default frame's
    // (carrot_params::progress_scale: nav scale / 0.05). 1 keeps swarm.py's.
    float carrot_progress_scale = 1.0f;
    // ARRIVAL (both default false = OFF, byte-identical). `stop_at_goal`: the drive holds each
    // agent's speed toward its goal to the speed from which it stops there (veh_params::stop_at),
    // so it comes to rest at the goal rather than meeting it at the speed the goal's pull leaves
    // and parking past it. A goal that moves every tick (a follower's slot) is trailed by about
    // the vehicle's stopping distance, so leave it off for those. `park_hold`: on the kinematic
    // arm a parked agent brakes to a stop at a_max and holds, as the plant arm's park brake
    // stops one at a_brake. Without it the parked carrot (2 v straight ahead) and the goal's
    // pull can hold a speed: a Humvee-sized agent parked at 5.5 m/s drove on to the map's edge.
    bool stop_at_goal = false;
    bool park_hold = false;
    // THE PLANT ARM'S TIGHT TURNS (default false = OFF, byte-identical; plant_drive::backing): a
    // vehicle on a plant that must turn hard with a wall within its stopping distance ahead backs
    // up with its wheels the other way until it has a wheelbase of room (a three-point turn), and
    // the stopping governor takes the wall ahead whatever way its measured speed points. Without
    // it a Humvee on Jolt that met a wall it had to turn along stood there: the kinematic arm
    // creeps into the wall's margin to turn, which a vehicle with mass and a turning circle cannot.
    bool plant_turns = false;
    // THE PLANT ARM'S ROOM FOR EACH OTHER (default false = OFF, byte-identical; plant_drive::peers
    // and ::give_way): a vehicle on a plant brakes for another of this world's agents in its lane
    // ahead within its stopping distance, as for a wall, and backing up for one behind it; one
    // held at rest by another at rest for 1 s backs off with its wheels the other way and passes
    // it (on its right, as two meeting head on both turn right), held as state so jitter cannot
    // flip it. Without it a Jolt fleet's vehicles pushed into each other at full throttle and
    // stood there: min_gap moves positions, which cannot move a body, and the drive braked only
    // for walls and people. The kinematic arm is unchanged.
    bool plant_give_way = false;
    int sense_every = 4;
    bool freeze_sense = false; // static known map: skip the sense/rebuild path
    double l_occ = 2.2, l_free = -1.4, l_clamp = 8.0;
    bool optimistic = true; // unknown-space policy
    double p_thresh = 0.5, band = 0.15, ttl_s = 4.0;
    // Inter-agent separation (optional swarm collision avoidance). Each tick,
    // nudge every agent's carrot away from peers within `sep_radius` (normalized
    // units, like o/goal) with strength `sep_gain`. Both default 0 = OFF, so
    // single-agent, fog and finale runs are byte-unchanged. This is the swarm
    // counterpart to the squad's peer stamping: mode-agnostic (per-agent,
    // independent of the belief planes, which are shared in the scale path), via
    // the neighbors_within_radius spatial hash (grid_nav.h). It steers the
    // reactive drive AROUND neighbours instead of through them.
    float sep_radius = 0.0f;
    float sep_gain = 0.0f;
    // With the separation on, a peer AHEAD within sep_radius also turns the agent right: its
    // carrot moves to the agent's right by sep_side times the strongest such peer's weight (1 at
    // contact, 0 at the radius) times the carrot's distance (0.5: up to about 27 degrees). Two
    // agents meeting head on both swing right and pass, where the push along the line between them
    // alone only slows them. Default 0 = OFF (byte-unchanged runs).
    float sep_side = 0.0f;
    // How far ahead a peer starts that turn (normalized units; it must also be within sep_radius
    // of the agent's line); 0 or less than sep_radius: sep_radius.
    float sep_side_radius = 0.0f;

    // HARD inter-agent de-overlap (default 0 = OFF). sep_radius/sep_gain above only NUDGE the
    // carrot, so under a forced convergence (a turn-around, a goal that moves behind the column)
    // agents can still interpenetrate. When min_gap > 0, step() runs a short position-level
    // relaxation AFTER the drive that pushes any two agents whose centres are closer than min_gap
    // (normalized units, like o/goal) apart to exactly min_gap, skipping a push that would land an
    // agent inside a truth-occupied cell (never shove a vehicle into a building). It is pairwise
    // and self-excluding, and independent of the belief planes, so it composes with shared belief
    // and GUARANTEES agents never visibly overlap regardless of what the routing asks for.
    float min_gap = 0.0f;
    int min_gap_iters = 4; // relaxation sweeps per step (a few converge a short column)
    // With min_gap: the agents at rest (arrived, parked) are kept apart too, pushed like the
    // others, so a crowd at one goal spreads instead of stacking. Default false: only the agents
    // still driving (byte-unchanged runs).
    bool min_gap_parked = false;
    // With min_gap: the gap is measured between points this far ahead of each agent along its
    // heading (normalized units): a vehicle's middle, its position being its rear axle. Default 0:
    // between the positions themselves.
    float min_gap_ahead = 0.0f;

    // Where scatter_free() places agent starts and goals. `scattered` (default)
    // picks each uniformly at random from every free cell — the original look.
    // `opposed` clusters every start into a band on one edge of the map and every
    // goal into the opposite edge, so the swarm reads as a deliberate cross-map
    // migration instead of a random tangle (a fleet's `spawn: opposed`).
    enum class spawn { scattered, opposed };
    spawn spawn_layout = spawn::scattered;
  };

  // truth / prior_occ are row-major rows*cols uint8; the initial field is built
  // from prior_occ. o/goal are [n*2] normalized (centered) start/goal; color is
  // [n*3] (renderer passthrough). `model` is moved in. `map_id` (optional, [n])
  // selects each agent's belief plane; `n_planes` is the plane count M. Pass
  // map_id == nullptr for shared belief (M forced to 1). Every plane is seeded
  // from prior_occ and diverges as its agents sense.
  sim_world(const config &cfg, const std::uint8_t *truth, const std::uint8_t *prior_occ,
            coef_mlp model, const float *o, const float *goal, const float *color, int n,
            const int *map_id = nullptr, int n_planes = 1);

  // Convenience factory: build a sim_world from one occupancy grid (used as both
  // the truth and the initial known map), auto-scattering `n_agents` starts +
  // goals on free cells (occ == 0) with random colors — the few-line path for a
  // pure-C++ host (e.g. a cvcGL scene rasterized to occupancy) to drop navigating
  // agents in. `model` is moved (use coef_mlp::default_biased() for zero-setup).
  // `mode` picks the belief grouping: shared (M=1), private (M=n_agents), or
  // clustered into `clusters` groups (k-means-lite on start positions). A seed is the same agents
  // and groups on every standard library.
  static sim_world from_occupancy(const config &cfg, const std::uint8_t *occ, coef_mlp model,
                                  int n_agents, unsigned seed = 0,
                                  belief_mode mode = belief_mode::shared, int clusters = 1);

  // Scatter `n` starts + goals on free cells (occ == 0) with random colors,
  // seed-deterministic — the shared core of from_occupancy (reused by the CUDA
  // twin so both scatter identically), and the same cells on every standard
  // library. Writes o[n*2], goal[n*2] (normalized, centered) and color[n*3].
  static void scatter_free(const config &cfg, const std::uint8_t *occ, int n, unsigned seed,
                           float *o, float *goal, float *color);

  // Advance one fixed-dt tick: sense (gated) -> rebuild -> carrot FSM -> drive ->
  // reached/park. Threaded across agents / the sense fold.
  void step(int num_threads = 0);

  // Inject the thread pool step()'s batched kernels fan out through. Borrowed, not
  // owned (typically a cvc::app's pool); pass nullptr (the default) to fall back to
  // the spawn-per-call path. No global/singleton — the caller owns the pool and
  // hands it in. Set it once before stepping.
  void set_thread_pool(cvc::thread_pool *pool) { pool_ = pool; }

  // Inject a generic external per-agent force into the drive. When set
  // (ext.sample != nullptr) step() routes the drive through drive_step_ext, summing
  // this force into the SAME accumulator as F_rep/F_goal (and the steering bias when
  // ext.steer) — the sanctioned ext_force port (drive.h). With a material stack also
  // set, step() fuses the two through drive_step_material_ext: the ext force joins the
  // material drive's accumulator and steering bias the same way. The core stays
  // physics-agnostic: a downstream consumer (with its own domain-specific force)
  // supplies the callback + its state via ext.user, which must outlive stepping. A
  // null sample (the default) is byte-identical to the plain drive.
  void set_ext_force(const ext_force &ext) { ext_ = ext; }
  void clear_ext_force() { ext_ = ext_force{}; }

  // Per-agent footprint radii (heterogeneous fleet): rr[i] / body_rr[i] (normalized,
  // [n]) override the shared cfg.veh.rr / body_rr for agent i. Pass rr==nullptr (the
  // default state) to clear back to the homogeneous scalar. Copied in; the columns are
  // owned by the sim_world. body_rr may be null (keeps the scalar body_rr).
  void set_vehicle_radii(const float *rr, const float *body_rr, int n);
  void clear_vehicle_radii() {
    rr_col_.clear();
    body_rr_col_.clear();
    cfg_.veh.rr_col = nullptr;
    cfg_.veh.body_rr_col = nullptr;
  }

  // Per-agent MASS (kg, [n]). The kinematic drive ignores mass; this is carried for the
  // fuel model + telemetry. Copied in; owned here. Pass mass==nullptr to clear.
  void set_vehicle_mass(const float *mass, int n);
  // Read back per-agent mass into out[n] (the scalar cfg.veh.mass where no column is set).
  void vehicle_mass(float *out) const;

  // Per-agent DIMENSIONS (metres, [n]): width feeds corridor-fit AND derives the drive
  // footprint (rr[i] = width_m[i]/2 in normalized units, so a wider vehicle keeps more
  // clearance); length is carried for corridor-fit / telemetry. Pass width_m==nullptr to
  // clear the derived footprint back to the scalar. length_m may be null.
  void set_vehicle_dims_m(const float *width_m, const float *length_m, int n);
  // Read back per-agent width/length metres into w_out[n]/l_out[n] (either may be null).
  void vehicle_dims_m(float *w_out, float *l_out) const;

  // Per-agent KINEMATICS ([n]): top speed (normalized m/s), longitudinal accel limit, and
  // wheelbase L (normalized), overriding the shared cfg.veh.vmax / a_max / L for agent i.
  // Any of the three pointers may be null to keep that param at the scalar. Copied in;
  // owned here. Pass all three null to clear back to the homogeneous scalars.
  void set_vehicle_kinematics(const float *vmax, const float *a_max, const float *L, int n);
  // Read back per-agent vmax/a_max/L into the given [n] buffers (any may be null).
  void vehicle_kinematics(float *vmax_out, float *a_max_out, float *L_out) const;

  int size() const { return n_; }
  int planes() const { return M_; } // belief-plane count (M): 1 shared, N private
  // A new belief plane, planes() before the call: seeded from the prior map the world was built
  // with, as the constructor seeds each one, or (copy_of in [0, planes())) a copy of what that
  // plane knows (its log-odds, fog tiers and dynamic layer). Its field is built at once, and with
  // belief material its material plane too, from what it has seen. Throws std::invalid_argument
  // for copy_of out of range, and std::logic_error with set_material's per-group planes
  // (planes > 1), which have none for a new group. Between steps.
  int add_plane(int copy_of = -1);
  // Remove belief plane m (and its material plane, when there is one per plane); planes past it
  // move down one, and so do their agents' plane ids. Throws std::invalid_argument for m out of
  // range, and std::logic_error while an agent is in it or for the last plane.
  void remove_plane(int m);
  int rows() const { return rows_; }
  int cols() const { return cols_; }
  // Per-agent belief-plane id [n] (each in [0, M)) — lets a renderer colour agents
  // by their group (shared: all 0; clustered: group id; private: 0..n-1).
  const int *agent_planes() const { return map_id_.data(); }
  long tick() const { return gstep_; }
  // Bumps once per sense tick on which at least one plane's composited occupancy —
  // and therefore its SDF field — changed (and once at construction). A belief flip
  // that leaves every plane's occupancy unchanged does not bump it.
  int field_version() const { return field_ver_; }
  // The signed-distance field the drive reads, every plane's phi and normals (phi in the normalized
  // frame), borrowed: valid until the next rebuild (field_version). A dynamic plant's compliant
  // contact reads it (physics::dyn_bike_plant::sdf_field).
  field_stack field() const { return field_view(); }
  // Per-belief-plane BELIEF-FLIP counter: on a sense tick it bumps once per agent sensing into
  // plane m whose update flips some cell's log-odds sign (p crossing 0.5). It is NOT a raster
  // version. belief_occ(m) can change with no bump: a planning-threshold crossing that is not a
  // sign flip (p_thresh / band / unknown policy), or an add_obstacle() stamp entering or expiring
  // (ttl_s). ever_seen(m) / last_visible(m) change whenever a field of view moves, also with no
  // bump. Conversely a flip that crosses no planning threshold bumps it with every raster
  // unchanged. Gate raster re-uploads on raster_version(m) instead; field_version() is the
  // world-level occupancy/field change signal. Kept with this meaning for existing callers.
  // Out-of-range m returns -1.
  int plane_version(int m) const {
    return (m >= 0 && m < static_cast<int>(version_.size())) ? version_[m] : -1;
  }
  // Per-belief-plane RASTER version: bumps exactly once per sense tick on which any byte of plane
  // m's published rasters changed — belief_occ(m) (the composited occupancy, so threshold
  // crossings and add_obstacle() stamps appearing or expiring by ttl_s included), ever_seen(m) or
  // last_visible(m) — and never otherwise (an unchanged tick, or a version-only belief flip,
  // leaves it alone). The rasters only change on a sense tick, so this is the exact per-plane
  // dirty signal for re-publishing them (cvc::gl::publish_nav_rasters). 0 at construction.
  // Out-of-range m returns -1.
  int raster_version(int m) const {
    return (m >= 0 && m < static_cast<int>(raster_version_.size())) ? raster_version_[m] : -1;
  }

  // Renderer snapshot into caller buffers (any may be null): pose in WORLD
  // metres, heading (rad), speed (world m/s), FSM mode (0 seek / 1 wall),
  // reached flag. `field_data()` is the [M,3,H,W] SDF texture block (by ref;
  // plane m at m*3*H*W).
  void snapshot(float *pos_world, float *heading, float *speed, int *mode,
                std::uint8_t *reached) const;
  // Per-agent goal positions in WORLD metres ([n*2], snapshot's conversion) —
  // lets a renderer draw where each agent is trying to go.
  void goals_world(float *out) const;
  // Per-agent live carrot (the FSM's current steering target) in WORLD metres
  // ([n*2]); before the first step() it falls back to the goals. Watching the
  // carrot deflect around obstacles IS the reactive drive, made visible.
  void carrots_world(float *out) const;
  // Per-agent MIN CLEARANCE over the last step(): the smallest footprint-to-wall
  // signed distance seen across the tick's substeps, in NORMALIZED units (world
  // metres = value / cfg.scale). <= 0 means the footprint penetrated a wall this
  // tick. The drive already computes this per tick (min over substeps); this
  // exposes it instead of discarding it. `out` is [n]; before the first step()
  // it is filled with a large sentinel (no clearance measured yet).
  void min_clearance(float *out) const;
  // Same, but in WORLD metres (min_clearance() / cfg.scale), matching the
  // goals_world()/carrots_world() convention so a metres-based consumer (nav_stats)
  // reads clearance directly instead of hand-converting. The unmeasured sentinel is
  // preserved verbatim (not scaled), so it stays recognizable to a sentinel guard.
  // `out` is [n].
  void min_clearance_world(float *out) const;
  const float *field_data() const { return field_.data(); }

  // The agents' columns as the drive keeps them, in the normalized frame: positions and goals
  // [n*2], headings (rad) and speeds [n]. Borrowed: valid until the next step() or agent change.
  // An input trace (cvc/nav/sim_world_trace.h) records a world's start and hashes its state from
  // these, exactly, where snapshot()'s world frame rounds.
  const float *positions_normalized() const { return o_.data(); }
  const float *goals_normalized() const { return goal_.data(); }
  const float *headings() const { return th_.data(); }
  const float *speeds_normalized() const { return sp_.data(); }
  // The prior map the belief planes were seeded from ([rows*cols], as the constructor's).
  const std::uint8_t *prior() const { return prior_.data(); }

  // Per-agent DRIVE TELEMETRY for the last step() — the diagnostics the drive already computes each
  // tick (drive_telemetry, drive.h): the CoefMLP coefficients (alpha/beta/gamma, lam_soft),
  // underfoot grip mu + material risk mrisk, applied external force (ext_fx/fy), final
  // steer/curvature, worst barrier clearance + its binding flag. The drive discards these unless
  // asked; this captures them. OFF by default and BYTE-IDENTICAL when off (the drive_step* `tel`
  // out-param stays null — the same null-off house pattern ext_force/material use), because
  // capturing costs a per-agent write. Turn it on with set_capture_drive_telemetry(true) BEFORE the
  // step()s you want to read; the pointer is valid until the next step()/reconfigure. Returns
  // [size()] (the last captured tick; drive_telemetry's defaults from turning capture on until the
  // first captured step()) or nullptr when capture is off.
  // A stats consumer maps each entry to the reducible nav_stats drive_sample POD (see nav_stats.h)
  // to feed nav_samplers::drive.
  void set_capture_drive_telemetry(bool on);
  bool capture_drive_telemetry() const { return capture_tel_; }
  const drive_telemetry *drive_telemetry_data() const {
    return (capture_tel_ && static_cast<int>(tel_.size()) == n_) ? tel_.data() : nullptr;
  }

  // Epistemic read surface ([rows*cols] rasters) — lets a renderer draw honest
  // belief-vs-truth: truth() is the world as it IS; belief_occ(m) is plane m's
  // current planning raster (belief & ~truth = a phantom the agents believe);
  // ever_seen(m) / last_visible(m) are plane m's fog tiers (remembered vs in
  // view right now). Plane pointers index m*rows*cols into the [M,H,W] blocks.
  const std::uint8_t *truth() const { return truth_.data(); }
  const std::uint8_t *belief_occ(int m) const {
    return occ_.data() + static_cast<std::size_t>(m) * rows_ * cols_;
  }
  const std::uint8_t *ever_seen(int m) const {
    return everseen_.data() + static_cast<std::size_t>(m) * rows_ * cols_;
  }
  const std::uint8_t *last_visible(int m) const {
    return lastvis_.data() + static_cast<std::size_t>(m) * rows_ * cols_;
  }
  // Plane m's belief log-odds [rows*cols] (> 0 believed occupied, clamped to +-l_clamp), the
  // state belief_occ(m) is thresholded from; null for an out-of-range m. It changes on a sense
  // tick, often with no raster_version bump (most updates cross no threshold), so a viewer polls
  // it.
  const float *logodds(int m) const {
    return m >= 0 && m < M_ ? logodds_.data() + static_cast<std::size_t>(m) * rows_ * cols_
                            : nullptr;
  }
  // Plane m's dynamic layer [rows*cols]: the sim time (tick * veh.dt, s) each cell was last marked
  // by add_obstacle(), -inf where never. A mark occupies its cell while now - stamp <= ttl_s, from
  // the next sense tick (belief_occ composites it then). Null for an out-of-range m.
  const double *dynamic_stamps(int m) const {
    return m >= 0 && m < M_ ? dyn_stamp_.data() + static_cast<std::size_t>(m) * rows_ * cols_
                            : nullptr;
  }

  // Live-scene edits (for the threading layer): retarget agent i (normalized
  // goal) keeping its escape state; stamp a decaying obstacle blob (a centered
  // radius over the cell rect, matching Swarm.add_obstacle) into the dynamic
  // layer. NOTE: the dynamic layer is only composited into the planning surface
  // on a SENSE tick, so add_obstacle takes effect only when freeze_sense == false
  // (the fog path). Under freeze_sense == true (the static-map deployment path)
  // it is inert — rebuild the field from a fresh occupancy to change a static map.
  void retarget(int i, float gx_n, float gy_n);
  // Agent i's command for the next step() only, in place of the drive's: the bicycle angle
  // (rad, + left) and the acceleration along the heading (normalized / s^2; from rest a
  // negative one backs up, as the bicycle's speed may fall to -0.25 vmax with allow_reverse).
  // On the kinematic arm the agent integrates the bicycle with it (nsub substeps, the steer
  // within the lock, the speed within [sp_min, vmax]); on a plant it is the plant's command. On
  // either, the acceleration is held to the speeds the drive's command is: the agent's top speed
  // (on a plant the lower of its and vmax) and, with veh_params::risk_governor, its cap
  // (risk_speed_cap). For a route_follower backing a vehicle up, or stopping it at a cusp. A
  // parked agent takes it too.
  //
  // `weight` below 1 blends instead, on a plant: the command is (1 - weight) of the drive's
  // (a parked agent's: its park brake) and `weight` of this one, steer and acceleration alike,
  // and then the holds above apply to it. 0 leaves the drive's command, held the same way. The
  // kinematic arm's drive steers each substep, so it has no one command to blend with: there a
  // weight below 1 throws std::invalid_argument, as does one outside [0, 1].
  void override_command(int i, float steer, float accel, float weight = 1.0f);
  // Put agent i at (x, y) (normalized) with a heading (rad) and a speed (normalized / s), on the
  // kinematic arm. A plant owns its vehicles' poses, so with one this does nothing and returns
  // false.
  bool set_pose(int i, float x_n, float y_n, float heading, float speed = 0.0f);
  void add_obstacle(int r0, int r1, int c0, int c1);
  // Replace the world as it is: `truth` is rows*cols uint8, row-major, as the constructor's (a
  // wall raised or taken down, or a moving vehicle's footprint each tick). truth() reads it back
  // at once; the agents learn it as the constructor's truth, by sensing: from the next sense tick,
  // where a ray reaches it, and under freeze_sense never. What was derived from the truth before
  // keeps it: the material gate surface (set_material again to refresh it). A physics plant's
  // colliders are its own world's, which the caller changes with it.
  void set_truth(const std::uint8_t *truth);

  // ── agents at run time ──────────────────────────────────────────────────────
  // Every agent has an id, stable for its life and never reused: the constructor's are 1..n in
  // order, and each add_agent() takes the next. An index (every [n] column, every `i` argument)
  // is a position: add_agent() appends, and remove_agent() closes the gap, keeping the others'
  // order, so each index past the removed one drops by one. A host that holds an index across a
  // removal (an ext_force's user state, a channel's held intents, a route) maps it again through
  // index_of(). Between steps, on the thread that steps the world.
  struct agent_spec {
    float x = 0.0f, y = 0.0f;           // where it starts (normalized)
    float goal_x = 0.0f, goal_y = 0.0f; // where it goes (normalized)
    // Its heading (rad); not finite (the default) faces the goal.
    float heading = std::numeric_limits<float>::quiet_NaN();
    float speed = 0.0f;                     // normalized / s
    float color[3] = {0.8f, 0.8f, 0.8f};    // primary, as the constructor's color
    float color2[3] = {0.8f, 0.8f, 0.8f};   // secondary
    int plane = 0;                          // its belief plane, in [0, planes())
    // A belief plane of its own (add_plane(), seeded from the prior map), in place of `plane`.
    bool own_plane = false;
    int vehicle = -1; // with a plant: which of its vehicles (vehicle_plant::add_vehicle)
    int team = 0;                           // as set_team
    float priority = 0.0f;                  // as set_priority
    std::string name;                       // as set_name
    std::shared_ptr<const coef_mlp> policy; // null: policy 0 (set_policy)
    std::string policy_key;                 // as set_policy's
  };
  // Add an agent and return its id. Its per-agent settings are the world's defaults: the scalar
  // vehicle (a per-agent column gets the scalar), no override, no intent path. With a plant set,
  // the plant adds its vehicle (vehicle_plant::add_vehicle, `vehicle`) at rest at the start, so
  // `speed` is not used, and the agent reads its pose and limits back from it. While nav_stats is
  // armed the agent joins its episode from here (nav_stats_collector::add_agent). Throws
  // std::logic_error with a plant that cannot take vehicles at run time
  // (vehicle_plant::resizable), and std::invalid_argument for a plane out of range or a start or
  // goal that is not finite; on a throw nothing has changed.
  std::uint64_t add_agent(const agent_spec &a);
  // Remove the agent with this id; false if there is none. A plant removes its vehicle. When no
  // other agent is in its belief plane and there is more than one, the plane goes too
  // (remove_plane), so a private-belief world keeps one plane per agent. Throws as add_agent does.
  bool remove_agent(std::uint64_t id);
  // Agent i's id (0 out of range), and the index of the agent with this id (-1 for none).
  std::uint64_t id_of(int i) const;
  int index_of(std::uint64_t id) const;
  const std::uint64_t *ids() const { return ids_.data(); } // [size()]

  // ── identity ────────────────────────────────────────────────────────────────
  // Each agent's name, team, two colours and metadata (the user's own key/value pairs, which
  // nothing in nav reads). The primary colour is the constructor's `color`; the secondary
  // starts as it. The team is set_team's. identity_revision() bumps on every change to these and
  // on every add or remove. Out-of-range indices throw std::out_of_range.
  void set_name(int i, std::string name);
  const std::string &name(int i) const;
  int team(int i) const;
  // Either colour may be null to keep it; rgb in [0, 1].
  void set_colors(int i, const float *primary, const float *secondary);
  void colors(int i, float *primary, float *secondary) const;
  // An empty value removes the key.
  void set_metadata(int i, const std::string &key, const std::string &value);
  const std::map<std::string, std::string> &metadata(int i) const;
  long identity_revision() const { return ident_rev_; }

  // ── a policy per agent (nav@1, drive_step_policies) ─────────────────────────
  // Policy 0 is the constructor's model, and every agent starts on it. set_policy gives agent i
  // another: agents given the same non-empty `key` share one policy (the first model given under
  // it), as do agents given the same model with an empty key, and each policy runs as one batch
  // over its agents. A policy no agent uses any longer is dropped, and the later ones move down.
  // policy_library loads a nav@1 policy once per content hash and gives the key to pass here. A
  // policy's features (grip, risk, slope) must be ones the world provides, or step() throws as
  // drive_step_policies does. Throws std::invalid_argument for a null model.
  void set_policy(int i, std::shared_ptr<const coef_mlp> model, const std::string &key = "");
  void reset_policy(int i); // back to policy 0
  int policy_count() const { return 1 + static_cast<int>(policies_.size()); }
  int policy_of(int i) const;
  const coef_mlp &policy(int p) const;
  const std::string &policy_key(int p) const; // "" for policy 0

  // ── yielding: agents that get out of each other's way (nav/yield.h, nav/intent.h) ──
  // Off by default (yield_config::horizon_s 0): runs are byte-unchanged. On, every step()
  // publishes each agent's intent (its pose, speed, priority and the path it means to drive next)
  // to the intent channel after the carrot FSM, asks the channel what each agent has heard of the
  // others, and shifts each agent's carrot out of the paths of those it should give way to and
  // round those in its own (yield_agent), away from walls. O(n^2) with perfect comms.
  void set_yield(const yield_config &c) { yield_cfg_ = c; }

  // Agents outside this world, as points (x, y pairs) in its normalized frame: other fleets'
  // vehicles that a host runs beside it, say. The separation (sep_radius, sep_gain) steers each
  // agent's carrot away from them as it does from a peer; nothing moves them, and min_gap and
  // yielding do not see them. Kept until set again; empty: none (the default), and a run without
  // them is byte-unchanged.
  void set_foreign_agents(std::vector<float> xy) { foreign_ = std::move(xy); }
  const std::vector<float> &foreign_agents() const { return foreign_; }

  // PEOPLE IN THE WAY (ARIADNE_WORLDS.md OW7c): points (x, y pairs, normalized) that are people
  // (a holon's avatars), and how the agents brake for them. With people_brake::on, an agent the
  // drive drives (not one an override_command commands, which is its caller's to brake, nor a
  // parked one) brakes for a person in its lane ahead within its stopping distance, keeping the
  // drive's steering. Its lane is its half-width (the footprint's rr) and the person's radius,
  // widened by how far a person walking at `person_speed` gets while it stops; its front is a
  // wheelbase and its half-width ahead of its rear axle. It brakes as hard as stopping `gap` short
  // of the person needs, up to its braking (on a plant the plant's, on the kinematic arm a_max),
  // and holds a stop while the person is there. Off, or with no people (the defaults):
  // byte-unchanged.
  struct people_brake {
    bool on = false;
    float person_r = 0.0f;     // normalized: a person's radius
    float person_speed = 0.0f; // normalized / s: how fast a person may step into the lane
    float reaction_s = 0.3f;   // s before the brake takes
    float gap = 0.0f;          // normalized: how far short of the person it means to stop
  };
  void set_people(std::vector<float> xy) { people_ = std::move(xy); }
  const std::vector<float> &people() const { return people_; }
  void set_people_brake(const people_brake &c) { people_cfg_ = c; }
  const people_brake &people_brake_settings() const { return people_cfg_; }
  // Which agents braked for a person in the last step (1), [n].
  const std::vector<std::uint8_t> &braked_for_people() const { return people_braked_; }
  const yield_config &yield_settings() const { return yield_cfg_; }
  // Agent i's priority (higher goes first; all 0 by default) and team (a convoy; 0 by default),
  // as its intent carries them.
  void set_priority(int i, float priority);
  void set_team(int i, int team);
  // The path agent i announces, as a normalized polyline of `count` points, in place of the one
  // built from its carrot and goal; count 0 goes back to that. Each tick the intent takes the part
  // ahead of the agent's nearest point on it, about speed x horizon long (a route's next stretch,
  // say).
  void set_intent_path(int i, const float *xy, int count);
  // The channel intents travel on: borrowed, outliving the world's use of it; nullptr (the
  // default) = perfect comms (perfect_intent_channel). The DBG case sends them over its radios.
  void set_intent_channel(intent_channel *channel) { yield_chan_ = channel; }
  // Who gives way in a conflict; empty (the default) = priority_resolver().
  void set_yield_resolver(yield_resolver r) { yield_res_ = std::move(r); }
  // What agent i has heard, as soft keep-outs for its route planner (route_options::avoid), in the
  // sim's world units: each higher-priority agent's intended path at radius_world and cost_path,
  // and every other agent where it stands, at radius_world and cost_stand (they are counted on to
  // move). Empty before a step() with yielding on.
  std::vector<route_corridor> yield_corridors(int i, double radius_world, double cost_path,
                                              double cost_stand) const;
  // How far along agent i's own path (normalized) the nearest agent in it is, the one it passes
  // or is held behind by the passing cap; -1 none (or yielding off). A host driving it on a route
  // can plan round one that stays there.
  float yield_pass_distance(int i) const {
    return i >= 0 && i < static_cast<int>(yield_pass_.size()) ? yield_pass_[i] : -1.0f;
  }
  // Agent i's shift out of others' paths (rule 1 alone; normalized, across the world): where a host
  // holding it still should move it to make way. (0, 0) when none, or yielding is off.
  void yield_out(int i, float &dx, float &dy) const {
    const bool ok = i >= 0 && 2 * static_cast<std::size_t>(i) + 1 < yield_out_.size();
    dx = ok ? yield_out_[2 * i] : 0.0f;
    dy = ok ? yield_out_[2 * i + 1] : 0.0f;
  }
  // The last step()'s published intents ([n]) and carrot shifts ([n*2], normalized; at the carrot),
  // for a renderer or a test; null before a step() with yielding on.
  const agent_intent *intents() const {
    return yield_intents_.size() == static_cast<std::size_t>(n_) ? yield_intents_.data() : nullptr;
  }
  const float *yield_shifts() const {
    return yield_shift_.size() == static_cast<std::size_t>(2 * n_) ? yield_shift_.data() : nullptr;
  }

  // Live-tune the optional inter-agent separation (config.sep_radius/sep_gain);
  // gain 0 disables it. Lets a host toggle/scale swarm collision avoidance at
  // runtime without rebuilding the world.
  void set_separation(float radius, float gain) {
    cfg_.sep_radius = radius;
    cfg_.sep_gain = gain;
  }
  void set_separation_side(float side, float radius = 0.0f) { // config::sep_side, sep_side_radius
    cfg_.sep_side = side;
    cfg_.sep_side_radius = radius;
  }

  // Live-tune the step-fresh scalar knobs (sensor / policy / vehicle / separation) WITHOUT a
  // rebuild: step() re-reads cfg_ every tick, so a host (e.g. an Ariadne nav_settings panel) can
  // push these from the UI each frame. Copies ONLY the runtime-tunable scalars — the geometry /
  // buffer fields baked at construction (rows/cols, the min_x..max_y clip, scale/cx/cy, l_clamp,
  // spawn_layout) are IGNORED here; change those by rebuilding the world from a fresh occupancy.
  // The general complement of set_separation (kept for its focused two-arg convenience). Additive:
  // existing callers are unaffected.
  void set_live_knobs(const config &c) {
    cfg_.range_m = c.range_m;
    cfg_.n_rays = c.n_rays;
    cfg_.fov_rad = c.fov_rad;
    cfg_.veh = c.veh; // all veh_params scalars are step-fresh (drive.h)
    refresh_columns(); // the per-agent columns are the world's own, wherever c's pointed
    cfg_.reach_tol = c.reach_tol;
    cfg_.carrot_progress_scale = c.carrot_progress_scale;
    cfg_.sense_every = c.sense_every;
    cfg_.freeze_sense = c.freeze_sense;
    cfg_.l_occ = c.l_occ;
    cfg_.l_free = c.l_free;
    cfg_.optimistic = c.optimistic;
    cfg_.p_thresh = c.p_thresh;
    cfg_.band = c.band;
    cfg_.ttl_s = c.ttl_s;
    cfg_.min_gap = c.min_gap;
    cfg_.min_gap_iters = c.min_gap_iters;
    cfg_.min_gap_parked = c.min_gap_parked;
    cfg_.min_gap_ahead = c.min_gap_ahead;
    cfg_.sep_radius = c.sep_radius;
    cfg_.sep_gain = c.sep_gain;
  }
  // The current config — a host seeds its live-knob mirror + the UI defaults from this.
  const config &current_config() const { return cfg_; }

  // ── material-aware navigation (cvc/nav/material.h) ────────────────────────
  // COPIES the rasters, derives the material planes (material_build), and
  // computes the witness gate's feasibility surface as material.hard | TRUTH
  // occupancy (the oracle setting — matching the Python Swarm, which has no
  // planner; the fog-of-war FogScenario gates against belief instead). Every
  // subsequent step() evaluates the frame-wise gate per agent against its own
  // goal and drives with the material forces. Default off = byte-unchanged
  // runs (the sep_radius/sep_gain pattern).
  // `planes` == 1 (default): one shared material plane — every agent samples it
  // regardless of its belief plane (the current behavior, back-compat). `planes`
  // > 1: `risk_raw`/`hard` are [planes,H,W] stacks and one material + gate plane
  // is built per group; each agent indexes its material plane by the SAME map_id
  // as its belief plane, so every map_id must be < `planes` (throws otherwise).
  void set_material(const float *risk_raw, const std::uint8_t *hard, const material_config &mc,
                    int planes = 1);
  void clear_material() {
    mat_on_ = false;
    mat_belief_on_ = false;
  }
  bool has_material() const { return mat_on_; }

  // ── belief (observed) material (cvc/nav/belief_material.h) ──────────────────
  // set_material's planes built from what each belief plane has SEEN rather than from the
  // whole map (docs/roadmap/NAV-BELIEF-MATERIAL-ROADMAP.md). `risk_raw`/`hard` are the truth,
  // ONE [rows,cols] world plane (material is world state). One material + gate plane is kept
  // per belief plane (M of them; agents index it by map_id):
  //   - its seen mask is the sense ray-cast's field of view (== ever_seen(m) at the default
  //     range; a shorter bp.material_range_m keeps only the cells within it), or the range
  //     disc with bp.rule == seen_rule::disc;
  //   - its planes are material_build of the truth where seen and bp's pinned values elsewhere
  //     (belief_material_inputs);
  //   - its gate surface is hard_b | belief_occ(m) | (unseen, while bp.unknown_gate_hard)
  //     (belief_gate_surface): the plane's own planning raster, not truth.
  // A plane's planes are re-derived on a sense tick on which its mask grew, its gate surface
  // also when belief_occ(m) changed, at most once every `material_every` sense ticks (a change
  // in between waits for the next allowed tick). The drive and the gate are unchanged.
  // Replaces set_material and is replaced by it; clear_material() turns both off. Throws
  // std::invalid_argument under freeze_sense (nothing is ever seen), for invalid bp, for a
  // bp.material_range_m above cfg.range_m, or for material_every < 1. Memory: about 36 bytes
  // per cell per belief plane (private belief over many agents adds up).
  void set_material_belief(const float *risk_raw, const std::uint8_t *hard,
                           const material_config &mc, const belief_material_params &bp,
                           int material_every = 1);
  bool has_material_belief() const { return mat_on_ && mat_belief_on_; }
  // Plane m's material seen mask [rows*cols] 0/1; null without belief material or for an
  // out-of-range m.
  const std::uint8_t *material_seen(int m) const;
  // Plane m's derived material planes [6,rows,cols] (material_stack's channels), its gate
  // surface [rows*cols] 0/1 and that surface's metres clearance [rows*cols]; null without
  // material or for an out-of-range m. With set_material, m indexes its `planes`.
  const float *material_plane_data(int m) const;
  const std::uint8_t *material_gate_hard(int m) const;
  const float *material_clear_m(int m) const;
  // Bumps once per re-derivation of plane m's belief material planes (its seen mask grew);
  // -1 without belief material or for an out-of-range m.
  std::int32_t material_version(int m) const;
  // LIVE-tune the material force weights without re-deriving the planes. lam_soft (the soft-risk
  // reroute weight) and lam_hard (the hard-hazard weight) are read fresh every step() from mat_cfg_
  // (they never enter plane derivation — unlike sigma / hard_margin), so mutating them here takes
  // effect on the next step with no cost, exactly like set_separation. A no-op if material is not
  // attached (mat_on_ false). This is the lever a live "force bias" UI scales — e.g. a caller that
  // also scales the ext force can trade material-reroute vs ext-force steering during a drive.
  void set_material_lam(float lam_soft, float lam_hard) {
    mat_cfg_.lam_soft = lam_soft;
    mat_cfg_.lam_hard = lam_hard;
  }
  float material_lam_soft() const { return mat_cfg_.lam_soft; }
  float material_lam_hard() const { return mat_cfg_.lam_hard; }
  // LIVE authority MULTIPLIER on the reroute weights — the correct lever for a "force bias" UI when
  // a LAM-HEAD net is loaded. set_material_lam mutates the FIXED lam, which drive_step_material
  // OVERWRITES with the net's learned per-agent lam, so scaling the fixed value is silently ignored
  // for a trained policy. This factor is read fresh each step and applied to BOTH the fixed lam AND
  // the learned lam (via material_drive), so it scales a learned policy's reroute strength rather
  // than being clobbered. Default 1.0 = no-op. Leave hard=1.0 to scale soft-risk steering only and
  // never the hard-hazard safety barrier. A no-op if material is not attached.
  void set_material_lam_scale(float soft, float hard = 1.0f) {
    mat_cfg_.lam_soft_scale = soft;
    mat_cfg_.lam_hard_scale = hard;
  }
  float material_lam_soft_scale() const { return mat_cfg_.lam_soft_scale; }
  float material_lam_hard_scale() const { return mat_cfg_.lam_hard_scale; }
  // The risk governor (veh_params::risk_governor), on or off from the next step(), as
  // cfg.veh.risk_governor sets it at construction: the material's risk (and the terrain's) caps
  // each agent's speed, down to vmin at risk 1, and `probes` points out to `lookahead` along its
  // direction of travel slow it before it gets there. Speeds and the look-ahead are normalized. The
  // material's forces steer an agent off risky ground, but they slow it only by what they take
  // from its goal pull's surplus over the speed cap: an agent at its top speed driving square at a
  // hazard (no steer, and a pull worth more than the hazard's push) is not slowed at all. The
  // governor is what slows it. Throws std::invalid_argument on a negative or non-finite vmin or
  // lookahead, an onset outside [0, 1), or probes < 1.
  void set_risk_governor(bool on, float vmin = 0.0f, float onset = 0.3f, float lookahead = 0.0f,
                         int probes = 3);
  bool risk_governor() const { return cfg_.veh.risk_governor; }
  // Last tick's per-agent gate decisions (renderer/telemetry hook); valid only
  // while material is set.
  const std::uint8_t *material_gate_active() const { return mat_gate_active_.data(); }

  // ── the plant (P4, cvc/nav/vehicle_plant.h) ────────────────────────────────
  // Borrowed, and it must outlive its use; null (the default) = the fused kinematic bicycle,
  // byte-identical. set_plant attaches the plant at the agents' current poses, at rest. With a
  // plant, every step():
  //   - reads each agent back from it at the tick's start (o, th, sp);
  //   - drives with the plant arm (veh_params::plant): the controller's command, delta_cmd and
  //     a_cmd, held through the tick, with the plant-aware governors (the plant's wheelbase,
  //     steering lock and rate, latency and achievable braking, from plant_limits). A parked
  //     agent is commanded to brake at a_max;
  //   - plans with each vehicle's own envelope and size where plant_limits gives them: its
  //     a_max, vmax and cornering a_lat in place of cfg.veh's (and of set_vehicle_kinematics'),
  //     and its body as kPlantDiscs footprint discs from its tail to its nose, inset 0.7
  //     half-widths at the ends and 1.3 half-widths wide (so they cover its corners), at
  //     body_gain 1 / kPlantDiscs, in place of nav's disc or footprint;
  //   - advances the plant one tick and reads every agent back again;
  //   - measures each agent's drift: the kinematic bicycle (the plant's
  //     reference_substeps()) from the tick's start state with the same command, against the
  //     plant (report_drift);
  //   - skips the hard de-overlap (min_gap): the plant's bodies collide instead.
  // nav_stats then carries the plant's energy and building contacts when it tracks them, and its
  // plant ledger (plant_samples()) when it measures its vehicles.
  void set_plant(vehicle_plant *p);
  vehicle_plant *plant() const { return plant_; }
  // The footprint discs a plant's vehicle is covered with (plant_limits' size).
  static constexpr int kPlantDiscs = 4;
  // Agent i's planning limits as the drive uses them on the plant (normalized): its a_max, vmax
  // and cornering limit, its footprint discs' radius and kPlantDiscs offsets from the rear
  // axle. False without a plant; a limit the plant leaves at zero reads back as nav's own.
  // With the rest of the plant arm (plant_drive), a twin of the drive can give the command the
  // plant took: its wheelbase, the plant's steering lock (the fleet's tightest; 0 = nav's
  // delta_max alone), the actuator's slew limit and its angle now, the latency and the braking
  // the vehicle achieves (0 = none of that limit), whether the next tick parks it (brakes to a
  // stop at a_brake, or a_max without one) and whether the plant's measured state modulates
  // the drive (plant_modulation's gains, not read back here).
  struct plant_plan {
    float a_max = 0.0f, vmax = 0.0f, a_lat = 0.0f;
    float body_rr = 0.0f;
    float body_offsets[kPlantDiscs] = {0.0f, 0.0f, 0.0f, 0.0f};
    bool footprint = false; // the vehicles' own size, not nav's
    float wheelbase = 0.0f;
    float max_steer = 0.0f;  // rad
    float steer_rate = 0.0f; // rad/s
    float steer_now = 0.0f;  // rad, as the plant last read back
    float latency = 0.0f;    // s
    float a_brake = 0.0f;
    bool parked = false;
    bool modulated = false;
  };
  bool plant_plan_of(int i, plant_plan &out) const;
  plant_kind plant_type() const;
  // The last tick's plant-arm commands, the stopping speed each respected (normalized), and
  // each agent's drift, [size()]; null without a plant or before the first step().
  const float *plant_steer_command() const { return ptr(pl_steer_cmd_); }
  const float *plant_accel_command() const { return ptr(pl_accel_cmd_); }
  const float *plant_stop_speed() const { return ptr(pl_v_stop_); }
  const drift_sample *plant_drift() const {
    return plant_ && gstep_ > 0 && !pl_drift_.empty() ? pl_drift_.data() : nullptr;
  }
  // Each agent as the plant measured it at the end of the last tick (plant_sample, SI), [size()]:
  // what feeds nav_stats' plant ledger. null without a plant that measures them
  // (vehicle_plant::tracks_samples; never the kinematic arm) or before the first step().
  const plant_sample *plant_samples() const {
    return plant_ && gstep_ > 0 && !pl_sample_.empty() ? pl_sample_.data() : nullptr;
  }

  // How measured plant state modulates the drive (H4, plant_types.h): the plant's
  // vehicle_plant::modulation(), as of the last tick; off without a plant.
  const plant_modulation &current_plant_modulation() const { return pl_mod_; }

  // ── terrain (P5, cvc/nav/terrain.h) ───────────────────────────────────────
  // `height_m` is the sim grid's rows x cols (row 0 at min_y), copied in. Builds the slope, the
  // grade cost and the infeasible cells; then, per the config:
  //   - the grade cost's soft force and a material-style barrier join the drive (lam_grade,
  //     lam_grade_hard, H1): by default slope is a material risk the drive weighs, not a wall;
  //   - the governors take gravity along the path (governors, H2);
  //   - with block_infeasible (off by default), infeasible cells also plan as obstacles: they
  //     join every belief plane's occupancy, so the SDF's barrier keeps the agents out.
  // Default off: without terrain every tick is byte-identical. The tree's terrain does not move.
  void set_terrain(const float *height_m, const terrain_config &tc);
  // A new config for the terrain set last (no-op without one): rebuilds its planes from the same
  // heights and keeps the entry counts. Cells it newly makes infeasible join the occupancy at
  // once, and cells it frees (block_infeasible off, or a looser limit) leave it at once, a frozen
  // map's too.
  void set_terrain_config(const terrain_config &tc);
  void clear_terrain();
  bool has_terrain() const { return terrain_on_; }
  const terrain_planes &terrain() const { return ter_; }
  const terrain_config &terrain_settings() const { return ter_cfg_; }
  // Ticks each agent's footprint (the rear axle, or each body disc) touched an infeasible cell,
  // since set_terrain; [size()], or null without terrain.
  const int *infeasible_entries() const { return terrain_on_ ? ter_entries_.data() : nullptr; }

  // ── the state tree ────────────────────────────────────────────────────────
  // The world binds its own settings, as cvc::physics' world_binding and nav_plant do. Lengths,
  // speeds and accelerations there are in nav's world frame (metres), not the normalized one
  // (normalized = world x config.scale). The live settings, read by pull() and seeded with the
  // world's values when unset (an invalid value is ignored):
  //   <prefix>.nav.{range_m, n_rays, fov_rad, sense_every, freeze_sense, l_occ, l_free,
  //     optimistic, p_thresh, band, ttl_s, reach_tol, sep_radius, sep_gain, min_gap,
  //     min_gap_iters}   sensing, belief, arrival and the crowd (set_live_knobs' set)
  //   <prefix>.nav.vehicle.{vmax, a_max, a_lat_max, wheelbase, delta_max, track_width,
  //     k_steer, nsub, allow_reverse, rr, d_hat, body_rr, body_gain, mass, mu_lookahead,
  //     mu_probes}   veh_params' scalars; a per-agent column (set_vehicle_kinematics,
  //     set_vehicle_radii, set_vehicle_mass) overrides its scalar
  //   <prefix>.nav.material.{lam_soft, lam_hard, lam_soft_scale, lam_hard_scale}   with a
  //     material (set_material)
  //   <prefix>.nav.terrain.{max_grade, tip_ratio, tip_margin, sigma, lam_grade, lam_grade_hard,
  //     k_sharp, d_hat_m, block_infeasible, governors}   with a terrain; a change rebuilds its
  //     planes (set_terrain_config)
  // and what is fixed or measured, written by publish():
  //   <prefix>.nav.settings.{rows, cols, min_x, min_y, max_x, max_y, cx, cy, scale, l_clamp, dt,
  //     agents, planes, plant}
  //   <prefix>.nav.{tick, terrain.active}, and with a terrain <prefix>.nav.terrain.{gravity,
  //     limit, infeasible_cells}
  //   <prefix>.nav.agents.{count, revision, ids}   the agents and their identity_revision; ids is
  //     their ids in index order, comma-separated
  //   <prefix>.nav.agents.<id>.{index, name, team, color, color2, policy, meta.<key>}   each
  //     agent's identity: colours as #rrggbb, policy as its policy_key ("" for policy 0).
  //     Written when identity_revision() moves; a removed agent's keys are removed.
  // Every key says what it is (cvc/state/state_key_meta.h): a comment and the properties access,
  // unit and, on a knob, a recommended min and max. Call both between steps, on the thread that
  // steps the world. A plant's own knobs are its own (nav_plant::pull), and the episode's
  // stats are nav_stats' (cvcGL's publish_nav_stats).
  void pull(cvc::app &ctx, const std::string &prefix);
  void publish(cvc::app &ctx, const std::string &prefix) const;

  // ── base nav_stats (opt-in internal collector, cvc/nav/nav_stats.h) ───────
  // Arm the world's own base nav_stats_collector. Captures the CURRENT pose as
  // the episode start (so call this BEFORE the first step()) and goals_world() as
  // the goal; every later step() then folds one collector tick — pure C++, no
  // Python, so it is safe on the sim thread. Re-arming restarts the episode.
  // Default off = byte-unchanged runs (the sep_radius / material pattern). This is
  // the native path's base-stats source, the twin of the Python Swarm collector.
  // ``material_id`` (optional) is the per-position palette classifier the base collector
  // buckets time/distance by (nav_samplers::material_id, 0..kNumMaterials-1 or -1). sim_world
  // itself carries only a continuous risk plane, not a discrete palette, so the id source is
  // supplied by the caller (the Python MaterialIdRaster's twin) — decoupled from the drive's
  // material force, exactly like the C++ nav_samplers abstraction. Empty (default) leaves the
  // per-material buckets zero, byte-unchanged from before.
  void begin_nav_stats(const nav_stats_params &p = {}, const budget_policy &b = {},
                       std::string scene_id = "", unsigned seed = 0, std::string checkpoint = "",
                       std::function<int(double, double)> material_id = {});
  // Finish + return the base episode record (throws if not armed). Owner-thread
  // only — never call while a sim-thread worker is stepping.
  episode_nav_stats nav_stats() const;
  bool nav_stats_armed() const { return static_cast<bool>(stats_.v); }
  // The CoPH ledger's terms of each agent for the next step(), one per agent by index
  // (cvc/nav/coph_driver.h feeds them from apply(); D11 of docs/roadmap/NAV-COPH-ROADMAP.md). That
  // step folds them into the armed nav_stats as nav_samplers::coph; an agent past the end of
  // `samples` is untracked for it. A no-op while nav_stats is not armed, so a run without it is
  // untouched.
  void feed_coph(std::span<const coph_sample> samples);

  // ── replay (OW7j, docs/roadmap/ARIADNE_WORLDS.md) ──
  // The world's whole state, kept in memory: what its steps read and write (the agents and their
  // columns, the belief planes and fields, the plant's columns, the yielding, the drive's
  // telemetry, the step count). restore_state(s) puts it back on a world made the same way: the
  // same config, the same agents added and removed in the same order, and set up alike. What ties
  // a world to its host stays this world's: its thread pool, plant, external force, intent channel,
  // step profile and what publish() last wrote. A world restored so steps on as the saved one did,
  // bit for bit. Neither works while nav_stats is armed (std::logic_error): its record is not
  // saved. Owner-thread only, between steps.
  class saved_state {
  public:
    saved_state() = default;
    explicit operator bool() const { return static_cast<bool>(w_); }
    long step_count() const;
    int size() const;

  private:
    friend class sim_world;
    std::shared_ptr<const sim_world> w_;
  };
  saved_state save_state() const;
  void restore_state(const saved_state &s);

  sim_world(sim_world &&) = default;
  sim_world &operator=(sim_world &&) = default;

private:
  // save_state's copy and restore_state's assignment: every member but the ones kept_on_copy
  // wraps, which are this world's own (restore_state puts the host's wiring back itself).
  sim_world(const sim_world &) = default;
  sim_world &operator=(const sim_world &) = default;
  // A member that is not state: a copy starts empty and an assignment leaves it as it was.
  template <class T> struct kept_on_copy {
    T v{};
    kept_on_copy() = default;
    kept_on_copy(const kept_on_copy &) {}
    kept_on_copy &operator=(const kept_on_copy &) { return *this; }
    kept_on_copy(kept_on_copy &&) noexcept = default;
    kept_on_copy &operator=(kept_on_copy &&) noexcept = default;
  };

  // step()'s yielding pass (set_yield).
  void yield_tick(const field_stack &fs, int num_threads);

  config cfg_;
  int n_ = 0, rows_ = 0, cols_ = 0, M_ = 1;
  long gstep_ = 0;
  int field_ver_ = 0;
  cvc::thread_pool *pool_ = nullptr; // borrowed executor for step() (may be null)
  kept_on_copy<sense_scratch> sense_scratch_; // step()'s sense buffers, kept from tick to tick
  ext_force ext_{};                  // optional external force channel (null sample = off)

  coef_mlp model_; // policy 0
  // The other policies (set_policy), 1.. in order, and each agent's ([n]; empty while every agent
  // is on policy 0).
  struct policy_entry {
    std::shared_ptr<const coef_mlp> model;
    std::string key;
  };
  std::vector<policy_entry> policies_;
  std::vector<int> policy_of_;
  std::string no_policy_key_; // policy_key(0)'s: always empty
  void drop_unused_policies();
  // step()'s per-phase timing (on when CVC_NAV_PROFILE was set as the world was made): the ms
  // each phase took since the last report, and the ticks (and sensed ticks) that covers.
  struct step_profile {
    bool on = false;
    double sense = 0, rebuild = 0, sdf = 0, carrot = 0, sep = 0, gate = 0, drive = 0, yield = 0,
           overlap = 0, rest = 0, total = 0;
    long ticks = 0, sense_ticks = 0;
  };
  step_profile prof_;
  std::vector<std::uint8_t> prior_; // [rows*cols] the prior map the planes are seeded from
  std::vector<std::uint8_t> truth_;
  std::vector<int> map_id_; // [n] agent -> belief plane in [0, M)

  // Ids and identity ([n] each; color2_ [n*3]), and the next id.
  std::vector<std::uint64_t> ids_;
  std::uint64_t next_id_ = 1;
  std::vector<std::string> names_;
  std::vector<float> color2_;
  std::vector<std::map<std::string, std::string>> meta_;
  long ident_rev_ = 0;
  void check_index(int i, const char *who) const;
  // Every per-agent column, for add_agent / remove_agent: f(column, stride, fill) on each.
  template <class F> void each_agent_column(F &&f);
  void refresh_columns(); // cfg_.veh's column pointers, after the columns moved
  // What publish() last wrote under <prefix>.nav.agents: its prefix, revision and ids.
  mutable std::string pub_agents_prefix_;
  mutable long pub_agents_rev_ = -1;
  mutable std::vector<std::uint64_t> pub_agents_ids_;

  // M belief planes (contiguous, plane m at offset m*rows*cols) + per-plane
  // dynamic layer, occupancy raster, belief version (log-odds flip count) and
  // raster version (occ/ever_seen/last_visible change count, see raster_version).
  // A plane's field is rebuilt iff its composited occupancy changes (step()).
  std::vector<float> logodds_; // [M*rows*cols]
  std::vector<std::uint8_t> lastvis_, everseen_;
  std::vector<std::int32_t> version_;        // [M]
  std::vector<std::int32_t> raster_version_; // [M]
  std::vector<double> dyn_stamp_;            // [M*rows*cols], -inf where unmarked
  std::vector<std::uint8_t> occ_;            // [M*rows*cols] current planning rasters

  // M SDF fields [M,3,H,W] (plane m at m*3*rows*cols).
  std::vector<float> field_;

  // SoA agent columns
  std::vector<float> o_, goal_, th_, sp_, color_, wall_entry_, pos_hist_;
  std::vector<float> carrot_; // [n*2] last tick's FSM steering target (for renderers)
  std::vector<float> foreign_; // [m*2] set_foreign_agents: points the separation steers from
  std::vector<float> people_;  // [m*2] set_people: points the agents brake for (people_brake)
  people_brake people_cfg_{};
  std::vector<std::uint8_t> people_braked_; // [n] the last step's
  // Yielding (set_yield): its settings, channel (null = the perfect one below), resolver, each
  // agent's priority / team / announced path override, and the last tick's intents and shifts.
  yield_config yield_cfg_{};
  perfect_intent_channel yield_perfect_;
  intent_channel *yield_chan_ = nullptr;
  yield_resolver yield_res_;
  std::vector<float> yield_prio_;
  std::vector<int> yield_team_;
  std::vector<std::vector<float>> yield_path_;
  std::vector<agent_intent> yield_intents_;
  std::vector<float> yield_shift_;
  std::vector<float> yield_need_; // [n*2] the shifts before scaling to the carrot (normalized)
  std::vector<float> yield_out_;  // [n*2] their rule-1 part (out of others' paths)
  std::vector<float> yield_pass_; // [n] along its path to the one it passes nearest; -1 none
  std::vector<int> yield_pass_j_; // [n] that one's index
  std::vector<float> yield_held_; // [n] s held still behind it
  std::vector<std::uint8_t> yield_release_; // [n] its hold released (pass_hold_s)
  // The yielding's speed: agent i at speed v commanding accel, with the passing cap and the creep.
  float yield_accel(int i, float v, float accel) const;
  std::vector<int> stall_, mode_, hist_count_;
  std::vector<float> turn_, dhit_, best_, init_;
  std::vector<float>
      minclr_; // [n] min footprint-wall clearance from the last step() (see min_clearance)
  // Opt-in per-agent drive telemetry for the last step() (see set_capture_drive_telemetry /
  // drive_telemetry_data). capture_tel_ off => tel_ stays empty and the drive_step* tel arg is
  // null (byte-identical); on => tel_ is sized [n] and filled each step().
  bool capture_tel_ = false;
  std::vector<drive_telemetry> tel_;
  // The telemetry's context work (drive_telemetry::context_work): tel_ holds a captured tick's
  // coefficients, and the U at each agent's pose with them, evaluated as the next step() begins.
  bool tel_prev_ = false;
  std::vector<float> tel_ctx_u_;
  // The vehicle the drive reads this tick: cfg_.veh, or a copy with the terrain and the plant arm,
  // pointing into vplant's and pdrive's storage.
  const veh_params &drive_vehicle(veh_params &vplant, plant_drive &pdrive);
  // U_nav at agent i's pose now with the coefficients and carrot in tel_ / carrot_.
  float tel_potential(const field_stack &f, const veh_params &v, const material_stack *ms,
                      int i) const;

  // Opt-in base nav_stats collector + its per-tick scratch (members = no per-step
  // allocation). null stats_ = disarmed. See begin_nav_stats / the fold in step().
  kept_on_copy<std::unique_ptr<nav_stats_collector>> stats_;
  std::vector<float> st_pos_, st_head_, st_spd_, st_clr_;
  std::vector<int> st_mode_;
  std::vector<std::uint8_t> st_reached_;
  std::vector<double> st_clr_d_; // clearance in METRES (nav_samplers wants const double*)
  nav_samplers st_smp_;          // occupied lambda + clearance ptr, built once at arm time
  std::vector<float> rr_col_, body_rr_col_; // [n] per-agent footprint radii (set_vehicle_radii)
  std::vector<float> mass_col_;             // [n] per-agent mass kg (set_vehicle_mass)
  std::vector<float> width_m_, length_m_;   // [n] per-agent dimensions metres (set_vehicle_dims_m)
  std::vector<float> vmax_col_, a_max_col_,
      L_col_; // [n] per-agent kinematics (set_vehicle_kinematics)
  std::vector<std::uint8_t> we_valid_, tracking_, parked_, reached_, active_;

  // material state (set_material; inert while mat_on_ == false)
  bool mat_on_ = false;
  int mat_planes_ = 1; // material/gate plane count (P2a)
  material_config mat_cfg_;
  std::vector<float> mat_stack_;            // [mat_planes_,6,H,W] derived planes
  std::vector<float> mat_risk_;             // [mat_planes_,H,W] contiguous risk (ch 0) for the gate
  std::vector<std::uint8_t> mat_gate_hard_; // [mat_planes_,H,W] hard | truth
  std::vector<float> mat_clear_m_;          // [mat_planes_,H,W] metres EDT of mat_gate_hard_
  std::vector<float> mat_lam_soft_, mat_lam_hard_; // [n] per-tick columns
  std::vector<std::uint8_t> mat_gate_active_;      // [n]
  double mat_hard_margin_m_ = 0.0;
  // belief material (set_material_belief; inert while mat_belief_on_ == false)
  bool mat_belief_on_ = false;
  belief_material_params mat_bp_;
  int mat_every_ = 1;
  std::vector<float> mat_truth_risk_;                    // [H,W] the truth risk_raw
  std::vector<std::uint8_t> mat_truth_hard_;             // [H,W] the truth hard
  std::vector<std::uint8_t> mat_seen_;                   // [M,H,W] seen masks
  std::vector<std::uint8_t> mat_dirty_, mat_gate_dirty_; // [M] a re-derivation is due
  std::vector<std::int32_t> mat_version_;                // [M]
  std::vector<long> mat_last_build_;                     // [M] sense tick of the last one
  long mat_sense_ticks_ = 0;
  // Re-derive plane m's belief material planes (`planes`) and/or its gate surface (`gate`).
  void derive_belief_material(int m, bool planes, bool gate);

  // the plant (set_plant; inert while plant_ is null)
  vehicle_plant *plant_ = nullptr;
  std::vector<float> pl_latency_, pl_a_brake_, pl_steer_now_, pl_steer_rate_, pl_L_;
  float pl_max_steer_ = 0.0f;
  // [n] the vehicles' own envelope, nav's where a plant gives none; [n], [n * kPlantDiscs] their
  // footprint discs. The flags: whether any agent's plant gave that limit.
  std::vector<float> pl_a_max_, pl_vmax_, pl_a_lat_, pl_body_rr_, pl_body_off_;
  // override_command, [n], for the next step only
  std::vector<float> ov_steer_, ov_accel_, ov_weight_;
  std::vector<std::uint8_t> ov_on_;
  bool ov_any_ = false;
  bool pl_has_a_max_ = false, pl_has_vmax_ = false, pl_has_a_lat_ = false, pl_fp_ = false;
  std::vector<float> pl_steer_cmd_, pl_accel_cmd_, pl_v_stop_; // [n], the last tick's
  std::vector<std::uint8_t> pl_backing_; // [n], each one's tight turn (config::plant_turns)
  // config::plant_give_way: [4 n] each one's x, y, heading, speed at the tick's start (the drive's
  // view of the others), [3 n] its outline (ahead of and behind its rear axle, its half width),
  // [n] its giving way.
  std::vector<float> pl_peer_, pl_outline_;
  std::vector<give_way_state> pl_give_way_;
  std::vector<plant_state> pl_start_;                          // [n], the tick's start
  std::vector<drift_sample> pl_drift_;                         // [n], the last tick's
  std::vector<plant_sample> pl_sample_;                        // [n], the last tick's
  std::vector<double> st_energy_;                              // [n], nav_stats feed
  std::vector<int> st_contacts_;                               // [n], nav_stats feed
  const float *ptr(const std::vector<float> &v) const {
    return plant_ && gstep_ > 0 && !v.empty() ? v.data() : nullptr;
  }
  plant_modulation pl_mod_;
  std::vector<float> pl_gamma_scale_, pl_hard_scale_; // [n], H4
  void plant_read(); // the plant's state and limits into o_, th_, sp_ and the pl_ columns

  // terrain (set_terrain; inert while terrain_on_ is false)
  bool terrain_on_ = false;
  terrain_config ter_cfg_;
  std::vector<float> ter_height_; // the heights set_terrain was given, for set_terrain_config
  terrain_planes ter_;
  std::vector<float> ter_stack_; // [1,6,H,W] the grade cost's material planes
  material_stack ter_view_{};
  terrain_drive ter_drive_;
  friction_field ter_slope_; // the slope planes, as a two-plane field
  std::vector<int> ter_entries_;
  std::vector<int> st_entries_; // [n], this tick's, for nav_stats
  std::vector<coph_sample> st_coph_; // [n], the next step's CoPH terms (feed_coph)
  bool st_coph_fed_ = false;
  bool infeasible_at(float onx, float ony) const;

  field_stack field_view() const;
  material_stack material_view() const;
  void rebuild_all_fields(); // build every plane's SDF from its occ
  void rebuild_plane(int m); // build plane m's SDF from occ_ plane m
  // Composite every plane's occupancy from its log-odds now (and the infeasible cells, when they
  // block), rebuilding each plane that changed: set_terrain_config's, so freed cells leave.
  void recomposite_occupancy();
};

} // namespace nav
} // namespace cvc

#endif // __CVC_NAV_SIM_WORLD_H__

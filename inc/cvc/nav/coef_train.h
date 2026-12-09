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

// coef_train.h — the SELF-SUPERVISED CoefMLP trainer, in pure C++, NO libtorch
// and NO Python (the training twin of the inference port). This is the port of
// grl_snam/tools/coef_train.py: there is no dataset and no labels — the gradient
// comes straight from a differentiable rollout over a scene's SDF ("did the
// agent reach its goal without hitting a wall") back into the coefficient net.
//
// The training rollout is the SIMPLE point-mass surrogate `sdf_rollout`
// (sdf_nav.py) — sample -> IPC wall force + goal spring + damping -> integrate —
// NOT the branch-heavy bicycle used at deployment, so the whole computation
// graph is small and smooth. Reverse-mode gradients are hand-written adjoints
// (the bilinear-sample position VJP, the MLP backward, the IPC-barrier
// derivative, and the rollout chain) and validated by a finite-difference
// gradcheck (nav_coef_train_test) — a torch-independent ground truth, so
// correctness never depends on matching torch's autograd bit-for-bit (it only
// has to descend the loss). Truncated BPTT (detach every `window` steps) bounds
// the graph, exactly as the Python trainer does.
//
// Trained weights export to the same versioned `.cvcnav` (coef_mlp::save) that
// torch, the CPU forward, and the CUDA forward all read — so a policy can be
// (re)trained on the deployment box with zero torch, then dropped into the
// pure-C++ swarm (sim_world / sim_world_cuda).

#ifndef __CVC_NAV_COEF_TRAIN_H__
#define __CVC_NAV_COEF_TRAIN_H__

#include <cstddef>
#include <cstdint>
#include <cvc/nav/coef_mlp.h>
#include <cvc/nav/detail/dyn_bike.h>  // diff::dyn_bike_params
#include <cvc/nav/detail/dyn_power.h> // diff::power_params
#include <cvc/nav/drive.h>            // field_stack
#include <cvc/nav/dyn4_ledger.h>      // dyn4_ledger_tick
#include <cvc/nav/rollout_plant.h>    // rollout_plant (rollout_kind::jolt)
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
class app;
namespace world {
class world_family;
struct world_split;
struct world_input;
} // namespace world
namespace nav {

struct world_grid;
class world_scene_cache;

// A self-supervised training scene: a static occupancy world + the vehicle /
// integration meta the differentiable rollout runs under, plus reachable
// start/goal sampling. The SDF field is built once (build_sdf, no clip — matching
// the training reference in coef_train.py) and sampled by the rollout; starts and
// goals are drawn from the largest 8-connected free component so a goal is always
// reachable from its start. Build one with city_scene() (the Python "city" story)
// or occupancy_scene() (any rasterized scene, e.g. an lsystem_forest).
struct training_scene {
  std::vector<std::uint8_t> occ; // rows*cols row-major (0 = free, != 0 = obstacle)
  int rows = 0, cols = 0;
  double min_x = 0, min_y = 0, max_x = 0, max_y = 0, cx = 0, cy = 0, scale = 1.0;
  float rr = 0.15f, d_hat = 0.35f, dt = 0.06f, vmax = 0.9f;

  std::vector<float> field_data; // [3*rows*cols] built SDF (phi, nx, ny), no clip
  std::vector<int> free_cells;   // cells of the largest 8-connected free component

  field_stack field() const; // borrows field_data
  // n normalized (centered) start/goal pairs from the largest free component
  // (seed-deterministic, and the same cells on every standard library). Writes o[n*2] and
  // goal[n*2].
  //
  // Local goals: goal_max > 0 draws each goal from the component's cells whose
  // centres lie goal_min..goal_max (normalized units) from its start, uniformly
  // over those cells, instead of from the whole component; a start with none is
  // drawn again. So a policy can train and be scored at the goal distances it is
  // deployed at (a carrot some tens of metres ahead) rather than across the map.
  // goal_max == 0 (the default) is the whole component, the same draws as before.
  // Throws std::invalid_argument on a negative or inverted range, or when no start
  // drawn has a cell in range.
  //
  // clearance > 0 draws the starts only from the component's cells at least that far
  // (normalized) from an obstacle, the SDF at the cell, so a vehicle with a body fits
  // where it is put; goals are drawn as without it. 0 (the default) is any cell, the
  // same draws as before. Throws std::invalid_argument when no cell has the clearance.
  void sample_starts_goals(int n, unsigned seed, float *o, float *goal, float goal_min = 0.0f,
                           float goal_max = 0.0f, float clearance = 0.0f) const;
  // Build field_data + free_cells from occ (called by the factories).
  void build();
};

// The Python STORIES["city"] training scene shrunk to a grid×grid raster
// (city_blocks(96, rows=3, cols=3, gap=9, margin=14) rects scaled by grid/96,
// rasterized), with the city story's meta (scale 0.05, bounds ±100, rr 0.15,
// d_hat 0.35, dt 0.06, vmax 0.9). This is the SAME scene coef_train.py trains on.
training_scene city_scene(int grid = 96);

// An arbitrary caller-provided occupancy scene (0 = free). `occ` is copied. Use
// this to train directly on the map you deploy into (e.g. a rasterized
// lsystem_forest terrain) rather than the Python city.
//
// The frame: a point (x, y) of the extent is ((x - cx) * scale, (y - cy) * scale) normalized, with
// cx = cy = 0, the world's own origin. cvc::nav::configure (world_grid.h) puts a sim_world's
// centre at the grid's (cx, cy = its extent's middle) instead, so for a grid off the origin the
// two frames differ by that translation times `scale`. Training does not see it: the SDF, the
// starts and goals and a plant's batch all go through the scene's cx and cy, and the policy's
// features (the SDF at the agent, the goal's distance and direction) do not change under a
// translation. A normalized point taken from a scene (sample_starts_goals) is in the scene's
// frame, though, and cvc::physics::reach_on_plant reads a scene in this frame (its sim_world takes
// no centre). Keep a world's coordinates near its origin (a generated world's are) so the floats
// stay fine.
training_scene occupancy_scene(const std::uint8_t *occ, int rows, int cols, double min_x,
                               double min_y, double max_x, double max_y, double scale,
                               float rr = 0.15f, float d_hat = 0.35f, float dt = 0.06f,
                               float vmax = 0.9f);

// A world as the navigator sees it (world_grid.h: make_grid of a generated world, a data bundle's
// city, a flat square) as a training scene at its real size: the grid's occupancy (its edge wall
// included) over its extent in metres, at `scale` normalized units per metre, in
// occupancy_scene's frame. rr, d_hat and vmax are normalized (metres or m/s times scale), dt in
// seconds. Nothing is rescaled to fit the policy: a 1 km world is 1 km.
training_scene grid_scene(const world_grid &g, double scale, float rr, float d_hat, float dt,
                          float vmax);

// How a world becomes a training scene (train_worlds, world_scene in coef_train_worlds.h): its
// generated geometry's grid (make_grid) and the scene's frame and vehicle, lengths in metres.
struct world_scene_options {
  double cell_m = 2.0; // the grid's samples
  double half_m = 0.0; // > 0: a square this far either side of the terrain's centre; 0: all of it
  int inflate = 0;     // obstacles dilated by this many cells
  double scale = 0.05; // normalized units per metre (one unit is 20 m: the nav demos' and scrub's)
  // The vehicle the scene's clearance and speed are for: nav_scrub's (grid_scenario's Humvee),
  // so a world is trained on with the vehicle the scrubber deploys there.
  double rr_m = 1.2, d_hat_m = 3.0, vmax_mps = 8.0;
  float dt = 0.05f; // s a step
};

// The worlds a run trains on (docs/roadmap/WORLD_IDENTITY.md section 8, WI5): world ids, or a
// split and one of its roles, held out by world, never by episode. With a list, train(app) trains
// on it and train(scene) refuses it; the CUDA trainer (train_coef_mlp_cuda) takes one scene.
//
// Each fresh batch draws its world by the run's seed: batch b takes the list's
// world_draw(seed, b, size)-th world, a permutation of the list for each pass over it, so every
// world is drawn once a pass. A world's scene is built once (generate_world, its grid,
// grid_scene) and kept by its id. The history (train_config::history_path) names them: its header
// the family, the split, the role and the worlds the run draws; each step its world; each
// checkpoint the split, and the held-out evaluation's worlds and losses.
//
// The held-out evaluation, at each checkpoint, when it has worlds: the training loss (no
// gradient, nothing changes) of heldout_agents agents drawn with heldout_seed on each held-out
// world, over the horizon. Its worlds are heldout_ids, or the first heldout_count of the split's
// heldout_role ("" picks "validation" when the split lists that role). It is the CPU trainer's,
// and not on rollout_kind::jolt, whose plant holds the batch being trained (score Jolt with a
// fitness). It selects nothing unless select_heldout.
struct train_worlds {
  // World ids (the full 64 hex digits, or a prefix of at least 8), resolved through the app's
  // world registry (cvc::world::resolve_world). An id it does not know throws
  // std::invalid_argument naming it, before any training.
  std::vector<std::string> ids;
  // Or a split (cvc/world/world_family.h) and the role to train on. family is the split's family,
  // needed when a role lists index ranges (its id must be the split's); a role's listed ids go
  // through the registry as above. A sealed role cannot be trained or evaluated on.
  std::shared_ptr<const cvc::world::world_split> split;
  std::shared_ptr<const cvc::world::world_family> family;
  std::string role = "train";
  // The held-out evaluation's worlds (see above). heldout_ids must not be trained on.
  std::vector<std::string> heldout_ids;
  std::string heldout_role;
  int heldout_count = 4; // the first this many of the role; 0 = all of it
  int heldout_agents = 64;
  unsigned heldout_seed = 0x4e1du;
  // Without a fitness passed to train(): score each checkpoint by minus its mean held-out loss
  // and end on the best (train_config::checkpoint_every, rollback_drop as with a fitness). A
  // fitness given wins, and the held-out loss is recorded beside it.
  bool select_heldout = false;
  world_scene_options scene;
  // Scenes kept, the most recently used: 0 keeps every one built. A long run over a big role
  // holds rows*cols*17 bytes a world (2 m cells over a 1 km world: 4.3 MB).
  std::size_t keep = 0;
  // The scenes, shared with other trainers on the same app (made with this scene and keep); null:
  // the trainer's own, kept across its train() calls.
  std::shared_ptr<world_scene_cache> cache;
  // Where a world's inputs are on this host (cvc::world::world_input_resolver; empty: each
  // input's URI).
  std::function<std::string(const std::string &name, const cvc::world::world_input &input)> resolve;

  bool empty() const { return ids.empty() && !split; }
};

// The index (< count) of the world batch `batch` of a run with `seed` draws: pass p = batch /
// count takes a permutation of 0..count-1 keyed on (seed, p), position batch % count. Integer work
// only (a cycle-walking Feistel network over splitmix64), so the same on every platform, for any
// count up to 2^62 with no memory. Throws std::invalid_argument for count 0 or past 2^62.
std::uint64_t world_draw(unsigned seed, std::uint64_t batch, std::uint64_t count);

// Which differentiable integrator the training rollout backprops through.
//   surrogate — the smooth point-mass sdf_rollout (coef_train.py's choice); clean
//               gradient, the default. State is (o, v).
//   bicycle   — the FULL deployment kinematic-bicycle integrator, differentiated;
//               closes the surrogate->deployment gap but has non-smooth governor
//               branches. State is (o, th, sp).
//   dynamic   — the bicycle's controller driving the dynamic single-track vehicle
//               (dyn_bike_step, detail/dyn_bike.h; the vehicle-physics plan's P8b):
//               tires and their grip, load transfer, actuator lag, so the policy
//               learns what the vehicle can actually do. State is (o, th, vx) plus
//               (vy, r, delta, a); train_config::dyn is the vehicle. CPU only for now.
//   jolt      — the bicycle's controller driving a vehicle simulation (train_config::plant,
//               rollout_plant.h; the Jolt Humvee is cvc::physics::jolt_rollout): the forward is
//               the simulation's, bit for bit, and the backward is the four-wheel model's
//               (train_config::dyn4, dyn_4w's port-Hamiltonian plant) evaluated at the states the
//               simulation reached, its books calibrated to the simulation's energy ledger
//               (calibrate_dyn4). State is the model's (dyn4_state), held by the plant. CPU only.
// All share the SAME coef_feats -> CoefMLP -> loss; only the integrator differs.
enum class rollout_kind { surrogate, bicycle, dynamic, jolt };

// The point-mass surrogate's integrator (rollout_kind::surrogate). Semi-implicit Euler, the
// default, is coef_train.py's sdf_rollout (diff::surr_step). explicit_euler, which steps the
// position with the old velocity, is the integrator A/B's other arm (docs/NAV_TRAINING.md, "The
// point mass's integrator"); trained on, it costs reach. CPU only: the CUDA trainer refuses it.
enum class point_mass_integrator { semi_implicit, explicit_euler };

// Self-supervised training hyperparameters (mirror coef_train.py train()).
struct train_config {
  int steps = 400;  // outer optimization steps (each a fresh agent batch)
  int horizon = 28; // rollout steps per outer step
  int n = 192;      // agents per batch
  int window = 7;   // truncated-BPTT window (detach + optimizer step every `window`)
  int hidden = 64;  // CoefMLP hidden width
  // Adam step. This is a REFINEMENT of the hand-tuned (1,3,4) basin the net is
  // centered on, not from-scratch learning: the point-mass training surrogate
  // has no turning limits, so a large step drives the goal-spring far higher than
  // the deployment bicycle can execute and wrecks navigation. Empirically (city
  // scene, sim_world reach) lower is safer; 1e-3 (coef_train.py's never-validated
  // default) collapses it.
  //
  // M10: the corrected IPC barrier (b' = analytic derivative, no +（d-dh)+1
  // attraction band) is steeper near the wall (b'' carries 1/d^2), so its
  // obstacle-gradient is larger and the old 2e-4 now overshoots -- it DEGRADES
  // reach from 71% to 26%. The lr sweep under the corrected barrier: 1e-4 -> 70%,
  // 5e-5 -> 71%, 2e-5 -> 72% (improves), vs 2e-4 -> 26%. 5e-5 sits in the middle
  // of the safe band with margin. (The pre-M10 2e-4 was tuned to the buggy barrier.)
  float lr = 5e-5f;
  // The safety-for-reach dial, NOT a hyperparameter to tune away. Both loss
  // terms are normalized to O(1) (goal distance by the world half-extent, the
  // penalty by d_safe), so this expresses a preference directly. Measured on
  // the torch reference over three seeds: 1-3 improves on the seed in reach AND
  // penetration, 10 is bimodal, 30 cuts penetration ~94% for two thirds of the
  // reach. It was 6.0 when the terms were unnormalized and the collision term
  // was 0.2-0.7% of the loss -- at which point no value of this worked.
  float w_coll = 3.0f;
  // Clearance below which the penalty engages, in normalized units. 0 = use the
  // scene's d_hat, matching train_bicycle's default.
  float d_safe = 0.0f;
  float grad_clip = 5.0f; // global-norm gradient clip
  // Cosine LR anneal over the whole run (lr -> lr_min). ON by default: the fixed-lr
  // optimizer holds ~the seed for ~100 steps then DIVERGES by 400 (reach 0.62 -> 0.24) —
  // a late-training overshoot the decay removes, matching torch's CosineAnnealingLR. The
  // finite-difference gradcheck exercises loss_and_grad only, so this does not touch it.
  bool cosine_lr = true;
  float lr_min = 0.0f;
  unsigned seed = 0;
  // Local goals (normalized units): goal_max > 0 draws each batch's goals goal_min..goal_max
  // from their starts (training_scene::sample_starts_goals) instead of anywhere in the scene.
  // 0 = anywhere, the default.
  float goal_min = 0.0f, goal_max = 0.0f;

  rollout_kind rollout = rollout_kind::surrogate; // which integrator to train on
  // The point mass's integrator, when rollout == surrogate.
  point_mass_integrator point_mass = point_mass_integrator::semi_implicit;
  // Bicycle vehicle params (used only when rollout == bicycle); defaults are the
  // SdfNavigator VEHICLE_DEFAULTS, so bicycle training matches deployment.
  float veh_L = 0.035f, veh_delta_max = 0.6f, veh_a_max = 1.5f, veh_a_lat_max = 1.0f,
        veh_k_steer = 0.8f;
  bool veh_allow_reverse = true;
  // The dynamic vehicle (rollout == dynamic), in the scene's normalized frame; the veh_*
  // limits above stay the controller's. Its wheelbase lf + lr must be veh_L: the default
  // is no vehicle, so a dynamic run without one throws. Build it from a spec sheet with
  // cvc::physics::nav_plant::dyn_bike_params_at(desc, veh_L) (the trainer's defaults are
  // a RoboRacer at about 0.108 normalized units per metre), or dyn_bike_params_of().
  diff::dyn_bike_params dyn{};
  // Energy in the loss (rollout == dynamic; the vehicle-physics plan's P8c). Each step adds
  //   w_energy / window * E_t / (hdt * P_full)
  // per agent, E_t what the power model says the vehicle drew over the step (diff::power_step on
  // the step's end state) and P_full diff::power_full at veh_a_max and the scene's vmax: so the
  // term is the window's mean source power as a fraction of full power, O(1), and w_energy a
  // preference, as w_coll is. Fit `power` to the P3 ledger with cvc::physics::fit_power and
  // convert it with dyn_power_params_of(); its mass must be dyn's. 0 (the default) leaves the
  // loss and its gradient exactly as without it.
  //
  // energy_ref > 0 prices the energy against progress instead of time: each step adds
  //   w_energy / window * softplus(E_t - energy_ref * p_t) / (hdt * P_full)
  // with p_t = |o_t - goal| - |o_{t+1} - goal| the step's progress toward the goal. A step pays
  // only for the energy its progress does not cover at energy_ref (normalized energy per
  // normalized unit of progress; dyn_energy_ref_of() converts a Wh/km), and the smooth hinge
  // keeps the term >= 0, so it never rewards progress itself. Pricing time (energy_ref 0, the
  // default) makes standing still the cheapest policy: on Jolt it teaches the policy to stop
  // (docs/NAV_TRAINING.md, "Energy in the loss").
  float w_energy = 0.0f;
  float energy_ref = 0.0f;
  diff::power_params power{};
  // The simulation and its model (rollout == jolt). `plant` runs the forward: train() resets it
  // to each batch (rollout_plant::reset), and loss_and_grad() steps it from where it is. `dyn4` is
  // the model the gradient is, in the scene's normalized frame with wheelbase lf + lr = veh_L
  // (cvc::physics::nav_plant::dyn4_params_at(desc, veh_L), then calibrated()); `ground_mu` the
  // ground's friction as it sees it. w_energy prices what the simulation's source drew each step
  // (rollout_plant::lines' drawn): the term's value is the simulation's, its gradient
  // dyn4_step_energy's at dyn4_price (calibrate_dyn4's price, which must not be zero), and its
  // scale dyn4_full_power where the dynamic rollout's is power_full. energy_ref works as there.
  std::shared_ptr<rollout_plant> plant;
  diff::dyn4_params dyn4{};
  dyn4_energy_price dyn4_price{};
  float ground_mu = 0.9f;
  // Each batch's starts at least this far from an obstacle (normalized; sample_starts_goals'
  // clearance). 0: any cell, except on rollout == jolt, where a vehicle's body must fit where it
  // is put: half veh_L, room for its width around the rear axle, the plant turning the start's
  // heading until the body fits (cvc::physics::jolt_rollout) (start_clearance_of).
  float start_clearance = 0.0f;
  // Checkpoint selection (P8b): with a fitness function passed to train(), the policy is
  // scored before training and every `checkpoint_every` outer steps (and after the last), and
  // train() ends on the best-scoring parameters. 0 = every 25 steps when a fitness is given.
  int checkpoint_every = 0;
  // Rollback (with a fitness): a checkpoint that scores more than rollback_drop under the best so
  // far sends training back to the best checkpoint -- its parameters and Adam moments -- and
  // scales the learning rate by rollback_lr_scale from there on. On the Jolt Humvee every run
  // climbs to its best reach within a few hundred steps and then falls back toward the seed,
  // the loss pulling past the policy reach likes (docs/NAV_TRAINING.md); going back and taking
  // smaller steps keeps training at the peak instead of leaving it to selection. Armed only once
  // the best is more than rollback_drop over the first checkpoint: before the climb validation
  // wanders around the seed's level, and a rollback there (to the seed, at a smaller learning
  // rate) kept w_coll 10 runs from ever making it (0.40 -> 0.36 at step 150; held out 41-43%
  // against 70% without). 0 = off.
  float rollback_drop = 0.0f;
  float rollback_lr_scale = 0.5f;
  // Time pressure (rollout == jolt). Each step adds
  //   w_progress / window * relu(p* - p_t) / (progress_speed * hdt)
  // per agent, with p_t = |o_t - goal| - |o_{t+1} - goal| the step's progress toward the goal and
  // p* = min(progress_speed * hdt, |o_t - goal| - progress_tol), at least 0, the progress a vehicle
  // keeping progress_speed (normalized units per second) makes: the shortfall as a fraction of a
  // step's worth, 1 for a step stood still, 0 once it keeps up or is within progress_tol of its
  // goal. The window-end distance alone hardly prices time (it is over the world's half-extent,
  // and a sum of the steps' progress would telescope back to it), so at w_coll 10-20 the policy
  // traded its speed for clearance: about 2 m/s on the Jolt Humvee against the untrained 6.5.
  // 0 (the default) leaves the loss and its gradient as without it.
  //
  // progress_decel > 0 (normalized units / s^2) brings the vehicle in to stop: p* is also capped
  // at a step of v_stop(|o_t - goal|), v_stop(d) = sqrt(2 progress_decel max(0, d - progress_tol))
  // the speed it can still stop from at the tolerance, and each step adds
  //   w_progress / window * max(0, |vx_{t+1}| - v_stop(|o_{t+1} - goal|)) / progress_speed
  // for arriving faster than that (at the goal, any speed). Without it the term asked for full
  // speed up to the tolerance, and trained Humvees came in at 6-7 m/s and stopped 7-10 m past.
  float w_progress = 0.0f;
  float progress_speed = 0.0f;
  float progress_tol = 0.0f;
  float progress_decel = 0.0f;
  // Episodes (rollout == jolt). 0 (the default): each outer step drives a fresh batch from rest
  // for `horizon` steps -- 3.6 s at 60, while the goals are 25-100 m away, so training never sees
  // a vehicle cruise or arrive. > 0: a batch keeps driving across outer steps, `horizon` more
  // steps each from where it was, until every agent is within episode_tol of its goal or the batch
  // has driven episode_steps steps; the next outer step then starts a fresh one. w_progress then
  // prices a vehicle's lateness over its whole trip.
  int episode_steps = 0;
  float episode_tol = 0.15f;
  // The collision penalty's body (rollout == jolt): discs of radius coll_rr centred coll_offsets
  // along the heading from the rear axle (normalized), each paying w_coll / window * (d_safe -
  // its clearance) / d_safe while it is within d_safe of an obstacle. Empty (the default): one
  // disc of the scene's rr on the rear axle. For the Humvee at demo3's metric that is a 3 m disc,
  // and with the scene's d_hat (7 m) as d_safe it charged a vehicle within ~10 m of any wall:
  // the collision term then outweighed the goal's 13 to 1, and training bought clearance with
  // speed.
  std::vector<float> coll_offsets;
  float coll_rr = 0.0f;
  // Learning instruments (coef_trainer::train on the CPU; the CUDA trainer ignores them). Both
  // paths empty (the defaults): nothing is written, and training is as without them, bit for bit.
  //
  // history_path: a JSON-lines file, rewritten by each train(). A header; one record per outer
  // step (its windows' mean loss and the last window's, the learning rate, and the global gradient
  // norm before the clip: mean and max over the step's Adam steps, and the share that clipped);
  // one per checkpoint (step 0, every checkpoint_every steps -- 25 when 0 -- and after the last),
  // with the fitness when train() was given one, whether it is the best so far, whether it rolled
  // back, and per head (alpha, beta, gamma: each the output layer's row) its mean and spread (the
  // standard deviation) over a probe batch of the scene's agents, and its ||dtheta||/||theta||
  // since the last checkpoint and since the start, the trunk (the two hidden layers) alongside;
  // then an end record (the selected step, the rollbacks). The probe is probe_agents starts and
  // goals drawn once with probe_seed: it shows how the heads move and how much they vary with
  // where an agent is, and selects nothing.
  //
  // checkpoint_prefix: each checkpoint's policy, as it was scored, saved as
  // <prefix>.stepNNNNNN.cvcnav (coef_mlp::save).
  std::string history_path;
  std::string checkpoint_prefix;
  int probe_agents = 256;
  unsigned probe_seed = 0x5eedu;
  // Many worlds instead of one scene (train(app); empty, the default: train(scene)). The probe
  // is then drawn on the first batch's world.
  train_worlds worlds;
};

// The trainable CoefMLP: its dense layers as flat params + Adam state. Distinct
// from coef_mlp (the frozen inference policy); to_coef_mlp() bakes one. No
// libtorch — the forward caches activations and hand-written adjoints give the
// gradient (validated by the gradcheck test).
class coef_trainer {
public:
  explicit coef_trainer(const train_config &cfg, unsigned init_seed = 0);

  // Scores a checkpoint, higher is better: typically its reach on the physics plant
  // (cvc::physics::reach_on_plant over validation seeds), the deployment number the training
  // loss only approximates. `step` is the outer steps taken so far (0 = the untrained policy).
  using checkpoint_fitness = std::function<double(const coef_mlp &policy, int step)>;
  struct checkpoint_score {
    int step;
    double fitness;
  };

  // Full self-supervised training over `scene` (mutates the params). `verbose`
  // prints a periodic loss trace. With `fitness`, checkpoints are scored (see
  // train_config::checkpoint_every) and training ends on the best one, the untrained policy
  // included, so it never ends below where it started by that score; checkpoints() lists the
  // scores and selected_step() the winner. Ties keep the earlier checkpoint.
  void train(const training_scene &scene, bool verbose = false,
             const checkpoint_fitness &fitness = checkpoint_fitness());
  // The same over train_config::worlds: `app` resolves their ids (its world registry) and makes
  // them (generate_world). Throws std::invalid_argument for an empty list, a world the registry
  // does not know (naming it), a sealed or unknown role, a family that is not the split's, or
  // held-out worlds that are trained on.
  void train(cvc::app &app, bool verbose = false,
             const checkpoint_fitness &fitness = checkpoint_fitness());
  // The last train(app)'s worlds: the id each batch drew, in order.
  const std::vector<std::string> &batch_worlds() const { return batch_worlds_; }
  // Its held-out evaluations, one per checkpoint (none without held-out worlds).
  struct heldout_score {
    int step;
    double loss;                                        // the mean over the worlds
    std::vector<std::pair<std::string, double>> worlds; // (id, loss), in the list's order
  };
  const std::vector<heldout_score> &heldout() const { return heldout_; }
  const std::vector<checkpoint_score> &checkpoints() const { return checkpoints_; }
  int selected_step() const { return selected_step_; }
  // The last train()'s rollbacks (train_config::rollback_drop), and the steps they came at.
  const std::vector<int> &rollbacks() const { return rollbacks_; }
  // rollout == jolt: the agents whose gradient was not finite and was left out of a window's
  // (the model's reverse at a state outside its domain, such as a vehicle the simulation rolled
  // over), counted over this trainer's loss_and_grad calls.
  long dropped_agents() const { return dropped_agents_; }
  // The last train()'s batches (train_config::episode_steps): how many it drew, and how many of
  // those ended with every agent at its goal rather than at the time limit.
  int episodes() const { return episodes_; }
  int episodes_arrived() const { return episodes_arrived_; }

  // Bake the frozen inference policy: softplus(net + log(expm1(bias))), the same
  // topology and semantics a loaded .cvcnav has. Persist with its save().
  coef_mlp to_coef_mlp() const;

  // ── exposed for the finite-difference gradcheck (nav_coef_train_test) ──
  // One truncated-BPTT window of `window` steps from (o, v, goal): returns the
  // scalar window loss and, if `grad` != nullptr, writes d(loss)/d(params) into
  // it (size num_params()). PURE — no Adam, params unchanged, inputs const. o/v
  // are the window's starting state ([n*2] normalized; v is zero at a batch
  // start). If `o_out`/`v_out` are non-null, the window-final (o, v) are written
  // there (the detached continuation the next window starts from). The dynamic
  // rollout's further state, (vy, r, delta, a) per agent ([n*4]), comes in through
  // `x` (null = zeros, as at a batch start) and goes out through `x_out`; the other
  // rollouts ignore both.
  //
  // `potential` ([n*window], agent-major), when given, receives U_nav (detail/nav_potential.h,
  // diff::surr_potential) at the state each step starts from, with the coefficients the network
  // gave that step: the energy every rollout kind's force law descends. Nothing else changes.
  //
  // rollout == jolt: the window starts where train_config::plant is (its size must be n) and
  // leaves it `window` steps on; o, v and x are not read. o_out and v_out get the window-final
  // (o, (psi, vx)), x_out nothing. So the call is not pure: to repeat a window (a finite
  // difference), save() the plant before it and restore() it between calls.
  double loss_and_grad(const training_scene &scene, const float *o, const float *v,
                       const float *goal, int n, int window, std::vector<float> *grad,
                       float *o_out = nullptr, float *v_out = nullptr, const float *x = nullptr,
                       float *x_out = nullptr, float *potential = nullptr) const;

  const std::vector<float> &params() const { return p_; }
  void set_params(const std::vector<float> &p) { p_ = p; }
  int num_params() const { return static_cast<int>(p_.size()); }

  // One Adam step (global-norm clip) from an externally-computed gradient — lets
  // the CUDA trainer reuse the host optimizer with device-computed gradients.
  void apply_grad(const std::vector<float> &grad) { adam_step(grad); }
  // The last Adam step's global gradient norm before the clip, and its learning rate (0 before
  // any step).
  float last_grad_norm() const { return last_grad_norm_; }
  float last_lr() const { return last_lr_; }

  // (alpha, beta, gamma) for a feature batch (frozen forward) — reach eval / debug.
  // feat[n*5] row-major -> out[n*3].
  void coeffs(const float *feat, int n, float *out) const;

private:
  train_config cfg_;
  int hidden_ = 64;
  std::vector<float> p_;     // flat params: [L0.w(h*5) L0.b(h) L1.w(h*h) L1.b(h) L2.w(3*h) L2.b(3)]
  std::vector<float> m_, u_; // Adam first/second moments (u_ = "v", renamed to avoid the vel v)
  long adam_t_ = 0;
  long adam_total_ = 0;   // total adam steps this train() run, for the cosine LR anneal (0 = off)
  float lr_scale_ = 1.0f; // the learning rate's factor after rollbacks (1 before any)
  std::vector<int> rollbacks_; // rollbacks(): the steps the last train() rolled back at
  std::vector<checkpoint_score> checkpoints_; // the last train()'s checkpoint scores
  int selected_step_ = -1;                    // and the one it ended on (-1 = no selection)
  mutable long dropped_agents_ = 0;           // dropped_agents()
  int episodes_ = 0, episodes_arrived_ = 0;   // episodes(), episodes_arrived()
  // Per-layer flat offsets into p_ (w then b), plus (rows, cols).
  int off_w_[3] = {0, 0, 0}, off_b_[3] = {0, 0, 0};
  int lrows_[3] = {0, 0, 0}, lcols_[3] = {0, 0, 0};
  float bias_[3] = {1.0f, 3.0f, 4.0f};           // the CoefMLP basin (alpha, beta, gamma)
  float last_grad_norm_ = 0.0f, last_lr_ = 0.0f; // last_grad_norm(), last_lr()
  std::vector<std::string> batch_worlds_;        // batch_worlds()
  std::vector<heldout_score> heldout_;           // heldout()
  std::shared_ptr<world_scene_cache> scenes_;    // train(app)'s own, when worlds.cache is null

  struct run_worlds;
  void adam_step(const std::vector<float> &grad);
  // train()'s loop: `scene` for a single scene, or `w` for a world list.
  void run(const training_scene *scene, run_worlds *w, bool verbose,
           const checkpoint_fitness &fitness);
};

// "<prefix>.step000040.cvcnav": the name train_config::checkpoint_prefix gives a checkpoint.
std::string coef_checkpoint_path(const std::string &prefix, int step);

// The controller's vehicle the trainer's rollouts drive with: the scene's clearance (rr, d_hat),
// top speed and step, and cfg's veh_* limits.
diff::bike_veh bike_veh_of(const training_scene &scene, const train_config &cfg);
// The starts' clearance train() draws batches with (train_config::start_clearance).
float start_clearance_of(const train_config &cfg);

// Drives `plant` under the trainer's controller (train_config's veh_* and scene) at the fixed
// coefficients (al, be, ga) for `steps` steps of a batch of n agents from cfg's start and goal
// draws (seed), and returns every tick: what calibrate_dyn4 fits the model to. The batch's model
// and price are cfg.dyn4 and cfg.dyn4_price.
std::vector<dyn4_ledger_tick> record_plant_ticks(const training_scene &scene,
                                                 const train_config &cfg, rollout_plant &plant,
                                                 int n, int steps, unsigned seed, float al = 1.0f,
                                                 float be = 3.0f, float ga = 4.0f);

// ── CUDA trainer (defined in coef_train.cu; CVC_ENABLE_CUDA only) ─────────────
// The same self-supervised training on the GPU: the field, params and per-window
// activations stay device-resident; the backward is a device transcription of
// the CPU adjoints. Returns the baked policy. Gated by available() (built with
// CUDA AND a device present); throws otherwise. Validated against the CPU trainer
// on the same seed/scene (nav_coef_train_test, CVC_ENABLE_CUDA).
coef_mlp train_coef_mlp_cuda(const training_scene &scene, const train_config &cfg,
                             bool verbose = false);
bool train_cuda_available();

// One-window loss+grad on the GPU (exposed for the CUDA-vs-CPU gradient test and
// reused by train_coef_mlp_cuda). Same contract as coef_trainer::loss_and_grad;
// `params` is the flat param vector; `o_out`/`v_out` (optional) receive the
// window-final state. `cfg.hidden`/`w_coll` set the architecture / loss weight.
double loss_and_grad_cuda(const training_scene &scene, const train_config &cfg,
                          const std::vector<float> &params, const float *o, const float *v,
                          const float *goal, int n, int window, std::vector<float> *grad,
                          float *o_out = nullptr, float *v_out = nullptr);

} // namespace nav
} // namespace cvc

#endif // __CVC_NAV_COEF_TRAIN_H__

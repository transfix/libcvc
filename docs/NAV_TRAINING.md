# cvc::nav — Self-Supervised Navigation Policy Training

**Version:** libcvc 3.3.0
**Status:** Production ✅ (CPU + CUDA, gradcheck-validated)
**Headers:** `cvc/nav/coef_train.h`, `cvc/nav/coef_train_worlds.h`, `cvc/nav/detail/diff_rollout.h`, `cvc/nav/coef_mlp.h`
**Tests:** `nav_coef_train_test` (CUDA parity when `CVC_ENABLE_CUDA`), `nav_coef_train_worlds_test`

Train the `cvc::nav` navigation policy (`coef_mlp`) **from pure C++ — no libtorch,
no Python** — by self-supervised optimization over a scene's SDF. There is no
dataset and no labels: the gradient comes from a *differentiable rollout* ("did the
agent reach its goal without hitting a wall") straight into the coefficient net.
This is the training twin of the torch-free inference stack (`drive_step`,
`sim_world`, `sim_world_cuda`) — so a policy can be (re)trained on the box it
deploys on and dropped straight into the swarm.

## Table of Contents

- [Quick start](#quick-start)
- [What gets trained](#what-gets-trained)
- [The rollout switch: surrogate vs bicycle](#the-rollout-switch-surrogate-vs-bicycle)
- [The dynamic vehicle: `dyn_bike_step` (P8a)](#the-dynamic-vehicle-dyn_bike_step-p8a)
- [The four-wheel vehicle: `dyn4_plant` (P8d)](#the-four-wheel-vehicle-dyn4_plant-p8d)
- [An external force in the differentiable rollout](#an-external-force-in-the-differentiable-rollout)
- [Energy in the loss: the power model (P8c)](#energy-in-the-loss-the-power-model-p8c)
- [Training on Jolt: `rollout_kind::jolt`](#training-on-jolt-rollout_kindjolt)
- [Scene source](#scene-source)
- [Training on many worlds](#training-on-many-worlds)
- [CPU vs CUDA (device-resident)](#cpu-vs-cuda-device-resident)
- [Exporting weights](#exporting-weights)
- [Hyperparameters](#hyperparameters)
- [How it works](#how-it-works)
- [Correctness: the gradcheck](#correctness-the-gradcheck)

## Quick start

```cpp
#include <cvc/nav/coef_train.h>
using namespace cvc::nav;

training_scene scene = city_scene(96);   // the Python STORIES["city"], or occupancy_scene(...)

train_config cfg;                        // sensible defaults (surrogate rollout)
cfg.steps = 300;

coef_trainer tr(cfg);
tr.train(scene);                         // self-supervised; the differentiable rollout is the signal
coef_mlp policy = tr.to_coef_mlp();      // bake the frozen inference policy
policy.save("coef_mlp.cvcnav");          // persist; sim_world / sim_world_cuda load it
```

Or, on a machine with a GPU, run the **fully device-resident** loop:

```cpp
coef_mlp policy = train_coef_mlp_cuda(scene, cfg);   // requires CVC_ENABLE_CUDA + a device
policy.save("coef_mlp.cvcnav");
```

The `nav_train_demo` example (in `examples/nav/`, built with
`-DCVC_BUILD_CVCGL=ON -DCVC_BUILD_EXAMPLES=ON`) does exactly
this end to end and picks the CUDA path automatically when available.

**Selecting checkpoints on the physics plant.** The training loss only approximates deployment,
so `train()` can end on the checkpoint that scores best on something closer to it:

```cpp
#include <cvc/physics/nav_eval.h>

cvc::physics::plant_reach_options val;     // reach on Jolt RoboRacers in the scene
val.seeds.clear();                         // validation seeds, not the evaluation's: 32 of them
for (unsigned s = 200; s < 232; ++s)
  val.seeds.push_back(s);
cfg.checkpoint_every = 30;
coef_trainer tr(cfg);
tr.train(scene, false, [&](const coef_mlp &p, int step) {
  return cvc::physics::reach_on_plant(p, scene, cvc::physics::vehicle_desc::roboracer(), 0.035, val);
});
// tr.checkpoints(): {step, fitness} for step 0 (untrained) and every 30; tr.selected_step()
```

- **When it scores.** The untrained policy (step 0), every `checkpoint_every` steps and after the
  last. `train()` ends on the best, so it never ends below where it started by that score; ties
  keep the earlier.
- **`reach_on_plant`** (`cvc/physics/nav_eval.h`, needs Jolt): the fraction of `agents` vehicles
  that reach their goals in `ticks`, averaged over seeds. The scene's blocks become static boxes,
  read at the vehicle's scale (`wheelbase` normalized units = its wheelbase). Each seed's world
  is single-threaded and deterministic, so a score repeats exactly. Seeds run in parallel
  (`plant_reach_options::threads`, 0 = the hardware's threads) with the same per-seed results:
  8 seeds score in about the time of one.
- **But it is chaotic.** Changing the scale by 4e-9 (passing `0.035f` instead of `0.035`) moves a
  seed's reach by up to 0.1, a per-seed SD of about 0.03. A mean over k validation seeds carries
  about 3/sqrt(k) points of that alone. Use 32 when selecting among many checkpoints: with 8,
  the best of 31 was mostly luck.

**Recording what training does.** A falling training loss does not show the policy learned
anything. To see whether it did, and what, set:
- `cfg.history_path`: a JSON-lines history. A header, then:
  - per outer step: its windows' mean loss and the last window's, the learning rate, and the
    global gradient norm before the clip (mean and max over the step's Adam steps, and the share
    that clipped);
  - per checkpoint (step 0, every `checkpoint_every` steps, the last): the fitness if `train()` has
    one, whether it is the best so far and whether it rolled back;
  - per head (`alpha`, `beta`, `gamma`) at each checkpoint: its mean and spread over a fixed
    probe batch of the scene's agents (`probe_agents`, `probe_seed`), and its
    `||dtheta||/||theta||` since the last checkpoint and since the start, the trunk (the hidden
    layers) alongside;
  - an end record.
- `cfg.checkpoint_prefix`: each checkpoint's policy, as it was scored, saved as
  `<prefix>.stepNNNNNN.cvcnav`.

To see each checkpoint drive, deploy them all on one scenario with the scrubber: `cvc nav scrub
<history>` or `python -m pycvc_gl.nav_lab scrub <history>` ([NAV_LAB.md](NAV_LAB.md)).

Without a fitness they still record at the same cadence. The probe selects nothing: it shows how
the heads move, and how much they vary with where an agent is. Both are off by default, and with
them on training is the same, bit for bit. The CPU trainer only; `train_coef_mlp_cuda` ignores them.

## What gets trained

The policy is `coef_mlp`: a `5 → hidden → hidden → 3` SiLU MLP whose output is
`softplus(net(feat) + log(expm1(bias)))`, producing the three coefficients
`(alpha, beta, gamma)` = (barrier strength, goal-spring, damping) the vehicle drive
uses. It is *bias-centered* on the hand-tuned basin `(1, 3, 4)`, so training is a
**refinement** of a known-good policy, not from-scratch learning. The features are
`[phi, |goal-o|, goal_dir_x, goal_dir_y, goal_dir · wall_normal]`.

## The rollout switch: surrogate vs bicycle

`train_config::rollout` selects which differentiable integrator the training
rollout backprops through. **The coefficient net, features and loss are identical
for both — only the integrator differs.**

| `rollout` | integrator | state | gradient | use it when |
|---|---|---|---|---|
| `rollout_kind::surrogate` *(default)* | point-mass `sdf_rollout` (IPC wall force + goal spring + damping) | `(o, v)` | smooth, well-conditioned | the recommended default — refines the basin and **improves** reach |
| `rollout_kind::bicycle` | the FULL deployment kinematic-bicycle integrator (`bicycle_rollout`), differentiated | `(o, θ, sp)` | correct but non-smooth (governor branches) | you want to train against the *exact* deployment dynamics |
| `rollout_kind::dynamic` | the bicycle's controller driving the dynamic single-track vehicle (`dyn_bike_step`, below) | `(o, θ, vx)` + `(vy, r, δ, a)` | the bicycle's branches plus the tires' grip | you want the policy to learn what a real vehicle can do (P8b); CPU only |
| `rollout_kind::jolt` | the bicycle's controller driving a vehicle simulation, the Jolt Humvee (`train_config::plant`, [below](#training-on-jolt-rollout_kindjolt)) | the four-wheel model's `dyn4_state`, held by the plant | the four-wheel pH model's, at Jolt's states, calibrated to Jolt's ledger | you want the vehicle in the loop to be the physics itself; CPU only |

```cpp
train_config cfg;
cfg.rollout = rollout_kind::bicycle;   // train through the deployment integrator
cfg.lr = 1e-5f;                        // NOTE: the bicycle needs a MUCH smaller step
// cfg.veh_L / veh_delta_max / veh_a_max / ... override the bicycle vehicle params
//   (defaults = the SdfNavigator VEHICLE_DEFAULTS).
```

**Guidance.** The surrogate is the recommended default: its smooth gradient refines
the basin and measurably *improves* deployment reach (~62% → ~65% on the city
scene). The bicycle option differentiates the actual deployment integrator (no
surrogate→deployment dynamics gap), but two things make it harder: (1) its governor
branches (corner/stop/creep/reverse limits) make the loss landscape far more
sensitive, so it needs a much smaller learning rate — `~1e-5` vs the surrogate's
`2e-4`; `2e-4` collapses it; and (2) the training rollout chases the goal *directly*
because the carrot FSM that feeds sub-goals at deployment is a non-differentiable
wrapper — so on the city scene the bicycle *holds* the tuned basin rather than
beating it. Both are gradient-correct (see [gradcheck](#correctness-the-gradcheck));
prefer the surrogate unless you specifically need the deployment integrator in the
loop.

### The point mass's integrator

`train_config::point_mass` selects the surrogate's integrator.

- **`point_mass_integrator::semi_implicit`** is the default. It is GRL-SNAM's `sdf_rollout`, which
  trained the shipped weights: the velocity updates first, and the position steps with the new
  velocity.
- **`explicit_euler`** steps the position with the old velocity. It is CPU only, and it is kept as
  the A/B's control.

The material trainer's multi-start term, `L_multi` (`geom_rollout.h`), is semi-implicit by default
too ([NAV_MATERIAL.md](NAV_MATERIAL.md)).

**The A/B** (`NavPlantConvergence.PointMassIntegratorAB`, a heavy run: `CVC_NAV_INTEGRATOR_AB=1`):

- **Training.** 10 training seeds per arm on the city (`city_scene(96)`, `n` 128, `horizon` 28,
  `window` 7).
- **Evaluation.** Every policy, and the untrained one, drives Jolt RoboRacers over 20 seeds of 48
  agents for 400 ticks.
- **Statistics.** Differences are from semi-implicit, with a 95% paired bootstrap CI that resamples
  both the training seeds and the evaluation seeds.
- **Columns.** Building hits and seconds touching another vehicle are per agent per run. Path is
  each agent's chassis distance, in metres. Closest is the mean over agents of the closest each
  chassis's centre came to a building.

| Training | Arm | Reach | Building hits | Contact s | Path m | Closest m |
|---|---|---|---|---|---|---|
| untrained | | 52.2% | 7.23 | 0.036 | 44.0 | 3.17 |
| lr 5e-5, 150 steps (the gate's) | semi-implicit | 51.3% | 7.36 | 0.034 | 43.8 | 3.17 |
| | explicit - semi | +1.0 [+0.1, +1.9] | +0.32 [+0.21, +0.45] | +0.005 [+0.003, +0.008] | +2.1 [+1.4, +2.7] | +0.02 [+0.01, +0.03] |
| | Strang - semi | +0.6 [-0.2, +1.4] | +0.00 [-0.12, +0.13] | +0.001 [-0.002, +0.003] | +0.0 [-0.5, +0.5] | +0.01 [-0.01, +0.02] |
| lr 1e-4, 300 steps | semi-implicit | 46.1% | 5.37 | 0.052 | 48.4 | 3.47 |
| | explicit - semi | -7.3 [-10.1, -4.7] | -2.32 [-3.31, -1.42] | -0.006 [-0.009, -0.002] | -4.3 [-5.4, -3.2] | +0.17 [+0.11, +0.25] |
| | Strang - semi | +0.8 [-1.6, +3.3] | +0.22 [-0.86, +1.35] | +0.003 [-0.001, +0.007] | +1.0 [-0.5, +2.4] | +0.01 [-0.07, +0.08] |
| lr 2e-4, 300 steps | semi-implicit | 22.3% | 3.11 | 0.028 | 30.8 | 4.53 |
| | explicit - semi | -4.7 [-8.4, -1.6] | -0.08 [-0.16, +0.01] | -0.006 [-0.011, -0.002] | -4.6 [-7.8, -2.0] | +0.29 [+0.06, +0.55] |
| | Strang - semi | +3.0 [-1.0, +7.4] | +0.14 [+0.06, +0.21] | +0.002 [-0.003, +0.008] | +3.1 [-0.2, +6.7] | -0.26 [-0.51, -0.01] |

The same test books each arm's point-mass steps, driven by its trained policies (96 agents, 60
steps, per training seed).

- **Which steps.** Only steps outside every barrier are booked, where U is exactly the goal spring,
  and only those whose cheap bound exceeds 1e-5. Below that, an agent parked at its goal moves less
  energy than float round-off.
- **The sharp check.** It is semi-implicit's: `(r_E - r_hat_E) / bound`, with `book_step`'s
  `r_hat_E`.
- **Strang's books.** Strang keeps its own: the damping halves and both clamps exactly, a cross
  term for the clamp before the drift, and `r_hat_E = 0`, since its residual is third order.

| Training | Arm | Steps booked | Largest \|(r_E - r_hat_E) / bound\| | Steps alarming (\|.\| > 0.1) | Of those, gaining energy |
|---|---|---|---|---|---|
| lr 5e-5, 150 | semi-implicit | 24,657 | 4.0e-4 | none | |
| | explicit | 25,097 | 0.996 | 19.4% | 93.5% |
| | Strang | 24,821 | 5.8e-3 | none | |
| lr 1e-4, 300 | semi-implicit | 26,237 | 1.2e-3 | none | |
| | explicit | 20,475 | 1.000 | 15.6% | 87.1% |
| | Strang | 25,946 | 5.6e-3 | none | |
| lr 2e-4, 300 | semi-implicit | 12,745 | 1.2e-3 | none | |
| | explicit | 12,438 | 1.000 | 13.9% | 78.2% |
| | Strang | 13,290 | 5.5e-3 | none | |

**Read it carefully.**

- **At the gate's settings the arms barely move from one another.** Training at lr 5e-5 barely
  moves the policy. Even so, the explicit-trained policies drive 5% further and hit buildings 4%
  more, for a point of reach.
- **When training moves the policy, explicit Euler costs reach:** 7.3 points at lr 1e-4 and 4.7 at
  2e-4. Its policies drive less (shorter paths, fewer hits) and arrive less.
- **The explicit-Euler alarm fires on 14-19% of the booked steps, not on every step.**
  - Under these policies the point mass is heavily damped and near its terminal velocity, where
    explicit Euler's gain, `dt^2 g.(g + gamma v)`, vanishes.
  - The steps that accelerate alarm, and 78-94% of those gained energy.
  - On an undamped orbit it alarms on every step (`NavPotential.ExplicitEulerRaisesTheAlarm`).
- **Strang did not earn its place, so it was dropped.**
  - The arm was velocity Verlet on the conservative force, with the damping (exactly) and the speed
    clamp split out.
  - Its reach is never different from semi-implicit's outside the CI.
  - At lr 2e-4 it hits buildings more and comes 0.26 m closer to them.
  - It costs two force evaluations a step, and its books need their own accounting.
  - The arm, its gradcheck and its books are in the commit that added this A/B (`AB_ARMS=semi,explicit,strang`).

## The dynamic vehicle: `dyn_bike_step` (P8a)

`inc/cvc/nav/detail/dyn_bike.h` is a differentiable dynamic single-track vehicle beside
`bike_step` (the vehicle-physics plan's P8a; P8b adds it to the trainers as a third rollout).
`bike_step` is now `bike_control` (the trained controller with every governor, emitting
`(delta_cmd, a_cmd)`) followed by `bike_plant` (the kinematic integration). Its outputs are bit
for bit what they were. `dyn_bike_step` runs the same `bike_control` into `diff::dyn_plant`:

- **State:** the rear axle's `(x, y)` and heading, the body velocity `(vx, vy)` at the centre of
  gravity and the yaw rate `r`, plus the road-wheel steering angle and the drive and brake force
  per unit mass behind their actuators.
- **Actuators:** first-order lags, exact for the step, with the steering's slew limited smoothly
  (`R tanh(d / R)`).
- **Tires:** Pacejka lateral forces `D sin(C atan(B alpha))`. Each axle's drive or brake force
  saturates smoothly at `mu Fz`, and the cornering peak `D` is the friction ellipse's remainder,
  longitudinal force first.
- **Loads:** quasi-static longitudinal load transfer from the actuator's force.
- **Longitudinal:** drive, drag, rolling resistance and grade (the grade is an input, so H2
  trains).
- **Low speed:** below `v_blend`, a sigmoid blends `(vy, r)` to the kinematic bicycle's.
- **Left out on purpose:** wheel spin, suspension and lateral load transfer.

Numerically:

- `(vy, r)` advance by implicit Euler, solved with three Newton-like steps. Each tire is
  linearized as its secant through its own root in lateral velocity, `-F / (w - w0)`, which is
  positive at any slip and speed. So stiff tires are stable at nav's 0.06 s step, and a sliding
  tire never pushes its slip past zero, even at a crawl at full lock.
- The speed is predicted from the longitudinal forces, then corrected with the lateral forces
  the implicit step applied. In the stiff limit those are constraint forces, which "slip times
  stiffness" would get badly wrong.
- The plant is written once over a scalar type. Its adjoint, `dyn_plant_vjp`, runs it on
  forward-mode duals (doc 19's suggestion), and `dyn_bike_step_bwd` hands the commands'
  gradients to `bike_control_bwd`. Everything is `CVC_HD`.

Parameters are SI and come from the spec sheet: `cvc::nav::dyn_bike_si`, converted by length
exponent with `dyn_bike_params_of(si, frame)`. `cvc::physics::nav_plant::dyn_bike_si_of(desc)`
derives them from a `vehicle_desc`, so both plants read one vehicle:

- mass, and a yaw inertia from the chassis box;
- the axles relative to the centre of gravity;
- Pacejka C from the tire's sliding fraction, and B fitted to how Jolt's tires corner: B C =
  `kJoltTireStiffness` (1.12) / the peak slip angle (#753);
- the drive and brake splits, drag and rolling resistance (none for a direct drive, whose driver
  model's trim makes up for them);
- the steering's rate, and the drive's lag (0 for a direct drive, 0.1 s through a converter).

`front_stiffness` (1) scales the front's B. A road vehicle's load sensitivity and steering
compliance would put it below 1. Jolt's tires have neither, and the fit to Jolt puts front and
rear alike.

Gates (`nav_dyn_bike_test`; the Humvee from its `vehicle_desc`, in metres):

| Gate | Result |
|---|---|
| Plant gradient vs central differences (double, 6 regimes from cruise to past the peak, backing up and creeping) | worst relative error 6e-6 |
| Whole step through the controller, 6-step rollout, float (the bicycle's gradcheck) | dir_rel 6e-4 (limit 5e-2) |
| Kinematic limit: `bike_step`'s own commands through the plant over 200 ticks, with stiff tires, no lag, mu g = 40 against the controller's 1.5, the mass at the rear axle and the drive and brakes there | within 0.011 of its path (0.07 rr, gated at 0.1 rr; at most 0.015 over 40 sets of routes, and the same 0.011 with fused multiply-adds). Under the controller the median agent stays within 0.0005 and ends within 0.17% as far from the goal (gated at 0.1 rr and 2%). The controller amplifies small differences along some routes, so the worst agent is reported, not gated: 0 to 11 of 32 agents part by more than 0.2 rr, depending on the routes, and on these routes, which every standard library draws, on float rounding too (1.80, or 0.017 with fused multiply-adds) |
| Understeer that grows with lateral g (15 m/s, steady turns) | 0.0003 rad at 0.07 g to 0.0029 rad at 0.53 g, growing faster toward the limit |
| Oversteer when braking in a turn (0.4 g, then 0.4 g of braking) | the path tightens 6%, 0.0176 to 0.0187 /m |
| Steady lateral acceleration never above mu g | 0.97 mu g at mu 0.4, 0.95 mu g at mu 0.9 |
| Stopping distance within 10% of v^2 / (2 mu g) | -4% to -6% at mu 0.5 and 0.9, from 10 and 20 m/s |

The kinematic limit is exact only for the vehicle the kinematic bicycle assumes. A real body
differs physically from `bike_step`'s `v' = a`:

- it puts kinetic energy into yaw and sideways motion as it turns;
- a steered front wheel's brake force acts along the wheel, slowing the body by about
  `F / cos(delta)` in a turn.

So the same commands drive a body braked 60% in front up to 1.7 apart over the route, open loop.
Under the controller it ends 1.122 from the goal against 1.111.

`DynBike.Golden` pins the plant's values (`tests/data/dyn_bike_golden.json`; rewrite with
`CVC_DYN_BIKE_GOLDEN_WRITE=1`). That is the parity gate: GRL-SNAM's torch twin,
`grl_snam.dyn_bike.dyn_plant` (CVC-Lab/GRL-SNAM#121), reproduces every case's next state and
VJP to 1e-9, its gradient from autograd rather than duals. A double plant is double
throughout (its lag factors and floors too), so the two can agree to rounding.

**A step whose energy books close exactly** (`diff::dyn_plant_dg`, opt-in;
`inc/cvc/nav/detail/dyn_bike_dg.h`, `nav_dyn_bike_dg_test`). `dyn_plant` is first order, so
`dyn_plant_books` leaves its error, second order per step, in the books' residual. `dyn_plant_dg`
is the discrete gradient of the plant's port-Hamiltonian form instead. `H = 1/2 v^T M v` is
quadratic in the twist `v = (vx, vy, r)`, so its discrete gradient is the midpoint twist, and the
step solves

```
M (v1 - v) / hdt = J(M vbar) vbar + Q(vbar),   vbar = (v + v1) / 2,
```

`Q` being the tires, the axles' forces, drag, rolling resistance and grade at the midpoint state
(the actuators' outputs at the step's midpoint). `J` is skew, so `dH = hdt vbar^T Q(vbar)` line for
line, and `dyn_plant_dg_books` closes to the Newton solve's tolerance. Its actuators, speed clamp
and low-speed blend are `dyn_plant`'s, and the books charge the last two to the limiter line as
`dyn_plant_books` does. Nothing that calls `dyn_plant` changes: the defaults are byte-identical.

| Gate (the Humvee) | `dyn_plant_dg` | `dyn_plant` |
|---|---|---|
| Books' residual, swerving past the peak at mu 0.6, hdt 0.06 to 0.0025 s | at most 1.7e-10 J a step, 3.5e-14 to 1.3e-12 of the step's flow | 25 J to 0.056 J a step (second order) |
| Books' residual, braking to a stop through the clamp and the blend | at most 6e-11 J a step | |
| Error at 2 s of a turn-in past the peak, per halving of hdt (0.04 to 0.005 s) | 3.92x to 4.03x smaller: second order (5.3e-3 at 0.04 s) | 1.98x to 2.13x: first order (0.45 at 0.04 s) |
| Coasting at full lock, tires 1x, 4x and 16x the Humvee's, 1 x 0.06 s and 6 x 0.01 s | no step gains energy (dH - limiter <= 0 exactly, every step) | |
| Steady 5 m/s turn, tires 16x, both step sizes | yaw rate within 0.02% of the kinematic bicycle's | within 0.03% |
| Newton steps | 3 to 4 a step at the Humvee's tires; up to 13 with 16x tires at a crawl at 0.06 s | 3, fixed |
| Cost per step, double (float) | 3.3 to 3.6 us (1.9 to 2.1 us); with its books 3.6 to 4.1 us | 0.34 to 0.42 us; with its books 1.0 to 1.7 us |

**Where it differs from `dyn_plant`.** The midpoint rule is A-stable but not L-stable. A tire
much stiffer than the step resolves, `S hdt / m >> 1` (a crawl, or very stiff tires at 0.06 s),
swings its slip past zero and back, decaying, where `dyn_plant`'s implicit Euler lands on the
root in one step. At the live plant's 6 x 0.01 s substeps with the Humvee's own tires it does
not: no swings at a crawl, one in a slide, as `dyn_plant`. At a single 0.06 s step at 0.5 m/s
with the blend off the slip swings 15 times in 6 s with the Humvee's tires and every step with
16x tires. The low-speed blend, on in the plant as it runs, takes the crawl over (at most 2
swings at 0.5 m/s), but 16x tires at a single 0.06 s step still swing at 3 and 12 m/s (19 to 43
times in 6 s; 1 to 3 at 6 x 0.01 s). It never gains energy while it swings, and where each coasting
run ends is closer to the
0.5 ms solution than `dyn_plant`'s at 0.06 s (sliding from 12 m/s: 9.7 kJ against 10.1 kJ, where
`dyn_plant` ends at 23.4 kJ).

**With the wheels spinning** (`diff::dyn_spin_plant_dg`, opt-in; the same header and test).
`dyn_spin_plant` adds a wheel speed per axle, and its `H` adds their spin, so `H` stays quadratic,
now in `e = (vx, vy, r, om_f, om_r)` with `M = diag(m, m, Iz, J_f, J_r)`. The step solves
`M (e1 - e) / h = J e_th + Q(e_th)`, with `Q` from the plant's hook `dyn_spin_ph_forces_at` (plus
the contact's wrench, when given). The body's rows take the midpoint. The wheels' rows take
`e_th = e + th (e1 - e)`, where `th = theta_wheels` and is 1 by default. The wheels' slip is far
stiffer than the step: `h lambda` is 60 to 600 at 0.06 s on the Humvee. At `th = 1/2` the slip
swings every step once disturbed. At `th = 1` it settles in a step or two, as `dyn_spin_plant`'s
does. The books then carry the damping on one more line, `scheme = (th - 1/2) sum J dom^2 >= 0`,
so they still close to the solver's tolerance.

| Gate (the Humvee) | `th = 1` (default) | `th = 1/2` | `dyn_spin_plant` |
|---|---|---|---|
| Rate against `dyn_spin_ph_rhs`, 500 states at mu 0.9 and 0.3, with and without a wrench | within 8.2e-15 of m g | the same | |
| Actuators | `dyn_spin_plant`'s to the bit, double and float | the same | |
| Books' residual: swerve past the peak, launch and lock, swerve against a wrench; hdt 0.06 to 0.0025 s | at most 3.3e-10 J a step, 2.4e-15 to 1.4e-12 of the step's flow | the same, `scheme` 0 | a mean of 27 J (swerve) and 240 J (launch) a step at 0.06 s |
| Error at 2 s of a turn-in, per halving of hdt, 0.04 to 0.005 s | 2.17x to 2.30x: first order (2.4e-2 at 0.04 s) | 4.09x to 4.15x: second order (5.5e-3) | 2.01x to 2.14x (0.24 at 0.04 s) |
| The same, 2 to 0.25 ms | 2.03x to 2.14x | 4.01x to 4.05x | 2.03x to 2.14x |
| Slip swings at one 0.06 s step: lock, spin, then coasting from 0.5, 3 and 12 m/s | 2, 0, 2, 3, 6 | 6, 0, then every step | 2, 0, 0, 1, 4 |
| Spinning on ice at 0.06 s: the rear rim at 2 s against the 0.1 ms solution | 0.56 m/s off | 0.54 m/s | 4.98 m/s |
| Coasting with the rims 1.5x the ground, 0.06 and 0.01 s | no step gains energy | the same | |
| Newton steps a solve | 3 to 4 on average (at most 9, launching); 6.3 at a crawl at 0.06 s (at most 9) | 3 to 4 on average (at most 9, launching) | |
| Cost per step, double | 12 to 13 us at 0.06 s; 5 to 7 us at 0.01 s | 6 to 9 us; 4.3 to 4.7 us | 0.4 to 0.5 us |

At `th = 1/2`, substeps tame the swing only near `h lambda` of 2. With 25 substeps of 0.06 s, the
slip swings 2, 0, 4, 0 and 0 times, at 25 times the solves; with 5, coasting still swings 98, 36
and 8 times. So `th = 1` with one solve is the default. Past a tire's peak at a crawl, Newton's
Jacobian can turn indefinite. A Newton direction that two halvings cannot make descend then gives
way to a secant step built from the plant's own `J - R`, and that step always descends. The ground
form (`dyn_plant_ground`) is not in this step.

**Training through it** (`rollout_kind::dynamic`, P8b):

```cpp
train_config cfg;
cfg.rollout = rollout_kind::dynamic;
cfg.lr = 5e-5f;
// The trainer's scene has no metres. Its vehicle (veh_L 0.035, vmax 0.9) reads as a
// RoboRacer at about 0.108 normalized units per metre, where vmax is 8.3 m/s.
cfg.dyn = cvc::physics::nav_plant::dyn_bike_params_at(vehicle_desc::roboracer(), cfg.veh_L);
```

- `coef_trainer::loss_and_grad` carries the vehicle's further state `(vy, r, delta, a)` through
  `x` / `x_out` ([n*4]; null is at rest), and `train()` keeps it across windows.
- Without a vehicle whose wheelbase is `veh_L`, a dynamic run throws.
- The CUDA trainer refuses it for now.

Measured on the city (`nav_coef_train_test`):

- the gradcheck's dir_rel is 2.3e-2, against the bicycle's 8.5e-4 and the limit of 5e-2. The
  gradient is under half the bicycle's (5e-4 against 1.2e-3): grip limits pass less;
- the horizon loss falls (1.4125 to 1.3988 in 60 steps at 2e-4);
- a policy trained at 5e-5 still drives the bicycle sim_world: 71.9% reach.

An lr sweep (150 steps on `city_scene(96)`; horizon loss, then the bicycle sim's reach):

| lr | bicycle | dynamic |
|---|---|---|
| 1e-5 | 1.3986 -> 1.3963, 71.5% | 1.4632 -> 1.4628, 71.5% |
| 5e-5 | -> 1.3925, 70.3% | -> 1.4585, 71.9% |
| 2e-4 | -> 1.3768, 72.3% | -> 1.3504, 68.4% |
| 1e-3 | -> 1.2240, 13.3% | -> 1.2420, 10.5% |

At a given rate the dynamic rollout learns more than the bicycle. Its reach here is measured on
the kinematic sim, so it is not the verdict. P8b's gate is on the Jolt plant: a policy trained
on the dynamic model must beat the point-mass-trained one over 20 or more paired seeds.

**The material trainer too**: `material_loss_config::integrator = material_integrator::dynamic`.

- `material_loss_config::dynamic` is the vehicle; `bicycle` stays the controller's limits.
- `integrate_dynamic_material` (`material.h`) drives the same pieces into `dyn_plant` in place of
  the kinematic update: the force law with its material forces, pure pursuit, the governors and
  `d_cap`. Arc length and cumulative risk follow the dynamic path.
- Its VJP joins the plant's dual-number VJP to the bicycle's hand-written controller reverse. The
  reverse's new controller-only mode adds `0` in the kinematic case, so the bicycle's sums are
  unchanged.
- `L_vel` compares the rear axle's world velocity.
- `L_multi` runs on the dynamic vehicle too (`multi_start_penalty_dynamic`).

Measured (`nav_material_bike_rollout_test`, `nav_material_train_test`):

- The rollout's VJP checks against finite differences on 40 coefficients: worst 1.5e-2 short,
  4.0e-2 without reverse. The directional check is 3e-6 at a step of 1e-3; at 2e-3 the step
  crosses a controller branch, as the bicycle's does.
- `L_multi` on the dynamic vehicle: worst 4.8e-4.
- The full loss-to-weights chain: dir_rel 7.0e-4 over 64 weights, the same as on the bicycle.
- It is thread-deterministic, and the controller drives the dynamic vehicle to its goals.

**P8b's gate, on the Jolt plant** (`NavPlantConvergence.DynamicTrainedPolicyAgainstPointMassOnJolt`,
a heavy run; `P8B_GATE_LR` and `P8B_GATE_STEPS` override its training):

- **The comparison.** Two policies trained alike on the city, one on the point-mass surrogate and
  one on the dynamic vehicle (a RoboRacer at about 0.108 per metre).
- **The run.** Each drives Jolt RoboRacers through the same city, its blocks as 1.5 m static
  boxes. That is 20 paired seeds of 48 agents for 400 ticks.
- **The statistic.** The mean per-seed reach difference, with a paired-bootstrap 95% CI.

| Training | Point-mass-trained reach | Dynamic-trained reach | Dynamic - point mass, 95% CI | The untrained seed |
|---|---|---|---|---|
| lr 5e-5, 150 steps | 50.6% | 51.0% | +0.4 [-1.8, +2.8] | 51.7% |
| lr 2e-4, 300 steps | 35.0% | 44.0% | +9.0 [+6.7, +11.4] | 51.7% |

**Read it carefully.**

- **At 2e-4 the gate's wording is met.** Trained alike, the dynamic-trained policy beats the
  point-mass-trained one on the real vehicle, outside the CI.
- **But training that hard hurts both.** Each falls below the hand-tuned seed it refines. The
  dynamic model makes training hurt less; it does not make the policy better than the seed.
- **At the stable 5e-5 there is no difference.** Neither policy moves far from the seed.
- **What is left.** The training loss (distance to the goal after a window, plus a clearance
  margin) is not the deployment reach, which the carrot FSM shapes. The next step selects
  checkpoints on Jolt reach (doc 31's recorded-fitness seam).

**Checkpoints selected on Jolt reach** (`NavPlantConvergence.CheckpointSelectionOnJoltReach`, a
heavy run; `P8B_SELECT_LR`, `_STEPS`, `_EVERY` and `_VAL` override it):

- **The setup.** The same two trainings at lr 2e-4 for 300 steps. Each scores its untrained
  policy and every 30th step by `reach_on_plant` on validation seeds (200 on, never the
  evaluation's), and ends on the best (above).
- **The evaluation.** The selected policies and the seed on the gate's 20 held-out seeds.

| Validation | Point-mass: selected step, held-out reach | Dynamic: selected step, held-out reach | The seed | Dynamic - point mass, 95% CI | Dynamic - seed, 95% CI |
|---|---|---|---|---|---|
| 4 seeds (scale `0.035f`) | 120, 49.4% | 30, 53.1% | 51.9% | +3.8 [+0.9, +6.7] | +1.3 [-0.6, +3.3] |
| 8 seeds (scale `0.035`) | 120, 50.1% | 60, 52.7% | 51.7% | +2.6 [+0.3, +4.7] | +1.0 [-1.2, +3.4] |

The validation curves (8 seeds), from the untrained policy's 0.479:

- **Point mass:** about flat to step 120 (0.500), then down steadily to 0.33.
- **Dynamic:** up to step 60 (0.505), down to 0.39 by step 120, and back to 0.45 by step 300.

**Read it carefully.**

- **Selection removes the damage.** Both selected policies stay within 2.5 points of the seed.
  Without selection, at this rate they ended at 35% and 44%.
- **The gate's wording holds, now near the seed.** The dynamic-trained policy beats the
  point-mass-trained one outside the CI both times, by 2.6 to 3.8 points.
- **No trained policy beats the seed yet.** The dynamic one leads it by 1.0 to 1.3 points, but
  the CI includes 0.
- **Expect shrinkage.** The best of 11 noisy validation scores overstates its policy: the 8-seed
  gains of +2.1 and +2.6 points over the untrained policy became -1.6 and +1.0 held out.
- **The useful window is early.** The dynamic training's gains come in the first 60 steps at
  this rate. Smaller steps with denser checkpoints, a larger validation set, or a loss closer to
  reach are the next levers.

**Lower rates, denser checkpoints.** The same test, 8 validation seeds, 31 checkpoints per
training (`P8B_SELECT_LR`, `_STEPS`, `_EVERY`). `lr` is the peak: `train_config::cosine_lr`
(on by default) anneals it to `lr_min` over the run, so a shorter run anneals faster. With seeds
in parallel, each run took about 9 minutes, three at once.

| Peak lr, steps, every | Point mass: step, held-out | Dynamic: step, held-out | Dynamic - point mass | Dynamic - seed (51.7%) |
|---|---|---|---|---|
| 2e-4, 300, 30 (above) | 120, 50.1% | 60, 52.7% | +2.6 [+0.3, +4.7] | +1.0 [-1.2, +3.4] |
| 1e-4, 300, 10 | 210, 51.1% | 160, 53.5% | +2.4 [+0.3, +4.4] | +1.9 [-0.8, +4.4] |
| 5e-5, 600, 20 | 440, 48.9% | 380, 50.5% | +1.7 [-1.2, +4.5] | -1.1 [-4.0, +1.6] |
| 2e-4, 150, 5 | 70, 50.5% | 70, 51.7% | +1.1 [-0.8, +3.0] | +0.0 [-1.9, +2.1] |

- **No setting beats the seed outside the CI.** The best, 1e-4 every 10 steps, leads it by
  +1.9 [-0.8, +4.4].
- **At the lower rates the validation curves are flat.** Every checkpoint at 1e-4 and 5e-5
  scores between 0.445 and 0.523 against the untrained 0.479: no climb to sample more finely.
  At those rates the training loss barely moves Jolt reach either way.
- **Denser checkpoints raise the winner's curse.** The selected checkpoints score 3.4 to 4.4
  points above the untrained policy on validation. The best of 31 draws with 1 to 1.5 points of
  noise gives 2 to 3 points of that by itself. Held out, the selected policies land between
  -2.8 and +1.9 points from the seed.
- **The dynamic training still comes out ahead.** It beats the point-mass training in all four
  settings (+1.1 to +2.6), outside the CI in two.
- **So the binding limit is the signal, not the step size.** The next levers act on it: many
  more validation seeds (32 cost about two rounds of the parallel evaluation), or Jolt reach as
  the training signal itself rather than only the selector.

**32 validation seeds** (now the test's default; `P8B_SELECT_VAL`). A 32-seed score carries about
half a point of the plant's chaos. The 2e-4 run took about 10 minutes, the 1e-4 run 17.

| Peak lr, steps, every | Validation seeds | Point mass: step, held-out | Dynamic: step, held-out | Dynamic - point mass | Dynamic - seed (51.7%) |
|---|---|---|---|---|---|
| 2e-4, 300, 30 | 8 | 120, 50.1% | 60, 52.7% | +2.6 [+0.3, +4.7] | +1.0 [-1.2, +3.4] |
| 2e-4, 300, 30 | 32 | 120, 50.1% | 60, 52.7% | +2.6 [+0.3, +4.7] | +1.0 [-1.2, +3.4] |
| 1e-4, 300, 10 | 8 | 210, 51.1% | 160, 53.5% | +2.4 [+0.3, +4.4] | +1.9 [-0.8, +4.4] |
| 1e-4, 300, 10 | 32 | 260, 52.0% | 130, 52.3% | +0.3 [-2.2, +3.0] | +0.6 [-1.3, +2.7] |

The validation curves (32 seeds), from the untrained policy's 0.494:

- **2e-4:** point mass flat to step 120 (0.508), then down to 0.33; dynamic up to 0.509 at
  step 60, then down to about 0.42.
- **1e-4:** point mass creeps up to 0.50-0.516 and holds; dynamic rises to 0.521 at step 130,
  then falls to 0.485 by step 300.

**Read it carefully.**

- **Training's real effect is small.** With the noise down, the curves are smooth and rise only
  1.4 to 2.7 points on validation at their best. Held out, that is +0.3 to +0.6 against the seed
  at 1e-4.
- **The 8-seed 1e-4 lead was mostly luck.** Its dynamic policy led the seed by +1.9; with 32
  seeds the chosen checkpoint leads by +0.6.
- **The dynamic-over-point-mass gap is about damage.** It holds at 2e-4 (+2.6), where training
  hurts the point-mass policy more, and vanishes at 1e-4 (+0.3), where neither is hurt.
- **So the training loss moves Jolt reach by about a point at most.** Selection stops it from
  hurting, but cannot add what training does not find. The next lever is the signal: Jolt reach
  as the training objective (for example a zeroth-order fine-tune of the selected policy on
  `reach_on_plant`), or a loss closer to it.

**Zeroth-order fine-tuning on Jolt reach** (`cvc::physics::es_finetune_on_plant`,
`inc/cvc/physics/nav_es.h`):

- **The method.** Antithetic evolution strategies over the policy's flat weights
  (`coef_mlp::export_flat` / `with_flat_weights`).
  - Each iteration scores `pairs` perturbations either way on fresh city seeds, shared by the
    whole population.
  - Centred ranks weight the directions into a gradient estimate, which Adam follows.
  - The centre is validated on `reach.seeds`, and the best is kept, the start included.
  - `tail = 3` searches only the output layer's bias, which shifts the coefficient basin.
- **The tests.** `NavPlantConvergence.EsFinetuneOnJoltReach` (`P8B_ES_*` override it), with
  `CoefficientLeverageOnJoltReach` and `BasinGridOnJoltReach` alongside.
  - It and `EsEnergyAtHeldReachOnJolt` (below) are experiments: they run only with
    `CVC_NAV_ES_EXPERIMENTS=1`. On a hosted CI runner, run alone, the fine-tune took over an
    hour on Linux and 50 minutes on macOS, and the energy run 40 and 30. Their one check,
    best >= start, holds by construction. `NavPlant.EsFinetuneOnPlantMechanics` checks the
    mechanics in every build.

How much the policy moves Jolt reach (32 validation seeds; `CoefficientLeverageOnJoltReach`):

| Policy | Reach |
|---|---|
| the seed's constant (alpha, beta, gamma) = (1, 3, 4) | 50.2% |
| alpha x0.5 / x2 | 46.0% / 49.7% |
| beta x0.5 / x2 | 47.1% / 52.0% |
| gamma x0.5 / x2 | 51.3% / 47.5% |
| the dynamic-trained policy at its selected checkpoint | 52.1% |
| it + random weight noise, sigma 0.02 / 0.05 / 0.1 | 50.7-50.8% / 51.4% / 48.2-51.1% |

- **The basin has the leverage, about ±4 points.** Every random weight perturbation of the
  trained policy costs 0.7 to 4 points: it sits near a local top.
- **ES over all 4,739 weights** (40 iterations x 16 pairs, sigma 0.02, 4 seeds each) never
  beat its start on validation; held out it stays at 52.3%.
- **ES over the basin** (`tail = 3`, 30 x 8 pairs, sigma 0.2, 8 seeds each): from the trained
  policy, again no gain. From the seed, +1.0 on validation but -0.1 [-2.3, +2.1] held out. Its
  steps (about 6% in beta) move reach less than the plant's chaos.

**A grid over the basin does what ES could not** (`BasinGridOnJoltReach`): constant policies
with alpha 1, beta in {3, 4.5, 6, 9} and gamma in {2, 3, 4}, on the 32 validation seeds; the
top three then on the 20 held-out seeds against the seed.

| Basin | Validation | Held out | Against the seed (51.7%) |
|---|---|---|---|
| beta 9, gamma 4 | 52.1% | 55.4% | +3.8 [+1.9, +5.7] |
| beta 6, gamma 4 | 52.0% | 52.7% | +1.0 [-1.0, +2.9] |
| beta 4.5, gamma 2 | 51.4% | 54.2% | +2.5 [+0.3, +4.7] |

- **The first policy that beats the seed on Jolt outside the CI.** It is the seed's own form with
  a three-times stronger goal spring: (1, 9, 4).
- **It sits on a cliff's edge.** A goal spring too strong for the damping collapses reach to
  about 20%: beta 9 with gamma 3, beta 6 with gamma 2, and beta 9 with gamma 2 all did. The
  winner is one grid step from it.
- **So the coefficient policy's leverage on Jolt is mostly its basin.** The seed's basin was
  tuned on the kinematic sim. The learned, state-dependent part adds little on this vehicle and
  this city.

Not yet:
- a learned, state-dependent policy that beats the seed on Jolt outside the CI (a tuned
  constant basin does, above);
- the dynamic vehicle in pycvc (its `nav_train_coef_mlp` takes rollout 0/1 only, and the
  material trainer's binding turns on the bicycle and Jolt, not this vehicle);
- a CUDA build of the plant (it is `CVC_HD`, but nothing compiles it for the device yet).

## The four-wheel vehicle: `dyn4_plant` (P8d)

`diff::dyn4_plant` (`inc/cvc/nav/detail/dyn_4w.h`) is P8a's single-track vehicle on its four
contact patches. `bike_control` commands it as it commands `dyn_plant`, so a policy trains
through per-wheel grip, the terrain under each wheel, and the load
each corner carries.

```cpp
#include <cvc/nav/dyn_4w.h>
cvc::nav::diff::dyn4_params p = cvc::physics::nav_plant::dyn4_params_at(vehicle_desc::roboracer(), cfg.veh_L);
my_ground ground;   // at(wx, wy, mu, height) at a world point, templated on the scalar
cvc::nav::diff::dyn4_bike_step(F, s, gx, gy, al, be, ga, v, p, ground, s1);
cvc::nav::diff::dyn4_bike_step_bwd(F, s, gx, gy, al, be, ga, v, p, ground, g_s1, g_s, gal, gbe, gga);
```

**State** (14 values): P8a's `(x, y, psi, vx, vy, r)`; the body's heave `z`, roll `phi` and pitch
`th` from its rest height on flat ground, with their rates; and the steering `delta` and drive
force `a` behind their actuators.

**One step**:

- **Wheels.** Front left, front right, rear left and rear right sit at (lf, ±tf) and (-lr, ±tr)
  from the centre of gravity. The front pair takes Ackermann angles for the virtual centre wheel:
  tan delta_i = L tan delta / (L - y_i tan delta).
- **Ground.** Each wheel reads its friction and terrain height from the ground sampler at its
  world position. The plant is templated on the sampler, so the terrain's gradient flows through
  the dual numbers too.
- **Loads.** Each corner's spring-damper, F = Fz0 + k (height - corner height) - c (corner rate),
  is that tire's load, floored by a softplus so a tire pushes but never pulls.
- **Tires.** Each wheel's drive or brake share saturates at mu_i Fz_i, and Pacejka gives the
  lateral force within the friction ellipse's remainder. (vy, r) advance by implicit Euler, each
  tire linearized by its secant through its root (P8a's solve, four tires).
- **Body.** (z, phi, th) advance by implicit Euler on the corners' springs and dampers, driven by
  the ground and the tire forces' moments about the centre of gravity.
- **The rest is P8a's:** the speed prediction and correction, the low-speed blend and the pose.
- **Adjoint.** As P8a: the plant is written over a scalar type, and `dyn4_plant_vjp` runs it on
  forward-mode duals.

**Parameters** from the spec sheet: `nav_plant::dyn4_si_of(vehicle_desc)`.
- P8a's numbers, plus each axle's half track.
- The chassis box's roll and pitch inertias.
- Each corner's spring and damper, from its axle's suspension frequency and damping ratio at the
  corner's static load.
- `dyn4_params_of` converts them by length exponent.
- `dyn4_params_at(desc, wheelbase)` gives the trainer's normalized vehicle, as P8a does.

**Gates** (`nav_dyn_4w_test`, the Humvee from its vehicle_desc unless noted; the tires fitted to
Jolt's since #753):

| Gate | Result |
|---|---|
| At rest on flat ground, 200 steps | stays put; the loads sum to m g |
| Single-track limit (zero track, rigid corners) against P8a's `dyn_plant`: steer, throttle, then brake from 15 m/s | positions within 0.130 m over 93 m; velocities within 0.016 m/s |
| A steady turn: the roll moment the springs carry against h x the lateral force | -5118 against -5116 N m; the outside wheels loaded |
| Steady braking at 3 m/s^2: the front axle against the quasi-static m (g lr - a h) / L | 15820 against 15820 N |
| Braking with the left wheels on mu 0.3 and the right on 0.9 | yaws toward the high-mu side (-0.89 rad in 1.8 s) |
| An 8 cm bump under the left wheels | front left peaks at 1.37 x its static load, front right 1.11 x |
| The plant's VJP against central differences (double; cruise, corner, braking in a turn, crawl, a bump) | worst relative 2.6e-9 |
| One step under the controller (a RoboRacer in the trainer's city, float) | directional relative error 4.0e-5 |
| Steady lateral acceleration (the body's, vy' + r vx), mu 0.4 / 0.9 | 0.94 / 0.89 mu g |
| Stopping from 20 m/s, mu 0.4 / 0.9 | 47.2 / 21.5 m against v^2 / (2 mu g) = 51.0 / 22.7 m |
| Against Jolt's Humvee (physics_vehicle_test's numbers) | skidpad 6.30 m/s^2 at mu 0.7 (Jolt 6.85); stopping 24.10 m from 20 m/s at mu 0.8 (Jolt 25.90) |
| Ackermann, as Jolt's gate: cot(right) - cot(left) against track / wheelbase | exact (1e-12) for delta from -0.3 to 0.45 |
| Held at delta at 3 m/s, the low-speed blend off: the rear axle's circle against L / tan(delta) | -0.03 / +0.18 / +0.62% at 0.15 / 0.30 / 0.45 rad |
| Golden for the torch twin (`tests/data/dyn4_golden.json`; the sprung and rigid Humvee on a mu split with a bump): next state and VJP | reproduced to 1e-9 |

A gradient check's starting positions should not be the scene's sampled starts. Those sit on
occupancy-cell centres, which are the SDF field's grid nodes, where the bilinear field has a
kink: a central difference there averages two cells' slopes. Jittered off the nodes, the
controller check above went from 5e-2 to 6.2e-5.

The external force reaches this plant as it reaches the others: see
[An external force in the differentiable rollout](#an-external-force-in-the-differentiable-rollout).

Not yet:
- the GRL-SNAM torch twin, held to the golden above (and to the force port's,
  `tests/data/dyn4_ext_rollout_golden.json`);
- the anti-roll bars, the unsprung masses and wheel spin.

## An external force in the differentiable rollout

The deployed drive takes a per-agent force through `ext_force` (`drive_step_ext`,
`bicycle_rollout_ext`). The differentiable rollout takes the same force, so a trainer can learn
whatever produces it through the real controller and vehicle.

**One step** (`diff::ext_in`, `detail/diff_rollout.h`):

```cpp
diff::ext_in e;
e.fx = fx; e.fy = fy;       // F_ext at this step's pose, normalized drive frame
e.dfx_dox = ...;            // optional J = dF_ext/do: the reverse adds J^T dL/dF into dL/do
e.steer = 1;                // it also steers, like ext_force::steer
diff::bike_step(F, ox, oy, th, sp, gx, gy, al, be, ga, v, ox1, oy1, th1, sp1, &e);
float g_fext[2];
diff::bike_step_bwd(F, ox, oy, th, sp, gx, gy, al, be, ga, v, g_ox1, g_oy1, g_th1, g_sp1,
                    gox, goy, gth, gsp, gal, gbe, gga, &e, g_fext);
```

- **Where it enters:** exactly where `rollout_impl` adds `ext_force`. It joins the barrier and
  goal forces in the longitudinal command and, when it steers, the repulsive force in the steering
  bias. The behind branch's barrier term stays barrier-only.
- **Null is unchanged:** a null `ext_in` is the controller as it was, bit for bit.
- **A force computed in world units:** the drive frame is o = S (w - c). A caller that writes a
  world-frame force into the drive frame unscaled passes
  F_drive = F_world. Its Jacobian still needs the chain rule: dF/do = (dF/dw) / S. Passing dF/dw
  instead is off by a factor of S.
- **The dynamic plants:** `bike_control`, `bike_control_bwd`, `dyn_bike_step` and
  `dyn_bike_step_bwd` (P8a's single track), and `dyn4_bike_step` and `dyn4_bike_step_bwd` (P8d's
  four wheels, on its ground sampler), take the same pair.

**A trajectory** (`diff::bike_rollout_ext` / `bike_rollout_ext_bwd`, `inc/cvc/nav/ext_rollout.h`;
the dynamic twins are `dyn_rollout_ext` and, for the four-wheel plant on a ground `G`,
`dyn4_rollout_ext<G>` / `dyn4_rollout_ext_bwd<G>`, whose tape holds `dyn4_state`):

- **Per-step inputs:** the goal and the coefficients may change at every step (the carrot, and
  coef_mlp's per-tick output). They are exogenous: recorded, with no derivative through the pose.
- **The force:** a callback gives F and J at a pose. It is sampled every `hold` steps and held
  between, as a harness that computes it once per frame does. `hold = 1` is the deployed drive's
  per-substep force.
- **The tape:** every step's state, and the force and J it used.
- **The reverse:** it takes dL/dstate at every step and returns dL/dF_ext at every step, dL/dcoef
  (optional) and dL/d(initial state). A hold window's dL/dF goes through J at the step where F was
  sampled.
- **Scope:** host only, one agent per call, independent agents for threads.

Measured (`nav_dyn_bike_test`, `DiffExtForce` and `DiffExtRollout`):

| Check | Result |
|---|---|
| One step against the deployed `bicycle_rollout_ext` (64 agents, with and without steering) | identical (worst 0.0) |
| A zero force against no force, forward and backward | identical |
| dL/dF_ext against central differences, one step | 5.0e-4 kinematic, 1.6e-4 dynamic; 1.3e-3 through a position-dependent force |
| A 10-step kinematic trajectory, hold 1 / 3: dL/d(initial state), dL/dF, dL/dbeta | 2.9e-4 / 3.0e-4, 2.3e-3 / 1.9e-3, 8.3e-4 / 1.3e-3 |
| The same on the dynamic twin: dL/d(initial state), dL/dF | 6.8e-4 / 6.2e-4, 9.5e-4 / 1.0e-3 |
| Four wheels (`nav_dyn_4w_test`, `Dyn4ExtForce` and `Dyn4ExtRollout`; the RoboRacer on a mu split with a bump): a zero force against no force | identical |
| Four wheels, one step: dL/dF_ext, steering / not; through a position-dependent force | 8.6e-5 / 0 (the speed command at its limit: both sides zero); 3.6e-4 |
| Four wheels, a 10-step trajectory, hold 1 / 3: dL/d(initial state), dL/dF | 5.7e-3 / 1.9e-3, 1.3e-3 / 1.4e-3 |

The finite differences are taken where they measure a slope. The starts are jittered off the
SDF's grid nodes. A case whose forward and backward differences disagree, which straddles a
controller switch, or whose central differences at eps and eps / 2 disagree, where the slope
is sharply peaked within the step, is skipped and counted, at most a quarter of them. Which cases
those are depends on the scene's draws, which are the same on every standard library; before
`sample_starts_goals` wrote its draw out, macOS's libc++ drew others and failed the earlier
unfiltered sums (dL/dF 0.38). Swept over 100 other draws (`CVC_EXT_CASE_SEED`),
none fails. The four-wheel checks use the same filter. Their 10-step trajectory crosses more
switches (a third of the cases may be skipped), and its initial-state gradient, which runs through
every step's plant and clamps, is held to 1e-1. Swept over `CVC_EXT_CASE_SEED` 1..100, none fails.
The worst were 1.4e-2 (one step's dL/dF), 3.4e-2 (the trajectory's dL/dF) and 6.6e-2 (its
dL/d(initial state)).

**The torch twin** is GRL-SNAM's `grl_snam/ext_rollout.py` (CVC-Lab/GRL-SNAM#122): batched,
float64 or float32, CPU or CUDA, with autograd as the reverse.
- **Its fixture:** `DiffExtRollout.Golden` writes `tests/data/ext_rollout_golden.json`, six agents'
  12-step trajectories and reverse gradients, which the twin replays.
- **Agreement:**
  - In float64, its autograd matches this float reverse to 1.9e-7 (dL/dF_ext), 4.3e-9 (dL/dcoef)
    and 1.6e-7 (dL/d(initial state)).
  - The trajectories agree to 1.6e-7.
  - So the finite-difference figures above are the differences' own error, not an adjoint gap.
- **The four-wheel fixture:** `Dyn4ExtRollout.Golden` writes `tests/data/dyn4_ext_rollout_golden.json`
  for the twin's four-wheel path (not written yet): four agents' 10-step trajectories of all 14
  state components and their reverse gradients, with the field, the plant's parameters and the
  ground (a friction split and a bump) they used. Rewrite it with `CVC_DYN4_EXT_GOLDEN_WRITE=1`.

## Energy in the loss: the power model (P8c)

The dynamic rollout can price what the vehicle draws from its fuel or battery, as the P3 ledger
counts it. A differentiable power model (`diff::power_step`, `detail/dyn_power.h`) reads the
dynamic vehicle's state at each step's end, and the trainer adds it to the loss.

**The model.** With the drive power P = m a vx (`a` the drive force per unit mass, `dyn_state::a`):

```
E = dt (k_pos P+ + k_neg P- + p_idle + c_v |vx| + c_v3 |vx|^3 + c_lat m (vx r)^2 |vx|)
```

- P+ and P- are smooth positive and negative parts, and |vx| a smooth magnitude, so E is smooth.
- `k_pos` is the source energy per joule of positive drive work: the driveline and engine together.
- `k_neg` is what braking returns: 0 for a fuel engine, which burns none on the overrun, and
  negative where it regenerates.
- `p_idle` is what the source draws at rest. On the Humvee it is mostly engine friction at
  running speed.
- `c_v` and `c_v3` carry rolling resistance and drag where the dynamic vehicle leaves them out (a
  direct drive's, whose fitted command is the achieved acceleration).
- `c_lat` is cornering: a tire's lateral force slips it sideways, losing about m a_lat² |vx| / C,
  with a_lat = vx r.

**Calibrated to the ledger** (`cvc::physics::fit_power`, `physics/plant_log.h`):

```cpp
plant_log log(sim, plant);  // each planar_sample now carries the tick's energy (J)
...
const power_fit f = fit_power(log.runs(), dt, desc);        // non-negative least squares
const power_fit h = evaluate_power(held_out, dt, desc, f.si);  // r2, total and per-run error
cfg.power = cvc::nav::dyn_power_params_of(f.si, desc.mass, frame);
```

- Every term is linear in its coefficient, so the fit is least squares on each tick's energy,
  with each coefficient's sign held.
- The fit reads the drive force the dynamic vehicle needs to make the motion the plant made: the
  measured acceleration less its own drag, rolling resistance and grade. The trainer's rollout
  carries that same force as `dyn_state::a`.
  - A first version read nav's command through the actuator's lag instead. At cruise that
    command is about zero, while Jolt's driver model holds speed with its own trim, so the
    resistances' work was invisible and the fit put the Humvee's whole draw into idle.
- `cvc plant-log --fit-power` fits every seed but the last and reports the last
  (`residual.json`'s "power"). `samples.csv` gains an `energy` column.

**Measured** (`PlantLogPowerConvergence`, Windows): each vehicle fitted on four seeds of both
scenes, 30 s each, and judged on the runs of two held-out seeds that hit no other vehicle (22 of
24 for each):

| Vehicle | Held-out tick r² | Total energy | Swerve | City | Worst run |
|---|--:|--:|--:|--:|--:|
| Humvee | 0.90 | +1.3% | +8.7% | -1.6% | 13% |
| RoboRacer | 0.97 | +1.9% | +17.7% | -0.2% | 28% |

- A run that hit another vehicle (`planar_sample::vehicle_contact`, or an impact past `kImpactG`)
  is reported apart. After the hit, the RoboRacer's two stalled with their wheels spinning, and
  the model missed them by -35% and -8%: it has no collisions and no wheel spin, so no term of its
  state sees that energy. The Humvee's two cost what the model gives (-0.4%, +0.3%).
- Which runs collide depends on the platform's floating point. Judged on all 24 runs, the
  RoboRacer's held-out r² was 0.91 on Windows and 0.60 on Linux, where two more of its city runs
  missed by about +31%.

- Fitted on one scene's two seeds, the swerve's held-out totals missed by 12% (Humvee) and 22%
  (RoboRacer). A seed drives all its agents at one speed, so two seeds cannot tell idle from speed.
- The swerve's slowest held-out seed is still over-predicted, by up to 35% a run on the RoboRacer.
  Its measured energy grows faster with speed than any of the terms.
- On the Humvee, runs at the same speed can draw very different energy, most likely from the
  gearbox: at the same road speed, a different gear means a different engine speed and friction.
  A planar model has no gear.

**In the loss** (`train_config::w_energy`, `train_config::power`; `rollout_kind::dynamic`):

- Each step adds `w_energy / window · E_t / (hdt · P_full)` per agent. P_full is the source power
  at full drive force and top speed (`diff::power_full`), so the term is the window's mean power as
  a fraction of full power: O(1), a preference like `w_coll`.
- Its adjoint lands on the step's end state, (vx, r, a)_{t+1}, before the rollout's reverse.
- `w_energy = 0` (the default) leaves the loss and its gradient bit for bit.
- It needs the dynamic rollout and a power model of `dyn`'s vehicle (its mass), or it throws.
- Gates (`nav_coef_train_test`):
  - `PowerStepMatchesFiniteDifferenceAndConverts`: the step's derivatives against central
    differences, and the SI conversion.
  - `EnergyGradcheckMatchesFiniteDifference`: the energy term's own gradient, direction error
    9.0e-4.
  - `EnergyTrainingDrawsLessEnergy`: over 60 steps from the same start the energy term falls
    0.970 → 0.937 with it, against 0.962 without it.
- **On Jolt, the gate is not met** (`NavPlantConvergence.EnergyTrainedPolicyOnJolt`, Windows).
  - The setup: the RoboRacer's power model fitted to its own ledger, then two dynamic-rollout
    trainings that differ only in `w_energy`, both scored on the P8b gate's 20 held-out city
    seeds by `cvc::physics::score_on_plant`. That is reach_on_plant's runs, plus the energy
    the agents drew and the distance their chassis drove; Wh/km is the fleet's total over its
    total.
  - The fit: k_pos 1.47, k_neg -0.66, p_idle 4.5 W, c_v 0, c_v3 0.0015, c_lat 0.018 (r² 0.955).
  - Results, with paired-bootstrap 95% CIs over the 20 seeds:

    | Training | w_energy | Reach with | Reach without | Δ reach (points) | Δ Wh/km | Metres a seed (with / without) |
    |---|--:|--:|--:|--:|--:|--:|
    | lr 5e-5, 150 steps | 3 | 51.2% | 51.1% | +0.1 [-1.6, +1.8] | -0.03 [-0.52, +0.43] | 2068 / 2110 |
    | lr 2e-4, 300 steps | 1 | 14.7% | 39.0% | -24.3 [-27.3, -21.2] | -0.23 [-0.89, +0.66] | 1095 / 2589 |
    | lr 2e-4, 300 steps | 3 | 11.0% | 39.0% | -27.9 [-31.5, -24.5] | +0.17 [-0.59, +1.12] | 940 / 2589 |
    | lr 2e-4, 300 steps | 10 | 7.6% | 39.0% | -31.4 [-34.8, -28.1] | -0.27 [-1.15, +0.66] | 563 / 2589 |
    | lr 2e-4, 300 steps | 30 | 5.8% | 39.0% | -33.1 [-36.5, -29.9] | -0.48 [-1.31, +0.56] | 306 / 2589 |

    The untrained seed reaches 51.7% at 4.02 Wh/km.
  - At the gentle rate, training barely moves the policy, as in P8b, and the term changes
    nothing.
  - Where training does move it, the term teaches the policy to stop driving, not to drive for
    less: distance falls 2-8x and reach with it. Energy per km does not fall significantly
    against the policy trained without the term.
  - Per-seed Wh/km ranges from 2.7 to 5.8 on the same policy. The plant's chaos is large next to
    any per-km effect.
  - The cause is the term's form. It prices mean power over the window, so the cheapest policy
    is the one that moves least. The gate asks for energy per distance, at the same reach.
- **Priced against progress** (`train_config::energy_ref`):
  - Each step adds `w_energy / window · softplus(E_t - energy_ref · p_t) / (hdt · P_full)`, with
    `p_t = |o_t - goal| - |o_{t+1} - goal|` the step's progress toward the goal.
  - A step pays only for the energy its progress does not cover at the reference, and the smooth
    hinge (1% of a full-power step wide) keeps the term >= 0, so it never rewards progress itself.
  - `cvc::nav::dyn_energy_ref_of(wh_per_km, frame)` converts a reference from Wh/km: 3.6 J/m,
    whose length exponent is 1.
  - Its adjoint adds the progress's gradient on both ends of the step, |o_{t+1} - goal| and
    |o_t - goal|. `PricedEnergyGradcheckMatchesFiniteDifference` checks it: direction error
    1.4e-3 at 2 Wh/km.
  - `energy_ref = 0` (the default) is the time-priced term above, bit for bit.
- **On Jolt, priced against progress: the reach loss shrinks, but the gate is still not met.**
  Same gate and seeds, lr 2e-4 and 300 steps (where training moves the policy); the policy
  trained without the term reaches 39.0% at 2.48 Wh/km over 2589 m a seed:

  | w_energy | Priced at (Wh/km of progress) | Reach with | Δ reach (points) | Δ Wh/km | Metres a seed |
  |--:|--:|--:|--:|--:|--:|
  | 3 | 4 | 24.9% | -14.1 [-17.5, -10.6] | +0.34 [-0.25, +0.93] | 1587 |
  | 3 | 8 | 31.9% | -7.1 [-10.5, -3.5] | +0.05 [-0.32, +0.42] | 1761 |
  | 3 | 16 | 34.3% | -4.7 [-7.7, -1.5] | +0.35 [-0.28, +1.04] | 1799 |
  | 10 | 8 | 29.9% | -9.1 [-12.6, -5.4] | +0.05 [-0.47, +0.68] | 1540 |

  - The policy keeps driving, and gives up a third to a fifth of the reach the time-priced term
    cost it. The higher the reference, the less it gives up.
  - It still draws no less per km on Jolt: every Δ Wh/km is between -0.05 and +0.35, and every
    CI crosses 0.
  - So what the trainer saves in the planar power model does not reach Jolt's ledger. The fit
    describes the untrained policy's driving (r² 0.955) and the gate's seeds vary 2.7-5.8 Wh/km
    on one policy. The differences the term could make are smaller than both.
  - Every trained policy here draws less per km than the untrained seed (2.5-2.8 against 4.02
    Wh/km), with or without the term. Training at this rate also costs reach (39.0% against the
    seed's 51.7%), so that saving is the slower driving the training itself brings, not the
    energy term.
- **Why: the model does not see half of what the gate's runs draw.**
  - `plant_reach_options::predict_energy` logs every gate run (`plant_log`) and gives the fitted
    model's energy over the same motion (`plant_drive_score::model_J`). `plant_drive_score::ledger`
    sums the agents' P3 ledgers, so each run says where its energy went.
  - On the gate's dense city (48 RoboRacers in the occupancy-grid city), the model under-predicts
    every policy: by 40% (without the term), 53% (priced at 8 Wh/km) and 31% (the seed). It was
    within ±1.4% on the plant-log scenes it was fitted to.
  - It does predict the direction of what the term trains. On the priced policy's own Jolt runs
    it says the policy saves -0.30 Wh/km [-0.38, -0.24]; Jolt measures +0.05. Per-run Wh/km,
    model against measured, correlates at r = 0.74 over the 60 runs, and the per-seed paired
    differences at r = 0.50.
  - The ledger shows what it misses (Wh/km of the fleet's distance; w_energy 3 at 8 Wh/km):

    | Policy | Engine | Tire slip | Brakes | Drivetrain | Aero | Rolling | Regen |
    |---|--:|--:|--:|--:|--:|--:|--:|
    | Without the term | 2.43 | 1.34 | 0.63 | 0.45 | 0.17 | 0.14 | 0.38 |
    | With it | 2.31 | 1.67 | 0.34 | 0.42 | 0.02 | 0.14 | 0.18 |
    | The untrained seed | 4.15 | 2.16 | 1.42 | 0.78 | 0.18 | 0.14 | 0.86 |

  - Tire slip is about half of the engine's work here. The model sees only the lateral part of
    it, and that only through c_lat (vx r)^2 |vx|. Longitudinal slip, and wheels pushing on
    walls and on each other, leave no trace in the planar motion it reads.
  - The trained policy did what the term asks: it brakes less (0.63 -> 0.34) and drives slower
    (aero 0.17 -> 0.02), and the model counts both. But it slips its tires more (1.34 -> 1.67),
    which the model does not count, and that cancels the saving on Jolt.
- **The tire term** (`power_params::tire_lat`, `tire_lon`; `diff::power_step_tire`):
  - `diff::dyn_tire_power` gives what the dynamic vehicle's own tires lose to slip at a state
    (vx, vy, r, delta, a), from the same loads, force split, friction ellipse and Pacejka curves
    `dyn_plant` integrates.
    - Lateral: each axle's force times the slip velocity its slip angle implies, u sin(alpha).
      Pacejka's force has alpha's sign, so the product is >= 0 and smooth everywhere. The
      geometric sideways velocity disagrees with the force's sign at a crawl, where the slip
      angles' speed floor acts, and gave a corner there.
    - Longitudinal: each axle's drive or brake force F times kappa u, kappa the slip ratio at which
      its Pacejka curve, scaled to the axle's grip, gives F.
  - The step adds `dt (tire_lat P_lat + tire_lon P_lon)`. Its gradient on (vx, vy, r, delta, a)
    comes from forward-mode duals, so the energy term's adjoint now also reaches vy and delta.
  - `fit_power` calibrates it in two stages when the runs carry the ledger's tire term
    (`planar_sample::tire`, which `plant_log` now records per tick):
    1. Non-negative least squares of each tick's ledger `tire` on P_lat and P_lon
       (`power_fit::tire_cal_lat`, `tire_cal_lon`, `tire_r2`).
    2. The calibrated sum joins the energy fit as one column, whose coefficient is what the
       source pays per tire J.
  - `fit_power(std::vector<power_runs>, ...)` fits run sets logged at different ticks together.
    `score_on_plant`'s `logs` argument returns every scored run's `plant_log`, so a model can be
    fitted on the scene it is judged on.
  - Gates:
    - `PowerStepTireMatchesFiniteDifference`: all five derivatives at 180 states.
    - `TireEnergyGradcheckMatchesFiniteDifference`: direction error 5.0e-4, and 3.1e-3 priced at
      8 Wh/km.
    - `FitCalibratesTheTireTermToTheLedger`: a known calibration and price come back to 0.1%.
- **On Jolt, with the tire term fitted on the dense city too** (8 seeds of the untrained policy
  on the gate's own city, beside the plant-log scenes):
  - The fit: k_pos 1.61, k_neg -0.76, p_idle 7.9 W, c_lat 0.0016, tire_lat 1.07, tire_lon 2.57.
    The energy r² over every tick is 0.69. The tire term explains the ledger's per-tick tire
    energy at r² 0.25 only.
  - The model now misses far less on the gate's runs: -3.9% on the seed (from -31%), -12.6% on
    the policy trained without the term (from -40%).
  - The gate is still not met (lr 2e-4, 300 steps, w_energy 3; without the term: 39.0% at
    2.48 Wh/km):

    | Priced at (Wh/km) | Reach with | Δ reach (points) | Δ Wh/km measured | Δ Wh/km the model predicts | Tire slip, without → with |
    |--:|--:|--:|--:|--:|--:|
    | 0 (time) | 11.4% | -27.6 [-31.0, -24.3] | +0.10 [-0.75, +1.18] | +0.86 [+0.72, +1.01] | 1.34 → 1.79 |
    | 8 | 29.9% | -9.1 [-12.4, -5.6] | -0.02 [-0.51, +0.46] | -0.26 [-0.36, -0.17] | 1.34 → 1.64 |
    | 16 | 34.0% | -5.0 [-8.3, -1.1] | +0.17 [-0.43, +0.87] | -0.27 [-0.36, -0.18] | 1.34 → 1.77 |

  - Every trained policy's tire slip on Jolt rises against the policy trained without the term,
    whatever the model predicts. The model's tire term, which explains a quarter of the ledger's,
    does not see the slip these policies add.
  - So the slip that grows is not the planar vehicle's. Most likely it is contact: 48 vehicles in
    a dense grid touch walls and each other, and tires scrub in contact and spin in stalls. The
    planar rollout has neither collisions nor wheel spin, so no term of its state can price them.
- **ES on Jolt's measured energy** (`es_options::fitness`, `es_energy_at_held_reach`;
  `NavPlantConvergence.EsEnergyAtHeldReachOnJolt`):
  - `es_finetune_on_plant` can now climb any score of a policy's Jolt runs (`score_on_plant`).
    Each iteration then scores the start policy on the same seeds too, and the fitness reads both.
  - `es_energy_at_held_reach(price, slack)` scores -(Wh/km) - price x max(0, points of reach
    lost against the start - slack). It needs no model of where the energy goes.
  - The run: starts from the P8b gate's dynamic-trained policy (lr 5e-5, 150 steps). 30
    iterations x 12 antithetic pairs, sigma 0.02, Adam at 0.005, 4 fresh city seeds an
    iteration; validated every 5 on 16 seeds (200..215). Price 0.1 Wh/km a point, past 1 point.
  - Results on the gate's 20 held-out seeds:

    | Searched | Best at | Reach | Wh/km | Δ reach (points) | Δ Wh/km | Tire slip (Wh/km) |
    |---|--:|--:|--:|--:|--:|--:|
    | The start | — | 51.1% | 3.95 | — | — | 2.10 |
    | Every weight | 25 | 52.7% | 3.82 | +1.6 [+0.1, +3.1] | -0.13 [-0.51, +0.21] | 1.99 |
    | The basin alone (tail 3) | 30 | 51.4% | 4.02 | +0.2 [-1.6, +1.9] | +0.07 [-0.33, +0.52] | 2.15 |

  - Over every weight, the fine-tune is the first policy to move both numbers the right way. Its
    reach gain is outside the CI, which ES on reach itself never found. Its energy saving (-3.3%,
    from tire slip 2.10 -> 1.99) is not.
  - The basin alone finds nothing.
  - Validation is noisy against the gains: the centre's validation Wh/km wanders 3.92-4.33 over
    the run, about as much as the saving it is after.
  - So the gate is still not met on energy, but this is the closest result, and the only one with
    no reach given up.
  - Next: more validation seeds (32, as P8b found) and more iterations; and fewer contacts first
    (layer 1 of the plan below), since the energy left is tire slip in contact.
- **Next: collisions, wheel spin and yielding** (Joe, 2026-10-24: "the training model needs
  collisions and wheel spin"; the vehicles should drive around each other, and get out of the
  way of an incoming vehicle's path):
  1. Yielding in deployment: `sim_world::set_yield`, intents through an `intent_channel` hook
     (perfect comms by default; the DBG case over its radios), a `yield_resolver` hook,
     priorities. In progress (nav/yield.h).
  2. Contact and wheel spin in the training model: a wheel-speed state per driven axle with
     longitudinal slip, and penalty contact with friction against walls and between agents, in
     shared multi-agent training scenes.
  3. Learned awareness: neighbour and intent features in the policy, trained against contact and
     blocking losses, on the same intents.
- Not yet in the torch twin. Like any change to the loss, it must reach `sdf_nav`'s
  `train_bicycle` before the two are compared.

## Training on Jolt: `rollout_kind::jolt`

The other rollouts train through a model of the vehicle. `rollout_kind::jolt` trains through the
vehicle simulation itself: Jolt moves the vehicles (with walls, contacts, the driver model, the
drivetrain and the tires), and the gradient comes from the four-wheel port-Hamiltonian model
(`dyn4_plant`, above) evaluated at the states Jolt reached:

```
x[t+1] = f(x[t], u[t]) + xi[t]      xi[t]: what Jolt did beyond the model, held fixed
```

The forward is Jolt's to the bit. The backward is the model's Jacobian along Jolt's trajectory
(`dyn4_bike_step_bwd` at Jolt's state, step by step), so the gradient is the model's estimate of
Jolt's. The model's books are calibrated to Jolt's own energy ledger first (`calibrate_dyn4`), so
it moves energy into motion as Jolt does. Jolt is on the forward path and never differentiated.

```cpp
#include <cvc/nav/coef_train.h>
#include <cvc/physics/jolt_rollout.h>

const auto scene = cvc::nav::city_scene(96);
const auto humvee = cvc::physics::vehicle_desc::humvee();
cvc::nav::train_config cfg;
cfg.veh_L = 0.35f;        // its 3.30 m wheelbase at about 0.106 normalized units per metre
cfg.veh_a_max = 0.3f;     // 2.8 m/s^2
cfg.veh_a_lat_max = 0.5f; // 4.7 m/s^2
auto jolt = std::make_shared<cvc::physics::jolt_rollout>(humvee, cfg.veh_L);
cfg.rollout = cvc::nav::rollout_kind::jolt;
cfg.plant = jolt;
cfg.dyn4 = cvc::physics::nav_plant::dyn4_params_at(humvee, cfg.veh_L);

// Calibrate the model to Jolt: drive 16 Humvees for 200 steps under the untrained policy, fit.
const auto ticks = cvc::nav::record_plant_ticks(scene, cfg, *jolt, 16, 200, /*seed=*/1);
const auto cal = cvc::nav::calibrate_dyn4(cfg.dyn4, cvc::nav::bike_veh_of(scene, cfg),
                                          cfg.ground_mu, ticks);
cfg.dyn4 = cvc::nav::calibrated(cfg.dyn4, cal);
cfg.dyn4_price = cal.price; // what w_energy's gradient prices the port with

cvc::nav::coef_trainer tr(cfg);
tr.train(scene); // each batch: a fresh Jolt world, one copy of the scene per agent
```

**The seam** (`cvc/nav/rollout_plant.h`). nav does not depend on physics, so the trainer talks to
a `rollout_plant`: `reset` a batch, `step` every agent's command, read each agent's `state`
(the model's `dyn4_state`) and the step's energy `lines`, and `save` / `restore` the whole run.
`cvc::physics::jolt_rollout` is the Jolt one. `cvc::nav::dyn4_rollout_plant` is the model itself
(xi = 0), which checks the trainer's plumbing against finite differences exactly.

**The Jolt plant** (`cvc/physics/jolt_rollout.h`):

- Each `reset()` builds a world: flat ground, the scene's obstacles as static boxes (its raster's
  runs of cells merged into rectangles), and a `nav_plant` driving one vehicle per agent through
  the driver model. Each agent drives its own copy of the scene, laid out on a grid, so a batch is
  n independent runs that Jolt steps as separate islands.
- The vehicles start at the height they rest at and settle for 5 ticks. A start where the body
  would stand on a wall is turned, 15 degrees at a time, to the nearest heading at which it fits.
  `train_config::start_clearance` keeps starts half a wheelbase from obstacles by default.
- `state()` reads the vehicle back as the model's state: the rear axle and heading, the centre of
  mass's velocity and yaw rate, heave, roll and pitch from rest and their rates, the steering
  angle, and the model's own drive actuator run on the commands (Jolt has no such state).
- `lines()` maps the step's ledger (`nav_plant::ledger_step`) onto the model's books: the port
  (supplied + idle + drivetrain_split - drivetrain - brake), tire, drag, rolling, damper,
  stored. `drawn` is what the source paid, and `contact` marks a step that touched a wall or
  another vehicle.
- `save()` / `restore()` replay a batch bit for bit (`nav_plant::save`, which includes
  `world::save`). The finite-difference checks rely on it.

**The window** (`coef_trainer::loss_and_grad`). All agents step together, since one world holds
them. The loss is the same as the other rollouts' (goal distance, collision margin on the SDF,
energy), on Jolt's positions. The window starts where the plant is, so `loss_and_grad` is not
pure on this rollout: save the plant before a window and restore it to repeat one.

**Energy.** With `w_energy`, the term's value is what Jolt's source drew each step. Its gradient
goes through the calibrated port: `dyn4_step_energy` = hdt (price.drive softplus(port) +
price.idle), with `port` the model's y^T u at the step's end.

**The calibration** (`cvc/nav/dyn4_ledger.h`), per round:

1. **Drag, rolling resistance and the dampers**: the ratio of Jolt's line to the model's, which
   is linear in each.
2. **The drive and the tires**, together, by Gauss-Newton on the one-tick twist (vx, vy and the
   yaw rate times the wheelbase), from Jolt's state under the tick's command. The drive is
   `dyn4_params::drive_gain`, `brake_gain`, `resist_comp` (a driver that trims to the command
   makes up the resistances) and its lag `tau_drive`; the tires are B on both axles.

Then, once:

3. **The books' tire line** (NNLS): the model's lateral slip loss and a longitudinal-slip term,
   since the model has no wheel spin.
4. **The price** (NNLS): source energy per unit of positive port power, and idle power.

The new `dyn4_params` drive fields default to the command as it is, so a model that is not
calibrated steps bit for bit as before.

**Measured** (`physics_jolt_rollout_test`, Windows MSVC Release; the Humvee on the city, 16
agents, 200 steps each for the fit and for the held-out runs, other starts and goals):

| | fitted | held out, before | held out, after |
|---|---|---|---|
| drive | gain 1.00, brake 1.00, trim 0, lag 0.068 s (spec 0.1 s) | | |
| tires, drag, rolling, dampers | B x0.81, x1.00, x1.02, x1.32 | | |
| dissipation (tire + drag + rolling + dampers) | | -46.7% | -10.5% |
| drawn (fuel) | price 3.79 J per port J, idle 37 kW | (no price) | +3.5%, r2 0.53 |
| one-tick twist rms | | 0.0183 | 0.0181 |

The model's dynamics were already close to Jolt's (`nav_plant::kJoltTireStiffness` was fitted
to Jolt's one-tick residual). Most of what the calibration adds is the energy books and the
price.

**The gradient against Jolt** (`JoltRollout.GradientAgreesWithJoltFiniteDifferences`: 32 agents,
a 30-step window after 20 steps under way, central differences of the loss on Jolt with the plant
restored between the two sides):

| direction | model | Jolt | rel |
|---|---|---|---|
| alpha's output bias | -9.56e-3 | -1.05e-2 | 0.047 |
| beta's | +5.18e-3 | +4.68e-3 | 0.050 |
| gamma's | -4.35e-3 | -3.81e-3 | 0.065 |
| along the gradient | 2.47e-2 | 3.12e-2 | ratio 1.26 |

From rest a short window barely moves the vehicles. The loss then changes less under a small
step in the parameters than Jolt's own float arithmetic leaves in it (the copies sit hundreds of
metres from its origin), so the check starts with the vehicles under way.

**Training.** 25 outer steps on one batch (a 60-step horizon in windows of 10) lower its horizon
loss on Jolt from 1.2344 to 1.2321, a drop like the dynamic rollout's own test. A Jolt Humvee step
costs about 80-90 us with the ledger on: one world, separate islands, no worker threads. So the
default batch (192 agents x 28 steps) is about 0.5 s of Jolt per outer step.

**Measured: Jolt against the dynamic vehicle** (`NavPlantConvergence.JoltTrainedHumveeOnJoltReach`,
an experiment: `CVC_JOLT_TRAIN_EXPERIMENT=1`; Windows MSVC Release). The Humvee at demo3's metric
(0.05 units per metre, veh_L 0.165) with its own envelope, on the city: 96 agents, a 60-step
horizon in windows of 10, lr 5e-5, `w_coll` 10, 1000 steps, goals 0.5-2.0 units away. Checkpoints
every 50 steps are selected on Jolt reach over 24 validation seeds (200..223), and the selected
policy is scored on the 20 held-out seeds (100..119): 48 Jolt Humvees for 1000 ticks each, paired
bootstrap 95% CIs.

| arm (training seed) | held-out reach | vs the untrained seed (41.5%) | selected step | training |
|---|---|---|---|---|
| jolt (1) | 70.4% | +29.0 [+24.6, +33.0] | 350 | 16 min |
| jolt (2) | 70.8% | +29.4 [+25.0, +33.2] | 500 | 16 min |
| jolt (3) | 70.3% | +28.9 [+24.7, +32.7] | 550 | 16 min |
| dynamic (1) | 72.0% | +30.5 [+26.4, +34.4] | 350 | 5.4 min |
| dynamic (2) | 70.8% | +29.4 [+25.3, +32.9] | 350 | 5.5 min |

Jolt minus dynamic, seed by seed: -1.6 [-5.3, +2.3] (training seed 1), +0.0 [-3.6, +3.5]
(seed 2), -0.9 [-2.6, +0.8] pooled over the replicates, [-3.6, +1.7] with the replicates
resampled too. **At this budget, training through Jolt is no better on Jolt than training through
the single-track model, and takes three times as long.** With selection on Jolt reach, both reach
about 0.69 on validation. Past the peak the dynamic arms fall further: validation reach at step
1000 is 0.60 and 0.54 against Jolt's 0.60, 0.60 and 0.62. So without selection the Jolt rollout
may hold its policy better. That is two and three replicates, not a result.

The same setup at `w_coll` 3 (the default) gives 50.5% and 55.4% (Jolt, seeds 1 and 2) and 59.0%
(dynamic, seed 1). A 120-step horizon stays at the seed (41.9%), and lr 2e-4 lowers reach. The
collision weight, not the rollout, is what moved reach at this scale.

**Holding the peak: rollback** (`train_config::rollback_drop`). Every run above climbs from
about 0.40 to about 0.70 validation reach in about 100 steps and then falls back. In a screen with
checkpoints every 25 steps on 48 validation seeds (training seed 1), `w_coll` 20 reached 0.72 at
step 350 and was at 0.44 by step 1000; `w_coll` 30 fell to 0.40, and 192 agents (at `w_coll` 10)
to 0.46. Their held-out results (73.8%, 72.9%, 69.3%) rested on selection alone. With
`rollback_drop` 0.03, a checkpoint more than 0.03 under the best sends training back to the best
checkpoint and halves the learning rate. Checkpoints were every 25 steps on 32 validation seeds
(`JOLT_EXP_ROLLBACK=0.03 JOLT_EXP_EVERY=25 JOLT_EXP_VAL=32`). Training then holds the peak:

| arm (training seed) | held out | selected step | validation: selected / step 1000 | rollbacks |
|---|---|---|---|---|
| `w_coll` 10 (1) | 70.9% | 650 | 0.71 / 0.69 | 2 |
| `w_coll` 10 (2) | 73.2% | 575 | 0.69 / 0.68 | 1 |
| `w_coll` 20 (1) | 73.8% | 350 | 0.72 / 0.72 | 3 |
| `w_coll` 20 (2) | 72.5% | 575 | 0.71 / 0.69 | 2 |

The four runs pool to 72.6% held out, against 70.6% for the table above's `w_coll` 10 seeds 1
and 2: +2.0 [+0.3, +3.7], seed by seed and averaged over the training seeds. `w_coll` 20 alone is
+2.5 [+0.7, +4.3], and `w_coll` 10 alone is +1.5 [-0.4, +3.3]. Rollback does not raise the peak:
`w_coll` 20 seed 1 selects the same step-350 policy as without it. It keeps the end of training at
the peak, so the last checkpoint is within 0.03 of the best.

Rollback is armed only once the best checkpoint is more than `rollback_drop` above the first one.
Before the climb, validation dips under the seed's level (0.40 to 0.36 by step 150 at `w_coll`
10). Rolling back there returns the run to the seed at a smaller learning rate, and both `w_coll`
10 runs of an unarmed sweep never made the climb (held out 42.8% and 40.5%).

**What the climb buys: a slow policy.** Reach counts a Humvee at its goal when the 60 s run ends.
`score_on_plant` now also scores:
- `reach_in_time`: the share that first came within reach_tol inside the straight line's distance
  at `time_budget_mps`, here 4 m/s;
- the speed en route and of the agents that arrived, the share stopped before arriving;
- of the arrived, the share still at the goal at the end, how far off they ended and their speed
  on arrival;
- building hits and seconds touching another vehicle.

On the 20 held-out seeds:

| policy | reach | in 4 m/s | speed arriving | stopped | arrival speed | held / ends off |
|---|---|---|---|---|---|---|
| untrained | 41.5% | 42.6% | 3.91 m/s | 54% | 4.7 m/s | 50% / 4.0 m |
| rollback, `w_coll` 20 (1) | 73.8% | 4.7% | 2.42 m/s | 43% | 1.6 m/s | 93% / 2.5 m |
| rollback, `w_coll` 20 (2) | 72.5% | 2.0% | 2.00 m/s | 39% | - | - |

The trained policy gets stuck less, drives slower, and arrives slowly enough that `sim_world`'s park
(braking at the controller's `a_max`, 2 m/s² for the Humvee) stops it inside the 3 m tolerance. A
selection on reach within 4 m/s (`JOLT_EXP_SELECT_MPS=1`) shows the climb is the slowing: in the
same steps where reach climbs from 0.40 to 0.72, reach in time falls from 0.43 to 0.00 (step 375).

**Why training slows it** (`NavPlantConvergence.WhyTrainingSlowsTheJoltHumvee`, `JOLT_WHY=1`): the
horizon loss split into its goal and collision terms, the 4 m/s shortfall beside them, on eight of
the experiment's batches. On the untrained start the collision term is 17.4 a batch against the
goal's 1.3, its gradient 22 times the goal's; the loss's gradient is the collision term's (cosine
+0.999), whose sign it takes on 97% of the parameters where the two disagree, and a step along it
on Jolt lowers the collisions and adds to the shortfall. At the rollback policy the two terms point
against each other (cosine -0.968) and a step down the loss takes the Humvees from 2.21 to 1.71
m/s. Two things make it so:
- The penalty is one disc of the scene's `rr` on the rear axle with the scene's `d_hat` as
  `d_safe`: at this metric a 3 m disc and a 7 m margin, so a Humvee paid within ~10 m of any wall.
- The goal term is the distance at each window's end over the world's half-extent, and every
  batch drives 60 steps (3.6 s) from rest toward goals 25-100 m away: training never sees a
  vehicle cruise or arrive, and being slow costs it almost nothing.

**Changes** (`train_config`; each off by default, the loss and gradient then as before):
- `coll_offsets` / `coll_rr`: the penalty on discs along the heading from the rear axle;
  `JOLT_EXP_BODY_MARGIN_M` uses nav's footprint (four discs of 1.3 half-widths, tail to nose) with
  that margin as `d_safe`. At 0.55 m the diagnostic's collision term is 0 on the batches, and the
  loss's gradient follows the goal's (cosine with the shortfall +0.986).
- `w_progress` / `progress_speed` / `progress_tol`: each step pays its shortfall from
  `progress_speed`'s progress toward the goal as a fraction of a step's worth, until within
  `progress_tol`. (A sum of the steps' progress would telescope to the window-end distance.)
- `episode_steps` / `episode_tol`: a batch drives on across outer steps until every agent is
  within `episode_tol` of its goal or the limit, instead of a fresh batch from rest each step.

**Measured** (training seed 1, `w_coll` 20, rollback 0.03, 1000 steps, against the rollback run;
selection "in time" is on reach within 4 m/s; progress at 4 m/s):

| arm | penalty | episodes | `w_progress` | selected on | climbs? | held out reach / in 4 m/s | arrival speed, held |
|---|---|---|---|---|---|---|---|
| A | 3 m + 7 m | 3.6 s | 0 | in time | 0.43 -> 0.00 | (step 0) | - |
| B | 3 m + 7 m | 3.6 s | 0.3 | in time | 0.43 -> 0.20 | (step 0) | - |
| C | 3 m + 7 m | 3.6 s | 1 | in time | 0.43 -> 0.41 | (step 0) | - |
| D | 3 m + 7 m | 3.6 s | 1 | reach | 0.40 -> 0.23 | (step 0) | - |
| L | footprint 0.55 m | 3.6 s | 0 | reach | 0.40 -> 0.13 | (step 0) | - |
| I | footprint 0.55 m | 60 s | 0 | reach | 0.40 -> 0.20 | (step 0) | - |
| K | footprint 0.55 m | 60 s | 0 | in time | 0.43 -> 0.46 | 24.5% / 45.1% (+2.5 [+1.1, +3.9]) | 6.1 m/s, 30% |
| J | footprint 0.55 m | 60 s | 1 | in time | 0.43 -> 0.47 | 15.1% / 47.9% (+5.3 [+3.7, +6.9]) | 7.0 m/s, 19% |

With the old penalty no arm improves on timely arrival. With the footprint and 60 s episodes,
training raises it for the first time, but the policies arrive at 6-7 m/s and the park's 2 m/s²
cannot stop them inside the tolerance: they end 7.5-10 m off and reach falls.

**The park, and what reach measured.** `sim_world` parked an arrived vehicle by braking at the
controller's `a_max`. It now brakes at `plant_limits::a_brake` (`nav_plant`'s `brake_margin` x
`max_decel`, 6 m/s² on the Humvee). The same policies, re-scored:

| policy | reach, old park | reach, park on the brakes | held | in 4 m/s |
|---|---|---|---|---|
| untrained | 41.5% | 77.2% | 95% | 42.6% |
| rollback, `w_coll` 20 (1) | 73.8% | 73.1% (-4.1 [-7.1, -1.1]) | 92% | 4.7% |
| K | 24.5% | 62.8% | 78% | 45.2% |
| J | 15.1% | 49.2% | 62% | 47.8% |

The untrained policy reached its goals and could not stop in them; the rollback policy's +32
points were it learning to creep in slowly enough for the park. With the park fixed, the untrained
policy is the best on reach and in time.

**Every fix, and the controller's barrier.** `progress_decel` caps the progress target at a step of
v_stop = sqrt(2 decel (d - tol)) and charges speed over v_stop. `JOLT_EXP_DHAT_M` sets the
controller's barrier range (the scene's `d_hat`) for training and scoring. Arms with the footprint
penalty, 60 s episodes, `w_progress` 1 at 4 m/s with a 1.5 m/s² stopping profile, and the park on
the brakes (each scored against the untrained policy at its own `d_hat`):

| arm | `d_hat` | selected on | validation over training | held out reach / in 4 m/s | untrained at that `d_hat` |
|---|---|---|---|---|---|
| M | 7 m | in time | 0.430 -> 0.397 | 77.1% / 42.6% (step 0) | 77.2% / 42.6%, 1.23 hits |
| N | 2 m | in time | 0.428 -> 0.394 | 74.7% / 42.4% (step 0) | 74.3% / 42.7%, 1.59 hits |
| O | 1 m | in time | 0.425 -> 0.391 | 74.4% / 42.3% (step 0) | 73.9% / 42.5%, 1.44 hits |
| P | 2 m | reach | 0.71, flat | 74.0% (-0.3 [-1.2, +0.6]) / 39.8% (step 475) | |

No arm improves on the untrained policy: timely arrival drifts down over training and reach stays
flat. A shorter barrier alone costs the untrained policy about 3 points of reach and adds building
hits. What training gained before answered the park and the 7 m clearance; with both fixed, this
loss's gradient (the model's, along Jolt's trajectories) does not point at the 60 s outcome.

**The material trainer** (`material_integrator::jolt`, `material_train.h`). The material loss
can be taken through Jolt too: `integrate_plant_material` (`material.h`) runs
`integrate_dynamic_material`'s controller with its commands driving the plant. The VJP replays
the material controller's reverse and the four-wheel model's along the plant's tape.

```cpp
cvc::nav::train_config tc;           // the controller's limits, for the calibration
tc.veh_L = 0.35f;
tc.veh_a_max = 0.3f;
tc.veh_a_lat_max = 0.5f;
cvc::physics::use_jolt_rollout(tc, cvc::nav::city_scene(96), humvee); // plant, dyn4, price

cvc::nav::material_loss_config cfg;
cfg.integrator = cvc::nav::material_integrator::jolt;
cfg.bicycle.L = tc.veh_L;            // the controller, as on the bicycle
cfg.bicycle.a_max = tc.veh_a_max;
cfg.bicycle.a_lat_max = tc.veh_a_lat_max;
cfg.plant = tc.plant;
cfg.dyn4 = tc.dyn4;
cvc::nav::material_loss_and_grad(model, batch, cfg, grads);
```

- **The batch's world.** Each call resets Jolt to the batch:
  - each agent's own discs as 16-sided prisms and, with `hard_walls`, its patch's hard cells
    (phi 0, one cell per unit) as boxes;
  - every agent launched at its start speed (`rollout_batch::speed`: the chassis set moving, the
    wheels spinning up in the first step, about 5-8% of the speed);
  - room of `vmax dt max(H)` around each agent's obstacles.

  So the loss is a function of the weights and the batch, and finite differences of it are
  well defined.
- **Limits.** The batch's agents share one `dt`. An agent past its `H` is frozen, as the other
  rollouts freeze it. `L_multi`'s many short rollouts run on the kinematic bicycle. There is no
  external force on this rollout yet.

`use_jolt_rollout(cfg, scene, desc, agents, steps)` (`jolt_rollout.h`) is the one-call setup the
coef trainer's example above spells out: the plant, the calibrated model and its price.

Measured (`physics_jolt_rollout_test`, the Humvee at 0.106 units per metre; 24 agents of the
material fixture, under way at 2.8 m/s, 40 steps of 0.06 s, every fourth with a block of hard
cells):

| | model | Jolt | rel |
|---|---|---|---|
| along the gradient | 3.07 | 2.57 | 0.089 |
| `gamma_head.2.weight` | 1.239 | 1.245 | 0.002 |
| `gamma_head.0.weight` | 1.150 | 1.148 | 0.001 |
| `goal_enc.0.weight` | 0.947 | 0.980 | 0.017 |

20 Adam steps at 1e-3 on that batch lower its loss on Jolt from 23.97 to 21.65. On the model as
its own plant, the full chain's gradcheck (`NavMaterialTrain.FullChainGradcheckOnAPlant`) matches
the dynamic vehicle's: dir_rel 7.1e-4, worst 5.5e-3 over 64 weights.

**From Python** (pycvc):

- `nav_train_coef_mlp_jolt` trains the coefficient policy on Jolt (`use_jolt_rollout`, then
  `coef_trainer::train`), writes the `.cvcnav` and returns the calibration as a dict
  (`drive_gain`, `brake_gain`, `resist_comp`, `tau_drive`; the `tire`, `drag`, `rolling` and
  `damper` factors; `price_drive`, `price_idle`; and on the fitted ticks `dissipated_error`,
  `drawn_error`, `twist_rms` and `ticks`). Its arguments are positional, in this order: the
  scene (`occupancy_scene`'s), `train_config`'s, then the vehicle and the calibration.

  ```python
  import numpy as np
  import pycvc

  occ = np.zeros((96, 96), np.uint8)  # 1 m cells, row 0 at min y; 1 = obstacle
  for r0 in (20, 56):
      for c0 in (20, 56):
          occ[r0 : r0 + 20, c0 : c0 + 20] = 1  # four 20 m blocks, 16 m streets
  cal = pycvc.nav_train_coef_mlp_jolt(
      occ, -48.0, -48.0, 48.0, 48.0,  # the grid's bounds (m)
      0.106,                          # scale: normalized units per metre
      0.15, 0.35, 0.06, 0.9,          # rr, d_hat, dt, vmax (normalized)
      300, 28, 192, 7, 64,            # steps, horizon, n, window, hidden
      5e-5, 3.0, 0.0, 5.0, 1,         # lr, w_coll, w_energy, grad_clip, seed
      "humvee", 0.35, 0.3, 0.5,       # vehicle, veh_L (3.30 m), veh_a_max, veh_a_lat_max
      16, 200,                        # calib_agents, calib_steps
      "coef_jolt.cvcnav",
  )
  ```

  `vehicle` is "humvee" or "roboracer". `veh_L` should be the vehicle's wheelbase at `scale`,
  and `veh_a_max` and `veh_a_lat_max` its limits in normalized units: the Humvee's 2.8 m/s^2
  and 4.7 m/s^2 here. Each agent drives its own copy of the scene, the copies' obstacles as
  static boxes in one world, so keep `n` and the grid modest. CPU only; the GIL is released.
  GRL-SNAM wraps it with keywords and those defaults from a `vehicle_desc`
  (`grl_snam.nav_native.train_coef_mlp_jolt`) and as `grl-snam coef-train --backend native
  --rollout jolt` (its `docs/PLANTS.md`).
- `nav_material_trainer_set_jolt(handle, 1, vehicle, L, dt, ...)` turns a material trainer's
  loss onto Jolt, calibrating first, and returns the calibration.
  `nav_material_trainer_integrator` then reads "jolt".

Both are new symbols, so a caller can tell whether its pycvc has them (`hasattr`).
`test_pycvc_nav_train.py`'s `test_jolt_integrator` checks the material trainer's: the loss changes
from the point mass's, repeats, and descends over 10 steps.

**Tests:** `physics_jolt_rollout_test`. The model-plant checks are in `nav_coef_train_test`:
`JoltRolloutOnTheModelMatchesFiniteDifference` (dir_rel 1.3e-2, and 3.0e-5 with the energy term)
and `CalibrationRecoversAPerturbedModel` (a model with known changes is recovered to three digits,
and its held-out books close within 0.05%).

## Scene source

A `training_scene` is a static occupancy world + the vehicle/integration meta +
reachable start/goal sampling (from the largest 8-connected free component, so a
goal is always reachable from its start). Two factories:

- **`city_scene(int grid = 96)`** — the Python `STORIES["city"]` training scene,
  ported: `city_blocks(96, rows=3, cols=3, gap=9, margin=14)` rects scaled by
  `grid/96` and rasterized, with the city meta (bounds ±100, scale 0.05, rr 0.15,
  d_hat 0.35, dt 0.06, vmax 0.9). This is the *same* scene `coef_train.py` trains on.
- **`occupancy_scene(occ, rows, cols, min_x, min_y, max_x, max_y, scale, rr, d_hat,
  dt, vmax)`** — any caller-provided occupancy (0 = free). Use this to train
  **directly on the map you deploy into** — e.g. a rasterized terrain / `lsystem_forest`
  scene — rather than the Python city.

```cpp
std::vector<std::uint8_t> occ = rasterize_my_terrain(rows, cols);
training_scene scene = occupancy_scene(occ.data(), rows, cols,
                                       -400, -400, 400, 400, /*scale=*/0.02f);
```

- **`grid_scene(world_grid, scale, rr, d_hat, dt, vmax)`** — a world as the navigator sees it
  (`cvc/nav/world_grid.h`: `make_grid` of a generated world, a data bundle's city, a flat square)
  at its real size: the grid's occupancy, its edge wall included, over its extent in metres, at
  `scale` normalized units per metre. Nothing is rescaled to fit the policy.

**The frame.** A scene's normalized point is `((x - cx) * scale, (y - cy) * scale)` with
`cx = cy = 0`: both factories put the frame's origin at the world's. `configure()` (world_grid.h)
centres a `sim_world` on its grid instead, so for a grid off the origin the two frames differ by
the grid's centre times `scale`. Training does not see it: the SDF, the starts and goals and a
plant's batch all go through the scene's `cx` and `cy`, and the policy's features (the SDF at the
agent, the goal's distance and direction) do not change under a translation, so a policy trained
in one frame drives the same in the other. What does not carry over is a normalized point:
`sample_starts_goals`' are in the scene's frame, and `cvc::physics::reach_on_plant` reads a scene
in it (its `sim_world` takes no centre and its ground box sits on the origin), which is why the
factories keep `cx = cy = 0` rather than `configure()`'s centre. Keep a world's coordinates near
its origin (a generated world's are) so the floats stay fine.

## Training on many worlds

One scene teaches a policy one map. `train_config::worlds` (`train_worlds`) gives the trainer a
list of worlds by their ids ([WORLD_IDENTITY.md](roadmap/WORLD_IDENTITY.md), section 8), held out
by world, never by episode, and `coef_trainer::train(app)` trains on them:

```cpp
#include <cvc/nav/coef_train.h>
#include <cvc/world/world_family.h>
using namespace cvc::nav;
namespace w = cvc::world;

cvc::app app;
train_config cfg;
cfg.steps = 400;
cfg.history_path = "run/history.jsonl";
cfg.worlds.family = std::make_shared<w::world_family>(w::world_family::from_json(family_text));
cfg.worlds.split = std::make_shared<w::world_split>(w::world_split_from_json(split_text));
cfg.worlds.role = "train";        // the split's train role; "validation" is held out
cfg.worlds.select_heldout = true; // end on the checkpoint with the least held-out loss
coef_trainer tr(cfg);
tr.train(app);                    // tr.batch_worlds(): each batch's world id; tr.heldout()
```

- **The list.** World ids (`worlds.ids`: 64 hex digits, or a prefix of at least 8), each resolved
  through the app's world registry (`cvc::world::resolve_world`; add specs to
  `world_registry_of(app)` or load a JSON-lines registry); or a split and one of its roles
  (`worlds.split`, `worlds.role`), with the split's family (`worlds.family`) when the role lists
  index ranges. A role of 100000 members is not expanded: the k-th world is found from its range.
  A world the registry does not know, a sealed or unknown role, a family that is not the split's
  and held-out worlds that are also trained on all throw `std::invalid_argument` naming them,
  before any training.
- **The draw.** Each fresh batch draws its world by the run's seed: batch b takes the list's
  `world_draw(seed, b, size)`-th world, a permutation of the list for each pass over it (a
  cycle-walking Feistel network over splitmix64, integer work only), so every world is drawn once
  a pass, the same order on every platform, for any size with no memory. With `episode_steps`
  (Jolt), a batch keeps its world until its episode ends.
- **The scenes.** A world's scene is built once and kept by its id (`world_scene_cache`,
  `coef_train_worlds.h`): `generate_world(app, spec)` (its inputs checked by their SHA-256), its
  geometry's grid (`make_grid` at `worlds.scene.cell_m`, `half_m`, `inflate`) and `grid_scene`.
  The frame and vehicle are in metres: `scale` 0.05 (one unit is 20 m) and nav_scrub's Humvee
  (`rr_m` 1.2, `d_hat_m` 3, `vmax_mps` 8, `dt` 0.05 s) by default, so a world is trained on with
  the vehicle the scrubber deploys there. A scene holds about rows x cols x 17 bytes (4.3 MB for a
  1 km world at 2 m); `worlds.keep` > 0 keeps only that many, the most recently used, and
  `worlds.cache` shares one cache between trainers on one app.
- **The held-out evaluation.** At each checkpoint (step 0, every `checkpoint_every` steps, the
  last), the training loss, with no gradient, of `heldout_agents` agents drawn with `heldout_seed`
  on each held-out world over the horizon. The worlds are `heldout_ids`, or the first
  `heldout_count` (4; 0 = all) of the split's `heldout_role`, which defaults to `validation` when
  the split lists that role. It runs without a history too (`tr.heldout()`). `select_heldout`
  selects on it (minus the mean held-out loss as the fitness) when `train()` is given no fitness;
  a fitness given wins, and the held-out loss is recorded beside it. Not on `rollout_kind::jolt`,
  whose plant holds the batch being trained: score Jolt with a fitness.
- **The probe** (the history's head numbers) is drawn on the first batch's world.
- **CPU only.** `train_coef_mlp_cuda` takes one scene.

**What the history says** (`cvc.nav.coef_train_history/v1`; a run on one scene writes none of these
fields, so its history is as before):

| record | field | what |
|---|---|---|
| header | `family`, `split`, `role` | the split's family id, the split's id (the SHA-256 of its canonical bytes) and the role trained on; `null` for a list of ids |
| header | `worlds` | the world ids the run's batches draw, in the order first drawn |
| header | `heldout_role`, `heldout_worlds` | the held-out role (`null` for `heldout_ids`) and the worlds evaluated |
| header | `select_heldout`, `world_scene` | whether it selects on the held-out loss; the scene options (`cell_m`, `half_m`, `inflate`, `scale`, `rr_m`, `d_hat_m`, `vmax_mps`, `dt`) |
| step | `world` | the id of the world the step's batch drove |
| checkpoint | `split` | the training split's id (`null` for a list of ids); a checkpoint's `.cvcnav` names it too |
| checkpoint | `heldout` | `{"role", "loss", "worlds": [{"id", "loss"}, ...]}`: the held-out pass, the mean and each world's |
| end | `worlds` | the world ids trained on, in the order first drawn |

The scrubber (`cvc nav scrub`, [NAV_LAB.md](NAV_LAB.md)) charts every numeric field as a series, so
`checkpoint.heldout.loss` is one of its curves with nothing more to do.

**From Python.** `nav_train_coef_mlp` and `nav_train_coef_mlp_jolt` take keyword arguments after
their positional ones (both still work positionally as before):

| keyword | default | what |
|---|---|---|
| `history_path`, `checkpoint_every`, `checkpoint_prefix` | "", 0, "" | `train_config`'s |
| `fitness` | None | which checkpoint training ends on: None (the last), `"heldout"` (the least held-out loss; a world list), or a callable `f(step, path) -> float`, higher better, `path` the checkpoint's `.cvcnav` |
| `worlds` | None | a list of world ids |
| `split`, `family`, `role` | "", "", "train" | a split's and its family's JSON text, and the role trained on |
| `heldout_role`, `heldout_count` | "", 4 | `nav_train_coef_mlp` only |
| `cell_m`, `half_m` | 2.0, 0.0 | the worlds' grid |
| `registry` | "" | a JSON-lines file of specs loaded into the app's world registry first |
| `app` | None | the app whose registry resolves the ids (a new one when None) |

With `worlds` or `split`, `occ` and the extent are not read (pass `None` and zeros), and `scale`,
`rr`, `d_hat`, `dt` and `vmax` are the worlds' frame and vehicle, normalized as for an occupancy
scene. The GPU path takes none of these: with any of them, `nav_train_coef_mlp` trains on the CPU
(it returns 0.0). `nav_train_coef_mlp_jolt` calibrates on the list's first world.

```python
import pycvc
family = open("family.json").read()
split = open("split.json").read()
pycvc.nav_train_coef_mlp(
    None, 0.0, 0.0, 0.0, 0.0, 0.05, 0.06, 0.15, 0.05, 0.4,  # no occ; frame and vehicle
    400, 28, 192, 7, 64, 5e-5, 3.0, 5.0, 1, 0, 0, "coef.cvcnav",
    history_path="run/history.jsonl", checkpoint_every=25, fitness="heldout",
    split=split, family=family, role="train")
```

`cvc-cli` has no coef-training command (`cvc nav` scrubs a training run's checkpoints; it does not
train), so there is no `--worlds` flag there: train from C++ or pycvc.

**Tests:** `nav_coef_train_worlds_test` (the draw is a permutation each pass; a grid scene keeps
its world's size and frame; two worlds of a small family train and the history names both; the
same seed draws the same worlds in the same order and builds each scene once; a held-out pass on
the validation role, selected on; a missing world fails by name; a list is checked before
training) and `test_pycvc_nav_train_worlds.py`.

## CPU vs CUDA (device-resident)

| entry point | where | notes |
|---|---|---|
| `coef_trainer::train(scene)` | CPU | threaded per agent; Adam + truncated BPTT on the host |
| `train_coef_mlp_cuda(scene, cfg)` | GPU | **fully device-resident** — see below |
| `loss_and_grad_cuda(...)` | GPU | per-call loss+grad (used by the CUDA-vs-CPU parity test) |

`train_coef_mlp_cuda` keeps the **field, params, Adam moments and all per-window
scratch resident on the GPU across the entire run**. Per outer step only the fresh
agent batch `(o, goal)` is uploaded; each truncated-BPTT window runs the
forward/backward kernel, then an in-place device Adam driven by a single-float D2H
of the grad-clip norm — the gradient itself never leaves the device. Only the final
trained params come back to bake the `coef_mlp`. Gate it with `train_cuda_available()`
(true iff built with CUDA *and* a device is present).

Both paths run the *same* differentiable primitives (`detail/diff_rollout.h`), so
the CUDA loss+gradient reproduce the CPU trainer's to ~1e-7 (validated).

## Exporting weights

The trained policy round-trips through the versioned `.cvcnav` format the whole
stack reads:

```cpp
coef_mlp policy = tr.to_coef_mlp();            // from_layers() under the hood
policy.save("coef_mlp.cvcnav");                // byte-identical to coef_export.write_coef_mlp
coef_mlp reloaded = coef_mlp::load("coef_mlp.cvcnav");
```

Drop it in the canonical install location `$PREFIX/share/cvc/nav/coef_mlp.cvcnav`
(or point `CVC_NAV_WEIGHTS` at it) and `sim_world` / `sim_world_cuda` pick it up via
`coef_mlp::default_weights_path()`.

## Hyperparameters

`train_config` (defaults mirror `coef_train.py` where sensible):

| field | default | meaning |
|---|---|---|
| `steps` | 400 | outer optimization steps (a fresh agent batch each) |
| `horizon` | 28 | rollout steps per outer step |
| `n` | 192 | agents per batch |
| `window` | 7 | truncated-BPTT window (detach + Adam step every `window`) |
| `hidden` | 64 | CoefMLP hidden width (≤ 64) |
| `lr` | 2e-4 | Adam step — the *refinement* rate. `1e-3` (coef_train.py's never-run default) collapses navigation; bicycle needs ~`1e-5` |
| `w_coll` | 3.0 | the safety-for-reach dial — see [the loss](#the-loss-and-why-both-terms-are-normalized) |
| `d_safe` | 0.0 | clearance below which the penalty engages; 0 = use the scene's `d_hat` |
| `grad_clip` | 5.0 | global-norm gradient clip |
| `checkpoint_every` | 0 | with a fitness passed to `train()`: score every this many steps (0 = 25) and end on the best |
| `rollback_drop` | 0.0 | with a fitness: a checkpoint this far under the best returns to the best, armed once the best is this far over the first; 0 = off. See [Holding the peak](#training-on-jolt-rollout_kindjolt) |
| `history_path` | "" | a JSON-lines learning history: per step the loss and the pre-clip gradient norm, per checkpoint the fitness and each head's probe mean, spread and `||dtheta||/||theta||` (CPU trainer); "" = off |
| `checkpoint_prefix` | "" | save each checkpoint's policy as `<prefix>.stepNNNNNN.cvcnav`; "" = off |
| `probe_agents`, `probe_seed` | 256, 0x5eed | the history's probe batch (the head numbers; selects nothing) |
| `rollback_lr_scale` | 0.5 | the learning rate's factor after each rollback |
| `w_progress` | 0.0 | `rollout == jolt`: each step's shortfall from `progress_speed`'s progress toward the goal, as a fraction of a step's worth, until within `progress_tol`; 0 = off. See [What the climb buys](#training-on-jolt-rollout_kindjolt) |
| `progress_speed`, `progress_tol` | 0.0, 0.0 | the term's speed (normalized units / s) and the distance from the goal it stops at |
| `progress_decel` | 0.0 | with `w_progress`: a stopping profile, v_stop = sqrt(2 decel (d - tol)), capping the target and charging speed over it (normalized units / s²); 0 = off |
| `episode_steps` | 0 | `rollout == jolt`: a batch drives on across outer steps until every agent is within `episode_tol` of its goal or this many steps; 0 = a fresh batch from rest every outer step |
| `episode_tol` | 0.15 | the arrival distance that ends an episode early |
| `coll_offsets`, `coll_rr` | empty, 0.0 | `rollout == jolt`: the collision penalty on discs of radius `coll_rr` along the heading from the rear axle; empty = one disc of the scene's `rr` on the axle |
| `rollout` | `surrogate` | see [the switch](#the-rollout-switch-surrogate-vs-bicycle) |
| `worlds` | empty | many worlds by id, or a split and a role, for `train(app)`: see [Training on many worlds](#training-on-many-worlds) |

## How it works

Per truncated-BPTT window, the graph is: `coef_feats(o) → CoefMLP → rollout step →
sample(o') for the collision term`, chained through the state, with the loss

    |goal − o_final| / region_n  +  w_coll · Σ relu(d_safe − (phi − rr)) / d_safe

described below. The reverse pass is hand-written
adjoints (no autograd engine): the bilinear-sample **position VJP**, the MLP
backward (Linear/SiLU/softplus), the IPC-barrier derivative, and the rollout step's
own adjoint — surrogate or the full bicycle. Adam with global-norm clipping; the
window is detached every `window` steps to bound the graph.

The differentiable primitives are `__host__ __device__` in
`cvc/nav/detail/diff_rollout.h`, so the CPU trainer and the CUDA kernel compile the
**same** adjoint source — the device backward is correct by construction.

## The loss, and why both terms are normalized

Both terms are O(1) so `w_coll` expresses a **preference**, not a unit
conversion. That is load-bearing rather than cosmetic. The original form —
`|goal − o| + w_coll · Σ relu(rr − phi)` — could not train this at all:

* **Units.** Goal distance spans the world (~5.5 normalized); the penalty was a
  breach depth bounded by `rr` = 0.15. ~36× apart before anything else.
* **Sparsity.** A breach depth is nonzero only for an agent *already inside*
  geometry — **0.00%** of a batch of free-space starts. Averaging divided the
  term by another ~100×.

Together that put the collision term at **0.2–0.7% of the loss**, so the
optimiser minimised goal distance alone — and since slowing costs goal distance,
it was correctly learning *not to slow down*. Balancing it would have needed
`w_coll` ≈ 3,700 on ice and ≈ 55,000 on dry: when no constant works across
conditions, the *terms* are wrong, not the weight.

So the penalty is a **margin shortfall**, nonzero for anything merely *near*
geometry (21% of random starts against 0.00%), and goal distance is divided by
the world half-extent. Measured on the torch reference over three seeds,
`w_coll` 1–3 improves on the shipped policy in reach *and* penetration, 10 is
bimodal, and 30 cuts penetration ~94% for two thirds of the reach.

This must stay in step with `sdf_nav`'s `train_bicycle`. A native trainer
descending a different objective from the torch reference is the same class of
divergence the rollout parity gates exist to prevent — and one they cannot
catch, since they hand both paths the same params and compare *traces*, not
losses.

## Correctness: the gradcheck

Correctness is **torch-independent**: a central finite-difference gradcheck is the
ground truth. If the analytic gradient matches the numeric one, the backward is
correct — no reference to any autograd. `nav_coef_train_test` asserts:

- surrogate gradient-direction FD `dir_rel ≈ 2e-4`;
- bicycle gradient-direction FD `dir_rel ≈ 2e-2` (the branchy integrator is looser;
  a standalone per-op FD pins the bicycle step adjoint to p99 ≈ 1e-2);
- the CUDA loss+gradient match the CPU trainer to ~1e-7 for **both** rollouts;
- a trained policy drives the bicycle `sim_world` (surrogate improves reach; bicycle
  holds the basin);
- the baked policy round-trips through `.cvcnav`.

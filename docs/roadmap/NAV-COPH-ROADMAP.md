# Nav CoPH Roadmap: cooperative stagewise port-Hamiltonian learning on Ariadne and in `cvc::nav`

> **Goal:** the cooperative agents of CoPH-Stagewise
> ([SetasAditya/CoPH-Sense](https://github.com/SetasAditya/CoPH-Sense), `CoPH-Stagewise/`) run
> in mainline GRL-SNAM and appear on Ariadne in two forms: first in their own worlds, then driving
> the cars template's Ackermann cars. Afterwards they get a C++ twin in `cvc::nav` that makes the
> same fits, the same commit decisions and the same packets as the Python. The method then runs
> without torch in pycvc-gl, both on the desktop and in the browser, and over cvcdbg's radios.

**Status:** spec, 2026-11-09. Nothing is implemented. The decisions in
[§10](#10-decisions-settled) were settled on 2026-11-09: Joe took the recommended column for all
twelve ("Yes, take them all"), which is what the spec assumes. The spec was merged as
transfix/libcvc#1108. The reference's tests and both demos reproduce on this stack (§1). The
Python reference is CoPH-Sense at `c1f1ff3` (2026-11-07). The repository has five commits and is
still moving, so the vendoring step pins a commit (§3.1).

Related:
- [`NAV-BELIEF-MATERIAL-CONTROLLER-ROADMAP.md`](NAV-BELIEF-MATERIAL-CONTROLLER-ROADMAP.md): the
  twin pattern this spec follows. The Python is the reference, GRL-SNAM writes the goldens, and the
  C++ is pinned to them. Its `nav_visible_obstacles` builder is reused in §3.3.
- [`NAV-VEHICLE-PHYSICS-ROADMAP.md`](NAV-VEHICLE-PHYSICS-ROADMAP.md): the plants the cars drive.
- [`../CARS.md`](../CARS.md): the cars template, `controller(s, p)`, `cost()` and `coeffs`.
- Headers: `inc/cvc/nav/sim_world.h` (`override_command`), `inc/cvc/nav/route_follower.h`
  (another driver that steers through `override_command`), `inc/cvc/nav/plant_ledger.h` and
  `inc/cvc/nav/nav_stats.h`.
- Upstream docs: `docs/COOPERATIVE_STAGEWISE_PH_FORMULATION.md` and `docs/RESEARCH_STATUS.md`,
  plus `CoPH-Stagewise/CROSSING_DEMO.md` and `HAZARD_DEMO.md`.

## Why

CoPH-Stagewise learns a navigation energy online, one stage of the route at a time. It keeps the
last few stages and revises them as new evidence arrives. It commits a revision only when the
revision passes validation, and it books every energy jump a revision causes apart from the
physical work. Agents share what they learned as small packets: field anchors with gradients, a
covariance and provenance. A receiver fuses a packet into its own fit only under its own commit
gate.

The reference is a torch program. It drives a 2-D point in worlds of disks and slabs about 12 m
across. Our stack already has what it takes to show the method at vehicle scale:
- the cars template: N Ackermann cars, a Python controller called every tick, and Austin;
- `sim_world::override_command`;
- the plant energy ledgers;
- belief planes with fog;
- cvcdbg's radio network.

Five things are missing:

1. the method in a maintained, tested, released package (GRL-SNAM);
2. a bridge from a fully actuated point to a car: the force CoPH asks for has to become a steer
   and an acceleration;
3. a world bridge from occupancy and the material raster to CoPH's obstacles and risk readings;
4. a message layer in libcvc, with no dependency on cvcdbg;
5. an implementation without torch, for the browser and for cvcdbg.

## 1. The reference in one page

All values are SI, float64, unit mass.

| Piece | Python (`coph_stagewise/`) | Defaults |
|---|---|---|
| Plant | `model.flow`: `q' = v`, `v' = -d v + u`, an exact zero-order hold | `dt` 0.12 s |
| Energy balance | `model.balance`: work, heat, ΔKE, residual = ΔKE − work + heat | residual about 1e-15 per step |
| Risk field | `model.risk`: `r(q) = softplus(Φ(q) w) / 4`, with Φ a 4 × 4 grid of Gaussian RBFs over the stage, plus an optional compact Wendland residual | RBF width 0.8 m |
| Potential | `model.potential`: `½|q − g|² + π₀ r(q) + π₁ Σ_k softplus(6 (0.35 − c_k))² / 36`, where `c_k` is the distance to obstacle k minus its radius and the 0.12 m body; mode `progress` scales the shaping by a bounded α | `π` starts at (1, 2), box [0, 10]² |
| Command | `model.command`: `u = −∇V − 1.4 v`, scaled down to `|u| ≤ 3` | force limit 3 |
| Stages | `maze_learning.MazeLearner.advance` (the demos' learner): 3 × 4 m stages with 30 % overlap, stepping 2.1 m in x or 2.8 m in y along whichever axis the agent left by; the current stage plus the previous 2 are kept | `previous` 2 |
| Field fit | `learner._field_fit`: ridge toward a prior over the observations of the kept stages. Its continuity rows read `Stage.anchors`, which the demos' learner never sets, so they are empty in the demos | ridge 0.02 |
| Damping fit | `learner._fit_damping`: Newton steps on the plant loss, held within a trust region and bounds | 8 steps, ±0.15, [0.15, 1.5] |
| Policy update | `learner.replay` and `update`: replay from stored stage entries, a gradient proposal projected onto the box and the trust region, then halving | 8 replay steps, ±0.25, 8 halvings |
| Commit | `learner.update`: accept only if validation worsens by less than the slack, else roll back | slack 0.003; every 8 ticks |
| Sensing | point readings of the risk field and obstacles within range | radius 1.25 m |
| Packets | `cooperative.Packet`: pose, energy, version, goal, 4 anchors `(q, value, ∇)`, their joint covariance from an 8-member block bootstrap, sources and stage; its size is its compact JSON | ttl 2 s (300 s in the demos) |
| Receiver | `cooperative.assimilate` checks and stages a packet. The next `update` adds one Gauss–Newton step, whitened by the packet's covariance, to the ridge normal equations, under the receiver's own gate | cap 8 received |
| Channel | in-process; `delay_ticks`, no range model | delay 0 |

The two demos use one configuration profile:

```python
Config(controller_mode='routed', shaping_mode='progress', replay_objective='mission',
       replay_domain='retained', replay_horizon_mode='supported_boundary', replay_update_cap=1024)
CommunicationConfig(byte_budget=4000000, ttl=300.)
```

The C++ twin implements this profile and refuses the others (decision D7).

**What the reference establishes**, per its own documents:
- **Crossing.** In `crossing_demo`, sharing what an agent has seen saves the other agent's route.
  All 16 missions (2 seeds × 4 arms) reach their goals with no collisions. The reciprocal saving is
  27.1 m, against 28.0 m predicted in advance.
- **Hazard.** In `hazard_demo`, a shared graded field lets the receiver apply its own risk
  preference. The carrier's worst-case excess cost is 4.6 against 68.1 with no communication.
  Raw readings tie it at more bytes, and so does the arm with no receiver fitting.
- **Ledger.** The energy ledger closes.

**Reproduced on 2026-11-09**, on Windows, at `c1f1ff3`, with cvcpkg's Python 3.12.10, torch 2.8.0
(CPU), numpy 2.4.6, matplotlib 3.10.0, scipy 1.17.1 and Pillow 12.3.0:
- **Tests.** The test suite passes: 245 passed, 41 skipped, in 6.4 min. The skipped tests need
  result files the repository does not commit.
- **Crossing** (24 min, 8 workers). It matches `CROSSING_DEMO.md` to 0.1:
  - 16/16 goals and 0 collisions;
  - one-way saving 13.4 m and reciprocal saving 27.1 m, on both seeds;
  - finish times 132.7 / 134.4 s with communication off, and 92.0 / 92.5–93.0 s reciprocal.
- **Hazard** (12.4 min, 12 workers). It matches `HAZARD_DEMO.md`'s excess-cost table cell for
  cell to 0.1. All 64 goals are reached, and the worst-case excess is 68.1 (none), 4.6 (field, raw,
  no_learning), 12.3, 14.9, 25.3 and 25.3.

**Not established:**
- any benefit from replay;
- any benefit from receiver field fitting (the hazard tie above);
- any benefit from adaptive-rate sharing.

The demos and the docs built from this roadmap headline only the established results (§8).

## 2. Pipeline

```
 sense (risk readings, obstacles in range) ──► stage ledger: current + 2 previous stages
                                                   │ every 8 ticks
            received packets ──► assimilate ──► field fit (ridge + Gauss-Newton) ──► damping fit (Newton)
                                                   │
                                     replay ──► policy proposal ──► project, halve ──► validate
                                                   │ accept: commit, book the shaping jump
                                                   │ reject: roll back
 command  u = -∇V - 1.4 v, |u| <= 3 ──► allocate (car: steer, accel; booked residual) ──► plant
                                                   │
                                export packets ──► channel (ideal | cvcdbg radio) ──► peers
```

## 3. GRL-SNAM: `grl_snam.coph`, the demos and the goldens

### 3.1 Vendoring (T1)

- **What.** Copy the method's core and the two demos' scenarios from a pinned upstream commit into
  `grl_snam/coph/`, along with the tests that cover them. That is about 15 modules and 2.3k lines:
  `model`, `records`, `learner`, `cooperative`, `navigation`, `stage_prediction`,
  `replay_budget`, `route_field`, `world`, `scenarios`, `shapes`, the maze geometry, and the
  crossing and hazard demos. The demos' full static import closure is 65 modules and 10.4k lines,
  because their report sections pull in the reporting and campaign suites.
- **License.** CoPH-Sense is MIT, like GRL-SNAM. Each file keeps its copyright line.
  `grl_snam/coph/VENDORED.md` records the commit and every local change.
- **Untangling.** Two couplings get cut, and both changes are recorded upstream as suggestions:
  - `CooperativeLearner` subclasses `diagnostics.InstrumentedLearner`. Its hooks become an optional
    mixin, so the core does not carry the diagnostics suite.
  - `route_field` imports `terrain_warning` when it loads. That import becomes lazy.
- **Trimming.** Reporting, campaign and figure modules that the two demos import only for their
  report sections stay out. The CLI writes the demos' `results.json` without them.
- **Dependencies.** Torch, numpy and matplotlib, all of which GRL-SNAM already has.
  - Upstream's `pyproject.toml` also lists scipy and Pillow. scipy is imported only by
    `decision_sensitive` and `solver_diagnosis`, two diagnostics modules that stay out.
  - Pillow is used only for rendering (`staggered_demo`'s GIF), and GRL-SNAM already gets it
    through imageio.
  - cvcpkg carries all of these for Windows cp312.
- **CLI.** `grl-snam coph crossing|hazard --out DIR [--seeds N] [--steps N]`.
- **Gate.** At the pinned commit, the vendored demos reproduce upstream's per-arm results
  (`results/*/results.json`):
  - exactly, on the same OS and torch version;
  - otherwise, the same goal and collision counts, a reciprocal saving within 0.5 m and a
    worst-case excess within 0.5.

  The full demos take 24 and 12 minutes on a 22-core box (§1), which is too slow for every PR.
  The proposal is that the full gate runs nightly, while PR CI runs the ported tests plus a
  short-horizon smoke of each demo. This choice is not among D1–D12.

### 3.2 `grl-snam ariadne coph`: CoPH's worlds in 3-D (T3, demo 2a)

This demo runs the vendored crossing or hazard episode live, or replays one from a log, in the
Ariadne viewer. It uses the host that `ariadne cars` and `fleet` already use. Because the physics
is CoPH's own, the demo shows only what the reference establishes.

- **The world.** A flat world, scaled for display:
  - slabs as boxes, and the doors as gaps that appear once an agent senses them;
  - disks as cylinders;
  - the risk field draped as a heat map, toggled between the truth and the selected agent's
    current `r`;
  - each agent's three stage rectangles, coloured by age;
  - its sensor disc.
- **Agents.** Each is drawn as a RoboRacer mesh at the point's position, heading along its
  velocity. The mesh is for display only.
- **Packets.** Each packet is an arc from sender to receiver, drawn at delivery: green if the
  receiver's gate accepted the update that used it, red if not. The arc's width shows its bytes.
- **Panels**, per agent (`.ari` panels like `cars_panels.ari`):
  - the ledger: work, heat, ΔKE, shaping jumps, residual;
  - version;
  - `π₀`, `π₁`, `d`;
  - accepts and rejects with their reasons;
  - bytes sent and received.
- **Arms.** Communication off and CoPH run side by side (two panes), with the same seed.
- **Headless.** `--log run.npz`, in the cars template's log shape plus the ledger columns.
- **Gate.** The per-arm outcomes equal T1's. It is the same code, and the viewer only reads it.

### 3.3 CoPH drives the cars (T4, demo 2b)

`grl_snam/ariadne/coph_cars.py` is a cars-template controller. Each car carries one
`CooperativeLearner`. Each tick it:
- reads `s` (positions, heading, speed, steer);
- maps the state into CoPH's frame (§3.3.1);
- runs CoPH at CoPH's own cadence (D6);
- allocates the planar force to a steer and an acceleration (§3.3.2);
- returns `{"coeffs": {"pi_risk", "pi_barrier", "damping", "version"}}`.

`cost()` draws the selected car's `V`, or its `r`, as the raster.

#### 3.3.1 Scale

Froude scaling (D4) with a factor `s`: lengths × `s`, times × `√s`, speeds × `√s`, accelerations
unchanged. CoPH's force limit (3 m/s²) then stays on the order of a vehicle's `a_max`.

| | `s` | stage | sensor | speed (about 1 m/s in CoPH) | CoPH step |
|---|---|---|---|---|---|
| RoboRacer, flat or generated world (first, D3) | 1 | 3 × 4 m | 1.25 m | 1 m/s | 0.12 s |
| Humvee, Austin | 25 | 75 × 100 m | 31 m | 5 m/s | 0.6 s |

#### 3.3.2 The Ackermann allocation

CoPH commands a planar force `u`. A car accepts an acceleration along its heading `ĥ`, plus a
steer that sets the lateral acceleration `v² tan δ / L`. With `n̂` the left normal:

```
a      = clamp(u·ĥ, −a_max, a_max)
κ*     = (u·n̂) / max(v², v_floor²)
δ      = clamp(atan(L κ*), −δ_max, δ_max)
u_used = a ĥ + (v² tan δ / L) n̂
e      = u − u_used                      (the unallocated force)
```

- **The speed floor.** `v_floor` keeps `κ*` finite at rest, where the car takes no lateral force
  and `e` holds all of `u·n̂`. It is 0.5 m/s (GRL-SNAM's `allocation.SPEED_FLOOR`, libcvc's
  `coph_speed_floor`), and G11 also tests 0.25 and 1. The speed `v` is signed, so `v < 0` is
  reverse. The steer is the bicycle angle (rad, + left), as `sim_world::override_command` takes it.

- **What the learner sees.** It observes `u_used`, the force the car actually took (D5), just as
  it observes the clipped force today.
- **The ledger.** It gains one term, the unallocated power `e · v` and its integral, next to the
  existing clipping. At low speed almost all of the lateral force is unallocated, and the ledger
  shows it.
- **CoPH's state.** CoPH's velocity state is `v ĥ`. The heading and steer angle are hidden from
  it, and so is the steer rate (`s.steer` lags the command, per `CARS.md`).
- **Damping.** The damping fit absorbs whatever part of the car's longitudinal dynamics a linear
  drag explains.

The formulation treats a fully actuated point, so this allocation is new research, not plumbing.
2b reports what happens and claims nothing until it is measured.

#### 3.3.3 The world adapter

- **Obstacles.** `pycvc.nav_visible_obstacles` (the belief controller's builder) gives each car the
  disks it sees within its sensor radius: centres, radii and weights. Scaled, these become CoPH's
  disk list, capped at `obstacle_cap` (256). A building becomes many disks.
- **Risk readings.** A car reads the material raster's risk channel at its position: the belief
  plane `r~` when the world has fog, the truth otherwise. This is CoPH's hazard reading.
  Unseen material patches are the hidden gates and risk patches of CoPH's scenarios.
- **Goal.** CoPH's goal well is `½|q − g|²`. Far from the goal, that term dominates every other.
  On long routes the goal is therefore clipped to a local goal 30 m along the straight line,
  the same rule as decision E2 of the belief controller's roadmap (D12).

#### 3.3.4 Arms and logs

The arms are communication off, CoPH packets, and raw readings. The run is headless (`--headless
--log`) over paired seeds. The summary reports:
- arrivals, path length, collisions;
- excess risk cost against the best arm;
- bytes;
- the ledger, including the unallocated power.

### 3.4 Goldens (T5)

`python -m grl_snam.tools.coph_golden --out DIR` writes `coph_golden.json`. Every double is
written as its raw bits (a uint64, in hex). The file is committed in libcvc `src/cvc/tests/data/`,
the same blob as GRL-SNAM's `tests/fixtures/` copy. A GRL-SNAM test regenerates it and compares it
with the fixture:
- G1, G4 and every input must match byte for byte; they are the same bytes on every OS;
- the FLOAT64 outputs (G2, G3, G11) are the platform's torch and libm results, so they are compared
  at their tier, and may differ from the Windows-written fixture in the last bits.

Each section carries a rules text that states its formulas, and the test rebuilds every output
from the file's inputs and those rules alone. The cases are in §5.

## 4. The C++ twin (`inc/cvc/nav/coph*.h`)

Every PR is additive and default-off. Everything is double precision, as in the Python. Where a
tier says BIT, the TU builds with `-ffp-contract=off`.

### 4.1 Records and the stage ledger (C1)

**Landed:** `inc/cvc/nav/coph_config.h` and `coph_ledger.h`, tested against G1 and G4 bit for bit
by `nav_coph_test`.

- **`coph_config` and `coph_communication_config`.** Every field of `Config` and
  `CommunicationConfig`, with the same defaults; the modes are strings, as in the Python.
  `validate()` is `__post_init__`: the same refusals with the same messages, in the same order, and
  it fills `replay_update_cap` the same way. `outside_profile()` names the mode fields that differ
  from the demos' profile, and `require_profile` throws on them (D7).
- **`coph_stage`.** It holds:
  - id, centre, entry state, target, the RBF centres and the field weights;
  - readings, transitions and footprints with their caps (240, 120, 120);
  - the obstacles: the geometry store's shapes that intersect its box.
- **`coph_ledger`.** The current stage and the previous `previous` (2), with `observe`, `advance`
  and `set_geometry`. The geometry store belongs to the navigation layer, which hands it in.
- **The demos' rule, not `Learner.advance`'s.** The demos' learner is
  `crossing_demo.CrossingLearner`, a `maze_learning.MazeLearner`. Its stage rule differs from the
  one this section first described:
  - It advances along whichever axis left the inner box, by `size × (1 − overlap)`, in either
    direction. So y steps are 2.8 m.
  - A new stage pools the readings of every kept stage that it contains, each uid once, and every
    kept stage's footprints.
  - It never sets `Stage.anchors`, so `_field_fit`'s overlap continuity rows are always empty in
    the demos. `coph_stage` has no anchors, and there are no overlap rows to build.
- **Left for later.** The covariance arrives with C4, which reads it. The local residual never
  arrives: the demos never set it, so it is outside the profile (§4.2).

### 4.2 Plant, potential, command and energy (C2)

**Landed:** `inc/cvc/nav/coph_model.h` and `coph_allocation.h`, tested against G2, G3 and G11 by
`nav_coph_model_test`. On Windows, all of G2 matches bit for bit; G3 and G11 come within 0.1 % of
the tier's allowance.

- **`coph_flow` and `coph_balance`.** The closed forms, in the Python's order, built with
  `-ffp-contract=off`. At small `d` they are ill-conditioned: `dt − I` cancels to about `d dt²/2`,
  and the heat sums terms of size `|u|²/d`. One ULP of `expm1` then moves `q_after` by about
  1e-8, a thousand times the tier. So the plant uses its own `coph_exp` and `coph_expm1`,
  correctly rounded (double-double, rounded once), not `std::expm1`: MSVC's misses at most of
  G2's arguments, while torch's is correctly rounded at all of them.
- **`coph_potential<T>` and `coph_grad_potential<T>`.** Analytic `∇V`: the goal term, the RBF
  gradient through softplus, the barrier over disks and slabs, and `progress` shaping with its α
  bound (`coph_shaping_parameters`, once per stage). There is no Wendland term: the demos never set
  `Stage.local_residual`, so the local residual is outside the profile (D7). The functions are
  templated on the scalar and instantiated in `coph_model.cpp`, so they compile under its flags.
  This PR instantiates `double`. C3 adds `dual<double, 2>` for replay (§4.3) and a hyper-dual for
  the damping Newton step. This replaces torch autograd. Transcendentals are `cvc::algo::det`'s,
  which give the same bits on every platform.
- **`coph_command`.** `−∇V − 1.4 v`, scaled to the limit. It returns both the applied force and
  the proposed one, as the Python does.
- **`coph_allocate`.** §3.3.2, the twin of GRL-SNAM's `allocation.allocate`; C5 uses it.
- **`coph_energy`.** Per agent: work, heat, ΔKE and the balance residual, summed step by step; the
  shaping jumps (`V_new(x) − V_old(x)` at each commit, C3); and the unallocated work `e · Δq`
  (§3.3.2). `e` is held over the step, as `u` is. Over a 2,000-step run the summed residual is
  2e-16 against 3.8 of work. Its `plant_ledger` items arrive with C5, which attaches CoPH to a
  vehicle (D11).

### 4.3 The learner (C3)

**Landed:** `inc/cvc/nav/coph_learner.h` and `coph_dual.h`, tested against G5–G8 by
`nav_coph_learner_test`. G5–G8 come from GRL-SNAM's `grl_snam.tools.coph_golden_learner`, which
takes three update snapshots of a scripted crossing run (CVC-Lab/GRL-SNAM#195). On Windows every
decision matches. The values come within 0.007 of the tier's allowance (rtol 1e-9, atol 1e-12):
G5 within 0.0069, and G6–G8 within 7e-5.
- **The state is plain data.** `coph_learner_state` holds the kept stages as C1's ledger holds
  them, the geometry store, what the maze router reads and the committed values; C5 owns the
  ledger and hands the state in.
- **The routed controller is the maze router.** The demos' learner is a `MazeLearner`, so the
  profile's route is `maze_learning.maze_route`. That is Dijkstra on the surveyed corridor network
  (`coph_crossing_network`), with edges closed by the reported geometry and priced over the
  terrain anchors, then a waypoint on the 0.1 m grid. After it come `navigation.project` (fast
  when the raw force already satisfies the constraints) and the guard with
  `maze_geometry.corridor_clear`. The last bullet below described the route field's anchors, which
  the profile never reaches.
- **The field fit.** It solves each stage's 16 × 16 system by Cholesky: the system is block
  diagonal, and no other nav code uses Eigen.
- **What G5–G8 do not reach.** The replay barely depends on the policy in the scripted run, so no
  case halves or exhausts the budget. No replay control is projected or braked: the CBF
  projection's full candidate set and the brake are ported but carry no golden.
- **Left for later.**
  - The terrain anchors an update leaves behind (`TerrainLearner.update`'s local cells) come with
    C5, which runs updates in sequence.
  - So do the diagnostic controls `CooperativeLearner.update` runs around an update. They only
    count guard steps outside the update's budget.

- **Field fit.** Build the design matrix over the kept stages (the overlap continuity rows are
  empty in the profile, §4.1), and solve the ridge normal equations with Eigen's LLT. The Python
  uses an LU solve, so the tier is FLOAT.
- **Damping.** Newton steps on the 1-D plant loss. The first and second derivatives come from
  hyper-duals. The step is clipped to the trust region and the bounds.
- **Replay.** Run 8 steps of command + flow on `dual<double, 2>`, one direction per policy gain.
  That yields the cost and its gradient in one pass. The `mission` objective, the collision and
  goal ends, the retained-stage domain and the `supported_boundary` horizon with its update cap
  follow `stage_prediction.retained_replay` and `replay_budget`. Eligibility reasons
  (`unsupported_entry`, `domain_exit`, ...) are BIT.
- **Update.** The proposal, the projection onto the box and the trust region, up to 8 halvings,
  the validation and feasibility checks, the commit with its shaping jump, or the rollback.
- **Routed controller.** `controller_mode='routed'` executes the route's attraction. (As landed: the
  demos' maze router, above, not the route field's anchors.) The `additive_routing` and
  `localized_receiver` paths are not ported (D7).

### 4.4 Packets and the channel (C4)

**Landed:** `inc/cvc/nav/coph_packet.h`, `coph_exchange.h` and `coph_channel.h`, tested by
`nav_coph_exchange_test`. G9 and G10 come from GRL-SNAM's `grl_snam.tools.coph_golden_packets`,
on G5–G8's scripted run (CVC-Lab/GRL-SNAM#201). On Windows:
- every decision and byte count matches;
- the values come within 0.074 of the tier's allowance (G9 within 0.074, G10 within 0.034);
- the repr cases and export 0's JSON text match character for character.

Where the code differs from the bullets below:
- **The demos' packet is a `MazePacket`.** Its export and assimilation run three layers:
  - **`CooperativeLearner`** fits the bootstrap and anchors at candidates around the agent, then
    checks provenance, age, order and payload and stages the packet under the cap.
  - **`TerrainLearner`** re-anchors at the riskiest supported readings with a second bootstrap.
    It also keeps route evidence: a packet whose anchors lie in no kept stage is still accepted,
    as `remote_route_only`.
  - **`MazeLearner`** sends and checks the geometry reports.

  `coph_export` and `coph_assimilate` follow all three, and G10 reaches every reason they give.
- **Bytes are BIT on the wire form.** A raw export's covariance entries change their shortest
  repr, and so the JSON length, with their last bits, on every platform the Python runs on too.
  G9 counts the bytes of each export rounded to 2^-24, and production byte counts are as
  platform-dependent as the Python's.
- **The Gauss–Newton whitening** uses the packet's covariance plus (0.01 + 0.005 × age) I. The
  covariance floor is added at export. The step is clamped to ±0.5 per weight, and it replaces
  G5's weights in `coph_update`.
- **H and V_task use the navigation target.** That is the router's last waypoint in a live run,
  else the goal, so `coph_learner_state` gains it, with the agent id, the clock and the exchange
  state.
- **The channel carries the packet.** `send(from, to, packet, bytes, at_s)` takes the packet with
  its byte count, and `poll` returns deliveries by arrival time. Draws (the bootstrap's and
  `coph_ideal_channel`'s) come from a seeded `std::mt19937` through `detail::pick_below`, the same
  on every standard library.
- **Left for C5:** observe's packet-side bookkeeping (the local geometry reports, expiring route
  evidence), the rate decision and the sending.

- **`coph_packet`.** The Python fields, in the same order.
- **Byte count.** `bytes()` is the length of the compact, key-sorted JSON. Floats are written with
  Python's `repr` rule: the shortest round-trip digits from `std::to_chars`, scientific when the
  exponent is below −4 or at least 16, and `1e-05` style exponents. Byte counts drive the budgets
  and rate decisions, so they are BIT (D9).
- **Bootstrap.** The 8-member block bootstrap over update batches. Production uses libcvc's
  seeded RNG; the goldens inject the resample indices (D8).
- **Assimilate.** Schema and expiry checks, the received cap, the staging, and one Gauss–Newton
  step:
  - the residual is `[value, ∇value]` at each anchor;
  - its Jacobian with respect to `w` is analytic (softplus over the RBF features);
  - it is whitened by the LLT factor of the covariance, plus the covariance floor;
  - it is added to the local normal equations.
- **`coph_channel`.** A transport interface: `send(from, to, bytes, at_s)` and
  `poll(agent, now_s)`. libcvc ships `ideal_channel`, with seeded delay, drops, duplicates and an
  optional range. cvcdbg adapts its radio network (`Network::send(agent, bits, tag, at_s)` →
  `MessageReception`) on its own side, so libcvc gains no dependency on cvcdbg.

### 4.5 The fleet driver (C5)

**Landed in part 1:** `inc/cvc/nav/coph_agent.h` and `coph_fleet.h`, tested against G12 by
`nav_coph_fleet_test`. G12 comes from GRL-SNAM's `grl_snam.tools.coph_golden_episode`: the
demos' runner with two `CrossingLearner` agents for 60 ticks of the crossing, communication on
(CVC-Lab/GRL-SNAM#202).
- **Results on Windows.** Every decision matches: samples, the routed controls with their
  waypoints and route changes, the updates and their attempts, the events and the geometry
  events. Positions and forces agree within 2.8e-16, against an allowance of 1e-6.
- **`coph_agent`** is the demos' whole learner, over C1–C4:
  - observe follows `navigation.observe_geometry`'s store, MazeLearner's geometry reports and
    TerrainLearner's expiries;
  - advance follows MazeLearner;
  - the action is the routed control in the live navigation context;
  - the update follows CooperativeLearner's diagnostic controls and TerrainLearner's own anchors.
- **`coph_fleet`** is the runner's boundary schedule over a `coph_channel`. `coph_crossing_world`
  is the crossing demo's world, and `run()` drives a fleet through it.
- **Without the Python, past G12.** Run to the end of the crossing (at most 2,000 ticks, with
  the fleet's own draws), both agents reach their goals with no hit. Agent 0 takes 92.0 s, the
  demo's reciprocal finish time. Each energy account's residual stays at 7e-15 against 7.9 J of
  work.
- **Next, part 2:** the vehicle driver below and the `plant_ledger` items (D11), with the
  byte-unchanged runs without a fleet.

**Landed in part 2a: the cars' learner.** A car carries T4's `CarLearner`, not G12's
`CrossingLearner`, so part 2 starts with it. It is tested against G13 by `nav_coph_cars_test`
(GRL-SNAM's `grl_snam.tools.coph_golden_cars`, CVC-Lab/GRL-SNAM#203).
- **What a car's learner is.** A bare `CooperativeLearner` (on `Learner`) whose stages advance by
  MazeLearner's rule, which C1's ledger already follows. A car's world has no surveyed network,
  so it routes with the profile's own planner, and its packets carry no maze or terrain layers.
- **What landed.**
  - `coph_profile_route` and `coph_edge_clear` port `navigation.route` without a maze graph: A*
    through the sensor footprints on a 0.1 m grid, with risk-priced edges.
  - `coph_control` takes it, and drops the guard's corridor checks, when the learner's network
    is empty.
  - Each kept stage keeps its entry context, from which the replay starts.
  - `coph_agent` with an empty network runs only the cooperative layers. Its packet's JSON has
    no geometry keys (`coph_packet::maze`).
  - `coph_crossing_world` with no network and risk patches is `CooperativeWorld`'s open field.
- **Results on Windows.** Every decision matches, including each planned route and every
  delivery; positions agree within 5.6e-16, against an allowance of 1e-6. G1 to G12 are unchanged.
- **Next, part 2b:** the vehicle driver below and the `plant_ledger` items.

**Landed in part 2b: the vehicle driver.** `inc/cvc/nav/coph_driver.h`, tested by
`nav_coph_driver_test` (C++ only: the learner is G13's and the allocation G11's).
- **What it does.** `coph_driver` attaches to a `sim_world`'s agents. It runs every attached car's
  learner in one `coph_fleet`, with three hooks the fleet gained:
  - the transition carries the mean force the car took (D5);
  - the sim's `reached` ends a car's run;
  - a goal update slides the local goal (D12).

  It reads the risk from the material plane and the obstacles from `visible_obstacles`, and
  drives through `override_command` every tick.
- **Results on Windows.**
  - With nothing attached, a 400-tick run is byte-unchanged.
  - Two RoboRacer-sized cars (s = 1) pass each other across a 20 m field and both arrive in
    29.1 s, with packets between them. Their allocation residuals are 0.11 and 0.20.
  - Each ledger's residual, about 1.1, says how far a kinematic car is from CoPH's damped point
    mass: the car keeps its speed with no drag, while the learner's damping books heat.
  - A car driving head-on at a 1 m block senses it 1.25 m away. It cannot turn as CoPH's point
    mass would (a 0.74 m turning radius, and almost no lateral force at low speed). It stops
    0.21 m short, where the router finds no clear start, and never touches the block. Turning
    that stop into a way round is the allocation research §3.3.2 leaves open.

**Landed in part 2c: the CoPH ledger's items (D11).** The episode record carries each driven car's
account. Tested by `nav_stats_test` (`NavStats.CophLedger`) and `nav_coph_driver_test`.
- **Where they come from.** While the sim's `nav_stats` is armed, each `coph_driver::apply()` feeds
  that tick's share of every attached car's account to `sim_world::feed_coph`. The next `step()`
  folds it into the collector as `nav_samplers::coph` (`coph_sample`: a CoPH step's work, heat,
  kinetic change, residual, shaping jump, unallocated work and risk cost, and every tick's `|e|²dt`
  and `|u|²dt`).
- **What the record holds.** A car CoPH drove (`coph_tracked`) gets `coph_steps`, `coph_work`,
  `coph_heat`, `coph_kinetic_change`, `coph_residual`, `coph_residual_max`, `coph_shaping_jumps`,
  `coph_unallocated_work`, `coph_risk_cost` and `coph_allocation_residual`. The episode gets
  `coph_vehicles` and the fleet's sums.
- **Their own tables.** `plant_ledger_coph_vehicle()` and `plant_ledger_coph_episode()` list the
  items, with `source::coph`. The JSON and cvcGL's `publish_nav_stats` write them only for what CoPH
  drove. Every other run's output is unchanged, including every reader that takes a column or key
  per item of the plant tables (`.cvcrun` columns, the panels, pycvc's item lists).
- **Results on Windows.**
  - Each of a car's sums in the record equals its account bit for bit. The shaping jumps are
    differences of the learner's running total, so they agree to round-off.
  - With `nav_stats` armed and a driver that drives nothing, the record is byte-unchanged and has
    no CoPH key.
- **Left out:** the cross-episode scorecard (`aggregate_nav`), and the CoPH items in nav_arms'
  `.cvcrun` columns and pycvc's lists. Each can take them from the new tables when a reader needs
  them.

`coph_fleet` lives outside `sim_world`, as `route_follower` does (D10). Before each `step()`, it:
- reads each attached agent's pose, heading and speed;
- scales them (§3.3.1);
- steps CoPH at CoPH's own cadence, holding `u` in between (D6);
- allocates (the twin of §3.3.2, pinned to its golden);
- calls `override_command(i, steer, accel)`.

Updates run every 8 CoPH steps, and packets go through the channel. Without a `coph_fleet`, every
run is byte-unchanged.

### 4.6 pycvc and a native controller (C6)

- **Bindings.** `NavCophAgent` and `NavCophFleet`, plus the kernels for the golden tests (`flow`,
  `balance`, `potential`, `grad_potential`, `command`, `allocate`, `packet_bytes`).
- **Native controller.** The cars template gains `--controller coph`, which runs the fleet
  natively. pycvc-gl's wasm build then runs the CoPH demo in the browser, without torch.
- **Live parity.** GRL-SNAM's parity test can check the native fleet against the torch one.

**Landed in part 1: the bindings.** `bindings/pycvc/pycvc_nav_coph.i`, tested by `pycvc_nav_coph`
(`test_pycvc_nav_coph.py`).
- **The kernels.** `nav_coph_flow`, `nav_coph_balance`, `nav_coph_risk`, `nav_coph_potential`,
  `nav_coph_grad_potential`, `nav_coph_command`, `nav_coph_shaping` and `nav_coph_allocate`. A
  packet's bytes are `NavCophPacket.bytes()`, the length of its `json()`.
- **The configurations.** Dicts over the demos' profile, with `coph_config`'s field names.
  `nav_coph_profile()` and `nav_coph_communication_profile()` return the whole of each, and an
  unknown key is an error.
- **`NavCophAgent`.** One learner, a crossing one or a car's (`network="none"`): observe, advance,
  action, update, `export_to` (a `NavCophPacket`) and assimilate.
- **`NavCophFleet`.** The runner's fleet:
  - `run_crossing()` on the crossing world; its sensor noise may be a Python callable;
  - `boundary()` for a world of the caller's;
  - the samples, controls, updates, events and energy accounts.
- **Results on Windows.**
  - G2, G3 and G11 come within the golden's tier from Python, through the same file libcvc's C++
    tests read.
  - The fleet on G12's crossing world and noise matches libcvc's
    `CophFleet.TheEnergyAccountStaysAtRoundOffOverALongRun`: both agents reach their goals (767
    and 784 steps), with residuals of 7.5e-15 and 7.0e-15.

**Landed in part 2: `--controller coph`.** `pycvc.NavCophDriver` binds C5's `coph_driver` to a
`nav_sim_world_create` handle. `pycvc_gl.cars` uses it: `Cars(..., coph={...})` and
`step_coph()`, the template's `--controller coph` and the Run panel's CoPH choice (docs/CARS.md,
"CoPH, natively"). ARIADNE_WORLDS.md OW7k (c) (2026-12-13) deleted `Cars`: the template's cars
are a document's vehicles, its `--controller coph` is `CophControl` from their state, and
`pycvc.NavCophDriver` stays for a script's own `sim_world`.
- **The Froude scale.** By default it is the car's length over a RoboRacer's: 1 for a RoboRacer,
  about 9 for a Humvee (D3, D4). `--coph-scale` sets it.
- **The coefficient plots.** They show each car's account: the allocation residual, the work, the
  risk cost and the CoPH steps.
- **Results on Windows.**
  - From Python, the driver's two cars pass each other and arrive in 485 ticks, as
    `CophDriver.TwoCarsCrossTheField` does in C++. With nothing attached, the run is the sim's
    own, bit for bit.
  - Two Humvee-sized cars on nav's bicycle cross 60 m of the flat world past each other and both
    arrive, in 37.9 s, with no contact (s = 9.05).
  - The template's headless `--controller coph` run is checked by CI's `pycvc_gl_cars`. This box
    has no cvcGL.
- **New goals and world documents (part 2b).**
  - A car that reached its goal brakes until the sim gives it a new one, then runs again
    (`coph_fleet::resume`, as GRL-SNAM's cars controller clears a car's done). Its learner keeps
    what it learned.
  - Under `--gym` and `--world-doc` the cars are not a `sim_world`, so `pycvc_gl.cars.CophControl`
    runs the same fleet over `NavCophFleet` from the cars' state: risk from a constant or a
    callable, obstacles from the rays.

**Landed in part 3: the crossing demo, natively and in the browser.**
`examples/ariadne/python/coph.py` and `coph.ari` run the crossing demo on `NavCophFleet`, a few
CoPH ticks a frame.
- **What it adds.**
  - `coph_fleet::run(world, ticks)` and `tick()`: a run that stops after `ticks` and goes on from
    there.
  - `NavCophFleet.run_crossing(world, ticks)`, which keeps its world between calls.
- **What the demo shows.** A top-down picture of the maze, its doors, the agents' trails and
  sensors, and a flash when a packet arrives; each agent's version, policy and energy; and a
  Packets switch, the demos' two arms.
- **Where it runs.** It has no `scene:`, so it runs headless, in a window, and in a browser on
  ariglx-web (`?src=coph.py`, with `coph.ari` preloaded).
- **Checked.**
  - CI's ariglx-web job runs `src/arigl/web/test/python/coph.ari` in headless Chrome: the
    crossing on the page's own pycvc, 40 ticks at a time.
  - `pycvc_gl_ariadne_host` runs the example offscreen.
  - Run in parts (15 ticks at a time in C++, 300 in Python), the fleet is the one run whole, bit
    for bit.
- **Next:** a public page, once a libcvc release has the bindings. GRL-SNAM's pages pin a release
  (v4.0.0 today) and build ariglx-web from it.

**Live parity: the shaping jumps.** GRL-SNAM's `tests/coph/test_native_parity.py` runs the crossing
in torch and on `NavCophFleet` side by side. Every decision, arrival step and packet matched, but
4.0.10 and 4.0.11 booked each update's shaping jump with the goal as the target. Learner.update
takes it at `control_target`: under the routed controller, the navigation context's target (the
router's last waypoint), and the goal only before a route is planned. `coph_update` now uses
`navigation_target`, else the goal.
- `CophLearnerGolden.UpdateBooksTheJumpAtTheNavigationTarget` takes each G8 snapshot's routed
  control first, then the update. The targets and jumps are torch's for the same two calls.
- `CophFleet.TheEnergyAccountStaysAtRoundOffOverALongRun` checks each agent's summed jumps against
  torch's over the same crossing: -0.2239 and -0.1559. At the goal they were -0.3192 and -0.2124.
- G8 is unchanged. Its scripted run never plans a route, so its target is the goal.

**The router's snap fallback.** GRL-SNAM's topology ladder (CVC-Lab/GRL-SNAM#236) found a defect
in `maze_route`, which `coph_maze_route` ports. The router takes a clear waypoint along its route,
snaps it to the 0.1 m grid and checks the line to it again. Beside a wall's end the snapped line
can fall within the 0.17 m clearance. The router then reports `unsafe_connector`, the same at
every step, and the agent stays put. GRL-SNAM's local change 11 adds the navigation key
`route_snap_fallback`: when the snapped waypoint fails the check, the router takes the nearest
clear corner of the waypoint's grid cell, then the waypoint itself. Only demo 2c's learners set
it.
- `coph_maze_route` does the same when `coph_route_context::route_snap_fallback` is set.
  `coph_learner_state` carries the flag into every stage's entry context, so replays route alike,
  and `coph_agent::set_route_snap_fallback` sets it.
- It is off by default, so the crossing, the goldens and the live parity route as before.
- `CophMazeRoute.BesideAWallsEndTheSnapFallbackFindsAWayOn` replays three of the ladder's stalls
  on demo 2c's aisles and rooms floors. Without the key the router reports `unsafe_connector`.
  With it, it returns the Python router's waypoint and route, bit for bit.

**The guard's braking-path wall check.** The same ladder found robots braking for the rest of an
episode at a wall's 0.17 m clearance (4 of its 29 timeouts, CVC-Lab/GRL-SNAM#250). The step guard
asks that a step's end clear each wall by the clearance plus the stopping distance all round, so
from the clearance no step along the wall passes, though it would never touch it. GRL-SNAM's local
change 12 adds the navigation key `guard_brake_path`: a wall must clear the straight braking path
instead, as the guard already checks another robot's moving disc. Only demo 2c's learners set it.
- `guard` does the same when `coph_route_context::guard_brake_path` is set. `coph_learner_state`
  carries the flag into every stage's entry context, and `coph_agent::set_guard_brake_path` sets
  it.
- It is off by default, so the crossing, the goldens and the live parity guard as before.
- `CophControl.AtAWallsClearanceTheBrakePathGuardLetsTheAgentSlideAlong` puts an agent 0.1702 m
  from a wall between demo 2c's aisles. Without the key it brakes; with it, it moves on along the
  wall and keeps the clearance.

**The router's corridor rejoin.** After those two fixes the ladder found one more such stall
(CVC-Lab/GRL-SNAM#250). On the islands floor, the other robot pushed an agent 0.17 m past the
floor's edge, 0.67 m from the nearest lane. The router links the virtual start only to nodes whose
whole line stays within the corridor less the 0.17 m clearance (0.68 m), so it found no route at
every step, and the agent braked until the horizon. GRL-SNAM's local change 13 adds the navigation
key `route_rejoin`: an agent that links to no node and is past the corridor's edge gets a second
pass that allows its own distance from the network (plus 0.03 m of sampling padding), for the
links and the route's later checks. It heads back in and never further out. Only demo 2c's
learners set it.
- `coph_maze_route` does the same when `coph_route_context::route_rejoin` is set.
  `coph_learner_state` carries the flag into every stage's entry context, and
  `coph_agent::set_route_rejoin` sets it.
- It is off by default, so the crossing, the goldens and the live parity route as before. Set, it
  changes nothing for an agent inside the corridor.
- `CophMazeRoute.PushedPastTheCorridorsEdgeTheRejoinRoutesBackIn` replays the stall on demo 2c's
  islands floor. Without the key the router reports `maze_no_route`. With it, it returns the
  Python router's route and waypoint, bit for bit.

## 5. Golden cases and tiers

FLOAT64 means `|mine − golden| ≤ rtol |golden| + atol`, with `rtol` 1e-12 for closed forms and
1e-9 after a linear solve. `atol` is 1e-12 for G2, G3 and G11. Each section states its own tier
in the file.

| # | What | Content | Tier |
|---|---|---|---|
| G1 | config | the profile, partial overrides, every refusal in `__post_init__`, a mode outside the profile | BIT (accept or refuse; values) |
| G2 | flow, balance | 40 `(x, u, d, dt)` cases, including `d` down to 1e-8 and the bounds | FLOAT64 1e-12 |
| G3 | potential, `∇V`, command | 25 points on 5 scenes (the doors, doors and disks, a hazard bump, disks alone, a fresh stage with α = 1), each under `legacy` and `progress` shaping (50 cases), on both sides of the clip | FLOAT64 1e-12 |
| G4 | stages | advance points, centres, retention, and each kept stage's readings, transitions, footprints and obstacles along a scripted path, under 3 configurations | BIT |
| G5 | field fit | design matrix, targets and weights at 3 update snapshots of a scripted crossing run | FLOAT64 1e-9 |
| G6 | damping | Newton iterates and the clipped result at the same snapshots | FLOAT64 1e-9 |
| G7 | replay | cost and `∂cost/∂π` for 6 policies per snapshot, plus the eligibility reasons | reasons BIT; values 1e-9 |
| G8 | update | proposal, halving index, accept or reject and its reason, rollback; cases kept away from the 0.003 slack | BIT (decisions) |
| G9 | packets | export at 3 snapshots with injected bootstrap indices: anchors, covariance, `bytes()` | values 1e-9; bytes BIT |
| G10 | assimilate | packets, plus expired, over-cap and malformed cases: the receiver's weights after one update, and acceptance | acceptance BIT; weights 1e-9 |
| G11 | allocation | 60 `(u, ψ, v, L, δ_max, a_max)` cases, including `v` = 0, reverse and the lock: steer, accel, `e` | FLOAT64 1e-12 |
| G12 | episode | 2 crossing agents, 60 ticks, communication on: per-update versions and accept bits, positions | decisions BIT; positions 1e-6 |
| G13 | cars | 2 of the cars controller's learners (T4's `CarLearner`), 120 ticks on an open field, communication on: the profile's router (each plan), updates, deliveries, positions | decisions BIT; positions 1e-6 |

**C++-only tests:** byte-unchanged runs without a fleet; the channel's delay, drop and duplicate
statistics; refusal of out-of-profile configs; and the ledger's residual staying at round-off over
a 2,000-tick run.

## 6. pycvc probes

GRL-SNAM probes each new symbol with a `HAS_` flag, as it does for the belief kernels. Refusals
raise `ValueError`.

## 7. Work breakdown

**GRL-SNAM**
- **T1.** Vendor, untangle, port the tests, and pass the numbers gate (§3.1).
- **T2.** The `grl-snam coph` CLI (§3.1).
- **T3.** `grl-snam ariadne coph`, demo 2a (§3.2).
- **T4.** The cars controller, the allocation and the world adapter, demo 2b (§3.3).
- **T5.** The golden tool and its byte-compare test (§3.4).

**libcvc**, each PR additive and default-off:
- **C1.** Records and the stage ledger; G1 and G4.
- **C2.** Plant, potential, command and energy; G2, G3 and G11 (the allocation lands here so T4
  and C5 share it).
- **C3.** The learner; G5–G8.
- **C4.** Packets, assimilation and `ideal_channel`; G9 and G10.
- **C5.** `coph_fleet`; G12 and the C++-only tests.
- **C6.** pycvc, `--controller coph` and the wasm demo.

**Order:** T1 → T3 (the first demo) alongside T5 → C1 → C2 → C3 → C4 → T4 → C5 → C6.

**cvcdbg** (separate, after C4 and C5): the radio channel adapter and the convoy harness. See the
cvcdbg workstream.

## 8. What the demos claim

- **2a** headlines the crossing result (shared geometry saves the other agent's route) and the
  hazard result (a shared graded field). Both are labelled with the reference's own numbers and
  seed counts.
- **Unestablished pieces stay labelled.** Replay, receiver fitting and adaptive-rate sharing run
  in the demos and show on the panels as unestablished.
- **2b** is labelled exploratory until paired-seed runs measure it. Its first report is the
  allocation residual and the ledger, not a navigation gain.

## 9. Questions for the CoPH-Sense authors

- Is `CoPH-Stagewise` the package to integrate, and which commit should T1 pin?
- Which scenario should headline the demo?
- What scale and plant should the cars use first?
- How should the underactuated case be formulated, if they have a view (§3.3.2)?
- How should upstream and `grl_snam.coph` stay in sync: co-owned PRs, and the goldens as the
  contract?

## 10. Decisions (settled)

**Settled 2026-11-09:** Joe took the middle column for all twelve. The last column records the
alternative each one rejected and why.

| # | Decision | Settled | Rejected alternative and its cost |
|---|---|---|---|
| D1 | Demo order | 2a first, then 2b | 2b first: the vehicle story sooner, but with no established result to show |
| D2 | Vendor or depend | Vendor the core and the two demos into `grl_snam.coph` at a pinned commit, kept in sync by the goldens | Depend on upstream: no copy, but there is no released package, the API changes daily, and the demos' imports pull in 10.4k of its 18.6k lines |
| D3 | First plant and scale | RoboRacer, `s` = 1, on flat and generated worlds | Humvees on Austin first: the better picture, but scale, allocation and the world adapter all change at once |
| D4 | Scaling law | Froude: accelerations unchanged, times × `√s` | Lengths only: Humvees would crawl at 1 m/s |
| D5 | What the learner sees on a car | The force the car took, `u_used`; the unallocated power is its own ledger term | The commanded `u`: the plant model sees forces the car never produced, and the damping fit absorbs the error silently |
| D6 | Clocks | CoPH steps at its own `dt` (0.12 `√s`), holding `u` over the 0.05 s ticks | Re-time CoPH to 0.05 s: `update_every` and the replay horizons are counted in steps, so every learning constant shifts |
| D7 | C++ scope | The demos' profile only; other modes are refused | Every mode: several times the code, and most modes are unestablished experiments |
| D8 | Bootstrap RNG parity | The goldens inject resample indices; production uses libcvc's RNG | Port numpy's PCG64 and its bounded-integer draw, so seeded runs match end to end |
| D9 | Packet size | Count the compact JSON bytes, as the Python does | A binary wire format: smaller on the radios, but budgets and rate decisions stop matching the Python; it can be added later as a channel option |
| D10 | Where the driver lives | `coph_fleet` outside `sim_world`, through `override_command` | A drive mode inside `sim_world::step`: more invasive, for no gain in this spec |
| D11 | Energy items | New `plant_ledger` items that apply only with CoPH attached | A separate CoPH JSON: two ledgers to read |
| D12 | Long routes | A local goal 30 m along the line, as the belief controller's E2 | The raw goal: the quadratic well swamps the risk and barrier terms |

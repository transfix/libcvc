# The C-PHAST lab

C-PHAST (Shubham Bhardwaj and Chandrajit Bajaj, *Compositional Port-Hamiltonian World Models for
Structured Dynamics Transfer*) builds a world model from port-Hamiltonian blocks, the physics of
each part, wired together by their ports. It uses that model to choose among proposed changes
before any of them is made. libcvc's native port of it is `cvc::ph` ([PH_COMPOSE.md](PH_COMPOSE.md)).
This lab is an Ariadne application that runs one such decision end to end and checks it against
the truth.

Each scene of the lab is one decision:

1. **Estimate** the system's present state from what is measured.
2. **Predict** each candidate from that estimate. Each prediction becomes an **action card**, its
   physical consequences, with a **bound** on each entry. The candidates are then **ranked**.
3. **Execute** the choice in the truth, and draw the predicted future over the actual one.

The ranking makes only the claims its bounds support:

- a pair is **certified** when one candidate's whole score interval lies below the other's;
- a pair is **inconclusive** when the intervals overlap;
- the lab **abstains** when no candidate is admitted, that is, certified to keep every limit.

Every certified claim is then checked against the truth. A certified claim the truth contradicts
is counted as wrong, and the scenes show the count.

| Scene | The decision | The model | The truth |
|---|---|---|---|
| **The microgrid lab** | A DC microgrid of four DGUs on a chain: should a fifth DGU join at bus 0 or at bus 2? | The composite of the DGU and line laws, its state fitted to the measured history | The same network, integrated finely (RK4 at dt / 16) |
| **The Go2 push lab** | A Unitree Go2 is pushed sideways: which of nine recovery commands should its locomotion controller take? | The floating Go2 (body plus legs as one port-Hamiltonian block, its contacts as ports), driven by the controller's clone | MuJoCo |

## Contents

- [Building it](#building-it)
- [Running it](#running-it)
- [The microgrid lab](#the-microgrid-lab)
- [The Go2 push lab](#the-go2-push-lab)
- [What it shows and what it does not](#what-it-shows-and-what-it-does-not)
- [From C++, the CLI and other documents](#from-c-the-cli-and-other-documents)
- [Licence](#licence)

## Building it

The lab runs in `arigl`, libcvc's native Ariadne host (VTK and ImGui). The microgrid scene also
runs in `ari`, the terminal host. The Go2 scene needs a libcvc built with MuJoCo, and the MuJoCo
Menagerie's Go2. Every dependency comes from cvcpkg: `arigl`'s recipe's, then `mujoco` and
`mujoco-menagerie` beside them.

```bash
cvcpkg install-deps cvcpkg/recipes/arigl --prefix deps --config release --link shared
cvcpkg install mujoco mujoco-menagerie --prefix deps --config release --link shared
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=$PWD/deps \
    -DCVC_BUILD_CVCGL=ON -DCVC_BUILD_ARIGL=ON -DCVC_BUILD_ARI=ON -DCVC_WITH_MUJOCO=ON
ninja -C build arigl ari cvc-cli
```

- Without `CVC_WITH_MUJOCO`, the microgrid scene works as before. The Go2 scene's run fails, and
  its status says it needs MuJoCo.
- Without cvcGL, `ari` runs `cphast_microgrid_lab.ari`. Its windows, tables, canvas and charts
  draw in the terminal.

## Running it

```bash
export CVC_MUJOCO_MENAGERIE=$PWD/deps/share/mujoco-menagerie    # where the Go2 comes from
build/bin/arigl examples/ariadne/documents/cphast_lab.ari            # both scenes, in a window
build/bin/ari run examples/ariadne/documents/cphast_microgrid_lab.ari   # the microgrid, in a terminal
```

- The **Lab** menu switches between the two scenes.
- Each scene's first window holds the decision:
  - its preset and seed;
  - **1. Decide**, which starts a run in the background (the frame keeps drawing): measure,
    estimate, predict, card and rank;
  - **2. Execute**, which runs the choice in the truth and draws it over the prediction.
- The Go2 run takes 4 to 7 s with the fast forecasts on 8 threads, and about 30 s with the full
  model. The microgrid's takes about a second.

**From the command line.** `--set` runs a scene without a click: for a first look, a still or a
recording.

- `phlab.scene`: `microgrid` or `go2`.
- `phlab.mg.job.preset`: `honest` or `certifying`.
- `phlab.<mg|go2>.job.seed`.
- `phlab.<mg|go2>.job.autorun`:
  - `1` starts a run at once;
  - `execute` executes the choice too;
  - `tour` (the Go2) plays the forecast first, then executes.
- `phlab.go2.job.still_step`: the control step the timeline parks on.
- `phlab.go2.job.speed`: control steps per frame.

```bash
arigl snapshot --width 1920 --height 1080 --frames 150 --set phlab.scene=go2 \
    --set phlab.go2.job.autorun=execute --set phlab.go2.job.still_step=88 --png go2.png \
    examples/ariadne/documents/cphast_lab.ari
arigl snapshot --width 1920 --height 1080 --fps 25 --seconds 12 --set phlab.scene=go2 \
    --set phlab.go2.job.autorun=tour --set phlab.go2.job.speed=0.5 --mp4 go2.mp4 \
    examples/ariadne/documents/cphast_lab.ari
```

**The tests.**

- `ari test examples/ariadne/documents/cphast_microgrid_lab.ari` runs the microgrid scene's
  tests.
- `arigl test examples/ariadne/documents/cphast_lab.ari` runs both scenes' tests. The Go2 test
  runs where MuJoCo and the Menagerie are; elsewhere it checks that the run says why not.
- The C++ tests are `ph_lab_test`, `ph_go2_lab_test` and `ph_lab_intrinsics_test`.

**Headless.** The stills here were rendered with Mesa's software GLX
(`LIBGL_ALWAYS_SOFTWARE=1 __GLX_VENDOR_LIBRARY_NAME=mesa`) on an X display. In an offscreen EGL
context the windows came out blank on the machine they were made on.

## The microgrid lab

**The system.** Four DGUs (distributed generation units: a buck converter with its source and its
load) sit on a chain of resistive-inductive lines, B0 to B3. Each DGU follows the reference
nonlinear law of the paper's electrical studies (`reference_dgu`, [PH_COMPOSE.md](PH_COMPOSE.md)).
The sources, the loads and the true starting state are drawn from the seed.

**The question.** A fifth DGU (B4) is to join the network on a new line. Should it connect at
bus 0 or at bus 2? Each candidate's card holds:

- the peak line current over the next 2 s, with a limit of 0.5 A;
- the lowest and highest bus voltages;
- the energy lost in the network (its score: the lower the better);
- the work supplied.

**The loop.**

1. **Measure.** The operator has the last second before the decision, sampled every 50 ms with
   Gaussian noise. In the honest preset only the bus voltages are measured; the certifying preset
   also measures every current.
2. **Estimate.** `fit_history` fits the window's starting state through the model (a
   Levenberg-Marquardt fit with a prior). It reports whether the data determine every
   coordinate: an estimate the fit does not admit makes the lab abstain.
3. **Predict, card and bound.** Each candidate is rolled out from the estimate for 2 s. Its bounds
   are sampled from the estimate's posterior (8 draws at 2 sigma), plus the transition's own
   numerical error against a finer reference.
4. **Rank.** A candidate is admitted when every limit holds over its whole bound, rejected when one
   breaks over its whole bound, and unresolved otherwise. Among the admitted, the lowest score is
   the choice. A pair is certified when one score's interval lies wholly below the other's.
5. **Execute.** The choice runs in the truth from the true state. So does every other candidate,
   for comparison only: what would have happened.

**The presets.** Both run the same networks, seeds and noise; they differ only in what is
measured.

| Preset | Measured | Noise | Seeds 1 to 12 |
|---|---|---|---|
| **honest** (the default) | the bus voltages | 5 mV | 9 abstain, 3 inconclusive (each executing the truth's best); 0 certified orders, 8 certified feasibility verdicts |
| **certifying** | the bus voltages and every current | 5 mV, 5 mA | 5 certified, 3 inconclusive, 4 abstain; 8 certified orders, all 24 feasibility verdicts certified; the 8 choices are the truth's best |

In both presets, no certificate the truth contradicts has been seen, over these 24 runs and
`ph_lab_test`'s.

- **The honest preset.** This is the lab's default. From voltages alone, the hidden currents are
  known to 36 to 108 mA at the decision (the estimate's largest error). The candidates' peak line
  currents are then bounded to only plus or minus 0.09 to 0.39 A, and their scores to plus or
  minus 0.14 to 0.54 J. Most bounds straddle the 0.5 A limit, so the lab abstains: it says it
  cannot tell, and executes nothing.
- **The certifying preset.** Measuring every current, with the same noise, pins the currents to
  1 to 2 mA. The peak bounds shrink to plus or minus 2 to 6 mA and the score bounds to 2 to 7 mJ.
  - Every feasibility verdict is then certified.
  - Seeds 6, 7, 9 and 10 still abstain, and rightly: both candidates are certified to break the
    limit, and in the truth they do.
  - Seeds 4, 5 and 12 stay inconclusive: their two candidates' losses differ by about 1 mJ,
    inside the bounds.

  This preset is a better-instrumented network, not the same network measured more kindly.
- **Seed by seed:** `cvc ph lab microgrid --seed N [--preset certifying]`; see
  [the CLI](#from-c-the-cli-and-other-documents).

![The honest preset, seed 1, executed: both candidates unresolved, so the lab abstains; the futures in their bands](img/cphast-lab/microgrid_honest.jpg)

*The honest preset, seed 1. Both candidates' peak-current bounds straddle the 0.5 A limit (the
grey, dashed B4s), so the lab abstains. The futures show each prediction in the wide band of its
posterior draws.*

![The certifying preset, seed 1, executed: bus0 certified better than bus2, the truth agrees](img/cphast-lab/microgrid_certifying.jpg)

*The certifying preset, seed 1. With every current measured, the bounds are a few mA and mJ
wide: both candidates are admitted and bus0 is certified better (the gold B4). The truth agrees,
and every card's truth is inside its bound.*

**The windows.**

- **The decision**: the preset and the seed, the two steps, the run's progress, and the scenario
  as text. After a run it shows the estimate (admitted or not, and its error at the decision
  against the truth), the outcome in a sentence, and the choice. After Execute it also shows the
  truth's best candidate, the regret (the truth's score of the choice minus the truth's best
  score) and the certificates checked against the truth.
- **The network**: the chain drawn as a graph. Each bus is labelled with its estimated voltage
  and each line with its resistance and estimated current. Each candidate's B4 hangs below its
  bus on a dashed line: green if admitted, grey if unresolved, red if rejected. The chosen one is
  gold and solid. Hovering a shape names it.
- **Action cards and the certified ranking**: each candidate's card, one row per entry:
  - the predicted value and its bound;
  - the truth's value;
  - the limit, and whether it holds over the bound and in the truth.

  Below each card are its score with its bound, the truth's score, and the prediction's error
  against the truth per channel group. Then come the pairs, each certified or inconclusive, and
  what the truth says about it.
- **The measured history**: the last second before the decision, per bus. The samples are points,
  the truth is a solid line and the fit through the samples is dashed. With currents measured, a
  second chart shows them.
- **Predicted against actual**: per candidate, the chosen one and the what-if, for the channel
  group the combo picks (bus voltages, DGU currents or line currents):
  - the truth up to the decision (solid) and the samples (points);
  - the model's prediction (dashed), in the band its posterior draws span;
  - after Execute, the truth's future (solid) over the prediction.

## The Go2 push lab

**The system.** MuJoCo's Unitree Go2 (the Menagerie's `unitree_go2`) stands on the world's flat
square. MuJoCo's floor and the model's are the same plane. A locomotion controller drives it: a
velocity-command trot that catches itself after a push (`go2_gait_controller`,
[MUJOCO.md](MUJOCO.md#the-stand-in-controller-go2_gait_controller)). The controller is
hand-written, and stands in for the paper's trained RL policy.

**The question** is the paper's single-decision command selection (Section 4.5, Appendix L.2,
Table 12). The Go2 trots on its nominal command, and at control step 75 (1.5 s) its body's velocity
changes sideways, as Isaac Lab's push sets it. At step 76 the lab decides once, from the measured
state alone: which command should the controller hold for the next 24 control steps (0.48 s)?
The nominal command then resumes for the rest of the 140-step episode.

There are nine candidates, the paper's labels scaled into the stand-in's command range:

| Candidate | Command |
|---|---|
| nominal | the running command |
| hold | (0, 0, 0) |
| forward | (0.5, 0, 0) |
| backward | (-0.4, 0, 0) |
| left | (0, 0.3, 0) |
| right | (0, -0.3, 0) |
| turn-left | (0, 0, 0.75) |
| turn-right | (0, 0, -0.75) |
| default stance | the stand pose held, with no gait |

Each command is (vx m/s, vy m/s, wz rad/s).

**The loop.**

1. **Measure.** MuJoCo's state at the decision is measured with seeded sensor noise: the joint
   encoders and rates, the base's orientation, spin, velocity and height.
2. **Forecast.** C-PHAST's floating Go2 forecasts each candidate over the hold:
   - the model is the Go2 as one port-Hamiltonian block, body and legs together;
   - its feet, and in the full model 42 points of its body, meet the floor through MuJoCo's soft
     contact law, as ports;
   - the joints have MuJoCo's armature and dry friction;
   - a clone of the controller, as it stood at the decision, runs every control step on the
     predicted observation, as the paper runs its frozen policy on predicted observations.
3. **Card and bound.** Each forecast's card holds:
   - the lowest base height and the largest roll or pitch;
   - the largest growth of the robot's energy and the sideways speed at the end;
   - the actuators' work, the energy dissipated and the books' largest residual.

   The bounds are sampled over the estimate's noise: the estimate and its draws, each forecast.
4. **Rank.** A candidate is admitted when its whole bound stays clear of the paper's failure
   predicate: base above 0.18 m, roll and pitch below 0.85 rad. The score is the largest roll or
   pitch: how near the candidate comes to failing, in the predicate's own units.
5. **Execute.** The choice runs in MuJoCo from the decision's snapshot, and so does every other
   candidate (the forced branches, the paper's Panel B). Each branch's survival is the paper's:
   control steps completed without failure, at most 140. The choice is executed once more on the
   robot that ran the run-up, to check it gives its forced branch's bits.

**The default run** (the lateral preset, seed 1, fast forecasts):

- **What MuJoCo does.** On its own, the nominal trot falls at step 94, inside the hold. So do
  forward (the same command), right and turn-right. Hold, backward, left and turn-left recover.
  Default stance falls at step 88.
- **What the ranking says.**
  - Left, hold, backward and turn-left are admitted.
  - Nominal, forward, right and turn-right are unresolved: their tilt bounds straddle the
    0.85 rad limit.
  - Default stance is rejected.
  - The outcome is inconclusive, because left's bound overlaps turn-left's.
- **What it executes.** Left, which tilts the least; MuJoCo ranks it first too, so the regret is
  0. Its survival is 140 of 140 steps, against 94 for the nominal continuation and for the fixed
  command (right), and 140 for the oracle.
- **The certificates.** All hold against MuJoCo: 8/8 orders and 5/5 feasibility verdicts.
  Executing the choice again on the run-up's robot gives its forced branch bit for bit.
- **How close the forecast is.**
  - Over the hold, its joints are within 27 to 55 mrad RMSE of MuJoCo's on the stepping
    branches, and 11 mrad on default stance. On the stepping branches the base height is within
    10 to 13 mm.
  - After the push the model rolls the robot less than MuJoCo does. Several cards' truths fall
    outside their bounds, and the card says so ("a bound missed the truth"), because the bounds
    sample the sensor noise, not the model's own error.
  - Even so, no certificate was wrong in this run, or in seeds 1 to 8.
- **The books.** The forecast's close to about 0.0015 J over the hold, MuJoCo's to 0.02 to
  0.08 J.

[PH_COMPOSE.md](PH_COMPOSE.md), "The Go2 lab: command selection", has the presets (lateral,
lateral-mild, opposite, frontal and hard) and the sweep the default was chosen from.

![The forecast before the execution: MuJoCo's Go2 waits at the decision, C-PHAST's forecast of left plays as the orange ghost](img/cphast-lab/go2_forecast.jpg)

*Before Execute. MuJoCo's Go2 is held at the decision, the push (red) just given, while C-PHAST's
forecast of the chosen command, left, plays over the hold (orange). The cards list the nine
commands' verdicts; the charts show C-PHAST's joints and its books, dashed.*

![After the execution: MuJoCo's Go2 recovering under left, the ghost beside it, the forecast drawn over MuJoCo's](img/cphast-lab/go2_executed.jpg)

*After Execute, at step 88. MuJoCo's Go2 recovering under left, with the forecast beside it. The
cards now show MuJoCo's scores and outcomes, and the charts MuJoCo's joints and its own energy
(`mjENBL_ENERGY`, solid) under C-PHAST's (dashed).*

**The windows.**

- **The decision**: the preset, the seed and the forecasts' speed. The fast forecasts use feet-only
  contacts and fewer draws; the full model adds the 42 body points.
  - Before a run: the two steps and the run's progress.
  - After a run: the scenario, the estimate's error against MuJoCo's state, the outcome and the
    choice.
  - After Execute: MuJoCo's least-tilting candidate, the regret, the certificates checked against
    MuJoCo, and Table 12's rows for this scenario. Those rows give the survival of the nominal
    continuation, of the paper's best fixed command (right), of C-PHAST's choice and of the
    outcome oracle (the longest-surviving branch).
- **The timeline**: the control step shown, with play and pause.
  - Before Execute, MuJoCo's Go2 (solid grey) waits at the decision, while C-PHAST's forecast of
    the picked candidate plays over the hold (the orange, see-through ghost).
  - After Execute, MuJoCo's branch plays to the episode's end, and the ghost runs beside it over
    the hold. The red bar is the push.
- **Action cards and the certified ranking**:
  - the nine candidates, each with its verdict, its score and bound, and after Execute MuJoCo's
    score and outcome (a row picks the candidate shown everywhere else);
  - the picked candidate's card;
  - the ranking pair by pair: row against column, `better` or `worse` where certified, `?` where
    the bounds overlap.
- **Predicted against MuJoCo**: for the picked candidate,
  - a leg's joint angles: the forecast dashed, MuJoCo's solid after Execute;
  - the base's height and tilt against the failure limits;
  - **the energy books per control step**: MuJoCo's own energy change (`mjENBL_ENERGY`, kinetic
    plus gravity) against the model's dH, and the work of the actuators, the contacts and the
    joints' losses, MuJoCo's against C-PHAST's;
  - each side's residual (energy change minus the work done, which is zero when the books close)
    and the totals over the hold.

## What it shows and what it does not

- **What it is for.** It is the C-PHAST decision loop run natively and end to end:
  - the state estimated from what is measured;
  - typed consequences (action cards) with bounds;
  - a ranking that certifies only what its bounds support, and abstains otherwise;
  - the choice executed in a truth the model did not write;
  - every certificate checked against that truth.
- **The laws are known, not learned.** The microgrid's DGU and line laws are the reference ones.
  The Go2's body, legs and contacts are derived from go2.xml and MuJoCo's documented contact
  parameters ([PH_COMPOSE.md](PH_COMPOSE.md), "The Go2 push study"). So the gaps the lab measures
  come from estimation (noise, unmeasured states), integration, and, on the Go2, the contact model
  against MuJoCo's solver. They do not come from a learned law's error. A learned law, such as a
  trained DGU (`cvc ph train-dgu`) or Shubham's Go2 leg checkpoints once they are exported as
  `cvc-ph-law/1`, would be scored the same way.
- **The Go2's controller is a stand-in.** It is a hand-written trot, not the paper's frozen Isaac
  Lab policy. So the survivals and Table 12's rows are for this controller and this scenario, not
  a reproduction of the paper's 20-scenario numbers. A trained policy drops in through
  `"cvc-legged-policy/1"` files ([LEGGED_POLICY.md](LEGGED_POLICY.md)).
- **The bounds are sampled, not proved.** They are taken over the estimate's posterior (the
  microgrid) or its noise (the Go2), plus the transition's numerical error. They hold for what was
  sampled. The analytic bounds of `query_bounds.h` (Prop. F.7 and F.8) need affine laws, and
  neither scene's laws are affine.
- **One decision per scene.** Each scene decides once and executes once; neither replans.
- **Everything is deterministic for a seed**, on any thread count. The Go2's chosen branch, run
  again on the robot that ran the run-up, reproduces its forced branch bit for bit (the decision
  window says so).
- **The run computes everything at once.** A run computes the truth for every candidate when it
  runs. The windows keep the truth back until Execute, so they show the loop in its order, not the
  order in which it was computed.

## From C++, the CLI and other documents

**The CLI** prints each run's report, or one JSON object per run:

```bash
cvc ph lab microgrid --seed 3                          # the honest preset
cvc ph lab microgrid --seed 3 --preset certifying      # every current measured too
cvc ph lab microgrid --seed 3 --measure dgu_currents --current-noise 0.002 --json --paths
cvc ph lab go2 <deps>/share/mujoco-menagerie/unitree_go2/scene.xml --seed 1 [--fast] [--json]
```

- A certificate the truth contradicts makes the CLI exit 1.
- `--paths` adds the network, the history and every candidate's futures to the JSON.
- The microgrid's other knobs are `--noise`, `--current-noise`, `--noise-floor`, `--peak-limit`
  and `--sigmas` (the posterior draws' spread).

**From C++:**

- `cvc::ph::run_microgrid_lab(microgrid_lab_preset("certifying", seed))` and
  `cvc::ph::run_go2_lab(go2_lab_preset("lateral", model))` return the whole run: the history,
  the estimate, each candidate's card, bounds, futures and truth, the ranking and the checks.
- `lab_json` and `go2_lab_json` write it out, and `lab_report` and `go2_lab_report` summarize it.
- The headers are [microgrid_lab.h](../inc/cvc/ph/microgrid_lab.h) and
  [go2_lab.h](../inc/cvc/ph/go2_lab.h).

**From another Ariadne document:** `install_ph_lab_intrinsics(app)` (arigl, ariglx and ari call
it) gives every document the runs as jobs ([lab_intrinsics.h](../inc/cvc/ph/lab_intrinsics.h)):

- `(ph.lab-microgrid-start {preset, seed} job)` and `(ph.lab-go2-start {preset, seed, fast} job)`
  publish `job.busy`, `status` and `progress`, and put the run's view on the data channel at
  `job.result`: texts, card rows, a canvas display list and chart subtrees, ready for
  `state-set-tree`.
- `(ph.lab-go2-pose data candidate step)` poses the Go2 at a control step.
- The windows are components: `cvc://components/ph/ph_microgrid_lab.ari` and `ph_go2_lab.ari`
  ([ph/INDEX.ari](../src/cvc/ariadne/components/ph/INDEX.ari)). Each document calls the
  component's step function from its `on_tick:`, as `cphast_lab.ari` does.

## Licence

libcvc is LGPL-2.1. The C-PHAST port follows the paper's equations. Its authors' permission to
license the port as LGPL-2.1 is still to be recorded on transfix/libcvc#1227. MuJoCo
(Apache-2.0) is a separately linked, optional backend ([MUJOCO.md](MUJOCO.md#licensing)). The
Go2's model and constants come from the MuJoCo Menagerie's `unitree_go2` (BSD-3-Clause,
Unitree), read at run time.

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

The lab runs in `arigl`, libcvc's native Ariadne host (VTK and ImGui). It also runs in `ari`, the
terminal host, without the 3D view. The Go2 scene needs a libcvc built with MuJoCo. Every
dependency comes from cvcpkg:

```bash
cvcpkg install boost pegtl yaml-cpp ftxui imgui sdl3 vtk joltphysics mujoco mujoco-menagerie \
    --prefix deps --config release --link shared
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=$PWD/deps \
    -DCVC_BUILD_CVCGL=ON -DCVC_BUILD_ARIGL=ON -DCVC_BUILD_ARI=ON -DCVC_WITH_MUJOCO=ON
ninja -C build arigl ari cvc
```

- Without `CVC_WITH_MUJOCO`, the microgrid lab works as before. The Go2 scene's run reports that
  it needs MuJoCo.
- Without cvcGL (`ari` alone), the windows, tables, canvas and charts draw in the terminal. The
  3D view is left out.

## Running it

```bash
build/bin/arigl examples/ariadne/documents/cphast_lab.ari      # a window
build/bin/ari run examples/ariadne/documents/cphast_lab.ari    # a terminal
build/bin/ari test examples/ariadne/documents/cphast_lab.ari   # the document's own tests
```

- The **Lab** menu switches between the two scenes.
- Each scene's first window holds the decision:
  - its preset and seed;
  - **1. Measure, estimate, predict, rank**, which starts a run in the background (the frame keeps
    drawing);
  - **2. Execute the choice**, which draws the truth over the prediction.
- `arigl ... --offscreen --frames N --png out.png` writes a still.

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

**The presets.**

| Preset | Measured | Noise | What happens over seeds 1 to 12 |
|---|---|---|---|
| **honest** (the default) | bus voltages | 5 mV | TODO |
| **certifying** | bus voltages and every current | 1 mV, 1 mA | TODO |

- The honest preset is the lab's default. From voltages alone, the hidden currents are known to
  about 50 to 100 mA. Most candidates' peak-current bounds therefore straddle the limit, and the
  lab abstains: it says it cannot tell, and executes nothing.
- The certifying preset measures a better-instrumented network, not the same one more kindly.
  With the currents measured, the estimate's error falls by more than an order of magnitude, the
  bounds shrink with it, and certified verdicts and orders appear.
- In both presets, no certificate the truth contradicts has been seen.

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

TODO

## From C++, the CLI and other documents

TODO

## Licence

libcvc is LGPL-2.1. The C-PHAST port follows the paper's equations. Its authors' permission to
license the port as LGPL-2.1 is still to be recorded on transfix/libcvc#1227. MuJoCo
(Apache-2.0) is a separately linked, optional backend ([MUJOCO.md](MUJOCO.md#licensing)). The
Go2's model and constants come from the MuJoCo Menagerie's `unitree_go2` (BSD-3-Clause,
Unitree), read at run time.

# Composed port-Hamiltonian systems (`cvc::ph` composition)

`cvc/ph/compose.h` joins port-Hamiltonian components through power-preserving ports and steps the
result. The method is C-PHAST, by Shubham Bhardwaj and Chandrajit Bajaj (UT Austin, CVC). The
port-Hamiltonian interconnection it builds on is classical: van der Schaft and Jeltsema,
*Port-Hamiltonian Systems Theory: An Introductory Overview* (2014). The plan and the mapping to
the C-PHAST paper are in [roadmap/PH-COMPOSE-ROADMAP.md](roadmap/PH-COMPOSE-ROADMAP.md).

## The model

A component (`block_law`) has a state `x`, an energy `H(x)`, a lossless structure `J = -J^T`, a
dissipation `R = R^T >= 0`, coupling ports `B` and external inputs `G`:

```
dx/dt = (J - R) e + B u_hat + G u,     e = grad H,     y_hat = B^T e
```

A `composite` stacks components and pairs their coupling ports by a skew matrix `C` (the
pairing), so that `u_hat = -C y_hat`. The pairing does no net work, which gives the power balance:

```
dH/dt = -e . R e  +  e . G u          (loss, then the external inputs' power)
```

Two laws are built in:

- `linear_law` is `H = 1/2 x^T Q x` with constant `J`, `R`, `B`, `G`. Use it for transmission
  lines, linear circuits and other linear-quadratic components.
- `canonical_law` is the canonical mechanical form. The state is `x = (q, p)`, with
  `H = V(q) + 1/2 p . M(q)^-1 p` and `R = diag(0, D(q))`:
  - `V` is a quadratic, optionally plus a scaled MLP;
  - `M` and `D` are diagonal: constants, or `softplus(MLP(q)) + min`.

  An electrical DGU is `n = 1`: `q` is the capacitor charge and `p` the inductor flux, so the
  efforts are the capacitor voltage and the inductor current.

## Stepping

`step(s, opts, u, x)` advances one step of `opts.dt`, with `u` held over it. The schemes:

| `scheme` | what it does |
| --- | --- |
| `split` (default) | `substeps` repetitions of: coupling half-step, each block's local step, coupling half-step. A local step is kick, damp, conserve, damp, kick. The coupling half-step is `euler`, `midpoint` or `cayley` (`opts.coupling`). |
| `rk4` | classical RK4 on the whole composed field (a reference) |
| `implicit_midpoint` | implicit midpoint on the whole field, by Picard iteration (a reference) |

Notes on the split step:

- Euler coupling makes the step first order; midpoint and Cayley coupling make it second order.
- `cayley` is the implicit midpoint of the coupling subflow, solved by Newton. For momentum ports
  (zero in the `q` rows, as every mechanical port is) the subflow holds `q` and is linear in `p`,
  and this is Algorithm 2's Cayley map: each half-step keeps its frozen-position kinetic energy
  `p . M(q)^-1 p` to rounding.
- When every block gives a frozen view (`block_law::freeze`; every law here does), the Cayley step
  solves on the active coordinates alone. The maps are evaluated once per half-step, and the
  Jacobian is analytic: the blocks' effort Jacobians through the pairing, the gated dampers and
  the frictions. With `opts.frozen_coupling` off it is the finite-difference solve on the whole
  state, the reference it is tested against (to rounding on the Go2 and on random systems). On
  the Go2 with 46 contacts that is 480 s against 2 to 5 s for a 0.48 s forecast.
- Both solves backtrack, halving the step until the residual falls. A stiff friction's cone (a
  stick region of millimetres a second) otherwise makes the full Newton step overshoot across its
  kink, and the iteration cycles. When Newton still stalls, each solve continues in the stage's
  length: it solves the stage at `tau / 2^k` and doubles back up, from `k` = 4, 8 or 12.
- A stage the frozen solve leaves unsolved is solved again by the reference. At a kink (a
  friction's cone, a unilateral damper's clamp) the analytic Jacobian is one-sided and may not
  step across, and the reference's central differences can. A stage neither solves counts in
  `step_stats::unsolved_stages` and sets `converged` false (as a Picard solve at its cap sets
  `capped`), and a residual that is not a number never counts as solved.
- `opts.order` places the inputs:
  - `coupling_outside` (the default; phast's typed composition API): the kicks sit inside each
    block's local step;
  - `inputs_outside` (Algorithm 2): every block's input kick, then the coupling, the local steps
    without inputs, the coupling, the kicks;
  - `inputs_with_coupling`: the inputs join the coupling's subflow (`f_c + G u`, by the coupling's
    scheme) around local steps without inputs. A stiff coupling that balances an input needs it
    ("Mechanics" below).
- `canonical_law` conserves by implicit midpoint (Picard: at most `solve.max_iter` iterations,
  stopping when no coordinate moves by `solve.tol`). With a constant mass it can use leapfrog
  instead.

`rollout(s, opts, x0, u, steps)` returns the states, each step's `step_stats` (Picard
iterations, convergence) and its books.

## The books

Every step's energy accounting is a `books` record, the same `dyn_ph_books` the vehicle plants
keep. It holds the energy change `dH`, the external inputs' work `supplied` and the loss
`dissipated` (both by the trapezoid rule over the step), and the integrator's own `residual`:

```
dH = supplied - dissipated + residual
```

The residual is not zero for any of these schemes:

- per step it is O(dt^2) with Euler coupling and O(dt^3) with midpoint coupling;
- for a quadratic `H`, the whole-field implicit midpoint closes the midpoint-rule books
  (`step_books_midpoint`) to its solver tolerance.

`step(s, opts, u, x, &ledger)` gives the step's own books instead (`step_ledger`):

- `supplied`: each kick's energy change and, in a port subflow with the inputs, the inputs' power;
- `block_loss`: each damping stage's energy loss;
- `port_loss`: the port dampers' and frictions' loss.

A coupling stage books its loss and its inputs' power at one point: the stage's endpoints' mean
for Cayley (its own midpoint) and for explicit midpoint (not that scheme's predicted midpoint),
the start for Euler (that scheme's own point).

With Cayley coupling and quadratic storage these are exactly what the stages did. The ledger's
residual is then the conservative stages' error and the coupling's on non-quadratic storage (a
soft contact). Euler's and explicit midpoint's books are first-order and endpoint-mean quadratures
of their stages, and the residual carries their error too. Stiff
dampers, whose work the trapezoid over a step's endpoints misses by joules, are booked as they
acted. The standing Go2 on MuJoCo's friction closes its ledger to 1e-7 J of every 3 J moved.

`check_balance` tests the power balance at a state. `check_balance_random` tests it at random
states.

## States from physical quantities

`storage_from_efforts(s, e)` finds the state whose efforts are `e`, in the readout's order: a
DGU's voltage and current, a line's current. It works block by block, by Newton with a
central-difference Jacobian, capping each update at 2 in the infinity norm, for at most 30
iterations, to a residual of 1e-9. It reports whether it converged, the iterations and the
residual.

`assign_state(now, x_now, candidate, added)` gives a candidate its start. Each candidate block
named as a block of the actual system keeps that block's state. Every other block takes its state
from `added`, by name.

## DC microgrids

`cvc/ph/microgrid.h` builds DC networks from `composite` pieces:

- `linear_dgu(C, L, R)`, `nonlinear_dgu(charge, L, R)` and `reference_dgu()`. A DGU's state is
  its capacitor charge and inductor flux; its inputs are the current injected at its bus (minus
  its load) and its source voltage; its one port is its bus voltage. The reference DGU has
  `q = 2.2 (v + v^3 / 3)` C, `L = 1.8` H and `R = 1.2` ohm.
- `rl_line(R, L)`.
- `make_microgrid(dgu, buses, lines)` names the blocks `dgu0..` and `line0..` and wires them by
  the lines' incidence (`{from, to}`: from is the sending bus).
- `physical_state(g, x)`, `peak_line_current(g, x)`, and `compare_trajectories(g, a, b)`, which
  gives voltage, DGU-current and line-current RMSE and the peak line-current error.

**The candidate study** (`ph_microgrid_test`) runs 16 episodes:

1. A four-DGU chain of reference DGUs (lines 0.3 / 0.4 / 0.5 ohm, 0.8 H) starts from a sampled
   physical state: bus voltage 0.5-1.3 V, DGU current -0.25-0.35 A, line current -0.1-0.1 A,
   loads 0.05-0.2 A, sources 0.9-1.2 V.
2. It runs for one second.
3. The same DGU law and a 0.4 ohm / 0.8 H line are added at bus 0 or at bus 2, with the added
   blocks' states supplied.
4. Each candidate runs 200 steps of 0.01 s against RK4 at dt / 16.

The laws are known, so these errors are the transition's own. Averaged over the 32 trajectories:

| coupling | voltage RMSE | DGU current RMSE | line current RMSE | peak line current error | orderings by peak |
| --- | --- | --- | --- | --- | --- |
| Euler | 7.9e-5 V | 2.0e-5 A | 2.0e-4 A | 2.4e-4 A | 16 / 16 |
| midpoint | 5.1e-7 V | 7.1e-7 A | 2.9e-7 A | 5.7e-8 A | 16 / 16 |

The worst single-step energy residual is 1.2e-5 J with Euler coupling and 1.7e-7 J with
midpoint coupling.

## Queries

`cvc/ph/query.h` compares proposed changes before they are made, with every law fixed.

1. **The present state from a measured history.** `fit_history(s, h, o)` fits the readout
   (efforts) at the start of a window, `prior_mean + prior_scale xi`, to the measured channels.
   - It maps xi to a state through `storage_from_efforts` and runs the window's inputs through
     the transition.
   - The objective is the misfit weighted by `1 / max(noise, noise_floor)` (a channel's own
     `channel_noise` in place of `noise`, when given), plus `|xi|^2`. It is
     minimized by Levenberg-Marquardt from `xi = 0`, with a central-difference Jacobian and at most
     `max_evals` residual evaluations.
   - It reports success, optimality (`|J^T r|_inf`), the data Jacobian's rank, and a Laplace
     posterior. `admitted(state_dim)` requires success, optimality `<= 1e-4` and full rank.
   - `posterior_states` draws states at the query time from that posterior.
2. **Each candidate's start:** `assign_state` (above).
3. **Consequences:** `consequences(s, rollout, u)` gives each step's readout, stored energy, loss
   and external powers, and the step's work, loss and residual.
4. **Cards and the ranking.**
   - `make_card` summarizes a candidate. Each line is a `max_abs`, `min`, `max` or `final_value`
     of some readout channels, or the `total_loss`, `total_work` or `max_residual` of its books.
   - `rank_candidates(cards, bounds, limits, objective)` admits a candidate when every limit holds
     with its error bound added (`g + dg <= 0`), and rejects it when one fails with the bound
     subtracted.
   - It scores `J = sum_k w_k value_k / scale_k` with bound `dJ`, and orders `a` before `b` only
     when `J(a) + dJ(a) < J(b) - dJ(b)`.
   - The outcome is `certified` (the best admitted candidate beats every one not rejected),
     `inconclusive`, or `abstain` (nothing admitted). A certified best is within `2 max dJ` of the
     admitted set's best.
   - `sampled_bounds` gives sampled bounds: an ensemble of starts and laws, plus the transition's
     own error against RK4. They are evidence for what was sampled, not a proof.

`microgrid.h` gives a network's channels (`voltage_channels`, `dgu_current_channels`,
`line_current_channels`) and the electrical studies' prior (`microgrid_prior`: 1 +- 0.4 V,
0.1 +- 0.3 A, 0 +- 0.2 A).

**Measured** (`ph_query_test`, the four-DGU chain of reference DGUs, one second of bus voltages
sampled every 0.05 s, the truth from RK4 at dt / 16):

| forecast from the fitted state | voltage RMSE | DGU current RMSE | line current RMSE |
| --- | --- | --- | --- |
| 0.5 s | 0.29 mV | 26 mA | 22 mA |
| 2 s | 0.74 mV | 18 mA | 15 mA |
| C-PHAST's Table 8, numerical history estimate, 0.5 s | 0.36 mV | 26 mA | 25 mA |
| the same, 2 s | 1.0 mV | 18 mA | 18 mA |

The paper's networks are five-DGU chains, stars and cycles, and its DGU laws are learned, so the
match is in magnitude, not to the digit. Further results:

- A three-DGU tree is fully determined by its voltages. A symmetric cycle (equal line decay
  rates) loses one rank, a current circulating round it, and its estimate is not admitted.
- In the candidate query (a fifth DGU at bus 0 or at bus 2, limit 0.5 A on the peak line current,
  then the lowest loss), estimating from voltages alone picked the physical best in 2 of 4
  episodes, because the candidates' losses differ by less than the hidden currents' error. It
  certified none.
- Measuring the full state, it picked the best in 4 of 4 and certified 1.
- No certificate was wrong.

### Query files

A whole query can be one JSON file, format `cvc-ph-query/1` (query_io.h): the actual `system` (a
`cvc-ph-system/1` path, relative to the file, or inline), the frozen `step` (`dt`, `substeps`,
`scheme`), the measured `history` (`inputs` per step, or one `input` held for `steps`; the
`sample_steps`, the readout `channels` and one row of `samples` per sample step), the `fit`
(`space`, `prior_mean`, `prior_scale`, `noise`, optionally `channel_noise`, one standard deviation
per measured channel in place of `noise`, `noise_floor`, `max_evals`, `max_optimality`), the
`candidates` (each a `name`, an optional `system`, the `added` blocks' states by name, and its
`inputs`, one row held or one per step), the horizon `steps`, the `card` entries (`name`, `kind`,
`channels`), the `limits` (`entry`, `bound`, `upper`), the `objective` (`entries`, `weights`,
`scales`) and the `bounds` (`kind` sampled or none, `draws`, `seed`, `sigmas`, `refine`).
`run_query` runs the four steps on it exactly as calling them directly does (ph_query_io_test
checks the ranking on the four-DGU chain), and `query_report` / `query_report_json` print the fit,
each card with its bounds and the ranking pair by pair. `run_query` abstains (no best, no order,
and `abstained` says why) when the fit's estimate is not admitted, or when sampled bounds hold no
posterior draw, since such bounds leave out the estimate's error. With `bounds` kind none every
bound is zero, and the reports call an order "nominal", not certified. The reader rejects unknown
and repeated keys, wrong types, non-finite numbers, out-of-range counts, sampled bounds with no
draws and wrong lengths, naming the key. A `cvc ph query` subcommand over it is still to do.

### Analytic bounds

`query_bounds.h` gives bounds that hold over a whole start box, not only for the draws, when the
system is affine (linear laws through the frozen transition). The start is
`x0(v) = center + D v`, `v` in `[-1, 1]^m` (`box_from_radii`, or `box_from_fit` from the fit's
Laplace posterior). Then:

- `analytic_bounds` returns the same `card_bounds` as `sampled_bounds`: each readout channel is
  affine in `v`, so it lies in its nominal value plus or minus the sum of `|T_ij|`; the loss, work
  and residual are quadratic, enclosed by the monomial enclosure (Eq. 198).
- `analytic_score_differences` is Proposition F.8: with a quadratic score (energy totals only),
  `J_a - J_b` is enclosed from the subtracted coefficients over the shared box, keeping the
  rewiring term. `certify_differences` orders a ranking's pairs with them (Eq. 200, 201). The
  differences cover the model only: when the ranking's bounds include mismatch or refine terms,
  pass each candidate's `model_error` so both intervals enclose the same quantity; without it the
  certificate holds for the model alone. On the linear four-DGU chain with a 0.02 box, 7 candidates (one rewired): the separate intervals order
  0 of 21 pairs, the paired differences 16.
- `blockwise_bounds` is Proposition F.7: `b_{k+1} = P b_k + d` per block, with the caller's model
  defect `d`, for readout entries.

A nonlinear law, a non-quadratic score or a misshaped box throws. Not covered: the transition's
error against the continuous flow and law mismatch (add `sampled_bounds`' terms, or `d`), outward
rounding, and intersample values.

## The microgrid lab

`cvc/ph/microgrid_lab.h` runs the C-PHAST lab loop (roadmap Phase 6) on the DC microgrid, the
physics-free scene. The truth is the four-DGU chain with the reference DGU law, integrated
finely (RK4 at `dt / 16`); the model is the split step at `dt` with the same laws. A run
(`run_microgrid_lab`, a `microgrid_lab_scenario`: seed, voltage noise, window, horizon,
candidate buses, the peak line-current limit):

1. measures the truth's bus voltages over one second, with seeded Gaussian noise (and, with
   `measure` dgu_currents or all_currents, the DGUs' or every current too, with `current_noise`
   from a stream of its own, so a seed's voltages and added DGU stay the same), and estimates the
   present state with `fit_history` (each channel weighted by its own noise, `channel_noise`);
2. rolls out each candidate (the same DGU and a 0.4 ohm line added at bus 0 or bus 2) in the
   model, cards it (peak line current, voltage range, loss, work), bounds the card with
   `sampled_bounds` (starts from the fit's posterior at 2 sigma, plus the transition's error
   against RK4 at `dt / 8`), and ranks the candidates: the peak line current under the limit,
   then the lowest loss;
3. executes the ranking's best in the truth, from the true state, and runs every other
   candidate there too, for evaluation;
4. reports predicted against actual per channel group (RMSE and peak error of the bus
   voltages, DGU currents and line currents), whether each certified pairwise order and each
   certified feasibility verdict holds in the truth, the choice's true regret, and the model's
   per-step books (loss, work, residual) against the truth's summed over its substeps.

`lab_report` prints it; `lab_json` gives one JSON object, with `paths` the network, the measured
history (the samples, the truth and the fit through them) and each candidate's futures too (the
model's from the estimate, the envelope of its posterior draws, and the truth's). As `run_query`
does, the lab abstains, with the reason in `abstained`, when the estimate is not admitted or the
bounds hold no posterior draw. A certificate that the truth contradicts is a failure: `cvc ph
lab microgrid` exits 1, and `ph_lab_test` checks that none occurs over several seeds.

Two presets (`microgrid_lab_preset`) differ only in what is measured. Over seeds 1 to 12:

- `honest`, the defaults: voltages alone, at 5 mV. The hidden currents are known to 36 to
  108 mA, the peak bounds span ±0.09 to 0.39 A, and the lab abstains 9 times and is
  inconclusive 3 times (0 certified orders, 8 certified feasibility verdicts).
- `certifying`: every current measured too, at 5 mA. The currents are then known to 1 to 2 mA
  and the peak bounds to ±2 to 6 mA. The lab certifies 5 times, is inconclusive 3 times (losses
  1 mJ apart) and abstains 4 times (both candidates certified to break the limit, as they do):
  8 certified orders and all 24 feasibility verdicts, the 8 choices the truth's best.

No certificate was wrong in either. The C-PHAST lab's Ariadne application draws all of it
([CPHAST_LAB.md](CPHAST_LAB.md)); `ph.lab-microgrid` runs it from a document
(`cvc/ph/lab_intrinsics.h`).

## Training

`cvc/ph/train.h` fits a component law's parameters natively, with gradients from the tape in
`cvc/ph/ad.h`.

- **The tape.** A reverse-mode tape owned by the caller; one tape per thread when the gradient is
  split across threads. A `var` with no tape is a constant and records nothing.
- **The law over the tape.** `canonical_t<T>` is `canonical_law`'s arithmetic written over a
  scalar type. With `double` it is the runtime law's step to rounding. With `ad::var` one backward
  sweep differentiates the loss through the potential's and the mass's input derivatives and
  through the implicit midpoint's Picard iterations.
- **The parameters.** `trainable_parameters` and `with_parameters` flatten and restore a spec's
  trainable parameters: K's upper triangle, the centre, every net's weights and biases, and the
  constant mass and damping where there is no net. `v_scale` and the floors stay fixed.

The isolated-DGU calibration follows the electrical studies:

1. `make_dgu_dataset` simulates a reference DGU law (RK4 at dt / 16) from capacitor voltages in
   [-1.5, 1.5] V and fluxes in [-1, 1] Wb, under 0.1 A in and a 1 V source. Every sample is fully
   observed: `(q, phi, V_src, V_src - R i, v, -i)`.
2. `fit_linear_dgu` fits C, L and R by least squares; `linear_dgu_spec` is that fitted-linear
   control.
3. `warm_start_dgu` builds the trained family at those values:
   - `V(q) = 1/2 q^2 / C + v_net(q)`, with v_net's last layer at zero;
   - `M(q) = softplus(m_net(q)) + 0.01`;
   - `D(q) = softplus(d_net(q)) + 0.001`, each net's last bias set to give L and R.
4. `dgu_loss` gives the constraint loss (current balance, the resistive relation and the
   capacitor-node voltage at the measured state) and the one-step loss (the six channels after
   `LocalStep(dt, 2)`), weighted `1, 0.01, 1e-8 |theta|^2`, with their gradient.
5. `train_dgu` runs Adam over random batches, optionally after constraint-only updates (the
   staged schedule).
6. `evaluate_dgu` scores a law on held-out open-loop rollouts: capacitor-voltage and
   inductor-current RMSE.

`cvc ph train-dgu <out>` runs the whole calibration and writes the trained law;
`pycvc.ph_train_dgu(...)` returns it with its scores.

**Measured** with the paper's protocol (`cvc ph train-dgu` defaults: 32 training runs of 200
transitions, 16 held-out runs of 500 (5 s), a family of 2,405 parameters, batch 128, Adam
1e-4, 12 threads), held-out capacitor-voltage / inductor-current RMSE:

| law | voltage RMSE | current RMSE | training |
| --- | --- | --- | --- |
| fitted linear | 107.3 mV | 57.6 mA | none |
| combined loss, 100,000 updates | 0.359 mV | 0.171 mA | 73 min |
| constraint-first, 25,000 + 75,000 updates | 0.355 mV | 0.168 mA | 63 min |
| C-PHAST's Table 3, five fits: median (range) | 1.2 mV (0.13-3.2) | 0.74 mA (0.05-1.9) | |

This is one fit, against the paper's five, so it lies within the paper's range rather than
reproducing its spread. As in the paper, the two schedules differ little (about 1%). The
constraint-first law is `src/cvc/tests/data/ph_dgu_trained.json`; `ph_train_test` holds it to
its score.

## Mechanics

`cvc/ph/mechanical.h` holds C-PHAST's mechanical components. A mechanical block is a
`canonical_law` with momentum ports, `B = [0; B_p(q)]`.

**Attachment points (Eq. 49).** A `serial_chain` is a point carried by revolute joints, one per
configuration coordinate: joint `i` sits at `offset[i]` in the previous joint's frame and turns
about `axis[i]`. That is MuJoCo's body tree for a hinge chain without body rotations. A law's
`port_points` and `input_points` add one column per chosen component (x, y, z): zero in the `q`
rows and `(dr/dq)^T` in the `p` rows. A force `F` at the point enters as the torque
`(dr/dq)^T F`, and the port's output is the point's velocity, so `F . rdot = tau . qdot`.
`canonical_spec::cosine` adds a pendulum's gravity, `sum_i a_i (1 - cos q_i)`.

**Contact as a port.** A `contact_law` is the storage of a compliant one-sided contact: one
coordinate `s` (the compression), `H = k/2 [s]_+^2`, one port whose output is the force
`k [s]_+`. Its loss is a damper on the foot's port, `composite::connect_damper(block, port, c,
gate)`. That is a resistive termination `u_hat -= c [s]_+ y_hat` (Hunt-Crossley: zero at
touchdown), booked as loss. `attach_contact` adds both and pairs them so that `ds/dt = -v`.
`composite::connect_friction` adds friction on two tangential ports, gated by a contact: a damper
`-c g v` while that lies within the cone `|f| <= mu f_n`, and `-mu f_n v / |v|` (sliding) past
it, with `g` and `f_n` the contact's gate and normal force. It is the shape of MuJoCo's contact
friction ("Contact with the floor").

**The arm (Section 4.4, Appendix K.1).**
- `arm_dataset` runs phast's planar-arm simulator in its interconnection setting:
  - homogeneous joints (inertia 1, damping 0.1) with gravity `9.81 (1 - cos q)`;
  - soft joint limits at +/-2.5;
  - the hidden skew coupling `C_true = chain / sqrt(n)`;
  - sinusoidal torques.
- `arm_joint` is the KNOWN per-joint law, and `arm_system` stacks `n` of them under a skew
  coupling.
- `count_coupling` is Eq. 208: `C_hat(s) = (U - U^T)_{1:s,1:s} / sqrt(s)`.
- `fit_arm_coupling` fits the skew entries at the training count by Levenberg-Marquardt on
  takeover residuals. It holds the observed window starts through each round.
- `arm_transition` is Algorithm 2: inputs outside, Cayley coupling, leapfrog.

The simulator recomputes `qdot` from the positions after its closing coupling half-step, as
phast does. That discards the half-step, so the coupling acts for half of each step. The data
therefore carry `C_true / 2`, and that is what the fit recovers: 0.245-0.250 against 0.25.

**The state from positions (Appendix A.3).** `observe` takes `L_h` joint-position frames and the
inputs between them:
- `finite_difference`: Eq. 65 without phast's learned TCN residual (Eq. 66, not ported), then
  `canonicalize` (`p = M(q) qdot`);
- `window_fit`: `fit_history` in state space (`fit_space::state`, query.h). It fits the window's
  start through the frozen transition to every frame and runs it to the last one. This is the
  model's own estimate and needs no training.

`takeover` then rolls the latent state out open loop under the supplied inputs (Eq. 67), and
`takeover_mse` scores joint positions.

**Measured** (Table 10's protocol: the coupling fitted at N = 4 on 200 trajectories of 200 steps,
then the same model at each N on 20 test trajectories, 5 observed frames and 50 predicted steps;
three data seeds, mean and population standard deviation):

| N | no coupling | fitted, window fit | fitted, finite differences | the paper, KNOWN |
| --- | --- | --- | --- | --- |
| 2 | 2.87e-3 ± 4.8e-4 | 2.80e-5 ± 2.3e-6 | 1.20e-4 ± 8.2e-6 | 0.0029 ± 0.0001 |
| 3 | 3.25e-3 ± 2.1e-4 | 2.47e-5 ± 1.4e-6 | 1.29e-4 ± 5.9e-6 | 0.0021 ± 0.0000 |
| 4 | 2.03e-3 ± 3.8e-4 | 2.22e-5 ± 1.5e-6 | 1.17e-4 ± 1.2e-5 | 0.0017 ± 0.0000 |
| 5 | 1.59e-3 ± 1.2e-4 | 4.03e-4 ± 8.8e-5 | 4.88e-4 ± 9.3e-5 | 0.0016 ± 0.0000 |
| 6 | 1.51e-3 ± 7.0e-5 | 5.74e-4 ± 3.5e-5 | 6.53e-4 ± 4.9e-5 | 0.0018 ± 0.0000 |
| 8 | 1.21e-3 ± 2.2e-4 | 7.05e-4 ± 6.7e-5 | 7.87e-4 ± 9.0e-5 | 0.0014 ± 0.0000 |

`cvc ph arm` with its defaults and `--data-seed 1, 2, 3` (`--observer fd` for the fourth column)
made these, at about 40 s a fit on one core. The paper's spread is over training seeds; this one
is over data seeds, from this library's generator.

- At N <= 4 the fitted coupling covers every pair of joints. There the model with the window fit
  is 60 to 75 times more accurate than the paper's KNOWN row.
- At N > 4 the pairs beyond the training block have no coupling (their entries in `U` got no
  data), and the trained ones scale by `sqrt(4 / N)`. That is the limit the paper describes for
  this dense rule. The error grows to 2 to 4 times below the paper's.
- With no coupling at all, the known joints alone score at the paper's level.
- The paper's KNOWN model observes with a learned TCN (about 13,000 parameters). Here the
  observer is the model itself, and the only trained parameters are the six coupling entries.
- Finite differences lag the velocity by about half a step. That costs a factor of 4 to 5 at
  N <= 4.

**The Go2's legs.**
- `go2_foot(leg)` is a foot's chain from the Menagerie's `go2.xml`: hip abduction about x, thigh
  and calf about y, the foot geom's centre. `Go2FeetMatchMujoco` checks it against MuJoCo's own
  forward kinematics when built with MuJoCo.
- `go2_leg_inertia` is the diagonal of a leg's joint-space inertia (base fixed), from the bodies'
  inertials and the joints' armature.
- `go2_leg_law` is a leg as one block:
  - the masses are that diagonal at the home pose;
  - the joint damping is 2 N m s/rad;
  - the ports are the foot's x, y and z;
  - the inputs are the three joint torques, then a force at the foot.

**Measured, contact and the step's order.** A front-left leg on a fixed hip, loaded by 20 N
down at the foot, drops 2 cm onto ground with k = 2e4 N/m and Hunt-Crossley damping 2e5:

| order | the ground carries | books' residual / work (dt 5e-4, 2.5e-4) | joints' drift, last second |
| --- | --- | --- | --- |
| `inputs_outside` (Algorithm 2) | 20.0009 N | 2.9%, 0.74% | 8e-4 rad, 2e-4 rad |
| `inputs_with_coupling` | 20.0000 N | 0.036%, 0.004% | 0 |

With the inputs outside, the load's kick and the contact's reaction land in different substeps.
Inside every step the kick leaves the foot a velocity of about 4 mm/s, and the contact's damper
dissipates it. The endpoint books never see that loss, so it goes to their residual, and the leg
creeps. Both shrink as `dt^2`. With the inputs in the port subflow, the implicit midpoint
balances the load and the contact together: the leg stops and the books close. This is the
remark after the paper's Algorithm 2 (a second-order port-subflow solver for forces the subflow
changes).

## Floating base

`cvc/ph/floating.h` is a free rigid body carrying limbs of revolute joints: the Go2's body and
legs (`go2_body_law`, from `go2.xml`), or any robot of that shape.

**One block, not five.** A leg's kinetic energy depends on the body's velocity as well as its own
joints', so the energy of a body with legs does not split into a body term and four leg terms (the
paper's assumption A5). The paper's own Go2 recovery runtime approximates that with a learned
skew coupling between a body block and leg blocks. Here the floating base is one block whose
energy is the sum of its bodies' energies, which A.1.2 allows ("those energies can depend on
several joints"). It is built from a free body and its limbs joined at their mounts. Everything
else attaches through ports: contact and loads at the feet, torques and pushes as inputs.

**State and structure.** `x = (r, quat, q, mu)`: the body frame's position (world), its rotation
(a quaternion at any scale), the joint angles, and the momenta conjugate to the body's twist and
the joint rates, `mu = M(q) v` with `v = (v_b, w_b, qdot)` in body axes. The energy is
`H = 1/2 mu . M(q)^-1 mu + g sum_k m_k z_k`. The structure is the Hamel form on SE(3): the
kinematics of `r` and `quat`, a Lie-Poisson block on the body's momenta
(`dP = P x w + F`, `dL = L x w + P x v + T`), and `dp_j = dT/dq_j - dV/dq_j`. It is skew, so the
power balance holds as for any block; `R` is the joints' damping.

- `M(q)` is assembled as the composite-rigid-body algorithm does it.
- The kinetic part of `dH/dq_j` is `h_j . [V_parent(j), S_j]`: the momentum of the links joint `j`
  carries, against the se(3) bracket of its parent's twist with its own unit twist.
- `acceleration()` is `M^-1 (dmu/dt - dM/dt v)`, with `dM/dt` by forward-mode differentiation.
  `floating_qacc` gives it in MuJoCo's coordinates.
- `damp` is the joints' damping by the Cayley step with `q` frozen. `conserve` is the implicit
  midpoint of the lossless field by Picard, which keeps `|quat|` to the solve's tolerance.

**Ports and inputs.** Each limb's end point is a port (force in, velocity out, world axes), zero
in the configuration rows, so Algorithm 2's Cayley coupling and the contacts work on it as on a
fixed leg's foot. With a radius, the end point is a foot sphere's centre and the port is the
calf's material point at the sphere's bottom: a foot that rolls moves its port only as far as it
slides. The inputs are the joint torques, a wrench on the body (MuJoCo's `xfrc_applied`), a force
at each foot, and, optionally, a generalized force in MuJoCo's coordinates (its constraint forces
played back).

**Dry friction and body points.**

- A limb's joints can carry dry friction (MuJoCo's frictionloss): a damper of slope
  `friction_damping` that saturates at `frictionloss`. In `R` it is the torque over the rate, and
  `damp` solves the implicit midpoint with it as a convex minimization: Newton on a piecewise
  quadratic (Huber) objective, each step taken to the objective's exact minimum along it. It
  never gains energy, and on random Go2 states it converges in 1 to 3 iterations at the study's
  step and in under 25 anywhere tried: tau from 1e-4 to 0.5 s, slopes from 1e-310 to 1e12 times
  go2.xml's, joints without dry friction mixed in. A slope so stiff that the band `f / c` falls
  below the rates' rounding (about 1e14 times go2.xml's and up) is beyond it.
  `go2_body_options::dry_friction`
  gives go2.xml's 0.2 N m with MuJoCo's slope: `(dmin / (1 - dmin)) B / invweight0`, which is
  33.1, 33.2 and 11.9 N m s/rad for hip, thigh and calf.
- `floating_spec::points` adds ports anywhere on the robot: on the body, or on any joint's link,
  optionally a sphere's lowest point. `go2_body_options::body_contacts` adds the 42 points where a
  fallen Go2 meets the floor (`go2_body_points`).

**Measured** (`ph_floating_test`; the MuJoCo checks run in CI's MuJoCo lane):

- 100 random poses anywhere in the joints' ranges, with random velocities and torques, against
  MuJoCo 4.0.0's Go2: `M(q)` to 8.7e-15 (relative), the accelerations to 5.0e-12 (MuJoCo's
  `qacc_smooth`, the free-joint dynamics; the largest is 2.5e3), the energy to 3.4e-13 J.
- 0.2 s rollouts from random stance states under held torques, against MuJoCo's RK4 at 50 us:
  RK4 on the floating base's field at 1 ms agrees to 2.3e-10 (rad and m); Algorithm 2's split
  step at 2 and 1 ms to 9.8e-4 and 2.4e-4, second order.
- Free flight (no gravity, no damping) for 0.4 s at 1 ms: the world-frame momentum and angular
  momentum drift by 1.7e-5, the energy by 1.9e-6 J of 71 J, `|quat|^2` by 1.7e-15.

## Contact with the floor

`soft_contact_law` is a one-sided contact that behaves as MuJoCo's soft contacts do. Its force
is `f(s) = k r d(r)^2 / (1 - d(r))`, with `r = s - offset` and `d` MuJoCo's impedance curve
(`solimp`; MuJoCo clips its `dmin`, `dmax` and `midpoint` to [1e-4, 0.9999] before drawing the
curve, and holds it flat at the mean of `dmin` and `dmax` when they meet or the width is below
1e-15; so does the law). Its energy is the force's integral, by globally adaptive Gauss-Legendre
with a cap of 400 parts, a floor at rounding, and breakpoints into a steep curve's layer at the
midpoint: about 2 to 7 us a call on the Go2's curves, and at most about 0.15 ms on the hardest
curves `ph_go2_push_test` tries (powers up to 10000, a width far below the margin).

- **Why that law.** A MuJoCo constraint row asks for the acceleration `a_ref = -B v - K d r` and is
  regularized by `R = (1 - d) / d A`, `A` the contact's inverse apparent mass. At rest that gives
  the force `d^2 / (1 - d) K r / A`: this law with `k = K / A`. It damps with `d / (1 - d) B / A`.
- **Its gate.** The law's `gate()` (a hook on `block_law` that a port damper or friction reads) is
  `d / (1 - d)`. A damper of `B / A` on its normal port, and a friction of `impratio` times that on
  the tangential ones, then damp as MuJoCo's do.
- **Constants from MuJoCo's own.** `mujoco_contact` builds the options from a pair's `solref`,
  `solimp`, margin (the force starts that far above the floor), impratio and friction. MuJoCo takes
  `A` from the bodies' `invweight0` at qpos0, and `floating_law::mobility` computes it.
  `ph_go2_push_test` checks all twelve joints' and all thirteen bodies' values against what MuJoCo
  4.0 compiles for go2.xml, to 3e-10.
- **The feet** (`go2_foot_contact`): go2.xml's solimp (0.015, 1, 0.022), solref's defaults, margin
  0.001, friction 0.8, the scene's impratio 100, and `A` the calf's invweight0 (1.7667 front,
  1.7732 rear). The front-left foot carries 33.36 N 12.56 mm into the floor; MuJoCo's carries
  33.40 N there.
- **The rest of the body** (`go2_body_contact`): every non-foot geom meets the floor with the
  floor's friction (1) and the default solimp and solref, as MuJoCo mixes them.
- **Friction** (`attach_foot`) is `composite::connect_friction`: a damper in the cone
  `|f_t| <= mu f_n`, and the normal damper is unilateral (`connect_damper(..., unilateral)`):
  leaving the floor, it never pulls harder than the contact pushes, so the normal force stays
  `>= 0` as MuJoCo's does. MuJoCo's friction is a soft velocity constraint of the same shape, with
  no position term, so a foot under a sustained sideways load creeps in both. The standing Go2's feet
  creep apart at 0.29 mm/s here; MuJoCo 4.0's creep at 0.37 mm/s (front) and 0.47 mm/s (rear).

What is not modelled:

- MuJoCo's rows also carry an inerter, an apparent mass `1 / R` on each contact and dry-friction
  row. It is not a stored energy in MuJoCo's own books.
- The feet's torsional and rolling friction (condim 6), and the lift a sliding contact gets from
  MuJoCo's soft cone.

## The Go2 push study

`cvc/ph/go2_push.h` is the paper's Go2 push study (Section 4.5, Fig. 6, Appendix L), natively,
with MuJoCo as the truth.

- MuJoCo's Go2 stands under its stance servos (position actuators, kp 60, kd 2, as
  `cvc mujoco stand`) for 1.5 s.
- Its body's velocity then changes by the push, as Isaac Lab's `push_by_setting_velocity` does it
  (the paper's push).
- One control step later (0.02 s; the paper decides at step 76 after a push at 75), the measured
  state goes to two models:
  - **the forecast**: the floating Go2 with go2.xml's dry friction, on its four feet and the 42
    body points where a fallen Go2 meets the floor (base box corners, head and nose, hips, thighs,
    knees), each a MuJoCo soft contact with its friction. Its servos are re-run on the predicted
    state every 2 ms MuJoCo step, as the paper re-runs its frozen policy on predicted
    observations. Algorithm 2 rolls it out at 0.5 ms (Cayley coupling on frozen blocks, the inputs
    with the coupling), keeping its own books. A step that does not converge (a coupling stage
    left unsolved: at a hard impact, or at a friction cone's kink) is taken again as two of half
    its length, down to an eighth. The
    result counts the retakes (`retaken`) and any step that did not converge even then
    (`unsolved`).
  - **the replay**: the floating Go2 alone, given the actuator and constraint forces MuJoCo
    applied. This checks the body and legs apart from the contact law.
- Both run for 0.48 s (24 control steps; the horizon, the delay and the control step must be
  whole numbers of control steps and MuJoCo steps) and are scored joint by joint against MuJoCo's
  own
  continuation, over the whole horizon and up to MuJoCo's failure. The energy books are compared
  over the horizon.
- MuJoCo runs on for 2.8 s after the push (140 control steps) to judge recovery, with the paper's
  failure predicate: base below 0.18 m, or roll or pitch past 0.85 rad, checked every control
  step.

The paper's runs use a frozen RL locomotion policy in Isaac Lab and a learned body-plus-legs
model. Here the policy is the stance servo and the model's physics is known from `go2.xml` and
MuJoCo's documented solver parameters, so these numbers measure the floating base and the contact
law, not a learned law. None of the model's constants were fitted to the pushes.

**Measured** (`cvc ph go2-push`; MuJoCo 4.0.0). Joint errors are RMSE in mrad, over all twelve
joints and the 240 MuJoCo steps of the horizon, then up to MuJoCo's failure, then the worst single
joint. Failure is in control steps after the decision (MuJoCo / forecast). The books (J, MuJoCo /
forecast) cover the horizon.

| push (m/s) | MuJoCo | forecast | to failure | worst joint | replay | base height (mm) | failure | dE | actuators | contacts | joint damping | dry friction | residual |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| y 0.50 | recovers | 5.0 | 5.0 | 8.3 | 0.034 | 0.3 | none / none | -1.32 / -1.35 | -0.41 / -0.59 | -0.42 / -0.14 | -0.37 / -0.46 | -0.12 / -0.15 | -0.001 / 0.000 |
| y 1.00 | recovers | 4.3 | 4.3 | 10.0 | 0.088 | 1.8 | none / none | -3.71 / -3.57 | -1.85 / -2.43 | -1.00 / -0.20 | -0.70 / -0.78 | -0.14 / -0.16 | -0.023 / 0.000 |
| y 1.25 | falls, step 21 | 3.8 | 2.0 | 8.8 | 0.106 | 10.3 | 20 / 18 | -4.02 / -2.11 | -1.12 / -0.80 | -1.82 / -0.13 | -0.87 / -1.00 | -0.15 / -0.18 | -0.062 / 0.000 |
| y 1.50 | falls, step 14 | 5.8 | 1.5 | 14.1 | 0.141 | 6.6 | 13 / 13 | -18.76 / -13.12 | -0.02 / -0.31 | -16.88 / -10.53 | -1.64 / -2.00 | -0.24 / -0.28 | 0.022 / 0.001 |
| y 2.25 | falls, step 9 | 9.8 | 3.0 | 22.6 | 0.231 | 17.0 | 8 / 8 | -34.21 / -45.90 | -1.14 / -2.52 | -29.67 / -38.02 | -2.98 / -4.92 | -0.33 / -0.45 | -0.088 / 0.003 |
| y 3.00 | falls, step 7 | 7.6 | 6.5 | 15.8 | 0.394 | 19.8 | 6 / 6 | -62.25 / -69.24 | -3.05 / -4.24 | -53.72 / -57.72 | -5.15 / -6.78 | -0.43 / -0.51 | 0.097 / 0.005 |
| y -1.00 | recovers | 4.3 | 4.3 | 10.0 | 0.088 | 1.8 | none / none | -3.71 / -3.57 | -1.85 / -2.43 | -1.00 / -0.20 | -0.70 / -0.78 | -0.14 / -0.16 | -0.023 / 0.000 |
| x 0.50 | recovers | 4.1 | 4.1 | 6.8 | 0.035 | 0.9 | none / none | -1.31 / -1.62 | -0.44 / -0.92 | -0.31 / -0.03 | -0.42 / -0.52 | -0.12 / -0.15 | -0.008 / 0.000 |
| x 1.00 | recovers | 4.5 | 4.5 | 5.6 | 0.081 | 0.6 | none / none | -5.74 / -5.89 | -2.44 / -3.14 | -1.17 / -0.36 | -1.83 / -2.07 | -0.28 / -0.32 | -0.022 / 0.000 |
| x 1.50 | recovers | 5.9 | 5.9 | 10.3 | 0.134 | 1.9 | none / none | -6.34 / -5.87 | -2.69 / -2.97 | -1.70 / -0.69 | -1.74 / -2.03 | -0.17 / -0.18 | -0.034 / 0.000 |
| x 2.00 | falls, step 17 | 7.3 | 8.2 | 13.2 | 0.191 | 2.3 | 16 / 17 | -10.68 / -10.77 | -1.94 / -2.35 | -5.06 / -4.21 | -3.35 / -3.88 | -0.30 / -0.33 | -0.032 / 0.000 |
| x -1.00 | recovers | 5.2 | 5.2 | 9.1 | 0.077 | 2.2 | none / none | -7.13 / -6.67 | -3.43 / -3.33 | -2.09 / -1.48 | -1.37 / -1.57 | -0.25 / -0.28 | 0.011 / 0.000 |

Without parts of the model (the same pushes):

| model | push (m/s) | forecast | to failure | base height (mm) | dE | dry friction |
| --- | --- | --- | --- | --- | --- | --- |
| no dry friction | y 1.00 | 6.7 | 6.7 | 1.5 | -3.71 / -3.68 | -0.14 / 0 |
| no dry friction | y 2.25 | 9.6 | 3.4 | 16.9 | -34.21 / -45.81 | -0.33 / 0 |
| feet only | y 2.25 | 28.0 | 3.0 | 149.8 | -34.21 / -99.27 | -0.33 / -0.58 |
| feet only | y 3.00 | 56.2 | 6.5 | 188.0 | -62.25 / -117.81 | -0.43 / -0.81 |

- **The response boundary.** Under the stance servo the Go2 recovers from lateral pushes up to 1
  m/s and falls from 1.25 m/s up, sooner the harder it is pushed: control step 21 at 1.25 m/s, 7 at
  3 m/s. The paper's RL policy recovers at 1.5 m/s and fails at 2.25 m/s (step 18 after the push)
  and 3 m/s (step 14), the same shape at a higher boundary. Pushed forward, the servo holds through
  1.5 m/s and falls at 2 m/s.
- **The body and legs are MuJoCo's.** With MuJoCo's forces replayed, the floating Go2 follows to
  0.03 to 0.39 mrad over the horizon: the two integrators' difference.
- **The forecast** follows MuJoCo to 4.1 to 5.9 mrad RMSE on every push that recovers (worst
  joint 6 to 10 mrad), and to 1.5 to 8.2 mrad up to the failure on those that fall. The body
  contacts carry it through the fall: over the whole horizon the joints stay within 9.8 mrad and
  the base height within 20 mm. With the feet alone it is 28 to 56 mrad, with the base 150 to
  188 mm through the floor. The joints' dry friction is worth 2.4 mrad at 1 m/s.
- **Early warning.** On every push that fails, the forecast reaches the failure predicate within
  two control steps of MuJoCo: at the same step on three, earlier on one (1.25 m/s, by two) and
  later on one (forward, by one). It warns of nothing on the pushes that recover. That is the
  paper's Table 11 claim (14 of 14 detected, 7 to 29 steps of lead, 2 false warnings of 6) in this
  setting. The decision here comes one step after the push and the stance servo fails fast, so
  there is little lead to have.
- **The books.** No forecast step is left unconverged (`unsolved` is 0 throughout, the ablations
  too; the fall at 3 m/s takes 2 retakes, at the head's and a hip's impacts, and the forward push
  at 1 m/s 1, in stance; the rest none). The forecast's own books close to 0.005 J or better on
  every push (0.007 J with the feet alone). Before the frozen solve fell back to the reference
  at a kink, and before a step that did not converge was retaken, the fall at 2.25 m/s left
  1.4 J and the one at 3 m/s 0.23 J. On the pushes that recover, its energy change matches
  MuJoCo's to within 0.47 J and its dry friction to within 0.04 J. The split differs: MuJoCo's
  contacts take out 0.3 to 1 J more and, on all but the backward push (where MuJoCo's servos
  take 0.1 J more), its servos less. The likely cause is what the model leaves out: the
  contacts' inerters, and the feet's rolling and torsional friction. After a lateral fall the
  books part further: the forecast's robot loses less energy than MuJoCo's at 1.25 and 1.5 m/s,
  and 11 to 34% more at 2.25 and 3 m/s. The forward fall at 2 m/s stays within 0.1 J.
- **Speed.** A 0.48 s forecast with all 46 contacts takes about 2 to 5 s here, against 480 s for
  the finite-difference reference (the same numbers). With the feet alone it takes 0.5 to 0.7 s,
  against 7 s before the coupling step solved on frozen blocks.

Not here:

- the paper's command selection (Table 12): that is the Go2 lab below, on the stand-in trot;
- a learned body-plus-legs law (Phase 4's training on MuJoCo rollouts, or Shubham's checkpoints);
- MuJoCo's inerters, the feet's rolling and torsional friction, and contact between the robot's
  own links;
- pycvc bindings for the floating base and the study;
- the `⊗ I_d` lift of the dense coupling for multi-DOF blocks. The floating base does not need it:
  it couples its legs exactly inside one block.

## The Go2 lab: command selection

`cvc/ph/go2_lab.h` is the paper's single-decision command selection (Section 4.5, Appendix L.2,
Table 12) at one decision point, natively, with MuJoCo as the truth. It is the microgrid lab's
loop on the Go2, with the push study's model under a locomotion controller. A run
(`run_go2_lab`, a `go2_lab_scenario`):

1. **The truth.** MuJoCo's Go2 (`legged_robot`) trots under the stand-in
   (`go2_gait_controller`, docs/MUJOCO.md, "The Go2 lab") on its nominal command, (0.5, 0, 0).
   At the start of control step 75 its body's velocity changes by the push (2 m/s sideways by
   default), as in the push study. At the start of step 76 the lab decides, once.
2. **The estimate.** MuJoCo's state at the decision plus seeded noise: encoders 2 mrad, joint
   rates 0.05 rad/s, the base's rotation 0.01 rad and spin 0.02 rad/s per axis, its velocity
   0.05 m/s per axis, its height 0.5 mm. The height's is small because a Go2's estimator takes
   it from the legs on the floor: at 2 mm, the draws pushed the stance feet so far into the
   stiff floor that their books left up to 3 J in a control step. Four draws for the bounds each add
   fresh noise at 2 sigma to the estimate.
3. **The candidates.** Appendix L.2's nine labels, scaled into the stand-in's range
   (`go2_lab_library`): nominal, hold (0, 0, 0), forward (0.5, 0, 0), backward (-0.4, 0, 0),
   left (0, 0.3, 0), right (0, -0.3, 0), turn-left and turn-right (yaw rate +-0.75 rad/s), and
   default stance (the servos hold the stand pose, with no gait). As in the paper, nominal and
   forward are one command. So, here, are hold and backward over the hold: the stand-in ramps
   its command at 1 m/s^2, and in 0.48 s the ramp down from 0.5 m/s does not reach 0.
4. **The forecast**, per candidate and per start (the estimate, then each draw): the push study's
   floating Go2 on its feet and, unless `fast`, its 42 body points, with the gait's joints (no
   viscous damping; the Menagerie's armature and dry friction). A clone of the controller as it
   was at the decision, on the candidate's command, is re-run every control step on the predicted
   observation. Its targets are servoed every 2 ms MuJoCo step as MuJoCo's position actuators
   servo them (kp 100, kd 3; the target held to the joint's range and the torque to the
   actuator's), at four model steps per MuJoCo step. It covers the hold (24 control steps) and
   keeps, per control step, the base's pose and velocity, the joints, each leg's hip, thigh, knee
   and foot for drawing, H, and the step's own books (`step_ledger`).
5. **Cards and the ranking.** `make_card` over the forecast's control steps
   (`go2_lab_card_spec`: min_height, max_tilt, energy_growth, end_speed, actuator_work,
   dissipation, ledger_residual), bounded by the largest |card(draw) - card(estimate)|, and
   `rank_candidates` as the microgrid lab ranks: a candidate is feasible when the failure
   predicate holds off (min_height >= 0.18 m, max_tilt <= 0.85 rad), and the score is max_tilt.
   That is the predicate's own quantity: after a lateral push the robot fails by rolling, and
   its height follows the roll, so the largest roll or pitch over the hold is how near a command
   comes to failing. The energy readouts are on the card, not in the score.
6. **Execution.** Every candidate is executed in MuJoCo from the decision's snapshot, held for
   the hold, then the nominal command to step 140: the forced branches, and Panel B's oracle. The
   choice is executed once more on the robot that ran the run-up, and gives its forced branch's
   bits (`replayed`). On abstain the robot still has to be driven: the lab executes the lowest
   score not rejected (uncertified), or the nominal continuation when every candidate is
   rejected.
7. **The checks.** Each candidate's actual card over the hold (the same `make_card` over
   MuJoCo's control steps), every certified order and feasibility verdict against it, the
   choice's regret, the forecast against MuJoCo (joints, base height, tilt, position, the books),
   and Table 12's rows for this scenario: the survival of the executed branch, of the nominal
   continuation, of a fixed command (right, the paper's best fixed one) and of the oracle.
   Survival counts the control steps before the failure predicate first holds at a step's end
   (checked from step 20 on), 140 when it never does.

`go2_lab_report` prints it. `go2_lab_json` gives one JSON object with every trajectory in it,
columnar (605 kB for the default scenario). The presets (`go2_lab_preset`) are below. The forecasts and
the branches run on `threads` workers; each task owns its model or its MuJoCo robot, so the
results are the same bits for any count (`ph_go2_lab_test` checks 1 against 3).

How this differs from the paper. Its policy is a frozen RL policy in Isaac Lab; here it is the
hand-written stand-in trot. Its forecast is a learned body-plus-legs runtime with a
support-conditioned damping correction, over eight steps; here the physics is known (go2.xml,
MuJoCo's documented contact parameters) and the forecast covers the whole hold. Its choice comes
from a pairwise selector trained on eight development scenarios; here it is the certified
ranking's fixed score, with bounds sampled over the estimate's noise, which are evidence, not a
proof. Its Table 12 averages 20 held-out scenarios (seeds, both signs, two frictions); a lab run
is one scenario.

**Choosing the default.** Survival of every forced branch in MuJoCo alone (control steps of
140), pushed at step 75 along y while trotting on (0.5, 0, 0):

| push (m/s) | nominal | hold | forward | backward | left | right | turn-left | turn-right | stance |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| +1.00 | 140 | 140 | 140 | 140 | 140 | 140 | 140 | 140 | 140 |
| +1.25 | 140 | 140 | 140 | 140 | 140 | 140 | 140 | 140 | 123 |
| +1.50 | 140 | 140 | 140 | 140 | 140 | 140 | 140 | 140 | 100 |
| +1.75 | 106 | 140 | 106 | 140 | 140 | 111 | 140 | 140 | 92 |
| +2.00 | 94 | 140 | 94 | 140 | 140 | 94 | 140 | 94 | 88 |
| +2.50 | 85 | 85 | 85 | 85 | 86 | 85 | 86 | 85 | 85 |
| -1.00 | 98 | 98 | 98 | 98 | 98 | 140 | 101 | 97 | 140 |
| -1.50 | 103 | 140 | 103 | 140 | 140 | 140 | 140 | 140 | 89 |
| -1.75 | 140 | 109 | 140 | 109 | 110 | 140 | 112 | 105 | 86 |
| -2.00 | 100 | 98 | 100 | 98 | 98 | 99 | 98 | 99 | 84 |

The default is +2 m/s: the nominal command and three others fall inside the hold, four
recover, and stepping into the push (left) is the least tilted. To the right the boundary is
ragged: whether the catch step lands depends on which trot pair is down when the push comes, as
in docs/MUJOCO.md's push table (-1 m/s fells most branches, -1.5 m/s few). Standing (nominal
(0, 0, 0)) the commands hardly differ, since the trot starts only once the push wakes it: from
1.75 m/s every branch falls, within 13 steps of the others. On (0.3, 0, 0) one to three recover
and most failures come after the hold. Pushed from the front (-2 m/s along x), nominal, forward,
turn-right and default stance recover and the rest fall at steps 103 to 129. The floor's friction
is go2.xml's (the feet's 0.8): `mujoco_robot` has no option for it yet, so the paper's
low-friction terrain is not here.

**Measured** (`cvc ph lab go2`; MuJoCo 4.0.0, seed 1). The default scenario, with the body
points: the ranking is inconclusive, and it chooses left, which recovers; MuJoCo's best is left
too, so the regret is 0. Every certificate holds: 8 orders and 5 feasibility verdicts.

| candidate | predicted max tilt (rad) | verdict | MuJoCo's max tilt | survival | joints (mrad) | base height (mm) | tilt (mrad) |
| --- | --- | --- | --- | --- | --- | --- | --- |
| nominal, forward | 0.804 +- 0.365 | unresolved | 1.016 | 94 | 26.7 | 9.8 | 112 |
| hold, backward | 0.587 +- 0.205 | admitted | 0.803 | 140 | 52.6 | 11.0 | 126 |
| left | 0.482 +- 0.134 | admitted, chosen | 0.587 | 140 | 45.1 | 10.6 | 114 |
| right | 0.691 +- 0.240 | unresolved | 1.000 | 94 | 54.5 | 11.8 | 145 |
| turn-left | 0.516 +- 0.154 | admitted | 0.692 | 140 | 39.8 | 12.6 | 118 |
| turn-right | 0.774 +- 0.360 | unresolved | 1.026 | 94 | 28.2 | 12.1 | 131 |
| default stance | 2.211 +- 0.186 | rejected | 2.008 | 88 | 9.0 | 7.7 | 101 |

The last three columns are the forecast from the estimate against MuJoCo's branch over the hold
(RMSE). Table 12's rows here: executed 140, nominal continuation 94, fixed (right) 94, oracle 140.

- **The forecast's error.** It follows the joints to 27 to 55 mrad on the stepping branches,
  five to ten times the push study's. The trot's feet land and lift every 0.18 s, and the model
  leaves out MuJoCo's contact inerters and the feet's rolling and torsional friction. Trotting
  unpushed from the exact state, it is 26 mrad over the hold, with the base 25 mm ahead of
  MuJoCo's at the end; against a MuJoCo Go2 whose feet have no rolling or torsional friction
  (condim 3), 18 mrad and 11 mm. After the push the model rolls the robot less than MuJoCo does.
  From the exact state, its largest tilt is 0.08 to 0.27 rad below MuJoCo's on every stepping
  branch (left 0.51 against 0.59, right 0.73 against 1.00) and 0.13 rad above on default stance.
  The order survives: the noise-free forecast ranks the nine as MuJoCo does but for nominal and
  turn-right, 0.01 rad apart in MuJoCo. So the forecast predicts none of the stepping branches
  that fall at step 94 to fail inside the hold; the bounds leave them unresolved instead.
- **The bounds.** They sample the estimate's noise, not the model's error, and no card's
  bound covers MuJoCo's value ("a bound missed the truth"). At the default noise they are wide
  enough that every certificate holds anyway. Over seeds 1 to 8 (feet only): 48 certified
  orders and 18 feasibility verdicts, none wrong; four of the eight abstain (a draw at 2 sigma
  falls), and the executed branch recovers in all eight. With three draws, right is admitted on
  seed 1 and falls; with two, hold and backward are also rejected on seed 6 and recover. At half
  the default noise, four draws admit right on seed 1. No order went wrong in any of these: the
  model's bias is much the same for every candidate, while a limit is absolute.
- **The books.** The forecast's close to 0.0015 J over the hold with no step unsolved; MuJoCo's
  (its Euler step) to 0.08 J. On the stepping branches, what the contacts take out agrees to 0.1
  to 3.8 J of 18 to 28 J, and the servos' work is 1.7 to 5.7 J below MuJoCo's.
- **Speed**, on a shared 32-core machine at load 60, 8 threads: 29 s with the body points (45
  forecasts, 4.7 s each; the nine branches 1.7 s in all), 14 s on feet only (`fast`, 1.8 s
  each). The body points matter only once the robot is down, on default stance here.

The presets, each on feet only (`ph_go2_lab_test`):

| preset | push | recover | ranking | executed (survival) | nominal | fixed | oracle | certificates |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| lateral | +2 m/s, y | 4 of 9 | inconclusive | left (140) | 94 | 94 | 140 | 8/8, 5/5 |
| lateral-mild | +1.75 m/s, y | 5 | inconclusive | left (140) | 106 | 111 | 140 | 8/8, 9/9 |
| opposite | -1.75 m/s, y | 3 | inconclusive | right (140) | 140 | 140 | 140 | 8/8, 7/7 |
| frontal | -2 m/s, x | 4 | certified | default stance (140) | 140 | 106 | 140 | 12/12, 2/2 |
| hard | +2.5 m/s, y | 0 | abstain | nominal (85) | 85 | 85 | 86 | 8/8, 9/9 |

In lateral-mild the failures come after the hold, with the nominal command back, and the hold's
tilt still ranks a recovering command first. In hard every forecast meets the failure predicate
inside the hold, every candidate is rejected, and none of the nine recovers in MuJoCo. That is
the library's limit the paper reports: "the supplied alternatives did not provide a recovery
future".

Not here:

- a trained Go2 policy in place of the stand-in (the lab builds `go2_gait_controller`; a
  `legged_policy_controller` would go in the same place), and replanning after the hold;
- low-friction terrain (no floor friction option in `mujoco_robot` yet);
- the model's missing contact terms above, or a bound on the model's own error (sampled_bounds'
  alternative laws, or a margin measured on development scenarios);
- the paper's early warning (Table 11) and its scenario set: a run is one scenario;
- pycvc bindings. The Ariadne app that draws the futures is built apart, on `go2_lab_json` and
  `go2_lab_result`.

## Files

### `cvc-ph-law/1`

A linear law:

```json
{"format": "cvc-ph-law/1", "kind": "linear", "n": 1,
 "Q": [1.25], "J": [0], "R": [0.3], "ports": 1, "B": [1], "inputs": 0, "G": []}
```

- `Q`, `J` and `R` are `n x n`, `B` is `n x ports` and `G` is `n x inputs`. Each may be flat
  (row-major) or nested rows.
- `J` and `R` default to zero.

A canonical law:

```json
{"format": "cvc-ph-law/1", "kind": "canonical", "n": 1,
 "potential": {"K": [[0.4545]], "center": [0], "scale": 0.1,
               "net": [{"W": [[...], ...], "b": [...], "act": "silu"}, ...]},
 "mass": {"diag": [1.8]},
 "damping": {"net": [...], "min": 0.05},
 "ports": 1, "B": [[1], [0]], "inputs": 2, "G": [[1, 0], [0, 1]],
 "scheme": "implicit_midpoint"}
```

- `potential` is `1/2 (q - center) . K (q - center) + scale * net(q) + sum_i C(q_i)`. Any part
  may be left out. `capacitor` gives `C`, a capacitor curve: the charge as an odd increasing
  polynomial of the voltage, `q = sum_j capacitor[j] v^j` (`capacitor[1] > 0`, odd entries
  `>= 0`, even entries 0). Its energy has `dC/dq = v`, and `v` is found from `q` by Newton.
  `[0, c]` is a linear capacitor `c`.
- `mass` is `diag` (positive constants) or `net` plus `min` (with `min > 0`).
- `damping` is `diag` or `net` plus `min`. Leaving it out means no damping.
- A net is a list of dense layers. `W` is `out x in`. `act` is one of `identity`, `silu`,
  `tanh`, `softplus`, `sigmoid`, and applies to that layer's output.
- `B` and `G` have `2n` rows: `q_1..q_n`, then `p_1..p_n`.
- `potential.cosine` (n values) adds `sum_i cosine[i] (1 - cos q_i)`.
- `port_points` and `input_points` are lists of attachment points (`serial_chain`):
  `{"offset": [[x, y, z], ...], "axis": [[x, y, z], ...], "point": [x, y, z],
  "components": [0, 1, 2]}`, with n offsets and n unit axes. Each adds its components' columns
  after `B`'s (`G`'s), so the law's port (input) count is `ports` (`inputs`) plus theirs.
- `scheme` is `implicit_midpoint` (the default) or `leapfrog` (constant mass only).

A contact law: `{"format": "cvc-ph-law/1", "kind": "contact", "stiffness": 20000}`.

### `cvc-ph-system/1`

```json
{"format": "cvc-ph-system/1",
 "laws": {"dgu": {...a law...}, "line": "line.json"},
 "blocks": [{"name": "dgu0", "law": "dgu"}, {"name": "dgu1", "law": "dgu"},
            {"name": "l01", "law": "line"}],
 "couplings": [
   {"type": "incidence", "buses": ["dgu0", "dgu1"], "bus_port": 0,
    "lines": ["l01"], "line_port": 0, "A": [[-1], [1]]},
   {"type": "pair", "a": "dgu0", "a_port": 0, "b": "dgu1", "b_port": 0, "c": 0.5},
   {"type": "skew", "blocks": ["dgu0", "dgu1"], "port": 0, "C": [[0, 1], [-1, 0]]}]}
```

`laws` maps a name to a law, either inline or as a path relative to the system file. Blocks are
stacked in the order given. The coupling types:

| `type` | effect |
| --- | --- |
| `pair` | `C(a.a_port, b.b_port) += c` and `C(b.b_port, a.a_port) -= c` (`c` defaults to 1; a value that is not a finite number is an error) |
| `incidence` | An electrical network. `A` is buses x lines, with -1 at a line's sending bus and +1 at its receiving bus. It gives `dq_bus += A i_line` and `dphi_line -= A^T v_bus`. |
| `skew` | A dense rule over repeated blocks, using the skew part `(C - C^T)/2` of the matrix given |
| `damper` | `{"block", "port", "c", "gate", "unilateral"}`: a resistive termination on one port, `u_hat -= c y_hat`, or `c g y_hat` with `g` the `gate` block's gate (optional; `[s]_+` of its first coordinate by default). `"unilateral": true` (or `false`; nothing else) holds its pull to the contact's push on the port (`connect_damper`): the gate must be a contact, and the port's `pair` with the gate's first port listed before it |
| `friction` | `{"block", "port_a", "port_b", "c", "mu", "gate"}`: a friction on two ports in the cone `mu` times the `gate` block's normal force (`"mu": "inf"` for no cone) |

A block never pairs with itself (`C_ii = 0`).

`law_json(law)` and `system_json(s)` write these formats. Every number is written to 17 digits,
each shared law once, the pairing as `pair` couplings and the dampers as `damper` couplings, so
a file read back gives the same composite.

## Command line

```
cvc ph info grid.json
cvc ph check grid.json --samples 200
cvc ph simulate grid.json --x0 2.2,0,2.6,0,0 --u -0.1,1,-0.15,1.1 --steps 200 \
    [--dt 0.01] [--scheme split|rk4|implicit_midpoint] [--coupling midpoint|euler|cayley] \
    [--order coupling_outside|inputs_outside|inputs_with_coupling] \
    [--substeps 2] [--local-substeps 1] [--max-iter 10] [--tol 1e-6] [--csv out.csv]
```

```
cvc ph microgrid grid.json --dgus 4 --edges 0-1,1-2,2-3 --line-r 0.3,0.4,0.5 --line-l 0.8 \
    [--dgu reference|linear] [--dgu-c 2.2] [--dgu-l 1.8] [--dgu-r 1.2]
cvc ph simulate grid.json --physical 1,0,1.1,0,0.9,0,1,0,0,0,0 --u -0.1,1,-0.1,1,-0.1,1,-0.1,1
cvc ph train-dgu dgu.json [--updates 100000] [--constraint-first 25000] [--batch 128] [--lr 1e-4] \
    [--threads 12] [--train-runs 32] [--transitions 200] [--test-runs 16] [--test-transitions 500] \
    [--v-hidden 32,32] [--m-hidden 32,32] [--d-hidden 32] [--data-seed 1] [--init-seed 7] [--log-every N]
cvc ph arm arm.json [--train-n 4] [--test-n 2,3,4,5,6,8] [--arm-train 200] [--arm-test 20] \
    [--arm-steps 200] [--context 5] [--horizon 50] [--observer fit|fd] [--data-seed 1]
cvc ph leg leg.json [--leg FL|FR|RL|RR] [--load 20] [--stiffness 2e4] [--contact-damping 2e5] \
    [--clearance 0.02] [--dt 5e-4] [--order inputs_with_coupling]
cvc ph lab microgrid [--seed 1] [--preset honest|certifying] [--noise 0.005] [--measure voltages|dgu_currents|all_currents] \
    [--current-noise 0.005] [--noise-floor 0.002] [--peak-limit 0.5] [--sigmas 2] [--json [--paths]]
cvc ph lab go2 <deps>/share/mujoco-menagerie/unitree_go2/scene.xml [--preset lateral] [--push 2] \
    [--sign 1|-1] [--axis y|x] [--draws 4] [--seed 1] [--threads 0] [--fast] [--json] \
    [--substeps 4] [--no-dry-friction] [--no-body-contacts]
cvc ph go2-push <deps>/share/mujoco-menagerie/unitree_go2/scene.xml [--pushes 0.5,1,1.5,2.25,3] \
    [--axis y|x] [--forecast 0.48] [--substeps 4] [--no-dry-friction] [--no-body-contacts]
```

- `check` exits 1 when the pairing does work or `dH/dt` departs from `-loss + supplied`.
- `microgrid` writes a network of one DGU law on every bus. `--edges` defaults to a chain. Line
  resistances and inductances take one value or one per line; the last repeats.
- `--physical` starts from every block's efforts instead of `--x0`: a DGU's voltage and current,
  a line's current. They are mapped to the state by `storage_from_efforts`.
- `--u` takes one row of inputs, held over the rollout, or one row per step.
- `--csv` writes `t`, every coordinate (`<block>.<i>`), `H`, then the step's `supplied`,
  `dissipated` and `residual`.
- `arm` runs the count-transfer study ("Mechanics") and writes the fitted arm at `--train-n`.
- `leg` drops a Go2 leg on a test rig onto compliant ground under a foot load, prints the books
  and the ground's force, and writes the system.
- `lab microgrid` runs the microgrid lab ("The microgrid lab"): `--seed` picks the scenario,
  `--preset` a named one (the flags after it override it), `--noise` the voltage noise (V,
  default 0.005), `--measure` what else is measured and `--current-noise` its noise (A),
  `--json` prints one JSON object (`--paths`: with the network, the history and the futures). It
  exits 1 when the truth contradicts a certificate.
- `lab go2` runs the Go2 lab ("The Go2 lab: command selection") from `--preset` (lateral,
  lateral-mild, opposite, frontal or hard), with `--push`, `--sign`, `--axis`, `--draws` and
  `--seed` over it. `--threads` defaults to the hardware's. `--fast` leaves out the body points.
  It prints the report, or one JSON object with `--json`, and exits 1 when MuJoCo contradicts a
  certificate. It needs a libcvc built with MuJoCo.
- `go2-push` runs the Go2 push study ("The Go2 push study") for each push: one JSON line each on
  stdout, a line of summary each on stderr. It needs a libcvc built with MuJoCo.

## Python

```python
import pycvc
g = pycvc.ph_composite("grid.json")        # or the JSON text itself
r = g.simulate(x0, u, steps=200, dt=0.01, coupling="midpoint")
r["x"]                                      # (steps + 1, state_dim) float64
r["residual"]                               # per step
g.check(200)                                # {"rate_error", "internal_error", "skew_error", ...}
g.energy(x), g.effort(x), g.field(x, u), g.powers(x, u), g.pairing(), g.block(i)
g.storage(e)                                # {"x", "converged", "iterations", "residual"}
g.system_json()                             # the system as cvc-ph-system/1 text
pycvc.ph_microgrid_json(4, edges=[(0, 1), (1, 2), (2, 3)], line_r=[0.3, 0.4, 0.5], line_l=[0.8])
f = g.fit_history(inputs, sample_steps, channels, samples, prior_mean, prior_scale, noise=0.0)
f["x_now"], f["admitted"], f["rank"]
card = g.card(f["x_now"], u, 200, [("peak", "max_abs", [6, 7]), ("loss", "total_loss", [])])
pycvc.ph_rank([card_a, card_b], [bounds_a, bounds_b], [("peak", 0.5)], {"loss": 1.0})
# {"best", "outcome": certified | inconclusive | abstain, "feasible", "order", ...}
t = pycvc.ph_train_dgu(updates=2000, threads=8)   # {"law", "linear", "trained", "fit", "history", ...}
arm = pycvc.ph_composite(pycvc.ph_arm_json(4, coupling=C))   # C: 4 x 4 rows, or None
arm.simulate(x0, u, steps=50, dt=0.02, coupling="cayley", order="inputs_outside", substeps=1)
st = pycvc.ph_arm_study(train_n=4, test_n=[2, 3, 4, 5, 6, 8])  # {"U", "mse", "counts": {n: ...}, "system"}
leg = pycvc.ph_composite(pycvc.ph_go2_leg_json("FL", stiffness=2e4, damping=2e5))
pycvc.ph_go2_foot("FL", [0.0, 0.9, -1.8])  # {"r", "jacobian"}
```

## Parity with the reference implementation

`src/cvc/tools/cphast_fixtures.py` runs CVC-Lab/phast's own torch modules in float64. The fixtures
are written to `src/cvc/tests/data/ph_compose_golden.json`:

- four linear DGUs and three RL lines on a chain;
- the same network with a fifth DGU added at bus 0 or at bus 2;
- three copies of a learned DGU law: an MLP potential, an MLP mass, an MLP damping, implicit
  midpoint.

`ph_compose_parity_test` replays them to rounding: the largest state error over 200 steps is 3.6e-15
with known laws and 6.7e-15 with the learned ones. The script's docstring lists two deliberate
departures from phast's stock microgrid factory:

- a line's dummy potential is exactly zero (in the factory it is `ln 2`);
- learned DGUs couple through their own efforts.

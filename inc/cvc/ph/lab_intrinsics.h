/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The C-PHAST lab's runs in the DSL (docs/CPHAST_LAB.md): the microgrid lab (microgrid_lab.h)
// behind the job forms of cvc/core/job_intrinsics.h, its result made ready for a document to
// bind:
//
//   (ph.lab-microgrid [params])            waits for a run and returns its view
//   (ph.lab-microgrid-async [params])      a future of it
//   (ph.lab-microgrid-start [params] job)  a pid at once; job.busy / status / progress, and the
//                                          view on the data channel at job.result
//
// params: {preset: "honest" | "certifying", seed: 1 ..}, or nil for the honest seed 1.
//
//   (ph.lab-go2 [params]), -async, -start      the Go2 push lab (go2_lab.h), likewise
//   (ph.lab-go2-pose data candidate step)       the Go2 drawn at a control step of a run
//
// params: {preset: "lateral" | ..., seed, fast: true (feet-only contacts, fewer draws), model:
// the Go2's scene.xml (empty: the Menagerie find_mujoco_menagerie finds, unitree_go2)}. A run
// needs a libcvc built with MuJoCo; without it the job fails, and its status says why.
//
// The view (microgrid_lab_view) is a dict a program writes into state with state-set-tree:
//   - scenario, fit, outcome, abstained, chosen, true_best, regret, certificates: texts (and the
//     outcome's word, the chosen candidate's index, the wrong certificates' count);
//   - candidates: one dict per candidate, its verdict and scores as texts and its card as rows
//     (entry, predicted, bound, actual, limit, held);
//   - pairs: one dict per pair of candidates: certified (which is better) or inconclusive, and
//     whether the truth agrees;
//   - graph.shapes: the network as a canvas display list (docs/ARIADNE.md §5.33): the four buses,
//     their lines and every candidate's added DGU, the chosen one solid;
//   - charts: chart subtrees (<bind>.s.<i>.{label, x, y, lo, hi, style}, §4): history (the
//     measured samples, the truth and the fit over the window), history_currents (the same for
//     measured currents, mA), and future.<i>.<group> per candidate i and channel group (voltage,
//     dgu_current, line_current; currents in mA): the truth's past and future solid, the model's
//     future dashed in its band, the samples as points; predicted.<i>.<group> is the same
//     without the truth's future, for before the execution.
//
// The Go2's view (go2_lab_view) has the same texts, its candidates' cards as rows, the ranking's
// order as a table (order_columns, order: "better", "worse" or "?"), Table 12's rows for this
// scenario (table12), per candidate the charts (charts.<i>: joints_FL .. joints_RR, base, books,
// residual, energy: MuJoCo solid, C-PHAST dashed), and `data`, the run itself, which
// ph.lab-go2-pose reads: per step the truth (the run-up, then candidate i's branch in MuJoCo) and,
// over the hold, candidate i's forecast, each as the base's box, 12 rods and 4 feet (16-number
// row-major matrices of a unit box or sphere, for a scene node's `matrix` key), and the push's
// arrow while it acts.
//
// install_ph_lab_intrinsics(app) makes them every Ariadne document's on that app (its init:,
// on:, on_tick: and tests: programs); arigl, ariglx and ari call it.

#ifndef __CVC_PH_LAB_INTRINSICS_H__
#define __CVC_PH_LAB_INTRINSICS_H__

#include <cvc/core/job_intrinsics.h>
#include <cvc/ph/microgrid_lab.h>
#include <cvc/state/state_exec/types.h>
#include <string>

namespace cvc {
class app;
namespace state_exec {
struct intrinsics_context;
}
namespace ph {

struct go2_lab_result;

// The view of a run, as above. `preset` names the scenario it ran ("" when it is not a preset).
state_exec::value_t microgrid_lab_view(const microgrid_lab_result &r, const std::string &preset);

// The Go2's view, and its pose at a step of candidate i's branch (as ph.lab-go2-pose).
state_exec::value_t go2_lab_view(const go2_lab_result &r, const std::string &preset);
state_exec::value_t go2_lab_pose(const go2_lab_result &r, int candidate, int step);

// ph.lab-microgrid and ph.lab-go2 as job ops.
job_op ph_lab_microgrid_op(sliced_threading threading = sliced_threading::automatic);
job_op ph_lab_go2_op(sliced_threading threading = sliced_threading::automatic);

// The ops in one environment (and job.cancel, params.*), and on every document of an app.
void register_ph_lab_go2_intrinsics(state_exec::environment_ptr env,
                                    state_exec::intrinsics_context &ictx, cvc::app &app);
void register_ph_lab_intrinsics(state_exec::environment_ptr env,
                                state_exec::intrinsics_context &ictx, cvc::app &app);
void install_ph_lab_intrinsics(cvc::app &app);

} // namespace ph
} // namespace cvc

#endif

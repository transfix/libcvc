/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::ph's microgrid lab: the C-PHAST lab loop (docs/roadmap/PH-COMPOSE-ROADMAP.md, Phase 6) on
// a DC microgrid, the physics-free scene that needs only composition (Phase 2) and queries
// (Phase 3).
//
// A lab run asks the query of query.h and then checks it against the truth:
//
//   1. The actual network is the four-DGU chain with the reference DGU law (microgrid.h). Its
//      truth is that network integrated finely (RK4 at dt / truth_refine); the operator sees its
//      bus voltages over the last second (and, when the scenario says so, the DGUs' or every
//      current), with seeded Gaussian noise. fit_history estimates the present state from them.
//   2. Each candidate adds the same DGU and a line at one bus. The model (the split step at dt,
//      the known laws) rolls every candidate out from the estimated state; make_card cards them,
//      sampled_bounds bounds them (starts drawn from the fit's posterior, plus the transition's
//      own error), and rank_candidates ranks them: the peak line current under a limit, then the
//      lowest loss.
//   3. The chosen candidate (the ranking's best) is executed in the truth, from the true state;
//      every other candidate is run there too, for evaluation only.
//   4. The report: predicted against actual per channel (RMSE and peak error of the bus voltages,
//      the DGU currents and the line currents), whether every certified pairwise order and every
//      certified feasibility verdict holds in the truth (none may be wrong), the true regret of
//      the choice, and the model's per-step books against the truth's.
//
// The laws are known here, so the gaps are estimation (noise, unobserved currents) and
// integration error, not learning; a learned law would be scored the same way.

#ifndef __CVC_PH_MICROGRID_LAB_H__
#define __CVC_PH_MICROGRID_LAB_H__

#include <cstdint>
#include <cvc/ph/microgrid.h>
#include <cvc/ph/query.h>
#include <limits>
#include <string>
#include <vector>

namespace cvc {
namespace ph {

// What the operator measures: the bus voltages only, the DGUs' currents too, or every current
// (the DGUs' and the lines').
enum class lab_measure { voltages, dgu_currents, all_currents };
const char *to_string(lab_measure m);
lab_measure lab_measure_from_string(const std::string &s); // "voltages", "dgu_currents" or
                                                           // "all_currents"; throws otherwise

struct microgrid_lab_scenario {
  std::uint64_t seed = 1; // the true start, the inputs, the added DGU and the measurement noise
  double noise = 0.005;   // the measured voltages' noise (V, standard deviation)
  lab_measure measure = lab_measure::voltages;
  // The measured currents' noise (A, standard deviation), drawn from a stream of its own, so the
  // voltages' noise and the added DGU are the same for a seed whatever is measured.
  double current_noise = 0.005;
  double noise_floor = 0.002; // the fit's weight floor (history_fit_options::noise_floor)
  int history_steps = 100;    // the measured window, in model steps of dt (one second)
  int sample_every = 5;       // a voltage sample every this many steps
  int horizon = 200;          // the candidates' rollout after the decision, in model steps
  double dt = 0.01;
  int truth_refine = 16;   // the truth's RK4 step is dt / truth_refine
  int bound_refine = 8;    // sampled_bounds' numerical reference, RK4 at dt / bound_refine
  int posterior_draws = 8; // starts drawn from the fit's posterior for the bounds
  double posterior_sigmas = 2.0;
  std::vector<int> buses = {0, 2}; // a candidate per bus the added DGU joins
  double added_line_r = 0.4, added_line_l = 0.8;
  double peak_limit = 0.5; // the limit on the peak line current (A)
};

// Predicted against actual on one channel group over the horizon (row 0, the shared decision
// time, left out).
struct lab_channel_error {
  std::string channels;  // "voltage", "dgu_current" or "line_current"
  double rmse = 0;       // over every future sample of the group
  double peak_error = 0; // the largest |predicted - actual| over the samples and the group
};

struct lab_candidate {
  std::string name;              // "bus<k>"
  int bus = -1;                  // the bus the added DGU's line joins
  action_card predicted, actual; // the model's card from the estimate; the truth's from the truth
  card_bounds bounds;            // sampled_bounds on the predicted card
  std::vector<lab_channel_error> errors;
  // The books per model step: the largest |model - truth| of the step's dissipated energy and of
  // its external work, and the largest |residual| of each (the truth's summed over its substeps).
  double loss_step_error = 0, work_step_error = 0;
  double model_residual = 0, truth_residual = 0;
  bool covered = true; // every |predicted - actual| card entry within its bound
  // The futures, every readout channel (the candidate's network's readout order, named by
  // microgrid_channel_names) at model steps 0 .. horizon: the model's from the estimate, the
  // envelope of the model's from the estimate and every posterior draw (the spread the bounds
  // sample, without their numerical-error term), and the truth's from the true state.
  std::vector<vecd> predicted_path, path_lo, path_hi, actual_path;
};

struct microgrid_lab_result {
  microgrid_lab_scenario scenario;
  // The actual network: its buses (0 .. buses - 1, one DGU each) and lines. A candidate adds
  // bus `buses` and a line from its bus to it.
  int buses = 4;
  std::vector<line_spec> lines;
  // The measured history: the channels (indices into the actual network's readout, named by
  // microgrid_channel_names), each sample's time (s, the decision at 0) and its values; the
  // truth's readouts and the fit's (from its x_start) at every model step of the window.
  std::vector<int> history_channels;
  std::vector<double> history_t;
  std::vector<vecd> history_samples;
  std::vector<vecd> past_truth, past_fit;
  history_fit_result fit;
  bool fit_admitted = false;
  // Why the lab gave no verdict whatever the bounds say (as run_query does): the estimate is not
  // admitted, or the bounds hold no posterior draw. Empty when the ranking stands.
  std::string abstained;
  double estimate_voltage_error = 0, estimate_current_error = 0; // max |x_now - truth| at the
                                                                 // decision, V and A
  std::vector<card_entry> spec;
  std::vector<card_limit> limits;
  card_objective objective;
  std::vector<lab_candidate> candidates;
  ranking predicted; // from the model's cards and bounds
  ranking actual;    // the truth's cards with zero bounds
  int chosen = -1;   // the candidate executed in the truth (predicted.best; -1 on abstain)
  // The truth's score of the choice minus the truth's best admitted score. NaN (null in the JSON)
  // when it has no meaning: the lab abstained, the choice breaks a limit in the truth, or the truth
  // admits no candidate.
  double regret = std::numeric_limits<double>::quiet_NaN();
  bool chosen_breaks_limit = false; // the executed choice is rejected by the truth's own card
  // Every certified statement checked against the truth: pairwise orders (order[a][b] = +1) and
  // feasibility verdicts (admitted or rejected).
  int certified_orders = 0, wrong_orders = 0;
  int certified_feasibility = 0, wrong_feasibility = 0;
};

microgrid_lab_result run_microgrid_lab(const microgrid_lab_scenario &scenario);

// The lab's named scenarios, for a seed:
// - "honest": the defaults. Noisy bus voltages only (5 mV); the currents are inferred, the bounds
//   are wide, and most seeds abstain (9 of seeds 1 to 12, the rest inconclusive).
// - "certifying": every current measured as well, with the same noise (5 mA). The estimate's
//   current error falls from 36-108 mA to 1-2 mA, and certified verdicts and orders occur (seeds 1
//   to 12: 5 certified, 3 inconclusive, 4 abstaining because both candidates are certified to
//   break the limit). It is a better-instrumented network, not the same one measured more kindly.
// Throws std::invalid_argument for another name.
microgrid_lab_scenario microgrid_lab_preset(const std::string &name, std::uint64_t seed = 1);
std::vector<std::string> microgrid_lab_presets();

// The readout channels' names for a microgrid of `buses` DGUs and `lines` lines, in the readout's
// order: "v<k>" and "i<k>" per DGU (its bus voltage and its current), then "line<j>" per line.
std::vector<std::string> microgrid_channel_names(int buses, int lines);

// The cards, the ranking, the choice and the predicted-against-actual table, as text or as one
// JSON object (with `paths`, the network, the history and every candidate's futures too).
std::string lab_report(const microgrid_lab_result &r);
std::string lab_json(const microgrid_lab_result &r, bool paths = false);

} // namespace ph
} // namespace cvc

#endif

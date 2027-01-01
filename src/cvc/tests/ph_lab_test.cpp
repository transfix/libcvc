/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::ph's microgrid lab (inc/cvc/ph/microgrid_lab.h): the C-PHAST lab loop on the four-DGU chain,
// estimated from noisy bus voltages, its candidates (the added DGU at bus 0 or bus 2) predicted,
// carded and ranked in the model, then run in the truth (RK4 at dt / 16) and scored.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cvc/ph/microgrid_lab.h>
#include <gtest/gtest.h>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace cvc::ph;

TEST(PhLab, ARunIsDeterministicForItsSeed) {
  microgrid_lab_scenario s;
  s.seed = 3;
  const microgrid_lab_result a = run_microgrid_lab(s), b = run_microgrid_lab(s);
  EXPECT_EQ(lab_report(a), lab_report(b));
  EXPECT_EQ(lab_json(a), lab_json(b));
  s.seed = 4;
  EXPECT_NE(lab_json(run_microgrid_lab(s)), lab_json(a));
  ASSERT_EQ(a.candidates.size(), 2u);
  EXPECT_EQ(a.candidates[0].name, "bus0");
  EXPECT_EQ(a.candidates[1].name, "bus2");
}

TEST(PhLab, NoCertificateDisagreesWithTheTruth) {
  const int seeds = 6;
  int orders = 0, feas = 0, admitted = 0, chosen = 0, agree = 0, covered = 0;
  double v_rmse = 0, i_rmse = 0, l_rmse = 0, v_peak = 0, l_peak = 0, residual = 0, loss_step = 0;
  for (int k = 1; k <= seeds; ++k) {
    microgrid_lab_scenario s;
    s.seed = k;
    const microgrid_lab_result r = run_microgrid_lab(s);
    EXPECT_EQ(r.wrong_orders, 0) << "seed " << k << "\n" << lab_report(r);
    EXPECT_EQ(r.wrong_feasibility, 0) << "seed " << k << "\n" << lab_report(r);
    orders += r.certified_orders;
    feas += r.certified_feasibility;
    admitted += r.fit_admitted;
    if (r.chosen >= 0) {
      ++chosen;
      agree += r.chosen == r.actual.best;
    } else {
      // An abstain has no regret: NaN here, null in the JSON, no regret line in the report.
      EXPECT_TRUE(std::isnan(r.regret)) << "seed " << k;
      EXPECT_NE(lab_json(r).find("\"regret\":null"), std::string::npos) << "seed " << k;
      EXPECT_EQ(lab_report(r).find("regret"), std::string::npos) << "seed " << k;
    }
    if (r.chosen_breaks_limit)
      EXPECT_TRUE(std::isnan(r.regret)) << "seed " << k;
    for (const lab_candidate &c : r.candidates) {
      covered += c.covered;
      v_rmse = std::max(v_rmse, c.errors[0].rmse);
      i_rmse = std::max(i_rmse, c.errors[1].rmse);
      l_rmse = std::max(l_rmse, c.errors[2].rmse);
      v_peak = std::max(v_peak, c.errors[0].peak_error);
      l_peak = std::max(l_peak, c.errors[2].peak_error);
      residual = std::max(residual, c.model_residual);
      loss_step = std::max(loss_step, c.loss_step_error);
    }
  }
  std::cout << "PhLab over " << seeds << " seeds: " << admitted << " estimates admitted, " << orders
            << " certified orders, " << feas << " certified feasibility verdicts, " << chosen
            << " choices (" << agree << " the truth's best), " << covered << "/" << 2 * seeds
            << " cards inside their bounds\n  worst RMSE " << 1e3 * v_rmse << " mV, "
            << 1e3 * i_rmse << " mA DGU, " << 1e3 * l_rmse << " mA line; worst peak "
            << 1e3 * v_peak << " mV, " << 1e3 * l_peak << " mA line; model |residual| " << residual
            << ", per-step loss error " << loss_step << " J\n";
  RecordProperty("certified_orders", orders);
  RecordProperty("agree", agree);
  // The lab makes claims: some certified statements, every estimate admitted.
  EXPECT_EQ(admitted, seeds);
  EXPECT_GT(orders + feas, 0);
  // Every card inside its sampled bound (12/12 measured).
  EXPECT_EQ(covered, 2 * seeds);
  // Measured over seeds 1 .. 6 with 5 mV noise, 2 s ahead: worst RMSE 4.0 mV on the bus voltages,
  // 42 mA on the DGU currents and 42 mA on the line currents; worst peak errors 7.7 mV and 102 mA
  // (the hidden currents carry the estimate's error, as in the query test). The limits are about
  // twice those: a regression in the fit or the transition shows, the seed-to-seed spread does not.
  EXPECT_LT(v_rmse, 8e-3);
  EXPECT_LT(i_rmse, 8e-2);
  EXPECT_LT(l_rmse, 8e-2);
  EXPECT_LT(v_peak, 1.5e-2);
  EXPECT_LT(l_peak, 0.2);
  // The model's books close to rounding (1.2e-7 J measured) and its per-step loss follows the
  // truth's to 6.1e-4 J.
  EXPECT_LT(residual, 1e-6);
  EXPECT_LT(loss_step, 2e-3);
}

TEST(PhLab, TheDefaultsAreTheHonestPreset) {
  for (std::uint64_t seed : {2u, 5u}) {
    microgrid_lab_scenario s;
    s.seed = seed;
    EXPECT_EQ(lab_json(run_microgrid_lab(s), true),
              lab_json(run_microgrid_lab(microgrid_lab_preset("honest", seed)), true));
  }
  EXPECT_THROW(microgrid_lab_preset("kind"), std::invalid_argument);
  EXPECT_EQ(microgrid_lab_presets(), (std::vector<std::string>{"honest", "certifying"}));
  EXPECT_EQ(lab_measure_from_string("dgu_currents"), lab_measure::dgu_currents);
  EXPECT_THROW(lab_measure_from_string("power"), std::invalid_argument);
}

// What is measured changes what the operator knows, not what happens: the voltages' samples, the
// added DGU and the truth are the same for a seed whatever is measured.
TEST(PhLab, MeasuringCurrentsChangesOnlyTheEstimate) {
  microgrid_lab_scenario v;
  v.seed = 3;
  microgrid_lab_scenario a = v;
  a.measure = lab_measure::all_currents;
  microgrid_lab_scenario d = v;
  d.measure = lab_measure::dgu_currents;
  const microgrid_lab_result rv = run_microgrid_lab(v), ra = run_microgrid_lab(a),
                             rd = run_microgrid_lab(d);
  ASSERT_EQ(rv.history_channels.size(), 4u);
  ASSERT_EQ(rd.history_channels.size(), 8u);
  ASSERT_EQ(ra.history_channels.size(), 11u);
  ASSERT_EQ(rv.history_samples.size(), ra.history_samples.size());
  for (size_t k = 0; k < rv.history_samples.size(); ++k)
    for (size_t j = 0; j < 4; ++j) {
      EXPECT_EQ(rv.history_samples[k][j], ra.history_samples[k][j]);
      EXPECT_EQ(rv.history_samples[k][j], rd.history_samples[k][j]);
    }
  for (size_t c = 0; c < rv.candidates.size(); ++c) {
    EXPECT_EQ(rv.candidates[c].actual_path, ra.candidates[c].actual_path);
    EXPECT_EQ(rv.candidates[c].actual.values, ra.candidates[c].actual.values);
  }
  // Measuring the currents pins the hidden ones down: the estimate's current error falls.
  EXPECT_LT(ra.estimate_current_error, 0.5 * rv.estimate_current_error)
      << lab_report(rv) << lab_report(ra);
  EXPECT_NE(lab_report(ra).find("every current"), std::string::npos);
}

TEST(PhLab, ThePathsHoldTheFutures) {
  microgrid_lab_scenario s;
  s.seed = 4;
  const microgrid_lab_result r = run_microgrid_lab(s);
  ASSERT_EQ(r.lines.size(), 3u);
  EXPECT_EQ(r.buses, 4);
  ASSERT_EQ(r.past_truth.size(), size_t(s.history_steps + 1));
  ASSERT_EQ(r.past_fit.size(), r.past_truth.size());
  ASSERT_EQ(r.history_t.size(), r.history_samples.size());
  EXPECT_DOUBLE_EQ(r.history_t.front(), -s.history_steps * s.dt);
  EXPECT_DOUBLE_EQ(r.history_t.back(), 0.0);
  // The fit through the window lands on the estimate, where every prediction starts.
  for (int b = 0; b < 8; ++b)
    EXPECT_NEAR(r.past_fit.back()[b], r.candidates[0].predicted_path[0][b], 1e-9) << b;
  const std::vector<std::string> names = microgrid_channel_names(5, 4);
  ASSERT_EQ(names.size(), 14u);
  EXPECT_EQ(names[8], "v4");
  EXPECT_EQ(names[13], "line3");
  for (const lab_candidate &c : r.candidates) {
    ASSERT_EQ(c.predicted_path.size(), size_t(s.horizon + 1));
    ASSERT_EQ(c.actual_path.size(), c.predicted_path.size());
    ASSERT_EQ(c.path_lo.size(), c.predicted_path.size());
    for (size_t k = 0; k < c.predicted_path.size(); ++k) {
      ASSERT_EQ(c.predicted_path[k].size(), 14u);
      for (size_t j = 0; j < 14; ++j) {
        EXPECT_LE(c.path_lo[k][j], c.predicted_path[k][j]);
        EXPECT_GE(c.path_hi[k][j], c.predicted_path[k][j]);
      }
    }
    // Both futures start from the decision: the truth from the true state, the model from the
    // estimate, so the four buses' voltages differ there by the estimate's error at most.
    for (int b = 0; b < 4; ++b)
      EXPECT_LE(std::fabs(c.predicted_path[0][2 * b] - c.actual_path[0][2 * b]),
                r.estimate_voltage_error + 1e-12);
    // The truth's past ends where its future starts (the four buses and three lines).
    for (int b = 0; b < 8; ++b)
      EXPECT_DOUBLE_EQ(r.past_truth.back()[b], c.actual_path[0][b]);
    for (int j = 0; j < 3; ++j)
      EXPECT_DOUBLE_EQ(r.past_truth.back()[8 + j], c.actual_path[0][10 + j]);
  }
  const std::string with = lab_json(r, true), without = lab_json(r);
  for (const char *key : {"\"predicted_path\"", "\"path_lo\"", "\"actual_path\"", "\"history\"",
                          "\"lines\"", "\"order\""})
    EXPECT_NE(with.find(key), std::string::npos) << key;
  EXPECT_EQ(without.find("\"predicted_path\""), std::string::npos);
  EXPECT_NE(without.find("\"order\""), std::string::npos);
}

// The certifying preset measures every current too, with the voltages' noise: the hidden currents
// the honest preset infers to 36-108 mA are then known to 1-2 mA, and the ranking certifies.
TEST(PhLab, TheCertifyingPresetCertifies) {
  int certified = 0, inconclusive = 0, abstained = 0, orders = 0, feas = 0, chosen = 0, best = 0;
  double current_error = 0, peak_bound = 0;
  for (std::uint64_t k = 1; k <= 6; ++k) {
    const microgrid_lab_result r = run_microgrid_lab(microgrid_lab_preset("certifying", k));
    EXPECT_EQ(r.wrong_orders, 0) << "seed " << k << "\n" << lab_report(r);
    EXPECT_EQ(r.wrong_feasibility, 0) << "seed " << k << "\n" << lab_report(r);
    EXPECT_TRUE(r.fit_admitted) << "seed " << k;
    certified += r.predicted.outcome == verdict::certified;
    inconclusive += r.predicted.outcome == verdict::inconclusive;
    abstained += r.predicted.outcome == verdict::abstain;
    orders += r.certified_orders;
    feas += r.certified_feasibility;
    if (r.chosen >= 0) {
      ++chosen;
      best += r.chosen == r.actual.best;
    }
    current_error = std::max(current_error, r.estimate_current_error);
    for (const lab_candidate &c : r.candidates)
      peak_bound = std::max(peak_bound, c.bounds.delta[0]);
  }
  std::cout << "PhLab certifying over 6 seeds: " << certified << " certified, " << inconclusive
            << " inconclusive, " << abstained << " abstain; " << orders << " orders, " << feas
            << " feasibility verdicts; " << best << "/" << chosen << " choices the truth's best; "
            << "current error <= " << 1e3 * current_error << " mA, peak bound <= " << peak_bound
            << " A\n";
  // Measured: seeds 1, 2, 3 certified, 4 and 5 inconclusive (their losses differ by about 1 mJ),
  // 6 abstaining (both candidates certified to break the 0.5 A limit, as they do); every one of
  // the 12 feasibility verdicts certified; the current error 1.8 mA at most, the peak bound 6 mA.
  EXPECT_GE(certified, 3);
  EXPECT_EQ(feas, 12);
  EXPECT_EQ(best, chosen);
  EXPECT_LT(current_error, 5e-3);
  EXPECT_LT(peak_bound, 0.02);
}

// As run_query: no verdict rests on bounds that hold no posterior draw.
TEST(PhLab, BoundsWithoutDrawsAbstain) {
  microgrid_lab_scenario s;
  s.seed = 4; // inconclusive with its draws: two feasibility verdicts and a choice
  s.posterior_draws = 0;
  const microgrid_lab_result r = run_microgrid_lab(s);
  EXPECT_FALSE(r.abstained.empty());
  EXPECT_EQ(r.predicted.outcome, verdict::abstain);
  EXPECT_EQ(r.chosen, -1);
  EXPECT_EQ(r.certified_orders + r.certified_feasibility, 0);
  for (feasibility f : r.predicted.feasible)
    EXPECT_EQ(f, feasibility::unresolved);
  EXPECT_NE(lab_report(r).find("abstained: no posterior draws"), std::string::npos);
  EXPECT_NE(lab_json(r).find("\"abstained\":\"no posterior draws"), std::string::npos);
}

TEST(PhLab, AScenarioIsChecked) {
  microgrid_lab_scenario s;
  s.buses = {5};
  EXPECT_THROW(run_microgrid_lab(s), std::invalid_argument);
  s.buses = {};
  EXPECT_THROW(run_microgrid_lab(s), std::invalid_argument);
  s = microgrid_lab_scenario{};
  s.horizon = 0;
  EXPECT_THROW(run_microgrid_lab(s), std::invalid_argument);
  // A meaningless noise, posterior or limit is refused, not run into a normal-looking report.
  s = microgrid_lab_scenario{};
  s.noise = -0.005;
  EXPECT_THROW(run_microgrid_lab(s), std::invalid_argument);
  s.noise = std::nan("");
  EXPECT_THROW(run_microgrid_lab(s), std::invalid_argument);
  s = microgrid_lab_scenario{};
  s.posterior_draws = -1;
  EXPECT_THROW(run_microgrid_lab(s), std::invalid_argument);
  s = microgrid_lab_scenario{};
  s.posterior_sigmas = -1;
  EXPECT_THROW(run_microgrid_lab(s), std::invalid_argument);
  s = microgrid_lab_scenario{};
  s.peak_limit = std::nan("");
  EXPECT_THROW(run_microgrid_lab(s), std::invalid_argument);
  s = microgrid_lab_scenario{};
  s.current_noise = -1e-3;
  EXPECT_THROW(run_microgrid_lab(s), std::invalid_argument);
  s = microgrid_lab_scenario{};
  s.noise_floor = 0;
  EXPECT_THROW(run_microgrid_lab(s), std::invalid_argument);
}

} // namespace

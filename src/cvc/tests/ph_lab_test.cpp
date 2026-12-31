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
#include <cvc/ph/microgrid_lab.h>
#include <gtest/gtest.h>
#include <iostream>
#include <string>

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
}

} // namespace

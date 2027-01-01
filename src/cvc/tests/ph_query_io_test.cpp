/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::ph query files ("cvc-ph-query/1"): the round trip, the reader's strictness, and a query on
// the four-DGU chain run from a file against the same steps called directly.

#include <cstdio>
#include <cvc/ph/microgrid.h>
#include <cvc/ph/query_io.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <string>

using namespace cvc::ph;

namespace {

const std::vector<line_spec> kChain = {{0, 1, 0.3, 0.8}, {1, 2, 0.4, 0.8}, {2, 3, 0.5, 0.8}};

// The chain from a known physical state under held inputs, its bus voltages sampled every 5 steps
// of RK4 at dt / 16; the candidates add a DGU and a 0.4 ohm line at bus 0 or at bus 2.
query_spec chain_query(const microgrid &now) {
  query_spec q;
  q.system = now.system;
  const vecd u = {-0.1, 1.0, -0.15, 1.1, -0.12, 0.95, -0.08, 1.05};
  const vecd x_true = storage_from_efforts(
                          now.system, {1.0, 0.1, 1.1, -0.05, 0.9, 0.2, 1.05, 0.0, 0.05, -0.02, 0.0})
                          .x;
  q.h.inputs.assign(100, u);
  q.h.channels = voltage_channels(now);
  transition_opts fine;
  fine.scheme = step_scheme::rk4;
  fine.dt = 0.01 / 16;
  vecd x = x_true, e(now.system.state_dim());
  for (int k = 0; k <= 100; ++k) {
    if (k % 5 == 0) {
      now.system.readout(x.data(), e.data());
      vecd row;
      for (int c : q.h.channels)
        row.push_back(e[c]);
      q.h.sample_steps.push_back(k);
      q.h.samples.push_back(row);
    }
    if (k < 100)
      for (int j = 0; j < 16; ++j)
        step(now.system, fine, u.data(), x.data());
  }
  microgrid_prior(now, q.fit.prior_mean, q.fit.prior_scale);
  const law_ptr dgu = reference_dgu();
  const vecd added = storage_from_efforts(make_microgrid(dgu, 1, {}).system, {1.0, 0.1}).x;
  vecd uc = u;
  uc.insert(uc.end(), {-0.1, 1.0});
  for (int bus : {0, 2}) {
    std::vector<line_spec> lines = kChain;
    lines.push_back({bus, 4, 0.4, 0.8});
    query_candidate c;
    c.name = "bus" + std::to_string(bus);
    c.own_system = true;
    c.system = make_microgrid(dgu, 5, lines).system;
    c.added = {{"dgu4", added}, {"line3", {0.0}}};
    c.inputs = uc;
    q.candidates.push_back(std::move(c));
  }
  q.steps = 200;
  const microgrid five = make_microgrid(dgu, 5, kChain);
  std::vector<int> lines_out = line_current_channels(five);
  lines_out.push_back(lines_out.back() + 1); // the added line's current
  q.card = {{"peak_line_current", summary::max_abs, lines_out},
            {"min_voltage", summary::min, voltage_channels(five)},
            {"max_voltage", summary::max, voltage_channels(five)},
            {"loss", summary::total_loss, {}}};
  q.limits = {{"peak_line_current", 0.5, true}};
  q.objective = {{"loss"}, {1.0}, {}};
  // Off the defaults, so a reader that dropped these keys would fail the tests below.
  q.fit.step.substeps = 3;
  q.bounds.draws = 6;
  q.bounds.seed = 50;
  q.bounds.sigmas = 1.5;
  q.bounds.refine = 4;
  return q;
}

// Throws std::runtime_error whose message names `key`.
void expect_rejected(const std::string &json, const std::string &key) {
  try {
    parse_query(json);
    ADD_FAILURE() << "accepted a file that should name '" << key << "'";
  } catch (const std::runtime_error &e) {
    EXPECT_NE(std::string(e.what()).find(key), std::string::npos)
        << "message '" << e.what() << "' does not name '" << key << "'";
  }
}

std::string replaced(std::string s, const std::string &from, const std::string &to) {
  const size_t at = s.find(from);
  EXPECT_NE(at, std::string::npos) << "'" << from << "' not in the file";
  if (at != std::string::npos)
    s.replace(at, from.size(), to);
  return s;
}

} // namespace

TEST(PhQueryIo, AFileReadsBackTheSame) {
  const microgrid now = make_microgrid(reference_dgu(), 4, kChain);
  const query_spec q = chain_query(now);
  const std::string text = query_json(q);
  const query_spec back = parse_query(text);
  EXPECT_EQ(query_json(back), text);
  EXPECT_EQ(back.h.inputs, q.h.inputs);
  EXPECT_EQ(back.h.samples, q.h.samples);
  EXPECT_EQ(back.h.channels, q.h.channels);
  EXPECT_EQ(back.fit.prior_scale, q.fit.prior_scale);
  ASSERT_EQ(back.candidates.size(), 2u);
  EXPECT_EQ(back.candidates[1].name, "bus2");
  EXPECT_EQ(back.candidates[1].added.at("dgu4"), q.candidates[1].added.at("dgu4"));
  EXPECT_EQ(back.candidates[1].system.state_dim(), q.candidates[1].system.state_dim());
  EXPECT_EQ(back.card[0].channels, q.card[0].channels);
  EXPECT_EQ(back.bounds.seed, 50u);
  EXPECT_EQ(back.fit.step.dt, q.fit.step.dt);
  EXPECT_EQ(back.fit.step.substeps, 3);
  EXPECT_EQ(back.fit.step.scheme, q.fit.step.scheme);
  EXPECT_EQ(back.bounds.sigmas, 1.5);
  EXPECT_EQ(back.bounds.refine, 4);
  EXPECT_EQ(back.bounds.draws, 6);

  // The shorthand: one input held over "steps" steps; a candidate without a system is the actual
  // system under other inputs.
  const size_t a = text.find("\"inputs\": [["), b = text.find("\"sample_steps\"");
  ASSERT_NE(a, std::string::npos);
  ASSERT_NE(b, std::string::npos);
  std::string held = text;
  held.replace(a, b - a,
               "\"input\": [-0.1, 1.0, -0.15, 1.1, -0.12, 0.95, -0.08, 1.05], \"steps\": 100, ");
  held = replaced(held, "\"candidates\": [",
                  "\"candidates\": [{\"name\": \"same\", \"inputs\": [0, 1, 0, 1, 0, 1, 0, 1]},");
  const query_spec short_form = parse_query(held);
  EXPECT_EQ(short_form.h.inputs, q.h.inputs);
  ASSERT_EQ(short_form.candidates.size(), 3u);
  EXPECT_FALSE(short_form.candidates[0].own_system);
  expect_rejected(replaced(held, "\"steps\": 100, ", "\"steps\": 100, \"inputs\": [], "),
                  "history");
  expect_rejected(replaced(held, "\"steps\": 100, ", "\"steps\": 1e12, "), "history.steps");
}

TEST(PhQueryIo, TheReaderNamesWhatIsWrong) {
  const microgrid now = make_microgrid(reference_dgu(), 4, kChain);
  const std::string text = query_json(chain_query(now));
  expect_rejected(replaced(text, "\"steps\": 200", "\"steps\": 200, \"horizon\": 2"), "horizon");
  expect_rejected(replaced(text, "\"noise\": 0", "\"noise\": 0, \"noize\": 0"), "noize");
  expect_rejected(replaced(text, "\"noise\": 0", "\"noise\": 1e999"), "fit.noise");
  expect_rejected(replaced(text, "\"noise\": 0", "\"noise\": \"nan\""), "fit.noise");
  expect_rejected(replaced(text, "\"noise\": 0", "\"noise\": [0]"), "fit.noise");
  expect_rejected(replaced(text, "\"steps\": 200", "\"steps\": 2.5"), "steps");
  expect_rejected(replaced(text, "\"prior_mean\": [", "\"prior_mean\": [1, "), "fit.prior_mean");
  expect_rejected(replaced(text, "\"channels\": [0, 2, 4, 6]", "\"channels\": [0, 2, 4]"),
                  "history.samples[0]");
  expect_rejected(replaced(text, "\"kind\": \"min\"", "\"kind\": \"least\""), "card[1].kind");
  expect_rejected(replaced(text, "\"entry\": \"peak_line_current\"", "\"entry\": \"peak\""),
                  "limits[0].entry");
  expect_rejected(replaced(text, "\"upper\": true", "\"upper\": 1"), "limits[0].upper");
  expect_rejected(replaced(text, "\"weights\": [1]", "\"weights\": [1, 2]"), "objective.weights");
  expect_rejected(replaced(text, "\"kind\": \"sampled\"", "\"kind\": \"exact\""), "bounds.kind");
  expect_rejected(replaced(text, "\"inputs\": [-0.10000000000000001", "\"inputs\": [0, -0.1"),
                  "candidates[0].inputs");
  expect_rejected(replaced(text, "cvc-ph-query/1", "cvc-ph-query/2"), "format");
  expect_rejected(replaced(text, "\"dt\": ", "\"dt\": -"), "step");
  expect_rejected(replaced(text, "\"scheme\": \"split\"", "\"scheme\": \"bogus\""), "step.scheme");
  expect_rejected(replaced(text, "\"space\": \"efforts\"", "\"space\": \"bogus\""), "fit.space");
  expect_rejected(replaced(text, "\"steps\": 200", "\"steps\": 200, \"steps\": 5"), "steps");
  expect_rejected(replaced(text, "\"draws\": 6", "\"draws\": 4294967296"), "bounds.draws");
  expect_rejected(replaced(text, "\"draws\": 6", "\"draws\": 0"), "bounds.draws");
  expect_rejected(replaced(text, "\"refine\": 4", "\"refine\": 4294967297"), "bounds.refine");
  expect_rejected("[1, 2]", "query");
  expect_rejected("{\"format\": \"cvc-ph-query/1\"}", "system");
}

TEST(PhQueryIo, AQueryFromAFileRanksAsTheStepsDo) {
  const microgrid now = make_microgrid(reference_dgu(), 4, kChain);
  const query_spec q = parse_query(query_json(chain_query(now)));
  const query_result r = run_query(q);
  EXPECT_TRUE(r.admitted);
  EXPECT_GE(r.draws, 4);

  // The same four steps called directly.
  const history_fit_result f = fit_history(now.system, q.h, q.fit);
  const std::vector<vecd> draws = posterior_states(now.system, q.h, q.fit, f, 6, 50, 1.5);
  std::vector<action_card> cards;
  std::vector<card_bounds> bounds;
  for (const query_candidate &c : q.candidates) {
    const vecd x0 = assign_state(now.system, f.x_now, c.system, c.added);
    cards.push_back(make_card(
        c.name, consequences(c.system, rollout(c.system, q.fit.step, x0, c.inputs, 200), c.inputs),
        q.card));
    std::vector<vecd> starts;
    for (const vecd &d : draws)
      starts.push_back(assign_state(now.system, d, c.system, c.added));
    bounds.push_back(
        sampled_bounds(c.system, q.fit.step, x0, c.inputs, 200, q.card, starts, {}, 4));
  }
  const ranking direct = rank_candidates(cards, bounds, q.limits, q.objective);
  EXPECT_EQ(r.rank.best, direct.best);
  EXPECT_EQ(r.rank.outcome, direct.outcome);
  EXPECT_EQ(r.rank.order, direct.order);
  EXPECT_EQ(r.rank.feasible, direct.feasible);
  EXPECT_EQ(r.rank.score, direct.score);
  EXPECT_EQ(r.rank.score_bound, direct.score_bound);
  for (size_t i = 0; i < cards.size(); ++i)
    EXPECT_EQ(r.cards[i].values, cards[i].values);

  const std::string text = query_report(q, r), json = query_report_json(q, r);
  EXPECT_NE(text.find("candidate bus0"), std::string::npos);
  EXPECT_NE(text.find("bus0 vs bus2"), std::string::npos);
  EXPECT_NE(json.find("\"ranking\""), std::string::npos);
  EXPECT_TRUE(r.abstained.empty());
  std::cout << text;
}

// A fit the query does not admit gives cards but no decision; bounds "none" give zero bounds and
// orders that are nominal, not certified.
TEST(PhQueryIo, NoDecisionRestsOnARejectedEstimate) {
  const microgrid now = make_microgrid(reference_dgu(), 4, kChain);
  query_spec q = chain_query(now);
  q.max_optimality = 1e-300; // no fit is this stationary
  const query_result r = run_query(q);
  EXPECT_FALSE(r.admitted);
  EXPECT_FALSE(r.abstained.empty());
  EXPECT_EQ(r.rank.outcome, verdict::abstain);
  EXPECT_EQ(r.rank.best, -1);
  for (const auto &row : r.rank.order)
    for (int v : row)
      EXPECT_EQ(v, 0);
  EXPECT_EQ(r.cards.size(), 2u);
  EXPECT_NE(query_report(q, r).find("not admitted"), std::string::npos);
  EXPECT_NE(query_report_json(q, r).find("\"outcome\": \"abstain\""), std::string::npos);

  q = chain_query(now);
  q.bounds.sampled = false;
  const query_result n = run_query(q);
  EXPECT_TRUE(n.admitted);
  EXPECT_EQ(n.draws, 0);
  for (double b : n.rank.score_bound)
    EXPECT_EQ(b, 0.0);
  for (const card_bounds &b : n.bounds)
    for (double d : b.delta)
      EXPECT_EQ(d, 0.0);
  EXPECT_EQ(query_report(q, n).find("certified,"), std::string::npos);
}

// load_query resolves a system path against the query file's directory, not the working one.
TEST(PhQueryIo, ASystemPathIsRelativeToTheQueryFile) {
  const microgrid now = make_microgrid(reference_dgu(), 4, kChain);
  const query_spec q = chain_query(now);
  namespace fs = std::filesystem;
  const fs::path base = fs::temp_directory_path() / "ph_query_io";
  fs::create_directories(base);
  fs::path where; // a directory of our own: create_directory is false when the name is taken
  for (int i = 0; i < 1000 && !fs::create_directory(where = base / std::to_string(i)); ++i) {
  }
  ASSERT_TRUE(fs::is_directory(where));
  const std::string dir = where.string();
  { std::ofstream(dir + "/chain.json") << system_json(q.system); }
  std::string text = query_json(q);
  const size_t a = text.find("\"system\": ") + 10, b = text.find(",\n \"step\"");
  ASSERT_LT(a, b);
  text.replace(a, b - a, "\"chain.json\"");
  { std::ofstream(dir + "/q.json") << text; }
  const query_spec back = load_query(dir + "/q.json");
  EXPECT_EQ(query_json(back), query_json(q));
  try {
    load_query(dir + "/missing.json");
    ADD_FAILURE() << "read a file that is not there";
  } catch (const std::runtime_error &e) {
    EXPECT_NE(std::string(e.what()).find("missing.json"), std::string::npos);
  }
  std::error_code ec;
  fs::remove_all(where, ec);
}

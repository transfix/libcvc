/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::ph query files ("cvc-ph-query/1") and their runner: the four steps of query.h from one
// JSON file (docs/PH_COMPOSE.md, "Query files").
//
// {"format": "cvc-ph-query/1",
//  "system": "now.json" | {cvc-ph-system/1},      the actual system (a path: relative to the file)
//  "step": {"dt", "substeps", "scheme"},           the frozen transition (optional)
//  "history": {"inputs": [[...] per step] | "input": [...] with "steps": N,
//              "sample_steps": [...], "channels": [...], "samples": [[...] per sample]},
//  "fit": {"space": "efforts" | "state", "prior_mean", "prior_scale", "noise", "noise_floor",
//          "max_evals", "max_optimality"},
//  "candidates": [{"name", "system": path | {...} (default: the actual system),
//                  "added": {block: state}, "inputs": [...] one row held | [[...] per step]}],
//  "steps": N,                                     the horizon, in steps of step.dt
//  "card": [{"name", "kind": "max_abs" | "min" | "max" | "final_value" | "total_loss" |
//            "total_work" | "max_residual", "channels": [...]}],
//  "limits": [{"entry", "bound", "upper"}],
//  "objective": {"entries", "weights", "scales"},
//  "bounds": {"kind": "sampled" | "none", "draws", "seed", "sigmas", "refine"}}
//
// The reader is strict: an unknown key, an object where a number belongs, a non-finite number or
// a list of the wrong length throws std::runtime_error naming the key.

#ifndef __CVC_PH_QUERY_IO_H__
#define __CVC_PH_QUERY_IO_H__

#include <cstdint>
#include <cvc/ph/query.h>
#include <map>
#include <string>
#include <vector>

namespace cvc {
namespace ph {

struct query_candidate {
  std::string name;
  bool own_system = false; // false: the candidate is the actual system with other inputs
  composite system;
  std::map<std::string, vecd> added; // the states of blocks the actual system lacks
  vecd inputs;                       // one row held over every step, or one row per step
};

struct query_bounds {
  bool sampled = true; // false: every bound is zero
  int draws = 8;       // posterior draws (posterior_states)
  std::uint64_t seed = 1;
  double sigmas = 2.0;
  int refine = 8; // the reference transition's dt / refine
};

struct query_spec {
  composite system;
  history h;
  history_fit_options fit; // fit.step is the frozen transition of the fit and the rollouts
  double max_optimality = 1e-4;
  std::vector<query_candidate> candidates;
  int steps = 100;
  std::vector<card_entry> card;
  std::vector<card_limit> limits;
  card_objective objective;
  query_bounds bounds;
};

// `base_dir` resolves relative system paths (empty: the working directory).
query_spec parse_query(const std::string &json, const std::string &base_dir = "");
query_spec load_query(const std::string &path);
// Every system inline (system_json), numbers to 17 digits: parse_query reads it back the same.
std::string query_json(const query_spec &q);

struct query_result {
  history_fit_result fit;
  bool admitted = false; // fit.admitted(state_dim, max_optimality)
  int draws = 0;         // posterior draws used by the sampled bounds
  std::vector<action_card> cards;
  std::vector<card_bounds> bounds;
  ranking rank; // abstains (best -1, no order) when `abstained` is set
  // Why no decision was made although cards were: the estimate is not admitted, or sampled
  // bounds hold no posterior draw. Empty when the ranking stands.
  std::string abstained;
};

// Fits the state, gives each candidate its start (assign_state), rolls it out, cards it, bounds
// it and ranks the cards. The ranking abstains (query_result::abstained) when the estimate is not
// admitted or sampled bounds hold no draw. Throws std::invalid_argument for a candidate whose
// inputs have the wrong length.
query_result run_query(const query_spec &q);

std::string query_report(const query_spec &q, const query_result &r);      // plain text
std::string query_report_json(const query_spec &q, const query_result &r); // the same as JSON

} // namespace ph
} // namespace cvc

#endif

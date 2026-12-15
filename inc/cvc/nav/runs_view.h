/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.
*/

#ifndef __CVC_NAV_RUNS_VIEW_H__
#define __CVC_NAV_RUNS_VIEW_H__

// The run-collection reader's view (docs/roadmap/NAV_RUN_COLLECTIONS.md, RC2): it reads the
// document's choices from the state tree and writes the cells of nav_lab_runs.ari's windows, as
// replay_view and scrub_view do for theirs. A host makes one over a collection and calls update()
// each frame; it recomputes only when a choice changed.
//
//   cvc::nav::runs_view view(cvc::nav::run_collection::open({"runs/b2"}));
//   view.update(app, "");          // each frame
//
// Under `prefix` (every key below is `<prefix>.runs.*`, or `runs.*` with no prefix):
//
// The choices it reads (a missing or empty one takes its default, which it writes back):
//   runs.where         a filter in run_collection::where's language ("" : every episode)
//   runs.family, runs.role, runs.policy   quick filters on those columns ("" : all)
//   runs.columns       the Runs table's columns, comma-separated (default: world.short,
//                      world.family, world.member, world.role, policy, checkpoint, seed and pair
//                      when present, then each declared metric)
//   runs.sort          the table's sort: a column, or -column for descending ("" : the index's
//   order) runs.limit         the most rows the table shows (default 500) runs.sel           the
//   selected episode (its index; the table's selection) runs.metric        what By terrain and Map
//   aggregate (default: the first declared metric) runs.x, runs.y     the world columns By terrain
//   bins on (x) and Map adds (y) (default: the
//                      numeric world columns that vary the most worlds)
//   runs.bins          each | q<N> (N quantiles of the per-world values) | auto (each for at most
//                      12 values, else q6; the default)
//   runs.mode          mean (each policy's mean; the default) | contrast (b - a)
//   runs.a, runs.b     the contrast's two policies (default: the first two)
//   runs.resamples     the bootstrap's resamples (default 500, so a change redraws in well under
//                      a second on tens of thousands of episodes)
//   runs.training      the training the Training window shows (its index; default 0)
//   runs.train_series  its series (default: checkpoint.fitness, else the first)
//
// What it writes:
//   runs.status        "N of M episodes, K trainings, U worlds unresolved" (or the filter's error)
//   runs.choices.<x>   one a line, for combos: metric, x (numeric world columns), column (all),
//                      policy, family, role, training, train_series
//   runs.table         columns from state (`columns: {bind: runs.table.columns}`): .columns.<j>.
//                      {label, sort}, .cells.<i>.<j> (text), .keys.<i> (the episode's index),
//                      .rows (how many)
//   runs.agg           the By terrain table (write_table's form): group, bin, worlds, n, mean, lo,
//                      hi, and for a contrast p, p_holm
//   runs.chart         By terrain's chart (`chart:` bind form: .s.<k>.{label, x, y, lo, hi,
//   style}),
//                      runs.chart_title, runs.trend (a contrast's slope over runs.x, as text)
//   runs.map           Map's heatmap subtree (rows, cols, row_labels, col_labels, cells.<r>.<c>.
//                      {v, text, tip}), runs.map_title
//   runs.world         the selected episode's cells (write_table's form: column, value)
//   runs.open.*        what opening the selection would load: kind (episode | training), log,
//                      history, world (its id), world_resolved (1 or 0)
//   runs.train         the Training window's chart

#include <cstddef>
#include <cvc/nav/run_collection.h>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace nav {

class runs_view {
public:
  explicit runs_view(run_collection c);

  const run_collection &collection() const { return c_; }
  // Read the choices under `prefix` and, when any changed since the last call (or on the first),
  // write every window's cells. Returns true when it wrote.
  bool update(cvc::app &app, const std::string &prefix = "");
  // The episodes the filters keep, in the table's order (after the last update).
  const std::vector<std::size_t> &rows() const { return rows_; }
  // The selected episode's index (-1 for none), after the last update.
  long selected() const { return sel_; }

private:
  run_collection c_;
  std::string last_;
  std::vector<std::size_t> rows_;
  long sel_ = -1;
  // what the collection holds, worked out once
  std::vector<std::string> metrics_, numeric_world_, policies_, families_, roles_;
};

} // namespace nav
} // namespace cvc

#endif // __CVC_NAV_RUNS_VIEW_H__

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

#ifndef __CVC_NAV_RUN_COLLECTION_H__
#define __CVC_NAV_RUN_COLLECTION_H__

// Run collections (docs/roadmap/NAV_RUN_COLLECTIONS.md, RC1): many training runs and scored
// episodes, each keyed by the world it ran on, read as one table, filtered and grouped by the
// worlds' parameters, and aggregated with intervals that resample worlds.
//
//   run_collection c = run_collection::open({"runs/b2/index.jsonl", "runs/b3/"});
//   std::vector<std::size_t> rows = c.where("world.role == 'test' && world.amp_m >= 25");
//   run_bins bins{"world.amp_m", {}, true};                       // each value its own bin
//   run_aggregate agg = aggregate(c, rows, "metrics.reach", {"policy"}, bins);
//   run_contrast con = contrast(c, rows, "metrics.reach", "const", "state", bins);
//
// The index is cvc.nav.runs/1, JSON lines: a header, then one {"episode": {...}} or
// {"training": {...}} per line, paths relative to the index:
//
//   {"schema":"cvc.nav.runs/1","name":"...","producer":{...},"created":"...",
//    "metrics":{"reach":{"better":"higher"},"time_s":{"unit":"s","better":"lower"}},
//    "keys":["world","seed","pair"],
//    "worlds":{"families":["town.family.json"],"specs":"worlds.jsonl"}}
//   {"training":{"id":"t3","history":"runs/seed3.history.jsonl","policy":"state","seed":3,
//                "split":"<id>","role":"train"}}
//   {"episode":{"world":"<id>","family":"<id>","member":10017,"split":"<id>","role":"test",
//               "policy":"state","training":"t3","checkpoint":400,"seed":0,"pair":12,
//               "metrics":{"reach":1,"time_s":41.25},"log":"logs/ep-000123.cvcrun"}}
//
// Every episode is a row of named cells: its own fields, `metrics.<name>` for each metric, and
// `world.<param>` for each of its world's effective parameters (from the world's spec: a family
// and a member, or a spec in the collection's registry; no world is generated). `world.short` is
// the id's first 12 characters; `world.resolved` is 1 when the spec was found, else 0. A world
// id nothing resolves is kept, listed in notes(), never dropped.
//
// Statistics: a two-level cluster bootstrap (resample worlds, then episodes or pairs within each
// drawn world), percentile intervals, drawn by integer work only from splitmix64 seeded by the
// caller, so the same rows give the same numbers on every platform.

#include <cstddef>
#include <cstdint>
#include <cvc/world/world_family.h>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
namespace nav {

inline constexpr const char *kRunsSchema = "cvc.nav.runs/1";

// A cell: a number (NaN when not measured) or a text.
struct run_value {
  bool text = false;
  double num = std::numeric_limits<double>::quiet_NaN();
  std::string str;

  static run_value number(double d) { return {false, d, {}}; }
  static run_value string(std::string s) {
    return {true, std::numeric_limits<double>::quiet_NaN(), std::move(s)};
  }
  // The value as text (a number in its shortest round-trip form; "" for NaN).
  std::string as_text() const;
};

// One episode or one training: its cells by column name.
struct run_row {
  std::map<std::string, run_value> cells;
  // Its world's cells (world.<param>, ...), shared by every episode on that world; null when the
  // world is not resolved. get() looks in `cells` first, then here.
  std::shared_ptr<const std::map<std::string, run_value>> world;
  // Every cell, its own and its world's, by name.
  std::map<std::string, run_value> all_cells() const;
  // A cell, or null when the row lacks the column.
  const run_value *get(const std::string &column) const;
  double num(const std::string &column) const;       // NaN when missing or text
  std::string text(const std::string &column) const; // "" when missing
};

// A metric the header declares.
struct run_metric {
  std::string name; // without the "metrics." prefix
  std::string unit;
  int better = 0; // +1 higher is better, -1 lower, 0 not said
};

class run_collection {
public:
  // Open indexes, run logs, training histories and directories. A directory reads its
  // index.jsonl when it has one; else every index beneath it (index.jsonl or *.runs.jsonl, each
  // relative to its own directory: a campaign's cells side by side); else it is indexed in memory
  // from its run logs and histories (index_directory). Throws
  // std::runtime_error for a path that does not exist, or an index that is not cvc.nav.runs/1.
  static run_collection open(const std::vector<std::string> &paths);

  // One index's text; its relative paths resolve against `base` (a directory, or "").
  // `source` names it in the rows' `source` column and in notes.
  void add_index(const std::string &text, const std::string &base, const std::string &source);
  // The same, reading the files it names (its families and spec registry) through `read`: a path
  // (base joined with the index's relative path, '/'-separated) to the file's text, throwing when
  // there is none. A data decoder reads them from its dataset's files this way.
  void add_index(const std::string &text, const std::string &base, const std::string &source,
                 const std::function<std::string(const std::string &)> &read);
  // A cvc.world_family/1 file's text: its members resolve.
  void add_family(const std::string &family_json);
  // world_registry lines ({"id": ..., "spec": {...}} or a bare spec per line): those ids resolve.
  void add_specs(const std::string &registry_jsonl);

  const std::vector<run_row> &episodes() const { return episodes_; }
  const std::vector<run_row> &trainings() const { return trainings_; }
  const std::vector<run_metric> &metrics() const { return metrics_; }
  // The pairing keys (the first index's "keys", default world, seed, pair).
  const std::vector<std::string> &keys() const { return keys_; }
  // Every column any episode has, sorted.
  std::vector<std::string> columns() const;
  // What was skipped or not resolved, one note each.
  const std::vector<std::string> &notes() const { return notes_; }

  // The episodes for which `expr` holds, in order. The language: column names (letters, digits,
  // `_`, `.`, `:`; or `backquoted`), numbers, 'text' or "text", ==, !=, <, <=, >, >=, &&, ||, !,
  // parentheses, and `column in [v, ...]`. A comparison with a missing cell, or between a number
  // and a text, is false. An empty expression selects every episode. Throws
  // std::invalid_argument for a malformed expression.
  std::vector<std::size_t> where(const std::string &expr) const;
  // All episode indices.
  std::vector<std::size_t> all() const;

  // The resolved world columns of an id ("world.<param>" -> value), empty when unresolved.
  std::map<std::string, run_value> world_columns(const std::string &world_id) const;

private:
  void finish_row(run_row &r);
  void resolve_all();

  std::vector<run_row> episodes_;
  std::vector<run_row> trainings_;
  std::vector<run_metric> metrics_;
  std::vector<std::string> keys_;
  std::vector<std::string> notes_;
  // family id -> the family; world id -> its spec's params (as cells)
  std::map<std::string, world::world_family> families_;
  std::map<std::string, std::shared_ptr<std::map<std::string, run_value>>> worlds_;
  std::map<std::pair<std::string, std::uint64_t>, std::string>
      member_ids_; // (family, member) -> id
  bool keys_set_ = false;
};

// Index what is under a directory: run logs (*.cvcrun: each arm an episode, its end record's
// numbers the metrics), training histories (*history.jsonl: trainings), and cvc.nav.runs/1
// files (*.runs.jsonl, index.jsonl) as they are. Returns the cvc.nav.runs/1 text, paths relative
// to `dir`.
std::string index_directory(const std::string &dir);

// ── statistics ──

// How rows are binned on a column. No column: one bin. `each`: each distinct value its own bin
// (text or number). `edges`: [e0, e1), [e1, e2), ..., the last closed. `quantiles` > 1: edges at
// that many quantiles of the column's per-world values.
struct run_bins {
  std::string column;
  std::vector<double> edges;
  bool each = false;
  int quantiles = 0;
};

struct run_ci {
  int resamples = 2000;
  std::uint64_t seed = 1;
  double level = 0.95;
  std::string cluster = "world"; // the column whose values are the clusters
};

struct run_cell {
  std::vector<std::string> group; // the group-by columns' values, in order
  std::string bin;                // the bin's label ("" with no binning)
  double bin_lo = std::numeric_limits<double>::quiet_NaN();
  double bin_hi = std::numeric_limits<double>::quiet_NaN();
  std::size_t clusters = 0; // worlds
  std::size_t n = 0;        // episodes (aggregate) or pairs (contrast)
  double mean = std::numeric_limits<double>::quiet_NaN();
  double lo = std::numeric_limits<double>::quiet_NaN(),
         hi = std::numeric_limits<double>::quiet_NaN();
  // Contrast only: the bootstrap's two-sided p for "mean is 0", Holm-adjusted across the cells,
  // and the interval at level 1 - (1 - level) / cells (Bonferroni), which holds for all cells
  // together.
  double p = std::numeric_limits<double>::quiet_NaN();
  double p_holm = std::numeric_limits<double>::quiet_NaN();
  double lo_all = std::numeric_limits<double>::quiet_NaN(),
         hi_all = std::numeric_limits<double>::quiet_NaN();
};

struct run_aggregate {
  std::string metric;
  std::vector<std::string> group_by;
  run_bins bins;
  run_ci ci;
  std::vector<run_cell> cells;
  std::size_t missing = 0; // rows without a number in the metric
  std::string to_json() const;
};

// The slope of the paired difference against a numeric column (least squares over the pairs),
// with the same bootstrap's interval.
struct run_trend {
  std::string column;
  double slope = std::numeric_limits<double>::quiet_NaN();
  double lo = std::numeric_limits<double>::quiet_NaN(),
         hi = std::numeric_limits<double>::quiet_NaN();
  std::size_t clusters = 0, n = 0;
};

struct run_contrast {
  std::string metric, by, a, b;
  std::vector<std::string> keys;
  run_bins bins;
  run_ci ci;
  std::vector<run_cell> cells;                // b - a
  std::size_t unpaired_a = 0, unpaired_b = 0; // keys only one policy ran
  std::size_t duplicate = 0;                  // keys a policy ran more than once (first kept)
  run_trend trend;
  std::string to_json() const;
};

// The edges `bins` resolve to over `rows`: its own edges, or its quantiles' of the per-world
// values (one value per `cluster`); empty for no column or `each`. A caller that bins several
// subsets on the same edges passes them back as `edges`.
std::vector<double> run_bin_edges(const run_collection &c, const std::vector<std::size_t> &rows,
                                  const run_bins &bins, const std::string &cluster = "world");

// The mean of `metric` per group and bin, with the cluster bootstrap's interval.
run_aggregate aggregate(const run_collection &c, const std::vector<std::size_t> &rows,
                        const std::string &metric, const std::vector<std::string> &group_by = {},
                        const run_bins &bins = {}, const run_ci &ci = {});

// B - A on `metric`, paired on the collection's keys, where `by` (default "policy") is `a` or
// `b`; per bin, with Holm and Bonferroni across the bins, and the trend over `trend_column`
// when one is given.
run_contrast contrast(const run_collection &c, const std::vector<std::size_t> &rows,
                      const std::string &metric, const std::string &a, const std::string &b,
                      const run_bins &bins = {}, const run_ci &ci = {},
                      const std::string &trend_column = {}, const std::string &by = "policy");

} // namespace nav
} // namespace cvc

#endif // __CVC_NAV_RUN_COLLECTION_H__

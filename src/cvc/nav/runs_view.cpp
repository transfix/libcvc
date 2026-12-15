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

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/nav/nav_panels.h>
#include <cvc/nav/nav_scrub.h>
#include <cvc/nav/runs_view.h>
#include <cvc/state/state.h>
#include <initializer_list>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace cvc {
namespace nav {

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::size_t kAutoEach = 12; // at most this many values: each its own bin

std::string key(const std::string &prefix, const std::string &k) {
  return panel_path(prefix, "runs." + k);
}

std::string lines(const std::vector<std::string> &v, bool all_first = false) {
  std::string out = all_first ? "\n" : "";
  for (std::size_t i = 0; i < v.size(); ++i)
    out += (i ? "\n" : "") + v[i];
  return out;
}

std::vector<std::string> split(const std::string &s, char sep) {
  std::vector<std::string> out;
  std::string item;
  std::istringstream in(s);
  while (std::getline(in, item, sep)) {
    const auto b = item.find_first_not_of(" \t");
    const auto e = item.find_last_not_of(" \t");
    if (b != std::string::npos)
      out.push_back(item.substr(b, e - b + 1));
  }
  return out;
}

std::string fmt(double d, int digits = 4) {
  if (std::isnan(d))
    return "-";
  char buf[48];
  std::snprintf(buf, sizeof buf, "%.*g", digits, d);
  return buf;
}

// Numbers for a chart's x or y: comma-separated, a NaN an empty item (a gap).
std::string joined(const std::vector<double> &v) {
  std::string out;
  for (std::size_t i = 0; i < v.size(); ++i) {
    if (i)
      out += ',';
    if (!std::isnan(v[i])) {
      char buf[40];
      std::snprintf(buf, sizeof buf, "%.10g", v[i]);
      out += buf;
    }
  }
  return out;
}

void drop_children(cvc::app &app, const std::string &path,
                   std::initializer_list<const char *> names) {
  for (const char *n : names)
    state::instance(app)(path).removeChild(n);
}

long parse_long(const std::string &s, long dflt) {
  if (s.empty())
    return dflt;
  char *end = nullptr;
  const long v = std::strtol(s.c_str(), &end, 10);
  return (end && *end == '\0') ? v : dflt;
}

// One band series of a chart: x, y, lo, hi.
struct band_series {
  std::string label, style;
  std::vector<double> x, y, lo, hi;
};

void write_band_chart(cvc::app &app, const std::string &path,
                      const std::vector<band_series> &series) {
  drop_children(app, path, {"s", "m"});
  panel_set(app, path + ".s", std::to_string(series.size()));
  for (std::size_t i = 0; i < series.size(); ++i) {
    const std::string s = path + ".s." + std::to_string(i);
    panel_set(app, s + ".label", series[i].label);
    panel_set(app, s + ".x", joined(series[i].x));
    panel_set(app, s + ".y", joined(series[i].y));
    if (!series[i].lo.empty()) {
      panel_set(app, s + ".lo", joined(series[i].lo));
      panel_set(app, s + ".hi", joined(series[i].hi));
    }
    if (!series[i].style.empty())
      panel_set(app, s + ".style", series[i].style);
  }
  panel_set(app, path + ".m", "0");
}

// A cell's x on the chart: an each-bin's value, a range's middle, else its place.
double cell_x(const run_cell &c, std::size_t place) {
  if (std::isnan(c.bin_lo))
    return static_cast<double>(place);
  if (std::isnan(c.bin_hi) || c.bin_hi == c.bin_lo)
    return c.bin_lo;
  return 0.5 * (c.bin_lo + c.bin_hi);
}

bool less_cell(const run_value *a, const run_value *b) {
  const bool an = a && !a->text && !std::isnan(a->num), bn = b && !b->text && !std::isnan(b->num);
  if (an && bn)
    return a->num < b->num;
  if (an != bn)
    return an; // numbers before text and missing
  const std::string at = a ? a->as_text() : std::string(), bt = b ? b->as_text() : std::string();
  if (at.empty() != bt.empty())
    return !at.empty(); // missing last
  return at < bt;
}

// The bins a choice names on `column` over `rows`: each, q<N>, or auto.
run_bins bins_of(const run_collection &c, const std::vector<std::size_t> &rows,
                 const std::string &column, const std::string &choice) {
  run_bins b;
  b.column = column;
  if (column.empty())
    return b;
  if (choice.size() > 1 && choice[0] == 'q') {
    b.quantiles = static_cast<int>(parse_long(choice.substr(1), 6));
    return b;
  }
  if (choice == "each") {
    b.each = true;
    return b;
  }
  std::set<std::string> values; // auto
  for (std::size_t i : rows) {
    values.insert(c.episodes()[i].text(column));
    if (values.size() > kAutoEach)
      break;
  }
  if (values.size() <= kAutoEach)
    b.each = true;
  else
    b.quantiles = 6;
  return b;
}

} // namespace

runs_view::runs_view(run_collection c) : c_(std::move(c)) {
  std::set<std::string> seen_metric;
  for (const run_metric &m : c_.metrics())
    if (seen_metric.insert("metrics." + m.name).second)
      metrics_.push_back("metrics." + m.name);
  std::map<std::string, std::set<std::string>> world_values; // numeric world column -> values
  std::set<std::string> seen_policy, seen_family, seen_role;
  std::set<const void *> seen_world;
  for (const run_row &r : c_.episodes()) {
    for (const auto &[name, v] : r.cells)
      if (name.rfind("metrics.", 0) == 0 && !v.text && seen_metric.insert(name).second)
        metrics_.push_back(name);
    if (r.world && seen_world.insert(r.world.get()).second)
      for (const auto &[name, v] : *r.world)
        if (name.rfind("world.", 0) == 0 && !v.text && !std::isnan(v.num) &&
            name != "world.version" && name != "world.seed")
          world_values[name].insert(v.as_text());
    const std::string p = r.text("policy"), f = r.text("family"), ro = r.text("role");
    if (!p.empty() && seen_policy.insert(p).second)
      policies_.push_back(p);
    if (!f.empty() && seen_family.insert(f).second)
      families_.push_back(f);
    if (!ro.empty() && seen_role.insert(ro).second)
      roles_.push_back(ro);
  }
  std::vector<std::pair<std::size_t, std::string>> varied;
  for (const auto &[name, vals] : world_values)
    if (vals.size() > 1)
      varied.push_back({vals.size(), name});
  std::sort(varied.begin(), varied.end(), [](const auto &a, const auto &b) {
    return a.first != b.first ? a.first > b.first : a.second < b.second;
  });
  for (const auto &v : varied)
    numeric_world_.push_back(v.second);
}

bool runs_view::update(cvc::app &app, const std::string &prefix) {
  auto get = [&](const char *k, const std::string &dflt = "") {
    const std::string v = panel_get(app, key(prefix, k), "");
    return v.empty() ? dflt : v;
  };
  auto set = [&](const std::string &k, const std::string &v) { panel_set(app, key(prefix, k), v); };

  // ── the choices, defaults written back ──
  const std::string where = get("where"), family = get("family"), role = get("role"),
                    policy = get("policy");
  std::vector<std::string> columns = split(get("columns"), ',');
  if (columns.empty()) {
    const std::vector<std::string> all = c_.columns();
    const std::set<std::string> have(all.begin(), all.end());
    for (const char *k : {"world.short", "world.family", "world.member", "world.role", "policy",
                          "checkpoint", "seed", "pair"})
      if (have.count(k))
        columns.push_back(k);
    for (const run_metric &m : c_.metrics())
      columns.push_back("metrics." + m.name);
  }
  const std::string sort = get("sort");
  const long limit = std::max(1L, parse_long(get("limit"), 500));
  const std::string metric = get("metric", metrics_.empty() ? std::string() : metrics_.front());
  const std::string x = get("x", numeric_world_.empty() ? std::string() : numeric_world_.front());
  const std::string y = get("y", numeric_world_.size() > 1 ? numeric_world_[1] : std::string());
  const std::string bins_choice = get("bins", "auto");
  const std::string mode = get("mode", "mean");
  const std::string a = get("a", policies_.empty() ? std::string() : policies_.front());
  const std::string b = get("b", policies_.size() > 1 ? policies_[1] : a);
  run_ci ci;
  ci.resamples = static_cast<int>(std::max(10L, parse_long(get("resamples"), 500)));
  const long training = parse_long(get("training"), 0);
  const std::string train_series = get("train_series");
  const std::string sel = get("sel");

  std::string sig;
  for (const std::string &s :
       {where, family, role, policy, get("columns"), sort, std::to_string(limit), metric, x, y,
        bins_choice, mode, a, b, std::to_string(ci.resamples), std::to_string(training),
        train_series, sel})
    sig += s + '\x1f';
  if (sig == last_)
    return false;
  last_ = sig;
  set("metric", metric);
  set("x", x);
  set("y", y);
  set("bins", bins_choice);
  set("mode", mode);
  set("a", a);
  set("b", b);

  // ── the choices' lists ──
  set("choices.metric", lines(metrics_));
  set("choices.x", lines(numeric_world_));
  set("choices.column", lines(c_.columns()));
  set("choices.policy", lines(policies_, true));
  set("choices.family", lines(families_, true));
  set("choices.role", lines(roles_, true));
  std::vector<std::string> tnames;
  for (std::size_t t = 0; t < c_.trainings().size(); ++t)
    tnames.push_back(std::to_string(t) + " " + c_.trainings()[t].text("id"));
  set("choices.training", lines(tnames));

  // ── the rows ──
  std::string status;
  rows_.clear();
  try {
    for (std::size_t i : c_.where(where)) {
      const run_row &r = c_.episodes()[i];
      if ((!family.empty() && r.text("family") != family) ||
          (!role.empty() && r.text("role") != role) ||
          (!policy.empty() && r.text("policy") != policy))
        continue;
      rows_.push_back(i);
    }
  } catch (const std::invalid_argument &e) {
    status = e.what();
  }
  if (!sort.empty()) {
    const bool desc = sort[0] == '-';
    const std::string col = desc ? sort.substr(1) : sort;
    std::stable_sort(rows_.begin(), rows_.end(), [&](std::size_t i, std::size_t j) {
      const run_value *vi = c_.episodes()[i].get(col), *vj = c_.episodes()[j].get(col);
      return desc ? less_cell(vj, vi) : less_cell(vi, vj);
    });
  }
  std::size_t unresolved = 0;
  std::set<std::string> worlds;
  for (std::size_t i : rows_) {
    worlds.insert(c_.episodes()[i].text("world"));
    unresolved += c_.episodes()[i].num("world.resolved") == 0.0;
  }
  if (status.empty())
    status =
        std::to_string(rows_.size()) + " of " + std::to_string(c_.episodes().size()) +
        " episodes on " + std::to_string(worlds.size()) + " worlds, " +
        std::to_string(c_.trainings().size()) + " trainings" +
        (unresolved ? ", " + std::to_string(unresolved) + " episodes on unresolved worlds" : "") +
        (c_.notes().empty() ? "" : ", " + std::to_string(c_.notes().size()) + " notes");
  set("status", status);

  // ── Runs: the table, its columns from state ──
  const std::string table = key(prefix, "table");
  drop_children(app, table, {"columns", "cells", "keys"});
  for (std::size_t j = 0; j < columns.size(); ++j) {
    panel_set(app, table + ".columns." + std::to_string(j) + ".label", columns[j]);
    panel_set(app, table + ".columns." + std::to_string(j) + ".sort", columns[j]);
  }
  const std::size_t shown = std::min(rows_.size(), static_cast<std::size_t>(limit));
  for (std::size_t r = 0; r < shown; ++r) {
    const run_row &row = c_.episodes()[rows_[r]];
    const std::string base = table + ".cells." + std::to_string(r) + ".";
    for (std::size_t j = 0; j < columns.size(); ++j) {
      const run_value *v = row.get(columns[j]);
      panel_set(app, base + std::to_string(j), !v ? "" : (v->text ? v->str : fmt(v->num, 6)));
    }
    panel_set(app, table + ".keys." + std::to_string(r), std::to_string(rows_[r]));
  }
  panel_set(app, table + ".rows", std::to_string(shown));

  // ── the selection: World and what opening it loads ──
  sel_ = -1;
  const long s = parse_long(sel, -1);
  if (s >= 0 && static_cast<std::size_t>(s) < c_.episodes().size())
    sel_ = s;
  panel_table world{"runs.world", {"column", "value"}, {}};
  if (sel_ >= 0) {
    const run_row &r = c_.episodes()[static_cast<std::size_t>(sel_)];
    for (const auto &[name, v] : r.all_cells())
      world.rows.push_back({name, v.text ? v.str : fmt(v.num, 8)});
    set("open.kind", "episode");
    set("open.log", r.text("log"));
    set("open.world", r.text("world"));
    set("open.world_resolved", r.num("world.resolved") == 1.0 ? "1" : "0");
  } else {
    set("open.kind", "");
    set("open.log", "");
    set("open.world", "");
    set("open.world_resolved", "0");
  }
  write_table(app, prefix, world);

  // ── By terrain ──
  const run_bins xb = bins_of(c_, rows_, x, bins_choice);
  panel_table agg{
      "runs.agg", {"group", "bin", "worlds", "n", "mean", "lo", "hi", "p", "p_holm"}, {}};
  std::vector<band_series> series;
  std::string trend;
  std::vector<std::string> xlabels; // the bins, in order, for Map's columns
  std::vector<double> xedges = run_bin_edges(c_, rows_, xb);
  run_bins fixed_x = xb;
  if (!xb.each && xb.quantiles > 1) {
    fixed_x.quantiles = 0;
    fixed_x.edges = xedges;
  }
  if (!metric.empty() && !x.empty() && !rows_.empty()) {
    if (mode == "contrast") {
      const run_contrast k = contrast(c_, rows_, metric, a, b, fixed_x, ci, x);
      band_series d{b + " - " + a, "c0", {}, {}, {}, {}}, zero{"0", "#808080", {}, {}, {}, {}};
      for (std::size_t i = 0; i < k.cells.size(); ++i) {
        const run_cell &cell = k.cells[i];
        const double cx = cell_x(cell, i);
        d.x.push_back(cx);
        d.y.push_back(cell.mean);
        d.lo.push_back(cell.lo);
        d.hi.push_back(cell.hi);
        zero.x.push_back(cx);
        zero.y.push_back(0.0);
        xlabels.push_back(cell.bin);
        agg.rows.push_back({b + " - " + a, cell.bin, std::to_string(cell.clusters),
                            std::to_string(cell.n), fmt(cell.mean), fmt(cell.lo), fmt(cell.hi),
                            fmt(cell.p, 3), fmt(cell.p_holm, 3)});
      }
      series = {d, zero};
      trend = "slope over " + x + ": " + fmt(k.trend.slope) + " [" + fmt(k.trend.lo) + ", " +
              fmt(k.trend.hi) + "] per unit (" + std::to_string(k.trend.clusters) + " worlds, " +
              std::to_string(k.trend.n) + " pairs; " + std::to_string(k.unpaired_a + k.unpaired_b) +
              " unpaired)";
    } else {
      const run_aggregate g = aggregate(c_, rows_, metric, {"policy"}, fixed_x, ci);
      std::map<std::string, std::size_t> slot; // a policy's series
      std::set<std::string> seen;
      for (std::size_t i = 0; i < g.cells.size(); ++i) {
        const run_cell &cell = g.cells[i];
        const std::string p = cell.group.empty() ? "" : cell.group[0];
        auto it = slot.find(p);
        if (it == slot.end()) {
          const auto at = std::find(policies_.begin(), policies_.end(), p);
          const std::size_t colour = static_cast<std::size_t>(at - policies_.begin()) % 8;
          it = slot.emplace(p, series.size()).first;
          series.push_back({p, "c" + std::to_string(colour), {}, {}, {}, {}});
        }
        band_series &bs = series[it->second];
        bs.x.push_back(cell_x(cell, bs.x.size()));
        bs.y.push_back(cell.mean);
        bs.lo.push_back(cell.lo);
        bs.hi.push_back(cell.hi);
        if (seen.insert(cell.bin).second)
          xlabels.push_back(cell.bin);
        agg.rows.push_back({p, cell.bin, std::to_string(cell.clusters), std::to_string(cell.n),
                            fmt(cell.mean), fmt(cell.lo), fmt(cell.hi), "", ""});
      }
    }
  }
  write_table(app, prefix, agg);
  write_band_chart(app, key(prefix, "chart"), series);
  set("chart_title", metric + " by " + x + (mode == "contrast" ? " (" + b + " - " + a + ")" : "") +
                         ", " + fmt(100.0 * ci.level, 3) + "% intervals over worlds");
  set("trend", trend);

  // ── Map: the metric (b's mean, or b - a) over x and y ──
  const std::string map = key(prefix, "map");
  drop_children(app, map, {"cells", "row_labels", "col_labels"});
  std::size_t nrows = 0;
  if (!metric.empty() && !x.empty() && !y.empty() && !rows_.empty()) {
    const run_bins yb = bins_of(c_, rows_, y, bins_choice);
    // the rows of each y bin
    std::vector<std::pair<std::string, std::vector<std::size_t>>> groups;
    if (yb.each) {
      std::map<std::string, std::vector<std::size_t>> by;
      std::map<std::string, double> order;
      for (std::size_t i : rows_) {
        const run_row &r = c_.episodes()[i];
        by[r.text(y)].push_back(i);
        order[r.text(y)] = r.num(y);
      }
      std::vector<std::string> names;
      for (const auto &kv : by)
        names.push_back(kv.first);
      std::sort(names.begin(), names.end(), [&](const std::string &p, const std::string &q) {
        const double op = order[p], oq = order[q];
        return (!std::isnan(op) && !std::isnan(oq) && op != oq) ? op < oq : p < q;
      });
      for (const std::string &n : names)
        groups.push_back({n, by[n]});
    } else {
      const std::vector<double> ye = run_bin_edges(c_, rows_, yb);
      for (std::size_t e = 0; e + 1 < ye.size(); ++e) {
        const bool last = e + 2 == ye.size();
        std::vector<std::size_t> in;
        for (std::size_t i : rows_) {
          const double v = c_.episodes()[i].num(y);
          if (v >= ye[e] && (v < ye[e + 1] || (last && v <= ye[e + 1])))
            in.push_back(i);
        }
        groups.push_back({"[" + fmt(ye[e], 6) + ", " + fmt(ye[e + 1], 6) + (last ? "]" : ")"), in});
      }
    }
    for (std::size_t c = 0; c < xlabels.size(); ++c)
      panel_set(app, map + ".col_labels." + std::to_string(c), xlabels[c]);
    for (const auto &[label, in] : groups) {
      if (in.empty())
        continue;
      const std::string r = std::to_string(nrows);
      panel_set(app, map + ".row_labels." + r, label);
      std::vector<run_cell> cells;
      if (mode == "contrast") {
        cells = contrast(c_, in, metric, a, b, fixed_x, ci).cells;
      } else {
        std::vector<std::size_t> mine;
        for (std::size_t i : in)
          if (c_.episodes()[i].text("policy") == b)
            mine.push_back(i);
        cells = aggregate(c_, mine, metric, {}, fixed_x, ci).cells;
      }
      for (const run_cell &cell : cells) {
        const auto at = std::find(xlabels.begin(), xlabels.end(), cell.bin);
        if (at == xlabels.end())
          continue;
        const std::string base = map + ".cells." + r + "." + std::to_string(at - xlabels.begin());
        panel_set(app, base + ".v", fmt(cell.mean, 8));
        panel_set(app, base + ".text", fmt(cell.mean, 3));
        panel_set(app, base + ".tip",
                  fmt(cell.mean) + " [" + fmt(cell.lo) + ", " + fmt(cell.hi) + "], " +
                      std::to_string(cell.clusters) + " worlds, " + std::to_string(cell.n) +
                      (mode == "contrast" ? " pairs" : " episodes"));
      }
      ++nrows;
    }
  }
  panel_set(app, map + ".rows", std::to_string(nrows));
  panel_set(app, map + ".cols", std::to_string(nrows ? xlabels.size() : 0));
  set("map_title", metric + (mode == "contrast" ? " (" + b + " - " + a + ")" : " (" + b + ")") +
                       " by " + x + " (columns) and " + y + " (rows)");

  // ── Training ──
  chart_plot train{"runs.train", {}, {}};
  std::vector<std::string> series_names;
  if (training >= 0 && static_cast<std::size_t>(training) < c_.trainings().size()) {
    const std::string history = c_.trainings()[static_cast<std::size_t>(training)].text("history");
    try {
      const training_history h = read_training_history(history);
      for (const training_series &ts : h.series)
        series_names.push_back(ts.name);
      std::string want = train_series;
      if (want.empty())
        want = h.find("checkpoint.fitness") ? "checkpoint.fitness"
                                            : (series_names.empty() ? "" : series_names[0]);
      if (const training_series *ts = h.find(want))
        train.series.push_back({ts->name, "c0", ts->x, ts->y});
      set("train_status", history);
    } catch (const std::exception &e) {
      set("train_status", e.what());
    }
  } else {
    set("train_status", c_.trainings().empty() ? "no trainings" : "");
  }
  set("choices.train_series", lines(series_names));
  write_chart(app, prefix, train);
  return true;
}

} // namespace nav
} // namespace cvc

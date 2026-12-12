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

// The run-collection reader's view (docs/roadmap/NAV_RUN_COLLECTIONS.md, RC2): what it writes into
// the state tree for nav_lab_runs.ari's windows, from the choices it reads there.

#include "temp_path.h"

#include <boost/any.hpp>
#include <cvc/ariadne/data.h>
#include <cvc/core/app.h>
#include <cvc/nav/nav_panels.h>
#include <cvc/nav/run_collection.h>
#include <cvc/nav/runs_view.h>
#include <cvc/state/state.h>
#include <cvc/world/world_family.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <string>

using namespace cvc::nav;
namespace fs = std::filesystem;

namespace {

const char *kFamily = R"({"format": "cvc.world_family/1",
 "generator": {"name": "generated_world", "version": 2},
 "base": {"half_m": 300, "city": "districts", "preset": "standard", "edge": "wall",
          "trees": 300, "rocks": 60, "water_level_m": 0},
 "ranges": {"amp_m": {"step": [15, 25, 5]}, "buildings": {"int": [80, 160]}},
 "seeds": [1, 99999]})";

// 40 worlds, two policies, two pairs a world: b reaches where a does, and also where the relief
// is 25 m.
run_collection make(const fs::path &dir) {
  fs::create_directories(dir);
  const auto fam = cvc::world::world_family::from_json(kFamily);
  std::ofstream(dir / "town.family.json") << kFamily;
  std::ofstream idx(dir / "index.jsonl");
  idx << R"({"schema":"cvc.nav.runs/1","metrics":{"reach":{"better":"higher"}},"keys":["world","seed","pair"],)"
         R"("worlds":{"families":["town.family.json"]}})"
      << "\n";
  for (int m = 1; m <= 40; ++m) {
    const double amp = fam.member(static_cast<std::uint64_t>(m)).params.amp_m;
    for (int pair = 0; pair < 2; ++pair) {
      const int a = (m + pair) % 2;
      const int b = amp >= 25 ? 1 : a;
      for (const auto &[policy, reach] : {std::pair<const char *, int>{"a", a}, {"b", b}})
        idx << R"({"episode":{"family":")" << fam.id() << R"(","member":)" << m << R"(,"role":")"
            << (m <= 30 ? "validation" : "test") << R"(","policy":")" << policy
            << R"(","seed":0,"pair":)" << pair << R"(,"metrics":{"reach":)" << reach
            << R"(},"log":"logs/m)" << m << ".cvcrun\"}}\n";
    }
  }
  idx.close();
  return run_collection::open({dir.string()});
}

} // namespace

TEST(NavRunsView, WritesTheTableAndDefaultsOnTheFirstUpdate) {
  cvc_test::TempPath dir("nav_runs_view_table");
  runs_view view(make(dir));
  cvc::app app;
  EXPECT_TRUE(view.update(app, "doc"));
  EXPECT_FALSE(view.update(app, "doc")); // nothing changed

  EXPECT_EQ(panel_get(app, "doc.runs.metric"), "metrics.reach");
  EXPECT_EQ(panel_get(app, "doc.runs.mode"), "mean");
  EXPECT_EQ(panel_get(app, "doc.runs.a"), "a");
  EXPECT_EQ(panel_get(app, "doc.runs.b"), "b");
  EXPECT_EQ(panel_get(app, "doc.runs.choices.policy"), "\na\nb");
  EXPECT_NE(panel_get(app, "doc.runs.choices.x").find("world.buildings"), std::string::npos);
  EXPECT_NE(panel_get(app, "doc.runs.status").find("160 of 160 episodes on 40 worlds"),
            std::string::npos);

  // columns from state: labels and sort keys, a row per episode with its index as key
  EXPECT_EQ(panel_get(app, "doc.runs.table.columns.0.label"), "world.short");
  EXPECT_EQ(panel_get(app, "doc.runs.table.rows"), "160");
  EXPECT_EQ(panel_get(app, "doc.runs.table.keys.3"), "3");
  std::string metric_col;
  for (int j = 0; j < 12; ++j)
    if (panel_get(app, "doc.runs.table.columns." + std::to_string(j) + ".label") == "metrics.reach")
      metric_col = std::to_string(j);
  ASSERT_FALSE(metric_col.empty());
  EXPECT_EQ(panel_get(app, "doc.runs.table.cells.0.0"),
            view.collection().episodes()[0].text("world.short"));
}

TEST(NavRunsView, FiltersSortsAndSelects) {
  cvc_test::TempPath dir("nav_runs_view_filter");
  runs_view view(make(dir));
  cvc::app app;
  panel_set(app, "runs.role", "test");
  panel_set(app, "runs.policy", "b");
  panel_set(app, "runs.sort", "-metrics.reach");
  view.update(app);
  EXPECT_EQ(view.rows().size(), 20u); // 10 test worlds, 2 pairs, policy b
  EXPECT_EQ(panel_get(app, "runs.table.rows"), "20");
  EXPECT_EQ(view.collection().episodes()[view.rows().front()].num("metrics.reach"), 1.0);
  EXPECT_EQ(view.collection().episodes()[view.rows().back()].num("metrics.reach"), 0.0);

  // a bad filter says why and shows nothing
  panel_set(app, "runs.where", "world.amp_m >=");
  view.update(app);
  EXPECT_TRUE(view.rows().empty());
  EXPECT_NE(panel_get(app, "runs.status").find("run_collection::where"), std::string::npos);

  panel_set(app, "runs.where", "world.amp_m >= 25");
  panel_set(app, "runs.role", "");
  panel_set(app, "runs.policy", "");
  view.update(app);
  ASSERT_FALSE(view.rows().empty());
  const std::size_t pick = view.rows()[0];
  panel_set(app, "runs.sel", std::to_string(pick));
  view.update(app);
  EXPECT_EQ(view.selected(), static_cast<long>(pick));
  EXPECT_EQ(panel_get(app, "runs.open.kind"), "episode");
  EXPECT_EQ(panel_get(app, "runs.open.world"), view.collection().episodes()[pick].text("world"));
  EXPECT_EQ(panel_get(app, "runs.open.world_resolved"), "1");
  EXPECT_NE(panel_get(app, "runs.open.log").find("logs/m"), std::string::npos);
  EXPECT_NE(std::stoi(panel_get(app, "runs.world")), 0); // the World table's rows
}

TEST(NavRunsView, ByTerrainMeanAndContrast) {
  cvc_test::TempPath dir("nav_runs_view_terrain");
  runs_view view(make(dir));
  cvc::app app;
  panel_set(app, "runs.x", "world.amp_m");
  view.update(app);
  // mean: a series per policy over amp 15, 20, 25, with bands
  EXPECT_EQ(panel_get(app, "runs.chart.s"), "2");
  EXPECT_EQ(panel_get(app, "runs.chart.s.0.label"), "a");
  EXPECT_EQ(panel_get(app, "runs.chart.s.0.x"), "15,20,25");
  EXPECT_FALSE(panel_get(app, "runs.chart.s.0.lo").empty());
  EXPECT_EQ(panel_get(app, "runs.agg"), "6");

  panel_set(app, "runs.mode", "contrast");
  view.update(app);
  EXPECT_EQ(panel_get(app, "runs.chart.s.0.label"), "b - a");
  const std::string y = panel_get(app, "runs.chart.s.0.y");
  // b - a is 0 at 15 and 20 m and positive at 25 m
  EXPECT_EQ(y.substr(0, y.find(',')), "0");
  EXPECT_NE(panel_get(app, "runs.trend").find("slope over world.amp_m"), std::string::npos);
  EXPECT_EQ(panel_get(app, "runs.agg.2.bin"), "25");
  EXPECT_NE(panel_get(app, "runs.agg.2.p_holm"), "-");
}

TEST(NavRunsView, MapIsTheMetricOverTwoWorldColumns) {
  cvc_test::TempPath dir("nav_runs_view_map");
  runs_view view(make(dir));
  cvc::app app;
  panel_set(app, "runs.x", "world.amp_m");
  panel_set(app, "runs.y", "world.buildings");
  panel_set(app, "runs.mode", "contrast");
  view.update(app);
  // auto bins: the relief's three values each a column, the buildings (many values) in quantiles
  EXPECT_EQ(panel_get(app, "runs.map.cols"), "3");
  EXPECT_GE(std::stoi(panel_get(app, "runs.map.rows")), 2);
  EXPECT_EQ(panel_get(app, "runs.map.col_labels.2"), "25");
  EXPECT_FALSE(panel_get(app, "runs.map.row_labels.0").empty());
  EXPECT_FALSE(panel_get(app, "runs.map.cells.0.0.tip").empty());
  EXPECT_NE(panel_get(app, "runs.map_title").find("(b - a)"), std::string::npos);
}

TEST(NavRunsView, ACollectionLoadsAsADatasetWithItsFamilies) {
  cvc_test::TempPath dir("nav_runs_view_data");
  make(dir); // writes index.jsonl and town.family.json
  cvc::app app;
  auto store = cvc::ariadne::DataStore::of(app);
  cvc::ariadne::DataSpec spec;
  spec.uri = dir.string();
  spec.as = "nav_runs";
  const std::string node = store->load(spec);
  ASSERT_TRUE(store->wait(node, 30)) << cvc::state::instance(app)(node + ".error").value();
  EXPECT_EQ(cvc::state::instance(app)(node + ".runs").value(), "160");
  auto c = boost::any_cast<std::shared_ptr<const run_collection>>(
      cvc::state::instance(app)(node + ".runs").data());
  ASSERT_TRUE(c);
  ASSERT_EQ(c->episodes().size(), 160u);
  // the family came from the dataset's files, so the worlds resolve
  EXPECT_EQ(c->episodes()[0].num("world.resolved"), 1.0);
  EXPECT_EQ(c->episodes()[0].num("world.half_m"), 300.0);
  // and a view runs over it
  runs_view view(*c);
  EXPECT_TRUE(view.update(app, "doc"));
  EXPECT_EQ(cvc::nav::panel_get(app, "doc.runs.table.rows"), "160");
}

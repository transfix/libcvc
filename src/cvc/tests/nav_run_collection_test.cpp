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

// Run collections (docs/roadmap/NAV_RUN_COLLECTIONS.md, RC1): the cvc.nav.runs/1 index, world
// columns from a family's members, the filter language, the cluster bootstrap and contrasts, and
// a directory of run logs and histories indexed with no producer change.

#include "temp_path.h"

#include <cmath>
#include <cvc/nav/nav_scrub.h>
#include <cvc/nav/run_collection.h>
#include <cvc/nav/run_log.h>
#include <cvc/world/world_family.h>
#include <cvc/world/world_spec.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <string>
#include <vector>

using namespace cvc::nav;
namespace fs = std::filesystem;

namespace {

// A small family: 600 m worlds, relief ranged in three steps, buildings in a range.
const char *kFamily = R"({"format": "cvc.world_family/1",
 "generator": {"name": "generated_world", "version": 2},
 "base": {"half_m": 300, "city": "districts", "preset": "standard", "edge": "wall",
          "trees": 300, "rocks": 60, "water_level_m": 0},
 "ranges": {"amp_m": {"step": [15, 25, 5]}, "buildings": {"int": [80, 160]}},
 "seeds": [1, 99999]})";

void write(const fs::path &p, const std::string &text) {
  fs::create_directories(p.parent_path());
  std::ofstream(p) << text;
}

std::string header(const std::string &extra = "") {
  return std::string(
             R"({"schema":"cvc.nav.runs/1","name":"t","metrics":{"reach":{"better":"higher"},)"
             R"("time_s":{"unit":"s","better":"lower"}},"keys":["world","seed","pair"],)"
             R"("worlds":{"families":["town.family.json"]})") +
         extra + "}\n";
}

std::string episode(const std::string &fam, int member, const std::string &policy, int seed,
                    int pair, double reach, const std::string &extra = "") {
  return R"({"episode":{"family":")" + fam + R"(","member":)" + std::to_string(member) +
         R"(,"policy":")" + policy + R"(","seed":)" + std::to_string(seed) + R"(,"pair":)" +
         std::to_string(pair) + R"(,"role":"validation","metrics":{"reach":)" +
         std::to_string(reach) + "}" + extra + "}}\n";
}

} // namespace

TEST(NavRunCollection, MembersResolveToTheirWorldsParams) {
  cvc_test::TempPath dir("nav_runs_members");
  const auto fam = cvc::world::world_family::from_json(kFamily);
  write(dir / "town.family.json", kFamily);
  std::string idx = header();
  for (int m = 10000; m < 10004; ++m)
    idx += episode(fam.id(), m, "const", 0, 0, 1.0);
  idx += R"({"episode":{"world":")" + std::string(64, 'a') +
         R"(","policy":"const","metrics":{"reach":0}}})"
         "\n";
  idx += R"({"training":{"id":"t0","history":"runs/h.jsonl","policy":"state"}})"
         "\n";
  write(dir / "index.jsonl", idx);

  const run_collection c = run_collection::open({dir.string()});
  ASSERT_EQ(c.episodes().size(), 5u);
  ASSERT_EQ(c.trainings().size(), 1u);
  EXPECT_EQ(c.trainings()[0].text("history"),
            (dir / "runs/h.jsonl").lexically_normal().generic_string());
  for (int k = 0; k < 4; ++k) {
    const run_row &r = c.episodes()[static_cast<std::size_t>(k)];
    const auto spec = fam.member(static_cast<std::uint64_t>(10000 + k));
    EXPECT_EQ(r.text("world"), cvc::world::world_id(spec)) << k;
    EXPECT_EQ(r.num("world.resolved"), 1.0);
    EXPECT_EQ(r.num("world.half_m"), 300.0);
    EXPECT_EQ(r.num("world.amp_m"), spec.params.amp_m);
    EXPECT_EQ(r.num("world.buildings"), spec.params.buildings);
    EXPECT_EQ(r.num("world.seed"), 10000.0 + k);
    EXPECT_EQ(r.text("world.city"), "districts");
    EXPECT_EQ(r.text("world.short"), cvc::world::world_short_id(r.text("world")));
    EXPECT_EQ(r.text("world.role"), "validation");
    EXPECT_EQ(r.num("world.member"), 10000.0 + k);
    EXPECT_EQ(r.num("metrics.reach"), 1.0);
  }
  // an id nothing resolves is kept, and says so
  EXPECT_EQ(c.episodes()[4].num("world.resolved"), 0.0);
  EXPECT_EQ(c.episodes()[4].text("world"), std::string(64, 'a'));
  ASSERT_EQ(c.metrics().size(), 2u);
  EXPECT_EQ(c.metrics()[0].better, 1);
  EXPECT_EQ(c.metrics()[1].unit, "s");
  EXPECT_EQ(c.keys(), (std::vector<std::string>{"world", "seed", "pair"}));
}

TEST(NavRunCollection, AWorldThatIsNotTheMemberItNamesIsANote) {
  cvc_test::TempPath dir("nav_runs_mismatch");
  const auto fam = cvc::world::world_family::from_json(kFamily);
  write(dir / "town.family.json", kFamily);
  write(dir / "index.jsonl", header() + R"({"episode":{"world":")" + fam.member_id(5) +
                                 R"(","family":")" + fam.id() +
                                 R"(","member":6,"policy":"a"}})"
                                 "\n");
  const run_collection c = run_collection::open({dir.string()});
  ASSERT_EQ(c.notes().size(), 1u);
  EXPECT_NE(c.notes()[0].find("member 6"), std::string::npos);
}

TEST(NavRunCollection, WhereFilters) {
  cvc_test::TempPath dir("nav_runs_where");
  const auto fam = cvc::world::world_family::from_json(kFamily);
  write(dir / "town.family.json", kFamily);
  std::string idx = header();
  idx += episode(fam.id(), 1, "a", 0, 0, 1.0);
  idx += episode(fam.id(), 2, "b", 0, 0, 0.0);
  idx += episode(fam.id(), 3, "c", 0, 0, 0.5);
  write(dir / "index.jsonl", idx);
  const run_collection c = run_collection::open({dir.string()});

  EXPECT_EQ(c.where("").size(), 3u);
  EXPECT_EQ(c.where("policy == 'a'"), (std::vector<std::size_t>{0}));
  EXPECT_EQ(c.where("policy in ['a', \"c\"]"), (std::vector<std::size_t>{0, 2}));
  EXPECT_EQ(c.where("metrics.reach >= 0.5 && !(policy == 'a')"), (std::vector<std::size_t>{2}));
  EXPECT_EQ(c.where("metrics.reach < 0.1 || policy == 'c'"), (std::vector<std::size_t>{1, 2}));
  EXPECT_EQ(c.where("`metrics.reach` == 1"), (std::vector<std::size_t>{0}));
  EXPECT_EQ(c.where("world.half_m == 300 && world.city == 'districts'").size(), 3u);
  // a missing column, or a number against text, is false
  EXPECT_TRUE(c.where("nope == 1").empty());
  EXPECT_TRUE(c.where("policy == 1").empty());
  EXPECT_EQ(c.where("nope != 1").size(), 0u);
  EXPECT_THROW(c.where("policy == "), std::invalid_argument);
  EXPECT_THROW(c.where("(policy == 'a'"), std::invalid_argument);
  EXPECT_THROW(c.where("policy = 'a'"), std::invalid_argument);
}

TEST(NavRunCollection, AggregateResamplesWorldsThenEpisodes) {
  cvc_test::TempPath dir("nav_runs_agg");
  const auto fam = cvc::world::world_family::from_json(kFamily);
  write(dir / "town.family.json", kFamily);
  std::string idx = header();
  // two worlds: one always reaches, one never; three episodes each
  for (int s = 0; s < 3; ++s) {
    idx += episode(fam.id(), 1, "a", s, 0, 1.0);
    idx += episode(fam.id(), 2, "a", s, 0, 0.0);
  }
  write(dir / "index.jsonl", idx);
  const run_collection c = run_collection::open({dir.string()});

  const run_aggregate g = aggregate(c, c.all(), "metrics.reach", {"policy"});
  ASSERT_EQ(g.cells.size(), 1u);
  EXPECT_EQ(g.cells[0].group, (std::vector<std::string>{"a"}));
  EXPECT_EQ(g.cells[0].clusters, 2u);
  EXPECT_EQ(g.cells[0].n, 6u);
  EXPECT_DOUBLE_EQ(g.cells[0].mean, 0.5);
  // a resample draws each world with probability 1/2: both the same a quarter of the time each
  EXPECT_DOUBLE_EQ(g.cells[0].lo, 0.0);
  EXPECT_DOUBLE_EQ(g.cells[0].hi, 1.0);

  // the same rows and seed give the same numbers; another seed may not
  const run_aggregate again = aggregate(c, c.all(), "metrics.reach", {"policy"});
  EXPECT_EQ(again.to_json(), g.to_json());

  // resampling episodes as if independent would be far narrower; per world, no spread at all
  run_ci by_episode;
  by_episode.cluster = "seed";
  const run_aggregate narrow = aggregate(c, c.all(), "metrics.reach", {}, {}, by_episode);
  EXPECT_GT(narrow.cells[0].lo, 0.0);
}

TEST(NavRunCollection, BinsByEachValueEdgesAndQuantiles) {
  cvc_test::TempPath dir("nav_runs_bins");
  const auto fam = cvc::world::world_family::from_json(kFamily);
  write(dir / "town.family.json", kFamily);
  std::string idx = header();
  for (int m = 1; m <= 30; ++m)
    idx += episode(fam.id(), m, "a", 0, 0, m % 2);
  write(dir / "index.jsonl", idx);
  const run_collection c = run_collection::open({dir.string()});

  run_bins each{"world.amp_m", {}, true, 0};
  const run_aggregate g = aggregate(c, c.all(), "metrics.reach", {}, each);
  ASSERT_EQ(g.cells.size(), 3u); // amp 15, 20, 25
  EXPECT_EQ(g.cells[0].bin, "15");
  EXPECT_EQ(g.cells[2].bin, "25");
  std::size_t n = 0;
  for (const run_cell &cell : g.cells)
    n += cell.n;
  EXPECT_EQ(n, 30u);

  run_bins edges{"world.buildings", {80, 120, 160}, false, 0};
  const run_aggregate e = aggregate(c, c.all(), "metrics.reach", {}, edges);
  ASSERT_EQ(e.cells.size(), 2u);
  EXPECT_EQ(e.cells[0].bin, "[80, 120)");
  EXPECT_EQ(e.cells[1].bin, "[120, 160]");
  EXPECT_EQ(e.cells[0].n + e.cells[1].n, 30u);

  run_bins q{"world.buildings", {}, false, 3};
  const run_aggregate qa = aggregate(c, c.all(), "metrics.reach", {}, q);
  ASSERT_EQ(qa.cells.size(), 3u);
  EXPECT_EQ(qa.cells[0].n + qa.cells[1].n + qa.cells[2].n, 30u);
}

TEST(NavRunCollection, ContrastPairsOnItsKeysOnly) {
  cvc_test::TempPath dir("nav_runs_contrast");
  const auto fam = cvc::world::world_family::from_json(kFamily);
  write(dir / "town.family.json", kFamily);
  std::string idx = header();
  for (int m = 1; m <= 20; ++m)
    for (int pair = 0; pair < 2; ++pair) {
      const double base = 0.25 * (m % 4);
      idx += episode(fam.id(), m, "a", 0, pair, base);
      idx += episode(fam.id(), m, "b", 0, pair, base + 0.125);
    }
  idx += episode(fam.id(), 21, "a", 0, 0, 1.0); // no partner
  idx += episode(fam.id(), 1, "b", 0, 0, 0.0);  // a second b on a key: the first is kept
  idx += episode(fam.id(), 1, "a", 1, 0, 0.0);  // another seed: unpaired
  write(dir / "index.jsonl", idx);
  const run_collection c = run_collection::open({dir.string()});

  const run_contrast k = contrast(c, c.all(), "metrics.reach", "a", "b");
  ASSERT_EQ(k.cells.size(), 1u);
  EXPECT_EQ(k.cells[0].n, 40u);
  EXPECT_EQ(k.cells[0].clusters, 20u);
  EXPECT_DOUBLE_EQ(k.cells[0].mean, 0.125);
  EXPECT_DOUBLE_EQ(k.cells[0].lo, 0.125);
  EXPECT_DOUBLE_EQ(k.cells[0].hi, 0.125);
  EXPECT_EQ(k.unpaired_a, 2u);
  EXPECT_EQ(k.unpaired_b, 0u);
  EXPECT_EQ(k.duplicate, 1u);
  EXPECT_LT(k.cells[0].p, 0.001);
  EXPECT_DOUBLE_EQ(k.cells[0].p_holm, k.cells[0].p);
}

TEST(NavRunCollection, ContrastByBinWithHolmAndATrend) {
  cvc_test::TempPath dir("nav_runs_trend");
  const auto fam = cvc::world::world_family::from_json(kFamily);
  write(dir / "town.family.json", kFamily);
  std::string idx = header();
  for (int m = 1; m <= 60; ++m) {
    const double amp = fam.member(static_cast<std::uint64_t>(m)).params.amp_m;
    idx += episode(fam.id(), m, "a", 0, 0, 0.5);
    idx += episode(fam.id(), m, "b", 0, 0, 0.5 + 0.01 * amp); // the gain grows with the relief
  }
  write(dir / "index.jsonl", idx);
  const run_collection c = run_collection::open({dir.string()});

  run_bins each{"world.amp_m", {}, true, 0};
  const run_contrast k = contrast(c, c.all(), "metrics.reach", "a", "b", each, {}, "world.amp_m");
  ASSERT_EQ(k.cells.size(), 3u);
  for (const run_cell &cell : k.cells) {
    EXPECT_NEAR(cell.mean, 0.01 * cell.bin_lo, 1e-12);
    EXPECT_GE(cell.p_holm, cell.p);
    EXPECT_LE(cell.lo_all, cell.lo);
    EXPECT_GE(cell.hi_all, cell.hi);
  }
  EXPECT_NEAR(k.trend.slope, 0.01, 1e-12);
  EXPECT_NEAR(k.trend.lo, 0.01, 1e-9);
  EXPECT_NEAR(k.trend.hi, 0.01, 1e-9);
  EXPECT_EQ(k.trend.clusters, 60u);
  EXPECT_NE(k.to_json().find("\"schema\":\"cvc.nav.runs.contrast/1\""), std::string::npos);
}

TEST(NavRunCollection, TheBootstrapsNumbersAreGolden) {
  // Integer draws and sums in a fixed order: the same numbers on every platform.
  cvc_test::TempPath dir("nav_runs_golden");
  const auto fam = cvc::world::world_family::from_json(kFamily);
  write(dir / "town.family.json", kFamily);
  std::string idx = header();
  for (int m = 1; m <= 12; ++m)
    for (int s = 0; s < 3; ++s)
      idx += episode(fam.id(), m, "a", s, 0, ((m * 7 + s * 3) % 10) / 10.0);
  write(dir / "index.jsonl", idx);
  const run_collection c = run_collection::open({dir.string()});
  run_ci ci;
  ci.resamples = 500;
  ci.seed = 7;
  const run_aggregate g = aggregate(c, c.all(), "metrics.reach", {}, {}, ci);
  ASSERT_EQ(g.cells.size(), 1u);
  EXPECT_NEAR(g.cells[0].mean, 0.43333333333333335, 1e-12);
  // computed independently: the same draws in Python integers (splitmix64, the unbiased draw),
  // worlds in id order, percentiles interpolated between order statistics
  EXPECT_NEAR(g.cells[0].lo, 0.32222222222222224, 1e-12);
  EXPECT_NEAR(g.cells[0].hi, 0.5347916666666668, 1e-12);
}

TEST(NavRunCollection, ADirectoryOfRunLogsAndHistoriesIndexesItself) {
  cvc_test::TempPath dir("nav_runs_index");
  const std::string wid(64, 'b');
  run_log_header h;
  h.dt = 0.05;
  h.seed = 3;
  h.scene = "generated";
  h.plant = "kinematic";
  h.agents = 2;
  h.arms = {{"default", 0, "", "", "", "{}"}, {"trained", 1, "", "", "", "{}"}};
  h.start = {0, 0, 0, 1, 1, 0};
  h.world = R"({"run":{"world":"generated"},"world":{"id":")" + wid + R"("}})";
  h.agent_columns = {"x"};
  h.arm_columns = {"ms"};
  run_log log(h);
  log.begin_leg(0, {5, 5, 6, 6});
  log.add_tick(0.05, {0, 0, 0, 0}, {1, 1});
  log.finish({R"({"n_vehicles":2,"arrived":2,"success":true,"makespan_s":9.5})",
              R"({"n_vehicles":2,"arrived":1,"success":false,"makespan_s":12})"});
  fs::create_directories(dir / "logs");
  log.write((dir / "logs" / "run.cvcrun").string());
  write(
      dir / "train" / "history.jsonl",
      R"({"kind":"header","schema":"cvc.nav.coef_train_history/v1","family":"f1","split":"s1","role":"train",)"
      R"("worlds":["w1","w2"]})"
      "\n"
      R"({"kind":"step","step":1,"loss":0.5,"world":"w1"})"
      "\n");

  const run_collection c = run_collection::open({dir.string()});
  ASSERT_EQ(c.episodes().size(), 2u);
  EXPECT_EQ(c.episodes()[0].text("policy"), "default");
  EXPECT_EQ(c.episodes()[1].text("policy"), "trained");
  EXPECT_EQ(c.episodes()[0].text("world"), wid);
  EXPECT_EQ(c.episodes()[0].num("metrics.reach"), 1.0);
  EXPECT_EQ(c.episodes()[1].num("metrics.reach"), 0.5);
  EXPECT_EQ(c.episodes()[1].num("metrics.success"), 0.0);
  EXPECT_EQ(c.episodes()[1].num("metrics.makespan_s"), 12.0);
  EXPECT_EQ(c.episodes()[0].text("log"),
            (dir / "logs" / "run.cvcrun").lexically_normal().generic_string());
  ASSERT_EQ(c.trainings().size(), 1u);
  EXPECT_EQ(c.trainings()[0].text("family"), "f1");
  EXPECT_EQ(c.trainings()[0].text("role"), "train");
  EXPECT_EQ(c.trainings()[0].num("worlds"), 2.0);

  // the two arms pair on the log's world, seed and scene
  const run_contrast k = contrast(c, c.all(), "metrics.reach", "default", "trained");
  ASSERT_EQ(k.cells.size(), 1u);
  EXPECT_DOUBLE_EQ(k.cells[0].mean, -0.5);

  // and a history keeps its header's world fields
  const training_history th = read_training_history((dir / "train" / "history.jsonl").string());
  EXPECT_EQ(th.split, "s1");
  EXPECT_EQ(th.worlds, (std::vector<std::string>{"w1", "w2"}));

  // GRL-SNAM's header keeps them in a worlds object
  write(
      dir / "grl" / "history.jsonl",
      R"({"kind":"header","worlds":{"split":"s2","family":"f2","train":{"role":"train","ids":["w3"]}}})"
      "\n");
  const training_history g = read_training_history((dir / "grl" / "history.jsonl").string());
  EXPECT_EQ(g.split, "s2");
  EXPECT_EQ(g.family, "f2");
  EXPECT_EQ(g.role, "train");
  EXPECT_EQ(g.worlds, (std::vector<std::string>{"w3"}));
}

TEST(NavRunCollection, NotAnIndexIsRefused) {
  cvc_test::TempPath dir("nav_runs_refused");
  write(dir / "x.runs.jsonl", R"({"schema":"something/1"})"
                              "\n");
  EXPECT_THROW(run_collection::open({(dir / "x.runs.jsonl").string()}), std::runtime_error);
  EXPECT_THROW(run_collection::open({(dir / "missing").string()}), std::runtime_error);
}

TEST(NavRunCollection, AParentOfIndexedDirectoriesReadsThemAll) {
  cvc_test::TempPath dir("nav_runs_parent");
  const auto fam = cvc::world::world_family::from_json(kFamily);
  for (const char *cell : {"cell_a", "cell_b"}) {
    write(dir / cell / "town.family.json", kFamily);
    write(dir / cell / "index.jsonl",
          header() + episode(fam.id(), 1, cell, 0, 0, 1.0) + episode(fam.id(), 2, cell, 0, 0, 0.0));
  }
  const run_collection c = run_collection::open({dir.string()});
  ASSERT_EQ(c.episodes().size(), 4u);
  EXPECT_EQ(c.episodes()[0].text("policy"), "cell_a");
  EXPECT_EQ(c.episodes()[3].text("policy"), "cell_b");
  for (const run_row &r : c.episodes())
    EXPECT_EQ(r.num("world.resolved"), 1.0); // each cell's family, relative to its own index
  EXPECT_TRUE(c.notes().empty());
}

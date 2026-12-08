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

// The coef trainer on many worlds (docs/roadmap/WORLD_IDENTITY.md section 8, WI5): two worlds of a
// small family train for a few steps and the history names both by id, the same seed draws the
// same worlds in the same order, a held-out pass runs on the split's validation role, and a world
// the registry does not know fails by name.

#include <algorithm>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <cmath>
#include <cvc/core/app.h>
#include <cvc/nav/coef_train.h>
#include <cvc/nav/coef_train_worlds.h>
#include <cvc/nav/nav_scrub.h>
#include <cvc/nav/world_grid.h>
#include <cvc/world/world_family.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace pt = boost::property_tree;
using namespace cvc::nav;
using cvc::world::world_family;
using cvc::world::world_split;

// A small family: 60 m either side, a few trees, rocks and buildings, so a member generates in a
// fraction of a second.
const char *const kFamily = R"({
  "format": "cvc.world_family/1",
  "seeds": [1, 100],
  "generator": {"name": "generated_world", "version": 2},
  "base": {"half_m": 60, "trees": 6, "rocks": 4, "amp_m": 8},
  "ranges": {"buildings": {"int": [3, 9]}}
})";

std::shared_ptr<const world_family> family() {
  return std::make_shared<world_family>(world_family::from_json(kFamily));
}

// Members 1 and 2 train, 50 is held out, and the test role is sealed.
std::shared_ptr<const world_split> split_of(const world_family &f) {
  const std::string text = R"({"format": "cvc.world_split/1", "family": ")" + f.id() +
                           R"(", "roles": {"train": [[1, 2]], "validation": [[50, 50]],
           "test": "sealed:0000000000000000000000000000000000000000000000000000000000000000"}})";
  return std::make_shared<world_split>(cvc::world::world_split_from_json(text));
}

// A short run: small batches and a small net, so a step costs little.
train_config small_config(const std::string &history = "") {
  train_config c;
  c.steps = 4;
  c.n = 12;
  c.horizon = 8;
  c.window = 4;
  c.hidden = 16;
  c.lr = 1e-3f;
  c.seed = 3;
  c.checkpoint_every = 2;
  c.probe_agents = 16;
  c.history_path = history;
  c.worlds.scene.cell_m = 3.0;
  c.worlds.heldout_agents = 12;
  return c;
}

std::vector<pt::ptree> read_history(const fs::path &p) {
  std::ifstream in(p);
  std::vector<pt::ptree> out;
  for (std::string line; std::getline(in, line);) {
    if (line.empty())
      continue;
    std::istringstream s(line);
    pt::ptree t;
    pt::read_json(s, t);
    out.push_back(t);
  }
  return out;
}

std::vector<std::string> strings(const pt::ptree &array) {
  std::vector<std::string> v;
  for (const auto &kv : array)
    v.push_back(kv.second.get_value<std::string>());
  return v;
}

fs::path scratch(const std::string &name) {
  const fs::path d = fs::temp_directory_path() / ("cvc_nav_coef_train_worlds_" + name);
  fs::remove_all(d);
  fs::create_directories(d);
  return d;
}

TEST(CoefTrainWorlds, AWorldDrawIsAPermutationEachPass) {
  for (const std::uint64_t count : {1ull, 2ull, 5ull, 7ull, 64ull, 1000ull}) {
    for (std::uint64_t pass = 0; pass < 3; ++pass) {
      std::set<std::uint64_t> seen;
      for (std::uint64_t i = 0; i < count; ++i) {
        const std::uint64_t k = world_draw(11, pass * count + i, count);
        ASSERT_LT(k, count);
        seen.insert(k);
      }
      EXPECT_EQ(seen.size(), count) << "count " << count << ", pass " << pass;
    }
  }
  // The same arguments, the same draw; another seed, another order.
  std::vector<std::uint64_t> a, b, c;
  for (std::uint64_t i = 0; i < 64; ++i) {
    a.push_back(world_draw(11, i, 1000));
    b.push_back(world_draw(11, i, 1000));
    c.push_back(world_draw(12, i, 1000));
  }
  EXPECT_EQ(a, b);
  EXPECT_NE(a, c);
  // A big list needs no memory: its draws are in range.
  EXPECT_LT(world_draw(1, 123456789, std::uint64_t{1} << 40), std::uint64_t{1} << 40);
  EXPECT_THROW(world_draw(1, 0, 0), std::invalid_argument);
  EXPECT_THROW(world_draw(1, 0, (std::uint64_t{1} << 62) + 1), std::invalid_argument);
}

TEST(CoefTrainWorlds, AGridSceneIsTheWorldAtItsRealSizeInItsOwnFrame) {
  // An open square off the origin: the scene keeps its extent in metres and the world's origin
  // (cx = cy = 0), while configure() centres a sim_world on the grid.
  const world_grid g = flat_grid(100.0, 20.0, 160.0, 60.0, 2.0);
  const training_scene s = grid_scene(g, 0.05, 0.06f, 0.15f, 0.05f, 0.4f);
  EXPECT_EQ(s.rows, g.rows);
  EXPECT_EQ(s.cols, g.cols);
  EXPECT_DOUBLE_EQ(s.min_x, 100.0);
  EXPECT_DOUBLE_EQ(s.max_x, g.max_x);
  EXPECT_DOUBLE_EQ(s.cx, 0.0);
  EXPECT_DOUBLE_EQ(s.cy, 0.0);
  EXPECT_DOUBLE_EQ(s.scale, 0.05);
  // Starts and goals are the scene's free ground, in its frame: x * scale.
  std::vector<float> o(2 * 8), goal(2 * 8);
  s.sample_starts_goals(8, 1, o.data(), goal.data());
  for (int i = 0; i < 8; ++i) {
    EXPECT_GT(o[2 * i] / 0.05, 100.0);
    EXPECT_LT(o[2 * i] / 0.05, 160.0);
    EXPECT_GT(o[2 * i + 1] / 0.05, 20.0);
    EXPECT_LT(o[2 * i + 1] / 0.05, 60.0);
  }
}

TEST(CoefTrainWorlds, TwoWorldsTrainAndTheHistoryNamesThem) {
  cvc::app app;
  const auto f = family();
  const auto sp = split_of(*f);
  const fs::path dir = scratch("two");
  train_config c = small_config((dir / "history.jsonl").string());
  c.checkpoint_prefix = (dir / "coef").string();
  c.worlds.split = sp;
  c.worlds.family = f;
  coef_trainer tr(c, 1);
  const std::vector<float> before = tr.params();
  tr.train(app);
  EXPECT_NE(tr.params(), before) << "it trained";

  const std::string m1 = f->member_id(1), m2 = f->member_id(2), m50 = f->member_id(50);
  // Four batches over two worlds: each world twice, one a pass.
  ASSERT_EQ(tr.batch_worlds().size(), 4u);
  for (const std::string &id : {m1, m2})
    EXPECT_EQ(std::count(tr.batch_worlds().begin(), tr.batch_worlds().end(), id), 2) << id;

  const std::vector<pt::ptree> h = read_history(dir / "history.jsonl");
  ASSERT_GE(h.size(), 3u);
  const pt::ptree &head = h.front();
  EXPECT_EQ(head.get<std::string>("kind"), "header");
  EXPECT_EQ(head.get<std::string>("schema"), "cvc.nav.coef_train_history/v1");
  EXPECT_EQ(head.get<std::string>("family"), f->id());
  EXPECT_EQ(head.get<std::string>("split"), cvc::world::world_split_id(*sp));
  EXPECT_EQ(head.get<std::string>("role"), "train");
  std::vector<std::string> worlds = strings(head.get_child("worlds"));
  EXPECT_EQ(std::set<std::string>(worlds.begin(), worlds.end()), (std::set<std::string>{m1, m2}));
  EXPECT_EQ(head.get<std::string>("heldout_role"), "validation");
  EXPECT_EQ(strings(head.get_child("heldout_worlds")), std::vector<std::string>{m50});
  EXPECT_DOUBLE_EQ(head.get<double>("world_scene.cell_m"), 3.0);

  std::vector<std::string> stepped;
  int checkpoints = 0;
  for (const pt::ptree &r : h) {
    const std::string kind = r.get<std::string>("kind");
    if (kind == "step")
      stepped.push_back(r.get<std::string>("world"));
    if (kind == "checkpoint") {
      ++checkpoints;
      EXPECT_EQ(r.get<std::string>("split"), cvc::world::world_split_id(*sp));
      // The checkpoint's policy names its split too.
      std::ifstream blob(r.get<std::string>("blob"), std::ios::binary);
      const std::string bytes((std::istreambuf_iterator<char>(blob)),
                              std::istreambuf_iterator<char>());
      EXPECT_NE(bytes.find(cvc::world::world_split_id(*sp)), std::string::npos);
    }
    if (kind == "end")
      EXPECT_EQ(strings(r.get_child("worlds")).size(), 2u);
  }
  EXPECT_EQ(stepped, tr.batch_worlds());
  EXPECT_EQ(checkpoints, 3); // steps 0, 2 and 4
  fs::remove_all(dir);
}

TEST(CoefTrainWorlds, TheSameSeedDrawsTheSameWorldsInTheSameOrder) {
  cvc::app app;
  const auto f = family();
  // Three worlds by id (registered first: ids go through the app's registry), six batches.
  std::vector<std::string> ids;
  for (std::uint64_t i : {3u, 4u, 5u})
    ids.push_back(cvc::world::world_registry_of(app).add(f->member(i)));
  train_config c = small_config();
  c.steps = 6;
  c.worlds.ids = ids;
  // A shared cache: the second run builds nothing.
  c.worlds.cache = std::make_shared<world_scene_cache>(c.worlds.scene);
  coef_trainer a(c, 1), b(c, 1);
  a.train(app);
  EXPECT_EQ(c.worlds.cache->builds(), 3u);
  b.train(app);
  EXPECT_EQ(c.worlds.cache->builds(), 3u) << "each world's scene is built once";
  EXPECT_EQ(a.batch_worlds(), b.batch_worlds());
  EXPECT_EQ(a.params(), b.params());
  std::vector<std::string> expect;
  for (std::uint64_t k = 0; k < 6; ++k)
    expect.push_back(ids[world_draw(c.seed, k, 3)]);
  EXPECT_EQ(a.batch_worlds(), expect);
  for (const std::string &id : ids)
    EXPECT_EQ(std::count(expect.begin(), expect.end(), id), 2) << "once a pass";
}

TEST(CoefTrainWorlds, ACacheKeepsTheMostRecentlyUsedScenes) {
  cvc::app app;
  const auto f = family();
  world_scene_options o;
  o.cell_m = 3.0;
  world_scene_cache keep_one(o, 1);
  const std::shared_ptr<const training_scene> a = keep_one.get(app, f->member(8));
  EXPECT_EQ(keep_one.get(app, f->member(8)), a) << "kept by its id";
  // By id, through the registry (generate_world registered the member).
  EXPECT_EQ(keep_one.get(app, f->member_id(8)), a);
  keep_one.get(app, f->member(9));
  EXPECT_EQ(keep_one.size(), 1u);
  EXPECT_FALSE(keep_one.has(f->member_id(8)));
  EXPECT_GT(a->free_cells.size(), 0u) << "a scene handed out outlives its eviction";
  keep_one.get(app, f->member(8));
  EXPECT_EQ(keep_one.builds(), 3u);
  // The scene is the world at its real size: 60 m either side, 3 m cells, at 0.05 a metre.
  EXPECT_NEAR(a->max_x - a->min_x, 120.0, 3.0);
  EXPECT_DOUBLE_EQ(a->scale, 0.05);
  EXPECT_FLOAT_EQ(a->rr, static_cast<float>(1.2 * 0.05));
}

TEST(CoefTrainWorlds, AHeldOutPassRunsOnTheValidationRole) {
  cvc::app app;
  const auto f = family();
  const auto sp = split_of(*f);
  const fs::path dir = scratch("heldout");
  train_config c = small_config((dir / "history.jsonl").string());
  c.worlds.split = sp;
  c.worlds.family = f;
  c.worlds.select_heldout = true;
  coef_trainer tr(c, 1);
  tr.train(app);
  const std::string m50 = f->member_id(50);
  ASSERT_EQ(tr.heldout().size(), 3u); // steps 0, 2 and 4
  for (const coef_trainer::heldout_score &s : tr.heldout()) {
    ASSERT_EQ(s.worlds.size(), 1u);
    EXPECT_EQ(s.worlds[0].first, m50);
    EXPECT_TRUE(std::isfinite(s.loss));
    EXPECT_DOUBLE_EQ(s.loss, s.worlds[0].second);
  }
  // Selected on the held-out loss: the checkpoint with the least.
  ASSERT_EQ(tr.checkpoints().size(), 3u);
  int least = 0;
  for (int k = 1; k < 3; ++k)
    if (tr.heldout()[k].loss < tr.heldout()[least].loss)
      least = k;
  EXPECT_EQ(tr.selected_step(), tr.heldout()[least].step);
  // Never trained on what it held out.
  EXPECT_EQ(std::count(tr.batch_worlds().begin(), tr.batch_worlds().end(), m50), 0);

  int recorded = 0;
  for (const pt::ptree &r : read_history(dir / "history.jsonl"))
    if (r.get<std::string>("kind") == "checkpoint") {
      EXPECT_EQ(r.get<std::string>("heldout.role"), "validation");
      std::vector<std::string> ran;
      for (const auto &kv : r.get_child("heldout.worlds"))
        ran.push_back(kv.second.get<std::string>("id"));
      EXPECT_EQ(ran, std::vector<std::string>{m50});
      ++recorded;
    }
  EXPECT_EQ(recorded, 3);
  // The scrubber reads it as a series beside the fitness.
  const training_history th = read_training_history((dir / "history.jsonl").string());
  const training_series *ho = th.find("checkpoint.heldout.loss");
  ASSERT_NE(ho, nullptr);
  EXPECT_EQ(ho->x, (std::vector<double>{0, 2, 4}));
  fs::remove_all(dir);
}

TEST(CoefTrainWorlds, AMissingWorldFailsByName) {
  cvc::app app;
  const std::string missing = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
  train_config c = small_config();
  c.worlds.ids = {missing};
  coef_trainer tr(c, 1);
  try {
    tr.train(app);
    FAIL() << "trained on a world the registry does not know";
  } catch (const std::invalid_argument &e) {
    EXPECT_NE(std::string(e.what()).find(missing), std::string::npos) << e.what();
  }
  // A split role's listed world, the same.
  const auto f = family();
  c.worlds.ids.clear();
  c.worlds.family = f;
  c.worlds.split = std::make_shared<world_split>(cvc::world::world_split_from_json(
      R"({"format": "cvc.world_split/1", "family": ")" + f->id() +
      R"(", "roles": {"train": [[1, 2], ")" + missing + R"("]}})"));
  coef_trainer tr2(c, 1);
  try {
    tr2.train(app);
    FAIL() << "trained on a world the registry does not know";
  } catch (const std::invalid_argument &e) {
    EXPECT_NE(std::string(e.what()).find(missing), std::string::npos) << e.what();
  }
}

TEST(CoefTrainWorlds, AWorldListIsCheckedBeforeTraining) {
  cvc::app app;
  const auto f = family();
  const auto sp = split_of(*f);
  train_config c = small_config();
  // train(scene) refuses a list, train(app) needs one.
  c.worlds.split = sp;
  c.worlds.family = f;
  EXPECT_THROW(coef_trainer(c, 1).train(city_scene(32)), std::invalid_argument);
  EXPECT_THROW(coef_trainer(small_config(), 1).train(app), std::invalid_argument);
  // A sealed role is not trained on; a range needs its family; held out is not trained on.
  c.worlds.role = "test";
  EXPECT_THROW(coef_trainer(c, 1).train(app), std::invalid_argument);
  c.worlds.role = "train";
  c.worlds.family = nullptr;
  EXPECT_THROW(coef_trainer(c, 1).train(app), std::invalid_argument);
  c.worlds.family = f;
  c.worlds.heldout_role = "train";
  EXPECT_THROW(coef_trainer(c, 1).train(app), std::invalid_argument);
  train_config d = small_config();
  const std::string id = cvc::world::world_registry_of(app).add(f->member(7));
  d.worlds.ids = {id};
  d.worlds.heldout_ids = {id};
  EXPECT_THROW(coef_trainer(d, 1).train(app), std::invalid_argument);
}

} // namespace

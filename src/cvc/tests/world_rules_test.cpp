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

// The world's rules (ARIADNE_WORLDS.md WD2): the world: block, revisioned sections, and the four
// rules sections on a room's wire.

#include <cvc/ariadne/conference/room_rules.h>
#include <cvc/ariadne/loader.h> // load_string, load_file
#include <cvc/ariadne/scene.h>
#include <cvc/ariadne/section.h>
#include <cvc/ariadne/value.h>
#include <cvc/ariadne/world_rules.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h> // findDescendant (SectionTest.RemoveTakesAnEntryOut)
#include <gtest/gtest.h>
#include <string>
#include <utility>
#include <vector>

namespace ca = cvc::ariadne;
namespace rc = cvc::ariadne::conference;

namespace {
// A document checked against a fresh app's registries: the built-in widget types, blocks and
// decoders only. (A test that registers its own loads against that app instead.)
[[maybe_unused]] cvc::ariadne::LoadResult fresh_load(const std::string &yaml) {
  cvc::app app;
  return cvc::ariadne::load_string(app, yaml);
}
[[maybe_unused]] cvc::ariadne::LoadResult fresh_load_file(const std::string &path) {
  cvc::app app;
  return cvc::ariadne::load_file(app, path);
}
} // namespace

namespace {

bool any_warning(const std::vector<std::string> &w, const std::string &needle) {
  for (const std::string &s : w)
    if (s.find(needle) != std::string::npos)
      return true;
  return false;
}

// A document's rules, or "" and the error in WHY.
ca::world_rules rules_of(const std::string &yaml, std::string &why,
                         std::vector<std::string> *warnings = nullptr) {
  cvc::app app;
  ca::register_world_block(app);
  const ca::LoadResult lr = ca::load_string(app, yaml);
  ca::world_rules r;
  if (!lr.ok) {
    why = lr.error;
    return r;
  }
  why = ca::world_rules_from(lr.scene, ca::find_world_block(lr), r, warnings);
  return r;
}

} // namespace

// What the conference had compiled in before WD2 is the default world's rules.
TEST(WorldRulesTest, TheDefaultsAreWhatTheConferenceHadCompiledIn) {
  const ca::world_rules r = ca::default_world_rules();
  EXPECT_EQ(ca::check_world_rules(r), "");
  EXPECT_EQ(r.avatar().id, "person");
  EXPECT_EQ(r.avatar().body.mass, 70.0);
  EXPECT_EQ(r.avatar().body.width, 0.5);
  EXPECT_EQ(r.avatar().body.height, 1.7);
  EXPECT_EQ(r.controller().id, "walker@2") << "walker@1 on land, swimming in water (OW9c)";
  EXPECT_EQ(r.controller().kernel, "walker");
  EXPECT_EQ(r.controller().version, 2);
  EXPECT_EQ(r.controller().param("walk_speed", 0.0), 2.0);
  EXPECT_TRUE(ca::avatar_swim_of(r.controller().params) == ca::avatar_swim_of({}))
      << "its params state walker@2's defaults";
  EXPECT_EQ(r.controller().param("swim_speed", 0.0), 1.0);
  EXPECT_EQ(r.policy.max_speed, 4.0);
  EXPECT_FALSE(r.policy.allow_vertical);
  EXPECT_TRUE(r.policy.energy == ca::avatar_energy_policy{});
  EXPECT_EQ(r.physics.gravity.z, -9.80665);
  EXPECT_TRUE(ca::controller_kernel_known("walker", 1));
  EXPECT_TRUE(ca::controller_kernel_known("walker", 2));
  EXPECT_FALSE(ca::controller_kernel_known("walker", 3));
}

TEST(WorldRulesTest, TheWorldBlockSetsTheRules) {
  if (!ca::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  std::string why;
  std::vector<std::string> warnings;
  const ca::world_rules r = rules_of(R"(
scene:
  physics: { gravity: [0, 0, -3.72] }
world:
  avatars:
    archetypes:
      pilot: { body: { mass: 90, width: 0.6, height: 1.9, density: 1010 },
               controllers: [stroll@1, walker@2] }
      child: { body: { mass: 30, height: 1.2 } }
    policy:
      max_speed: 6
      allow_vertical: yes
      energy: { reserve_max: 5000, empty: stop, run_cost: 0.5 }
  controllers:
    stroll@1: { kernel: walker, params: { walk_speed: 1.2 } }
)",
                                     why, &warnings);
  ASSERT_EQ(why, "");
  EXPECT_TRUE(warnings.empty()) << warnings.front();
  EXPECT_EQ(r.physics.gravity.z, -3.72) << "gravity is the scene's physics:";
  ASSERT_EQ(r.archetypes.size(), 2u) << "the document's archetypes replace the default";
  EXPECT_EQ(r.avatar().id, "pilot") << "the first is every avatar's";
  EXPECT_EQ(r.avatar().body.mass, 90.0);
  EXPECT_EQ(r.avatar().body.height, 1.9);
  EXPECT_EQ(r.avatar().body.density, 1010.0) << "the water it displaces (OW9b)";
  EXPECT_EQ(r.archetypes[1].body.density, 985.0) << "a person's when left out";
  EXPECT_EQ(r.archetypes[1].body.width, 0.5) << "a body key left out keeps the default";
  EXPECT_EQ(r.archetypes[1].controllers, std::vector<std::string>{"walker@2"})
      << "and so do controllers left out";
  ASSERT_EQ(r.controllers.size(), 3u)
      << "the document's controllers join the defaults walker@1 and walker@2";
  EXPECT_EQ(r.controller().id, "stroll@1") << "the avatar's: the first its archetype allows";
  EXPECT_EQ(r.controller().kernel, "walker");
  EXPECT_EQ(r.controller().version, 1) << "the version from the id";
  EXPECT_EQ(r.controller().param("walk_speed", 0.0), 1.2);
  EXPECT_EQ(r.policy.max_speed, 6.0);
  EXPECT_TRUE(r.policy.allow_vertical);
  EXPECT_EQ(r.policy.energy.reserve_max, 5000.0);
  EXPECT_EQ(r.policy.energy.empty, ca::avatar_energy_policy::when_empty::stop);
  EXPECT_EQ(r.policy.energy.run_cost, 0.5);
  EXPECT_EQ(r.policy.energy.force_max, ca::avatar_energy_policy{}.force_max)
      << "an energy key left out keeps the default";
  EXPECT_EQ(ca::controller_run_speed(r.controller()), 4.0) << "a walker's run, left out";
}

// What a controller's keys ask: walking its walk_speed, running (the run key held) its run_speed;
// left out, a walker runs at 4 m/s and humanoid@1 at its max_vx, the fastest the G1's policy
// tracks.
TEST(WorldRulesTest, ARunAsksTheControllersRunSpeed) {
  const ca::world_rules d = ca::default_world_rules();
  EXPECT_EQ(d.controller().id, "walker@2");
  EXPECT_EQ(ca::controller_walk_speed(d.controller()), 2.0);
  EXPECT_EQ(ca::controller_run_speed(d.controller()), 4.0);
  EXPECT_EQ(d.policy.energy.run_cost, 0.4) << "a running human's 1 kcal/kg/km";
  ca::avatar_controller w1{"walker@1", "walker", 1, {{"walk_speed", 1.5}}};
  EXPECT_EQ(ca::controller_walk_speed(w1), 1.5);
  EXPECT_EQ(ca::controller_run_speed(w1), 4.0) << "left out: a walker's";
  w1.params["run_speed"] = 3.0;
  EXPECT_EQ(ca::controller_run_speed(w1), 3.0);
  const ca::avatar_controller g1{
      "humanoid@1", "humanoid", 1, {{"max_vx", 0.9}, {"walk_speed", 0.7}}};
  EXPECT_EQ(ca::controller_walk_speed(g1), 0.7);
  EXPECT_EQ(ca::controller_run_speed(g1), 0.9) << "its max_vx: a fast walk, not a run";
  const ca::avatar_controller bare{"humanoid@1", "humanoid", 1, {}};
  EXPECT_EQ(ca::controller_run_speed(bare), 1.0) << "max_vx's default";
  EXPECT_EQ(ca::controller_walk_speed(bare), 2.0) << "as a client always asked (cut to max_vx)";
}

// Avatar spawns (ARISRV_SCENES SC1): a spawn point may be tagged `avatar` or an avatar
// archetype's id, as well as a vehicle archetype's; any other name is still refused.
TEST(WorldRulesTest, ASpawnPointMayBeAnAvatars) {
  if (!ca::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  std::string why;
  const ca::world_rules r = rules_of(R"(
world:
  avatars:
    archetypes:
      pilot: { body: { mass: 90 } }
  spawns:
    policy: nearest_free
    points:
      - { at: [10, 5], heading: 90, archetype: avatar }
      - { at: [-10, 5], archetype: pilot }
      - { at: [0, -5] }
)",
                                     why);
  ASSERT_EQ(why, "");
  ASSERT_EQ(r.spawns.points.size(), 3u);
  EXPECT_EQ(r.spawns.points[0].archetype, "avatar");
  EXPECT_EQ(r.spawns.points[1].archetype, "pilot");
  rules_of(R"(
world:
  spawns:
    points:
      - { at: [10, 5], archetype: hovercraft }
)",
           why);
  EXPECT_NE(why.find("'hovercraft', which is neither a vehicle"), std::string::npos) << why;
}

TEST(WorldRulesTest, WhatItDoesNotKnowIsAWarningAndWhatCannotRunAnError) {
  if (!ca::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  std::string why;
  std::vector<std::string> warnings;
  rules_of(R"(
scene:
  physics: { gravity: [0, 0, -9.8], fixed_dt: 0.01, materials: { ice: { friction: 0.05 } } }
world:
  weather: rain
  avatars:
    catalog: { colors: auto }
    policy: { max_speed: 4, sprint: 9 }
)",
           why, &warnings);
  EXPECT_EQ(why, "");
  EXPECT_TRUE(any_warning(warnings, "world: unknown key 'weather'"));
  EXPECT_TRUE(any_warning(warnings, "catalog: is not read yet"));
  EXPECT_TRUE(any_warning(warnings, "policy: unknown key 'sprint'"));
  EXPECT_TRUE(any_warning(warnings, "fixed_dt 0.01 is ignored"));
  EXPECT_TRUE(any_warning(warnings, "materials wait for the world runtime"));

  const std::pair<const char *, const char *> bad[] = {
      {"world: { avatars: { archetypes: { a: { controllers: [runner@1] } } } }",
       "allows controller 'runner@1', which controllers: does not define"},
      {"world: { controllers: { runner@1: {} } }", "this build has no kernel runner@1"},
      {"world: { controllers: { walker@3: {} } }", "this build has no kernel walker@3"},
      {"world: { controllers: { walker@2: { params: { wade_slow: 2 } } } }",
       "walker@2's wade_slow must be at most 1"},
      {"world: { controllers: { walker@2: { params: { swim_depth: 0.2 } } } }",
       "walker@2's wade_depth must be below its swim_depth"},
      {"world: { controllers: { walker@2: { params: { swim_force: -1 } } } }",
       "walker@2's knobs must be >= 0"},
      {"world: { controllers: { walker@2: { params: { run_speed: -1 } } } }",
       "walk_speed and run_speed must be >= 0"},
      {"world: { avatars: { policy: { energy: { run_cost: -0.1 } } } }",
       "run_cost must be zero or more"},
      {"world: { avatars: { archetypes: { a: { body: { mass: -1 } } } } }",
       "body mass, width, height and density must be positive"},
      {"world: { avatars: { archetypes: { a: { body: { density: 0 } } } } }",
       "body mass, width, height and density must be positive"},
      {"world: { avatars: { archetypes: { a: { body: { height: tall } } } } }",
       "height: expects a number"},
      {"world: { avatars: { archetypes: {} } }", "expects a map of archetypes by id"},
      {"world: { avatars: { archetypes: { a: { controllers: [] } } } }", "allows no controller"},
      {"world: { avatars: { policy: { max_speed: fast } } }", "max_speed: expects a number"},
      {"world: { avatars: { policy: { max_speed: -1 } } }", "max_speed must be zero or more"},
      {"world: { avatars: { policy: { allow_vertical: maybe } } }", "expects true or false"},
      {"world: { spawns: { near: maybe } }", "near: expects true or false"},
      {"world: { avatars: { policy: { energy: { empty: sleep } } } }", "expects rest or stop"},
      {"world: { avatars: { policy: { energy: { recover_fraction: 2 } } } }",
       "recover_fraction must be from 0 to 1"},
      {"world: [a, b]", "world: expects a map"},
  };
  for (const auto &[yaml, needle] : bad) {
    SCOPED_TRACE(yaml);
    rules_of(yaml, why);
    EXPECT_NE(why.find(needle), std::string::npos) << why;
  }
}

// A flag in the block is a flag (ARIADNE_SPEC.md 2.2): true/false, yes/no, on/off or y/n in any
// case, or 1/0, spawns: near: included. A null vehicles: is none, as the schema allows.
TEST(WorldRulesTest, ItsFlagsAreFlagsAndANullVehiclesIsNone) {
  if (!ca::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  std::string why;
  for (const char *word : {"True", "YES", "On", "y", "Y", "1"}) {
    SCOPED_TRACE(word);
    const ca::world_rules r = rules_of(std::string("world: { avatars: { policy: { "
                                                   "allow_vertical: ") +
                                           word + " } }, spawns: { near: " + word + " } }",
                                       why);
    ASSERT_EQ(why, "");
    EXPECT_TRUE(r.policy.allow_vertical);
    EXPECT_TRUE(r.spawns.near_ok);
  }
  for (const char *word : {"False", "NO", "Off", "n", "N", "0"}) {
    SCOPED_TRACE(word);
    const ca::world_rules r = rules_of(std::string("world: { avatars: { policy: { "
                                                   "allow_vertical: ") +
                                           word + " } }, spawns: { near: " + word + " } }",
                                       why);
    ASSERT_EQ(why, "");
    EXPECT_FALSE(r.policy.allow_vertical);
    EXPECT_FALSE(r.spawns.near_ok);
  }
  for (const char *yaml : {"world: { vehicles: ~ }", "world:\n  vehicles:\n"}) {
    SCOPED_TRACE(yaml);
    const ca::world_rules r = rules_of(yaml, why);
    EXPECT_EQ(why, "");
    EXPECT_TRUE(r.vehicles.empty());
    EXPECT_TRUE(r.vehicle_starts.empty());
  }
}

// The stock worlds state the default rules in their world: blocks, which is what the relay runs
// when it seeds a world's C++ twin.
TEST(WorldRulesTest, TheStockWorldsRunTheDefaultRules) {
  cvc::app app;
  if (!ca::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  ca::register_world_block(app);
  for (const char *file : {"default.ari", "large.ari"}) {
    SCOPED_TRACE(file);
    const ca::LoadResult lr = ca::load_file(app, std::string(CVC_ARIADNE_WORLDS_DIR) + "/" + file);
    ASSERT_TRUE(lr.ok) << lr.error;
    ASSERT_NE(ca::find_world_block(lr), nullptr) << "it has a world: block";
    std::vector<std::string> warnings;
    ca::world_rules r;
    ASSERT_EQ(ca::world_rules_from(lr.scene, ca::find_world_block(lr), r, &warnings), "");
    EXPECT_TRUE(warnings.empty()) << warnings.front();
    EXPECT_TRUE(r == ca::default_world_rules());
  }
}

// A commit writes the section's epoch, its activation tick and, last, its revision; a new epoch (a
// restarted relay) starts the revisions again.
TEST(SectionTest, ACommitStampsTheSection) {
  cvc::app app;
  const std::string base = "conf.rooms.r.thing";
  EXPECT_FALSE(ca::read_section_stamp(app, base).written());
  ca::section_writer w(app, base);
  w.set({"name"}, "a");
  w.set_double({"size"}, 0.1);
  w.set_uint({"n"}, 7);
  w.set_flag({"on"}, true);
  const ca::section_stamp s1 = w.commit(40);
  EXPECT_EQ(s1.rev, 1u);
  EXPECT_EQ(s1.at, 40u);
  EXPECT_EQ(s1.epoch, ca::section_epoch(app));
  EXPECT_NE(ca::section_epoch(app), 0u);
  EXPECT_LT(ca::section_epoch(app), std::uint64_t{1} << 53);
  const ca::section_stamp read1 = ca::read_section_stamp(app, base);
  EXPECT_TRUE(read1.same(s1));
  EXPECT_EQ(read1.at, 40u);

  const ca::section_reader r(app, base);
  EXPECT_EQ(r.text({"name"}), "a");
  EXPECT_EQ(r.number({"size"}, 0.0), 0.1) << "a double round-trips exactly";
  EXPECT_EQ(r.uint({"n"}, 0), 7u);
  EXPECT_TRUE(r.flag({"on"}, false));
  EXPECT_FALSE(r.has({"missing"}));
  EXPECT_EQ(r.number({"missing"}, 2.5), 2.5);

  const ca::section_stamp s2 = w.commit(0);
  EXPECT_EQ(s2.rev, 2u);
  EXPECT_FALSE(s2.same(s1));
  const ca::section_stamp other = w.commit(0, ca::section_epoch(app) ^ 1);
  EXPECT_EQ(other.rev, 1u) << "another run's revisions start at 1";
  EXPECT_FALSE(other.same(s1)) << "and its epoch tells them apart";
}

// remove takes a leaf or a subtree out of the section, never the section itself.
TEST(SectionTest, RemoveTakesAnEntryOut) {
  cvc::app app;
  const std::string base = "conf.rooms.r.thing";
  ca::section_writer w(app, base);
  w.set({"a", "x"}, "1");
  w.set({"a", "y"}, "2");
  w.set({"b"}, "3");
  w.commit();
  EXPECT_TRUE(w.remove({"a"}));
  EXPECT_FALSE(w.remove({"a"})) << "gone already";
  EXPECT_FALSE(w.remove({"never"}));
  EXPECT_FALSE(w.remove({})) << "not the section";
  EXPECT_EQ(app.root().findDescendant(base + ".a"), nullptr);
  EXPECT_EQ(app.root().findDescendant(base + ".a.x"), nullptr);
  const ca::section_reader r(app, base);
  EXPECT_EQ(r.text({"b"}), "3");
  EXPECT_TRUE(w.remove({"b"}));
  EXPECT_FALSE(r.has({"b"}));
  EXPECT_TRUE(ca::read_section_stamp(app, base).written()) << "the stamp stays";
}

TEST(RoomRulesTest, EachSectionRoundTrips) {
  cvc::app app;
  ca::world_rules r = ca::default_world_rules();
  r.physics.gravity = cvc::physics::vec3{0.1, -0.2, -1.62};
  ca::avatar_archetype tall;
  tall.id = "tall";
  tall.body = ca::avatar_body{95.0, 0.55, 2.1, 1010.0}; // its density rides too (OW9b)
  tall.controllers = {"stroll@1", "walker@1"};
  r.archetypes.push_back(tall);
  ca::avatar_archetype kart; // a vehicle (section 18.6): its id rides with the section
  kart.id = "kart";
  kart.vehicle = "roboracer";
  r.archetypes.push_back(kart);
  ca::avatar_controller stroll;
  stroll.id = "stroll@1";
  stroll.params = {{"walk_speed", 1.1}, {"turn", 0.3}};
  r.controllers.push_back(stroll);
  r.policy.max_speed = 5.5;
  r.policy.allow_vertical = true;
  r.policy.energy.enabled = false;
  r.policy.energy.empty = ca::avatar_energy_policy::when_empty::stop;
  r.policy.energy.transport_cost = 0.125;
  r.policy.energy.run_cost = 0.375;

  ca::world_rules none;
  EXPECT_FALSE(rc::read_room_physics(app, "r", none.physics)) << "none written yet";
  EXPECT_FALSE(rc::read_avatar_policy(app, "r", none.policy));
  EXPECT_TRUE(rc::read_room_rules(app, "r") == ca::default_world_rules());

  rc::write_room_rules(app, "r", r, 120);
  EXPECT_TRUE(rc::read_room_rules(app, "r") == r);
  for (const ca::section_stamp &s :
       {rc::room_physics_stamp(app, "r"), rc::avatar_archetypes_stamp(app, "r"),
        rc::avatar_policy_stamp(app, "r"), rc::room_controllers_stamp(app, "r")}) {
    EXPECT_EQ(s.rev, 1u);
    EXPECT_EQ(s.at, 120u);
    EXPECT_EQ(s.epoch, ca::section_epoch(app));
  }
  // Each section has its own revision.
  r.policy.max_speed = 3.0;
  EXPECT_EQ(rc::write_avatar_policy(app, "r", r.policy, 300).rev, 2u);
  EXPECT_EQ(rc::room_physics_stamp(app, "r").rev, 1u);
  ca::avatar_policy p;
  ASSERT_TRUE(rc::read_avatar_policy(app, "r", p));
  EXPECT_EQ(p.max_speed, 3.0);
  EXPECT_EQ(rc::avatar_policy_stamp(app, "r").at, 300u);
}

// An avatar archetype may be one of the world's vehicles (section 18.6, OW6c): its vehicle: names
// a vehicle archetype, which must be there. A vehicle is no person's body: avatar() is the first
// archetype that is not one.
TEST(WorldRulesTest, AnAvatarArchetypeMayBeAVehicle) {
  if (!ca::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  std::string why;
  const ca::world_rules r = rules_of(R"(
world:
  vehicles:
    archetypes:
      rover: { plant: kinematic, vehicle: { preset: roboracer }, controllers: [nav@1, none] }
  avatars:
    archetypes:
      racer: { vehicle: rover }
      person: { body: { mass: 80 } }
)",
                                     why);
  ASSERT_EQ(why, "");
  ASSERT_EQ(r.archetypes.size(), 2u);
  EXPECT_EQ(r.archetypes[0].id, "racer");
  EXPECT_EQ(r.archetypes[0].vehicle, "rover");
  EXPECT_EQ(r.archetypes[1].vehicle, "");
  EXPECT_EQ(r.avatar().id, "person") << "the first person, not the vehicle";
  EXPECT_EQ(r.avatar().body.mass, 80.0);
  ASSERT_NE(r.find_avatar("racer"), nullptr);
  EXPECT_EQ(r.find_avatar("dragon"), nullptr);

  rules_of("world: { avatars: { archetypes: { racer: { vehicle: rover } } } }", why);
  EXPECT_NE(why.find("is vehicle 'rover', which vehicles: archetypes: does not define"),
            std::string::npos)
      << why;
  rules_of("world: { avatars: { archetypes: { racer: { vehicle: [a, b] } } } }", why);
  EXPECT_NE(why.find("vehicle: expects a vehicle archetype's id"), std::string::npos) << why;
}

// A person may be drawn as a character (section 18.12): skin: names its SKN file, alone or with the
// image that colours it, and the room's tree carries both to its clients (a skin taken away goes
// from the tree too). A vehicle is no person: a skin on one is refused.
TEST(WorldRulesTest, AnAvatarArchetypeMayNameASkin) {
  if (!ca::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  std::string why;
  ca::world_rules r = rules_of(R"(
world:
  avatars:
    archetypes:
      person: { body: { mass: 80 } }
      g1: { skin: unitree_g1_mannequin.skn }
      dressed: { skin: { file: unitree_g1_mannequin.skn, texture: mannequin_basecolor.png } }
)",
                               why);
  ASSERT_EQ(why, "");
  ASSERT_EQ(r.archetypes.size(), 3u);
  EXPECT_EQ(r.archetypes[0].skin, "");
  EXPECT_EQ(r.archetypes[1].skin, "unitree_g1_mannequin.skn");
  EXPECT_EQ(r.archetypes[1].skin_texture, "");
  EXPECT_EQ(r.archetypes[2].skin, "unitree_g1_mannequin.skn");
  EXPECT_EQ(r.archetypes[2].skin_texture, "mannequin_basecolor.png");

  cvc::app app;
  rc::write_avatar_archetypes(app, "r", r.archetypes, 100);
  std::vector<ca::avatar_archetype> back;
  ASSERT_TRUE(rc::read_avatar_archetypes(app, "r", back));
  EXPECT_EQ(back, r.archetypes);
  r.archetypes[2].skin.clear();
  r.archetypes[2].skin_texture.clear();
  rc::write_avatar_archetypes(app, "r", r.archetypes, 200);
  ASSERT_TRUE(rc::read_avatar_archetypes(app, "r", back));
  EXPECT_EQ(back[2].skin, "") << "a skin taken away goes";
  EXPECT_EQ(back[2].skin_texture, "");
  EXPECT_EQ(back[1].skin, "unitree_g1_mannequin.skn");

  rules_of("world: { avatars: { archetypes: { p: { skin: { texture: a.png } } } } }", why);
  EXPECT_NE(why.find("skin: names no file:"), std::string::npos) << why;
  rules_of("world: { avatars: { archetypes: { p: { skin: [a, b] } } } }", why);
  EXPECT_NE(why.find("skin: expects an SKN file's name"), std::string::npos) << why;
  rules_of(R"(
world:
  vehicles:
    archetypes:
      rover: { plant: kinematic, vehicle: { preset: roboracer }, controllers: [nav@1, none] }
  avatars:
    archetypes:
      person: {}
      racer: { vehicle: rover, skin: a.skn }
)",
           why);
  EXPECT_NE(why.find("is a vehicle: skin: is a person's"), std::string::npos) << why;
}

// People the world starts with (world: avatars: start:; ARIADNE_WORLDS.md section 18.4, OW3): a
// person whose driver is a navigator. The relay runs them; they are not one of the room's rules
// sections.
TEST(WorldRulesTest, AvatarsStartDeclaresNavigatedPeople) {
  if (!ca::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  std::string why;
  std::vector<std::string> warnings;
  const ca::world_rules r = rules_of(R"(
world:
  avatars:
    archetypes:
      person: { body: { mass: 70 } }
      guard: { body: { mass: 90, height: 1.9 } }
    start:
      - { count: 6, team: 1 }
      - { name: sentry, archetype: guard, at: [10, 4], heading: 90, route: [[10, 4], [40, 4]],
          loop: true, speed: 1.2, color: [1, 0, 0], reach: 0.5, seed: 9, policy: builtin }
      - { name: waiter, at: [0, 0], driver: none, goal: [3, 3], hat: red }
)",
                                     why, &warnings);
  ASSERT_EQ(why, "");
  ASSERT_EQ(r.person_starts.size(), 3u);
  const ca::person_start &a = r.person_starts[0];
  EXPECT_EQ(a.count, 6);
  EXPECT_EQ(a.team, 1);
  EXPECT_EQ(a.archetype, "") << "the first person";
  EXPECT_EQ(a.driver, "nav@1") << "a navigator by default";
  EXPECT_EQ(a.speed, 1.4) << "a walk";
  EXPECT_EQ(a.reach, 1.0);
  EXPECT_FALSE(a.placed);
  EXPECT_FALSE(a.has_goal);
  EXPECT_TRUE(a.route.empty()) << "neither: it wanders";
  EXPECT_FALSE(a.has_color);
  const ca::person_start &b = r.person_starts[1];
  EXPECT_EQ(b.name, "sentry");
  EXPECT_EQ(b.archetype, "guard");
  EXPECT_TRUE(b.placed);
  EXPECT_EQ(b.x, 10.0);
  EXPECT_EQ(b.y, 4.0);
  EXPECT_TRUE(b.has_heading);
  EXPECT_EQ(b.heading, 90.0);
  ASSERT_EQ(b.route.size(), 2u);
  EXPECT_EQ(b.route[1][0], 40.0);
  EXPECT_TRUE(b.loop);
  EXPECT_EQ(b.speed, 1.2);
  EXPECT_TRUE(b.has_color);
  EXPECT_EQ(b.color[0], 1.0);
  EXPECT_EQ(b.reach, 0.5);
  EXPECT_EQ(b.seed, 9u);
  EXPECT_EQ(b.policy, "builtin");
  const ca::person_start &c = r.person_starts[2];
  EXPECT_EQ(c.driver, "none");
  EXPECT_TRUE(c.has_goal);
  EXPECT_EQ(c.gx, 3.0);
  EXPECT_TRUE(any_warning(warnings, "unknown key 'hat'")) << "a key it does not know warns";

  // Not a room rules section: the room's rules carry none of them.
  cvc::app app;
  rc::write_room_rules(app, "r", r, 1);
  EXPECT_TRUE(rc::read_room_rules(app, "r").person_starts.empty());

  // What cannot run is an error.
  const auto error_of = [&](const std::string &start) {
    std::string e;
    rules_of(R"(world:
  vehicles:
    archetypes:
      rover: { plant: kinematic, vehicle: roboracer }
  avatars:
    archetypes:
      person: {}
      kart: { vehicle: rover }
    start:
      - )" + start +
                 "\n",
             e);
    return e;
  };
  EXPECT_EQ(error_of("{ count: 2 }"), "");
  EXPECT_NE(error_of("{ archetype: kart }").find("which is a vehicle; a person walks"),
            std::string::npos);
  EXPECT_NE(error_of("{ archetype: dragon }").find("which archetypes: does not define"),
            std::string::npos);
  EXPECT_NE(error_of("{ count: 0 }").find("count: expects a whole number from 1 to 256"),
            std::string::npos);
  EXPECT_NE(error_of("{ count: 300 }").find("count: expects a whole number from 1 to 256"),
            std::string::npos);
  EXPECT_NE(error_of("{ goal: [1, 2], route: [[0, 0]] }").find("a goal: and a route:"),
            std::string::npos);
  EXPECT_NE(error_of("{ driver: nav@2 }").find("driver: 'nav@2' is not one (nav@1, none)"),
            std::string::npos);
  EXPECT_NE(error_of("{ speed: 0 }").find("speed: must be above 0"), std::string::npos);
  EXPECT_NE(error_of("{ speed: 9 }").find("at most the policy's max_speed"), std::string::npos)
      << "the veto would cap it anyway";
  EXPECT_NE(error_of("{ color: [2, 0, 0] }").find("color: expects [r, g, b]"), std::string::npos);
  EXPECT_NE(error_of("{ route: [] }").find("route: expects a list of points"), std::string::npos);
}

// A person the world starts walks under its own controller's policy (world_rules::policy_of), so
// its speed: is capped by that controller's max_speed, not the room's.
TEST(WorldRulesTest, APersonStartIsCappedByItsControllersMaxSpeed) {
  if (!ca::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  const auto error_of = [&](const std::string &start) {
    std::string e;
    rules_of(R"(world:
  controllers:
    jog@2: { kernel: walker, version: 2, policy: { max_speed: 1.0 } }
  avatars:
    policy: { max_speed: 4.0 }
    archetypes:
      person: {}
      stroller: { controllers: [jog@2] }
    start:
      - )" + start +
                 "\n",
             e);
    return e;
  };
  EXPECT_EQ(error_of("{ speed: 3 }"), "") << "the first person's controller has the room's 4 m/s";
  EXPECT_EQ(error_of("{ archetype: stroller, speed: 1 }"), "");
  const std::string e = error_of("{ archetype: stroller, speed: 1.5 }");
  EXPECT_NE(e.find("at most the policy's max_speed (1 m/s)"), std::string::npos) << e;
}

// A list is read by its count, so a shorter version leaves nothing of the longer one behind.
TEST(RoomRulesTest, AShorterListLeavesNothingBehind) {
  cvc::app app;
  ca::world_rules r = ca::default_world_rules();
  ca::avatar_archetype extra;
  extra.id = "extra";
  r.archetypes.push_back(extra);
  r.controllers.back().params = {{"walk_speed", 2.0}, {"turn", 1.0}}; // walker@2, the person's
  rc::write_room_rules(app, "r", r);
  r.archetypes.pop_back();
  r.controllers.back().params = {{"walk_speed", 2.5}};
  rc::write_room_rules(app, "r", r);
  const ca::world_rules back = rc::read_room_rules(app, "r");
  EXPECT_EQ(back.archetypes.size(), 1u);
  ASSERT_EQ(back.controllers.size(), 2u) << "walker@1 and walker@2";
  EXPECT_EQ(back.controllers.back().params.size(), 1u);
  EXPECT_EQ(back.controller().param("walk_speed", 0.0), 2.5);
  EXPECT_TRUE(back == r);
}

// The document's scene wind (scene: wind:, O14) is the room's: world_rules_from takes it into the
// physics rules, the room's physics section carries it to every holon, and a room without one
// writes the section it always did.
TEST(WorldRulesTest, TheScenesWindIsTheRooms) {
  cvc::app app;
  ca::LoadResult doc = ca::load_string(app, R"(
scene:
  wind: { speed: 14, dir: 120, gustiness: 0.3, base: 2 }
  nodes: []
)");
  ASSERT_TRUE(doc.ok) << doc.error;
  ASSERT_TRUE(doc.scene.wind.present);
  ca::world_rules r;
  ASSERT_EQ(ca::world_rules_from(doc.scene, nullptr, r, nullptr), "");
  EXPECT_EQ(r.physics.wind_speed, 14.0);
  EXPECT_EQ(r.physics.wind_dir, 120.0);
  EXPECT_EQ(r.physics.wind_gustiness, 0.3);
  EXPECT_EQ(r.physics.wind_base, 2.0);
  EXPECT_FALSE(r.physics == ca::default_world_rules().physics);
  rc::write_room_rules(app, "w", r, 10);
  ca::world_physics back;
  ASSERT_TRUE(rc::read_room_physics(app, "w", back));
  EXPECT_TRUE(back == r.physics) << "the room's section carries the wind";
  // A bad wind is refused.
  ca::world_rules bad = r;
  bad.physics.wind_speed = -1.0;
  EXPECT_NE(ca::check_world_rules(bad), "");
}

namespace {
// A world: block's content as server.rules takes it: amended onto R, or "" and the error in WHY.
ca::world_rules amended(const ca::world_rules &r, const std::string &yaml, std::string &why,
                        std::vector<std::string> *warnings = nullptr) {
  ca::Value block;
  ca::world_rules out = r;
  if (!ca::parse_value(yaml, block, &why))
    return out;
  why = ca::amend_world_block(block, out, warnings);
  return out;
}
} // namespace

// What refills each battery, by what its avatar is doing, and the room's shared reserve it refills
// from (ARIADNE_WORLDS.md section 18.13) are rules: the room's, each controller's own over them,
// and an admin's server.rules changes them. power_rest, the one refill before them, sets each
// state's refill the same map leaves out.
TEST(WorldRulesTest, TheSharedReserveAndRefillsAreRules) {
  if (!ca::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  const ca::world_rules d = ca::default_world_rules();
  EXPECT_EQ(d.policy.energy.refill_rest, 400.0);
  EXPECT_EQ(d.policy.energy.refill_walk, 300.0);
  EXPECT_EQ(d.policy.energy.refill_run, 100.0);
  EXPECT_EQ(d.policy.energy.refill_exhausted, 300.0);
  EXPECT_TRUE(d.shared_reserve.enabled) << "a room has one by default";
  EXPECT_EQ(d.shared_reserve.capacity, 600000.0);
  EXPECT_EQ(d.shared_reserve.regen, 1500.0);
  EXPECT_EQ(d.shared_reserve.start, 600000.0);

  std::string why;
  std::vector<std::string> warnings;
  const ca::world_rules r = rules_of(R"(
world:
  avatars:
    archetypes:
      person: { body: { mass: 70 }, controllers: [walker@2] }
      g1: { body: { mass: 35 }, controllers: [humanoid@1] }
    policy:
      energy: { refill_run: 50, power_rest: 250 }
    shared_reserve: { regen: 800, capacity: 200000, start: 100000 }
  controllers:
    humanoid@1:
      kernel: humanoid
      params: { max_vx: 1.0 }
      policy:
        energy: { power_rest: 0, refill_rest: 500 }
)",
                                     why, &warnings);
  ASSERT_EQ(why, "");
  EXPECT_TRUE(warnings.empty()) << warnings.front();
  const ca::avatar_energy_policy &e = r.policy.energy;
  EXPECT_EQ(e.refill_rest, 250.0) << "power_rest: each refill the map leaves out";
  EXPECT_EQ(e.refill_walk, 250.0);
  EXPECT_EQ(e.refill_run, 50.0) << "the one it sets, before or after power_rest";
  EXPECT_EQ(e.refill_exhausted, 250.0);
  EXPECT_TRUE(r.shared_reserve.enabled) << "left on";
  EXPECT_EQ(r.shared_reserve.regen, 800.0);
  EXPECT_EQ(r.shared_reserve.capacity, 200000.0);
  EXPECT_EQ(r.shared_reserve.start, 100000.0);
  const ca::avatar_controller *g1 = r.find_controller("humanoid@1");
  ASSERT_NE(g1, nullptr);
  const ca::avatar_energy_policy robot = r.policy_of(*g1).energy;
  EXPECT_EQ(robot.refill_rest, 500.0);
  EXPECT_EQ(robot.refill_walk, 0.0);
  EXPECT_EQ(robot.refill_run, 0.0);
  EXPECT_EQ(robot.refill_exhausted, 0.0);

  // An admin's server.rules: the shared reserve key by key, a controller's refill key by key.
  ca::world_rules b = amended(r,
                              "{ avatars: { shared_reserve: { enabled: false } },"
                              "  controllers: { humanoid@1: { policy: { energy: { refill_walk: "
                              "200, refill_rest: ~ } } } } }",
                              why);
  ASSERT_EQ(why, "");
  EXPECT_FALSE(b.shared_reserve.enabled);
  EXPECT_EQ(b.shared_reserve.regen, 800.0) << "the keys not named are kept";
  const ca::avatar_energy_policy robot_b = b.policy_of(*b.find_controller("humanoid@1")).energy;
  EXPECT_EQ(robot_b.refill_walk, 200.0);
  EXPECT_EQ(robot_b.refill_rest, 250.0) << "~ gives it back to the room";
  EXPECT_EQ(robot_b.refill_run, 0.0) << "kept";

  // What does not hold.
  amended(r, "avatars: { shared_reserve: { start: 300000 } }", why);
  EXPECT_EQ(why, "world: avatars: shared_reserve: start must be from 0 to its capacity");
  amended(r, "avatars: { shared_reserve: { regen: -1 } }", why);
  EXPECT_EQ(why, "world: avatars: shared_reserve: capacity and regen must be zero or more");
  amended(r, "avatars: { policy: { energy: { refill_walk: -5 } } }", why);
  EXPECT_EQ(why, "world: policy: energy: refill_walk must be zero or more");
  amended(r, "controllers: { humanoid@1: { policy: { energy: { refill_run: -1 } } } }", why);
  EXPECT_EQ(why, "world: controller 'humanoid@1': policy: energy: refill_run must be zero or more");
  amended(r, "avatars: { shared_reserve: { size: 3 } }", why, &warnings);
  EXPECT_EQ(why, "");
  EXPECT_EQ(warnings.back(), "world: avatars: shared_reserve: unknown key 'size', ignored");

  // The room's wire carries them all (room_rules.h), and a relay from before them reads as one.
  cvc::app app;
  rc::write_room_rules(app, "r", r, 30);
  const ca::world_rules back = rc::read_room_rules(app, "r");
  EXPECT_TRUE(back.policy == r.policy);
  EXPECT_TRUE(back.controllers == r.controllers);
  ca::avatar_shared_policy sr;
  ASSERT_TRUE(rc::read_avatar_shared_policy(app, "r", sr));
  EXPECT_TRUE(sr == r.shared_reserve);
}

// Each controller may set its own policy (movement and energy), over the room's: a person and a
// robot in one room each move and spend under their own. A key it leaves out is the room's.
TEST(WorldRulesTest, AControllerMaySetItsOwnPolicy) {
  if (!ca::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  std::string why;
  std::vector<std::string> warnings;
  const ca::world_rules r = rules_of(R"(
world:
  avatars:
    archetypes:
      person: { body: { mass: 70 }, controllers: [walker@2] }
      g1: { body: { mass: 35 }, controllers: [humanoid@1] }
    policy:
      max_speed: 5
      energy: { reserve_max: 30000, power_rest: 300 }
  controllers:
    humanoid@1:
      kernel: humanoid
      params: { max_vx: 1.0 }
      policy:
        max_speed: 1.2
        energy: { reserve_max: 500000, power_rest: 0, empty: stop, recover_fraction: 0.5 }
)",
                                     why, &warnings);
  ASSERT_EQ(why, "");
  EXPECT_TRUE(warnings.empty()) << warnings.front();
  const ca::avatar_controller *g1 = r.find_controller("humanoid@1");
  ASSERT_NE(g1, nullptr);
  EXPECT_TRUE(g1->policy.any());
  const ca::avatar_policy robot = r.policy_of(*g1);
  EXPECT_EQ(robot.max_speed, 1.2);
  EXPECT_EQ(robot.energy.reserve_max, 500000.0);
  EXPECT_EQ(robot.energy.refill_rest, 0.0) << "power_rest: every state's refill";
  EXPECT_EQ(robot.energy.refill_walk, 0.0);
  EXPECT_EQ(robot.energy.refill_run, 0.0);
  EXPECT_EQ(robot.energy.refill_exhausted, 0.0);
  EXPECT_EQ(robot.energy.empty, ca::avatar_energy_policy::when_empty::stop);
  EXPECT_EQ(robot.energy.recover_fraction, 0.5);
  EXPECT_EQ(robot.energy.power_max, r.policy.energy.power_max) << "a key left out: the room's";
  EXPECT_EQ(robot.allow_vertical, r.policy.allow_vertical);
  const ca::avatar_policy person = r.policy_of(r.avatar());
  EXPECT_EQ(person, r.policy) << "a controller with no policy: the room's";
  EXPECT_EQ(person.max_speed, 5.0);
  EXPECT_EQ(r.policy_of(r.archetypes[1]), robot) << "an archetype's: its controller's";
  EXPECT_EQ(ca::check_world_rules(r), "");

  // A controller's own policy is checked as the room's is, and says whose it is.
  ca::world_rules bad = r;
  for (ca::avatar_controller &c : bad.controllers)
    if (c.id == "humanoid@1")
      c.policy.reserve_max = -1.0;
  const std::string e = ca::check_world_rules(bad);
  EXPECT_NE(e.find("controller 'humanoid@1': policy: energy: reserve_max"), std::string::npos) << e;
  // And a key it does not know is a warning, not an error.
  warnings.clear();
  rules_of("world:\n  controllers:\n    walker@2: { policy: { max_sped: 3 } }\n", why, &warnings);
  EXPECT_EQ(why, "");
  EXPECT_TRUE(any_warning(warnings, "max_sped")) << "a misspelt key is said";
}

// server.rules amends the rules in force: a controller named keeps what the block leaves out, its
// params and policy keys one by one; ~ gives a policy key back to the room; a room policy key
// replaces that key alone. A document's world: block, by contrast, gives a controller whole.
TEST(WorldRulesTest, AnAmendChangesOnlyWhatItNames) {
  if (!ca::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  ca::world_rules r = ca::default_world_rules();
  r.controllers.push_back(
      ca::avatar_controller{"humanoid@1", "humanoid", 1, {{"max_vx", 1.0}, {"walk_speed", 0.8}}});
  r.policy.max_speed = 5.0;
  std::string why;
  std::vector<std::string> warnings;
  ca::world_rules a = amended(r, R"(
avatars: { policy: { energy: { run_cost: 0.5 } } }
controllers:
  humanoid@1:
    params: { walk_speed: 0.7 }
    policy: { max_speed: 1.1, energy: { reserve_max: 400000, power_rest: 0 } }
)",
                              why, &warnings);
  ASSERT_EQ(why, "");
  EXPECT_TRUE(warnings.empty()) << warnings.front();
  const ca::avatar_controller *g1 = a.find_controller("humanoid@1");
  ASSERT_NE(g1, nullptr);
  EXPECT_EQ(g1->kernel, "humanoid") << "kept";
  EXPECT_EQ(g1->param("max_vx", 0.0), 1.0) << "a param it leaves out is kept";
  EXPECT_EQ(g1->param("walk_speed", 0.0), 0.7);
  EXPECT_EQ(a.policy_of(*g1).max_speed, 1.1);
  EXPECT_EQ(a.policy_of(*g1).energy.reserve_max, 400000.0);
  EXPECT_EQ(a.policy.max_speed, 5.0) << "the room's max_speed, not named, is kept";
  EXPECT_EQ(a.policy.energy.run_cost, 0.5);
  EXPECT_EQ(a.policy_of(*g1).energy.run_cost, 0.5) << "the robot leaves it to the room";

  // Another amend stacks on the last; ~ gives one key back.
  ca::world_rules b = amended(
      a, "controllers: { humanoid@1: { policy: { max_speed: ~, energy: { power_rest: 50 } } } }",
      why);
  ASSERT_EQ(why, "");
  const ca::avatar_controller *g1b = b.find_controller("humanoid@1");
  ASSERT_NE(g1b, nullptr);
  EXPECT_FALSE(g1b->policy.max_speed.has_value());
  EXPECT_EQ(b.policy_of(*g1b).max_speed, 5.0) << "the room's again";
  EXPECT_EQ(b.policy_of(*g1b).energy.reserve_max, 400000.0) << "kept";
  EXPECT_EQ(b.policy_of(*g1b).energy.refill_walk, 50.0);
  EXPECT_EQ(b.policy_of(*g1b).energy.refill_exhausted, 50.0);
  // energy: ~ gives all of its energy keys back.
  ca::world_rules c = amended(b, "controllers: { humanoid@1: { policy: { energy: ~ } } }", why);
  ASSERT_EQ(why, "");
  EXPECT_EQ(c.policy_of(*c.find_controller("humanoid@1")).energy, c.policy.energy);
  // policy: ~ all of it.
  ca::world_rules c2 = amended(b, "controllers: { humanoid@1: { policy: ~ } }", why);
  ASSERT_EQ(why, "");
  EXPECT_FALSE(c2.find_controller("humanoid@1")->policy.any());
  EXPECT_EQ(c2.find_controller("humanoid@1")->param("walk_speed", 0.0), 0.7) << "params kept";

  // A controller amend may add one; it needs its kernel then.
  ca::world_rules d = amended(r, "controllers: { stroll@1: { kernel: walker } }", why);
  ASSERT_EQ(why, "");
  EXPECT_NE(d.find_controller("stroll@1"), nullptr);
  // The document's parser gives the controller whole: params left out are gone.
  ca::Value block;
  ASSERT_TRUE(
      ca::parse_value("controllers: { humanoid@1: { kernel: humanoid, params: {} } }", block, &why))
      << why;
  ca::world_rules whole = r;
  ASSERT_EQ(ca::parse_world_block(block, whole), "");
  EXPECT_EQ(whole.find_controller("humanoid@1")->param("max_vx", -1.0), -1.0);
}

// A controller's own policy rides in the controllers section: only the keys it sets, so a reader
// gives it no more than the writer had.
TEST(RoomRulesTest, AControllersPolicyRoundTrips) {
  cvc::app app;
  ca::world_rules r = ca::default_world_rules();
  ca::avatar_controller g1{"humanoid@1", "humanoid", 1, {{"max_vx", 1.0}}};
  g1.policy.max_speed = 1.2;
  g1.policy.allow_vertical = false;
  g1.policy.reserve_max = 500000.0;
  g1.policy.refill_rest = 600.0;
  g1.policy.refill_walk = 0.0;
  g1.policy.empty = ca::avatar_energy_policy::when_empty::stop;
  r.controllers.push_back(g1);
  rc::write_room_rules(app, "r", r, 60);
  const ca::world_rules back = rc::read_room_rules(app, "r");
  EXPECT_TRUE(back == r);
  const ca::avatar_controller *g = back.find_controller("humanoid@1");
  ASSERT_NE(g, nullptr);
  EXPECT_EQ(g->policy, g1.policy);
  EXPECT_FALSE(g->policy.power_max.has_value()) << "not written, not read";
  const ca::avatar_controller *w = back.find_controller("walker@2");
  ASSERT_NE(w, nullptr);
  EXPECT_FALSE(w->policy.any()) << "a controller with none has none";
  // A shorter policy leaves nothing behind.
  r.controllers.back().policy = {};
  r.controllers.back().policy.max_speed = 0.9;
  rc::write_room_rules(app, "r", r, 120);
  // Keep the rules read back: find_controller points into them.
  const ca::world_rules back2 = rc::read_room_rules(app, "r");
  const ca::avatar_controller *g2 = back2.find_controller("humanoid@1");
  ASSERT_NE(g2, nullptr);
  EXPECT_EQ(g2->policy, r.controllers.back().policy);
}

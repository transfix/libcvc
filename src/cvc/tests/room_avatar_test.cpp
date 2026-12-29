/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Avatar looks (room_avatar.h): the relay's catalog and each participant's choice in the room tree,
// and the look every client resolves from them -- the same for every viewer, the participant
// itself included. The two-node test uses room_intrinsics_test's harness (two apps + two shards +
// an inproc transport).

#include "temp_path.h"

#include <algorithm>
#include <cmath>                     // std::lround
#include <cvc/ariadne/app_runtime.h> // AppRuntime: the conference library's steps
#include <cvc/ariadne/ariadne.h>     // Runtime: the avatar verbs' test
#include <cvc/ariadne/conference/avatar_panel.h>
#include <cvc/ariadne/conference/room_avatar.h>
#include <cvc/ariadne/conference/room_intrinsics.h>
#include <cvc/ariadne/conference/room_rules.h> // the policy section
#include <cvc/ariadne/conference/room_write_gate.h>
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/holon_sync.h> // archetype_status: the body verbs' test
#include <cvc/ariadne/loader.h>     // have_yaml
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_transport_inproc.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace conf = cvc::ariadne::conference;

namespace {

bool same_rgb(const float a[3], const float b[3]) {
  return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
}

// The catalog's labels as a fresh read of the tree gives them, KIND "color" or "accessory",
// comma-joined (what the roster document makes of room-avatar-options).
std::string fresh_labels(cvc::app &app, const std::string &room, const std::string &kind) {
  const conf::avatar_catalog cat = conf::read_avatar_catalog(app, room);
  std::string s;
  const auto add = [&s](const std::string &label) { s += (s.empty() ? "" : ",") + label; };
  if (kind == "color")
    for (const conf::avatar_color_option &o : cat.colors)
      add(o.label);
  else
    for (const conf::avatar_accessory_option &o : cat.accessories)
      add(o.label);
  return s;
}

// Run SCRIPT as one of RT's action programs, draining until it ends: "" when it finished.
std::string run_to_end(cvc::ariadne::Runtime &rt, const std::string &script) {
  std::string how = "<still running>";
  bool ended = false;
  rt.run_program(script, [&](const std::string &h) { how = h, ended = true; });
  for (int i = 0; i < 1000 && !ended; ++i)
    rt.drain();
  return how;
}

} // namespace

// The default catalog: the automatic colour and nothing worn come first (the defaults), ids are
// unique, and every part of every accessory lies inside the envelope.
TEST(RoomAvatar, TheDefaultCatalogFitsTheEnvelope) {
  const conf::avatar_catalog c = conf::default_avatar_catalog();
  ASSERT_FALSE(c.colors.empty());
  ASSERT_FALSE(c.accessories.empty());
  EXPECT_EQ(c.colors.front().id, "auto");
  EXPECT_TRUE(c.colors.front().automatic);
  EXPECT_EQ(c.accessories.front().id, "none");
  EXPECT_TRUE(c.accessories.front().parts.empty());
  for (const conf::avatar_accessory_option &a : c.accessories) {
    EXPECT_LE(a.parts.size(), conf::kMaxAccessoryParts) << a.id;
    for (const conf::avatar_part &p : a.parts)
      EXPECT_TRUE(conf::avatar_part_fits(p)) << a.id << " has a part outside the envelope";
  }
  for (std::size_t i = 0; i < c.colors.size(); ++i)
    for (std::size_t j = i + 1; j < c.colors.size(); ++j)
      EXPECT_NE(c.colors[i].id, c.colors[j].id);
}

// The catalog round-trips through the tree in its order; seeding is once only; a rewrite retires
// what it no longer offers.
TEST(RoomAvatar, TheCatalogRoundTripsAndSeedsOnce) {
  cvc::app app;
  EXPECT_EQ(conf::avatar_catalog_revision(app, "r"), 0u);
  EXPECT_TRUE(conf::read_avatar_catalog(app, "r").empty());
  ASSERT_TRUE(conf::seed_avatar_catalog(app, "r"));
  EXPECT_FALSE(conf::seed_avatar_catalog(app, "r")) << "a seeded room keeps its catalog";
  EXPECT_EQ(conf::avatar_catalog_revision(app, "r"), 1u);

  const conf::avatar_catalog want = conf::default_avatar_catalog();
  const conf::avatar_catalog got = conf::read_avatar_catalog(app, "r");
  ASSERT_EQ(got.colors.size(), want.colors.size());
  ASSERT_EQ(got.accessories.size(), want.accessories.size());
  for (std::size_t i = 0; i < want.colors.size(); ++i) {
    EXPECT_EQ(got.colors[i].id, want.colors[i].id) << "in the catalog's order";
    EXPECT_EQ(got.colors[i].label, want.colors[i].label);
    EXPECT_EQ(got.colors[i].automatic, want.colors[i].automatic);
    EXPECT_TRUE(same_rgb(got.colors[i].color, want.colors[i].color)) << want.colors[i].id;
  }
  for (std::size_t i = 0; i < want.accessories.size(); ++i) {
    const conf::avatar_accessory_option &g = got.accessories[i], &w = want.accessories[i];
    EXPECT_EQ(g.id, w.id);
    EXPECT_EQ(g.label, w.label);
    ASSERT_EQ(g.parts.size(), w.parts.size()) << w.id;
    for (std::size_t k = 0; k < w.parts.size(); ++k) {
      EXPECT_EQ(g.parts[k].shape, w.parts[k].shape);
      EXPECT_EQ(g.parts[k].tint, w.parts[k].tint);
      EXPECT_TRUE(same_rgb(g.parts[k].pos, w.parts[k].pos)) << w.id << " part " << k;
      EXPECT_TRUE(same_rgb(g.parts[k].size, w.parts[k].size)) << w.id << " part " << k;
      EXPECT_EQ(g.parts[k].radius, w.parts[k].radius);
    }
  }

  // A smaller catalog: the options it drops are no longer offered, and a shorter accessory reads
  // back without the parts its longer self had.
  conf::avatar_catalog fewer;
  fewer.colors.push_back(want.colors[1]);
  conf::avatar_accessory_option hat = want.accessories[2]; // the top hat: two parts
  hat.parts.resize(1);
  fewer.accessories.push_back(hat);
  conf::write_avatar_catalog(app, "r", fewer);
  EXPECT_EQ(conf::avatar_catalog_revision(app, "r"), 2u);
  const conf::avatar_catalog now = conf::read_avatar_catalog(app, "r");
  ASSERT_EQ(now.colors.size(), 1u);
  EXPECT_EQ(now.colors[0].id, want.colors[1].id);
  EXPECT_EQ(
      app.root().findDescendant(conf::room_avatars_path("r") + ".colors." + want.colors[0].id),
      nullptr)
      << "a dropped option leaves the tree";
  ASSERT_EQ(now.accessories.size(), 1u);
  EXPECT_EQ(now.accessories[0].parts.size(), 1u);
  EXPECT_THROW(
      conf::write_avatar_catalog(
          app, "r", conf::avatar_catalog{{conf::avatar_color_option{"a.b", "bad", false, {}}}, {}}),
      std::invalid_argument);
}

// What a choice resolves to: the automatic colour is the pid's, the same on every client and for
// the participant itself; a named colour overrides it; a tint takes the body's or the visor's
// colour; a choice the catalog lacks draws as the default; labels pick as ids do.
TEST(RoomAvatar, AChoiceResolvesTheSameForEveryone) {
  const conf::avatar_catalog c = conf::default_avatar_catalog();
  float auto_a[3], auto_b[3];
  conf::auto_avatar_color("alice", auto_a);
  conf::auto_avatar_color("bob", auto_b);
  EXPECT_FALSE(same_rgb(auto_a, auto_b)) << "people who never chose still differ";

  const conf::avatar_look unchosen = conf::resolve_avatar_look(c, {}, "alice");
  EXPECT_TRUE(same_rgb(unchosen.body, auto_a));
  EXPECT_EQ(unchosen.color_id, "auto");
  EXPECT_EQ(unchosen.accessory_id, "none");
  EXPECT_TRUE(unchosen.parts.empty());

  const conf::avatar_look teal = conf::resolve_avatar_look(c, {"teal", "cap"}, "alice");
  EXPECT_TRUE(same_rgb(teal.body, c.find_color("teal")->color));
  EXPECT_EQ(teal.accessory_id, "cap");
  ASSERT_FALSE(teal.parts.empty());
  EXPECT_TRUE(same_rgb(teal.parts[0].color, teal.visor)) << "the cap is tinted like the visor";
  EXPECT_NE(teal.key, unchosen.key);
  EXPECT_EQ(conf::resolve_avatar_look(c, {"Teal", "Cap"}, "alice").key, teal.key)
      << "a label picks what its id does";

  const conf::avatar_look pack = conf::resolve_avatar_look(c, {"crimson", "backpack"}, "x");
  bool body_tinted = false;
  for (const conf::avatar_part &p : pack.parts)
    body_tinted |= p.tint == "body" && same_rgb(p.color, pack.body);
  EXPECT_TRUE(body_tinted) << "a body-tinted part takes the chosen colour";

  const conf::avatar_look unknown = conf::resolve_avatar_look(c, {"plaid", "jetpack"}, "alice");
  EXPECT_EQ(unknown.key, unchosen.key) << "what the catalog does not offer draws as the default";

  const conf::avatar_look bare = conf::resolve_avatar_look(conf::avatar_catalog{}, {"teal"}, "bob");
  EXPECT_TRUE(same_rgb(bare.body, auto_b)) << "no catalog yet: the automatic colour";
  EXPECT_TRUE(bare.parts.empty());
}

// The envelope is the body grown 0.15 m on every side and 0.3 m on top: a part reaching past it is
// dropped, and so is any part past kMaxAccessoryParts.
TEST(RoomAvatar, PartsOutsideTheEnvelopeAreNotDrawn) {
  conf::avatar_part inside;
  inside.size[0] = inside.size[1] = inside.size[2] = 0.2f;
  inside.pos[0] = inside.pos[1] = 0.0f;
  inside.pos[2] = conf::kAvatarHeight + 0.1f;
  EXPECT_TRUE(conf::avatar_part_fits(inside));
  conf::avatar_part wide = inside;
  wide.size[0] = 2.0f * conf::kAccessoryReach + 0.01f;
  EXPECT_FALSE(conf::avatar_part_fits(wide)) << "wider than the envelope";
  conf::avatar_part tall = inside;
  tall.pos[2] = conf::kAccessoryTop;
  EXPECT_FALSE(conf::avatar_part_fits(tall)) << "above the envelope";
  conf::avatar_part sunk = inside;
  sunk.pos[2] = 0.05f;
  EXPECT_FALSE(conf::avatar_part_fits(sunk)) << "below the feet";
  conf::avatar_part ball;
  ball.shape = "sphere";
  ball.radius = 0.05f;
  ball.pos[2] = conf::kAccessoryTop - 0.05f;
  EXPECT_TRUE(conf::avatar_part_fits(ball));
  conf::avatar_part odd = inside;
  odd.shape = "teapot";
  EXPECT_FALSE(conf::avatar_part_fits(odd)) << "a shape no renderer draws";

  conf::avatar_catalog c;
  c.colors.push_back(conf::avatar_color_option{"auto", "Automatic", true, {}});
  conf::avatar_accessory_option big{"big", "Big", {inside, wide, tall}};
  for (int i = 0; i < 10; ++i)
    big.parts.push_back(inside);
  c.accessories.push_back(big);
  const conf::avatar_look look = conf::resolve_avatar_look(c, {"auto", "big"}, "p");
  EXPECT_EQ(look.parts.size(), conf::kMaxAccessoryParts)
      << "the two outside parts dropped, then the rest capped";
}

// The relay's policy (§5k) round-trips through the tree, bumping its revision (room_rules.h); a
// reserve reads back as written, in whole joules.
TEST(RoomAvatar, ThePolicyAndAReserveRoundTrip) {
  cvc::app app;
  cvc::ariadne::avatar_policy policy;
  cvc::ariadne::avatar_energy_policy &p = policy.energy;
  EXPECT_FALSE(conf::read_avatar_policy(app, "r", policy)) << "none written yet";
  EXPECT_EQ(conf::avatar_policy_stamp(app, "r").rev, 0u);
  p.enabled = true;
  p.force_max = 600.0;
  p.refill_rest = 150.0;
  p.refill_walk = 140.0;
  p.refill_run = 130.0;
  p.refill_exhausted = 120.0;
  p.reserve_max = 12000.0;
  p.transport_cost = 0.25;
  p.run_cost = 0.5;
  p.empty = cvc::ariadne::avatar_energy_policy::when_empty::stop;
  p.recover_fraction = 0.5;
  conf::write_avatar_policy(app, "r", policy);
  EXPECT_EQ(conf::avatar_policy_stamp(app, "r").rev, 1u);
  cvc::ariadne::avatar_policy read;
  const cvc::ariadne::avatar_energy_policy &q = read.energy;
  ASSERT_TRUE(conf::read_avatar_policy(app, "r", read));
  EXPECT_TRUE(q.enabled);
  EXPECT_DOUBLE_EQ(q.force_max, 600.0);
  EXPECT_DOUBLE_EQ(q.refill_rest, 150.0);
  EXPECT_DOUBLE_EQ(q.refill_walk, 140.0);
  EXPECT_DOUBLE_EQ(q.refill_run, 130.0);
  EXPECT_DOUBLE_EQ(q.refill_exhausted, 120.0);
  EXPECT_DOUBLE_EQ(q.reserve_max, 12000.0);
  EXPECT_FLOAT_EQ(static_cast<float>(q.transport_cost), 0.25f);
  EXPECT_FLOAT_EQ(static_cast<float>(q.run_cost), 0.5f);
  EXPECT_EQ(q.empty, cvc::ariadne::avatar_energy_policy::when_empty::stop);
  EXPECT_DOUBLE_EQ(q.recover_fraction, 0.5);
  p.enabled = false;
  conf::write_avatar_policy(app, "r", policy);
  EXPECT_EQ(conf::avatar_policy_stamp(app, "r").rev, 2u);
  ASSERT_TRUE(conf::read_avatar_policy(app, "r", read));
  EXPECT_FALSE(q.enabled);

  double j = 0.0;
  std::uint64_t t = 0;
  EXPECT_FALSE(conf::read_avatar_reserve(app, "r", "A", j, t));
  conf::write_avatar_reserve(app, "r", "A", 1234.4, 77);
  ASSERT_TRUE(conf::read_avatar_reserve(app, "r", "A", j, t));
  EXPECT_DOUBLE_EQ(j, 1234.0);
  EXPECT_EQ(t, 77u);

  // The room's shared reserve (ARIADNE_WORLDS.md section 18.13): its policy rides the policy
  // section; its level and the share its refills give are published beside it.
  cvc::ariadne::avatar_shared_policy shared;
  ASSERT_TRUE(conf::read_avatar_shared_policy(app, "r", shared));
  EXPECT_TRUE(shared == cvc::ariadne::avatar_shared_policy{}) << "written as the default";
  cvc::ariadne::avatar_shared_policy mine;
  mine.capacity = 90000.0, mine.regen = 450.0, mine.start = 0.0;
  conf::write_avatar_policy(app, "r", policy, 0, 0, mine);
  ASSERT_TRUE(conf::read_avatar_shared_policy(app, "r", shared));
  EXPECT_TRUE(shared == mine);
  double level = 0.0, share = 0.0;
  EXPECT_FALSE(conf::read_shared_reserve(app, "r", level, share, t)) << "none published yet";
  conf::write_shared_reserve(app, "r", 51234.6, 0.375, 90);
  ASSERT_TRUE(conf::read_shared_reserve(app, "r", level, share, t));
  EXPECT_DOUBLE_EQ(level, 51235.0) << "whole joules";
  EXPECT_DOUBLE_EQ(share, 0.375);
  EXPECT_EQ(t, 90u);
  // A relay from before the refill by state wrote one power_rest and no refill_*: every state's.
  {
    auto &st = cvc::state::instance(app);
    const std::string e = conf::avatar_policy_path("r") + ".energy.";
    for (const char *k : {"refill_rest", "refill_walk", "refill_run", "refill_exhausted"})
      st(e + k).value(std::string());
    st(e + "power_rest").value("220");
    cvc::ariadne::avatar_policy old;
    ASSERT_TRUE(conf::read_avatar_policy(app, "r", old));
    EXPECT_EQ(old.energy.refill_rest, 220.0);
    EXPECT_EQ(old.energy.refill_walk, 220.0);
    EXPECT_EQ(old.energy.refill_run, 220.0);
    EXPECT_EQ(old.energy.refill_exhausted, 220.0);
  }
}

// An avatar's motion (walker@2, OW9c): nothing while it has only walked, so a dry world's tree is
// unchanged; then what it is doing in the water, back to walking once it was anything else.
TEST(RoomAvatar, TheMotionIsPublishedOnceItLeavesTheLand) {
  cvc::app app;
  using cvc::ariadne::avatar_motion;
  avatar_motion m = avatar_motion::swimming;
  conf::write_avatar_motion(app, "r", "A", avatar_motion::walking);
  EXPECT_FALSE(conf::read_avatar_motion(app, "r", "A", m)) << "only walked: nothing written";
  conf::write_avatar_motion(app, "r", "A", avatar_motion::wading);
  ASSERT_TRUE(conf::read_avatar_motion(app, "r", "A", m));
  EXPECT_EQ(m, avatar_motion::wading);
  conf::write_avatar_motion(app, "r", "A", avatar_motion::swimming);
  ASSERT_TRUE(conf::read_avatar_motion(app, "r", "A", m));
  EXPECT_EQ(m, avatar_motion::swimming);
  conf::write_avatar_motion(app, "r", "A", avatar_motion::walking);
  ASSERT_TRUE(conf::read_avatar_motion(app, "r", "A", m));
  EXPECT_EQ(m, avatar_motion::walking) << "out of the water again";
  EXPECT_FALSE(cvc::ariadne::avatar_motion_of("flying", m));
}

// Across the wire: the relay's catalog reaches a client, the client's choice reaches the relay and
// the other client, and both clients resolve the chooser's look the same -- the chooser included.
// The relay's write gate lets a participant write its own choice and nothing else.
TEST(RoomAvatar, AChoiceReplicatesAndOnlyItsOwnerMayWriteIt) {
  cvc::app aS, aA, aB;
  cvc::state_transport_inproc tp;
  cvc::state_cluster_shard sS(aS, "C", "S"), sA(aA, "C", "A"), sB(aB, "C", "B");
  for (cvc::state_cluster_shard *s : {&sS, &sA, &sB}) {
    s->attach();
    tp.register_shard(s);
  }

  ASSERT_TRUE(conf::seed_avatar_catalog(aS, "room"));
  conf::room_join(aA, "room", "A", "Alice");
  conf::room_join(aB, "room", "B", "Bob");
  tp.pump_all();
  EXPECT_EQ(conf::read_avatar_catalog(aA, "room").colors.size(),
            conf::default_avatar_catalog().colors.size())
      << "the relay's catalog reached the client";

  conf::write_avatar_choice(aA, "room", "A", {"violet", "halo"});
  tp.pump_all();
  for (cvc::app *a : {&aS, &aB}) {
    const conf::avatar_choice ch = conf::read_avatar_choice(*a, "room", "A");
    EXPECT_EQ(ch.color, "violet");
    EXPECT_EQ(ch.accessory, "halo");
  }
  const conf::avatar_look seen_by_a = conf::resolve_avatar_look(
      conf::read_avatar_catalog(aA, "room"), conf::read_avatar_choice(aA, "room", "A"), "A");
  const conf::avatar_look seen_by_b = conf::resolve_avatar_look(
      conf::read_avatar_catalog(aB, "room"), conf::read_avatar_choice(aB, "room", "A"), "A");
  EXPECT_EQ(seen_by_a.key, seen_by_b.key) << "Alice sees herself as Bob sees her";
  EXPECT_EQ(seen_by_a.accessory_id, "halo");

  const conf::room_write_gate gate("room");
  const std::string own = conf::room_participant_path("room", "A") + cvc::state::SEPARATOR +
                          "avatar" + cvc::state::SEPARATOR + "color";
  const std::string theirs = conf::room_participant_path("room", "B") + cvc::state::SEPARATOR +
                             "avatar" + cvc::state::SEPARATOR + "color";
  const std::string catalog = conf::room_avatars_path("room") + cvc::state::SEPARATOR + "rev";
  EXPECT_TRUE(gate.may_write("A", own, cvc::state_mutation_op::set_value))
      << "a participant writes its own choice";
  EXPECT_FALSE(gate.may_write("A", theirs, cvc::state_mutation_op::set_value))
      << "but not someone else's";
  EXPECT_FALSE(gate.may_write("A", catalog, cvc::state_mutation_op::set_value))
      << "nor the catalog: only the relay supplies it";
  const std::string reserve = conf::room_participant_path("room", "A") + cvc::state::SEPARATOR +
                              "energy" + cvc::state::SEPARATOR + "reserve";
  EXPECT_FALSE(gate.may_write("A", reserve, cvc::state_mutation_op::set_value))
      << "nor its own reserve: the relay counts it";

  for (cvc::state_cluster_shard *s : {&sS, &sA, &sB}) {
    tp.unregister_shard(s);
    s->detach();
  }
}

// The Avatar window's model (avatar_panel.h): from the client holon and the room tree it publishes
// the look, the body, the relay's policy, the reserve, balanced books and a history that grows a
// sample per period, under <prefix>.self.avatar.
TEST(RoomAvatar, ThePanelPublishesTheBudgetLedgerAndHistory) {
  cvc::app app;
  conf::seed_avatar_catalog(app, "room");
  conf::write_avatar_choice(app, "room", "A", {"teal", "cap"});
  cvc::ariadne::holon_config cfg;
  cfg.physics = true;
  cvc::ariadne::holon client(cvc::ariadne::holon_role::client, cfg);
  conf::avatar_panel panel(/*period=*/0.25, /*capacity=*/8);
  client.add_participant("A", /*local=*/true);
  panel.update(client, app, "room", "A", 0.0);
  if (!client.physics()) {
    EXPECT_FALSE(panel.ready()) << "no physics, no energy to show";
    GTEST_SKIP() << "no Jolt backend in this build";
  }
  cvc::ariadne::avatar_static floor;
  floor.center = cvc::physics::vec3{0.0, 0.0, -0.1};
  floor.half_extents = cvc::physics::vec3{200.0, 200.0, 0.1};
  client.set_statics({floor}, 1);
  client.set_intent("A", cvc::ariadne::avatar_intent{cvc::physics::vec3{4.0, 0.0, 0.0}});
  const double dt = client.clock().fixed_dt();
  for (int i = 0; i < 240; ++i) { // 2 s: eight samples of a quarter second
    client.advance(dt);
    panel.update(client, app, "room", "A", dt);
  }
  ASSERT_TRUE(panel.ready());
  EXPECT_EQ(panel.reserve_history().size(), 8u) << "capped at its capacity";
  EXPECT_GT(panel.power_history().back(), 1000.0) << "running at 4 m/s spends ~1.1 kW";
  panel.publish(app, "ui.docs.conf");
  const auto get = [&](const std::string &k) {
    cvc::state *n = app.root().findDescendant("ui.docs.conf.self.avatar." + k);
    return n ? n->value() : std::string("<missing>");
  };
  EXPECT_EQ(get("ready"), "1");
  EXPECT_EQ(get("look.color"), "Teal");
  EXPECT_EQ(get("look.accessory"), "Cap");
  EXPECT_EQ(get("controller"), "walker@2") << "the room's (its rules' default)";
  EXPECT_EQ(get("density"), "985 kg/m^3: floats head-out") << "a person's (OW9b)";
  EXPECT_EQ(get("motion"), "walking") << "on the floor (OW9d)";
  EXPECT_EQ(get("ledger.swam"), "none") << "not a stroke yet";
  EXPECT_EQ(get("body"), "0.50 x 0.50 x 1.70 m box, 70 kg");
  EXPECT_EQ(get("policy.reserve"), "30.0 kJ");
  // Past its 2 m/s walk carrying costs more (rising to running's price at its 4 m/s run): 300 W
  // carries it at 2.09 m/s.
  EXPECT_EQ(get("policy.sustains"), "2.1 m/s");
  EXPECT_EQ(get("policy.running"), "1.10 kW at 4.0 m/s");
  EXPECT_EQ(get("policy.running_tip"),
            "Run held, you ask 4.0 m/s for 2.0 walking. Above a walk, carrying costs more, up to "
            "0.40 x m g |v| at 4.0 m/s: 275 J a metre against 137.");
  EXPECT_EQ(get("policy.carrying_tip"),
            "Walking, carrying your weight along costs 0.20 x m g |v|: 137 J a metre.");
  // It asks 4 m/s, its run_speed: a run, at running's price, on its own line.
  const std::string ran = get("ledger.ran");
  EXPECT_NE(ran.find(" m for "), std::string::npos) << ran;
  EXPECT_NE(ran.find(" J/m"), std::string::npos) << ran;
  EXPECT_EQ(get("policy.sustains_tip"),
            "The speed walking's refill keeps up for as long as you like.");
  // Its refill, by what it is doing, from the room's shared reserve (a client follows the relay's).
  EXPECT_EQ(get("policy.refill"), "400 W / 300 W / 100 W");
  EXPECT_EQ(get("policy.refill_tip"),
            "What refills your battery, from the room's shared reserve: 400 W resting, 300 W "
            "walking, 100 W running, 300 W exhausted.");
  EXPECT_EQ(get("energy.refill"), "100 W running, from the room's reserve");
  EXPECT_EQ(get("room.on"), "1");
  EXPECT_EQ(get("room.text"), "600.0 kJ of 600.0 kJ") << "a client holds its start until told";
  EXPECT_EQ(get("room.line"), "regains 1.50 kW; batteries ask 100 W, each gets all of it");
  EXPECT_EQ(get("room.fraction"), "1.0000");
  const cvc::ariadne::avatar_energy &pe = panel.energy();
  const double drawn = pe.ledger.refilled - pe.ledger.overflow;
  EXPECT_GT(drawn, 150.0) << "2 s of refills, most of it running's 100 W";
  EXPECT_LT(drawn, 400.0);
  EXPECT_EQ(get("ledger.drawn"), std::to_string(std::lround(drawn)) + " J")
      << "what its battery kept of its refills";
  EXPECT_EQ(get("policy.push"), "840 N") << "a short value; what it means is its tip";
  EXPECT_EQ(get("policy.push_tip"), "The most you push with: 12.0 m/s^2 at this mass.");
  EXPECT_EQ(get("energy.state"), "spending");
  EXPECT_LT(std::stod(get("energy.fraction")), 1.0);
  EXPECT_EQ(get("ledger.start"), "30.0 kJ");
  EXPECT_EQ(get("ledger.residual"), "0.000 J") << "the books balance";
  EXPECT_NE(get("ledger.work").find("J"), std::string::npos);
  EXPECT_GT(std::stod(get("ledger.share.carried")), 0.5) << "a steady walk is mostly carrying";
  const std::string reserve = get("history.reserve");
  EXPECT_EQ(std::count(reserve.begin(), reserve.end(), ','), 7) << "eight samples";
  EXPECT_EQ(get("history.window"), "the last 2 s");
}

// A robot's draw (humanoid@1) round-trips through the tree, rounded as written; a person has none.
TEST(RoomAvatar, ARobotsDrawRoundTrips) {
  cvc::app app;
  conf::avatar_robot_energy r;
  EXPECT_FALSE(conf::read_avatar_robot_energy(app, "r", "A", r)) << "none written yet";
  cvc::ariadne::avatar_energy e;
  EXPECT_EQ(conf::avatar_robot_energy_of(e).drawn(), 0.0) << "a person: no robot";
  e.robot_mass = 34.96; // a G1 with its battery is 35 kg
  e.power = 263.4;
  e.ledger.peak_power = 423.6;
  e.ledger.robot_motors = 331.2;
  e.ledger.robot_copper = 450.6;
  e.ledger.robot_idle = 533.5;
  e.ledger.robot_charged = 12.0;
  e.ledger.distance = 4.4831;
  e.ledger.time = 5.04;
  e.ledger.ran = 512.4;
  e.ledger.ran_distance = 1.2049;
  conf::write_avatar_robot_energy(app, "r", "A", conf::avatar_robot_energy_of(e));
  ASSERT_TRUE(conf::read_avatar_robot_energy(app, "r", "A", r));
  EXPECT_EQ(r.power, 263.0);
  EXPECT_EQ(r.peak, 424.0);
  EXPECT_EQ(r.motors, 331.0);
  EXPECT_EQ(r.copper, 451.0);
  EXPECT_EQ(r.idle, 534.0);
  EXPECT_EQ(r.charged, 12.0);
  EXPECT_DOUBLE_EQ(r.distance, 4.48);
  EXPECT_DOUBLE_EQ(r.time, 5.0);
  EXPECT_DOUBLE_EQ(r.mass, 35.0);
  EXPECT_EQ(r.drawn(), 331.0 + 451.0 + 534.0);
  EXPECT_EQ(r.ran, 512.0);
  EXPECT_DOUBLE_EQ(r.ran_distance, 1.20);
  // A relay from before the run line publishes none of it: read as 0, the rest as written.
  cvc::state *ran = app.root().findDescendant(
      conf::room_participant_path("r", "A") + cvc::state::SEPARATOR + "energy" +
      cvc::state::SEPARATOR + "robot" + cvc::state::SEPARATOR + "ran");
  ASSERT_NE(ran, nullptr);
  ran->value(std::string());
  conf::avatar_robot_energy older;
  ASSERT_TRUE(conf::read_avatar_robot_energy(app, "r", "A", older));
  EXPECT_EQ(older.ran, 0.0);
  EXPECT_EQ(older.motors, 331.0);
}

// A G1's owner whose client runs a box in its place (it does not predict robots) sees the robot's
// draw in the Avatar window, the relay's figures, not the box's: the box spends nothing, its power
// is the robot's, and what its battery paid is the relay's count.
TEST(RoomAvatar, ThePanelShowsTheRelaysRobotForAStandIn) {
  cvc::app app;
  cvc::ariadne::holon_config cfg;
  cfg.physics = true;
  cvc::ariadne::world_rules &rules = cfg.rules;
  rules.controllers.push_back(cvc::ariadne::avatar_controller{
      "humanoid@1", "humanoid", 1, {{"max_vx", 1.0}, {"walk_speed", 0.8}}});
  rules.archetypes.front().controllers = {"humanoid@1"};
  rules.archetypes.front().body = cvc::ariadne::avatar_body{35.0, 0.45, 1.32};
  cvc::ariadne::holon client(cvc::ariadne::holon_role::client, cfg);
  if (!client.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  cvc::ariadne::avatar_static floor;
  floor.center = cvc::physics::vec3{0.0, 0.0, -0.1};
  floor.half_extents = cvc::physics::vec3{200.0, 200.0, 0.1};
  client.set_statics({floor}, 1);
  client.add_participant("A", /*local=*/true);
  ASSERT_EQ(client.walker("A"), nullptr) << "a box stands in for the robot";
  conf::avatar_panel panel(/*period=*/0.25, /*capacity=*/8);
  const auto get = [&](const std::string &k) {
    cvc::state *n = app.root().findDescendant("ui.docs.conf.self.avatar." + k);
    return n ? n->value() : std::string("<missing>");
  };
  client.set_intent("A", cvc::ariadne::avatar_intent{cvc::physics::vec3{0.8, 0.0, 0.0}});
  const double dt = client.clock().fixed_dt();
  client.advance(dt);
  panel.update(client, app, "room", "A", dt);
  panel.publish(app, "ui.docs.conf");
  EXPECT_TRUE(panel.robot());
  EXPECT_FALSE(panel.robot_figures());
  EXPECT_EQ(get("robot.on"), "1");
  EXPECT_EQ(get("robot.source"), "waiting for the relay");

  conf::avatar_robot_energy r;
  r.power = 337.0;
  r.peak = 582.0;
  r.motors = 540.0;
  r.copper = 610.0;
  r.idle = 1067.0;
  r.distance = 12.0;
  r.time = 10.0;
  r.mass = 35.0;
  r.ran = 2100.0;
  r.ran_distance = 5.0;
  r.charged = r.drawn(); // the relay's battery paid it all
  conf::write_avatar_robot_energy(app, "room", "A", r);
  cvc::ariadne::avatar_energy before;
  ASSERT_TRUE(client.energy("A", before));
  for (int i = 0; i < 120; ++i) { // 1 s of the box walking
    client.advance(dt);
    panel.update(client, app, "room", "A", dt);
  }
  panel.publish(app, "ui.docs.conf");
  cvc::ariadne::avatar_energy after;
  ASSERT_TRUE(client.energy("A", after));
  EXPECT_EQ(after.reserve, before.reserve) << "the box spends nothing";
  EXPECT_EQ(after.ledger.work + after.ledger.carried, 0.0);
  EXPECT_TRUE(panel.robot_figures());
  EXPECT_FALSE(panel.robot_here());
  EXPECT_EQ(panel.power_history().back(), 337.0) << "the robot's draw, not the box's 0";
  EXPECT_EQ(get("robot.source"), "the relay runs the robot");
  EXPECT_EQ(get("robot.power"), "337 W");
  EXPECT_EQ(get("energy.power"), "337 W");
  EXPECT_EQ(get("energy.state"), "spending") << "the robot's draw, more than the box's refill";
  EXPECT_EQ(get("robot.peak"), "582 W");
  EXPECT_EQ(get("robot.drawn"), "2.2 kJ (222 W)");
  EXPECT_EQ(get("robot.charged"), "2.2 kJ from its battery");
  EXPECT_EQ(get("robot.mass"), "35.0 kg (its model's)");
  EXPECT_EQ(get("robot.cost"), "0.54 over 12 m");
  EXPECT_EQ(get("robot.battery"), "1.9 h on a G1's 421 Wh at this mean");
  EXPECT_EQ(get("robot.ran"), "5 m for 2.1 kJ, 420 J/m");
  EXPECT_EQ(after.ledger.ran, 0.0) << "the box books no run either";
}

// The panel's look follows the room tree without re-reading the catalog every frame: it reads the
// catalog once, then again only when its revision moves, so frames that change nothing read none of
// it, while the catalog's arrival, a new choice and a rewritten catalog each reach the published
// look on the next update -- the same labels a fresh read of the tree resolves.
TEST(RoomAvatar, ThePanelRereadsTheCatalogOnlyWhenItChanges) {
  cvc::app app;
  conf::write_avatar_choice(app, "room", "A", {"teal", "cap"});
  cvc::ariadne::holon client(cvc::ariadne::holon_role::client);
  client.add_participant("A", /*local=*/true);
  conf::avatar_panel panel;
  const auto shown = [&] {
    panel.publish(app, "ui.docs.conf");
    const auto get = [&](const std::string &k) {
      cvc::state *n = app.root().findDescendant("ui.docs.conf.self.avatar.look." + k);
      return n ? n->value() : std::string("<missing>");
    };
    return get("color") + " / " + get("accessory");
  };
  const auto fresh = [&] { // what update() resolved every frame before it kept the catalog
    const conf::avatar_catalog cat = conf::read_avatar_catalog(app, "room");
    const conf::avatar_look look =
        conf::resolve_avatar_look(cat, conf::read_avatar_choice(app, "room", "A"), "A");
    const conf::avatar_color_option *c = cat.find_color(look.color_id);
    const conf::avatar_accessory_option *a = cat.find_accessory(look.accessory_id);
    return (c ? c->label : std::string()) + " / " + (a ? a->label : std::string());
  };
  const auto frames = [&](int n) {
    for (int i = 0; i < n; ++i)
      panel.update(client, app, "room", "A", 1.0 / 60.0);
  };

  frames(5); // joined before the relay's catalog arrived: no labels yet
  EXPECT_EQ(shown(), " / ");
  EXPECT_EQ(panel.catalog_reads(), 1u) << "five frames of nothing, one read";

  conf::seed_avatar_catalog(app, "room"); // the catalog arrives
  frames(1);
  EXPECT_EQ(shown(), "Teal / Cap");
  EXPECT_EQ(shown(), fresh());
  frames(60);
  EXPECT_EQ(panel.catalog_reads(), 2u) << "a second of unchanged frames reads no catalog";

  conf::write_avatar_choice(app, "room", "A", {"gold", "halo"}); // our pick
  frames(1);
  EXPECT_EQ(shown(), "Gold / Halo");
  EXPECT_EQ(shown(), fresh());
  EXPECT_EQ(panel.catalog_reads(), 2u) << "a choice needs no catalog read";

  // The relay rewrites the catalog: gold relabelled, the halo withdrawn (so the first accessory).
  conf::avatar_catalog cat = conf::default_avatar_catalog();
  for (conf::avatar_color_option &c : cat.colors)
    if (c.id == "gold")
      c.label = "Sunflower";
  cat.accessories.erase(
      std::remove_if(cat.accessories.begin(), cat.accessories.end(),
                     [](const conf::avatar_accessory_option &a) { return a.id == "halo"; }),
      cat.accessories.end());
  conf::write_avatar_catalog(app, "room", cat);
  frames(1);
  EXPECT_EQ(shown(), "Sunflower / None");
  EXPECT_EQ(shown(), fresh());
  frames(60);
  EXPECT_EQ(panel.catalog_reads(), 3u);

  // Another room is another catalog (none written there yet).
  panel.update(client, app, "elsewhere", "A", 1.0 / 60.0);
  EXPECT_EQ(shown(), " / ");
  EXPECT_EQ(panel.catalog_reads(), 4u);
}

// A document that left with (room-leave) and joins again gets back what it had published, here its
// avatar choice, though the relay removed its participant node meanwhile.
TEST(RoomAvatar, ARejoinAfterALeaveBringsTheChoiceBack) {
  cvc::app app;
  conf::register_room_intrinsics(app);
  cvc::ariadne::Runtime rt(app, "");
  const auto get = [&](const std::string &path) {
    cvc::state *n = app.root().findDescendant(path);
    return n ? n->value() : std::string("<missing>");
  };
  conf::seed_avatar_catalog(app, "room");
  ASSERT_EQ(run_to_end(rt, "(begin (set j (room-join \"ep\" \"room\"))"
                           "  (state-set \"tok\" (get-attr j \"token\"))"
                           "  (state-set \"pid\" (get-attr j \"pid\"))"
                           "  (room-set-avatar (state-get \"tok\") \"teal\" \"cap\"))"),
            "");
  const std::string pid = get("pid");
  ASSERT_NE(pid, "<missing>");
  const std::string choice = conf::room_participant_path("room", pid) + ".avatar.color";
  ASSERT_EQ(get(choice), "teal");

  ASSERT_EQ(run_to_end(rt, "(room-leave (state-get \"tok\"))"), "");
  ASSERT_TRUE(conf::room_remove(app, "room", pid)); // the relay, after its grace
  ASSERT_EQ(get(choice), "<missing>");

  ASSERT_EQ(run_to_end(rt, "(state-set \"tok\" (get-attr (room-join \"ep\" \"room\") \"token\"))"),
            "");
  EXPECT_EQ(get(choice), "teal");
  EXPECT_EQ(get(conf::room_participant_path("room", pid) + ".presence.joined"), "1");
}

// The avatar verbs a document calls every tick (conference_roster.ari's on_tick:
// room-avatar-options twice and room-avatar) read the room's catalog again only when its revision
// moves. The revision is the catalog's change signal (write_avatar_catalog bumps it last; nothing
// else writes the catalog), so a label changed behind its back stays unseen until the revision
// moves: that is how this test sees that an unchanged catalog is not re-read. A catalog that does
// move, and a new choice, reach the verbs on the next call, as a fresh read of the tree gives them.
TEST(RoomAvatar, TheAvatarVerbsRereadTheCatalogOnlyWhenItsRevisionMoves) {
  cvc::app app;
  conf::register_room_intrinsics(app);
  cvc::ariadne::Runtime rt(app, "");
  const auto get = [&](const std::string &path) {
    cvc::state *n = app.root().findDescendant(path);
    return n ? n->value() : std::string("<missing>");
  };
  // What the roster's tick reads: both option lists and our resolved look.
  const std::string observe =
      "(begin"
      "  (state-set \"out.colors\""
      "    (string.join (room-avatar-options \"room\" \"color\") \",\"))"
      "  (state-set \"out.wear\""
      "    (string.join (room-avatar-options \"room\" \"accessory\") \",\"))"
      "  (set look (room-avatar (state-get \"tok\")))"
      "  (state-set \"out.look\" (string.join"
      "    (list (get-attr look \"color\") (get-attr look \"accessory\"))"
      "    \" / \")))";
  const auto pick = [&](const std::string &color, const std::string &accessory) {
    EXPECT_EQ(run_to_end(rt, "(state-set \"out.pick\" (get-attr (room-set-avatar (state-get "
                             "\"tok\") \"" +
                                 color + "\" \"" + accessory + "\") \"ok\"))"),
              "");
    return get("out.pick");
  };

  conf::seed_avatar_catalog(app, "room");
  ASSERT_EQ(run_to_end(rt, "(state-set \"tok\" (get-attr (room-join \"ep\" \"room\") \"token\"))"),
            "");
  ASSERT_NE(get("tok"), "");
  EXPECT_EQ(pick("teal", "cap"), "true");
  ASSERT_EQ(run_to_end(rt, observe), "");
  EXPECT_EQ(get("out.colors"), fresh_labels(app, "room", "color"));
  EXPECT_EQ(get("out.wear"), fresh_labels(app, "room", "accessory"));
  EXPECT_EQ(get("out.look"), "Teal / Cap");

  EXPECT_EQ(pick("gold", "halo"), "true"); // a new choice: no catalog change needed to see it
  ASSERT_EQ(run_to_end(rt, observe), "");
  EXPECT_EQ(get("out.look"), "Gold / Halo");

  // Behind the revision's back: the verbs keep the catalog they read.
  app.root()(conf::room_avatars_path("room") + ".colors.teal.label").value("Turquoise");
  ASSERT_EQ(run_to_end(rt, observe), "");
  EXPECT_NE(get("out.colors"), fresh_labels(app, "room", "color"));
  EXPECT_NE(get("out.colors").find("Teal"), std::string::npos) << "not re-read";

  // The relay rewrites the catalog: gold relabelled, the halo withdrawn (so the first accessory).
  conf::avatar_catalog cat = conf::default_avatar_catalog();
  for (conf::avatar_color_option &c : cat.colors)
    if (c.id == "gold")
      c.label = "Sunflower";
  cat.accessories.erase(
      std::remove_if(cat.accessories.begin(), cat.accessories.end(),
                     [](const conf::avatar_accessory_option &a) { return a.id == "halo"; }),
      cat.accessories.end());
  conf::write_avatar_catalog(app, "room", cat);
  ASSERT_EQ(run_to_end(rt, observe), "");
  EXPECT_EQ(get("out.colors"), fresh_labels(app, "room", "color"));
  EXPECT_EQ(get("out.wear"), fresh_labels(app, "room", "accessory"));
  EXPECT_EQ(get("out.wear").find("Halo"), std::string::npos);
  EXPECT_EQ(get("out.look"), "Sunflower / None");
  EXPECT_EQ(pick("gold", "halo"), "false") << "room-set-avatar checks the catalog it re-read";

  // Another room is another catalog (none written there yet).
  ASSERT_EQ(run_to_end(rt, "(state-set \"out.elsewhere\""
                           "  (string.join (room-avatar-options \"elsewhere\" \"color\") \",\"))"),
            "");
  EXPECT_EQ(get("out.elsewhere"), "");
}

// The Avatar window's Body picker (conference_roster.ari's on_tick): room-archetypes lists what the
// world offers, room-archetype says what we are (the first until we pick, then what we asked for,
// then what the relay ruled), and room-set-archetype asks, under our own avatar choice beside the
// look. A refusal says why and leaves us what the relay last gave us.
TEST(RoomAvatar, TheBodyVerbsPickAnArchetype) {
  cvc::app app;
  conf::register_room_intrinsics(app);
  cvc::ariadne::Runtime rt(app, "");
  const auto get = [&](const std::string &path) {
    cvc::state *n = app.root().findDescendant(path);
    return n ? n->value() : std::string("<missing>");
  };
  cvc::ariadne::avatar_archetype person, rover;
  person.id = "person";
  rover.id = "rover";
  rover.vehicle = "kart";
  conf::write_avatar_archetypes(app, "room", {person, rover}, 0);
  ASSERT_EQ(run_to_end(rt, "(begin (set j (room-join \"ep\" \"room\"))"
                           "  (state-set \"tok\" (get-attr j \"token\"))"
                           "  (state-set \"pid\" (get-attr j \"pid\")))"),
            "");
  const std::string pid = get("pid");
  const std::string observe =
      "(begin"
      "  (state-set \"out.kinds\" (string.join (room-archetypes \"room\") \",\"))"
      "  (set b (room-archetype (state-get \"tok\")))"
      "  (state-set \"out.body\" (string.join (list (get-attr b \"archetype\")"
      "    (get-attr b \"vehicle\") (if (get-attr b \"ok\") \"ok\" \"no\") (get-attr b \"why\"))"
      "    \"/\")))";
  ASSERT_EQ(run_to_end(rt, observe), "");
  EXPECT_EQ(get("out.kinds"), "person,rover");
  EXPECT_EQ(get("out.body"), "person//ok/") << "the first until we pick";

  ASSERT_EQ(run_to_end(rt, "(state-set \"out.set\" (get-attr (room-set-archetype (state-get "
                           "\"tok\") \"rover\") \"ok\"))"),
            "");
  EXPECT_EQ(get("out.set"), "true");
  EXPECT_EQ(cvc::ariadne::read_requested_archetype(app, "room", pid), "rover")
      << "under our own avatar choice";
  ASSERT_EQ(run_to_end(rt, observe), "");
  EXPECT_EQ(get("out.body"), "rover/kart/ok/") << "what we asked for, until the relay rules";

  // The relay refuses it: why, and what we had.
  app.root()(conf::room_participant_path("room", pid) + ".archetype_status")
      .value(std::string("rover:refused: no room to spawn it"));
  ASSERT_EQ(run_to_end(rt, observe), "");
  EXPECT_EQ(get("out.body"), "rover/kart/no/no room to spawn it");
  app.root()(conf::room_participant_path("room", pid) + ".archetype_status")
      .value(std::string("rover:ok"));
  ASSERT_EQ(run_to_end(rt, observe), "");
  EXPECT_EQ(get("out.body"), "rover/kart/ok/");
  run_to_end(rt, "(room-set-archetype (state-get \"tok\") \"not a name\")");
  EXPECT_EQ(cvc::ariadne::read_requested_archetype(app, "room", pid), "rover")
      << "an id must be a name: nothing asked";
}

// The shipped conference library's steps (components/conference.ari), as an app built on it calls
// them: conference-join joins the room once as conf.self, and conference-avatar-step fills the
// Avatar window's pickers from the relay's catalog and archetypes, then sends a changed pick.
TEST(RoomAvatar, TheConferenceLibrarysStepsJoinAndKeepTheAvatarPickers) {
  if (!cvc::ariadne::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  namespace fs = std::filesystem;
  const fs::path ariadne_dir = fs::path(__FILE__).parent_path().parent_path() / "ariadne";
  if (!fs::is_regular_file(ariadne_dir / "components" / "conference.ari"))
    GTEST_SKIP() << "the component sources are not here";
  cvc::app app;
  conf::register_room_intrinsics(app);
  conf::seed_avatar_catalog(app, "room");
  cvc::ariadne::avatar_archetype person, rover;
  person.id = "person";
  rover.id = "rover";
  rover.vehicle = "kart";
  conf::write_avatar_archetypes(app, "room", {person, rover}, 0);
  cvc_test::TempFiles files;
  const fs::path doc = files.add("room_avatar_conference_steps.ari");
  {
    std::ofstream o(doc, std::ios::binary);
    o << "meta: { min_libcvc: \"0.0.0\" }\n"
         "import: cvc://components/conference.ari\n"
         "windows:\n  - include: conference_avatar\n";
  }
  cvc::ariadne::AppRuntime art(app, "doc");
  art.add_component_path(ariadne_dir.string());
  const auto get = [&](const std::string &path) {
    cvc::state *n = app.root().findDescendant(path);
    return n ? n->value() : std::string("<missing>");
  };
  app.root()("doc.conf.room").value(std::string("room"));
  app.root()("doc.conf.self").value(std::string("ann"));
  for (const std::string &w : art.load(doc.string()))
    EXPECT_EQ(w.find("unknown unit"), std::string::npos) << w;
  const auto step = [&] {
    return run_to_end(art.runtime(), "(begin (conference-join) (conference-avatar-step))");
  };
  ASSERT_EQ(step(), "");
  EXPECT_EQ(get("doc.joined"), "1");
  EXPECT_NE(get("doc.room.token"), "") << "joined the room";
  ASSERT_EQ(step(), "");
  EXPECT_EQ(get("doc.avatar.archetypes"), "person\nrover");
  EXPECT_EQ(get("doc.avatar.archetype"), "person") << "the first, until we pick";
  EXPECT_NE(get("doc.avatar.colors"), "");
  EXPECT_NE(get("doc.avatar.color"), "") << "the look we have, shown";

  // A pick in the Body combo is sent once.
  std::string pid;
  for (const conf::room_participant &p : conf::room_roster(app, "room"))
    pid = p.pid;
  ASSERT_NE(pid, "");
  app.root()("doc.avatar.archetype").value(std::string("rover"));
  ASSERT_EQ(step(), "");
  EXPECT_EQ(cvc::ariadne::read_requested_archetype(app, "room", pid), "rover");
  EXPECT_EQ(get("doc.avatar.sent.archetype"), "rover");
  // The relay refuses it: the window's note says why.
  app.root()(conf::room_participant_path("room", pid) + ".archetype_status")
      .value(std::string("rover:refused: no world to spawn it in"));
  ASSERT_EQ(step(), "");
  EXPECT_EQ(get("doc.avatar.archetype_note"), "Not that body: no world to spawn it in");
  std::error_code ec;
  fs::remove(doc, ec);
}

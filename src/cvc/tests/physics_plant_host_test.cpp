/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics::plant_host (plant_host.h): the plant a sim_world drives on, chosen by name, in
// code and in the state tree; and cvc::physics::scrub_plant (scrub_plant.h), the checkpoint
// scrubber's hook onto it, which walls a deployed world's buildings in.

#include <cmath>
#include <cstdint>
#include <cvc/core/app.h>
#include <cvc/core/exception.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/height_field.h>
#include <cvc/nav/coef_mlp.h>
#include <cvc/nav/nav_scrub.h>
#include <cvc/nav/policy_library.h>
#include <cvc/nav/sim_world.h>
#include <cvc/nav/sim_world_trace.h>
#include <cvc/nav/world_grid.h>
#include <cvc/physics/backend.h>
#include <cvc/physics/plant_host.h>
#include <cvc/physics/scrub_plant.h>
#include <cvc/physics/world.h>
#include <cvc/state/state.h>
#include <cvc/world/world_geometry.h>
#include <filesystem>
#include <gtest/gtest.h>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace cvc::physics;
using cvc::nav::plant_kind;
using cvc::nav::sim_world;

namespace {

#define REQUIRE_JOLT()                                                                             \
  if (!plant_host::available())                                                                    \
  GTEST_SKIP() << "this libcvc was built without Jolt"

constexpr double kS = 0.05; // the trained metric: 1 normalized unit = 20 m

// Three agents on an open 200 m square, in nav's trained metric, heading east.
sim_world open_sim() {
  constexpr int R = 101, C = 101;
  static const std::vector<std::uint8_t> occ(static_cast<std::size_t>(R) * C, 0);
  sim_world::config c;
  c.rows = R;
  c.cols = C;
  c.min_x = c.min_y = -100.0;
  c.max_x = c.max_y = 100.0;
  c.scale = kS;
  c.veh.rr = 0.15f;
  c.veh.d_hat = 0.35f;
  c.veh.dt = 0.06f;
  c.veh.nsub = 6;
  c.freeze_sense = true;
  c.reach_tol = static_cast<float>(4.0 * kS);
  const float o[6] = {static_cast<float>(-60 * kS), static_cast<float>(-30 * kS),
                      static_cast<float>(-60 * kS), 0.0f,
                      static_cast<float>(-60 * kS), static_cast<float>(30 * kS)};
  const float g[6] = {static_cast<float>(60 * kS), static_cast<float>(-30 * kS),
                      static_cast<float>(60 * kS), 0.0f,
                      static_cast<float>(60 * kS), static_cast<float>(30 * kS)};
  const float col[9] = {1, 1, 1, 1, 1, 1, 1, 1, 1};
  return sim_world(c, occ.data(), occ.data(), cvc::nav::coef_mlp::default_biased(), o, g, col, 3);
}

float east_of(const sim_world &sim, int i) {
  std::vector<float> p(2 * sim.size());
  sim.snapshot(p.data(), nullptr, nullptr, nullptr, nullptr);
  return p[2 * i];
}

std::string read(cvc::app &app, const std::string &key) {
  try {
    return cvc::state::instance(app)(key).value();
  } catch (const std::exception &) {
    return std::string();
  }
}

} // namespace

// "humvee" puts every agent on a Jolt Humvee, which drives; "kinematic" takes them off again,
// and the sim keeps stepping on nav's bicycle.
TEST(PlantHost, PutsTheAgentsOnVehiclesAndBack) {
  REQUIRE_JOLT();
  sim_world sim = open_sim();
  plant_host host;
  EXPECT_EQ(host.driving(), "kinematic");
  EXPECT_EQ(host.use(sim, "humvee"), "humvee");
  EXPECT_EQ(sim.plant_type(), plant_kind::jolt);
  ASSERT_NE(host.plant(), nullptr);
  ASSERT_NE(host.physics(), nullptr);
  EXPECT_EQ(host.plant()->size(), 3);
  const float x0 = east_of(sim, 1);
  for (int t = 0; t < 100; ++t)
    sim.step();
  std::printf("  on Humvees: agent 1 drove %.1f m east in 6 s\n", east_of(sim, 1) - x0);
  EXPECT_GT(east_of(sim, 1) - x0, 5.0f) << "the Humvee drove toward its goal";
  EXPECT_EQ(host.use(sim, "kinematic"), "kinematic");
  EXPECT_EQ(sim.plant_type(), plant_kind::kinematic);
  EXPECT_EQ(host.plant(), nullptr);
  EXPECT_EQ(host.physics(), nullptr);
  const float x1 = east_of(sim, 1);
  for (int t = 0; t < 20; ++t)
    sim.step();
  EXPECT_NE(east_of(sim, 1), x1) << "back on the bicycle, still driving";
}

// A list of presets is cycled over the agents.
TEST(PlantHost, CyclesAListOfPresets) {
  REQUIRE_JOLT();
  sim_world sim = open_sim();
  plant_host host;
  EXPECT_EQ(host.use(sim, "humvee, roboracer"), "humvee, roboracer");
  ASSERT_NE(host.plant(), nullptr);
  EXPECT_EQ(host.plant()->desc(0).mass, vehicle_desc::humvee().mass);
  EXPECT_EQ(host.plant()->desc(1).mass, vehicle_desc::roboracer().mass);
  EXPECT_EQ(host.plant()->desc(2).mass, vehicle_desc::humvee().mass);
  for (int t = 0; t < 10; ++t)
    sim.step();
}

// An unknown name throws and changes nothing.
TEST(PlantHost, RefusesAnUnknownVehicleAndKeepsThePlant) {
  REQUIRE_JOLT();
  sim_world sim = open_sim();
  plant_host host;
  host.use(sim, "humvee");
  const nav_plant *before = host.plant();
  EXPECT_THROW(host.use(sim, "tank"), cvc::physics_error);
  EXPECT_THROW(host.use(sim, "humvee,tank"), cvc::physics_error);
  EXPECT_EQ(host.plant(), before);
  EXPECT_EQ(host.driving(), "humvee");
  EXPECT_EQ(sim.plant_type(), plant_kind::jolt);
  EXPECT_THROW(plant_host::preset("tank"), cvc::physics_error);
  EXPECT_THROW(plant_host::check("humvee, tank"), cvc::physics_error);
  EXPECT_NO_THROW(plant_host::check("humvee, roboracer"));
  EXPECT_NO_THROW(plant_host::check("kinematic"));
}

// <prefix>.nav_plant.vehicle switches the plant live; the host's telemetry and the plant's own
// keys follow.
TEST(PlantHost, SwitchesInTheStateTree) {
  REQUIRE_JOLT();
  cvc::app app;
  sim_world sim = open_sim();
  plant_host host;
  host.pull(app, "demo", sim);
  EXPECT_EQ(read(app, "demo.nav_plant.vehicle"), "kinematic") << "seeded with the current one";
  EXPECT_EQ(read(app, "demo.nav_plant.available"), "1");
  cvc::state::instance(app)("demo.nav_plant.vehicle").value(std::string("roboracer"));
  host.pull(app, "demo", sim);
  EXPECT_EQ(sim.plant_type(), plant_kind::jolt);
  EXPECT_EQ(read(app, "demo.nav_plant.driving"), "roboracer");
  EXPECT_FALSE(read(app, "demo.nav_plant.latency").empty()) << "the plant's own keys";
  cvc::state::instance(app)("demo.nav_plant.vehicle").value(std::string("tank"));
  host.pull(app, "demo", sim);
  EXPECT_EQ(host.driving(), "roboracer") << "an unknown name is ignored";
  cvc::state::instance(app)("demo.nav_plant.vehicle").value(std::string("kinematic"));
  host.pull(app, "demo", sim);
  EXPECT_EQ(sim.plant_type(), plant_kind::kinematic);
  EXPECT_EQ(read(app, "demo.nav_plant.driving"), "kinematic");
}

// What a demo's convoy costs on the plant, and that worker threads change only that: 32 Humvees
// step to the same state_hash with Jolt's job system on 0 and 3 worker threads.
TEST(PlantHost, WorkerThreadsCostLessAndChangeNothing) {
  REQUIRE_JOLT();
  constexpr int n = 32;
  std::vector<float> o(2 * n), g(2 * n), col(3 * n, 1.0f);
  for (int i = 0; i < n; ++i) {
    o[2 * i] = static_cast<float>(-80.0 * kS);
    o[2 * i + 1] = static_cast<float>((-80.0 + 5.0 * i) * kS);
    g[2 * i] = static_cast<float>(80.0 * kS);
    g[2 * i + 1] = o[2 * i + 1];
  }
  const sim_world base = open_sim();
  const auto run = [&](int threads, double &us) {
    constexpr int R = 101, C = 101;
    static const std::vector<std::uint8_t> occ(static_cast<std::size_t>(R) * C, 0);
    sim_world::config c = base.current_config();
    sim_world sim(c, occ.data(), occ.data(), cvc::nav::coef_mlp::default_biased(), o.data(),
                  g.data(), col.data(), n);
    plant_host_options po;
    po.world.threads = threads;
    plant_host host(po);
    host.use(sim, "humvee");
    for (int t = 0; t < 100; ++t)
      sim.step();
    us = host.plant()->advance_us();
    return host.physics()->state_hash();
  };
  double us0 = 0.0, us3 = 0.0;
  const std::uint64_t h0 = run(0, us0), h3 = run(3, us3);
  std::printf("  %d Humvees: %.0f us a tick single-threaded, %.0f us on 3 workers (real time "
              "allows 60000 us)\n",
              n, us0, us3);
  EXPECT_EQ(h0, h3) << "the job system's threads changed the result";
}

TEST(ScrubPlant, WallsTheBuildingsInAndTheHumveeStaysOutOfThem) {
  cvc::nav::scrub_scenario s = cvc::nav::default_scenario(2, 0, 300);
  cvc::nav::policy_library lib;
  sim_world w = cvc::nav::world_from_trace(s.world, lib);
  // the blocks' walls: the square's four sides and its nine buildings, one box each
  EXPECT_EQ(scrub_wall_boxes(w.truth(), w.rows(), w.cols()), 13);
  EXPECT_EQ(scrub_default_plant(), plant_host::available() ? "humvee" : "kinematic");
  EXPECT_THROW(scrub_plant({}, 0.0), std::invalid_argument);
  const cvc::nav::scrub_plant_fn hook = scrub_plant();
  EXPECT_THROW(hook(w, "no such vehicle"), cvc::physics_error);
  REQUIRE_JOLT();
  {
    const cvc::nav::scrub_plant_attached on = hook(w, "humvee");
    EXPECT_EQ(on.driving, "humvee");
    const auto host = std::static_pointer_cast<plant_host>(on.owner);
    ASSERT_NE(host->physics(), nullptr);
    sim_world bare_sim = cvc::nav::world_from_trace(s.world, lib);
    plant_host bare;
    bare.use(bare_sim, "humvee");
    EXPECT_EQ(host->physics()->body_count(), bare.physics()->body_count() + 13);
    w.set_plant(nullptr);
    bare_sim.set_plant(nullptr);
  }
  // deployed on the Humvee: no tick ends with a centre inside a building, and the log says so
  const std::string blob =
      (std::filesystem::path(::testing::TempDir()) / "scrub_plant_default.cvcnav").string();
  cvc::nav::coef_mlp::default_biased().save(blob);
  s.plant = "humvee";
  const cvc::nav::run_log l = cvc::nav::deploy_checkpoint(s, blob, "default", lib, "{}", hook);
  EXPECT_EQ(l.header().plant, "humvee");
  EXPECT_EQ(l.ticks(), 300);
  EXPECT_EQ(cvc::nav::metrics_of(l).pen_steps, 0.0);
  EXPECT_GT(cvc::nav::metrics_of(l).path_m, 1.0);
}

TEST(ScrubPlant, OnAWorldsGeometryTheHumveeDrivesItsGroundAndMissesItsBuildings) {
  // a flat 120 m square of terrain 5 m up (a vehicle started at ground_z 0 would be under it) with
  // a 20 m building, 10 m tall, in its middle, in metres
  const auto make_town = [] {
    auto town = std::make_shared<cvc::world::world_geometry>();
    town->add({"terrain", std::make_shared<cvc::height_field>(61, 61, -60.0, -60.0, 2.0, 2.0,
                                                              std::vector<float>(61 * 61, 5.0f))});
    auto block = std::make_shared<cvc::geometry>();
    for (int k = 0; k < 8; ++k)
      block->points().push_back(
          {{(k & 1) ? 10.0 : -10.0, (k & 2) ? 10.0 : -10.0, (k & 4) ? 15.0 : 5.0}});
    const int idx[36] = {0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4,
                         2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5};
    for (int t = 0; t < 12; ++t)
      block->tris().push_back(
          {{static_cast<cvc::index_t>(idx[3 * t]), static_cast<cvc::index_t>(idx[3 * t + 1]),
            static_cast<cvc::index_t>(idx[3 * t + 2])}});
    town->add({"block", block, town->surfaces().by_name("building_concrete")});
    return town;
  };
  std::shared_ptr<const cvc::world::world_geometry> town = make_town();
  const cvc::nav::world_grid g = cvc::nav::make_grid(*town, 2.0);
  cvc::nav::scrub_scenario s = cvc::nav::grid_scenario(g, 2, 3, 300, "town");
  EXPECT_THROW(scrub_plant(std::shared_ptr<const cvc::world::world_geometry>{}),
               std::invalid_argument);
  cvc::nav::policy_library lib;
  {
    const std::weak_ptr<const cvc::world::world_geometry> held = town;
    cvc::nav::scrub_plant_fn hook = scrub_plant(town);
    town.reset();
    EXPECT_FALSE(held.expired()); // the hook keeps the geometry
    sim_world w = cvc::nav::world_from_trace(s.world, lib);
    EXPECT_THROW(hook(w, "no such vehicle"), cvc::physics_error);
    cvc::nav::scrub_plant_attached on = hook(w, "kinematic");
    hook = nullptr;
    EXPECT_FALSE(held.expired()); // and so does a run
    w.set_plant(nullptr);
    on.owner.reset();
    EXPECT_TRUE(held.expired());
  }
  REQUIRE_JOLT();
  // deployed on the Humvee on the town's own colliders: no tick ends with a centre in the building
  const std::string blob =
      (std::filesystem::path(::testing::TempDir()) / "scrub_plant_town.cvcnav").string();
  cvc::nav::coef_mlp::default_biased().save(blob);
  s.plant = "humvee";
  const cvc::nav::run_log l =
      cvc::nav::deploy_checkpoint(s, blob, "default", lib, "{}", scrub_plant(make_town()));
  EXPECT_EQ(l.header().plant, "humvee");
  EXPECT_EQ(l.ticks(), 300);
  EXPECT_EQ(cvc::nav::metrics_of(l).pen_steps, 0.0);
  EXPECT_GT(cvc::nav::metrics_of(l).path_m, 1.0);
}

namespace {

// A world as plant_host builds its own on a flat ground (plant_host_options' defaults): the
// ground's material and box, static, its top at z 0. `ground` gets its body.
std::unique_ptr<world> flat_world(body_id &ground) {
  auto w = std::make_unique<world>(world_config{});
  const plant_host_options d;
  const material_id m = w->add_material({"ground", static_cast<float>(d.ground_mu), 0.0f,
                                         static_cast<float>(d.ground_rolling_resistance)});
  body_desc g;
  g.shape = box{{d.ground_half_size, d.ground_half_size, 0.5}};
  g.motion = motion_type::static_;
  g.position = {0.0, 0.0, d.ground_z - 0.5};
  g.material = m;
  ground = w->add_body(g);
  return w;
}

// The owner's tick of a borrowed world: the plant's substeps, each wrapped in the host's hooks.
plant_host::world_step owner_step(plant_host &host, world &w) {
  return [&host, &w] {
    const int k = host.active() ? host.active()->reference_substeps() : 0;
    for (int s = 0; s < k; ++s) {
      host.before_world_step();
      w.step();
      host.after_world_step();
    }
  };
}

} // namespace

// In a world the host borrows, which its owner steps a tick at a time (the step function), each
// plant drives as in a world of the host's own: the same poses every tick, bit for bit, and the
// same world in the end.
TEST(PlantHost, InABorrowedWorldTheVehiclesDriveAsInItsOwn) {
  REQUIRE_JOLT();
  for (const char *vehicle : {"dynamic4w", "dynamic", "humvee"}) {
    SCOPED_TRACE(vehicle);
    sim_world a = open_sim(), b = open_sim();
    plant_host own;
    body_id ground;
    std::unique_ptr<world> w = flat_world(ground);
    plant_host lent;
    lent.borrow_world(w.get(), {ground}, owner_step(lent, *w));
    EXPECT_EQ(own.use(a, vehicle), vehicle);
    EXPECT_EQ(lent.use(b, vehicle), vehicle);
    EXPECT_EQ(lent.physics(), w.get()) << "the vehicles are in the borrowed world";
    EXPECT_EQ(lent.borrowed(), w.get());
    for (int t = 0; t < 80; ++t) {
      a.step();
      b.step();
      std::vector<float> pa(2 * a.size()), pb(2 * b.size()), ha(a.size()), hb(b.size());
      a.snapshot(pa.data(), ha.data(), nullptr, nullptr, nullptr);
      b.snapshot(pb.data(), hb.data(), nullptr, nullptr, nullptr);
      ASSERT_EQ(pa, pb) << "tick " << t;
      ASSERT_EQ(ha, hb) << "tick " << t;
    }
    EXPECT_EQ(lent.steps_last_tick(), lent.active()->reference_substeps());
    EXPECT_GT(east_of(b, 1), east_of(open_sim(), 1) + 5.0f * static_cast<float>(kS))
        << "it drove toward its goal";
    EXPECT_EQ(own.physics()->state_hash(), w->state_hash()) << "the same world in the end";
  }
}

// A switch takes the vehicles out of a borrowed world before the next ones go in, and so does the
// host's end: what the world held besides is left as it was.
TEST(PlantHost, ABorrowedWorldIsLeftAsItWas) {
  REQUIRE_JOLT();
  body_id ground;
  std::unique_ptr<world> w = flat_world(ground);
  const std::size_t bodies = w->body_count(), vehicles = w->vehicle_count();
  {
    sim_world sim = open_sim();
    plant_host host;
    host.borrow_world(w.get(), {ground}, owner_step(host, *w));
    host.use(sim, "humvee");
    EXPECT_EQ(w->vehicle_count(), vehicles + 3);
    for (int t = 0; t < 5; ++t)
      sim.step();
    host.use(sim, "dynamic4w"); // the Humvees out, the chassis boxes in
    EXPECT_EQ(w->vehicle_count(), vehicles);
    EXPECT_EQ(w->body_count(), bodies + 3);
    for (int t = 0; t < 5; ++t)
      sim.step();
    host.use(sim, "kinematic");
    EXPECT_EQ(w->body_count(), bodies);
    EXPECT_EQ(host.physics(), nullptr);
    host.use(sim, "humvee");
    EXPECT_EQ(w->vehicle_count(), vehicles + 3);
  } // the host goes, its vehicles with it
  EXPECT_EQ(w->vehicle_count(), vehicles);
  EXPECT_EQ(w->body_count(), bodies);
  // Without the owner's step function the host only lends its hooks: the owner steps when it
  // steps, and before_world_step() refuses a world the vehicles are not in.
  sim_world sim = open_sim();
  plant_host host;
  EXPECT_THROW(host.before_world_step(), cvc::physics_error);
  host.borrow_world(w.get(), {ground});
  host.use(sim, "dynamic4w");
  for (int t = 0; t < 20; ++t) {
    sim.step();
    for (int s = 0; s < host.active()->reference_substeps(); ++s) {
      host.before_world_step();
      w->step();
      host.after_world_step();
    }
  }
  EXPECT_GT(east_of(sim, 1), east_of(open_sim(), 1)) << "it drove, a tick behind its world";
}

// The owner made its world afresh (a scene world's restart: its bodies gone): world_gone() drops
// the plant without touching the world, and use() puts the vehicles in again.
TEST(PlantHost, ABorrowedWorldMadeAfreshTakesTheVehiclesAgain) {
  REQUIRE_JOLT();
  body_id ground;
  std::unique_ptr<world> w = flat_world(ground);
  sim_world sim = open_sim();
  plant_host host;
  host.borrow_world(w.get(), {ground}, owner_step(host, *w));
  host.use(sim, "dynamic4w");
  for (int t = 0; t < 5; ++t)
    sim.step();
  std::unique_ptr<world> fresh = flat_world(ground);
  *w = std::move(*fresh); // the same world object, made afresh
  host.world_gone(sim);
  EXPECT_EQ(sim.plant_type(), plant_kind::kinematic);
  EXPECT_EQ(host.physics(), nullptr);
  const std::size_t bodies = w->body_count();
  host.borrow_world(w.get(), {ground}, owner_step(host, *w)); // its ground's id, anew
  EXPECT_EQ(host.use(sim, "dynamic4w"), "dynamic4w");
  EXPECT_EQ(w->body_count(), bodies + 3);
  const float x0 = east_of(sim, 1);
  for (int t = 0; t < 40; ++t)
    sim.step();
  EXPECT_GT(east_of(sim, 1), x0) << "it drives again";
}

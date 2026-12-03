/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics::dyn_4w_plant (dyn_4w_plant.h): nav's agents on the dynamic four-wheel vehicle
// with suspension as their live plant. Its steps are dyn4_plant's, its energy books close, it
// climbs the ground it is given, its chassis collide in a world, it wades into the world's water
// (dyn_wading.h), and plant_host puts a sim_world's agents on it by name.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cvc/core/app.h>
#include <cvc/core/exception.h>
#include <cvc/nav/coef_mlp.h>
#include <cvc/nav/sim_world.h>
#include <cvc/physics/dyn_4w_plant.h>
#include <cvc/physics/plant_host.h>
#include <cvc/volume/volume.h>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <vector>

using namespace cvc::physics;
using cvc::nav::plant_kind;
using cvc::nav::sim_world;
namespace diff = cvc::nav::diff;

namespace {

constexpr double kS = 0.05; // the trained metric: 1 normalized unit = 20 m
constexpr double kG = 9.80665;

cvc::world_units::normalized_frame trained_frame() {
  cvc::world_units::normalized_frame f;
  f.scale = kS;
  return f;
}

// Three agents on an open 200 m square, in nav's trained metric, heading east to goals 120 m on.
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

// stored now - stored at attach - the books: zero to rounding, by construction.
double identity_gap(const dyn_4w_plant &plant, int i) {
  const dyn_4w_books &b = plant.books(i);
  return b.stored - plant.stored_at_attach(i) -
         (b.drive - b.brake - b.dissipated + b.lever + b.grade + b.ground + b.limiter + b.contact +
          b.residual);
}

nav_plant_options ramp(double slope) {
  nav_plant_options o;
  o.ground_height = [slope](double x, double) { return slope * x; };
  return o;
}

std::unique_ptr<world> walled_world(double wall_x, body_id &ground) {
  auto w = std::make_unique<world>();
  body_desc g;
  g.shape = box{{500.0, 500.0, 0.5}};
  g.motion = motion_type::static_;
  g.position = {0.0, 0.0, -0.5};
  ground = w->add_body(g);
  body_desc wall;
  wall.shape = box{{0.5, 20.0, 3.0}};
  wall.motion = motion_type::static_;
  wall.position = {wall_x + 0.5, 0.0, 3.0};
  w->add_body(wall);
  return w;
}

// Still water over the ground (top at z = 0) to `depth`, over x0 < x < x1 and |y| < 50.
void add_water(cvc::app &app, world &w, double x0, double x1, double depth) {
  auto v = std::make_shared<cvc::volume>(app, cvc::dimension(2, 2, 2), cvc::Float,
                                         cvc::bounding_box(x0, -50.0, -1.0, x1, 50.0, depth));
  v->fill(1000.0);
  field water;
  water.kind = field_kind::fluid;
  water.volume = v;
  w.add_field(water);
}

double nose_ahead_of_rear_axle(const vehicle_desc &d) {
  double rear = 0.0;
  for (const axle_desc &a : d.axles)
    if (!a.steered)
      rear = std::min(rear, a.x);
  return d.half_extents.x - rear;
}

} // namespace

// The plant's ticks are dyn4_plant's substeps under the held command (raw, without the driver),
// in SI, on its ground sampler, bit for bit; it starts at rest on the ground.
TEST(Dyn4wPlant, StepsAsTheFourWheelPlantDoes) {
  dyn_4w_plant_options raw;
  raw.driver = false;
  dyn_4w_plant plant({vehicle_desc::humvee()}, raw);
  cvc::nav::plant_state start;
  start.x = 1.5f;
  start.y = -0.5f;
  start.heading = 0.3f;
  plant.attach(1, &start, trained_frame(), 0.06);
  EXPECT_EQ(plant.substeps(), 6);
  EXPECT_EQ(plant.body(0).z, 0.0);
  EXPECT_EQ(plant.body(0).phi, 0.0);
  EXPECT_EQ(plant.body(0).th, 0.0);
  const dyn_4w_plant::ground_sampler ground{&plant};
  diff::dyn4_state<double> ref = plant.body(0);
  for (int t = 0; t < 200; ++t) {
    const float steer = static_cast<float>(0.25 * std::sin(0.05 * t));
    const float accel = static_cast<float>((t < 120 ? 2.0 : -3.0) * kS);
    plant.command(0, steer, accel);
    plant.advance();
    const cvc::nav::plant_sample sm = plant.sample(0);
    for (int k = 0; k < plant.substeps(); ++k) {
      diff::dyn4_state<double> o;
      diff::dyn4_plant<double>(plant.params(0), plant.step_limits(0), ground, ref, sm.steer_cmd,
                               sm.accel_cmd, o);
      ref = o;
    }
    const diff::dyn4_state<double> &b = plant.body(0);
    for (int j = 0; j < diff::dyn4_state<double>::size; ++j)
      ASSERT_EQ(b[j], ref[j]) << "tick " << t << ", state " << j;
  }
  const cvc::nav::plant_state s = plant.state(0);
  EXPECT_NEAR(s.x, plant.body(0).x * kS, 1e-5);
  EXPECT_NEAR(s.speed, plant.body(0).vx * kS, 1e-6);
}

// A weave and a stop: the books close by construction, and the integrator's residual is a
// fraction of a percent of the flow.
TEST(Dyn4wPlant, TheBooksClose) {
  dyn_4w_plant plant({vehicle_desc::humvee()});
  cvc::nav::plant_state start;
  plant.attach(1, &start, trained_frame(), 0.06);
  for (int t = 0; t < 500; ++t) {
    const double time = 0.06 * t;
    const float steer = static_cast<float>(0.3 * std::sin(2.0 * 3.14159265 * 0.4 * time));
    const float accel =
        static_cast<float>((time < 15.0 ? 2.0 * std::cos(0.5 * time) + 1.0 : -4.0) * kS);
    plant.command(0, steer, accel);
    plant.advance();
    EXPECT_EQ(plant.energy_step(0), plant.last_tick(0).drive);
    EXPECT_GE(plant.last_tick(0).dissipated, 0.0);
  }
  const dyn_4w_books &b = plant.books(0);
  std::printf("  30 s on the four-wheel Humvee: drive %.4g J, brake %.4g, dissipated %.4g, lever "
              "%.3g, limiter %.3g, residual %.3g (%.2e of the flow)\n",
              b.drive, b.brake, b.dissipated, b.lever, b.limiter, b.residual,
              std::fabs(b.residual) / b.flow());
  EXPECT_NEAR(identity_gap(plant, 0), 0.0, 1e-9 * b.flow());
  EXPECT_GT(b.drive, 0.0);
  EXPECT_LT(std::fabs(b.residual) / b.flow(), 5e-3);
}

// Up a 5% ramp, with gravity along the slope (the plant's default) the vehicle loses g s of
// acceleration against the flat, and a little more: dyn4_plant's dampers act on the body's own
// vertical rate (skyhook), so a steady climb also pays c zdot^2 at each corner. Without the grade
// force the springs only lift it and it climbs for free.
TEST(Dyn4wPlant, ClimbsTheGround) {
  const double slope = 0.05;
  dyn_4w_plant_options flat_o, ramp_o, free_o;
  flat_o.driver = ramp_o.driver = free_o.driver = false; // the model's own response
  ramp_o.plant = free_o.plant = ramp(slope);
  free_o.grade_force = false;
  dyn_4w_plant flat({vehicle_desc::humvee()}, flat_o), up({vehicle_desc::humvee()}, ramp_o),
      free_up({vehicle_desc::humvee()}, free_o);
  cvc::nav::plant_state start;
  flat.attach(1, &start, trained_frame(), 0.06);
  up.attach(1, &start, trained_frame(), 0.06);
  free_up.attach(1, &start, trained_frame(), 0.06);
  EXPECT_LT(up.body(0).th, 0.0); // nose up the ramp
  const int ticks = 100;
  for (int t = 0; t < ticks; ++t) {
    for (dyn_4w_plant *p : {&flat, &up, &free_up}) {
      p->command(0, 0.0f, static_cast<float>(1.5 * kS));
      p->advance();
    }
  }
  const double lost = flat.body(0).vx - up.body(0).vx,
               lost_free = flat.body(0).vx - free_up.body(0).vx;
  const double expect = kG * slope * ticks * 0.06;
  const dyn_4w_books &b = up.books(0);
  std::printf(
      "  6 s up a 5%% ramp on four wheels: %.3f m/s slower than on the flat (g s t = %.3f); "
      "without the grade force %.3f; grade %.4g J, ground %.4g J, residual %.2e of the "
      "flow\n",
      lost, expect, lost_free, b.grade, b.ground, std::fabs(b.residual) / b.flow());
  EXPECT_GT(lost, 0.98 * expect);
  EXPECT_LT(lost, 1.15 * expect);
  EXPECT_LT(std::fabs(lost_free), 0.1 * expect);
  EXPECT_LT(b.grade, 0.0);
  EXPECT_NEAR(identity_gap(up, 0), 0.0, 1e-9 * b.flow());
  EXPECT_LT(std::fabs(b.residual) / b.flow(), 5e-3);
}

// The driver on four wheels (dyn_driver.h): parked on a 10% ramp with nothing asked it holds on
// its brakes where the raw model rolls back down, and up the ramp it comes within 15% of the speed
// nav's acceleration (1 m/s^2) makes: the dampers' share of a climb (ClimbsTheGround) is not in the
// feed-forward, and the trim learns it over a few seconds (at the Humvee's 0.7 damping ratio, 89%
// of the way in these 6 s; within 8% at the 0.5 it had).
TEST(Dyn4wPlant, TheDriverHoldsAndClimbs) {
  const double slope = 0.1, s = slope / std::sqrt(1.0 + slope * slope);
  dyn_4w_plant_options held, raw;
  held.plant = raw.plant = ramp(slope);
  raw.driver = false;
  const vehicle_desc d = vehicle_desc::humvee();
  dyn_4w_plant parked({d}, held), rolls({d}, raw), climbs({d}, held);
  cvc::nav::plant_state start; // heading east: uphill
  for (dyn_4w_plant *p : {&parked, &rolls, &climbs})
    p->attach(1, &start, trained_frame(), 0.06);
  const int ticks = 100; // 6 s
  const double t = ticks * 0.06;
  for (int k = 0; k < ticks; ++k) {
    parked.command(0, 0.0f, 0.0f);
    rolls.command(0, 0.0f, 0.0f);
    climbs.command(0, 0.0f, static_cast<float>(1.0 * kS));
    for (dyn_4w_plant *p : {&parked, &rolls, &climbs})
      p->advance();
  }
  std::printf("  6 s on a 10%% ramp on four wheels: held %.4f m, the raw model rolled %.2f m; "
              "1 m/s^2 up it: %.3f m/s (nav's %.1f)\n",
              parked.body(0).x, rolls.body(0).x, climbs.body(0).vx, 1.0 * t);
  EXPECT_LT(std::fabs(parked.body(0).x), 0.05);
  EXPECT_LT(rolls.body(0).x, -0.4 * kG * s * t * t / 2.0);
  EXPECT_NEAR(climbs.body(0).vx, 1.0 * t, 0.15 * 1.0 * t);
  EXPECT_NEAR(identity_gap(climbs, 0), 0.0, 1e-9 * climbs.books(0).flow());
}

// In a world the chassis stops at a wall's face, where without one it drives through.
TEST(Dyn4wPlant, CollidesWithTheWorld) {
  if (!plant_host::available())
    GTEST_SKIP() << "no Jolt in this build";
  const double wall_x = 30.0;
  body_id ground;
  auto w = walled_world(wall_x, ground);
  dyn_4w_plant_options o;
  o.physics = w.get();
  o.ground_bodies = {ground};
  dyn_4w_plant walled({vehicle_desc::humvee()}, o), open({vehicle_desc::humvee()});
  cvc::nav::plant_state start;
  walled.attach(1, &start, trained_frame(), 0.06);
  open.attach(1, &start, trained_frame(), 0.06);
  EXPECT_TRUE(walled.collides());
  const double front = nose_ahead_of_rear_axle(vehicle_desc::humvee());
  for (int t = 0; t < 200; ++t) {
    walled.command(0, 0.0f, static_cast<float>(2.0 * kS));
    open.command(0, 0.0f, static_cast<float>(2.0 * kS));
    walled.advance();
    open.advance();
  }
  const dyn_4w_books &b = walled.books(0);
  const double nose = walled.body(0).x + front;
  std::printf("  four wheels into a wall at %.0f m: the nose stops at %.3f m (%ld colliding "
              "substeps, contact %.4g J); without the world it reaches %.1f m\n",
              wall_x, nose, walled.collisions(0), b.contact, open.body(0).x + front);
  EXPECT_GT(open.body(0).x + front, wall_x + 10.0);
  EXPECT_LT(nose, wall_x + 0.05);
  EXPECT_GT(nose, wall_x - 1.0);
  EXPECT_GT(walled.collisions(0), 0);
  EXPECT_LT(b.contact, 0.0);
  EXPECT_NEAR(identity_gap(walled, 0), 0.0, 1e-9 * b.flow());
}

// With step_world off, a host steps the world (a scene world on its clock) and the plant takes a
// substep around each of its steps: into the same wall, the same run as the plant stepping its own
// world, bit for bit, with the tick's books and sample at the next advance().
TEST(Dyn4wPlant, AHostThatStepsTheWorldRunsItTheSame) {
  if (!plant_host::available())
    GTEST_SKIP() << "no Jolt in this build";
  const double wall_x = 30.0;
  body_id g1, g2;
  auto w1 = walled_world(wall_x, g1);
  auto w2 = walled_world(wall_x, g2);
  dyn_4w_plant_options o1, o2;
  o1.physics = w1.get();
  o1.ground_bodies = {g1};
  o2.physics = w2.get();
  o2.ground_bodies = {g2};
  o2.step_world = false;
  dyn_4w_plant own({vehicle_desc::humvee()}, o1), hosted({vehicle_desc::humvee()}, o2);
  cvc::nav::plant_state start;
  own.attach(1, &start, trained_frame(), 0.06);
  hosted.attach(1, &start, trained_frame(), 0.06);
  ASSERT_EQ(hosted.substeps(), own.substeps());
  EXPECT_THROW(own.before_world_step(), cvc::physics_error);
  for (int t = 0; t < 120; ++t) {
    own.command(0, 0.1f, static_cast<float>(2.0 * kS));
    hosted.command(0, 0.1f, static_cast<float>(2.0 * kS));
    own.advance();
    hosted.advance(); // ends the last tick, begins this one
    for (int k = 0; k < hosted.substeps(); ++k) {
      hosted.before_world_step();
      w2->step();
      hosted.after_world_step();
    }
  }
  hosted.advance(); // the last tick's books and sample
  const diff::dyn4_state<double> &a = own.body(0), &b = hosted.body(0);
  for (int k = 0; k < diff::dyn4_state<double>::size; ++k)
    EXPECT_EQ(a[k], b[k]) << k;
  EXPECT_EQ(own.collisions(0), hosted.collisions(0));
  EXPECT_GT(own.collisions(0), 0) << "it reached the wall";
  EXPECT_EQ(own.books(0).drive, hosted.books(0).drive);
  EXPECT_EQ(own.books(0).contact, hosted.books(0).contact);
  EXPECT_EQ(w1->state_hash(), w2->state_hash());
  // Its wheels, as drawn: on the flat ground, the front ones steered, the inner one more.
  const auto wheels = hosted.wheels(0);
  for (const auto &wh : wheels)
    EXPECT_NEAR(wh.center.z, vehicle_desc::humvee().axles.front().wheel_radius, 0.05);
  EXPECT_GT(wheels[0].steer, wheels[1].steer);
  EXPECT_GT(wheels[1].steer, 0.0);
  EXPECT_EQ(wheels[2].steer, 0.0);
}

// For nav's plant ledger the plant tells its collisions apart (agent 0 into the wall, agents 1 and
// 2 head on into each other away from it), and measures the body as its model has it: upright at
// rest with its four wheels down and no load transfer, and in a left turn the load on its right
// wheels.
TEST(Dyn4wPlant, TellsTheBuildingsFromTheOtherVehicles) {
  if (!plant_host::available())
    GTEST_SKIP() << "no Jolt in this build";
  using cvc::nav::plant_sample;
  body_id ground;
  auto w = walled_world(30.0, ground);
  dyn_4w_plant_options o;
  o.physics = w.get();
  o.ground_bodies = {ground};
  dyn_4w_plant plant({vehicle_desc::humvee()}, o);
  cvc::nav::plant_state start[3];
  start[1].x = static_cast<float>(60 * kS);
  start[1].y = start[2].y = static_cast<float>(60 * kS);
  start[2].x = static_cast<float>(90 * kS);
  start[2].heading = 3.14159265f;
  plant.attach(3, start, trained_frame(), 0.06);
  EXPECT_EQ(plant.sample(0).measured, plant_sample::has_all);
  EXPECT_NEAR(plant.sample(0).up_z, 1.0, 1e-9);
  EXPECT_EQ(plant.sample(0).wheels_down, 4);
  EXPECT_NEAR(plant.sample(0).ltr, 0.0, 1e-9);
  int statics[3] = {0, 0, 0}, touched[3] = {0, 0, 0};
  bool partner = true;
  for (int t = 0; t < 200; ++t) {
    for (int i = 0; i < 3; ++i)
      plant.command(i, 0.0f, static_cast<float>(2.0 * kS));
    plant.advance();
    for (int i = 0; i < 3; ++i) {
      const plant_sample s = plant.sample(i);
      statics[i] += plant.static_contacts_step(i);
      EXPECT_EQ(s.contacts, plant.static_contacts_step(i));
      EXPECT_EQ(s.vehicle_contact, plant.vehicle_contact_step(i));
      if (s.vehicle_contact >= 0) {
        ++touched[i];
        partner = partner && s.vehicle_contact == (i == 1 ? 2 : 1);
      }
    }
  }
  std::printf("  static contacts begun %d %d %d; ticks touching a vehicle %d %d %d\n", statics[0],
              statics[1], statics[2], touched[0], touched[1], touched[2]);
  EXPECT_GT(statics[0], 0);
  EXPECT_EQ(statics[1] + statics[2], 0);
  EXPECT_EQ(touched[0], 0);
  EXPECT_GT(touched[1], 0);
  EXPECT_GT(touched[2], 0);
  EXPECT_TRUE(partner) << "each touched the other";
  // Without a world: no contacts measured. A left turn at speed loads the right wheels.
  dyn_4w_plant alone({vehicle_desc::humvee()});
  alone.attach(1, start, trained_frame(), 0.06);
  double ltr = 0.0;
  for (int t = 0; t < 150; ++t) {
    alone.command(0, t < 80 ? 0.0f : 0.15f, t < 80 ? static_cast<float>(2.0 * kS) : 0.0f);
    alone.advance();
    ltr = std::min(ltr, alone.sample(0).ltr);
  }
  std::printf("  turning left at %.1f m/s: ltr %.3f, roll %.4f\n", alone.body(0).vx, ltr,
              alone.sample(0).roll);
  EXPECT_EQ(alone.sample(0).measured, plant_sample::has_all & ~(plant_sample::has_contacts |
                                                                plant_sample::has_vehicle_contact));
  EXPECT_LT(ltr, -0.05);
  EXPECT_EQ(alone.sample(0).wheels_down, 4);
}

// "dynamic4w" puts every agent on the Humvee's four-wheel model, which drives to its goal;
// "dynamic4w:<presets>" cycles presets; an unknown one throws and changes nothing.
TEST(Dyn4wPlant, PlantHostPutsTheAgentsOnItByName) {
  sim_world sim = open_sim();
  plant_host host;
  EXPECT_TRUE(plant_host::is_dynamic4w("dynamic4w"));
  EXPECT_TRUE(plant_host::is_dynamic4w(" dynamic4w:roboracer"));
  EXPECT_FALSE(plant_host::is_dynamic4w("dynamic"));
  EXPECT_FALSE(plant_host::is_dynamic("dynamic4w"));
  EXPECT_NO_THROW(plant_host::check("dynamic4w:humvee, roboracer"));
  EXPECT_THROW(plant_host::check("dynamic4w:tank"), cvc::physics_error);

  EXPECT_EQ(host.use(sim, "dynamic4w"), "dynamic4w");
  EXPECT_EQ(sim.plant_type(), plant_kind::dynamic);
  ASSERT_NE(host.dynamic4w(), nullptr);
  EXPECT_EQ(host.dynamic(), nullptr);
  EXPECT_EQ(host.active(), host.dynamic4w());
  EXPECT_EQ(host.physics() != nullptr, plant_host::available());
  EXPECT_EQ(host.dynamic4w()->collides(), plant_host::available());
  EXPECT_EQ(host.dynamic4w()->size(), 3);

  std::vector<std::uint8_t> reached(3, 0);
  int ticks = 0;
  for (; ticks < 1500; ++ticks) {
    sim.step();
    sim.snapshot(nullptr, nullptr, nullptr, nullptr, reached.data());
    if (reached[0] && reached[1] && reached[2])
      break;
  }
  std::printf("  on the four-wheel Humvee: all reached in %.1f s\n", ticks * 0.06);
  EXPECT_TRUE(reached[0] && reached[1] && reached[2]) << "not every agent reached its goal";
  for (int i = 0; i < 3; ++i) {
    const dyn_4w_books &b = host.dynamic4w()->books(i);
    EXPECT_NEAR(identity_gap(*host.dynamic4w(), i), 0.0, 1e-9 * b.flow());
    EXPECT_LT(std::fabs(b.residual) / b.flow(), 5e-3) << "agent " << i;
    EXPECT_EQ(host.dynamic4w()->collisions(i), 0) << "agent " << i;
  }

  const dyn_4w_plant *before = host.dynamic4w();
  EXPECT_THROW(host.use(sim, "dynamic4w:tank"), cvc::physics_error);
  EXPECT_EQ(host.dynamic4w(), before);

  EXPECT_EQ(host.use(sim, "dynamic"), "dynamic");
  EXPECT_EQ(host.dynamic4w(), nullptr);
  ASSERT_NE(host.dynamic(), nullptr);
  EXPECT_EQ(host.use(sim, "kinematic"), "kinematic");
  EXPECT_EQ(host.active(), nullptr);
  EXPECT_EQ(host.physics(), nullptr);
}

// Into a lake (dyn_wading.h): from x = 40 the world holds 0.5 m of still water, from x = 90 1.2 m.
// A Humvee on the four-wheel plant, its chassis in the world, sent east at 2 m/s^2. Without wading
// it drives through as on dry ground, tick for tick: its chassis box takes the water's sealed-box
// push in the world, but the model puts it back each substep, so nothing floats it and nothing
// slows it. Wading, the water's drag slows it in the shallows to where its drive's max_accel meets
// the drag and the rolling resistance, its tires lose grip with the load the water lifts, it keeps
// its ride height (it never floats), and once its front axle is past its 0.76 m fording depth its
// engine floods and it stops in the deep water whatever nav asks. The flooded engine is state.
TEST(Dyn4wPlant, DrivesIntoALakeAndWades) {
  if (!plant_host::available())
    GTEST_SKIP() << "no Jolt in this build";
  cvc::app app; // the water's volumes'
  struct run {
    std::unique_ptr<world> w;
    std::unique_ptr<dyn_4w_plant> plant;
  };
  const auto make = [&app](bool water, bool wading) {
    run r;
    r.w = std::make_unique<world>();
    body_desc g;
    g.shape = box{{500.0, 500.0, 0.5}};
    g.motion = motion_type::static_;
    g.position = {0.0, 0.0, -0.5};
    g.material = r.w->add_material({"lake bed", 0.9f, 0.0f, 0.0f, -1, 0.45f});
    const body_id ground = r.w->add_body(g);
    if (water) {
      add_water(app, *r.w, 40.0, 90.0, 0.5);
      add_water(app, *r.w, 90.0, 400.0, 1.2);
    }
    dyn_4w_plant_options o;
    o.physics = r.w.get();
    o.ground_bodies = {ground};
    vehicle_desc d = vehicle_desc::humvee();
    d.wading.enabled = wading;
    r.plant = std::make_unique<dyn_4w_plant>(std::vector<vehicle_desc>{d}, o);
    cvc::nav::plant_state start;
    r.plant->attach(1, &start, trained_frame(), 0.06);
    return r;
  };
  run dry = make(false, true), off = make(true, false), wet = make(true, true);
  const vehicle_desc d = vehicle_desc::humvee();
  const double front = d.axles.front().x - wet.plant->rear_axle(0); // front axle ahead of the rear
  double at85 = -1.0, dry85 = -1.0, flooded_at = -1.0, stopped_at = -1.0;
  double z_shallow = 0.0, z_dry = 0.0, drag85 = 0.0, crr = wet.plant->params(0).c_rr;
  double grip85 = 1.0, lift85 = 0.0;
  bool same = true;
  for (int t = 0; t < 1000; ++t) {
    for (run *r : {&dry, &off, &wet}) {
      r->plant->command(0, 0.0f, static_cast<float>(2.0 * kS));
      r->plant->advance();
    }
    const diff::dyn4_state<double> &a = dry.plant->body(0), &b = off.plant->body(0);
    for (int k = 0; k < diff::dyn4_state<double>::size; ++k)
      same = same && a[k] == b[k];
    const diff::dyn4_state<double> &s = wet.plant->body(0);
    const dyn_wading &water = wet.plant->wading(0);
    if (dry85 < 0.0 && a.x > 85.0)
      dry85 = a.vx;
    if (at85 < 0.0 && s.x > 85.0) {
      at85 = s.vx;
      drag85 = wet.plant->params(0).drag;
      grip85 = water.grip[2];
      lift85 = water.lift;
      vec3 p;
      quat q;
      wet.plant->box_pose(0, p, q);
      z_shallow = p.z;
      dry.plant->box_pose(0, p, q);
      z_dry = p.z;
    }
    if (flooded_at < 0.0 && water.engine_flooded)
      flooded_at = s.x + front;
    if (flooded_at > 0.0 && stopped_at < 0.0 && std::fabs(s.vx) < 0.05)
      stopped_at = s.x + front;
  }
  const diff::dyn4_state<double> &s = wet.plant->body(0);
  // Where the drive's most meets the water's drag and the rolling resistance.
  const double v_cap = std::sqrt((d.max_accel - crr * kG) * d.mass / drag85);
  std::printf("  dry: %.2f m/s at x = 85; wading: %.2f m/s (drive vs drag %.0f kg/m: %.2f m/s), "
              "rear grip x %.2f with %.0f N lifted; flooded with its front axle at %.1f m, stopped "
              "at %.1f m, at %.1f m after 60 s\n",
              dry85, at85, drag85, v_cap, grip85, lift85, flooded_at, stopped_at, s.x + front);
  EXPECT_TRUE(same) << "without wading the water does nothing to the model";
  EXPECT_LT(at85, 0.6 * dry85) << "the water's drag slows it";
  EXPECT_NEAR(at85, v_cap, 0.1 * v_cap);
  EXPECT_LT(grip85, 0.95) << "the water lifts load off its tires";
  EXPECT_GT(lift85, 0.0);
  EXPECT_NEAR(z_shallow, z_dry, 0.02) << "it keeps its ride height: it does not float";
  EXPECT_NEAR(flooded_at, 90.0, 1.5) << "as its front axle reached the deep water";
  EXPECT_GT(stopped_at, 90.0);
  EXPECT_LT(s.x + front, 110.0) << "and it stays stopped in it";
  EXPECT_LT(std::fabs(s.vx), 0.05);
  EXPECT_FALSE(off.plant->wading(0).wet);
  EXPECT_FALSE(dry.plant->wading(0).wet);
  EXPECT_TRUE(wet.plant->waded(0));
  EXPECT_NEAR(identity_gap(*wet.plant, 0), 0.0, 1e-9 * wet.plant->books(0).flow());
  // The flooded engine is state.
  const dyn_4w_saved saved = wet.plant->save(0);
  EXPECT_TRUE(saved.engine_flooded);
  run again = make(true, true);
  again.plant->restore(0, saved);
  EXPECT_TRUE(again.plant->save(0).engine_flooded);
}

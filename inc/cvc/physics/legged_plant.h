/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics::legged_plant: nav's agents as legged robots in MuJoCo (legged_robot.h), the
// "legged" / "legged:go2" plant (plant_host::use). Each agent is a Go2 under its controller (the
// stand-in trot, or a trained policy): nav's bicycle command becomes the controller's velocity
// command, and nav reads the robot's base back.
//
// The bicycle's command maps onto the robot as nav's kinematic reference integrates it: the speed
// along the heading is the last tick's commanded speed plus accel x dt, clamped to what the
// controller tracks, and the yaw rate is that speed x tan(steer) / wheelbase. No sidestep. nav
// reads the base's centre as the agent's point, its heading, and its forward speed.
//
// Each robot is its own MuJoCo model on the ground (options.robot.terrain, else a flat floor at
// options.plant.ground_z; in metres). Through its contact slots (options.contact_slots) it meets
// the other robots, each one's links in the slots of those near it, and, given a Jolt world
// (options.physics), that world's moving bodies both ways and its static ones (the scene's
// buildings) as walls (mujoco_world_contact, docs/MUJOCO.md "Contact with the world"), every
// world step. The robots are not bodies of the world: its bodies meet them through their slots.
// A robot set into something (a new one, or one stood up again) meets it only once it is out of
// it. The ground's friction is the terrain cell's (options.ground_friction, or the world's
// materials named for the terrain's surfaces). A robot that has lain fallen for right_after
// seconds is stood up again where it is.
//
// Energy: energy_step() is what the robot drew from its battery over the tick (legged_power_model),
// and sample() its attitude, its four feet as wheels (down: in contact), and its feet's lateral
// load transfer.
//
// Build: needs CVC_WITH_MUJOCO (legged_robot::available()); attach() throws without it.

#ifndef __CVC_PHYSICS_LEGGED_PLANT_H__
#define __CVC_PHYSICS_LEGGED_PLANT_H__

#include <cvc/core/world_units.h>
#include <cvc/nav/vehicle_plant.h>
#include <cvc/physics/legged_robot.h>
#include <cvc/physics/mujoco_contact.h>
#include <cvc/physics/nav_plant.h>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
namespace physics {

struct legged_plant_options {
  // The robots: the model, the controller, the ground (metres), the power model. Each start sets
  // its (x, y, yaw). An empty model: unitree_go2/scene.xml under the CVC_MUJOCO_MENAGERIE
  // directory.
  legged_robot_options robot;
  // nav's frame (metres_per_world_unit), the flat ground's height without a terrain (ground_z),
  // and the envelope the drive plans with: latency, brake_margin, accel_margin,
  // plan_with_vehicle. The rest of nav_plant_options is not used.
  nav_plant_options plant;
  // The bicycle nav plans with: its wheelbase (m), which turns a steering angle into a yaw rate,
  // and its lock (rad). The Go2's hips are 0.387 m apart front to rear.
  double wheelbase = 0.387;
  double max_steer = 0.6;
  double steer_rate = 4.0; // rad/s
  // The robot's envelope for the drive: how fast its speed changes, up or down (m/s^2, the
  // stand-in's command ramp), and the lateral acceleration it turns at (m/s^2). Its top speed is
  // its controller's command_max().
  double accel = 1.0;
  double a_lat = 0.5;
  // The robot's outline about its base's centre (m): half its width, its reach ahead and behind.
  double half_width = 0.155;
  double front = 0.35, rear = 0.35;
  // Stand a robot up where it lies, its heading kept, once it has been fallen (legged_robot::
  // fallen) for this many seconds; 0: never.
  double right_after = 2.0;
  // The Jolt world the robots are in (borrowed; null: none). Each world step, each robot's slots
  // take the world's moving bodies near it (those that meet moving bodies; each given what the
  // robot did to it) and its static surfaces (mujoco_contact_options: the faces on the robot's
  // own ground left out). The world's fixed_dt must be a whole number of the robots' MuJoCo steps,
  // and nav's tick a whole number of world steps.
  world *physics = nullptr;
  // With a world: whether advance() steps it, once a world step of the robots. false: a host that
  // steps the world itself, with the rest of what is in it (a scene world on its clock), calls
  // before_world_step() before each of its steps (the robots' steps over it) and
  // after_world_step() after it. Nav's tick is then reference_substeps() of them, and advance()
  // ends the tick they ran (its books) and begins the next under the new command.
  bool step_world = true;
  // Each robot's contact slots (robot.contact_slots is set to this): the bodies it can meet at
  // once, the world's and the other robots' links, the nearest first (a Go2 met by all its links
  // takes 13; a static body's faces pack four to a slot). 0: the robots meet only their ground.
  // Up to 64.
  int contact_slots = 16;
  // Whether the robots meet each other: the links of the robots near one in its slots, the pair
  // met by whichever steps first (the robots step in agent order), its push on the other's links
  // given to that robot as it steps.
  bool robots_meet = true;
  // How the world's bodies and surfaces are taken into the slots (mujoco_world_contact's).
  mujoco_contact_options contact;
  // The ground's sliding friction by the terrain's surface id (mujoco_robot::set_ground_friction:
  // each of a robot's geoms takes that of the cell under it; NaN keeps the model's). Empty: with a
  // world, each surface named in terrain_surfaces (by id, as add_world_geometry names the world's
  // materials for the geometry's surfaces) takes that material's friction in the world, read each
  // tick (the default material, or a name the world lacks, keeps the model's); else the model's
  // everywhere. A robot without a terrain reads surface 0.
  std::vector<double> ground_friction;
  std::vector<std::string> terrain_surfaces;
};

class legged_plant final : public cvc::nav::vehicle_plant {
public:
  explicit legged_plant(legged_plant_options options = {});
  ~legged_plant() override;

  cvc::nav::plant_kind kind() const override { return cvc::nav::plant_kind::legged; }
  // nav's tick must be a whole number of the robots' MuJoCo steps.
  void attach(int n, const cvc::nav::plant_state *start,
              const cvc::world_units::normalized_frame &frame, double dt) override;
  cvc::nav::plant_state state(int i) const override;
  cvc::nav::plant_limits limits(int i) const override;
  void command(int i, float steer, float accel) override;
  void advance() override;
  double energy_step(int i) const override;
  bool tracks_energy() const override { return true; }
  cvc::nav::plant_sample sample(int i) const override;
  bool tracks_samples() const override { return true; }
  cvc::nav::plant_modulation modulation() const override { return _o.plant.modulation; }
  bool resizable() const override { return true; }
  int add_vehicle(const cvc::nav::plant_state &start, int vehicle = -1) override;
  void remove_vehicle(int i) override;
  // With a world: the world steps in nav's tick (1 without one).
  int reference_substeps() const override { return _nsub; }
  // The static bodies (a building, a wall) agent i's robot began touching over the last tick: on
  // each world step, those it touched that it did not touch on the step before.
  int static_contacts_step(int i) const override;

  // With options.step_world off: the robots' steps over one of the host's world steps, each
  // robot's slots filled from the world as it is (before), and what they did given back to it,
  // which the world's step then applies. A tick's world steps past reference_substeps() keep its
  // command.
  void before_world_step();
  void after_world_step();
  // The world was made afresh (its bodies are gone, a scene world's restart): the robots meet
  // none of it from now on (options.physics is null).
  void world_gone();
  world *physics() const { return _o.physics; }

  int size() const { return static_cast<int>(_agents.size()); }
  legged_robot &robot(int i);
  const legged_robot &robot(int i) const;
  // The velocity command agent i's controller got last tick: forward m/s, left m/s, yaw rad/s.
  vec3 robot_command(int i) const;
  // How many times agent i was stood up again.
  int righted(int i) const;
  // What agent i's robot touched over the last tick, each world step's in order: the world's
  // bodies and static surfaces as mujoco_world_touch has them (the impulse on the body), and other
  // robots with body invalid and tag the other agent's index (the impulse on that robot).
  const std::vector<mujoco_world_touch> &touches(int i) const;
  const legged_plant_options &options() const { return _o; }

  // The model options.robot.model names, or, when empty, the Go2 under CVC_MUJOCO_MENAGERIE
  // (empty when that is not set either).
  static std::string model_of(const legged_robot_options &o);

private:
  struct agent;
  legged_plant_options _o;
  cvc::world_units _units;
  cvc::world_units::normalized_frame _frame;
  double _dt = 0.0;
  int _steps = 1;        // MuJoCo steps a tick
  int _nsub = 1;         // world steps a tick (1 without a world)
  int _per = 1;          // MuJoCo steps a world step (_steps without a world)
  bool _ticking = false; // step_world off: a tick has begun
  std::vector<std::unique_ptr<agent>> _agents;
  struct link_use {
    int agent = -1; // whose link
    int body = -1;
  };
  std::vector<link_use> _links; // the links seated in the stepping robot's slots, by tag
  // The world's materials by name (ground friction), as of material_count() == _material_count.
  std::map<std::string, material_id> _material_names;
  std::size_t _material_count = 0;
  agent &at(int i);
  const agent &at(int i) const;
  bool slotted() const; // whether the robots have contact slots
  void ground_friction(agent &a);
  // What agent a is set into now (made, or stood up again): the world's moving bodies and the
  // other robots in its bounds, and with STATICS the static surfaces there (a failed step's), met
  // once it is out of them.
  void ghost_overlaps(agent &a, bool statics);
  std::unique_ptr<agent> make(const cvc::nav::plant_state &start) const;
  void set_steps(double h); // _steps, _nsub and _per for robots of MuJoCo step h
  void begin_tick();
  void step_robots(); // each robot over one world step (_per of its steps), in agent order
  void end_tick();
};

} // namespace physics
} // namespace cvc

#endif // __CVC_PHYSICS_LEGGED_PLANT_H__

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
// Each robot is its own MuJoCo model: the robots do not touch each other or the scene's buildings,
// only the ground (options.robot.terrain, else a flat floor at options.plant.ground_z). The ground
// is in metres. A robot that has lain fallen for right_after seconds is stood up again where it is.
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
#include <cvc/physics/nav_plant.h>
#include <memory>
#include <string>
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

  int size() const { return static_cast<int>(_agents.size()); }
  legged_robot &robot(int i);
  const legged_robot &robot(int i) const;
  // The velocity command agent i's controller got last tick: forward m/s, left m/s, yaw rad/s.
  vec3 robot_command(int i) const;
  // How many times agent i was stood up again.
  int righted(int i) const;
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
  int _steps = 1; // MuJoCo steps a tick
  std::vector<std::unique_ptr<agent>> _agents;
  agent &at(int i);
  const agent &at(int i) const;
  std::unique_ptr<agent> make(const cvc::nav::plant_state &start) const;
};

} // namespace physics
} // namespace cvc

#endif // __CVC_PHYSICS_LEGGED_PLANT_H__

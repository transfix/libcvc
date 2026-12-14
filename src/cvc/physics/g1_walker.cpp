/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics::g1_walker (g1_walker.h): mujoco-characters' mjchar.locomotion.Walker on a
// mujoco_robot. The robot is built with the policy's servos and its 2 ms step (Walker._retune), and
// starts at rest in the stand pose on the ground (Walker.reset).

#include <cmath>
#include <cvc/core/exception.h>
#include <cvc/geometry/height_field.h>
#include <cvc/physics/g1_walker.h>
#include <string>

namespace cvc {
namespace physics {

namespace {

// mjchar's fall test: the pelvis below this over the ground, or the torso's up axis tilted past
// 60 degrees.
constexpr double kFallHeight = 0.5;
constexpr double kFallUpZ = 0.5; // cos 60 degrees
constexpr double kPi = 3.14159265358979323846;
// MuJoCo steps per control period: 10 of 2 ms.
constexpr int kSubsteps =
    static_cast<int>(g1_walk_policy::control_period / g1_walk_policy::physics_step + 0.5);

mujoco_robot_options robot_options(const g1_walker_options &o) {
  if (!g1_walker::available())
    throw cvc::unsupported_exception("cvc::physics::g1_walker: this libcvc was built without "
                                     "MuJoCo (CVC_WITH_MUJOCO)");
  const walk_servo &s = g1_walk_policy::servo();
  mujoco_robot_options r;
  r.model = o.model;
  r.terrain = o.terrain;
  r.floor = o.floor;
  r.floor_height = o.floor_height;
  r.timestep = g1_walk_policy::physics_step;
  r.energy = o.energy;
  r.keyframe = ""; // the model's qpos0, with every joint at the stand pose below
  r.x = o.x;
  r.y = o.y;
  r.yaw = o.yaw;
  r.align_to_terrain = false; // upright, as the policy stands
  r.rest_on_terrain = true;   // feet on the ground, not dropped onto it
  r.mode = actuator_mode::position;
  r.clamp_targets = s.clamp_targets;
  for (int i = 0; i < g1_joint_count; ++i) {
    mujoco_joint_setting j;
    j.joint = g1_joint_name(i);
    j.angle = s.pose[i];
    j.armature = s.armature;
    j.frictionloss = s.frictionloss;
    j.kp = s.kp[i];
    j.kd = s.kd[i];
    r.joints.push_back(j);
  }
  return r;
}

} // namespace

bool g1_walker::available() { return mujoco_robot::available() && g1_walk_policy::available(); }

g1_walker::g1_walker(const g1_walker_options &o)
    : _robot(robot_options(o)), _ctl(o.limits, o.correction), _terrain(o.terrain),
      _floor_height(o.terrain ? 0.0 : o.floor_height) {
  for (int i = 0; i < g1_joint_count; ++i) {
    const int a = _robot.actuator(g1_joint_name(i));
    if (a < 0 || _robot.mode(a) != actuator_mode::position)
      throw cvc::physics_error(std::string("g1_walker: ") + o.model + " has no actuator '" +
                               g1_joint_name(i) + "' (the Menagerie's G1 is needed)");
    _act[i] = a;
    _qpos[i] = _robot.actuator_qpos(a);
    _qvel[i] = _robot.actuator_qvel(a);
  }
  _pelvis = _robot.body("pelvis");
  _torso = _robot.body("torso_link");
  if (_pelvis < 0 || _torso < 0)
    throw cvc::physics_error("g1_walker: " + o.model + " has no G1 pelvis or torso_link body");
  const vec3 d = _robot.base_position() - _robot.body_position(_pelvis);
  if (std::sqrt(dot(d, d)) > 1e-9)
    throw cvc::physics_error("g1_walker: " + o.model + ": the G1's pelvis needs the free joint");
  _ctl.reset();
}

void g1_walker::reset(double x, double y, double yaw) {
  _robot.reset(x, y, yaw);
  _ctl.reset();
  _steps = 0;
}

void g1_walker::move_to(double x, double y, double yaw) {
  const vec3 p = _robot.base_position();
  const double here = ground_at(p.x, p.y), there = ground_at(x, y);
  const double dz = std::isfinite(here) && std::isfinite(there) ? there - here : 0.0;
  _robot.move_base(vec3{x - p.x, y - p.y, dz}, std::remainder(yaw - heading(), 2.0 * kPi));
}

vec3 g1_walker::set_command(double vx, double vy, double wz) {
  return _ctl.set_command(vx, vy, wz);
}

void g1_walker::step() { advance(kSubsteps - static_cast<int>(_steps % kSubsteps)); }

void g1_walker::advance(int steps) {
  for (int i = 0; i < steps; ++i) {
    if (_steps % kSubsteps == 0) {
      const g1_joints targets = _ctl.control(observe());
      for (int j = 0; j < g1_joint_count; ++j)
        _robot.command(_act[j], targets[j]);
    }
    _robot.step();
    ++_steps;
  }
}

void g1_walker::step(int periods) {
  for (int i = 0; i < periods; ++i)
    step();
}

walk_observation g1_walker::observe() const {
  walk_observation o;
  o.pelvis_rotation = walk_rotation(_robot.base_rotation());
  o.pelvis_velocity = _robot.base_velocity();
  // MuJoCo keeps a free joint's angular velocity in body axes; mujoco_robot gives it in world axes.
  const vec3 w = _robot.base_spin();
  const auto &R = o.pelvis_rotation;
  o.pelvis_spin = {R[0] * w.x + R[3] * w.y + R[6] * w.z, R[1] * w.x + R[4] * w.y + R[7] * w.z,
                   R[2] * w.x + R[5] * w.y + R[8] * w.z};
  const std::vector<double> q = _robot.qpos(), v = _robot.qvel();
  for (int i = 0; i < g1_joint_count; ++i) {
    o.q[i] = q[static_cast<std::size_t>(_qpos[i])];
    o.dq[i] = v[static_cast<std::size_t>(_qvel[i])];
  }
  return o;
}

double g1_walker::heading() const { return walk_heading(observe()); }
vec3 g1_walker::velocity() const { return walk_velocity(observe()); }

double g1_walker::ground_at(double x, double y) const {
  return _terrain ? _terrain->height(x, y) : _floor_height;
}

bool g1_walker::fallen() const {
  const vec3 p = _robot.base_position();
  const double ground = ground_at(p.x, p.y);
  if (!std::isfinite(ground) || p.z - ground < kFallHeight)
    return true;
  const quat r = _robot.body_rotation(_torso);
  return 1.0 - 2.0 * (r.x * r.x + r.y * r.y) < kFallUpZ;
}

g1_joints g1_walker::joint_angles() const {
  const std::vector<double> q = _robot.qpos();
  g1_joints a{};
  for (int i = 0; i < g1_joint_count; ++i)
    a[i] = q[static_cast<std::size_t>(_qpos[i])];
  return a;
}

vec3 g1_walker::pelvis_position() const { return _robot.base_position(); }
quat g1_walker::pelvis_rotation() const { return _robot.base_rotation(); }
double g1_walker::time() const { return _robot.time(); }

g1_walker::snapshot g1_walker::save() const { return {_robot.save(), _ctl, _steps}; }

std::uint64_t g1_walker::digest() const {
  const mujoco_snapshot s = _robot.save();
  std::uint64_t h = 14695981039346656037ull; // FNV-1a
  const auto mix = [&h](const void *data, std::size_t n) {
    const unsigned char *p = static_cast<const unsigned char *>(data);
    for (std::size_t i = 0; i < n; ++i) {
      h ^= p[i];
      h *= 1099511628211ull;
    }
  };
  mix(s.state.data(), s.state.size() * sizeof(double));
  mix(s.modes.data(), s.modes.size());
  mix(s.kp.data(), s.kp.size() * sizeof(double));
  mix(s.kd.data(), s.kd.size() * sizeof(double));
  mix(&_steps, sizeof _steps);
  return _ctl.digest(h);
}

void g1_walker::restore(const snapshot &s) {
  _robot.restore(s.robot);
  _ctl = s.controller;
  _steps = s.steps;
}

} // namespace physics
} // namespace cvc

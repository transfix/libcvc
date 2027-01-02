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

#include <algorithm>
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
// Standing again after getting up: the pelvis over the ground, the torso's up (cos 26 degrees),
// the pelvis's speed (m/s).
constexpr double kStandHeight = 0.70;
constexpr double kStandUpZ = 0.9;
constexpr double kStandSpeed = 0.3;
constexpr double kPi = 3.14159265358979323846;
// MuJoCo steps per control period: 10 of 2 ms.
constexpr int kSubsteps =
    static_cast<int>(g1_walk_policy::control_period / g1_walk_policy::physics_step + 0.5);
// The feet: the left and right ankle-roll links (bodies 6 and 12, after the ankle-roll joints 5
// and 11), and how far above their standing height over the ground a foot still counts as down.
constexpr int kFoot[2] = {6, 12};
constexpr double kFootDown = 0.008;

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
  r.contact_slots = o.contact_slots;
  r.keyframe = ""; // the model's qpos0, with every joint at the stand pose below
  r.x = o.x;
  r.y = o.y;
  r.yaw = o.yaw;
  r.align_to_terrain = false; // upright, as the policy stands
  r.rest_on_terrain = true;   // feet on the ground, not dropped onto it
  r.mode = actuator_mode::position;
  r.clamp_targets = s.clamp_targets;
  if (o.battery.mass != 0.0) // a negative one is refused with the robot's options
    r.payloads.push_back(o.battery);
  // A network that swings the arms starts, and stands, with them at their walking pose.
  g1_joints pose = s.pose;
  const bool arms =
      o.network != nullptr && o.network->outputs == g1_leg_joint_count + g1_walk_policy::arm_count;
  for (int k = 0; arms && k < g1_walk_policy::arm_count; ++k)
    pose[g1_walk_policy::arm_joints()[static_cast<std::size_t>(k)]] =
        g1_walk_policy::arm_pose()[static_cast<std::size_t>(k)];
  for (int i = 0; i < g1_joint_count; ++i) {
    mujoco_joint_setting j;
    j.joint = g1_joint_name(i);
    j.angle = pose[i];
    j.armature = s.armature;
    j.frictionloss = s.frictionloss;
    j.kp = s.kp[i];
    j.kd = s.kd[i];
    r.joints.push_back(j);
  }
  return r;
}

// The arms' copper loss b (W / (N m)^2) from Deniz et al. 2026 (arXiv 2606.15915, table of the
// identified electrical model's b_i): shoulder pitch, roll, yaw, elbow, wrist pitch. They found
// none for the wrist's roll and yaw.
constexpr double kShoulderPitchB = 0.4184, kShoulderRollB = 0.3563, kShoulderYawB = 0.2799;
constexpr double kElbowB = 0.3942, kWristPitchB = 0.3768;
// The 25 N m arm motors' mean b, for the wrist roll (also 25 N m) and the motors of the legs and
// the waist scaled to the same loss at their peak torque.
constexpr double kArm25B = (kShoulderPitchB + kShoulderRollB + kShoulderYawB + kElbowB) / 4.0;
constexpr double copper_at(double tau_max) { return kArm25B * (25.0 / tau_max) * (25.0 / tau_max); }
// The idle draw: 135 W (a G1 standing, Deniz et al.) less the 27.8 W the motors draw here standing
// in the stand mode with its battery (all of it copper: G1Walker.DrawsWhatAG1Draws).
constexpr double kIdle = 107.2;

} // namespace

mujoco_payload g1_battery() {
  mujoco_payload b;
  b.body = "torso_link";
  b.name = "battery";
  b.mass = 35.0 - 33.341142; // the G1 with its battery, less the Menagerie's bodies
  // The torso's shell spans x -0.067 .. 0.084, y -0.108 .. 0.108 and z 0 .. 0.31 m in its frame,
  // its centre of mass at z 0.185.
  b.pos = {-0.03, 0.0, 0.15};
  b.half = {0.03, 0.08, 0.06};
  return b;
}

g1_power_model g1_power_unitree() {
  g1_power_model m;
  m.idle = kIdle;
  // Each leg: hip pitch 88 N m, roll 139, yaw 88, knee 139, ankle pitch and roll 50 (the
  // Menagerie's force ranges).
  constexpr double leg[6] = {copper_at(88.0),  copper_at(139.0), copper_at(88.0),
                             copper_at(139.0), copper_at(50.0),  copper_at(50.0)};
  for (int j = 0; j < 6; ++j)
    m.copper[j] = m.copper[6 + j] = leg[j];
  m.copper[12] = copper_at(88.0); // waist yaw
  m.copper[13] = copper_at(50.0); // waist roll
  m.copper[14] = copper_at(50.0); // waist pitch
  const double arm[7] = {kShoulderPitchB, kShoulderRollB, kShoulderYawB, kElbowB,
                         kArm25B,         kWristPitchB,   kWristPitchB};
  for (int j = 0; j < 7; ++j)
    m.copper[15 + j] = m.copper[22 + j] = arm[j];
  return m;
}

bool g1_walker::available() { return mujoco_robot::available() && g1_walk_policy::available(); }

g1_walker::g1_walker(const g1_walker_options &o)
    : _robot(robot_options(o)),
      _ctl(o.limits, o.correction, o.stand, o.network ? *o.network : g1_network_rlgym()),
      _terrain(o.terrain), _floor_height(o.terrain ? 0.0 : o.floor_height), _power_model(o.power),
      _getup_settle(o.getup_settle) {
  bool power_ok = o.power.idle >= 0.0 && std::isfinite(o.power.idle);
  for (const double b : o.power.copper)
    power_ok = power_ok && b >= 0.0 && std::isfinite(b);
  if (!power_ok)
    throw cvc::physics_error("g1_walker: the power model's idle draw and copper losses must be "
                             "finite and >= 0");
  if (o.getup) {
    if (!(o.getup_settle >= 0.0 && std::isfinite(o.getup_settle)))
      throw cvc::physics_error("g1_walker: getup_settle must be finite and >= 0");
    _getup.emplace(*o.getup);
  }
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
  // The feet's standing height over the ground, from the start's pose.
  const auto poses = g1_body_poses(_robot.base_position(), _robot.base_rotation(), joint_angles());
  for (int f = 0; f < 2; ++f) {
    const vec3 &p = poses[static_cast<std::size_t>(kFoot[f])].position;
    const double ground = ground_at(p.x, p.y);
    _foot_rest[static_cast<std::size_t>(f)] = std::isfinite(ground) ? p.z - ground : 0.0;
  }
}

void g1_walker::reset(double x, double y, double yaw) {
  _robot.reset(x, y, yaw);
  _ctl.reset();
  _rising = false;
  _rise_time = _risen = 0.0;
  _steps = 0;
  _energy = {};
  _power = 0.0;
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
  if (steps <= 0)
    return;
  std::vector<double> v0 = _robot.qvel();
  for (int i = 0; i < steps; ++i) {
    if (_steps % kSubsteps == 0) {
      // Fallen, it gets up from where it lies, on the get-up policy's servos.
      if (_getup && !_rising && fallen()) {
        _rising = true;
        _rise_time = _risen = 0.0;
        _getup->reset(joint_angles());
        const walk_servo &servo = g1_walk_policy::servo();
        for (int j = 0; j < g1_joint_count; ++j)
          if (_robot.kp(_act[j]) != servo.kp[j] || _robot.kd(_act[j]) != servo.kd[j])
            _robot.set_gains(_act[j], servo.kp[j], servo.kd[j]);
      }
      const g1_joints targets = _rising ? rise() : _ctl.control(observe());
      for (int j = 0; j < g1_joint_count; ++j)
        _robot.command(_act[j], targets[j]);
      if (!_rising)
        stand_gains();
    }
    _robot.step();
    ++_steps;
    book_step(v0);
  }
}

void g1_walker::book_step(std::vector<double> &v0) {
  std::vector<double> v1 = _robot.qvel();
  const std::vector<double> f = _robot.actuator_forces();
  const double h = _robot.timestep();
  double motors = 0.0, copper = 0.0;
  for (int j = 0; j < g1_joint_count; ++j) {
    const double tau = f[static_cast<std::size_t>(_act[j])];
    const std::size_t k = static_cast<std::size_t>(_qvel[j]);
    motors += std::max(0.0, tau * 0.5 * (v0[k] + v1[k]));
    copper += _power_model.copper[j] * tau * tau;
  }
  _power = motors + copper + _power_model.idle;
  _energy.motors += h * motors;
  _energy.copper += h * copper;
  _energy.idle += h * _power_model.idle;
  _energy.time += h;
  v0 = std::move(v1);
}

void g1_walker::stand_gains() {
  // The legs' gains, from the policy's to walk_stand's as standing eases in, and the policy's
  // again at a wake. Held in the robot (its snapshot keeps them), set only when they change.
  const walk_stand &st = _ctl.stand_options();
  if (!st.enabled)
    return;
  const walk_servo &servo = g1_walk_policy::servo();
  const double s = _ctl.stand_blend();
  for (int j = 0; j < g1_leg_joint_count; ++j) {
    const double kp = (1.0 - s) * servo.kp[j] + s * st.kp[static_cast<std::size_t>(j % 6)];
    const double kd = (1.0 - s) * servo.kd[j] + s * st.kd[static_cast<std::size_t>(j % 6)];
    if (_robot.kp(_act[j]) != kp || _robot.kd(_act[j]) != kd)
      _robot.set_gains(_act[j], kp, kd);
  }
}

g1_joints g1_walker::rise() {
  const double dt = g1_walk_policy::control_period;
  const walk_observation o = observe();
  _rise_time += dt;
  const vec3 p = _robot.base_position(), v = _robot.base_velocity();
  const double ground = ground_at(p.x, p.y);
  const quat r = _robot.body_rotation(_torso);
  const bool up = std::isfinite(ground) && p.z - ground > kStandHeight &&
                  1.0 - 2.0 * (r.x * r.x + r.y * r.y) > kStandUpZ &&
                  std::sqrt(dot(v, v)) < kStandSpeed;
  _risen = up ? _risen + dt : 0.0;
  if (_risen < _getup_settle || !up)
    return _getup->act(o);
  // Up: the walking controller again, from its start, standing (in the stand mode) in the stance
  // the robot got up into, eased into from the get-up policy's last leg targets; with the command
  // it was given.
  _rising = false;
  _rise_time = _risen = 0.0;
  const vec3 target = _ctl.target();
  g1_legs legs{};
  for (int j = 0; j < g1_leg_joint_count; ++j) // the get-up policy drives the legs first, in order
    legs[j] = g1_walk_policy::servo().pose[j] +
              g1_getup_policy::action_scale * _getup->last_action()[static_cast<std::size_t>(j)];
  _ctl.reset_standing(o, legs);
  _ctl.set_command(target.x, target.y, target.z);
  return _ctl.control(o);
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
  // The feet, from the joints' forward kinematics: down within kFootDown of their standing height.
  const auto poses = g1_body_poses(_robot.base_position(), _robot.base_rotation(), o.q);
  for (int f = 0; f < 2; ++f) {
    const vec3 &p = poses[static_cast<std::size_t>(kFoot[f])].position;
    const double ground = ground_at(p.x, p.y);
    o.feet_down[static_cast<std::size_t>(f)] =
        std::isfinite(ground) && p.z - ground < _foot_rest[static_cast<std::size_t>(f)] + kFootDown;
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

void g1_walker::pose(const vec3 &pelvis, const quat &rotation, const g1_joints &q,
                     const vec3 &velocity, const vec3 &spin, const g1_joints *rates) {
  std::vector<double> x = _robot.qpos(); // the robot's, then the slots'
  x.resize(static_cast<std::size_t>(_robot.nq()));
  std::vector<double> v(static_cast<std::size_t>(_robot.nv()), 0.0);
  const std::size_t b = static_cast<std::size_t>(_robot.base_qpos()); // the pelvis's free joint
  const std::size_t bv = static_cast<std::size_t>(_robot.base_qvel());
  x[b] = pelvis.x, x[b + 1] = pelvis.y, x[b + 2] = pelvis.z;
  x[b + 3] = rotation.w, x[b + 4] = rotation.x, x[b + 5] = rotation.y, x[b + 6] = rotation.z;
  for (int i = 0; i < g1_joint_count; ++i)
    x[static_cast<std::size_t>(_qpos[i])] = q[i];
  v[bv] = velocity.x, v[bv + 1] = velocity.y, v[bv + 2] = velocity.z;
  // A free joint's angular velocity is in its body's frame: the world's SPIN turned by ROTATION's
  // conjugate (w, r): v + 2 r x (r x v + w v).
  const double n = std::sqrt(rotation.w * rotation.w + rotation.x * rotation.x +
                             rotation.y * rotation.y + rotation.z * rotation.z);
  if (n > 0.0) {
    const double w = rotation.w / n, rx = -rotation.x / n, ry = -rotation.y / n,
                 rz = -rotation.z / n;
    const double cx = ry * spin.z - rz * spin.y + w * spin.x,
                 cy = rz * spin.x - rx * spin.z + w * spin.y,
                 cz = rx * spin.y - ry * spin.x + w * spin.z;
    v[bv + 3] = spin.x + 2.0 * (ry * cz - rz * cy);
    v[bv + 4] = spin.y + 2.0 * (rz * cx - rx * cz);
    v[bv + 5] = spin.z + 2.0 * (rx * cy - ry * cx);
  }
  if (rates)
    for (int i = 0; i < g1_joint_count; ++i)
      v[static_cast<std::size_t>(_qvel[i])] = (*rates)[i];
  _robot.set_state(x, v);
}

vec3 g1_walker::pelvis_position() const { return _robot.base_position(); }
quat g1_walker::pelvis_rotation() const { return _robot.base_rotation(); }
double g1_walker::time() const { return _robot.time(); }

g1_walker::snapshot g1_walker::save() const {
  return {_robot.save(), _ctl, _steps, _energy, _power, _getup, _rising, _rise_time, _risen};
}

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
  if (_getup) { // only with a get-up network, so other walkers' digests are as before
    mix(&_rising, sizeof _rising);
    mix(&_rise_time, sizeof _rise_time);
    mix(&_risen, sizeof _risen);
    h = _getup->digest(h);
  }
  return _ctl.digest(h);
}

void g1_walker::restore(const snapshot &s) {
  _robot.restore(s.robot);
  _ctl = s.controller;
  _steps = s.steps;
  _energy = s.energy;
  _power = s.power;
  if (_getup && s.getup && &_getup->network() == &s.getup->network())
    _getup = s.getup;
  _rising = _getup && s.rising;
  _rise_time = _rising ? s.rise_time : 0.0;
  _risen = _rising ? s.risen : 0.0;
}

} // namespace physics
} // namespace cvc

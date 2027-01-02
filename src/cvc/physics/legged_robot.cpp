/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics::legged_robot (legged_robot.h): a legged controller on a mujoco_robot, with timed
// pushes, foot contacts and energy books.

#include <algorithm>
#include <cmath>
#include <cvc/core/exception.h>
#include <cvc/geometry/height_field.h>
#include <cvc/physics/go2_gait.h>
#include <cvc/physics/legged_robot.h>
#include <limits>
#include <map>
#include <string>

namespace cvc {
namespace physics {

namespace {

constexpr double kGravity = 9.80665;
constexpr double kFallHeight = 0.12; // m: the Go2's base lying on the ground is under this
constexpr double kFallUpZ = 0.5;     // cos 60 degrees

// The Go2's copper loss (docs/MUJOCO.md, "Energy: what the Go2 draws"). A Go2 joint motor, as
// Simplexity measured one (2025 teardown): 0.44 ohm line to line in delta (0.22 ohm per phase of
// the equivalent star) and a back-EMF of 0.22 V (line, RMS) per rad/s, so 0.269 N m per amp of
// phase current at the rotor and a copper loss of (3/2) R I^2 = 4.55 W / (N m)^2 there; behind its
// 6.22 planetary (1 + 47/9), 0.117 W / (N m)^2 at the joint. The knee has the same motor behind a
// further 45.43 / 23.7 = 1.92 linkage (the Menagerie's force ranges), so 0.032.
constexpr double kRphase = 0.22;                         // ohm, star equivalent
constexpr double kKeLine = 0.22;                         // V (line, RMS) s / rad
const double kKt = 1.5 * kKeLine * std::sqrt(2.0 / 3.0); // N m / A (peak), at the rotor
constexpr double kGear = 1.0 + 47.0 / 9.0;
constexpr double kKnee = 45.43 / 23.7;
// The idle draw: the computers, sensors and drives. Fitted (docs/MUJOCO.md): under the stand-in, an
// hour split between standing (motors 7.2 W) and trotting at 0.5 m/s (63.8 W) draws the 236.8 Wh
// battery flat in 1.5 h, the middle of Unitree's "about 1-2 h". A real Go2's motors may draw more
// under its own controller, which would leave less for this.
constexpr double kIdle = 122.0; // W

mujoco_robot_options robot_options(const legged_robot_options &o, const legged_controller &c) {
  if (!legged_robot::available())
    throw cvc::unsupported_exception("cvc::physics::legged_robot: this libcvc was built without "
                                     "MuJoCo (CVC_WITH_MUJOCO)");
  const legged_servo &s = c.servo();
  const std::size_t n = c.joints().size();
  const auto at = [n](const std::vector<double> &v, std::size_t i, const char *what) {
    if (v.empty())
      return std::numeric_limits<double>::quiet_NaN();
    if (v.size() != n)
      throw cvc::physics_error(std::string("legged_robot: the controller's ") + what + " has " +
                               std::to_string(v.size()) + " numbers for " + std::to_string(n) +
                               " joints");
    return v[i];
  };
  mujoco_robot_options r;
  r.model = o.model;
  r.terrain = o.terrain;
  r.floor = o.floor;
  r.floor_height = o.floor_height;
  r.timestep = o.timestep;
  r.energy = o.energy;
  r.keyframe = ""; // the model's qpos0, every controlled joint at the stand pose
  r.x = o.x;
  r.y = o.y;
  r.yaw = o.yaw;
  r.align_to_terrain = false; // level, as it stands
  r.rest_on_terrain = true;   // feet on the ground, not dropped onto it
  r.mode = s.mode;
  r.clamp_targets = s.clamp_targets;
  r.contact_slots = o.contact_slots;
  for (std::size_t i = 0; i < n; ++i) {
    mujoco_joint_setting j;
    j.joint = c.joints()[i];
    j.angle = at(s.pose, i, "stand pose");
    j.armature = at(s.armature, i, "armature");
    j.damping = at(s.damping, i, "damping");
    j.frictionloss = at(s.frictionloss, i, "frictionloss");
    if (s.mode == actuator_mode::position) {
      j.kp = at(s.kp, i, "kp");
      j.kd = at(s.kd, i, "kd");
    }
    r.joints.push_back(j);
  }
  return r;
}

std::shared_ptr<const legged_controller> controller_of(const legged_robot_options &o) {
  return o.controller ? o.controller : std::make_shared<go2_gait_controller>();
}

std::uint64_t mix(std::uint64_t h, const void *data, std::size_t n) {
  const unsigned char *p = static_cast<const unsigned char *>(data);
  for (std::size_t i = 0; i < n; ++i) {
    h ^= p[i];
    h *= 1099511628211ull;
  }
  return h;
}

vec3 cross(const vec3 &a, const vec3 &b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

// v turned by q (w, x, y, z), and by its inverse.
vec3 rotate(const quat &q, const vec3 &v) {
  const vec3 u{q.x, q.y, q.z};
  const vec3 t = cross(u, v) * 2.0;
  return v + t * q.w + cross(u, t);
}
vec3 rotate_inverse(const quat &q, const vec3 &v) { return rotate({q.w, -q.x, -q.y, -q.z}, v); }

} // namespace

legged_power_model go2_power_model() {
  const double hip = 1.5 * kRphase / (kKt * kKt) / (kGear * kGear);
  const double knee = hip / (kKnee * kKnee);
  legged_power_model m;
  m.idle = kIdle;
  for (int l = 0; l < go2_leg_count; ++l)
    m.copper.insert(m.copper.end(), {hip, hip, knee});
  return m;
}

bool legged_robot::available() { return mujoco_robot::available(); }

legged_robot::legged_robot(const legged_robot_options &o)
    : _robot(robot_options(o, *controller_of(o))), _ctl(controller_of(o)->clone()),
      _terrain(o.terrain), _floor_height(o.terrain ? 0.0 : o.floor_height), _power_model(o.power) {
  const std::vector<std::string> &names = _ctl->joints();
  const std::size_t n = names.size();
  for (const std::string &name : names) {
    const int j = _robot.joint(name);
    int a = -1;
    for (int i = 0; i < _robot.actuators() && j >= 0; ++i)
      if (_robot.actuator_joint(i) == j)
        a = i;
    if (a < 0)
      throw cvc::physics_error("legged_robot: " + o.model + " has no actuator on a joint '" + name +
                               "' (the controller " + _ctl->name() + " drives it)");
    _act.push_back(a);
    _qpos.push_back(_robot.actuator_qpos(a));
    _qvel.push_back(_robot.actuator_qvel(a));
    _kp.push_back(_robot.kp(a));
    _kd.push_back(_robot.kd(a));
  }
  _base = _robot.body(o.base);
  if (_base < 0)
    throw cvc::physics_error("legged_robot: " + o.model + " has no base body '" + o.base + "'");
  const vec3 d = _robot.base_position() - _robot.body_position(_base);
  if (std::sqrt(dot(d, d)) > 1e-9)
    throw cvc::physics_error("legged_robot: " + o.model + ": the free joint is not on '" + o.base +
                             "'");
  for (const std::string &f : o.feet) {
    const int g = _robot.geom(f);
    if (g < 0)
      throw cvc::physics_error("legged_robot: " + o.model + " has no foot geom '" + f + "'");
    _feet.push_back(g);
  }
  const double ratio = _ctl->control_period() / _robot.timestep();
  _substeps = static_cast<int>(std::lround(ratio));
  if (_substeps < 1 || std::fabs(ratio - _substeps) > 1e-6)
    throw cvc::physics_error("legged_robot: the controller's period (" +
                             std::to_string(_ctl->control_period()) +
                             " s) is not a whole number of the model's steps (" +
                             std::to_string(_robot.timestep()) + " s)");
  if (!_power_model.copper.empty() && _power_model.copper.size() != n)
    throw cvc::physics_error("legged_robot: the power model has copper for " +
                             std::to_string(_power_model.copper.size()) +
                             " joints, the controller " + std::to_string(n));
  bool power_ok = std::isfinite(_power_model.idle) && _power_model.idle >= 0.0;
  for (const double b : _power_model.copper)
    power_ok = power_ok && std::isfinite(b) && b >= 0.0;
  if (!power_ok)
    throw cvc::physics_error("legged_robot: the power model's numbers must be finite and >= 0");
  _ctl->reset();
  _u = _ctl->servo().pose;
  if (_ctl->servo().mode == actuator_mode::torque)
    _u.assign(n, 0.0);
}

double legged_robot::mass() const { return _robot.mass(); }

void legged_robot::reset(double x, double y, double yaw) {
  _robot.reset(x, y, yaw);
  _ctl->reset();
  _drive = drive::controller;
  _steps = 0;
  _pushes.clear();
  _energy = {};
  _power = 0.0;
  _distance = 0.0;
  _u = _ctl->servo().pose;
  if (_ctl->servo().mode == actuator_mode::torque)
    _u.assign(_act.size(), 0.0);
}

vec3 legged_robot::set_command(double vx, double vy, double wz) {
  use_controller();
  return _ctl->set_command(vx, vy, wz);
}

void legged_robot::set_modes(actuator_mode m) {
  for (std::size_t i = 0; i < _act.size(); ++i)
    if (_robot.mode(_act[i]) != m)
      _robot.set_mode(_act[i], m);
}

void legged_robot::set_joint_targets(const std::vector<double> &q) {
  if (q.size() != _act.size())
    throw cvc::physics_error("legged_robot::set_joint_targets: " + std::to_string(q.size()) +
                             " targets for " + std::to_string(_act.size()) + " joints");
  if (_drive != drive::targets) {
    set_modes(actuator_mode::position);
    for (std::size_t i = 0; i < _act.size(); ++i)
      _robot.set_gains(_act[i], _kp[i], _kd[i]);
  }
  _drive = drive::targets;
  _u = q;
  for (std::size_t i = 0; i < _act.size(); ++i)
    _robot.command(_act[i], q[i]);
}

void legged_robot::set_joint_torques(const std::vector<double> &tau) {
  if (tau.size() != _act.size())
    throw cvc::physics_error("legged_robot::set_joint_torques: " + std::to_string(tau.size()) +
                             " torques for " + std::to_string(_act.size()) + " joints");
  set_modes(actuator_mode::torque);
  _drive = drive::torques;
  _u = tau;
  for (std::size_t i = 0; i < _act.size(); ++i)
    _robot.command(_act[i], tau[i]);
}

void legged_robot::set_joint_gains(const std::vector<double> &kp, const std::vector<double> &kd) {
  const std::size_t n = _act.size();
  const auto each = [n](const std::vector<double> &v, std::size_t i) {
    if (v.size() == 1)
      return v[0];
    if (v.size() != n)
      throw cvc::physics_error("legged_robot::set_joint_gains: one gain for all, or one per joint");
    return v[i];
  };
  for (std::size_t i = 0; i < n; ++i) {
    const double p = each(kp, i), d = each(kd, i);
    if (!std::isfinite(p) || !std::isfinite(d) || p < 0.0 || d < 0.0)
      throw cvc::physics_error("legged_robot::set_joint_gains: gains must be finite and >= 0");
    _robot.set_gains(_act[i], p, d);
  }
}

void legged_robot::use_controller() {
  if (_drive == drive::controller)
    return;
  const legged_servo &s = _ctl->servo();
  set_modes(s.mode);
  if (s.mode == actuator_mode::position)
    for (std::size_t i = 0; i < _act.size(); ++i)
      _robot.set_gains(_act[i], _kp[i], _kd[i]);
  _drive = drive::controller;
  // The controller commands at the start of its next period; until then its servos hold.
  if (s.mode == actuator_mode::position)
    _robot.hold();
}

void legged_robot::push(int body, const vec3 &force, const vec3 &torque, double duration) {
  if (body < 0 || body >= _robot.bodies())
    throw cvc::physics_error("legged_robot::push: no body " + std::to_string(body));
  if (!std::isfinite(force.x) || !std::isfinite(force.y) || !std::isfinite(force.z) ||
      !std::isfinite(torque.x) || !std::isfinite(torque.y) || !std::isfinite(torque.z) ||
      std::isnan(duration))
    throw cvc::physics_error("legged_robot::push: a push must be finite");
  snapshot::timed_push p;
  p.body = body;
  p.force = force;
  p.torque = torque;
  if (duration > 0.0) {
    const std::int64_t n = std::max<std::int64_t>(1, std::llround(duration / _robot.timestep()));
    p.until = _steps + n;
  }
  _pushes.push_back(p);
}

void legged_robot::push_at(int body, const vec3 &force, const vec3 &point, double duration) {
  push(body, force, {}, duration);
  if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) {
    _pushes.pop_back();
    throw cvc::physics_error("legged_robot::push_at: the point must be finite");
  }
  // The point is the body's: kept in its frame, so the moment follows it as it moves.
  const vec3 r = point - _robot.body_position(body);
  _pushes.back().at_point = true;
  _pushes.back().local = rotate_inverse(_robot.body_rotation(body), r);
}

void legged_robot::clear_pushes() {
  _pushes.clear();
  _robot.clear_wrenches();
}

vec3 legged_robot::push_force() const {
  vec3 f;
  for (const snapshot::timed_push &p : _pushes)
    if (p.until < 0 || _steps < p.until)
      f = f + p.force;
  return f;
}

void legged_robot::apply_pushes() {
  _pushes.erase(std::remove_if(_pushes.begin(), _pushes.end(),
                               [this](const snapshot::timed_push &p) {
                                 return p.until >= 0 && _steps >= p.until;
                               }),
                _pushes.end());
  _robot.clear_wrenches();
  std::map<int, std::pair<vec3, vec3>> by;
  for (const snapshot::timed_push &p : _pushes) {
    auto &w = by[p.body];
    w.first = w.first + p.force;
    w.second = w.second + p.torque;
    if (p.at_point) { // the force's moment about the centre of mass, where the point is now
      const vec3 at = _robot.body_position(p.body) + rotate(_robot.body_rotation(p.body), p.local);
      w.second = w.second + cross(at - _robot.body_com(p.body), p.force);
    }
  }
  for (const auto &kv : by)
    _robot.apply_wrench(kv.first, kv.second.first, kv.second.second);
}

void legged_robot::step() { advance(_substeps - static_cast<int>(_steps % _substeps)); }

void legged_robot::step(int periods) {
  for (int i = 0; i < periods; ++i)
    step();
}

void legged_robot::advance(int steps) {
  if (steps <= 0)
    return;
  std::vector<double> v0 = _robot.qvel();
  for (int i = 0; i < steps; ++i) {
    if (_steps % _substeps == 0 && _drive == drive::controller) {
      _u = _ctl->control(observe());
      for (std::size_t j = 0; j < _act.size(); ++j)
        _robot.command(_act[j], _u[j]);
    }
    if (!_pushes.empty())
      apply_pushes();
    _robot.step();
    ++_steps;
    book_step(v0);
  }
}

void legged_robot::book_step(std::vector<double> &v0) {
  std::vector<double> v1 = _robot.qvel();
  const std::vector<double> f = _robot.actuator_forces();
  const double h = _robot.timestep();
  double motors = 0.0, copper = 0.0;
  for (std::size_t j = 0; j < _act.size(); ++j) {
    const double tau = f[static_cast<std::size_t>(_act[j])];
    const std::size_t k = static_cast<std::size_t>(_qvel[j]);
    motors += std::max(0.0, tau * 0.5 * (v0[k] + v1[k]));
    if (!_power_model.copper.empty())
      copper += _power_model.copper[j] * tau * tau;
  }
  _power = motors + copper + _power_model.idle;
  _energy.motors += h * motors;
  _energy.copper += h * copper;
  _energy.idle += h * _power_model.idle;
  _energy.time += h;
  // The base's path over the ground: its horizontal speed over the step (the free joint's first
  // three qvel are its linear velocity, world axes).
  _distance += h * 0.5 * (std::hypot(v0[0], v0[1]) + std::hypot(v1[0], v1[1]));
  v0 = std::move(v1);
}

double legged_robot::time() const { return _robot.time(); }

legged_observation legged_robot::observe() const {
  legged_observation o;
  o.base_position = _robot.base_position();
  o.base_rotation = _robot.base_rotation();
  o.base_velocity = _robot.base_velocity();
  o.base_spin = _robot.base_spin();
  const std::vector<double> q = _robot.qpos(), v = _robot.qvel();
  o.q.resize(_act.size());
  o.dq.resize(_act.size());
  for (std::size_t i = 0; i < _act.size(); ++i) {
    o.q[i] = q[static_cast<std::size_t>(_qpos[i])];
    o.dq[i] = v[static_cast<std::size_t>(_qvel[i])];
  }
  for (const legged_foot &f : feet())
    o.feet_down.push_back(f.down ? 1 : 0);
  o.time = static_cast<double>(_steps) * _robot.timestep();
  o.ground = [this](double x, double y) { return ground_at(x, y); };
  return o;
}

vec3 legged_robot::base_position() const { return _robot.base_position(); }
quat legged_robot::base_rotation() const { return _robot.base_rotation(); }
vec3 legged_robot::base_velocity() const { return _robot.base_velocity(); }
vec3 legged_robot::base_spin() const { return _robot.base_spin(); }

double legged_robot::heading() const {
  legged_observation o;
  o.base_rotation = _robot.base_rotation();
  return legged_heading(o);
}

vec3 legged_robot::heading_velocity() const {
  legged_observation o;
  o.base_rotation = _robot.base_rotation();
  o.base_velocity = _robot.base_velocity();
  o.base_spin = _robot.base_spin();
  return legged_heading_velocity(o);
}

double legged_robot::ground_at(double x, double y) const {
  return _terrain ? _terrain->height(x, y) : _floor_height;
}

double legged_robot::base_height() const {
  const vec3 p = _robot.base_position();
  return p.z - ground_at(p.x, p.y);
}

double legged_robot::up_z() const { return _robot.base_up_z(); }

std::vector<double> legged_robot::joint_angles() const {
  const std::vector<double> q = _robot.qpos();
  std::vector<double> out(_act.size());
  for (std::size_t i = 0; i < _act.size(); ++i)
    out[i] = q[static_cast<std::size_t>(_qpos[i])];
  return out;
}

std::vector<double> legged_robot::joint_speeds() const {
  const std::vector<double> v = _robot.qvel();
  std::vector<double> out(_act.size());
  for (std::size_t i = 0; i < _act.size(); ++i)
    out[i] = v[static_cast<std::size_t>(_qvel[i])];
  return out;
}

std::vector<double> legged_robot::joint_torques() const {
  const std::vector<double> f = _robot.actuator_forces();
  std::vector<double> out(_act.size(), 0.0);
  if (f.empty())
    return out;
  for (std::size_t i = 0; i < _act.size(); ++i)
    out[i] = f[static_cast<std::size_t>(_act[i])];
  return out;
}

// The robot's own bodies are 1 .. bodies() - contact_slots() - 1: the world body (0, the ground's
// geoms) comes first and the contact slots' bodies last (mujoco_robot.h).
bool legged_robot::own_body(int b) const {
  return b > 0 && b < _robot.bodies() - _robot.contact_slots();
}

std::vector<legged_foot> legged_robot::feet() const {
  std::vector<legged_foot> out(_feet.size());
  const std::vector<mujoco_contact> cs = _robot.contacts();
  for (std::size_t k = 0; k < _feet.size(); ++k) {
    const int g = _feet[k];
    legged_foot &f = out[k];
    f.position = _robot.geom_position(g);
    for (const mujoco_contact &c : cs) {
      // What holds it up: the ground (the world body's geoms, the terrain or the floor), or a
      // contact slot's body (a crate or a step it stands on); not another part of the robot.
      if (c.geom[1] == g && !own_body(c.body[0]))
        f.force = f.force + c.force;
      else if (c.geom[0] == g && !own_body(c.body[1]))
        f.force = f.force - c.force;
    }
    f.down = f.force.z > 0.0;
  }
  return out;
}

int legged_robot::body_contacts() const {
  int n = 0;
  for (const mujoco_contact &c : _robot.contacts()) {
    // The ground and one of the robot's parts (a contact slot's body on the ground is not one).
    const bool g0 = c.body[0] == 0, g1 = c.body[1] == 0;
    if (g0 == g1 || !own_body(g0 ? c.body[1] : c.body[0]))
      continue;
    const int other = g0 ? c.geom[1] : c.geom[0];
    if (std::find(_feet.begin(), _feet.end(), other) == _feet.end())
      ++n;
  }
  return n;
}

int legged_robot::trunk_contacts() const {
  int n = 0;
  for (const mujoco_contact &c : _robot.contacts()) {
    const bool g0 = c.body[0] == 0, g1 = c.body[1] == 0;
    if (g0 == g1)
      continue;
    const int b = g0 ? c.body[1] : c.body[0];
    if (own_body(b) && (b == _base || _robot.body_parent(b) == _base))
      ++n;
  }
  return n;
}

bool legged_robot::fallen() const {
  const double h = base_height();
  return !std::isfinite(h) || h < kFallHeight || up_z() < kFallUpZ || trunk_contacts() > 0;
}

double legged_robot::cost_of_transport() const {
  if (!(_distance > 0.0))
    return std::numeric_limits<double>::infinity();
  return _energy.total() / (mass() * kGravity * _distance);
}

legged_robot::snapshot legged_robot::save() const {
  snapshot s;
  s.robot = _robot.save();
  s.controller = std::shared_ptr<const legged_controller>(_ctl->clone());
  s.steps = _steps;
  s.energy = _energy;
  s.power = _power;
  s.distance = _distance;
  s.driving = _drive;
  s.u = _u;
  s.kp = _kp;
  s.kd = _kd;
  s.pushes = _pushes;
  return s;
}

void legged_robot::restore(const snapshot &s) {
  if (!s.controller || s.u.size() != _act.size())
    throw cvc::physics_error("legged_robot::restore: not this robot's snapshot");
  _robot.restore(s.robot);
  _ctl = s.controller->clone();
  _steps = s.steps;
  _energy = s.energy;
  _power = s.power;
  _distance = s.distance;
  _drive = s.driving;
  _u = s.u;
  _kp = s.kp;
  _kd = s.kd;
  _pushes = s.pushes;
}

std::uint64_t legged_robot::digest() const {
  const mujoco_snapshot s = _robot.save();
  std::uint64_t h = 14695981039346656037ull;
  h = mix(h, s.state.data(), s.state.size() * sizeof(double));
  h = mix(h, s.modes.data(), s.modes.size());
  h = mix(h, s.kp.data(), s.kp.size() * sizeof(double));
  h = mix(h, s.kd.data(), s.kd.size() * sizeof(double));
  h = mix(h, &_steps, sizeof _steps);
  const unsigned char d = static_cast<unsigned char>(_drive);
  h = mix(h, &d, 1);
  h = mix(h, _u.data(), _u.size() * sizeof(double));
  for (const snapshot::timed_push &p : _pushes) {
    h = mix(h, &p.body, sizeof p.body);
    h = mix(h, &p.force, sizeof p.force);
    h = mix(h, &p.torque, sizeof p.torque);
    h = mix(h, &p.until, sizeof p.until);
    const unsigned char at = p.at_point ? 1 : 0;
    h = mix(h, &at, 1);
    h = mix(h, &p.local, sizeof p.local);
  }
  return _ctl->digest(h);
}

} // namespace physics
} // namespace cvc

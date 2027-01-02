/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics::legged_plant (legged_plant.h): nav's agents as legged robots.

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cvc/core/exception.h>
#include <cvc/physics/legged_plant.h>
#include <string>

namespace cvc {
namespace physics {

namespace {

using dim = cvc::world_units::dimension;

vec3 cross3(const vec3 &a, const vec3 &b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

vec3 turn(const quat &q, const vec3 &v) {
  const vec3 u{q.x, q.y, q.z};
  const vec3 t = cross3(u, v) * 2.0;
  return v + t * q.w + cross3(u, t);
}

double clamp(double v, double lo, double hi) { return std::min(std::max(v, lo), hi); }

double dot3(const vec3 &a, const vec3 &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

} // namespace

struct legged_plant::agent {
  std::unique_ptr<legged_robot> robot;
  float steer = 0.0f, accel = 0.0f;        // nav's command for the next tick (normalized)
  double steer_cmd = 0.0, accel_cmd = 0.0; // the last tick's, rad and m/s^2
  vec3 cmd;                                // the controller's command last tick
  double energy = 0.0;                     // J drawn last tick
  double a_lat = 0.0, a_lon = 0.0;         // m/s^2 over the last tick, heading frame
  double fallen_for = 0.0;                 // s
  int righted = 0;
};

legged_plant::legged_plant(legged_plant_options options)
    : _o(std::move(options)), _units(cvc::world_units::config{cvc::world_units::system::si,
                                                              _o.plant.metres_per_world_unit}) {
  if (!(_o.plant.metres_per_world_unit > 0.0) || !std::isfinite(_o.plant.metres_per_world_unit))
    throw cvc::physics_error("legged_plant: metres_per_world_unit must be finite and > 0");
  if (!(_o.wheelbase > 0.0) || !std::isfinite(_o.wheelbase))
    throw cvc::physics_error("legged_plant: the wheelbase must be finite and > 0");
  if (!(_o.max_steer > 0.0 && _o.max_steer < 1.5))
    throw cvc::physics_error("legged_plant: max_steer must be in (0, 1.5) rad");
  if (!(_o.accel > 0.0) || !(_o.a_lat > 0.0) || !(_o.steer_rate > 0.0))
    throw cvc::physics_error("legged_plant: accel, a_lat and steer_rate must be > 0");
  if (!(_o.right_after >= 0.0))
    throw cvc::physics_error("legged_plant: right_after must be >= 0");
}

legged_plant::~legged_plant() = default;

std::string legged_plant::model_of(const legged_robot_options &o) {
  if (!o.model.empty())
    return o.model;
  if (const char *e = std::getenv("CVC_MUJOCO_MENAGERIE"))
    if (*e)
      return std::string(e) + "/unitree_go2/scene.xml";
  return std::string();
}

legged_plant::agent &legged_plant::at(int i) {
  if (i < 0 || i >= size())
    throw cvc::physics_error("legged_plant: no agent " + std::to_string(i));
  return *_agents[static_cast<std::size_t>(i)];
}

const legged_plant::agent &legged_plant::at(int i) const {
  if (i < 0 || i >= size())
    throw cvc::physics_error("legged_plant: no agent " + std::to_string(i));
  return *_agents[static_cast<std::size_t>(i)];
}

legged_robot &legged_plant::robot(int i) { return *at(i).robot; }
const legged_robot &legged_plant::robot(int i) const { return *at(i).robot; }
vec3 legged_plant::robot_command(int i) const { return at(i).cmd; }
int legged_plant::righted(int i) const { return at(i).righted; }

std::unique_ptr<legged_plant::agent> legged_plant::make(const cvc::nav::plant_state &start) const {
  legged_robot_options ro = _o.robot;
  ro.model = model_of(_o.robot);
  if (ro.model.empty())
    throw cvc::physics_error("legged_plant: no robot model (options.robot.model, or the "
                             "CVC_MUJOCO_MENAGERIE directory)");
  const cvc::world_units::xyz p = _units.normalized_point_to_si(start.x, start.y, 0.0, _frame);
  ro.x = p.x;
  ro.y = p.y;
  ro.yaw = start.heading;
  if (!ro.terrain)
    ro.floor_height = _o.plant.ground_z;
  auto a = std::make_unique<agent>();
  a->robot = std::make_unique<legged_robot>(ro);
  const double h = a->robot->robot().timestep();
  const double k = _dt / h;
  if (std::lround(k) < 1 || std::fabs(k - static_cast<double>(std::lround(k))) > 1e-6)
    throw cvc::physics_error("legged_plant: nav's tick must be a whole number of the robot's "
                             "MuJoCo steps");
  return a;
}

void legged_plant::attach(int n, const cvc::nav::plant_state *start,
                          const cvc::world_units::normalized_frame &frame, double dt) {
  frame.validate();
  if (n < 0 || (n > 0 && !start))
    throw cvc::physics_error("legged_plant::attach: needs n >= 0 starts");
  if (!(dt > 0.0))
    throw cvc::physics_error("legged_plant::attach: the tick must be > 0");
  if (!legged_robot::available())
    throw cvc::unsupported_exception("legged_plant: this build has no MuJoCo (CVC_WITH_MUJOCO)");
  _frame = frame;
  _dt = dt;
  _agents.clear();
  _agents.reserve(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i)
    _agents.push_back(make(start[i]));
  _steps =
      n > 0 ? static_cast<int>(std::lround(dt / _agents.front()->robot->robot().timestep())) : 1;
}

int legged_plant::add_vehicle(const cvc::nav::plant_state &start, int vehicle) {
  (void)vehicle; // one kind of robot
  if (!(_dt > 0.0))
    throw cvc::physics_error("legged_plant::add_vehicle: attach first");
  _agents.push_back(make(start));
  _steps = static_cast<int>(std::lround(_dt / _agents.back()->robot->robot().timestep()));
  return size() - 1;
}

void legged_plant::remove_vehicle(int i) {
  at(i);
  _agents.erase(_agents.begin() + i);
}

cvc::nav::plant_state legged_plant::state(int i) const {
  const agent &a = at(i);
  const legged_robot &r = *a.robot;
  const vec3 p = r.base_position();
  const cvc::world_units::xyz n = _units.si_point_to_normalized(p.x, p.y, 0.0, _frame);
  const quat q = r.base_rotation();
  const vec3 f = turn(q, {1.0, 0.0, 0.0}), l = turn(q, {0.0, 1.0, 0.0});
  cvc::nav::plant_state s;
  s.x = static_cast<float>(n.x);
  s.y = static_cast<float>(n.y);
  s.heading = static_cast<float>(r.heading());
  s.speed = static_cast<float>(_units.to_normalized(r.heading_velocity().x, dim::velocity, _frame));
  s.steer = static_cast<float>(a.steer_cmd);
  s.pitch = static_cast<float>(std::asin(clamp(f.z, -1.0, 1.0)));
  s.roll = static_cast<float>(std::asin(clamp(l.z, -1.0, 1.0)));
  return s;
}

cvc::nav::plant_limits legged_plant::limits(int i) const {
  const agent &a = at(i);
  auto len = [&](double m) {
    return static_cast<float>(_units.to_normalized(m, dim::length, _frame));
  };
  auto acc = [&](double v) {
    return static_cast<float>(_units.to_normalized(v, dim::acceleration, _frame));
  };
  cvc::nav::plant_limits l;
  l.wheelbase = len(_o.wheelbase);
  l.max_steer = static_cast<float>(_o.max_steer);
  l.steer_rate = static_cast<float>(_o.steer_rate);
  l.a_brake = acc(_o.plant.brake_margin * _o.accel);
  l.latency = static_cast<float>(_o.plant.latency);
  if (_o.plant.plan_with_vehicle) {
    l.a_max = acc(_o.plant.accel_margin * _o.accel);
    l.vmax = static_cast<float>(_units.to_normalized(
        std::max(0.0, a.robot->controller().command_max().x), dim::velocity, _frame));
    l.a_lat = acc(_o.a_lat);
    l.half_width = len(_o.half_width);
    l.front = len(_o.front);
    l.rear = len(_o.rear);
  }
  return l;
}

void legged_plant::command(int i, float steer, float accel) {
  agent &a = at(i);
  a.steer = steer;
  a.accel = accel;
}

void legged_plant::advance() {
  for (const std::unique_ptr<agent> &ap : _agents) {
    agent &a = *ap;
    legged_robot &r = *a.robot;
    const legged_controller &c = r.controller();
    const vec3 lo = c.command_min(), hi = c.command_max();
    a.steer_cmd = clamp(a.steer, -_o.max_steer, _o.max_steer);
    a.accel_cmd = _units.from_normalized(a.accel, dim::acceleration, _frame);
    const double v = clamp(a.cmd.x + a.accel_cmd * _dt, lo.x, hi.x);
    const double wz = clamp(v * std::tan(a.steer_cmd) / _o.wheelbase, lo.z, hi.z);
    a.cmd = r.set_command(v, 0.0, wz);
    const double e0 = r.energy().total();
    const vec3 v0 = r.base_velocity();
    bool broke = false;
    try {
      r.advance(_steps);
    } catch (const cvc::physics_error &) {
      broke = true; // MuJoCo found the state unusable: stand it up again below
    }
    a.energy = r.energy().total() - e0;
    const vec3 dv = (r.base_velocity() - v0) * (1.0 / _dt);
    const double h = r.heading();
    a.a_lon = dv.x * std::cos(h) + dv.y * std::sin(h);
    a.a_lat = -dv.x * std::sin(h) + dv.y * std::cos(h);
    a.fallen_for = !broke && r.fallen() ? a.fallen_for + _dt : 0.0;
    const bool down = _o.right_after > 0.0 && a.fallen_for >= _o.right_after - 1e-9;
    if (broke || down) { // stand it up where it lies (its energy books begin again)
      const vec3 p = r.base_position();
      r.reset(p.x, p.y, h);
      a.cmd = {};
      a.fallen_for = 0.0;
      ++a.righted;
    }
  }
}

double legged_plant::energy_step(int i) const { return at(i).energy; }

cvc::nav::plant_sample legged_plant::sample(int i) const {
  const agent &a = at(i);
  const legged_robot &r = *a.robot;
  const quat q = r.base_rotation();
  const vec3 f = turn(q, {1.0, 0.0, 0.0}), l = turn(q, {0.0, 1.0, 0.0});
  const vec3 hv = r.heading_velocity();
  cvc::nav::plant_sample s;
  s.vx = hv.x;
  s.vy = hv.y;
  s.r = hv.z;
  s.steer = a.steer_cmd;
  s.max_steer = _o.max_steer;
  s.steer_cmd = a.steer_cmd;
  s.accel_cmd = a.accel_cmd;
  s.grade = f.z;
  s.roll = l.z;
  s.up_z = r.up_z();
  s.a_lat = a.a_lat;
  s.a_lon = a.a_lon;
  s.roll_rate = dot3(r.base_spin(), f);
  const std::vector<legged_foot> feet = r.feet();
  const vec3 base = r.base_position();
  double left = 0.0, right = 0.0;
  s.wheels = static_cast<int>(feet.size());
  for (const legged_foot &ft : feet) {
    if (ft.down)
      ++s.wheels_down;
    const double load = std::max(0.0, ft.force.z);
    if (dot3(ft.position - base, l) > 0.0)
      left += load;
    else
      right += load;
  }
  s.ltr = left + right > 0.0 ? (left - right) / (left + right) : 0.0;
  // The robots touch nothing but the ground: no buildings, no other robots.
  s.measured = cvc::nav::plant_sample::has_attitude | cvc::nav::plant_sample::has_roll_rate |
               cvc::nav::plant_sample::has_ltr | cvc::nav::plant_sample::has_wheels_down;
  return s;
}

} // namespace physics
} // namespace cvc

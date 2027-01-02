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
#include <limits>
#include <set>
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

bool boxes_meet(const vec3 &alo, const vec3 &ahi, const vec3 &blo, const vec3 &bhi) {
  return !(ahi.x < blo.x || ahi.y < blo.y || ahi.z < blo.z || alo.x > bhi.x || alo.y > bhi.y ||
           alo.z > bhi.z);
}

// Two friction tables alike, NaN (the model's own) matching NaN.
bool same_table(const std::vector<double> &a, const std::vector<double> &b) {
  if (a.size() != b.size())
    return false;
  for (std::size_t i = 0; i < a.size(); ++i)
    if (!(a[i] == b[i] || (std::isnan(a[i]) && std::isnan(b[i]))))
      return false;
  return true;
}

// A static surface's bounding box.
void face_bounds(const static_face &f, vec3 &lo, vec3 &hi) {
  if (f.type == static_face::kind::triangle) {
    lo = {std::min({f.a.x, f.b.x, f.c.x}), std::min({f.a.y, f.b.y, f.c.y}),
          std::min({f.a.z, f.b.z, f.c.z})};
    hi = {std::max({f.a.x, f.b.x, f.c.x}), std::max({f.a.y, f.b.y, f.c.y}),
          std::max({f.a.z, f.b.z, f.c.z})};
    return;
  }
  const double e = f.type == static_face::kind::sphere
                       ? f.radius
                       : std::sqrt(dot3(f.half_extents, f.half_extents));
  lo = f.centre - vec3{e, e, e};
  hi = f.centre + vec3{e, e, e};
}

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
  // The tick under way: the energy and velocity it began with, whether MuJoCo failed in it (the
  // robot then stood again where that step began).
  double e0 = 0.0;
  vec3 v0;
  bool broke = false;
  // Contact: what earlier robots did to its links this world step (by body: impulse, moment about
  // the world's origin), to push them with as it steps; its touches this tick and last.
  std::map<int, std::pair<vec3, vec3>> queued;
  std::vector<mujoco_world_touch> touches, last_touches;
  std::set<std::uint32_t> on_statics; // the static bodies it touched on the last world step
  int statics = 0, last_statics = 0;
  // What it was set into (made, or stood up again), met again once it is out of it: the world's
  // bodies, the boxes it stood in among the statics, the other robots.
  std::set<std::uint32_t> ghosts;
  std::vector<std::pair<vec3, vec3>> ghost_boxes;
  std::set<const agent *> ghost_robots;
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
  if (_o.contact_slots < 0 || _o.contact_slots > 64)
    throw cvc::physics_error("legged_plant: contact_slots must be 0 to 64");
  if (_o.physics && !(_o.physics->config().fixed_dt > 0.0))
    throw cvc::physics_error("legged_plant: the world's fixed_dt must be > 0");
  for (double mu : _o.ground_friction)
    if (!(std::isnan(mu) || (mu >= 0.0 && std::isfinite(mu))))
      throw cvc::physics_error("legged_plant: a ground friction must be >= 0 and finite, or NaN");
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
const std::vector<mujoco_world_touch> &legged_plant::touches(int i) const {
  return at(i).last_touches;
}
int legged_plant::static_contacts_step(int i) const { return at(i).last_statics; }

bool legged_plant::slotted() const {
  return _o.contact_slots > 0 && (_o.physics || _o.robots_meet);
}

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
  ro.contact_slots = slotted() ? _o.contact_slots : 0;
  auto a = std::make_unique<agent>();
  a->robot = std::make_unique<legged_robot>(ro);
  const double h = a->robot->robot().timestep();
  const double k = _dt / h;
  if (std::lround(k) < 1 || std::fabs(k - static_cast<double>(std::lround(k))) > 1e-6)
    throw cvc::physics_error("legged_plant: nav's tick must be a whole number of the robot's "
                             "MuJoCo steps");
  return a;
}

void legged_plant::set_steps(double h) {
  _steps = static_cast<int>(std::lround(_dt / h));
  _nsub = 1;
  _per = _steps;
  if (!_o.physics)
    return;
  const double wdt = _o.physics->config().fixed_dt;
  const double per = wdt / h, nsub = _dt / wdt;
  if (std::lround(per) < 1 || std::fabs(per - static_cast<double>(std::lround(per))) > 1e-6)
    throw cvc::physics_error("legged_plant: the world's step must be a whole number of the "
                             "robots' MuJoCo steps");
  if (std::lround(nsub) < 1 || std::fabs(nsub - static_cast<double>(std::lround(nsub))) > 1e-6)
    throw cvc::physics_error("legged_plant: nav's tick must be a whole number of the world's "
                             "steps");
  _per = static_cast<int>(std::lround(per));
  _nsub = static_cast<int>(std::lround(nsub));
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
  _ticking = false;
  _agents.clear();
  _agents.reserve(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i)
    _agents.push_back(make(start[i]));
  if (n > 0)
    set_steps(_agents.front()->robot->robot().timestep());
  for (const std::unique_ptr<agent> &a : _agents)
    ghost_overlaps(*a, false);
}

int legged_plant::add_vehicle(const cvc::nav::plant_state &start, int vehicle) {
  (void)vehicle; // one kind of robot
  if (!(_dt > 0.0))
    throw cvc::physics_error("legged_plant::add_vehicle: attach first");
  _agents.push_back(make(start));
  set_steps(_agents.back()->robot->robot().timestep());
  ghost_overlaps(*_agents.back(), false);
  return size() - 1;
}

void legged_plant::remove_vehicle(int i) {
  const agent *gone = &at(i);
  for (const std::unique_ptr<agent> &a : _agents)
    a->ghost_robots.erase(gone);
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
  if (_o.physics && !_o.step_world) {
    // The host steps the world: end the tick its steps ran, begin the next.
    if (_ticking)
      end_tick();
    begin_tick();
    _ticking = true;
    return;
  }
  begin_tick();
  for (int k = 0; k < _nsub; ++k) {
    step_robots();
    if (_o.physics)
      _o.physics->step();
  }
  end_tick();
}

void legged_plant::before_world_step() {
  if (!_o.physics || _o.step_world)
    throw cvc::physics_error("legged_plant::before_world_step: the plant steps its own world "
                             "(options.step_world), or it has none");
  if (!_ticking) { // a world step before nav's first tick: the robots hold their commands
    begin_tick();
    _ticking = true;
  }
  step_robots();
}

void legged_plant::after_world_step() {
  if (!_o.physics || _o.step_world)
    throw cvc::physics_error("legged_plant::after_world_step: the plant steps its own world "
                             "(options.step_world), or it has none");
}

void legged_plant::world_gone() { _o.physics = nullptr; }

void legged_plant::begin_tick() {
  const bool friction = !_o.ground_friction.empty() || (_o.physics && !_o.terrain_surfaces.empty());
  for (const std::unique_ptr<agent> &ap : _agents) {
    agent &a = *ap;
    if (friction)
      ground_friction(a);
    legged_robot &r = *a.robot;
    const legged_controller &c = r.controller();
    const vec3 lo = c.command_min(), hi = c.command_max();
    a.steer_cmd = clamp(a.steer, -_o.max_steer, _o.max_steer);
    a.accel_cmd = _units.from_normalized(a.accel, dim::acceleration, _frame);
    const double v = clamp(a.cmd.x + a.accel_cmd * _dt, lo.x, hi.x);
    const double wz = clamp(v * std::tan(a.steer_cmd) / _o.wheelbase, lo.z, hi.z);
    a.cmd = r.set_command(v, 0.0, wz);
    a.e0 = r.energy().total();
    a.v0 = r.base_velocity();
    a.broke = false;
    a.touches.clear();
    a.statics = 0;
  }
}

void legged_plant::step_robots() {
  const bool slots = slotted();
  const double T = _per * (_agents.empty() ? 0.0 : _agents.front()->robot->robot().timestep());
  for (std::size_t i = 0; i < _agents.size(); ++i) {
    agent &a = *_agents[i];
    legged_robot &lr = *a.robot;
    mujoco_robot &r = lr.robot();
    // The world's bodies and surfaces near it, and the links of the robots that step after it
    // (as they are now, a world step behind it), into its slots.
    _links.clear();
    std::unique_ptr<mujoco_world_contact> c;
    if (slots) {
      c = _o.physics ? std::make_unique<mujoco_world_contact>(*_o.physics, r, _o.contact)
                     : std::make_unique<mujoco_world_contact>(r, _o.contact);
      world *w = _o.physics;
      vec3 lo, hi;
      r.bounds(lo, hi);
      if (w && !a.ghosts.empty()) { // a body it was set into is met again once it is out of it
        std::set<std::uint32_t> still;
        for (const outside_body &o : w->bodies_in(lo, hi))
          if (a.ghosts.count(o.id.value))
            still.insert(o.id.value);
        a.ghosts = std::move(still);
      }
      a.ghost_boxes.erase(std::remove_if(a.ghost_boxes.begin(), a.ghost_boxes.end(),
                                         [&](const std::pair<vec3, vec3> &g) {
                                           return !boxes_meet(lo, hi, g.first, g.second);
                                         }),
                          a.ghost_boxes.end());
      // A body that meets no moving bodies (a proxy) is not met, nor one it was set into.
      c->keep_body = [w, &a](const outside_body &o, mujoco_slot_candidate &) {
        return !a.ghosts.count(o.id.value) && w->meets_moving(o.id);
      };
      c->keep_static = [&a](const static_face &f) {
        if (a.ghost_boxes.empty())
          return true;
        vec3 flo, fhi;
        face_bounds(f, flo, fhi);
        for (const auto &g : a.ghost_boxes)
          if (boxes_meet(flo, fhi, g.first, g.second))
            return false;
        return true;
      };
      std::vector<mujoco_slot_candidate> found;
      c->gather(_per, found);
      if (_o.robots_meet && i + 1 < _agents.size()) {
        const vec3 v = r.base_velocity();
        for (std::size_t j = i + 1; j < _agents.size(); ++j) {
          agent &b = *_agents[j];
          const mujoco_robot &rb = b.robot->robot();
          vec3 blo, bhi;
          rb.bounds(blo, bhi);
          if (a.ghost_robots.count(&b) || b.ghost_robots.count(&a)) {
            if (boxes_meet(lo, hi, blo, bhi))
              continue; // set into each other: apart first
            a.ghost_robots.erase(&b);
            b.ghost_robots.erase(&a);
          }
          const vec3 d = rb.base_velocity() - v;
          const double sweep = std::sqrt(dot3(d, d)) * T + _o.contact.skin;
          if (hi.x + sweep < blo.x || hi.y + sweep < blo.y || hi.z + sweep < blo.z ||
              lo.x - sweep > bhi.x || lo.y - sweep > bhi.y || lo.z - sweep > bhi.z)
            continue; // too far apart to meet over the step
          mujoco_link_candidates(
              r, rb, true, _per, _o.contact.skin,
              [this, j](int body) {
                _links.push_back({static_cast<int>(j), body});
                return static_cast<int>(_links.size()) - 1;
              },
              found);
        }
      }
      c->seat(std::move(found));
    }
    // What the robots before it did to its links this world step, over its steps.
    for (const auto &q : a.queued) {
      const vec3 com = r.body_com(q.first), J = q.second.first;
      lr.push(q.first, J * (1.0 / T), (q.second.second - cross3(com, J)) * (1.0 / T), T);
    }
    a.queued.clear();
    const vec3 from = lr.base_position();
    const double heading = lr.heading();
    try {
      lr.advance(_per);
    } catch (const cvc::physics_error &) {
      // MuJoCo found the state unusable (a body set deep into it): it stands again where the step
      // began, the step's touches given nothing, and meets what it is set into once out of it.
      r.clear_slots();
      lr.reset(from.x, from.y, heading);
      a.broke = true;
      a.on_statics.clear();
      ghost_overlaps(a, true);
      continue;
    }
    if (!c)
      continue;
    std::set<std::uint32_t> on_statics;
    for (mujoco_world_touch t : c->give_back()) {
      if (t.tag >= 0 && t.tag < static_cast<int>(_links.size())) { // another robot's link
        const link_use &u = _links[static_cast<std::size_t>(t.tag)];
        agent &b = *_agents[static_cast<std::size_t>(u.agent)];
        std::pair<vec3, vec3> &q = b.queued[u.body];
        q.first = q.first + t.impulse;
        q.second = q.second + t.moment;
        mujoco_world_touch back = t; // the other robot's touch: the impulse on this one
        back.tag = static_cast<int>(i);
        back.impulse = t.impulse * -1.0;
        back.moment = t.moment * -1.0;
        b.touches.push_back(back);
        t.tag = u.agent;
      }
      if (t.face && t.body.valid()) {
        on_statics.insert(t.body.value);
        if (!a.on_statics.count(t.body.value))
          ++a.statics;
      }
      a.touches.push_back(t);
    }
    a.on_statics = std::move(on_statics);
  }
  _links.clear();
}

void legged_plant::ground_friction(agent &a) {
  mujoco_robot &m = a.robot->robot();
  std::vector<double> mu = _o.ground_friction;
  if (mu.empty() && _o.physics && !_o.terrain_surfaces.empty()) {
    const world &w = *_o.physics;
    const std::size_t count = w.material_count();
    if (count != _material_count) {
      _material_names.clear();
      for (std::size_t k = 0; k < count; ++k)
        _material_names.emplace(w.get_material(static_cast<material_id>(k)).name,
                                static_cast<material_id>(k));
      _material_count = count;
    }
    mu.assign(_o.terrain_surfaces.size(), std::numeric_limits<double>::quiet_NaN());
    for (std::size_t s = 0; s < _o.terrain_surfaces.size(); ++s) {
      if (_o.terrain_surfaces[s].empty())
        continue;
      const auto it = _material_names.find(_o.terrain_surfaces[s]);
      if (it != _material_names.end() && it->second != 0) // the default material: the model's
        mu[s] = w.get_material(it->second).friction;
    }
  }
  if (!same_table(mu, m.ground_friction()))
    m.set_ground_friction(mu);
}

void legged_plant::ghost_overlaps(agent &a, bool statics) {
  a.ghosts.clear();
  a.ghost_boxes.clear();
  a.ghost_robots.clear();
  for (const std::unique_ptr<agent> &b : _agents)
    b->ghost_robots.erase(&a);
  const mujoco_robot &m = a.robot->robot();
  if (m.contact_slots() <= 0)
    return;
  vec3 lo, hi;
  m.bounds(lo, hi);
  if (_o.physics) {
    if (statics) // the walls where it stands (a failed step's), until it is out of them
      a.ghost_boxes.emplace_back(lo, hi);
    for (const outside_body &o : _o.physics->bodies_in(lo, hi))
      a.ghosts.insert(o.id.value);
  }
  for (const std::unique_ptr<agent> &b : _agents) {
    if (b.get() == &a)
      continue;
    vec3 blo, bhi;
    b->robot->robot().bounds(blo, bhi);
    if (boxes_meet(lo, hi, blo, bhi))
      a.ghost_robots.insert(b.get());
  }
}

void legged_plant::end_tick() {
  for (const std::unique_ptr<agent> &ap : _agents) {
    agent &a = *ap;
    legged_robot &r = *a.robot;
    a.energy = a.broke ? 0.0 : r.energy().total() - a.e0;
    const vec3 dv = (r.base_velocity() - a.v0) * (1.0 / _dt);
    const double h = r.heading();
    a.a_lon = dv.x * std::cos(h) + dv.y * std::sin(h);
    a.a_lat = -dv.x * std::sin(h) + dv.y * std::cos(h);
    a.last_touches = std::move(a.touches);
    a.touches.clear();
    a.last_statics = a.statics;
    a.fallen_for = !a.broke && r.fallen() ? a.fallen_for + _dt : 0.0;
    const bool down = _o.right_after > 0.0 && a.fallen_for >= _o.right_after - 1e-9;
    if (a.broke || down) { // stood up where it lies (its energy books begin again)
      if (!a.broke) {
        const vec3 p = r.base_position();
        r.reset(p.x, p.y, h);
        a.on_statics.clear();
        ghost_overlaps(a, false);
      }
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
  // What it touched besides the ground is in touches() and static_contacts_step().
  s.measured = cvc::nav::plant_sample::has_attitude | cvc::nav::plant_sample::has_roll_rate |
               cvc::nav::plant_sample::has_ltr | cvc::nav::plant_sample::has_wheels_down;
  return s;
}

} // namespace physics
} // namespace cvc

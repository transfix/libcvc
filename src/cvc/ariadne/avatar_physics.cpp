/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.
*/

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cvc/ariadne/avatar_physics.h>
#include <cvc/core/exception.h>
#include <cvc/geometry/height_field.h>
#include <cvc/physics/flow_velocity.h>
#include <cvc/physics/g1_walker.h>
#include <cvc/physics/mujoco_contact.h>
#include <cvc/physics/world.h>
#include <cvc/physics/world_geometry.h> // add_world_geometry
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {

namespace {

namespace ph = cvc::physics;

ph::body_id bid(std::uint32_t v) {
  ph::body_id b;
  b.value = v;
  return b;
}

ph::quat yaw_quat(double yaw) {
  return ph::quat{std::cos(0.5 * yaw), 0.0, 0.0, std::sin(0.5 * yaw)};
}

// The world spin (rad/s) that turns A into B over DT seconds, the shorter way round.
ph::vec3 spin_between(const ph::quat &a, const ph::quat &b, double dt) {
  // d = b a*: the turn from A to B, in the world's frame.
  const double w = b.w * a.w + b.x * a.x + b.y * a.y + b.z * a.z;
  const double x = -b.w * a.x + b.x * a.w - b.y * a.z + b.z * a.y;
  const double y = -b.w * a.y + b.x * a.z + b.y * a.w - b.z * a.x;
  const double z = -b.w * a.z - b.x * a.y + b.y * a.x + b.z * a.w;
  const double s = std::sqrt(x * x + y * y + z * z);
  if (s < 1e-12 || dt <= 0.0)
    return {};
  const double angle = 2.0 * std::atan2(s, std::abs(w)), k = (w < 0.0 ? -1.0 : 1.0) / s;
  return ph::vec3{x * k, y * k, z * k} * (angle / dt);
}

// The yaw of a rotation about +Z (the only rotation an avatar is ever given).
double quat_yaw(const ph::quat &q) {
  return std::atan2(2.0 * (q.w * q.z + q.x * q.y), 1.0 - 2.0 * (q.y * q.y + q.z * q.z));
}

// (x, y) held to terrain T's extent, a hair inside: where a robot can stand (its MuJoCo ground
// ends there). Unchanged without one.
ph::vec3 on_terrain(const cvc::height_field *t, double x, double y) {
  if (t && t->rows() >= 2 && t->cols() >= 2) {
    constexpr double kIn = 1e-6;
    const double xa = t->x0(), xb = t->x0() + t->dx() * (t->cols() - 1);
    const double ya = t->y0(), yb = t->y0() + t->dy() * (t->rows() - 1);
    x = std::clamp(x, std::min(xa, xb) + kIn, std::max(xa, xb) - kIn);
    y = std::clamp(y, std::min(ya, yb) + kIn, std::max(ya, yb) - kIn);
  }
  return {x, y, 0.0};
}

// A robot's proxy stands this far over its feet (m), at most a quarter of the box: clear of the
// ground under it, and of a slope's rise across its width up to about 30 degrees.
constexpr double kProxyClearance = 0.15;
// A followed peer's joint blocks further apart than this (world ticks) give no rates.
constexpr std::uint64_t kPeerRateTicks = 30;
// The most one step's touch may change the robot's velocity by (m/s): a body set into another
// (a respawn) can be thrown out faster than any car hits.
constexpr double kMaxKick = 20.0;

// Contact slots (avatar_world::fill_slots): another robot's link is a candidate when it is within
// kSlotSkin of the robot's bounding box once each has moved over the drive's steps at its velocity
// (the world's bodies: mujoco_contact_options, the same skin).
constexpr double kSlotSkin = 0.05; // m

double length(const ph::vec3 &v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
ph::vec3 cross(const ph::vec3 &a, const ph::vec3 &b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
ph::quat qmul(const ph::quat &a, const ph::quat &b) {
  return {
      a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z, a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
      a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
}
ph::quat qconj(const ph::quat &q) { return {q.w, -q.x, -q.y, -q.z}; }
ph::vec3 qrot(const ph::quat &q, const ph::vec3 &v) {
  const ph::quat p = qmul(qmul(q, {0.0, v.x, v.y, v.z}), qconj(q));
  return {p.x, p.y, p.z};
}
// How far point p is from the box [lo, hi] (0 inside).
double box_distance(const ph::vec3 &lo, const ph::vec3 &hi, const ph::vec3 &p) {
  const double dx = std::max({lo.x - p.x, 0.0, p.x - hi.x});
  const double dy = std::max({lo.y - p.y, 0.0, p.y - hi.y});
  const double dz = std::max({lo.z - p.z, 0.0, p.z - hi.z});
  return std::sqrt(dx * dx + dy * dy + dz * dz);
}
bool boxes_meet(const ph::vec3 &alo, const ph::vec3 &ahi, const ph::vec3 &blo,
                const ph::vec3 &bhi) {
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

} // namespace

avatar_world::avatar_world(double fixed_dt, const avatar_body &body,
                           const avatar_energy_policy &energy)
    : _kind{body}, _energy(energy), _dt(fixed_dt) {
  ph::world_config cfg;
  cfg.backend = ph::backend::jolt;
  cfg.fixed_dt = fixed_dt;
  cfg.determinism = ph::determinism::cross_platform;
  cfg.contacts = ph::contact_reporting::none;
  cfg.collision_steps = 1;
  cfg.max_bodies = 4096;
  cfg.max_body_pairs = 8192;
  cfg.max_contact_constraints = 8192;
  cfg.temp_allocator_bytes = 4u << 20;
  _own = std::make_unique<ph::world>(cfg); // throws without a Jolt backend
  _world = _own.get();
  add_avatar_material();
}

avatar_world::avatar_world(const ph::world_config &cfg, const avatar_body &body,
                           const avatar_energy_policy &energy)
    : _kind{body}, _energy(energy), _dt(cfg.fixed_dt) {
  ph::world_config c = cfg;
  c.backend = ph::backend::jolt;
  _gravity = c.gravity;
  _own = std::make_unique<ph::world>(c); // throws without a Jolt backend
  _world = _own.get();
  add_avatar_material();
}

avatar_world::avatar_world(ph::world &shared, const avatar_body &body,
                           const avatar_energy_policy &energy)
    : _kind{body}, _energy(energy), _dt(shared.config().fixed_dt), _world(&shared) {
  _gravity = shared.config().gravity;
  // The avatars' material goes into a shared world with its first avatar (create_avatar): until
  // someone stands in it, the world is its owner's alone, its state (and state_hash) as without
  // this.
}

avatar_world::~avatar_world() = default;

void avatar_world::add_avatar_material() {
  // Frictionless: the drive is the avatar's grip on the floor (see the header), and a box dragged
  // across the floor with friction would tip and stutter.
  ph::material m;
  m.name = "avatar";
  m.friction = 0.0f;
  m.restitution = 0.0f;
  _avatar_material = _world->add_material(m);
  _has_material = true;
}

void avatar_world::release() {
  if (_own)
    return;
  for (const auto &kv : _avatars)
    _world->remove_body(bid(kv.second.id));
  _avatars.clear();
  for (const auto &kv : _obstacles)
    _world->remove_body(bid(kv.second.id));
  _obstacles.clear();
}

void avatar_world::move_to(ph::world &shared, const std::map<std::string, ph::body_state> &feet) {
  if (_own)
    throw std::logic_error("avatar_world::move_to: this world is its own, not a shared one");
  _world = &shared;
  _dt = shared.config().fixed_dt;
  _gravity = shared.config().gravity;
  _has_material = false; // added to the new world with the first avatar created in it
  for (auto &kv : _avatars) {
    const auto it = feet.find(kv.first);
    kv.second.id = create_body(kv.second, it != feet.end() ? it->second : ph::body_state{});
  }
  // The old world's bodies may be gone: an obstacle comes back at the origin until held again.
  for (auto &kv : _obstacles)
    kv.second.id = create_obstacle(kv.second.half_extents, ph::body_state{});
}

double avatar_displacement(const avatar_body &body, double mass) {
  const double box = body.width * body.width * body.height;
  if (!(box > 0.0) || !(body.density > 0.0) || !(mass > 0.0))
    return 1.0;
  return mass / body.density / box;
}

std::uint32_t avatar_world::create_avatar(const avatar_body &body, const ph::body_state &feet,
                                          bool dynamic, double mass) {
  if (!_has_material)
    add_avatar_material();
  ph::body_desc d;
  d.shape = ph::box{ph::vec3{0.5 * body.width, 0.5 * body.width, 0.5 * body.height}};
  d.motion = dynamic ? ph::motion_type::dynamic : ph::motion_type::kinematic;
  d.position = feet.position + ph::vec3{0.0, 0.0, 0.5 * body.height};
  d.rotation = feet.rotation;
  d.linear_velocity = feet.linear_velocity;
  d.material = static_cast<ph::material_id>(_avatar_material);
  d.mass = dynamic ? mass : 0.0;
  if (dynamic)
    d.displacement = avatar_displacement(body, mass);
  d.linear_damping = 0.0;
  d.angular_damping = 0.0;
  d.allow_sleeping = false; // an idle avatar must still be pushable and respond to its intent
  return _world->add_body(d).value;
}

std::uint32_t avatar_world::create_body(avatar &a, const ph::body_state &feet) {
  // A new body touches nothing yet (the ids it touched may be gone, or another body's now).
  a.touching.clear();
  a.touched = false;
  a.queued.clear();
  a.touches.clear();
  a.ghosts.clear();
  a.ghost_robots.clear();
  a.ghost_boxes.clear();
  const avatar_body &body = kind_of(a).body;
  if (!a.g1)
    return create_avatar(body, feet, a.dynamic, a.mass);
  if (!_has_material)
    add_avatar_material();
  // What touches a proxy is read from the world's contact events (read_touches): a world that
  // reports none (an avatar world's own, by default) reports them from its first robot on.
  if (_world->config().contacts == ph::contact_reporting::none) {
    ph::world_config cfg = _world->config();
    cfg.contacts = ph::contact_reporting::added_removed;
    _world->reconfigure(cfg);
  }
  const double c = std::min(kProxyClearance, 0.25 * body.height);
  ph::body_desc d;
  d.shape = ph::box{ph::vec3{0.5 * body.width, 0.5 * body.width, 0.5 * (body.height - c)}};
  d.motion = ph::motion_type::dynamic;
  d.position = feet.position + ph::vec3{0.0, 0.0, c + 0.5 * (body.height - c)};
  d.rotation = feet.rotation;
  d.linear_velocity = feet.linear_velocity;
  d.material = static_cast<ph::material_id>(_avatar_material);
  d.mass = a.g1->robot().mass();
  d.displacement = 0.0; // the water's pushes are not the robot's (it has no swimming)
  d.linear_damping = 0.0;
  d.angular_damping = 0.0;
  d.allow_sleeping = false;
  const ph::body_id id = _world->add_body(d);
  // A robot that meets the world in MuJoCo (its contact slots: the moving bodies and the static
  // ones' surfaces) leaves it to that: its proxy meets nothing.
  if (a.g1->robot().contact_slots() > 0) {
    _world->set_meets_moving(id, false);
    _world->set_meets_statics(id, false);
  }
  return id.value;
}

void avatar_world::set_statics(const std::vector<avatar_static> &statics) {
  if (!_own)
    throw std::logic_error("avatar_world::set_statics: a shared world's statics are its owner's");
  // Keep the avatars' states, clear the world, rebuild statics-then-avatars (creation order is
  // part of a deterministic Jolt run).
  std::map<std::string, ph::body_state> kept;
  for (const auto &kv : _avatars) {
    kept[kv.first] = state(kv.first);
    _world->remove_body(bid(kv.second.id));
  }
  std::map<std::uint64_t, ph::body_state> held;
  for (const auto &kv : _obstacles) {
    held[kv.first] = _world->state(bid(kv.second.id));
    _world->remove_body(bid(kv.second.id));
  }
  for (std::uint32_t id : _statics)
    _world->remove_body(bid(id));
  _statics.clear();
  _ground.clear();
  for (const ph::field_id f : _static_fields)
    _world->remove_field(f);
  _static_fields.clear();
  for (const avatar_static &s : statics) {
    if (s.type == avatar_static::kind::geometry) {
      if (!s.geometry)
        continue;
      const ph::world_bodies made = ph::add_world_geometry(*_world, *s.geometry);
      for (const auto &b : made.bodies) {
        _statics.push_back(b.second.value);
        if (s.ground) // its terrain, as SceneWorld marks a node's colliders
          for (const cvc::world::geometry_item &it : s.geometry->items())
            if (it.name == b.first && it.height_field()) {
              _ground.push_back(b.second);
              break;
            }
      }
      for (const auto &f : made.fields)
        _static_fields.push_back(f.second);
      continue;
    }
    ph::body_desc d;
    if (s.type == avatar_static::kind::body) {
      if (!s.body)
        continue;
      d = *s.body; // its shape and pose; its material is another world's id
      d.material = ph::body_desc{}.material;
      if (s.material) {
        // Its surface as its world has it, added to this one once (OW5h).
        const ph::material &m = *s.material;
        const auto same = [&m](const std::pair<ph::material, ph::material_id> &x) {
          return x.first.name == m.name && x.first.friction == m.friction &&
                 x.first.restitution == m.restitution &&
                 x.first.rolling_resistance == m.rolling_resistance &&
                 x.first.nav_material == m.nav_material && x.first.wet_friction == m.wet_friction;
        };
        const auto it = std::find_if(_static_materials.begin(), _static_materials.end(), same);
        if (it != _static_materials.end()) {
          d.material = it->second;
        } else {
          d.material = _world->add_material(m);
          _static_materials.emplace_back(m, d.material);
        }
      }
      d.linear_velocity = d.angular_velocity = ph::vec3{0.0, 0.0, 0.0};
    } else {
      if (s.type == avatar_static::kind::sphere)
        d.shape = ph::sphere{s.radius};
      else
        d.shape = ph::box{s.half_extents};
      d.position = s.center;
      d.rotation = s.rotation;
    }
    d.motion = ph::motion_type::static_;
    const ph::body_id made = _world->add_body(d);
    _statics.push_back(made.value);
    if (s.ground)
      _ground.push_back(made);
  }
  for (auto &kv : _avatars)
    kv.second.id = create_body(kv.second, kept[kv.first]);
  for (auto &kv : _obstacles)
    kv.second.id = create_obstacle(kv.second.half_extents, held[kv.first]);
}

void avatar_world::recreate_avatars(const std::map<std::string, ph::body_state> &feet) {
  for (const auto &kv : _avatars)
    _world->remove_body(bid(kv.second.id));
  for (auto &kv : _avatars)
    kv.second.id = create_body(kv.second, feet.at(kv.first));
}

void avatar_world::set_body(const avatar_body &body) {
  if (body == _kind.body)
    return;
  // The feet under the old body (state() measures from its centre), then the new one there.
  std::map<std::string, ph::body_state> feet;
  for (const auto &kv : _avatars)
    feet[kv.first] = state(kv.first);
  _kind.body = body;
  for (auto &kv : _avatars)
    if (!kv.second.own_mass && !kv.second.own)
      kv.second.mass = body.mass;
  recreate_avatars(feet);
}

void avatar_world::set_gravity(const ph::vec3 &g) {
  if (!_own) {
    _gravity = _world->config().gravity; // the owner's: it prices the walk
    return;
  }
  if (g.x == _gravity.x && g.y == _gravity.y && g.z == _gravity.z)
    return;
  ph::world_config cfg = _world->config();
  cfg.gravity = g;
  _world->reconfigure(cfg);
  _gravity = g;
}

void avatar_world::set_wind(const cvc::algo::wind_state &w, double base_z) {
  if (!_own)
    return; // a shared world's air is its owner's
  ph::field_id id;
  id.value = _wind_field;
  if (!(w.speed_mps > 0.0)) {
    if (id.valid())
      _world->remove_field(id);
    _wind_field = ph::field_id{}.value;
    return;
  }
  // Air everywhere, moving as the wind (a flow with a wind and no volume, field.h).
  ph::field f;
  f.kind = ph::field_kind::flow;
  f.drag_coefficient = 1.0;
  f.wind = std::make_shared<const ph::wind_flow>(w, base_z);
  if (id.valid())
    _world->set_field(id, f);
  else
    _wind_field = _world->add_field(f).value;
}

void avatar_world::set_water(const std::vector<ph::field> &water) {
  if (!_own)
    return; // a shared world's water is its owner's
  if (water.size() == _water_fields.size()) {
    for (std::size_t i = 0; i < water.size(); ++i)
      _world->set_field(_water_fields[i], water[i]);
    return;
  }
  for (const ph::field_id id : _water_fields)
    _world->remove_field(id);
  _water_fields.clear();
  for (const ph::field &f : water)
    _water_fields.push_back(_world->add_field(f));
}

void avatar_world::set_time(double t) {
  if (_own)
    _world->set_field_time(t);
}

ph::vec3 avatar_wind_drift(const ph::flow_velocity &wind, const avatar_body &body, double force_max,
                           const ph::vec3 &feet, double t) {
  constexpr double kRho = 1.225, kCd = 1.0;
  const ph::vec3 w = wind.velocity(feet + ph::vec3{0.0, 0.0, 0.5 * body.height}, t);
  const double speed = std::sqrt(w.x * w.x + w.y * w.y);
  const double area = body.width * body.height;
  if (!(speed > 0.0) || !(area > 0.0))
    return {};
  // The relative wind at which the drag is force_max: it holds below it, slides to it above.
  const double hold = std::sqrt(2.0 * std::max(force_max, 0.0) / (kRho * kCd * area));
  if (!(speed > hold))
    return {};
  const double k = (speed - hold) / speed;
  return {w.x * k, w.y * k, 0.0};
}

void avatar_world::add_avatar(const std::string &pid, const ph::body_state &feet, bool dynamic) {
  remove_avatar(pid);
  avatar a;
  a.dynamic = dynamic;
  a.mass = _kind.body.mass;
  a.energy.reserve = energy_of(a).reserve_max; // rested
  a.energy.ledger.start = a.energy.reserve;
  if (_kind.humanoid.on && dynamic) {
    try {
      a.g1 = make_walker(_kind.humanoid, feet); // its body is the robot's proxy
    } catch (const std::exception &e) {
      std::fprintf(stderr, "avatar_world: %s walks as a box (%s)\n", pid.c_str(), e.what());
    }
  }
  a.id = create_body(a, a.g1 ? walker_feet(*a.g1) : feet);
  avatar &added = _avatars[pid] = std::move(a);
  if (added.g1)
    ghost_overlaps(added);
}

void avatar_world::remove_avatar(const std::string &pid) {
  auto it = _avatars.find(pid);
  if (it == _avatars.end())
    return;
  if (_shared_policy.enabled && !_shared_follower) // its grant back
    _shared.level += it->second.grant, _shared.lent -= it->second.grant;
  _world->remove_body(bid(it->second.id));
  _avatars.erase(it);
}

bool avatar_world::has_avatar(const std::string &pid) const { return _avatars.count(pid) != 0; }

ph::body_id avatar_world::body_of(const std::string &pid) const {
  const auto it = _avatars.find(pid);
  return it == _avatars.end() ? ph::body_id{} : bid(it->second.id);
}

void avatar_world::drive(const std::string &pid, const avatar_intent &in) {
  avatar &a = _avatars.at(pid);
  if (!a.dynamic)
    return;
  // A run asks faster than the controller's walk_speed (a hair over it: the keys ask exactly
  // walk_speed, which the wire's text may round). Its share of what this drive pays goes on the
  // run line, unless it swims (a swimmer's sprint is swimming's) or is a stand-in (it pays
  // nothing).
  const avatar_kind &k = kind_of(a);
  const double asked = std::hypot(in.move.x, in.move.y);
  const bool running =
      !k.robot_stand_in && std::isfinite(asked) && asked > k.walk_speed * (1.0 + 1e-9) + 1e-12;
  avatar_ledger &book = a.energy.ledger;
  const auto paid = [&book] {
    return book.work + book.carried + book.robot_motors + book.robot_copper + book.robot_idle;
  };
  const double paid_before = paid(), moved_before = book.distance;
  const double refilled_before = book.refilled, overflow_before = book.overflow;
  if (!_shared_policy.enabled) // no shared reserve: its refill comes from nowhere
    a.grant = refill_ask(a);
  if (a.g1) {
    drive_humanoid(a, in);
  } else {
    ph::body_state s = _world->state(bid(a.id));
    if (k.swim.on) {
      drive_walker2(a, s, in);
    } else {
      drive_walker(a, s, in.move.x, in.move.y, energy_of(a).force_max, foot_price(a));
      jump(a, s, in);
    }
    // Upright, facing the intent: a pushed box must not tip over.
    s.rotation = yaw_quat(in.yaw);
    s.angular_velocity = ph::vec3{0.0, 0.0, 0.0};
    _world->set_state(bid(a.id), s);
  }
  if (running && a.motion != avatar_motion::swimming) {
    book.ran += paid() - paid_before;
    book.ran_distance += book.distance - moved_before;
  }
  settle(a, refilled_before, overflow_before);
}

const char *avatar_refill_state_name(avatar_refill_state s) {
  switch (s) {
  case avatar_refill_state::walk:
    return "walk";
  case avatar_refill_state::run:
    return "run";
  case avatar_refill_state::exhausted:
    return "exhausted";
  case avatar_refill_state::rest:
    break;
  }
  return "rest";
}

double avatar_energy_policy::refill(avatar_refill_state s) const {
  switch (s) {
  case avatar_refill_state::walk:
    return refill_walk;
  case avatar_refill_state::run:
    return refill_run;
  case avatar_refill_state::exhausted:
    return refill_exhausted;
  case avatar_refill_state::rest:
    break;
  }
  return refill_rest;
}

avatar_refill_state avatar_world::refill_state(const avatar &a) const {
  if (a.energy.exhausted)
    return avatar_refill_state::exhausted;
  // A robot walks or runs as it is told: its pelvis surges past its walk speed within each stride.
  double speed = a.commanded;
  if (!a.g1) {
    const ph::vec3 v = _world->state(bid(a.id)).linear_velocity;
    speed = std::hypot(v.x, v.y);
  }
  if (!(speed >= 0.1))
    return avatar_refill_state::rest;
  return speed > 1.05 * kind_of(a).walk_speed ? avatar_refill_state::run
                                              : avatar_refill_state::walk;
}

double avatar_world::refill_ask(avatar &a) const {
  const avatar_kind &k = kind_of(a);
  avatar_energy &e = a.energy;
  if (!a.dynamic || k.robot_stand_in || !energy_of(a).enabled || (a.g1 && !k.humanoid.charge)) {
    e.state = avatar_refill_state::rest, e.refill = 0.0;
    return 0.0;
  }
  e.state = refill_state(a);
  e.refill = std::max(0.0, energy_of(a).refill(e.state));
  return e.refill * _dt;
}

void avatar_world::refill() {
  if (!_shared_policy.enabled) { // each from nowhere
    for (auto &kv : _avatars)
      kv.second.grant = refill_ask(kv.second);
    _shared.share = 1.0;
    return;
  }
  // A follower grants the server's share of each ask, and keeps no books.
  if (_shared_follower) {
    double asked = 0.0;
    for (auto &kv : _avatars) {
      kv.second.grant = refill_ask(kv.second);
      asked += kv.second.grant;
      kv.second.grant *= _shared.share;
      kv.second.energy.refill *= _shared.share;
    }
    _shared.asked = asked / _dt;
    return;
  }
  // What an undriven avatar left of its last grant comes back, and it regenerates; then each
  // budget asks, and gets all it asked or, when that is more than it holds, the same share of it.
  double asked = 0.0;
  for (auto &kv : _avatars) {
    avatar &a = kv.second;
    _shared.level += a.grant, _shared.lent -= a.grant;
    a.grant = refill_ask(a);
    asked += a.grant;
  }
  const double regen = std::max(0.0, _shared_policy.regen) * _dt;
  const double kept = std::clamp(_shared_policy.capacity - _shared.level, 0.0, regen);
  _shared.level += kept;
  _shared.ledger.regenerated += regen;
  _shared.ledger.spilled += regen - kept;
  _shared.asked = asked / _dt;
  _shared.share = asked > _shared.level ? std::max(0.0, _shared.level) / asked : 1.0;
  double lent = 0.0;
  for (auto &kv : _avatars) {
    avatar &a = kv.second;
    a.grant *= _shared.share;
    a.energy.refill *= _shared.share;
    lent += a.grant;
  }
  const double left = _shared.level - lent;
  _shared.level = std::max(0.0, left);
  _shared.lent += lent;
  _shared.ledger.corrections += _shared.level - left; // rounding, when it gives all it holds
}

void avatar_world::settle(avatar &a, double refilled_before, double overflow_before) {
  if (_shared_policy.enabled && !_shared_follower) {
    const avatar_ledger &book = a.energy.ledger;
    // What it could not hold, or a grant its drive did not book, goes back.
    const double back = std::clamp((a.grant - (book.refilled - refilled_before)) +
                                       (book.overflow - overflow_before),
                                   0.0, a.grant);
    _shared.lent -= a.grant;
    _shared.ledger.given += a.grant - back;
    _shared.level += back;
  }
  a.grant = 0.0;
}

void avatar_world::set_shared_policy(const avatar_shared_policy &p) {
  const double was = _shared.level + _shared.lent;
  if (p.enabled != _shared_policy.enabled) // grants lent under the old one are void
    for (auto &kv : _avatars)
      kv.second.grant = 0.0;
  if (!p.enabled || p.enabled != _shared_policy.enabled)
    _shared.lent = 0.0;
  if (!p.enabled)
    _shared.level = 0.0, _shared.share = 1.0;
  else if (!_shared_policy.enabled) // made, or turned on
    _shared.level = std::clamp(p.start, 0.0, std::max(0.0, p.capacity));
  else
    _shared.level = std::min(_shared.level, std::max(0.0, p.capacity));
  if (!_shared_made && p.enabled && !_shared_follower) {
    _shared.ledger.start = _shared.level;
    _shared_made = true;
  } else {
    _shared.ledger.corrections += _shared.level + _shared.lent - was;
  }
  _shared_policy = p;
}

void avatar_world::set_shared_reserve(double level, double share) {
  if (!std::isfinite(level) || !std::isfinite(share))
    return;
  const double was = _shared.level;
  _shared.level = std::clamp(level, 0.0, std::max(0.0, _shared_policy.capacity));
  _shared.share = std::clamp(share, 0.0, 1.0);
  _shared.ledger.corrections += _shared.level - was;
}

void avatar_world::jump(avatar &a, ph::body_state &s, const avatar_intent &in) const {
  const double vj = kind_of(a).jump_speed;
  // Not while rising, nor while still falling onto the floor (it lands first).
  if (!in.jump || !(vj > 0.0) || s.linear_velocity.z > 0.5 * vj || s.linear_velocity.z < -1.0)
    return;
  if (!standing(a, s))
    return;
  const double vz = std::max(0.0, s.linear_velocity.z);
  if (!pay_work(a, 0.5 * a.mass * (vj * vj - vz * vz)))
    return;
  s.linear_velocity.z = vj;
}

bool avatar_world::standing(const avatar &a, const ph::body_state &s) const {
  // Something under its feet: a ray from a hair below the box (so it misses the avatar's own body)
  // to kJumpReach under it, enough for the solver's resting gap.
  constexpr double kJumpReach = 0.08;
  const double feet = s.position.z - 0.5 * kind_of(a).body.height;
  const ph::vec3 from{s.position.x, s.position.y, feet - 0.002};
  const ph::vec3 to{s.position.x, s.position.y, feet - kJumpReach};
  return _world->raycast(from, to).has_value();
}

bool avatar_world::pay_work(avatar &a, double cost) const {
  if (!energy_of(a).enabled || kind_of(a).robot_stand_in)
    return true;
  const bool stopped =
      energy_of(a).empty == avatar_energy_policy::when_empty::stop && a.energy.exhausted;
  if (stopped || cost > a.energy.reserve)
    return false;
  a.energy.reserve -= cost;
  a.energy.ledger.work += cost;
  a.energy.power += cost / _dt;
  a.energy.ledger.peak_power = std::max(a.energy.ledger.peak_power, a.energy.power);
  if (a.energy.reserve <= 0.0)
    a.energy.exhausted = true;
  return true;
}

void avatar_world::drive_walker2(avatar &a, ph::body_state &s, const avatar_intent &in) const {
  const avatar_swim &w = kind_of(a).swim;
  const double half = 0.5 * kind_of(a).body.height;
  const double feet = s.position.z - half;
  // The water at its feet, or, where the fluid's box stops above them, at its centre: the
  // depth of water over the feet and the water's velocity, less the avatar's own wake.
  const ph::body_id me = bid(a.id);
  ph::water_sample water = _world->water_at(ph::vec3{s.position.x, s.position.y, feet}, me);
  double depth = water.wet ? water.depth : 0.0;
  if (!water.wet) {
    water = _world->water_at(s.position, me);
    depth = water.wet ? water.depth + half : 0.0;
  }
  const bool on_bed = standing(a, s);
  avatar_motion m = avatar_motion::walking;
  if (depth > w.swim_depth || (!on_bed && depth > 0.5 * w.swim_depth))
    m = avatar_motion::swimming;
  else if (on_bed && depth >= w.wade_depth)
    m = avatar_motion::wading;
  a.motion = m;

  if (m == avatar_motion::walking) {
    drive_walker(a, s, in.move.x, in.move.y, energy_of(a).force_max, foot_price(a));
    jump(a, s, in);
    return;
  }
  if (m == avatar_motion::wading) {
    const double span = w.swim_depth - w.wade_depth;
    const double into = span > 0.0 ? std::clamp((depth - w.wade_depth) / span, 0.0, 1.0) : 1.0;
    const double k = 1.0 - w.wade_slow * into;
    drive_walker(a, s, k * in.move.x, k * in.move.y, energy_of(a).force_max, foot_price(a));
    if (depth <= 0.5 * w.swim_depth)
      jump(a, s, in);
    return;
  }

  // Swimming: across through the water (its velocity is the frame), then up or down.
  const double cx = water.velocity.x, cy = water.velocity.y;
  ph::body_state rel = s;
  rel.linear_velocity.x -= cx;
  rel.linear_velocity.y -= cy;
  double tx = rel.linear_velocity.x, ty = rel.linear_velocity.y, cost = 0.0; // no move: coast
  const double asked = std::sqrt(in.move.x * in.move.x + in.move.y * in.move.y);
  if (asked > 0.0 && w.walk_speed > 0.0) {
    const double pace = std::min(asked / w.walk_speed * w.swim_speed, w.swim_sprint);
    tx = in.move.x / asked * pace;
    ty = in.move.y / asked * pace;
    cost = w.swim_cost;
  }
  avatar_ledger &book = a.energy.ledger;
  const double paid_before = book.work + book.carried, swum_before = book.distance;
  drive_walker(a, rel, tx, ty, w.swim_force, avatar_carry_price{cost, 0.0, cost, 0.0});
  s.linear_velocity.x = rel.linear_velocity.x + cx;
  s.linear_velocity.y = rel.linear_velocity.y + cy;
  const double surface = feet + depth;
  if (in.jump) {
    if (!climb_out(a, s, in, surface))
      swim_vertical(a, s, w.dive_speed); // a stroke up: surfacing
  } else if (in.move.z != 0.0 && std::isfinite(in.move.z)) {
    swim_vertical(a, s, std::clamp(in.move.z, -1.0, 1.0) * w.dive_speed);
  }
  book.swam += book.work + book.carried - paid_before;
  book.swam_distance += book.distance - swum_before;
}

void avatar_world::swim_vertical(avatar &a, ph::body_state &s, double vz) const {
  const double v0 = s.linear_velocity.z;
  const double cap = kind_of(a).swim.swim_force / a.mass * _dt;
  const double v1 = v0 + std::clamp(vz - v0, -cap, cap);
  if (!pay_work(a, std::max(0.0, 0.5 * a.mass * (v1 * v1 - v0 * v0))))
    return;
  s.linear_velocity.z = v1;
}

bool avatar_world::climb_out(avatar &a, ph::body_state &s, const avatar_intent &in,
                             double surface) const {
  // In front: toward the intent's move, else its facing.
  double dx = std::cos(in.yaw), dy = std::sin(in.yaw);
  const double asked = std::sqrt(in.move.x * in.move.x + in.move.y * in.move.y);
  if (asked > 0.0)
    dx = in.move.x / asked, dy = in.move.y / asked;
  if (!std::isfinite(dx) || !std::isfinite(dy))
    return false;
  // A flat top a stride beyond the box, from climb_height above the surface to just under it,
  // with the body's height clear above it.
  const avatar_body &body = kind_of(a).body;
  const double reach = 0.5 * body.width + 0.3;
  const double px = s.position.x + dx * reach, py = s.position.y + dy * reach;
  const auto top = _world->raycast(ph::vec3{px, py, surface + kind_of(a).swim.climb_height + 0.01},
                                   ph::vec3{px, py, surface - 0.1});
  if (!top || top->normal.z < 0.7)
    return false;
  const double edge = top->point.z;
  if (_world->raycast(ph::vec3{px, py, edge + 0.02}, ph::vec3{px, py, edge + body.height}))
    return false; // no room to stand
  const double feet = s.position.z - 0.5 * body.height;
  const double g = std::sqrt(ph::dot(_gravity, _gravity));
  if (!pay_work(a, a.mass * g * std::max(0.0, edge - feet)))
    return false;
  // Half a body further on where the top goes on (the probe may be just past the edge), so it
  // stands wholly on it.
  double qx = px + dx * 0.5 * body.width, qy = py + dy * 0.5 * body.width;
  const auto on = _world->raycast(ph::vec3{qx, qy, edge + 0.1}, ph::vec3{qx, qy, edge - 0.1});
  if (!on || on->normal.z < 0.7)
    qx = px, qy = py;
  s.position = ph::vec3{qx, qy, edge + 0.5 * body.height + 0.005};
  s.linear_velocity = ph::vec3{0.0, 0.0, 0.0};
  a.motion = avatar_motion::walking;
  return true;
}

double avatar_carry_price::at(double v) const {
  if (!(v1 > v0) || v <= v0)
    return c0;
  if (v >= v1)
    return c1;
  return c0 + (c1 - c0) * (v - v0) / (v1 - v0);
}

double avatar_carry_price::speed_for(double x) const {
  constexpr double kFree = std::numeric_limits<double>::infinity();
  if (free())
    return kFree;
  if (!(v1 > v0) || c1 == c0)
    return c0 > 0.0 ? x / c0 : kFree;
  if (c0 * v0 >= x) // walking pays for it
    return c0 > 0.0 ? x / c0 : v0;
  if (c1 * v1 <= x) // past the run's speed
    return c1 > 0.0 ? x / c1 : kFree;
  // On the rise between them: at(v) v = s v^2 + b v, with s its slope (above 0: c1 > c0 here, as
  // foot_price makes it).
  const double s = (c1 - c0) / (v1 - v0), b = c0 - s * v0;
  if (!(s > 0.0))
    return c0 > 0.0 ? x / c0 : kFree;
  return (-b + std::sqrt(std::max(0.0, b * b + 4.0 * s * x))) / (2.0 * s);
}

avatar_carry_price avatar_foot_price(const avatar_energy_policy &p, double walk, double run) {
  return avatar_carry_price{p.transport_cost, walk, std::max(p.transport_cost, p.run_cost), run};
}

avatar_carry_price avatar_world::foot_price(const avatar &a) const {
  const avatar_kind &k = kind_of(a);
  return avatar_foot_price(_energy, k.walk_speed, k.run_speed);
}

void avatar_world::drive_walker(avatar &a, ph::body_state &s, double tx0, double ty0, double force,
                                const avatar_carry_price &price) const {
  // Horizontal only: gravity (and whatever the solver does) keeps the vertical.
  const double m = a.mass, dt = _dt;
  const double v0x = s.linear_velocity.x, v0y = s.linear_velocity.y;
  const auto capped_change = [&](double tx, double ty, double &dx, double &dy) {
    // From v0 toward (TX, TY), pushed with at most force_max: the same push for every mass.
    dx = tx - v0x, dy = ty - v0y;
    const double dv = std::sqrt(dx * dx + dy * dy), cap = force / m * dt;
    if (dv > cap && dv > 0.0)
      dx *= cap / dv, dy *= cap / dv;
  };
  double dvx = 0.0, dvy = 0.0;
  avatar_energy &e = a.energy;
  avatar_ledger &book = e.ledger;
  const bool stand_in = kind_of(a).robot_stand_in;
  if (!energy_of(a).enabled || stand_in) {
    capped_change(tx0, ty0, dvx, dvy);
    s.linear_velocity.x += dvx, s.linear_velocity.y += dvy;
    if (stand_in) { // a robot's stand-in: its draw is booked where the robot runs
      e.power = 0.0;
    } else { // no budget: nothing is spent, and the reserve stays full (a change is a correction)
      book.corrections += energy_of(a).reserve_max - e.reserve;
      e.reserve = energy_of(a).reserve_max, e.power = 0.0, e.exhausted = false;
    }
    book.distance += std::sqrt(s.linear_velocity.x * s.linear_velocity.x +
                               s.linear_velocity.y * s.linear_velocity.y) *
                     dt;
    book.time += dt;
    return;
  }

  // The body's weight under the world's gravity (what carrying it along is priced by).
  const double g = std::sqrt(ph::dot(_gravity, _gravity));
  const double refill = a.grant; // from the shared reserve (refill()), or from nowhere (drive())
  // What this step may spend: the reserve plus its refill, at most power_max's worth; an
  // exhausted `stop` avatar only its refill, and none of it on speeding up.
  const bool stopped = energy_of(a).empty == avatar_energy_policy::when_empty::stop && e.exhausted;
  const double spend = stopped ? refill : std::min(energy_of(a).power_max * dt, e.reserve + refill);
  // The fastest it can afford to carry itself along (no limit without a transport cost).
  const double mg = m * g;
  const auto carry_at = [&](double v) { return price.at(v) * mg; }; // N: carrying at speed v
  double tx = tx0, ty = ty0;
  if (!price.free() && mg > 0.0) {
    const double v_afford = stopped ? 0.0 : price.speed_for(spend / (mg * dt));
    const double t = std::sqrt(tx * tx + ty * ty);
    if (t > v_afford && t > 0.0)
      tx *= v_afford / t, ty *= v_afford / t;
  }
  capped_change(tx, ty, dvx, dvy);
  // The work this change does on the body, W(k) = a k^2 + b k for the share k of it applied: what
  // speeding up costs (slowing down is free). Pay for carrying the body first, then apply as much
  // of the change as the rest buys.
  const double a2 = 0.5 * m * (dvx * dvx + dvy * dvy);
  const double b = m * (v0x * dvx + v0y * dvy);
  double v1x = v0x + dvx, v1y = v0y + dvy;
  const double v1 = std::sqrt(v1x * v1x + v1y * v1y);
  const double for_work = stopped ? 0.0 : std::max(0.0, spend - carry_at(v1) * v1 * dt);
  double k = 1.0;
  if (a2 > 0.0 && a2 + b > for_work) {
    const double disc = b * b + 4.0 * a2 * for_work;
    k = std::clamp((-b + std::sqrt(std::max(0.0, disc))) / (2.0 * a2), 0.0, 1.0);
    v1x = v0x + k * dvx, v1y = v0y + k * dvy;
  }
  s.linear_velocity.x = v1x, s.linear_velocity.y = v1y;
  const double speed = std::sqrt(v1x * v1x + v1y * v1y);
  const double work = std::max(0.0, a2 * k * k + b * k);
  const double carried = carry_at(speed) * speed * dt;
  const double spent = work + carried;
  const double unclamped = e.reserve + refill - spent;
  e.reserve = std::clamp(unclamped, 0.0, energy_of(a).reserve_max);
  e.power = spent / dt;
  book.refilled += refill;
  book.work += work;
  book.carried += carried;
  book.overflow += std::max(0.0, unclamped - energy_of(a).reserve_max);
  book.unpaid += std::max(0.0, -unclamped);
  book.distance += speed * dt;
  book.time += dt;
  book.peak_power = std::max(book.peak_power, e.power);
  if (e.exhausted)
    book.exhausted_time += dt;
  if (e.reserve <= 0.0)
    e.exhausted = true;
  else if (e.exhausted && e.reserve >= energy_of(a).recover_fraction * energy_of(a).reserve_max)
    e.exhausted = false;
}

void avatar_world::retune(avatar &a, const avatar_energy_policy &before,
                          const avatar_energy_policy &p) {
  if (before == p)
    return;
  avatar_energy &e = a.energy;
  const double was = e.reserve;
  const bool full = !before.enabled || e.reserve >= before.reserve_max;
  e.reserve = !p.enabled || full ? p.reserve_max : std::min(e.reserve, p.reserve_max);
  e.ledger.corrections += e.reserve - was; // a new policy's cut or fill
  if (!p.enabled || p.empty != avatar_energy_policy::when_empty::stop)
    e.exhausted = false;
}

void avatar_world::set_energy_policy(const avatar_energy_policy &p) {
  const avatar_energy_policy before = _energy;
  _energy = p;
  for (auto &kv : _avatars)
    if (!kind_of(kv.second).energy) // one of its own kind's keeps that
      retune(kv.second, before, p);
}

const avatar_energy_policy &avatar_world::energy_policy(const std::string &pid) const {
  return energy_of(_avatars.at(pid));
}

avatar_energy avatar_world::energy(const std::string &pid) const { return _avatars.at(pid).energy; }

avatar_motion avatar_world::motion(const std::string &pid) const { return _avatars.at(pid).motion; }

const char *avatar_motion_name(avatar_motion m) {
  switch (m) {
  case avatar_motion::wading:
    return "wading";
  case avatar_motion::swimming:
    return "swimming";
  case avatar_motion::walking:
    break;
  }
  return "walking";
}

bool avatar_motion_of(const std::string &name, avatar_motion &out) {
  for (const avatar_motion m :
       {avatar_motion::walking, avatar_motion::wading, avatar_motion::swimming})
    if (name == avatar_motion_name(m)) {
      out = m;
      return true;
    }
  return false;
}

avatar_swim avatar_swim_of(const std::map<std::string, double> &params) {
  avatar_swim w;
  w.on = true;
  const std::pair<const char *, double avatar_swim::*> knobs[] = {
      {"walk_speed", &avatar_swim::walk_speed},     {"wade_depth", &avatar_swim::wade_depth},
      {"swim_depth", &avatar_swim::swim_depth},     {"wade_slow", &avatar_swim::wade_slow},
      {"swim_speed", &avatar_swim::swim_speed},     {"swim_sprint", &avatar_swim::swim_sprint},
      {"swim_force", &avatar_swim::swim_force},     {"dive_speed", &avatar_swim::dive_speed},
      {"climb_height", &avatar_swim::climb_height}, {"swim_cost", &avatar_swim::swim_cost}};
  for (const auto &[key, field] : knobs) {
    const auto it = params.find(key);
    if (it != params.end() && std::isfinite(it->second))
      w.*field = it->second;
  }
  return w;
}

void avatar_world::set_reserve(const std::string &pid, double joules) {
  avatar &a = _avatars.at(pid);
  if (!a.dynamic || !std::isfinite(joules))
    return;
  const double before = a.energy.reserve;
  a.energy.reserve = std::clamp(joules, 0.0, energy_of(a).reserve_max);
  a.energy.ledger.corrections += a.energy.reserve - before;
}

void avatar_world::place(const std::string &pid, const ph::body_state &feet) {
  avatar &a = _avatars.at(pid);
  if (a.g1) { // the robot stands there afresh, and its proxy with it
    const avatar_humanoid &h = kind_of(a).humanoid;
    const double floor = a.g1->ground_at(feet.position.x, feet.position.y);
    if (!h.terrain && std::isfinite(feet.position.z) && feet.position.z != floor) {
      a.g1 = make_walker(h, feet); // another floor's height: a robot made for it
    } else {
      const ph::vec3 at = on_terrain(h.terrain.get(), feet.position.x, feet.position.y);
      a.g1->reset(at.x, at.y, quat_yaw(feet.rotation));
    }
    a.drives = 0;
    a.queued.clear();
    set_proxy(a);
    ghost_overlaps(a);
    return;
  }
  ph::body_state s = feet;
  s.position = feet.position + ph::vec3{0.0, 0.0, 0.5 * kind_of(a).body.height};
  // Only a facing about +Z survives (a replicated pose is never tilted, but a tilted one must not
  // stand the box on its edge).
  s.rotation = yaw_quat(quat_yaw(feet.rotation));
  s.angular_velocity = ph::vec3{0.0, 0.0, 0.0};
  _world->set_state(bid(a.id), s);
}

struct avatar_world::humanoid_state {
  std::weak_ptr<const ph::g1_walker> robot; // whose: a state restores onto that robot only
  ph::g1_walker::snapshot walker;
  std::int64_t drives = 0;
};

std::shared_ptr<const avatar_world::humanoid_state>
avatar_world::save_humanoid(const std::string &pid) const {
  const avatar &a = _avatars.at(pid);
  if (!a.g1)
    return nullptr;
  auto s = std::make_shared<humanoid_state>();
  s->robot = a.g1;
  s->walker = a.g1->save();
  s->drives = a.drives;
  return s;
}

bool avatar_world::restore_humanoid(const std::string &pid, const humanoid_state &s,
                                    const ph::body_state &feet) {
  avatar &a = _avatars.at(pid);
  if (!a.g1 || s.robot.lock() != a.g1) // none now, or another (one stood up again since)
    return false;
  a.g1->restore(s.walker);
  a.drives = s.drives;
  a.queued.clear(); // what other robots' drives did to it is the time restored from's no more
  a.g1->move_to(feet.position.x, feet.position.y, quat_yaw(feet.rotation));
  set_proxy(a);
  return true;
}

void avatar_world::move_kinematic(const std::string &pid, const ph::pose &feet) {
  const avatar &a = _avatars.at(pid);
  if (a.dynamic)
    return;
  _world->move_kinematic(
      bid(a.id), feet.position + ph::vec3{0.0, 0.0, 0.5 * kind_of(a).body.height}, feet.rotation);
}

void avatar_world::set_peer_joints(const std::string &pid, const humanoid_pose &pose) {
  avatar &a = _avatars.at(pid);
  if (a.dynamic)
    return;
  a.peer_rates.clear();
  a.peer_pelvis_rate = ph::vec3{};
  a.peer_spin = ph::vec3{};
  if (pose.skeleton != "g1" || pose.joints.size() != static_cast<std::size_t>(ph::g1_joint_count)) {
    a.peer_joints.reset();
    a.peer_before.reset();
    return;
  }
  const std::uint64_t tick = _world->tick();
  if (!a.peer_joints || tick != a.peer_tick) { // a second block in one tick replaces the first
    a.peer_before = a.peer_joints;
    a.peer_before_tick = a.peer_tick;
  }
  a.peer_joints = std::make_shared<const humanoid_pose>(pose);
  a.peer_tick = tick;
  if (!a.peer_before || tick <= a.peer_before_tick || tick - a.peer_before_tick > kPeerRateTicks)
    return;
  const humanoid_pose &p0 = *a.peer_before;
  const double dt = static_cast<double>(tick - a.peer_before_tick) * _dt;
  a.peer_rates.resize(pose.joints.size());
  for (std::size_t i = 0; i < pose.joints.size(); ++i)
    a.peer_rates[i] = (pose.joints[i] - p0.joints[i]) / dt;
  a.peer_pelvis_rate = (pose.pelvis - p0.pelvis) * (1.0 / dt);
  a.peer_spin = spin_between(p0.pelvis_rotation, pose.pelvis_rotation, dt);
}

void avatar_world::set_mass(const std::string &pid, double kg) {
  avatar &a = _avatars.at(pid);
  if (!a.dynamic || a.g1) // a kinematic box has no mass; a robot's is its model's
    return;
  ph::body_settings s = _world->get_body(bid(a.id));
  s.mass = kg;
  _world->set_body(bid(a.id), s);
  _world->set_displacement(bid(a.id), avatar_displacement(kind_of(a).body, kg));
  a.mass = kg;
  a.own_mass = true;
}

void avatar_world::step() {
  if (!_own)
    throw std::logic_error("avatar_world::step: a shared world is stepped by its owner");
  _world->step();
}

std::uint32_t avatar_world::create_obstacle(const ph::vec3 &half_extents,
                                            const ph::body_state &centre) {
  ph::body_desc d;
  d.shape = ph::box{half_extents};
  d.motion = ph::motion_type::kinematic;
  d.position = centre.position;
  d.rotation = centre.rotation;
  d.linear_velocity = centre.linear_velocity;
  d.allow_sleeping = false; // a held obstacle moves every frame
  return _world->add_body(d).value;
}

void avatar_world::hold_obstacle(std::uint64_t key, const ph::vec3 &half_extents,
                                 const ph::pose &centre) {
  auto it = _obstacles.find(key);
  if (it != _obstacles.end() && it->second.half_extents.x == half_extents.x &&
      it->second.half_extents.y == half_extents.y && it->second.half_extents.z == half_extents.z) {
    _world->move_kinematic(bid(it->second.id), centre.position, centre.rotation);
    return;
  }
  if (it != _obstacles.end())
    _world->remove_body(bid(it->second.id));
  ph::body_state at;
  at.position = centre.position;
  at.rotation = centre.rotation;
  obstacle o;
  o.half_extents = half_extents;
  o.id = create_obstacle(half_extents, at);
  _obstacles[key] = o;
}

void avatar_world::remove_obstacle(std::uint64_t key) {
  auto it = _obstacles.find(key);
  if (it == _obstacles.end())
    return;
  _world->remove_body(bid(it->second.id));
  _obstacles.erase(it);
}

bool avatar_world::has_obstacle(std::uint64_t key) const { return _obstacles.count(key) != 0; }

ph::body_state avatar_world::obstacle_state(std::uint64_t key) const {
  return _world->state(bid(_obstacles.at(key).id));
}

// --- humanoid@1 ----------------------------------------------------------------------------------

avatar_humanoid avatar_humanoid_of(const std::map<std::string, double> &params) {
  avatar_humanoid h;
  h.on = true;
  const auto get = [&params](const char *key, double &v) {
    const auto it = params.find(key);
    if (it != params.end())
      v = it->second;
  };
  get("max_vx", h.max_vx);
  get("max_vy", h.max_vy);
  get("max_wz", h.max_wz);
  get("k_yaw", h.k_yaw);
  double charge = 1.0;
  get("charge", charge);
  h.charge = charge != 0.0;
  double net = 0.0;
  get("walk_policy", net);
  h.walk_policy = net == 0.0 ? 0 : net == 1.0 ? 1 : net == 2.0 ? 2 : -1;
  get("get_up", h.get_up);
  double slots = h.contact_slots;
  get("contact_slots", slots);
  if (std::isfinite(slots))
    h.contact_slots = static_cast<int>(std::clamp(std::round(slots), 0.0, 64.0));
  return h;
}

ph::vec3 humanoid_command(const avatar_intent &in, double heading, const avatar_humanoid &h) {
  constexpr double kPi = 3.14159265358979323846;
  const double c = std::cos(heading), s = std::sin(heading);
  const double mx = in.move.x, my = in.move.y;
  // The error to the intent's facing, wrapped to [-pi, pi) as mjchar's (yaw - h + pi) % 2 pi - pi.
  double err = std::fmod(in.yaw - heading + kPi, 2.0 * kPi);
  if (err < 0.0)
    err += 2.0 * kPi;
  err -= kPi;
  const auto cut = [](double v, double m) { return std::clamp(v, -m, m); };
  return {cut(c * mx + s * my, h.max_vx), cut(-s * mx + c * my, h.max_vy),
          cut(h.k_yaw * err, h.max_wz)};
}

std::shared_ptr<ph::g1_walker> avatar_world::make_walker(const avatar_humanoid &h,
                                                         const ph::body_state &feet) const {
  ph::g1_walker_options o;
  o.model = h.model;
  o.terrain = h.terrain;
  o.contact_slots = h.contact_slots;
  if (!o.terrain && std::isfinite(feet.position.z))
    o.floor_height = feet.position.z; // a flat ground: the model's floor where it stands
  const ph::vec3 at = on_terrain(o.terrain.get(), feet.position.x, feet.position.y);
  o.x = at.x;
  o.y = at.y;
  o.yaw = quat_yaw(feet.rotation);
  if (h.walk_policy == 1)
    o.network = &ph::g1_network_rough();
  else if (h.walk_policy == 2)
    o.network = &ph::g1_network_arms();
  if (h.get_up > 0.0)
    o.getup = &ph::g1_network_getup();
  return std::make_shared<ph::g1_walker>(o);
}

ph::body_state avatar_world::walker_feet(const ph::g1_walker &g) const {
  const ph::vec3 p = g.pelvis_position(), v = g.robot().base_velocity();
  double ground = g.ground_at(p.x, p.y);
  if (!std::isfinite(ground))
    ground = 0.0;
  ph::body_state s;
  s.position = {p.x, p.y, ground};
  s.rotation = yaw_quat(g.heading());
  s.linear_velocity = {v.x, v.y, 0.0};
  return s;
}

void avatar_world::drive_humanoid(avatar &a, const avatar_intent &in) {
  ph::g1_walker &g = *a.g1;
  const avatar_humanoid &hk = kind_of(a).humanoid;
  // A robot whose reserve pays its draw and ran out stands (its stand mode) until it refills.
  const bool out = hk.charge && energy_of(a).enabled && a.energy.exhausted;
  const ph::vec3 c = out ? ph::vec3{} : humanoid_command(in, g.heading(), hk);
  const ph::vec3 kept = g.set_command(c.x, c.y, c.z);
  a.commanded = std::hypot(kept.x, kept.y);
  // The MuJoCo steps this drive's time reaches: drive k of a robot standing since its last reset
  // ends at k dt, which is floor(k dt / h) of its steps (a hair of slack for k dt / h landing just
  // under a whole number). Integer drives, so no time drifts on any rate.
  ++a.drives;
  const double h = ph::g1_walk_policy::physics_step;
  const auto due =
      static_cast<std::int64_t>(std::floor(static_cast<double>(a.drives) * _dt / h + 1e-9));
  // What hit its proxy in the last step pushes it (two-way contact): the impulse spread over the
  // steps this drive runs, on its torso. What other robots' drives did to its bodies since its last
  // pushes them the same way.
  ph::mujoco_robot &r = g.robot();
  const ph::vec3 push = proxy_push(a);
  const int n = due > g.steps() ? static_cast<int>(due - g.steps()) : 0;
  ground_friction(a);
  ph::mujoco_world_contact wc(*_world, r);
  wc.self = bid(a.id);
  fill_slots(a, n, wc);
  std::map<int, std::pair<ph::vec3, ph::vec3>> wrench; // by body: force, torque about its com
  if (n > 0) {
    const double over = 1.0 / (n * h);
    if (push.x != 0.0 || push.y != 0.0 || push.z != 0.0)
      wrench[r.body("torso_link")].first = push * over;
    for (const auto &q : a.queued) {
      const ph::vec3 c = r.body_com(q.first), J = q.second.first;
      std::pair<ph::vec3, ph::vec3> &w = wrench[q.first];
      w.first = w.first + J * over;
      w.second = w.second + (q.second.second - cross(c, J)) * over;
    }
    a.queued.clear();
    for (const auto &w : wrench)
      r.apply_wrench(w.first, w.second.first, w.second.second);
  }
  const ph::g1_energy before = g.energy();
  const ph::vec3 from = g.pelvis_position();
  const double heading = g.heading();
  bool failed = false;
  try {
    if (n > 0)
      g.advance(n);
  } catch (const cvc::physics_error &e) {
    // MuJoCo found its state unusable (a body set deep into it, a runaway contact): it stands
    // again where it was, as after a fall, and this drive's touches are given nothing.
    std::fprintf(stderr, "avatar_world: a robot's step failed; it stands again (%s)\n", e.what());
    failed = true;
  }
  a.drive_tick = _world->tick();
  if (failed) {
    r.clear_wrenches();
    r.clear_slots();
    a.touches.clear();
    const ph::vec3 at = on_terrain(hk.terrain.get(), from.x, from.y);
    g.reset(at.x, at.y, heading);
    a.drives = 0;
    a.queued.clear();
    set_proxy(a);
    ghost_overlaps(a, true);
    return;
  }
  if (!wrench.empty())
    r.clear_wrenches();
  give_back(a, wc);
  const ph::vec3 to = g.pelvis_position();
  book_robot(a, before, g.energy(), std::hypot(to.x - from.x, to.y - from.y));
  // Fallen: it gets up for up to get_up seconds (g1_walker gets it up); past that, or with no
  // get_up, it stands again where it fell.
  if (g.fallen() && (!g.can_get_up() || g.getting_up_for() >= hk.get_up)) {
    const ph::vec3 p = g.pelvis_position();
    const ph::vec3 at = on_terrain(hk.terrain.get(), p.x, p.y);
    g.reset(at.x, at.y, g.heading());
    a.drives = 0;
    a.queued.clear();
    set_proxy(a);
    ghost_overlaps(a);
    return;
  }
  set_proxy(a);
}

void avatar_world::ghost_overlaps(avatar &a, bool statics) {
  a.ghosts.clear();
  a.ghost_robots.clear();
  a.ghost_boxes.clear();
  if (!a.g1 || a.g1->robot().contact_slots() <= 0)
    return;
  ph::vec3 lo, hi;
  a.g1->robot().bounds(lo, hi);
  if (statics) // the statics where it stands: a wall it was set into, until it is out
    a.ghost_boxes.emplace_back(lo, hi);
  for (const ph::outside_body &o : _world->bodies_in(lo, hi))
    if (o.id.value != a.id)
      a.ghosts.insert(o.id.value);
  for (const auto &kv : _avatars) {
    if (&kv.second == &a || !kv.second.g1)
      continue;
    ph::vec3 blo, bhi;
    kv.second.g1->robot().bounds(blo, bhi);
    if (boxes_meet(lo, hi, blo, bhi))
      a.ghost_robots.insert(kv.first);
  }
}

// --- contact slots (docs/MUJOCO.md, "Contact with the world") ------------------------------------

void avatar_world::fill_slots(avatar &a, int steps, ph::mujoco_world_contact &c) {
  _links.clear();
  ph::mujoco_robot &r = a.g1->robot();
  if (r.contact_slots() <= 0 || steps <= 0)
    return;
  const double T = steps * ph::g1_walk_policy::physics_step;
  ph::vec3 lo, hi;
  r.bounds(lo, hi);
  const ph::vec3 v = r.base_velocity();

  // The robots' proxies are left out (each robot is met as itself, below). A client's peers (the
  // kinematic avatars it follows) are met as the relay has them: a robot of this one's model whose
  // joints the relay sent by its links (below), any other dynamic, of the avatar's mass (a robot
  // of this one's model, of the model's), and not pushed here (the relay does that).
  std::set<std::uint32_t> proxies;
  std::map<std::uint32_t, double> followed; // body: mass
  std::vector<std::string> posed;           // peers met by their links
  const std::string &model = kind_of(a).humanoid.model;
  for (const auto &kv : _avatars) {
    const avatar &b = kv.second;
    if (b.g1) {
      proxies.insert(b.id);
    } else if (!b.dynamic) {
      const avatar_humanoid &bh = kind_of(b).humanoid;
      const bool same = bh.on && bh.model == model;
      if (same && b.peer_joints) {
        proxies.insert(b.id);
        posed.push_back(kv.first);
      } else {
        followed[b.id] = same ? r.mass() : b.mass;
      }
    }
  }
  const std::uint32_t group = _world->collision_group(bid(a.id));
  if (!a.ghosts.empty()) { // a ghost that overlaps it no more is met again
    std::set<std::uint32_t> still;
    for (const ph::outside_body &o : _world->bodies_in(lo, hi))
      if (a.ghosts.count(o.id.value))
        still.insert(o.id.value);
    a.ghosts = std::move(still);
  }
  // A failed drive's region is left behind once the robot is out of it.
  a.ghost_boxes.erase(std::remove_if(a.ghost_boxes.begin(), a.ghost_boxes.end(),
                                     [&](const std::pair<ph::vec3, ph::vec3> &g) {
                                       return !boxes_meet(lo, hi, g.first, g.second);
                                     }),
                      a.ghost_boxes.end());
  c.keep_body = [&](const ph::outside_body &o, ph::mujoco_slot_candidate &k) {
    if (proxies.count(o.id.value) || !_world->meets_moving(o.id) || a.ghosts.count(o.id.value))
      return false;
    if (group != 0 && o.group != 0 && o.group != group)
      return false;
    const auto f = followed.find(o.id.value);
    if (f != followed.end() && f->second > 0.0) {
      k.slot.mass = k.mass = f->second;
      k.slot.ground = true;
      k.give = false;
    }
    return true;
  };
  c.keep_static = [&](const ph::static_face &f) {
    if (a.ghost_boxes.empty())
      return true;
    ph::vec3 flo, fhi;
    if (f.type == ph::static_face::kind::triangle) {
      flo = {std::min({f.a.x, f.b.x, f.c.x}), std::min({f.a.y, f.b.y, f.c.y}),
             std::min({f.a.z, f.b.z, f.c.z})};
      fhi = {std::max({f.a.x, f.b.x, f.c.x}), std::max({f.a.y, f.b.y, f.c.y}),
             std::max({f.a.z, f.b.z, f.c.z})};
    } else {
      const double e = f.type == ph::static_face::kind::sphere ? f.radius : length(f.half_extents);
      flo = f.centre - ph::vec3{e, e, e};
      fhi = f.centre + ph::vec3{e, e, e};
    }
    for (const auto &g : a.ghost_boxes)
      if (boxes_meet(flo, fhi, g.first, g.second))
        return false;
    return true;
  };
  std::vector<ph::mujoco_slot_candidate> found;
  c.gather(steps, found);

  // Robot RB's links (its avatar OWNER's, null for a client's stand-in for a peer's robot), each
  // with its own geoms (SAME: of this robot's model), its apparent mass and inertia, held up by
  // the robot's joints (weightless here).
  const auto links = [&](ph::mujoco_robot &rb, bool same, avatar *owner, const std::string &pid) {
    for (int body = 1; body < rb.bodies() - rb.contact_slots(); ++body) {
      ph::mujoco_link l = rb.link(body);
      if (l.geoms.empty() || !(l.mass > 0.0))
        continue;
      const double gap = box_distance(lo, hi, l.position) - l.reach - length(l.velocity - v) * T;
      if (gap > kSlotSkin)
        continue;
      ph::mujoco_slot_candidate k;
      k.gap = gap;
      ph::mujoco_slot &s = k.slot;
      s.position = l.position;
      s.rotation = l.rotation;
      if (same) { // its own geoms, the largest first when there are more than a slot holds
        std::stable_sort(l.geoms.begin(), l.geoms.end(),
                         [](const ph::mujoco_slot_geom &x, const ph::mujoco_slot_geom &y) {
                           return length(x.position) > length(y.position);
                         });
        for (std::size_t i = 0; i < l.geoms.size() && i < ph::mujoco_slot_geoms; ++i)
          s.geoms[i] = l.geoms[i];
      } else { // another model's: a sphere as far as its geoms reach
        s.geoms[0].shape = ph::mujoco_slot_shape::sphere;
        s.geoms[0].size = {l.reach, 0.0, 0.0};
      }
      s.mass = l.mass;
      const double I = l.inertia > 0.0 ? l.inertia : 0.4 * l.mass * l.reach * l.reach;
      s.inertia = {I, I, I};
      s.com = qrot(qconj(l.rotation), l.com - l.position);
      s.velocity = l.velocity;
      s.spin = l.spin;
      s.weightless = true; // held up by its own robot's joints, on its own robot's ground
      s.ground = false;
      k.mass = l.mass;
      k.com = l.com;
      k.give = false; // its push goes to its robot's next drive (give_back), if it has one here
      k.tag = static_cast<int>(_links.size());
      _links.push_back({owner, pid, body});
      found.push_back(k);
    }
  };
  const auto close_by = [&](ph::mujoco_robot &rb, ph::vec3 &blo, ph::vec3 &bhi) {
    rb.bounds(blo, bhi);
    const double sweep = length(rb.base_velocity() - v) * T + kSlotSkin;
    const ph::vec3 sw{sweep, sweep, sweep};
    return boxes_meet(lo - sw, hi + sw, blo, bhi);
  };

  // Other robots that have not driven yet this tick. Whatever drives later this tick leaves this
  // one out, so each pair is met once a tick.
  const std::uint64_t tick = _world->tick();
  std::string self;
  for (const auto &kv : _avatars)
    if (&kv.second == &a)
      self = kv.first;
  for (auto &kv : _avatars) {
    avatar &b = kv.second;
    if (&b == &a || !b.g1 || !b.dynamic || b.drive_tick == tick)
      continue;
    ph::mujoco_robot &rb = b.g1->robot();
    ph::vec3 blo, bhi;
    rb.bounds(blo, bhi);
    if (a.ghost_robots.count(kv.first) || b.ghost_robots.count(self)) {
      if (boxes_meet(lo, hi, blo, bhi))
        continue; // set into each other: apart first
      a.ghost_robots.erase(kv.first);
      b.ghost_robots.erase(self);
    }
    if (close_by(rb, blo, bhi))
      links(rb, kind_of(b).humanoid.model == model, &b, kv.first);
  }

  // A client's peers of this model whose joints the relay sent: each on the stand-in, posed on its
  // feet where they are now, moving with them.
  for (const std::string &pid : posed) {
    const avatar &b = _avatars.at(pid);
    const ph::body_state feet = state(pid);
    if (!_puppet || _puppet_model != model) {
      _puppet = make_walker(kind_of(a).humanoid, feet);
      _puppet_model = model;
    }
    const humanoid_pose &p = *b.peer_joints;
    ph::g1_joints q{}, rates{};
    std::copy(p.joints.begin(), p.joints.end(), q.begin());
    if (!b.peer_rates.empty())
      std::copy(b.peer_rates.begin(), b.peer_rates.end(), rates.begin());
    _puppet->pose(feet.position + p.pelvis, p.pelvis_rotation, q,
                  feet.linear_velocity + b.peer_pelvis_rate, b.peer_spin,
                  b.peer_rates.empty() ? nullptr : &rates);
    ph::vec3 blo, bhi;
    if (close_by(_puppet->robot(), blo, bhi))
      links(_puppet->robot(), true, nullptr, pid);
  }
  c.seat(std::move(found));
}

void avatar_world::give_back(avatar &a, ph::mujoco_world_contact &c) {
  a.touches.clear();
  for (const ph::mujoco_world_touch &t : c.give_back()) {
    robot_touch rt;
    rt.impulse = t.impulse;
    rt.point = t.point;
    rt.peak_force = t.peak_force;
    rt.contacts = t.contacts;
    if (t.tag >= 0 && t.tag < static_cast<int>(_links.size())) { // over its next drive, there
      const link_use &u = _links[static_cast<std::size_t>(t.tag)];
      if (u.robot) { // a client's peer's: the relay pushes it
        std::pair<ph::vec3, ph::vec3> &q = u.robot->queued[u.link];
        q.first = q.first + t.impulse;
        q.second = q.second + t.moment;
      }
      rt.robot = u.pid;
      rt.link = u.link;
    } else { // world bodies have theirs already (mujoco_world_contact::give_back)
      rt.body = t.body.value;
      rt.fixed = t.face;
    }
    a.touches.push_back(rt);
  }
  _links.clear();
}

void avatar_world::ground_friction(avatar &a) {
  const avatar_humanoid &h = kind_of(a).humanoid;
  ph::mujoco_robot &r = a.g1->robot();
  std::vector<double> mu;
  if (!h.terrain_surfaces.empty()) {
    const std::size_t count = _world->material_count();
    if (count != _material_count) {
      _material_names.clear();
      for (std::size_t i = 0; i < count; ++i)
        _material_names.emplace(_world->get_material(static_cast<ph::material_id>(i)).name,
                                static_cast<std::uint32_t>(i));
      _material_count = count;
    }
    mu.assign(h.terrain_surfaces.size(), std::numeric_limits<double>::quiet_NaN());
    for (std::size_t s = 0; s < h.terrain_surfaces.size(); ++s) {
      if (h.terrain_surfaces[s].empty())
        continue;
      const auto it = _material_names.find(h.terrain_surfaces[s]);
      if (it != _material_names.end() && it->second != 0) // the default material: the model's
        mu[s] = _world->get_material(static_cast<ph::material_id>(it->second)).friction;
    }
  }
  if (!same_table(mu, r.ground_friction()))
    r.set_ground_friction(mu);
}

std::vector<avatar_world::robot_touch> avatar_world::robot_touches(const std::string &pid) const {
  return _avatars.at(pid).touches;
}

void avatar_world::book_robot(avatar &a, const ph::g1_energy &before, const ph::g1_energy &after,
                              double moved) const {
  avatar_energy &e = a.energy;
  avatar_ledger &book = e.ledger;
  const double motors = after.motors - before.motors, copper = after.copper - before.copper,
               idle = after.idle - before.idle, t = after.time - before.time;
  const double drawn = motors + copper + idle;
  book.robot_motors += motors;
  book.robot_copper += copper;
  book.robot_idle += idle;
  e.robot_mass = a.g1->robot().mass();
  if (t > 0.0) // a drive that reached no MuJoCo step keeps the last one's power
    e.power = drawn / t;
  book.peak_power = std::max(book.peak_power, e.power);
  book.distance += moved;
  book.time += _dt;
  if (!kind_of(a).humanoid.charge || !energy_of(a).enabled)
    return;                      // shown, not charged
  const double refill = a.grant; // from the shared reserve (refill()), or from nowhere (drive())
  const double unclamped = e.reserve + refill - drawn;
  e.reserve = std::clamp(unclamped, 0.0, energy_of(a).reserve_max);
  book.refilled += refill;
  book.robot_charged += drawn;
  book.overflow += std::max(0.0, unclamped - energy_of(a).reserve_max);
  book.unpaid += std::max(0.0, -unclamped);
  if (e.exhausted)
    book.exhausted_time += _dt;
  if (e.reserve <= 0.0)
    e.exhausted = true;
  else if (e.exhausted && e.reserve >= energy_of(a).recover_fraction * energy_of(a).reserve_max)
    e.exhausted = false;
}

void avatar_world::set_proxy(avatar &a) {
  const ph::body_state f = walker_feet(*a.g1);
  const double height = kind_of(a).body.height;
  const double c = std::min(kProxyClearance, 0.25 * height);
  ph::body_state s;
  // Where the robot is (its time runs a step ahead of the world's), a step back along its
  // velocity, so the step ends with the proxy on it.
  s.position = f.position + ph::vec3{0.0, 0.0, c + 0.5 * (height - c)} - f.linear_velocity * _dt;
  s.rotation = f.rotation;
  s.linear_velocity = f.linear_velocity;
  _world->set_state(bid(a.id), s);
  a.proxy_velocity = f.linear_velocity;
}

void avatar_world::read_touches() {
  const std::uint64_t tick = _world->tick();
  if (tick == _touches_tick)
    return;
  _touches_tick = tick;
  for (auto &kv : _avatars)
    kv.second.touched = false;
  const std::vector<ph::contact_event> events = _world->contacts();
  if (events.empty())
    return;
  const auto robot = [this](std::uint32_t body) -> avatar * {
    for (auto &kv : _avatars)
      if (kv.second.g1 && kv.second.id == body)
        return &kv.second;
    return nullptr;
  };
  for (const ph::contact_event &e : events) {
    if (e.outside)
      continue; // a contact slot's touch (give_back), not the proxy's
    for (int side = 0; side < 2; ++side) {
      avatar *a = robot(side == 0 ? e.body_a.value : e.body_b.value);
      if (!a)
        continue;
      const std::uint32_t other = side == 0 ? e.body_b.value : e.body_a.value;
      std::vector<std::uint32_t> &t = a->touching;
      const auto it = std::lower_bound(t.begin(), t.end(), other);
      if (e.type == ph::contact_event::kind::removed) {
        if (it != t.end() && *it == other)
          t.erase(it);
        continue;
      }
      a->touched = true;
      if (it == t.end() || *it != other)
        t.insert(it, other);
    }
  }
}

ph::vec3 avatar_world::proxy_push(avatar &a) {
  read_touches();
  if (!a.touched && a.touching.empty())
    return {};
  // The step's change to the velocity the proxy was given, less gravity's: the touch's alone.
  const ph::body_state s = _world->state(bid(a.id));
  ph::vec3 dv = s.linear_velocity - a.proxy_velocity - _world->config().gravity * _dt;
  const double m = std::sqrt(dv.x * dv.x + dv.y * dv.y + dv.z * dv.z);
  if (!std::isfinite(m))
    return {};
  if (m > kMaxKick)
    dv = dv * (kMaxKick / m);
  return dv * a.g1->robot().mass();
}

void avatar_world::set_humanoid(const avatar_humanoid &h) {
  if (h == _kind.humanoid)
    return;
  if (h.on && !ph::g1_walker::available())
    throw cvc::unsupported_exception("avatar_world: humanoid@1 needs MuJoCo (CVC_WITH_MUJOCO)");
  // Every avatar's feet now, and the new robots there, before anything changes: a model that
  // does not load leaves the avatars as they were. One of its own kind stays as it is.
  std::map<std::string, ph::body_state> feet;
  for (const auto &kv : _avatars)
    feet[kv.first] = state(kv.first);
  std::map<std::string, std::shared_ptr<ph::g1_walker>> made;
  if (h.on)
    for (const auto &kv : _avatars)
      if (kv.second.dynamic && !kv.second.own)
        made[kv.first] = make_walker(h, feet[kv.first]);
  _kind.humanoid = h;
  for (auto &kv : _avatars) {
    if (kv.second.own)
      continue;
    const auto it = made.find(kv.first);
    kv.second.g1 = it != made.end() ? it->second : nullptr;
    kv.second.drives = 0;
    if (kv.second.g1)
      feet[kv.first] = walker_feet(*kv.second.g1);
  }
  recreate_avatars(feet);
  for (const auto &kv : made)
    ghost_overlaps(_avatars.at(kv.first));
}

const ph::g1_walker *avatar_world::walker_of(const std::string &pid) const {
  const auto it = _avatars.find(pid);
  return it == _avatars.end() ? nullptr : it->second.g1.get();
}

ph::g1_walker *avatar_world::walker_of(const std::string &pid) {
  const auto it = _avatars.find(pid);
  return it == _avatars.end() ? nullptr : it->second.g1.get();
}

ph::body_state avatar_world::state(const std::string &pid) const {
  const avatar &a = _avatars.at(pid);
  if (a.g1)
    return walker_feet(*a.g1);
  ph::body_state s = _world->state(bid(a.id));
  s.position = s.position - ph::vec3{0.0, 0.0, 0.5 * kind_of(a).body.height};
  return s;
}

void avatar_world::rekind(const std::string &pid, std::shared_ptr<const avatar_kind> own) {
  avatar &a = _avatars.at(pid);
  const avatar_kind k = own ? *own : _kind;
  if (k.humanoid.on && a.dynamic && !ph::g1_walker::available())
    throw cvc::unsupported_exception("avatar_world: humanoid@1 needs MuJoCo (CVC_WITH_MUJOCO)");
  // Every avatar's feet now, and its robot there, before anything changes: a model that does not
  // load leaves it as it was. A robot that stays one of the same robot keeps walking.
  std::map<std::string, ph::body_state> feet;
  for (const auto &kv : _avatars)
    feet[kv.first] = state(kv.first);
  std::shared_ptr<ph::g1_walker> g1;
  if (k.humanoid.on && a.dynamic)
    g1 = a.g1 && kind_of(a).humanoid == k.humanoid ? a.g1 : make_walker(k.humanoid, feet[pid]);
  a.own = std::move(own);
  if (!a.own_mass)
    a.mass = k.body.mass;
  const bool fresh = g1 && g1 != a.g1;
  if (g1 != a.g1)
    a.drives = 0;
  a.g1 = std::move(g1);
  if (a.g1)
    feet[pid] = walker_feet(*a.g1);
  recreate_avatars(feet); // all of them, so the creation order stays the pids'
  if (fresh)
    ghost_overlaps(_avatars.at(pid));
}

void avatar_world::set_kind(const std::string &pid, const avatar_kind &k) {
  avatar &a = _avatars.at(pid);
  if (a.own && *a.own == k)
    return;
  const avatar_energy_policy before = energy_of(a);
  avatar_kind same = kind_of(a);
  same.energy = k.energy;
  if (a.own && same == k) // its energy policy alone: nothing to build again
    a.own = std::make_shared<const avatar_kind>(k);
  else
    rekind(pid, std::make_shared<const avatar_kind>(k));
  avatar &now = _avatars.at(pid);
  retune(now, before, energy_of(now));
}

void avatar_world::clear_kind(const std::string &pid) {
  avatar &a = _avatars.at(pid);
  if (!a.own)
    return;
  const avatar_energy_policy before = energy_of(a);
  rekind(pid, nullptr);
  avatar &now = _avatars.at(pid);
  retune(now, before, energy_of(now));
}

bool avatar_world::has_own_kind(const std::string &pid) const {
  return _avatars.at(pid).own != nullptr;
}

const avatar_kind &avatar_world::kind_of(const std::string &pid) const {
  return kind_of(_avatars.at(pid));
}

} // namespace ariadne
} // namespace cvc

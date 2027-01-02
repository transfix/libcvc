/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include "binding_meta.h"

#include <cvc/core/app.h>
#include <cvc/core/exception.h>
#include <cvc/nav/sim_world.h>
#include <cvc/physics/backend.h>
#include <cvc/physics/plant_host.h>
#include <cvc/physics/world_geometry.h>
#include <cvc/state/state.h>
#include <limits>
#include <sstream>

namespace cvc {
namespace physics {

namespace {

constexpr double kNone = std::numeric_limits<double>::quiet_NaN();

// The host's keys, relative to <prefix>.nav_plant.
const detail::key_meta kHostKeys[] = {
    {"vehicle", "knob", "", kNone, kNone,
     "What the agents drive: kinematic (nav's bicycle), a vehicle preset on Jolt (humvee, "
     "roboracer), a comma-separated list of presets cycled over the agents, dynamic / "
     "dynamic:<presets> for the presets' dynamic single-track model, dynamic4w / "
     "dynamic4w:<presets> for their four-wheel model with suspension, or dynamicboat / "
     "dynamicboat:<presets> for boats (launch, jonboat) on the host's water, or legged / "
     "legged:go2 for Unitree Go2s in MuJoCo. The dynamic models drive the terrain and, with "
     "Jolt, collide with the world; boats need Jolt; the Go2s need MuJoCo. A change rebuilds the "
     "plant."},
    {"driving", "telemetry", "", kNone, kNone,
     "What the agents drive now: the vehicle asked for, or kinematic for Jolt presets in a build "
     "without Jolt."},
    {"available", "build", "", kNone, kNone, "1 when this build has the Jolt physics backend."},
};

std::string trim(const std::string &s) {
  const auto b = s.find_first_not_of(" \t");
  if (b == std::string::npos)
    return std::string();
  const auto e = s.find_last_not_of(" \t");
  return s.substr(b, e - b + 1);
}

bool is_kinematic(const std::string &name) {
  const std::string n = trim(name);
  return n.empty() || n == "kinematic";
}

constexpr const char *kDynamic = "dynamic";
constexpr const char *kDynamic4w = "dynamic4w";
constexpr const char *kDynamicBoat = "dynamicboat";
constexpr const char *kLegged = "legged";

// The robot after "legged:", or the Go2 alone; throws for any other.
std::string legged_robot_of(const std::string &name) {
  const std::string n = trim(name);
  const std::string::size_type colon = n.find(':');
  const std::string rest = colon == std::string::npos ? std::string() : trim(n.substr(colon + 1));
  if (!rest.empty() && rest != "go2")
    throw cvc::physics_error("plant_host: no legged robot named '" + rest + "' (go2)");
  return "go2";
}

// The presets after "dynamic:" or "dynamic4w:", or the Humvee for either alone.
std::string dynamic_presets(const std::string &name) {
  const std::string n = trim(name);
  const std::string::size_type colon = n.find(':');
  const std::string rest = colon == std::string::npos ? std::string() : trim(n.substr(colon + 1));
  return rest.empty() ? std::string("humvee") : rest;
}

// The boat presets after "dynamicboat:", or the launch alone.
std::string boat_presets(const std::string &name) {
  const std::string n = trim(name);
  const std::string::size_type colon = n.find(':');
  const std::string rest = colon == std::string::npos ? std::string() : trim(n.substr(colon + 1));
  return rest.empty() ? std::string("launch") : rest;
}

// The boats a preset list names, in order; throws on an unknown one.
std::vector<dyn_boat_desc> boat_descs_of(const std::string &boats) {
  std::vector<dyn_boat_desc> out;
  std::stringstream ss(boats);
  std::string item;
  while (std::getline(ss, item, ','))
    out.push_back(dyn_boat_desc::preset(trim(item)));
  if (out.empty())
    throw cvc::physics_error("plant_host: no boat named");
  return out;
}

// The presets a vehicle string names, in order; throws on an unknown one.
std::vector<vehicle_desc> descs_of(const std::string &vehicle) {
  std::vector<vehicle_desc> out;
  std::stringstream ss(vehicle);
  std::string item;
  while (std::getline(ss, item, ','))
    out.push_back(plant_host::preset(trim(item)));
  if (out.empty())
    throw cvc::physics_error("plant_host: no vehicle named");
  return out;
}

// What sim drives when a borrowed world's owner gives its step: the plant, with that step run in
// each of sim's ticks, so the tick ends where it would on a world of the host's own. A Jolt preset
// (nav_plant) drives its vehicles from command() and reads them back in advance(), so the world
// steps before it; a dynamic model or a boat begins the tick under its new command in advance(),
// so the world steps after it.
class stepped_plant final : public cvc::nav::vehicle_plant {
public:
  stepped_plant(cvc::nav::vehicle_plant &p, std::function<void()> step, bool stepFirst)
      : _p(p), _step(std::move(step)), _first(stepFirst) {}
  cvc::nav::plant_kind kind() const override { return _p.kind(); }
  cvc::nav::plant_medium medium() const override { return _p.medium(); }
  void attach(int n, const cvc::nav::plant_state *start,
              const cvc::world_units::normalized_frame &f, double dt) override {
    _p.attach(n, start, f, dt);
  }
  cvc::nav::plant_state state(int i) const override { return _p.state(i); }
  cvc::nav::plant_limits limits(int i) const override { return _p.limits(i); }
  void command(int i, float steer, float accel) override { _p.command(i, steer, accel); }
  void advance() override {
    if (_first) {
      _step();
      _p.advance();
    } else {
      _p.advance();
      _step();
    }
  }
  int reference_substeps() const override { return _p.reference_substeps(); }
  void report_drift(int i, const cvc::nav::drift_sample &d) override { _p.report_drift(i, d); }
  double energy_step(int i) const override { return _p.energy_step(i); }
  int static_contacts_step(int i) const override { return _p.static_contacts_step(i); }
  bool tracks_energy() const override { return _p.tracks_energy(); }
  cvc::nav::plant_sample sample(int i) const override { return _p.sample(i); }
  bool tracks_samples() const override { return _p.tracks_samples(); }
  cvc::nav::plant_modulation modulation() const override { return _p.modulation(); }
  bool resizable() const override { return _p.resizable(); }
  int add_vehicle(const cvc::nav::plant_state &start, int vehicle) override {
    return _p.add_vehicle(start, vehicle);
  }
  void remove_vehicle(int i) override { _p.remove_vehicle(i); }

private:
  cvc::nav::vehicle_plant &_p;
  std::function<void()> _step;
  bool _first;
};

template <class T> void write_val(cvc::app &ctx, const std::string &path, const T &v) {
  try {
    cvc::state::instance(ctx)(path).value(v);
  } catch (const std::exception &) {
  }
}

} // namespace

plant_host::plant_host(plant_host_options options) : _o(std::move(options)) {}

// The plant goes before its world: it is the world's vehicles' owner of record. A borrowed world
// keeps going, so the vehicles leave it.
plant_host::~plant_host() { release(false); }

bool plant_host::available() { return backend_available(backend::jolt); }

std::vector<std::string> plant_host::presets() { return {"humvee", "roboracer"}; }

bool plant_host::is_dynamic(const std::string &vehicle) {
  const std::string n = trim(vehicle);
  return n == kDynamic || n.rfind(std::string(kDynamic) + ":", 0) == 0;
}

bool plant_host::is_dynamic4w(const std::string &vehicle) {
  const std::string n = trim(vehicle);
  return n == kDynamic4w || n.rfind(std::string(kDynamic4w) + ":", 0) == 0;
}

bool plant_host::is_dynamic_boat(const std::string &vehicle) {
  const std::string n = trim(vehicle);
  return n == kDynamicBoat || n.rfind(std::string(kDynamicBoat) + ":", 0) == 0;
}

bool plant_host::is_legged(const std::string &vehicle) {
  const std::string n = trim(vehicle);
  return n == kLegged || n.rfind(std::string(kLegged) + ":", 0) == 0;
}

cvc::nav::vehicle_plant *plant_host::active() {
  if (_legged)
    return _legged.get();
  if (_boat)
    return _boat.get();
  if (_dyn4)
    return _dyn4.get();
  if (_dyn)
    return _dyn.get();
  return _plant.get();
}

void plant_host::release(bool worldGone) {
  _shim.reset();
  if (_in && _in == _borrowed && !worldGone) {
    // The Jolt presets' vehicles and the boats stay in a world when their plant goes; the
    // dynamic models' chassis boxes leave with theirs.
    for (cvc::nav::vehicle_plant *p : {static_cast<cvc::nav::vehicle_plant *>(_plant.get()),
                                       static_cast<cvc::nav::vehicle_plant *>(_boat.get())})
      if (p && p->resizable())
        for (int i = (p == _plant.get() ? _plant->size() : _boat->size()) - 1; i >= 0; --i) {
          try {
            p->remove_vehicle(i);
          } catch (const std::exception &) {
          }
        }
  }
  if (worldGone) { // nothing to take out of it: the bodies went with the old world
    if (_legged)
      _legged->world_gone();
    if (_dyn4)
      _dyn4->world_gone();
    if (_dyn)
      _dyn->world_gone();
    if (_boat)
      _boat->world_gone();
  }
  _legged.reset();
  _boat.reset();
  _dyn4.reset();
  _dyn.reset();
  _plant.reset();
  _world.reset();
  _in = nullptr;
}

void plant_host::drop(cvc::nav::sim_world &sim) {
  sim.set_plant(nullptr);
  release(false);
}

void plant_host::borrow_world(world *w, std::vector<body_id> ground, world_step step) {
  _borrowed = w;
  _borrowed_ground = w ? std::move(ground) : std::vector<body_id>{};
  _step = w ? std::move(step) : world_step{};
}

void plant_host::before_world_step() {
  if (!_in || _in != _borrowed)
    throw cvc::physics_error(
        "plant_host::before_world_step: the vehicles are in no borrowed world");
  ++_steps;
  if (_legged)
    _legged->before_world_step();
  else if (_dyn4)
    _dyn4->before_world_step();
  else if (_dyn)
    _dyn->before_world_step();
  else if (_boat)
    _boat->before_world_step();
}

void plant_host::after_world_step() {
  if (!_in || _in != _borrowed)
    throw cvc::physics_error("plant_host::after_world_step: the vehicles are in no borrowed world");
  if (_legged)
    _legged->after_world_step();
  else if (_dyn4)
    _dyn4->after_world_step();
  else if (_dyn)
    _dyn->after_world_step();
  else if (_boat)
    _boat->after_world_step();
}

void plant_host::world_gone(cvc::nav::sim_world &sim) {
  sim.set_plant(nullptr);
  release(true);
  _driving = "kinematic";
}

cvc::nav::vehicle_plant *plant_host::attachable() {
  cvc::nav::vehicle_plant *p = active();
  if (!p || !_step || _in != _borrowed)
    return p;
  // Count the owner's steps each tick (before_world_step), for steps_last_tick().
  _shim = std::make_unique<stepped_plant>(
      *p,
      [this] {
        _steps = 0;
        _step();
        _steps_last = _steps;
      },
      p == _plant.get());
  return _shim.get();
}

std::unique_ptr<world> plant_host::build_world(const world_config &cfg,
                                               std::vector<body_id> &ground) const {
  auto w = std::make_unique<world>(cfg);
  ground.clear();
  if (_geometry) {
    const world_bodies b = add_world_geometry(*w, *_geometry, 0.005, _nav_materials);
    // One body per collide item, in item order: the height fields are the ground.
    std::size_t k = 0;
    for (const cvc::world::geometry_item &item : _geometry->items()) {
      if (!item.has(cvc::world::role_collide))
        continue;
      if (k < b.bodies.size() && item.height_field())
        ground.push_back(b.bodies[k].second);
      ++k;
    }
  } else {
    const material_id m = w->add_material({"ground", static_cast<float>(_o.ground_mu), 0.0f,
                                           static_cast<float>(_o.ground_rolling_resistance)});
    body_desc g;
    g.shape = box{{_o.ground_half_size, _o.ground_half_size, 0.5}};
    g.motion = motion_type::static_;
    g.position = {0.0, 0.0, _o.ground_z - 0.5};
    g.material = m;
    ground.push_back(w->add_body(g));
  }
  return w;
}

vehicle_desc plant_host::preset(const std::string &name) {
  if (name == "humvee")
    return vehicle_desc::humvee();
  if (name == "roboracer")
    return vehicle_desc::roboracer();
  throw cvc::physics_error(
      "plant_host: no vehicle preset named '" + name +
      "' (humvee, roboracer, kinematic, dynamic[:presets], dynamic4w[:presets], "
      "dynamicboat[:launch, jonboat] or legged[:go2])");
}

void plant_host::check(const std::string &vehicle) {
  if (is_legged(vehicle))
    legged_robot_of(vehicle);
  else if (is_dynamic_boat(vehicle))
    boat_descs_of(boat_presets(vehicle));
  else if (is_dynamic(vehicle) || is_dynamic4w(vehicle))
    descs_of(dynamic_presets(vehicle));
  else if (!is_kinematic(vehicle))
    descs_of(vehicle);
}

void plant_host::set_geometry(const cvc::world::world_geometry *g, std::vector<int> nav_materials) {
  _geometry = g;
  _nav_materials = std::move(nav_materials);
}

std::string plant_host::use(cvc::nav::sim_world &sim, const std::string &vehicle) {
  if (is_kinematic(vehicle)) {
    drop(sim);
    _asked = _driving = "kinematic";
    return _driving;
  }
  nav_plant_options po = _o.plant;
  if (!_geometry)
    po.ground_z = _o.ground_z;
  if (is_legged(vehicle)) {
    legged_robot_of(vehicle); // throws first
    if (!legged_robot::available()) {
      drop(sim);
      _asked = trim(vehicle);
      _driving = "kinematic";
      return _driving;
    }
    legged_plant_options o = _o.legged;
    o.plant = po;
    if (!o.robot.terrain && _geometry && _geometry->terrain()) {
      if (po.metres_per_world_unit != 1.0)
        throw cvc::physics_error("plant_host: the legged robots' terrain must be in metres "
                                 "(metres_per_world_unit 1)");
      o.robot.terrain = _geometry->terrain();
    }
    // The robots step in MuJoCo and meet a physics world through their contact slots: a borrowed
    // one, its owner stepping it (before_world_step and after_world_step step the robots over
    // each of its steps), or, with Jolt, a world of the host's own the plant steps.
    std::unique_ptr<world> w;
    if (!_borrowed && available()) {
      std::vector<body_id> ground;
      w = build_world(_o.world, ground);
    }
    o.physics = _borrowed ? _borrowed : w.get();
    o.step_world = !_borrowed;
    // The terrain's cells take the friction of their surfaces' materials in the world
    // (add_world_geometry names a material for each surface it uses).
    if (o.physics && o.ground_friction.empty() && o.terrain_surfaces.empty() && _geometry &&
        _geometry->terrain() && o.robot.terrain == _geometry->terrain()) {
      const cvc::world::surface_registry &s = _geometry->surfaces();
      for (std::size_t k = 0; k < s.size(); ++k)
        o.terrain_surfaces.push_back(s[static_cast<std::uint16_t>(k)].name);
    }
    auto l = std::make_unique<legged_plant>(std::move(o)); // its robots are built at attach
    drop(sim);
    _world = std::move(w);
    _legged = std::move(l);
    _in = _borrowed ? _borrowed : _world.get();
    sim.set_plant(attachable());
    _asked = _driving = trim(vehicle);
    return _driving;
  }
  if (is_dynamic_boat(vehicle)) {
    std::vector<dyn_boat_desc> boats = boat_descs_of(boat_presets(vehicle)); // throws first
    if (!available()) {
      drop(sim);
      _asked = trim(vehicle);
      _driving = "kinematic";
      return _driving;
    }
    // A world of the geometry (no flat ground: the boats float) and the water, its contacts
    // every step's.
    // On a borrowed world, its own fluid fields and colliders.
    std::unique_ptr<world> w;
    if (!_borrowed) {
      world_config cfg = _o.world;
      cfg.contacts = contact_reporting::all;
      w = std::make_unique<world>(cfg);
      if (_geometry)
        add_world_geometry(*w, *_geometry, 0.005, _nav_materials);
      if (_water)
        w->add_field(*_water);
    }
    dyn_boat_plant_options o;
    o.plant = po;
    o.physics = _borrowed ? _borrowed : w.get();
    o.step_world = !_borrowed;
    auto b = std::make_unique<dyn_boat_plant>(std::move(boats), o); // its boats go in at attach
    drop(sim);
    _world = std::move(w);
    _in = _borrowed ? _borrowed : _world.get();
    _boat = std::move(b);
    try {
      sim.set_plant(attachable());
    } catch (...) {
      // A start with no water under it: back on the bicycle, as a fallback (so pull() does not
      // try again every call until the knob changes).
      drop(sim);
      _asked = trim(vehicle);
      _driving = "kinematic";
      throw;
    }
    _asked = _driving = trim(vehicle);
    return _driving;
  }
  if (is_dynamic(vehicle) || is_dynamic4w(vehicle)) {
    std::vector<vehicle_desc> descs = descs_of(dynamic_presets(vehicle)); // throws first
    // With Jolt, a world the chassis collide in; every step's contacts, since a vehicle pressed
    // against a wall stays in contact.
    // On a borrowed world (its own contact reporting set to every step's by the plant), its own
    // bodies; else, with Jolt, a world of the host's own.
    std::unique_ptr<world> w;
    std::vector<body_id> ground = _borrowed ? _borrowed_ground : std::vector<body_id>{};
    if (!_borrowed && available()) {
      world_config cfg = _o.world;
      cfg.contacts = contact_reporting::all;
      w = build_world(cfg, ground);
    }
    world *in = _borrowed ? _borrowed : w.get();
    std::unique_ptr<dyn_bike_plant> d;
    std::unique_ptr<dyn_4w_plant> d4;
    if (is_dynamic4w(vehicle)) {
      dyn_4w_plant_options o;
      o.plant = po;
      o.mu = _o.ground_mu;
      o.physics = in;
      o.ground_bodies = ground;
      o.step_world = !_borrowed;
      d4 = std::make_unique<dyn_4w_plant>(std::move(descs), o);
    } else {
      dyn_bike_plant_options o;
      o.plant = po;
      o.mu = _o.ground_mu;
      o.physics = in;
      o.ground_bodies = ground;
      o.step_world = !_borrowed;
      d = std::make_unique<dyn_bike_plant>(std::move(descs), o);
    }
    // The old plant's vehicles leave (a borrowed world) before the new ones go in, at attach.
    drop(sim);
    _world = std::move(w);
    _in = in;
    _dyn = std::move(d);
    _dyn4 = std::move(d4);
    sim.set_plant(attachable());
    _asked = _driving = trim(vehicle);
    return _driving;
  }
  std::vector<vehicle_desc> descs = descs_of(vehicle); // throws before anything changes
  if (!available()) {
    drop(sim);
    _asked = trim(vehicle);
    _driving = "kinematic";
    return _driving;
  }
  std::vector<body_id> ground = _borrowed ? _borrowed_ground : std::vector<body_id>{};
  std::unique_ptr<world> w;
  if (!_borrowed)
    w = build_world(_o.world, ground);
  world &in = _borrowed ? *_borrowed : *w;
  po.ground_bodies = ground;
  po.step_world = !_borrowed;
  auto p = std::make_unique<nav_plant>(in, std::move(descs), po); // its vehicles go in at attach
  // Detach the old plant before its world goes (and its vehicles leave a borrowed one); then
  // attach the new one.
  drop(sim);
  _world = std::move(w);
  _in = &in;
  _plant = std::move(p);
  sim.set_plant(attachable());
  _asked = _driving = trim(vehicle);
  return _driving;
}

void plant_host::pull(cvc::app &ctx, const std::string &prefix, cvc::nav::sim_world &sim) {
  const std::string k = (prefix.empty() ? std::string() : prefix + ".") + "nav_plant.";
  if (_described.insert(k).second) {
    for (const detail::key_meta &m : kHostKeys)
      detail::describe(ctx, k + m.key, m);
    write_val(ctx, k + "available", available() ? 1 : 0);
  }
  std::string want;
  try {
    want = cvc::state::instance(ctx)(k + "vehicle").value();
  } catch (const std::exception &) {
  }
  if (want.empty())
    write_val(ctx, k + "vehicle", _asked);
  else if (trim(want) != _asked) {
    try {
      use(sim, want);
    } catch (const std::exception &) {
      // an unknown name is ignored: the agents keep what they drive
    }
  }
  write_val(ctx, k + "driving", _driving);
  if (_plant)
    _plant->pull(ctx, prefix);
}

} // namespace physics
} // namespace cvc

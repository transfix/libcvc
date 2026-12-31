/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics::plant_host: the plant a sim_world drives on, chosen by name. Either nav's
// kinematic bicycle, or physics vehicles in a world the host builds and owns. An application
// keeps one per sim_world and picks the plant in code or in the state tree:
//
//   cvc::physics::plant_host host;           // a flat ground, 1 m per nav world unit
//   host.use(sim, "humvee");                 // sim's agents drive Humvees on Jolt
//   host.use(sim, "kinematic");              // back to nav's bicycle
//   host.pull(app, "demo", sim);             // or live: <prefix>.nav_plant.vehicle
//
// The name is "kinematic" (or empty), a vehicle_desc preset ("humvee", "roboracer"), or a
// comma-separated list of presets: agent i drives the i-th, cycled. Without a Jolt backend in
// the build, a preset falls back to the kinematic bicycle, and fallback() says so.
//
// "dynamic" puts the agents on the presets' dynamic single-track model instead (dyn_bike_plant:
// tires, load transfer, actuator lag and its port-Hamiltonian energy books), and "dynamic4w" on
// the four-wheel model with suspension (dyn_4w_plant). "dynamic" or "dynamic4w" alone is the
// Humvee's; "dynamic:<presets>" and "dynamic4w:<presets>" name them ("dynamic:roboracer",
// "dynamic4w:humvee,roboracer"). They drive on options::plant.ground_height (else the flat
// ground_z) with options::ground_mu's grip: the single track takes the slope along its heading,
// the four wheels each the ground under it. With Jolt in the build their chassis are bodies in a
// physics world built as below, so they collide with the geometry, with each other and with
// anything added to physics(); without Jolt they drive the same ground and collide with nothing.
//
// "dynamicboat" puts them on boats instead (dyn_boat_plant: a hull, a propeller and a rudder in a
// physics world that floats them), the launch alone, or "dynamicboat:<presets>" (launch, jonboat).
// The boats float on set_water's fluid field (calm, or with a free surface such as a swell) and on
// any fluid field the geometry has; a start with neither under it is refused. Their world has no
// flat ground: with geometry they collide with its terrain and buildings (a shore, a pier). Boats
// need Jolt; without it "dynamicboat" falls back to the kinematic bicycle, as the presets do.
//
// "legged" or "legged:go2" puts them on legged robots in MuJoCo instead (legged_plant: the
// Unitree Go2 under options::legged's controller, the stand-in trot unless it names a trained
// policy). Each robot is its own MuJoCo model on the geometry's terrain (a cvc::world's first
// height field; it must be in metres), else the flat ground_z. With Jolt it is in the world as
// below (borrowed or the host's own) through its contact slots: it meets the world's moving
// bodies both ways, its buildings and the other robots, each world step (the world steps nav's
// tick a whole number of times). The terrain's cells take their surfaces' materials' friction in
// the world (options::legged.ground_friction, if given, instead). The model is
// options::legged.robot.model, else unitree_go2/scene.xml under CVC_MUJOCO_MENAGERIE. Without
// MuJoCo in the build "legged" falls back to the kinematic bicycle; without Jolt the robots meet
// each other and their ground only.
//
// The world is rebuilt on every switch. It holds a flat ground at options::ground_z, or, after
// set_geometry, a cvc::world's static collide items (add_world_geometry). The navigator's
// occupancy grid is not added: nav keeps its agents off what it sees, and the vehicles collide
// with each other and with the geometry given. The vehicles plan with their own limits and
// size (nav_plant_options::plan_with_vehicle).
//
// A world the host does not own (borrow_world): the next use() puts the vehicles in it, beside
// whatever is in it already, a scene world's terrain, buildings and other bodies, instead of in a
// world of its own. Its static bodies are what they collide with, and its owner steps it, with
// everything else in it: the plants run with step_world off, and each of the owner's steps is
// wrapped in before_world_step() and after_world_step(). Given the owner's step function, the host
// runs it in each tick, between the plant's advance() and sim's readback, so nav sees each tick's
// end as on a world of the host's own, the bodies stepping bit for bit the same. Without one the
// owner steps on its own schedule and nav reads a tick behind it.
//
//   host.borrow_world(&scene.world(), scene.ground_bodies(), [&] { step_the_scene_one_tick(); });
//   host.use(sim, "dynamic4w");   // the vehicles drive in the scene's world
//
// Lifetime: the host owns the world and the nav_plant. It must outlive sim's use of them, or
// switch sim back to "kinematic" first. A borrowed world must outlive the host's use of it; the
// host takes its vehicles out of it on a switch and when it goes. Call use() and pull() from the
// thread that steps sim.

#ifndef __CVC_PHYSICS_PLANT_HOST_H__
#define __CVC_PHYSICS_PLANT_HOST_H__

#include <cvc/physics/dyn_4w_plant.h>
#include <cvc/physics/dyn_bike_plant.h>
#include <cvc/physics/dyn_boat_plant.h>
#include <cvc/physics/legged_plant.h>
#include <cvc/physics/nav_plant.h>
#include <cvc/physics/world.h>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace nav {
class sim_world;
}
namespace world {
class world_geometry;
}
namespace physics {

struct plant_host_options {
  world_config world;      // the physics world (Jolt, cross-platform determinism, 0.01 s)
  nav_plant_options plant; // latency, margins, the plan; metres_per_world_unit is nav's frame
  // The flat ground, used when no geometry is set: its top's height (m), its grip and rolling
  // resistance, and its half extent (m).
  double ground_z = 0.0;
  double ground_mu = 0.9;
  double ground_rolling_resistance = 0.015;
  double ground_half_size = 2000.0;
  // The legged robots ("legged"): their model, controller and power model, the bicycle they
  // stand in for. Its plant options are the host's (plant, ground_z).
  legged_plant_options legged;
};

class plant_host {
public:
  explicit plant_host(plant_host_options options = {});
  ~plant_host();
  plant_host(const plant_host &) = delete;
  plant_host &operator=(const plant_host &) = delete;

  // Whether this build has the Jolt backend; the presets use() accepts (each also as
  // "dynamic:<preset>").
  static bool available();
  static std::vector<std::string> presets();
  // Whether a name asks for the dynamic single-track plant ("dynamic" or "dynamic:..."), or the
  // four-wheel one ("dynamic4w" or "dynamic4w:...").
  static bool is_dynamic(const std::string &vehicle);
  static bool is_dynamic4w(const std::string &vehicle);
  // Whether a name asks for the boat plant ("dynamicboat" or "dynamicboat:...").
  static bool is_dynamic_boat(const std::string &vehicle);
  // Whether a name asks for the legged plant ("legged" or "legged:go2").
  static bool is_legged(const std::string &vehicle);
  // A preset by name (as in use()); unknown names throw cvc::physics_error.
  static vehicle_desc preset(const std::string &name);
  // Throws cvc::physics_error unless use() accepts `vehicle`: for checking a name up front.
  static void check(const std::string &vehicle);

  // The next world's static colliders: a cvc::world's collide items, in place of the flat
  // ground, with nav material ids per surface id (add_world_geometry's). Borrowed until the
  // next call; null goes back to the flat ground. Takes effect at the next use().
  void set_geometry(const cvc::world::world_geometry *g, std::vector<int> nav_materials = {});
  // A world the host does not own, for the next use() of a physics plant (null: a world of its
  // own again, the default), and the bodies its vehicles drive on (the terrain or a ground: a
  // dynamic plant's tires roll on them, and touching them is not a collision). set_geometry,
  // the flat ground and set_water do not apply to it: its bodies and fields are its own. The
  // plants run with step_world off: the world's owner steps it, and wraps each step in
  // before_world_step() and after_world_step(), a tick being the plant's reference_substeps()
  // of the world's fixed steps. `step`, when given, is how the owner steps it one tick: the host
  // calls it in each of sim's ticks after the plant's advance() (which begins the tick under its
  // new command) and before sim reads the vehicles back, so a tick runs as on a world of the
  // host's own. Borrowed until the next call; the world must outlive the host's use of it.
  using world_step = std::function<void()>;
  void borrow_world(world *w, std::vector<body_id> ground = {}, world_step step = nullptr);
  world *borrowed() const { return _borrowed; }
  // Around each of a borrowed world's steps: the plant's own substep (the dynamic models), the
  // boats' controls, or the legged robots' steps over it; nothing on a Jolt preset, whose
  // vehicles the world itself steps, or on the bicycle. Not to be called for a world of the
  // host's own.
  void before_world_step();
  void after_world_step();
  // The borrowed world's steps in sim's last tick (each before_world_step() counts one).
  int steps_last_tick() const { return _steps_last; }
  // The borrowed world was made afresh (its bodies are gone, a scene world's restart): sim goes
  // back on the bicycle, and the plants are dropped without touching the world. borrow_world()
  // again with its new ground's ids, then use(), puts the vehicles in it.
  void world_gone(cvc::nav::sim_world &sim);

  // The boats' water: a fluid field (field.h) the next "dynamicboat" world gets beside the
  // geometry, still or with a free surface. Null: none (the geometry's fluid fields alone). Takes
  // effect at the next use().
  void set_water(std::shared_ptr<const field> water) { _water = std::move(water); }
  const std::shared_ptr<const field> &water() const { return _water; }

  // Put sim's agents on `vehicle`, at their poses, at rest, in a new world. An unknown name
  // throws and changes nothing. Returns what they drive now: `vehicle`, or "kinematic" when it
  // asked for vehicles and this build has no Jolt. Boats whose starts have no water under them
  // throw too, after the old plant has gone: the agents are then on the kinematic bicycle
  // (driving() says so, and fallback() is true).
  std::string use(cvc::nav::sim_world &sim, const std::string &vehicle);

  const std::string &vehicle() const { return _asked; }   // what use() was last asked for
  const std::string &driving() const { return _driving; } // what the agents drive
  bool fallback() const { return _asked != _driving; }
  nav_plant *plant() { return _plant.get(); } // null on the bicycle and on the dynamic plants
  // The physics world the vehicles are in (the borrowed one, or the host's own): null on the
  // bicycle, and on the dynamic and legged plants in a build without Jolt.
  world *physics() { return _in; }
  dyn_bike_plant *dynamic() { return _dyn.get(); }  // null unless the agents drive "dynamic"
  dyn_4w_plant *dynamic4w() { return _dyn4.get(); } // null unless they drive "dynamic4w"
  dyn_boat_plant *dynamic_boat() { return _boat.get(); } // null unless they drive "dynamicboat"
  legged_plant *legged() { return _legged.get(); }       // null unless they drive "legged"
  // Whichever plant the agents drive on (null on the bicycle).
  cvc::nav::vehicle_plant *active();
  const plant_host_options &options() const { return _o; }

  // The state tree:
  //   <prefix>.nav_plant.vehicle     knob: what to drive; a change switches the plant
  //   <prefix>.nav_plant.driving     telemetry: what the agents drive (after any fallback)
  //   <prefix>.nav_plant.available   build: 1 when this build has Jolt
  // and, on vehicles, the plant's own keys (nav_plant::pull). An unset vehicle is seeded with
  // the current one; an unknown name is ignored and the plant kept.
  void pull(cvc::app &ctx, const std::string &prefix, cvc::nav::sim_world &sim);

private:
  // A new world holding the geometry (or the flat ground), with `cfg`; `ground` gets the bodies
  // that are the ground (the terrain, or the flat ground's box).
  std::unique_ptr<world> build_world(const world_config &cfg, std::vector<body_id> &ground) const;
  // Detach sim and drop every plant and the world.
  void drop(cvc::nav::sim_world &sim);
  // Drop the plants and the host's own world; on a borrowed world, take the vehicles out of it
  // first (unless it is gone).
  void release(bool worldGone);
  // What sim drives: the active plant, or (with the owner's step function) the plant behind a
  // shim that runs it in each tick.
  cvc::nav::vehicle_plant *attachable();

  plant_host_options _o;
  const cvc::world::world_geometry *_geometry = nullptr;
  std::vector<int> _nav_materials;
  std::unique_ptr<world> _world;
  world *_in = nullptr; // the world the vehicles are in: _world, or the borrowed one
  world *_borrowed = nullptr;
  std::vector<body_id> _borrowed_ground;
  world_step _step;
  std::unique_ptr<cvc::nav::vehicle_plant> _shim; // the plant, and the owner's step each tick
  int _steps = 0, _steps_last = 0;
  std::unique_ptr<nav_plant> _plant;
  std::unique_ptr<dyn_bike_plant> _dyn;
  std::unique_ptr<dyn_4w_plant> _dyn4;
  std::unique_ptr<dyn_boat_plant> _boat;
  std::unique_ptr<legged_plant> _legged;
  std::shared_ptr<const field> _water;
  std::string _asked = "kinematic", _driving = "kinematic";
  std::set<std::string> _described;
};

} // namespace physics
} // namespace cvc

#endif // __CVC_PHYSICS_PLANT_HOST_H__

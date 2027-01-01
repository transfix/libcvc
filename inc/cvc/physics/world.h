/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics::world — a rigid-body world stepped in fixed quanta.
//
//   cvc::physics::world w;                       // Jolt if the build has it, else throws
//   const auto ice = w.add_material({"ice", 0.1f});
//   auto ground = std::make_shared<cvc::height_field>(...);  // the world's own terrain
//   w.add_body({cvc::physics::terrain{ground}, cvc::physics::motion_type::static_});
//   const auto box = w.add_body({cvc::physics::box{{0.2, 0.2, 0.2}}});
//   for (int i = 0; i < 100; ++i) w.step();      // 1 s at the default 0.01 s quantum
//
// Time: one step() advances fixed_dt seconds. A world driven by an application's
// cvc::world_clock calls follow(clock) once per frame, which takes the steps due
// since the last call (fixed_dt must be a whole number of the clock's quanta). The
// simulation hosts' quantum is 1/120 s (cvc::kSimQuantum, cvc/core/sim_tick.h): a host on it
// (a scene's world, the cars template's or a swarm's plant_host) builds its world with that
// fixed_dt. world_config's own default stays 0.01 s, for a navigator at the trainers' 0.06 s
// and a world outside the hosts, and the determinism goldens are pinned on it.
//
// Determinism: a run is a function of the initial state, the order of calls, the
// world_config and the backend build. state_hash() digests the whole simulation
// state, so two runs (or a run and a replay, or a native run and a wasm one under
// cross-platform determinism) can be compared step by step. A determinism mode
// the backend cannot deliver is refused at construction, never downgraded.
//
// Threads: the world is thread-safe. Every call locks it, and step() holds the
// lock for the whole engine step, so a call from another thread waits at most
// one step; accessors return copies, never references into the world. Any
// thread may add bodies, push forces, read state or step. world_config::threads
// adds worker threads inside step() itself. To read a running world from many
// threads without ever waiting on a step, read the telemetry a world_binding
// publishes to the state tree.
//
// The whole world at one tick: snapshot() copies its model (config, materials,
// fields, vehicle descriptions) and its state (every body, every vehicle and its
// wheels, what the fields did, the last step's contacts) under one lock, and a
// world_binding publishes that copy to the state tree as it steps.
//
// Errors throw cvc::physics_error (bad arguments, unknown or stale body ids,
// engine failures) or cvc::unsupported_exception (a backend or mode this build
// cannot provide).

#ifndef __CVC_PHYSICS_WORLD_H__
#define __CVC_PHYSICS_WORLD_H__

#include <cstddef>
#include <cstdint>
#include <cvc/physics/backend.h>
#include <cvc/physics/boat.h>
#include <cvc/physics/body.h>
#include <cvc/physics/field.h>
#include <cvc/physics/shape.h>
#include <cvc/physics/types.h>
#include <cvc/physics/vehicle.h>
#include <memory>
#include <optional>
#include <vector>

namespace cvc {

class world_clock;

namespace physics {

enum class determinism : std::uint8_t {
  same_binary,    // the same build on the same platform reproduces a run
  cross_platform, // every platform the backend build targets reproduces a run
};

// How two surfaces' material values combine at a contact.
enum class combine_rule : std::uint8_t {
  product,        // a * b; with the default material (friction 1) the other surface's value is
                  // used exactly, which is how a vehicle sees the terrain's μ
  min,            // min(a, b)
  max,            // max(a, b)
  geometric_mean, // sqrt(a * b)
  average,        // (a + b) / 2
};

enum class contact_reporting : std::uint8_t {
  none,
  added_removed, // a contact starting or ending
  all,           // also every step a contact persists
};

struct world_config {
  physics::backend backend = physics::backend::jolt;
  vec3 gravity{0.0, 0.0, -9.80665}; // m/s^2, standard gravity along -z
  double fixed_dt = 0.01;           // seconds per step
  int collision_steps = 2;          // collision sub-steps per step (Jolt: 0.005 s each by default)
  int velocity_steps = 10;          // solver velocity iterations
  int position_steps = 2;           // solver position iterations
  double penetration_slop = 0.002;  // metres two bodies may overlap before the solver pushes them
                                    // apart (Jolt's own default, 0.02, is sized for game props)
  int threads = 0; // worker threads inside step(): 0 = none (single-threaded job system)
  // Worker threads for the fields' free-surface reads, the field step's main cost: each cell a
  // body has in a fluid with a surface reads its height and velocity there, and each hull
  // (hull.h) its vertices' heights and its wetted triangles' velocities, a hull a task. 0 = none,
  // the calling thread reads them all. The same values in the same order either way, so a run's
  // state_hash does not depend on it. A build without threads (single-threaded WebAssembly)
  // ignores it. Free to change by reconfigure().
  int field_threads = 0;
  physics::determinism determinism = physics::determinism::cross_platform;
  combine_rule friction = combine_rule::product;
  combine_rule restitution = combine_rule::max;
  contact_reporting contacts = contact_reporting::added_removed;
  vec3 origin; // the floating origin: the engine works in float offsets from it
  std::uint32_t max_bodies = 65536;
  std::uint32_t max_body_pairs = 65536;
  std::uint32_t max_contact_constraints = 65536;
  std::size_t temp_allocator_bytes = 32u << 20; // per-step scratch memory
};

// A contact between two bodies, reported by the step that saw it start, persist
// or end. body_a < body_b; the normal points from a toward b.
struct contact_event {
  enum class kind : std::uint8_t { added, persisted, removed };
  kind type = kind::added;
  body_id body_a, body_b;
  std::uint32_t sub_shape_a = 0, sub_shape_b = 0; // the engine's sub-shape (triangle, cell) ids
  material_id material_a = 0, material_b = 0;     // the surfaces in contact
  float friction = 0.0f, restitution = 0.0f;      // what the solver used (not set for removed)
  vec3 point;                                     // world metres (not set for removed)
  vec3 normal;                                    // unit, a toward b (not set for removed)
  double depth = 0.0;                             // penetration, metres (not set for removed)
  // Reported by world::add_outside_contact (a solver outside the world resolved it), not by the
  // engine: no depth, its point and normal the outside solver's.
  bool outside = false;
};

// A dynamic or kinematic body as a solver outside the world meets it (world::bodies_in): an
// articulated robot that MuJoCo steps (avatar_world, docs/MUJOCO.md "Contact with the world").
struct outside_body {
  body_id id;
  motion_type motion = motion_type::dynamic;
  body_state state; // as world::state reads it
  // Its shape as one convex primitive about its centre of mass: a sphere of `radius`, else a box
  // of half_extents (a hull's, a chassis's or a compound's bounding box about its centre of
  // mass), centred at `centre` with axes `rotation`, world.
  bool sphere = false;
  double radius = 0.0;
  vec3 half_extents;
  vec3 centre;
  quat rotation;
  double mass = 0.0;     // kg; 0 for a kinematic body (it does not give)
  vec3 com;              // its centre of mass, world
  vec3 inertia;          // principal moments about it, kg m^2 (0 for a kinematic body)
  quat inertia_rotation; // their axes, world
  material_id material = 0;
  double friction = 0.0;    // its material's
  double restitution = 0.0; // its material's
  std::uint32_t group = 0;  // its collision group
};

// A static body's surface near a box (world::static_faces): a box or a sphere as itself, any other
// shape (a hull, a mesh, a terrain's cells, a compound's parts) as its triangles.
struct static_face {
  body_id body;
  enum class kind : std::uint8_t { box, sphere, triangle };
  kind type = kind::triangle;
  vec3 centre;         // box, sphere: world
  quat rotation;       // box: its axes, world
  vec3 half_extents;   // box
  double radius = 0.0; // sphere
  // triangle: its corners, world, counter-clockwise seen from the side it faces, so
  // (b - a) x (c - a) points out of the body.
  vec3 a, b, c;
  material_id material = 0;
  double friction = 0.0;    // its material's
  double restitution = 0.0; // its material's
};

struct ray_hit {
  body_id body;
  double fraction = 0.0; // along the segment, in [0, 1]
  vec3 point;
  vec3 normal; // the surface normal at the hit
  material_id material = 0;
  std::uint32_t sub_shape = 0;
};

struct step_report {
  std::uint64_t tick = 0;   // the world's tick after the step
  double step_ms = 0.0;     // wall time the step took
  double fields_ms = 0.0;   // ... of it, the fields' pushes (buoyancy, drag, media; field.h)
  double engine_ms = 0.0;   // ... of it, the engine's own step (collisions and integration)
  std::size_t contacts = 0; // events in contacts()
  std::uint32_t active_bodies = 0;
  bool saturated = false; // a fixed-size engine buffer filled and contacts were dropped: raise
                          // max_body_pairs / max_contact_constraints
};

// Several bodies' states and the tick they belong to, read under one lock, so a
// batch never mixes two steps (world::states).
struct state_batch {
  std::uint64_t tick = 0;                        // the world's tick when read
  std::vector<std::optional<body_state>> states; // one per id, in order; empty for an
                                                 // unknown or removed id
};

// One body in a world_snapshot.
struct body_snapshot {
  body_id id;
  motion_type motion = motion_type::dynamic;
  body_settings settings; // as added, then as set_body changed them
  std::uint64_t user_data = 0;
  body_state state;
  field_load fields; // what the fields did to it in the last step
};

// One field in a world_snapshot.
struct field_snapshot {
  field_id id;
  physics::field desc;       // as given (world::set_field)
  std::size_t rut_cells = 0; // rut cells a wheel has pressed (field::ruts)
  double rut_deepest = 0.0;  // m, the deepest rut
  vec3 lo, hi;               // its box, world metres
};

// One vehicle in a world_snapshot.
struct vehicle_snapshot {
  vehicle_id id;
  vehicle_desc desc; // as added, then tuned (world::set_vehicle)
  physics::vehicle_state state;
};

// The whole world at one tick (world::snapshot). Every list is in ascending id order.
struct world_snapshot {
  std::uint64_t tick = 0;
  double time = 0.0; // tick * fixed_dt
  world_config config;
  step_report report;                // the last step's
  std::vector<material> materials;   // by id
  std::vector<body_snapshot> bodies; // the dynamic and kinematic ones, chassis included
  // The static bodies, never null. They change only when one is added, removed, moved
  // or given a new material, so successive snapshots share one list until then, and
  // static_version tells when it changed.
  std::shared_ptr<const std::vector<body_snapshot>> static_bodies;
  std::uint64_t static_version = 0;
  std::vector<field_snapshot> fields;
  std::vector<vehicle_snapshot> vehicles;
  std::vector<contact_event> contacts; // the last step's, sorted as contacts() sorts them
};

class world {
public:
  explicit world(const world_config &cfg = world_config());
  ~world();
  world(const world &) = delete;
  world &operator=(const world &) = delete;
  world(world &&) noexcept;
  world &operator=(world &&) noexcept;

  world_config config() const;
  physics::backend backend() const;
  std::uint32_t capabilities() const;

  // Apply the settings that may change while the world runs: gravity, the
  // collision, velocity and position steps, the penetration slop, the combine
  // rules and contact reporting. The rest are fixed at construction (backend,
  // fixed_dt, threads, determinism, the engine buffer sizes, the origin, which
  // moves with rebase()); a different value for one of them throws
  // cvc::physics_error naming it and changes nothing.
  void reconfigure(const world_config &cfg);

  // --- materials ------------------------------------------------------------

  // Material 0 exists from construction: "default", friction 1, restitution 0.
  // With the default product rule a body on material 0 takes the other surface's
  // friction exactly. Materials are never removed.
  material_id add_material(const material &m);
  // New values for a material; contacts use them from the next step. Every plant
  // reads this one table, so this is how rain on asphalt or a resurfaced road
  // reaches a vehicle's tires and a box alike.
  void set_material(material_id id, const material &m);
  material get_material(material_id id) const;
  std::size_t material_count() const;

  // --- bodies ---------------------------------------------------------------

  body_id add_body(const body_desc &d);
  void remove_body(body_id id);
  bool contains(body_id id) const;
  std::size_t body_count() const;

  body_state state(body_id id) const;
  // The states of `ids` and the tick, under one lock: what a renderer samples
  // (pose_tracker.h). An unknown or removed id reads as empty instead of
  // throwing, since a body can be removed between two frames.
  state_batch states(const std::vector<body_id> &ids) const;
  // Teleport a body and set its velocities. Activates it. A kinematic body moves on at
  // these velocities: a move_kinematic not yet stepped is dropped, and one already
  // stepped no longer holds it still.
  void set_state(body_id id, const body_state &s);
  // A force (N) applied at the centre of mass through the next step only.
  void add_force(body_id id, const vec3 &force);
  // A world-frame force (N) applied at a world-frame point (m, the same frame as
  // body_state::position, not the floating origin's offsets), through the next step
  // only. Off the centre of mass it also torques the body by (point - com) x force,
  // so a hull's buoyancy and drag, summed patch by patch, pitch and roll it. At the
  // centre of mass it is add_force. body_state::position is the body's origin, not its
  // centre of mass: they coincide for a sphere or a box, but a convex hull's centre of
  // mass is its volume centroid (in body-local coordinates, rotated by the body's
  // rotation) and a vehicle chassis's is vehicle_desc::center_of_mass, so a force at
  // such a body's position torques it. Forces and torques given before a step add up;
  // like add_force it wakes a sleeping dynamic body, does nothing to a static or
  // kinematic one, and throws cvc::physics_error for a value that is not finite or
  // an unknown id.
  void add_force_at(body_id id, const vec3 &force, const vec3 &point);
  // A world-frame torque (N·m) about the centre of mass through the next step only.
  // It spins the body without moving its centre of mass, and otherwise acts as
  // add_force does.
  void add_torque(body_id id, const vec3 &torque);
  // An impulse (N·s) applied at the centre of mass now.
  void add_impulse(body_id id, const vec3 &impulse);

  // --- contact with an outside solver (docs/MUJOCO.md, "Contact with the world") --------------

  // The dynamic and kinematic bodies (a vehicle's chassis among them; not the static ones) whose
  // bounding boxes meet the box [lo, hi], world, in id order. Empty on a backend without the
  // query (the null backend).
  std::vector<outside_body> bodies_in(const vec3 &lo, const vec3 &hi) const;
  // The static bodies' surfaces that meet the box [lo, hi], world: each static body whose bounds
  // meet it as its box or its sphere, or as those of its triangles the engine finds in the box (a
  // few that only come near it may be among them), in id order, at most `max` of them (the rest
  // are left out). For a solver outside the world to meet the statics with (a MuJoCo robot's
  // contact slots, mujoco_world_contact). Empty on a backend without the query.
  std::vector<static_face> static_faces(const vec3 &lo, const vec3 &hi,
                                        std::size_t max = 512) const;
  // A contact a solver outside the world resolved between body `id` and `by` (a body of the
  // world standing for what the solver moves, such as a robot's proxy, or none: an invalid id,
  // which the event then names as its body_b) over the coming step: the
  // impulse it gave `id` (N s, world) through its centre of mass now and the angular impulse
  // about that centre (N m s), applied now to a dynamic body (a kinematic or static one is not
  // moved). The next step reports the touch as a contact event between the two (outside: true),
  // added the first step it is given, persisted while it is given step after step, removed the
  // step after it is not, as contact reporting asks; a plant that reads the step's contacts
  // (dyn_chassis) sees it as any other. `point` is where it acted (world). Neither the touch's
  // record nor the impulses are part of save(). Throws cvc::physics_error for a value that is
  // not finite or an unknown id.
  void add_outside_contact(body_id id, body_id by, const vec3 &impulse, const vec3 &angular_impulse,
                           const vec3 &point);
  // Whether a dynamic or kinematic body meets the other dynamic and kinematic bodies (the
  // default), and whether it meets the static ones (the default too), from the next step on: a
  // body that stands in for something an outside solver puts in contact with the world (a robot's
  // proxy) meets only what that solver does not. Not part of save(), as the settings are not. The
  // Jolt backend filters; one without the filter leaves it meeting all. Throws
  // cvc::physics_error for an unknown or static body.
  void set_meets_moving(body_id id, bool on);
  void set_meets_statics(body_id id, bool on);
  // true for an unknown body.
  bool meets_moving(body_id id) const;
  bool meets_statics(body_id id) const;
  // Drive a kinematic body so it reaches this pose at the end of the next step. The
  // step moves it at the velocities that take it there in fixed_dt, so it pushes what
  // it passes, and state() reads those velocities after the step. If the step after
  // that has no new pose, the body holds still at the last one: both velocities go to
  // zero and it does not drift. A kinematic body never posed, or given velocities by
  // set_state since its last pose, moves at its own velocities. Throws
  // cvc::physics_error for a body that is not kinematic.
  void move_kinematic(body_id id, const vec3 &position, const quat &rotation);

  // A body's settings: as added, then as set_body changed them.
  body_settings get_body(body_id id) const;
  // Change a running body's settings from the next step on, and wake it. A static
  // body takes only a new material; a mesh or terrain body keeps its materials (they
  // are its triangles' or cells'; set_material changes those); only a dynamic body has
  // a mass. Throws cvc::physics_error for those changes, for values add_body refuses,
  // and for a vehicle's chassis (set_vehicle tunes a vehicle), changing nothing. Like
  // materials, the settings are not part of save().
  void set_body(body_id id, const body_settings &s);
  // A body's collision group (OW7i, ARIADNE_WORLDS.md §18.11), from the next step: 0, the
  // default, none. Two bodies in different groups, neither 0, make no contact and pass through
  // each other; a body in a group meets those in none (the ground, the scene's bodies) and in its
  // own as before. A vehicle's chassis takes its wheels with it: they find no ground on a body in
  // another group. Like set_body's settings, not part of save(). The Jolt backend filters; one
  // without the filter leaves every pair meeting. Throws cvc::physics_error for an unknown body
  // and for group 4294967295 (reserved).
  void set_collision_group(body_id id, std::uint32_t group);
  // 0 for none, and for an unknown body.
  std::uint32_t collision_group(body_id id) const;

  // --- fields (field.h) -----------------------------------------------------

  // A region of water, snow or wind that pushes on the dynamic bodies inside it,
  // from the next step on. Wakes the bodies in its box. Throws cvc::physics_error
  // for a field without a volume, a volume without voxels or with a flat box,
  // values that are not finite (or are negative), one or two velocity components,
  // or coefficients that are not finite and >= 0.
  field_id add_field(const field &f);
  // New values for a field (a different volume, a stronger wind). Wakes the bodies
  // in its old and new boxes. A rutted medium keeps its ruts when the new field lays
  // them on the same grid (the same box and rut_cell); otherwise they start over. A
  // fluid with the same wake (field::wake) keeps its waves; another wake starts afresh.
  void set_field(field_id id, const field &f);
  // The field as last given.
  field get_field(field_id id) const;
  void remove_field(field_id id);
  std::size_t field_count() const;
  // What the fields did to `id` in the last step: zero for a body no field
  // touched, and for a static, kinematic or sleeping body.
  field_load field_load_on(body_id id) const;
  // A new share of a dynamic body's volume that displaces a fluid (body_desc::displacement),
  // from the next step on, waking it; nothing for a body the fields do not push (static,
  // kinematic, a mesh).
  // Not part of save(), as the body settings are not. Throws cvc::physics_error for an unknown
  // body, a vehicle's chassis (its wading sets its own), or a share not finite and >= 0.
  void set_displacement(body_id id, double share);
  // The water at a world point at the field time (field_time()): the first fluid field, in
  // id order, whose box holds the point in x and y and reaches below it, as a boat's
  // propeller and rudder read it. Dry and still (wet false, density 0) where none does;
  // above the water's top it is dry with a negative depth. Its surface's height, density
  // and velocity, or its box's top and velocity volumes without a surface. With a wake
  // (field::wake) every body's waves are in it: their height in the top, their motion at
  // p's depth below it in the velocity. With a followed wake (field::followed_wake) its frame at
  // the field time is, the same for every body.
  water_sample water_at(const vec3 &p) const;
  // The water at p as body `self` feels it: a wake's waves less its own (as a boat's propeller
  // and rudder read it). Without a wake, or for a body with no waves in it, water_at(p).
  water_sample water_at(const vec3 &p, body_id self) const;
  // The ruts a medium with field::ruts keeps; empty for one without.
  rut_map field_ruts(field_id id) const;
  // A fluid's wake (field::wake): where its window is and which bodies make waves in it, and the
  // height (m) of all its bodies' waves at (x, y) (0 outside the window, or without a wake). For a
  // renderer, a test or a relay's record of it (wake_replica.h); each body reads the others' waves,
  // not this sum. A followed wake (field::followed_wake) is not this field's: none here.
  wake_info field_wake_info(field_id id) const;
  double field_wake_height(field_id id, double x, double y) const;

  // --- vehicles (vehicle.h) ----------------------------------------------------

  // A wheeled vehicle with its chassis's origin at `position`. Throws cvc::physics_error for
  // a description it refuses (no axles, a steered axle with nothing behind it, values that
  // are not finite or out of range) and cvc::unsupported_exception on a backend without
  // cap_vehicles. Its chassis is a body (vehicle_state::chassis): world::state reads it, and
  // world::remove_body refuses it (remove the vehicle instead).
  vehicle_id add_vehicle(const vehicle_desc &d, const vec3 &position, const quat &rotation = {});
  void remove_vehicle(vehicle_id id);
  std::size_t vehicle_count() const;
  // From the next step on: the navigator's command, through the driver model...
  void drive(vehicle_id id, const drive_command &c);
  // ... or pedals of your own, past it. The steering goes through the actuator either way.
  void set_controls(vehicle_id id, const vehicle_controls &c);
  // Put the steering actuator at bicycle angle STEER (rad, + left; clamped to max_steer), as if it
  // had slewed there: its wheels take it at the next step, and it slews on toward the command from
  // there. For a client's model of a vehicle the relay steers, placed from a sample that carries
  // the relay's angle (ARIADNE_WORLDS.md OW5r). Throws cvc::physics_error for a non-finite angle.
  void set_vehicle_steer(vehicle_id id, double steer);
  // The chassis, the actuator, the pedals the last step applied, the powertrain and every
  // wheel, from the last step.
  physics::vehicle_state vehicle_state(vehicle_id id) const;
  // The vehicle's description: as added, then as set_vehicle tuned it.
  vehicle_desc get_vehicle(vehicle_id id) const;
  // Tune a running vehicle, from the next step on. These may change:
  //   steering         max_steer, max_steer_rate
  //   the driver       max_accel, max_decel, max_speed
  //   resistance       drag_coefficient, frontal_area, air_density, rolling_resistance
  //   the powertrain   engine_max_torque, engine_min_rpm, engine_max_rpm, shift_up_rpm,
  //                    shift_down_rpm, shift_up_rpm_light, shift_down_rpm_light,
  //                    engine_friction_curve, clutch_strength, converter_k,
  //                    converter_stall, converter_coupling, driveline_efficiency
  //   each axle        max_brake_torque, max_hand_brake_torque, suspension_frequency,
  //                    suspension_damping, anti_roll_stiffness (on an axle added with a
  //                    bar: one added without stays without)
  // The rest is fixed when the vehicle is added: a different value throws
  // cvc::physics_error naming it and changes nothing, as do values add_vehicle would
  // refuse. Like materials, a tuning is not part of save(): restore() needs a world
  // tuned the same.
  void set_vehicle(vehicle_id id, const vehicle_desc &d);

  // --- boats (boat.h) ----------------------------------------------------------

  // A boat with its hull's origin at `position`: its hull body added from d.hull (its own
  // position and rotation ignored), pushed each step by its propeller and steered by its rudder
  // or outboard. Throws cvc::physics_error for a description it refuses (a hull that is not
  // dynamic, add_body's refusals, values that are not finite or out of range). Its hull is a
  // body (boat_state::hull): world::state reads it, and world::remove_body refuses it (remove
  // the boat instead). Boats work on every backend.
  boat_id add_boat(const boat_desc &d, const vec3 &position, const quat &rotation = {});
  // Removes the boat and its hull.
  void remove_boat(boat_id id);
  std::size_t boat_count() const;
  // What the actuators move toward from the next step on. Throws cvc::physics_error for a
  // throttle or rudder that is not finite or outside [-1, 1].
  void set_boat_controls(boat_id id, const boat_controls &c);
  // The hull, its speed through the water and heading, the actuators, and the last step's
  // thrust and rudder force.
  physics::boat_state boat_state(boat_id id) const;
  // The boat's description as added (its hull's position and rotation as given).
  boat_desc get_boat(boat_id id) const;

  // --- time -----------------------------------------------------------------

  step_report step();
  // n steps under one lock; the report is the last step's.
  step_report step(std::uint64_t n);
  // The steps due on `clock` since the last call; returns how many ran. The first
  // call anchors at the clock's current tick and runs none, and anchors the field
  // time to the clock's time. A clock that went backwards re-anchors the steps
  // (restoring this world to match, and its field time, is the caller's job).
  std::uint64_t follow(const cvc::world_clock &clock);
  std::uint64_t tick() const;
  double time() const; // tick * fixed_dt
  // The field time (s): the time at which fluid fields' free surfaces are read
  // (field::surface), advancing fixed_dt a step. It is the clock's time once
  // follow() has anchored, so a renderer drawing the same surface at the clock's
  // time draws what the bodies feel; before that, and without a clock, it is
  // time(). set_field_time makes it t at the current tick. With a free surface,
  // save() and state_hash() hold it.
  double field_time() const;
  void set_field_time(double t);

  // The contact events of the last step, sorted by (body_a, sub_shape_a, body_b,
  // sub_shape_b, type) so their order never depends on worker threads.
  std::vector<contact_event> contacts() const;
  // The report of the last step (a default report before the first).
  step_report last_report() const;

  // The first surface on the segment from -> to, if any.
  std::optional<ray_hit> raycast(const vec3 &from, const vec3 &to) const;

  // --- state ----------------------------------------------------------------

  // The whole simulation state (bodies, velocities, sleep state, contact cache,
  // tick, origin). restore() needs a world holding the same bodies, created in the
  // same order, with the same materials and config.
  std::vector<std::uint8_t> save() const;
  void restore(const std::vector<std::uint8_t> &state);
  // A 64-bit digest of save()'s content.
  std::uint64_t state_hash() const;
  // Everything at this tick, under one lock (world_snapshot). It reads each dynamic and
  // kinematic body; the static ones are shared with the last snapshot unless one changed.
  world_snapshot snapshot() const;
  // The same for just these bodies, vehicles and fields, under one lock: `bodies` and
  // `static_bodies` hold the requested ones, an unknown id is left out, and the contacts
  // are not copied. What a world_binding reads for its named actors when no whole
  // snapshot is due, at a cost of those actors only.
  world_snapshot snapshot(const std::vector<body_id> &bodies,
                          const std::vector<vehicle_id> &vehicles,
                          const std::vector<field_id> &fields) const;

  // --- floating origin ------------------------------------------------------

  vec3 origin() const;
  // Move the origin without moving any body in world coordinates. The engine's
  // float positions change, so the run continues from slightly different numbers:
  // rebase at a deliberate point (a scene load, a long drive) and record it.
  void rebase(const vec3 &new_origin);

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

} // namespace physics
} // namespace cvc

#endif // __CVC_PHYSICS_WORLD_H__

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The field step: the forces cvc::physics fields put on bodies, which world.cpp
// applies before each engine step (field.h has the model). Private: not
// installed. It runs in the facade, in double precision and in ascending field and
// body id order, so a run stays a function of its inputs; the backend sees one
// force and one torque per pushed body.

#ifndef __CVC_PHYSICS_FIELD_STEP_H__
#define __CVC_PHYSICS_FIELD_STEP_H__

#include "backend_impl.h"
#include "field_wake.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace cvc {
namespace physics {
namespace detail {

// A copy of a cvc::volume's values, sampled trilinearly in world metres.
struct field_grid {
  std::vector<double> values; // x fastest, as cvc::voxels stores them
  std::uint64_t n[3] = {0, 0, 0};
  double lo[3] = {0.0, 0.0, 0.0}, hi[3] = {0.0, 0.0, 0.0};
  double span[3] = {0.0, 0.0, 0.0}; // 0 along an axis with one sample

  bool contains(const double p[3]) const;
  // The value at p, which the caller has checked lies in the box.
  double at(const double p[3]) const;
};

struct compiled_field {
  field desc; // as given: it holds the volumes
  field_grid scalar;
  bool moving = false;
  field_grid velocity[3];
  rut_map ruts;              // a medium with desc.ruts: what wheels have pressed into it
  std::size_t rut_cells = 0; // cells with a rut
  double rut_deepest = 0.0;  // m
  std::shared_ptr<fluid_wake> wake; // a fluid with desc.wake on: its bodies' waves
};

// A body's hull (hull.h) as the fluids see it, built when the body is added.
struct field_hull {
  std::shared_ptr<const hull_mesh> desc; // null: the body has no hull
  std::uint64_t digest = 0;              // of the description, for save() and state_hash()
  std::vector<vec3> normal;              // per triangle, body-local unit outward normals
  std::vector<double> wetted;            // per triangle, the last step's submerged area (m^2)
  double length = 0.0;                   // m, for the Reynolds number
  double slam_length = 0.0;              // m, the cube root of the hull's volume
  double inertia = 0.0;                  // m^2 per kg, a low estimate of the least moment
};

// A dynamic body as the fields see it: its sample cells and what its drag area
// needs, built when the body is added.
struct field_body {
  enum class outline : std::uint8_t { sphere, box, other };
  std::vector<vec3> cells; // centres, body-local about the body's origin
  vec3 cell;               // a cell's size along the body's axes
  vec3 lo, hi;             // the cells' body-local bounds
  double cell_volume = 0.0, volume = 0.0, mass = 0.0;
  vec3 center_of_mass; // body-local
  outline shape = outline::other;
  double radius = 0.0;  // sphere
  vec3 half;            // box
  bool vehicle = false; // a vehicle's chassis: no flow drag (vehicle.h's aero is its drag)
  // The share of its cells' volume that displaces a fluid: body_desc::displacement (1 for a
  // solid body, an avatar's mass over its density), and a wading vehicle's chassis (vehicle.h)
  // floods and keeps only wading_desc::displacement.
  double buoyancy = 1.0;
  // The share of a fluid's damping and drag its cells feel: body_desc::displacement, the body
  // being that share of its cells (the water it moves aside damps it, and its smaller frontal area
  // takes the drag). A flooded chassis keeps the whole (the water inside moves with it), so
  // mark_vehicle leaves this alone. A wind's drag is never cut.
  double water_share = 1.0;
  field_hull hull;      // a fluid pushes on its triangles in place of the cells
  field_load load;      // the last step's
  // Its outline as a wake cuts it (immersion.h): its hull, else its shape, made when a wake first
  // needs it (a wake may come after the body, as a scene's water does after its crates). A box or a
  // sphere is made from `half` or `radius`; `cut_shape` keeps only a convex hull's points. Null
  // when it would not cut (it makes no waves).
  std::shared_ptr<const physics::shape> cut_shape;
  std::shared_ptr<const immersion_body> cut;
  bool cut_tried = false;
};

// Worker threads for the fields' free-surface reads, the cells' and the hulls' pushes
// (world_config::field_threads). run(n, fn) hands the indices 0 .. n - 1 out to the workers and
// the calling thread from a shared counter and returns once every one has run; fn must not depend
// on which thread runs an index. Without workers (or in a build without threads) it runs them in
// turn on the calling thread. The first exception an index throws is rethrown from run().
class field_workers {
public:
  explicit field_workers(int threads);
  ~field_workers();
  field_workers(const field_workers &) = delete;
  field_workers &operator=(const field_workers &) = delete;
  int threads() const { return _wanted; }
  void run(std::size_t n, const std::function<void(std::size_t)> &fn);

private:
  void loop();
  void work();

  int _wanted = 0;
  std::vector<std::thread> _threads;
  std::mutex _m;
  std::condition_variable _go, _done;
  const std::function<void(std::size_t)> *_fn = nullptr;
  std::size_t _n = 0;
  std::atomic<std::size_t> _next{0};
  std::uint64_t _generation = 0;
  int _busy = 0;
  bool _stop = false;
  std::exception_ptr _error;
};

// What the fields keep of a dynamic body's extent, from what it was added as (body_desc): its
// cells' body-local box (their centres' bounds, with its hull's vertices) and a cell's size, as
// field_set::body_added makes them (field_body::lo, hi and cell). A convex hull's cells are those
// `inside` keeps (a world asks its backend, shape_interior); a sphere's and a box's need nothing.
// False for a body the fields do not record (not dynamic, a mesh or terrain, no cells). A mirror of
// a wake (wake_replica.h) boxes its bodies with it as the field step boxes them.
bool cells_extent(const body_desc &d, const std::function<bool(const vec3 &)> &inside, vec3 &lo,
                  vec3 &hi, vec3 &cell);
// The world box round a body's cells at a pose (lo and hi in x, y and z): their body-local box
// turned and moved, padded by half a cell. The field step's box of a body.
void cells_box(const vec3 &cells_lo, const vec3 &cells_hi, const vec3 &cell, const vec3 &position,
               const quat &rotation, double lo[3], double hi[3]);

// Which of a fluid's wake's waves field_set::water_at adds (field::wake): none, or every body's
// (`body` invalid), or the others' as `body` feels them, never its own. Outside field_set, so
// water_at can default it: a nested class's member initializers are not usable in a default
// argument inside the enclosing class (GCC and Clang refuse it; MSVC takes it).
struct water_wake_read {
  bool on = false;
  body_id body;
};

class field_set {
public:
  // Throw cvc::physics_error for a field world::add_field refuses.
  field_id add(world_backend &be, const field &f);
  // Keeps the ruts when the new field lays them on the same grid.
  void set(world_backend &be, field_id id, const field &f);
  field get(field_id id) const;
  void remove(field_id id);
  std::size_t size() const { return _fields.size(); }

  // A body world::add_body has checked and the backend has added. Only dynamic
  // spheres, boxes and convex hulls are recorded.
  void body_added(const world_backend &be, body_id id, const body_desc &d);
  void body_removed(body_id id) { _bodies.erase(id.value); }
  // A new mass for a dynamic body (world::set_body).
  void set_mass(body_id id, double mass) {
    const auto it = _bodies.find(id.value);
    if (it != _bodies.end() && mass > 0.0)
      it->second.mass = mass;
  }

  // The share of a body's cells' volume that displaces a fluid (body_desc::displacement).
  void set_displacement(body_id id, double share) {
    const auto it = _bodies.find(id.value);
    if (it != _bodies.end())
      it->second.buoyancy = it->second.water_share = share;
  }

  // A vehicle's chassis (body_added first): its centre of mass, no flow drag, and the share of
  // its box that displaces a fluid (1 sealed; vehicle.h's wading).
  void mark_vehicle(body_id id, const vec3 &center_of_mass, double buoyancy = 1.0);

  // Push every awake body the fields reach, for the step about to run.
  // `t` is the world's field time, at which free surfaces are read.
  void apply(world_backend &be, const world_config &cfg, double t);
  field_load load(body_id id) const;

  // A dynamic body's centre of mass, body-local (the origin for one the fields do not record).
  vec3 center_of_mass(body_id id) const {
    const auto it = _bodies.find(id.value);
    return it == _bodies.end() ? vec3{} : it->second.center_of_mass;
  }
  using wake_read = water_wake_read;
  // The water at `p` at field time `t`: the first fluid field, in id order, whose box holds `p`
  // in x and y and reaches below it. False if none does; `out` is then dry and still. With
  // `wake.on` its wake's waves too: their height in the top, their motion at p's depth below it
  // in the velocity; or a followed wake's frame at t (field::followed_wake), the same for every
  // body (the frame already leaves out the waves of the body it is for). It reads the surface held
  // at t (held_at), as the step does. One caller at a time (world calls are, under the world's
  // lock): it may hold the surface or a followed wake's frame at a new time, and with a wake it
  // makes the wake's depths when they are due.
  bool water_at(const vec3 &p, double t, physics::water_sample &out,
                const wake_read &wake = {}) const;

  // The air at `p` at field time `t` for a vehicle's aero: a flow field's density and wind (its
  // flow_velocity's, or its velocity volumes') where one covers `p` (the first, in id order),
  // true; else false, `rho` and `wind` untouched.
  bool air_at(const vec3 &p, double t, double &rho, vec3 &wind) const;
  // The medium over a wheel's ground contact `p`: the deepest medium field above it along
  // +z, its bearing modulus at mid-depth and its traction. False if none lies over `p`.
  // Read-only: safe from the engine's worker threads during a step.
  bool medium_under(const vec3 &p, wheel_medium &out) const;
  // The height of the tallest medium field (0 with none).
  double medium_reach() const;

  // Ruts (field::ruts). Press a wheel's footprint into the medium `field`: the
  // rectangle `length` along the unit direction (dx, dy) by `width` across, centred on
  // (x, y), keeping at each cell the deeper of the rut and `depth`. With `behind`, only
  // the half behind the centre (a rolling wheel leaves its rut behind it).
  void press(std::uint32_t field, double x, double y, double dx, double dy, double length,
             double width, double depth, bool behind);
  // The rut at (x, y) in `field`; 0 without ruts there.
  double rut_at(std::uint32_t field, double x, double y) const;
  rut_map ruts(field_id id) const;
  bool has_ruts() const;
  // Every field, for world::snapshot.
  void snapshot(std::vector<field_snapshot> &out) const;
  // The rut maps' depths, for world::save / restore (the same fields, in id order).
  void save_ruts(std::string &out) const;
  void restore_ruts(const std::string &in, std::size_t &pos);
  // Free surfaces (field::surface). Whether any fluid has one; each surface field's id and
  // digest, in id order, for world::save; and the check restore makes that this world's
  // surfaces are the state's (throws cvc::physics_error otherwise).
  bool has_surfaces() const;
  void save_surfaces(std::string &out) const;
  void check_surfaces(const std::string &in, std::size_t &pos) const;
  // Hulls (body_desc::hull). Whether any body has one; each hull body's id, the hull's digest
  // and its triangles' last wetted areas, in id order, for world::save; and restoring them
  // (throws cvc::physics_error if this world's hulls differ from the state's).
  bool has_hulls() const;
  void save_hulls(std::string &out) const;
  void restore_hulls(const std::string &in, std::size_t &pos);
  // Wakes (field::wake). Whether any fluid has one; each wake field's id and its wake's state, in
  // id order, for world::save; and restoring them (throws cvc::physics_error if this world's
  // wakes differ from the state's). A wake's window and the height of all its waves at (x, y).
  // A followed wake (field::followed_wake) is none of these: an input, never saved or hashed.
  bool has_wakes() const;
  void save_wakes(std::string &out) const;
  // `version`: the section's (CVCWAKE1 or CVCWAKE2; save_wakes writes 2).
  void restore_wakes(const std::string &in, std::size_t &pos, int version);
  // `fixed_dt`: the world's physics step (wake_info::period_steps).
  wake_info wake(field_id id, double fixed_dt) const;
  double wake_height(field_id id, double x, double y) const;

private:
  void wake_in(world_backend &be, const field_grid &box);
  // The wakes' waves move on and their sources go in, before the step's reads. `held` gives a
  // field's surface held at t (fluid_surface::at, its per-time work on the field workers), the one
  // the step's reads use after.
  void advance_wakes(world_backend &be, const world_config &cfg, double t, double gravity,
                     const std::function<const fluid_surface *(const compiled_field &)> &held);
  const immersion_body *outline_of(field_body &fb);
  // Field `cf`'s surface (which it must have) held at field time t: fluid_surface::at's, its
  // per-time work (the sea's frame) done as tasks of the field workers once apply has made them,
  // or the field's own surface for one with no per-time work. Made by the first read at t, which
  // is often not the step's (a boat plant reads the water before it), and kept for the reads after
  // it until one at another time or the field changes. Not for several threads at once.
  const fluid_surface *held_at(const compiled_field &cf, double t) const;
  // Field `cf`'s followed wake's frame at field time t (field::followed_wake), held: the follow is
  // asked once per field and time, by the first read at t (often a boat plant's, before the step),
  // and its frame kept for the reads after it until one at another time or the field changes. Null
  // for no waves (or no follow). Not for several threads at once.
  const wake_frame *frame_at(const compiled_field &cf, double t) const;
  // The frame frame_at holds for `cf` at t, or null: read only, so the field workers may call it.
  const wake_frame *held_frame(const compiled_field &cf, double t) const;

  std::map<std::uint32_t, compiled_field> _fields;
  std::map<std::uint32_t, field_body> _bodies;
  std::uint32_t _next = 0;
  std::unique_ptr<field_workers> _workers; // world_config::field_threads, made on first use
  // Each surface field's surface held at one field time (held_at), in the order first held. The
  // const reads fill it (water_at): world calls come one at a time, under the world's lock. set
  // and remove empty it.
  struct held_surface {
    const compiled_field *field = nullptr;
    const fluid_surface *own = nullptr; // the field's surface it was held from
    double t = 0.0;
    std::shared_ptr<const fluid_surface> at; // null: the surface has no per-time work
  };
  mutable std::vector<held_surface> _held;
  // Each followed wake's frame at one field time (frame_at), as _held keeps the surfaces.
  struct held_frame_at {
    const compiled_field *field = nullptr;
    const wake_follow *follow = nullptr; // the field's follow it was asked of
    double t = 0.0;
    std::shared_ptr<const wake_frame> frame; // null: no waves then
  };
  mutable std::vector<held_frame_at> _frames;
};

} // namespace detail
} // namespace physics
} // namespace cvc

#endif // __CVC_PHYSICS_FIELD_STEP_H__

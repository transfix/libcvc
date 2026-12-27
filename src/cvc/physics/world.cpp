/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include "backend_impl.h"
#include "boat_step.h"
#include "field_step.h"
#include "vehicle_step.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cvc/core/clock_follower.h>
#include <cvc/core/exception.h>
#include <cvc/core/world_clock.h>
#include <cvc/geometry/height_field.h>
#include <cvc/physics/world.h>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <utility>

namespace cvc {
namespace physics {

// --- backends ---------------------------------------------------------------

detail::world_backend::~world_backend() = default;

const char *backend_name(backend b) {
  switch (b) {
  case backend::null:
    return "null";
  case backend::jolt:
    return "jolt";
  }
  return "unknown";
}

std::vector<backend> available_backends() {
  std::vector<backend> out{backend::null};
#ifdef CVC_WITH_JOLT
  out.push_back(backend::jolt);
#endif
  return out;
}

bool backend_available(backend b) {
  const std::vector<backend> all = available_backends();
  return std::find(all.begin(), all.end(), b) != all.end();
}

std::uint32_t backend_capabilities(backend b) {
  switch (b) {
  case backend::null:
    return detail::null_capabilities();
  case backend::jolt:
#ifdef CVC_WITH_JOLT
    return detail::jolt_capabilities();
#else
    return 0;
#endif
  }
  return 0;
}

std::string backend_version(backend b) {
  switch (b) {
  case backend::null:
    return "null";
  case backend::jolt:
#ifdef CVC_WITH_JOLT
    return detail::jolt_version();
#else
    return "";
#endif
  }
  return "";
}

namespace {

// Backends throw std exceptions; the facade's contract is cvc ones.
template <class F> auto guarded(F &&f) -> decltype(f()) {
  try {
    return f();
  } catch (const cvc::exception &) {
    throw;
  } catch (const std::exception &e) {
    throw cvc::physics_error(e.what());
  }
}

bool finite(const vec3 &v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}
bool finite(const quat &q) {
  return std::isfinite(q.w) && std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z);
}
bool unit_length(const quat &q) {
  const double n2 = q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z;
  return std::fabs(n2 - 1.0) < 1e-6;
}

void validate(const world_config &c) {
  if (!(c.fixed_dt > 0.0) || !std::isfinite(c.fixed_dt))
    throw cvc::physics_error("world_config: fixed_dt must be finite and > 0");
  if (c.collision_steps < 1 || c.velocity_steps < 1 || c.position_steps < 0)
    throw cvc::physics_error(
        "world_config: collision_steps and velocity_steps must be >= 1, position_steps >= 0");
  if (!(c.penetration_slop >= 0.0) || !std::isfinite(c.penetration_slop))
    throw cvc::physics_error("world_config: penetration_slop must be finite and >= 0");
  if (c.threads < 0)
    throw cvc::physics_error("world_config: threads must be >= 0");
  if (c.field_threads < 0 || c.field_threads > 64)
    throw cvc::physics_error("world_config: field_threads must be in 0..64");
  if (!finite(c.gravity) || !finite(c.origin))
    throw cvc::physics_error("world_config: gravity and origin must be finite");
  if (c.max_bodies == 0 || c.max_body_pairs == 0 || c.max_contact_constraints == 0 ||
      c.temp_allocator_bytes == 0)
    throw cvc::physics_error("world_config: the engine buffer sizes must be > 0");
}

void validate(const material &m) {
  if (!(m.friction >= 0.0f) || !std::isfinite(m.friction))
    throw cvc::physics_error("material '" + m.name + "': friction must be finite and >= 0");
  if (!(m.restitution >= 0.0f && m.restitution <= 1.0f))
    throw cvc::physics_error("material '" + m.name + "': restitution must be in [0, 1]");
  if (!(m.rolling_resistance >= 0.0f) || !std::isfinite(m.rolling_resistance))
    throw cvc::physics_error("material '" + m.name +
                             "': rolling_resistance must be finite and >= 0");
  if (!(m.wet_friction >= 0.0f) || !std::isfinite(m.wet_friction))
    throw cvc::physics_error("material '" + m.name + "': wet_friction must be finite and >= 0");
}

// 64-bit FNV-1a, the digest the Jolt smoke test prints too.
std::uint64_t fnv1a(const void *data, size_t n, std::uint64_t h = 1469598103934665603ull) {
  const unsigned char *p = static_cast<const unsigned char *>(data);
  for (size_t i = 0; i < n; ++i) {
    h ^= p[i];
    h *= 1099511628211ull;
  }
  return h;
}

// save() layout: a fixed header, then the engine's bytes.
constexpr char kMagic[8] = {'C', 'V', 'C', 'P', 'H', 'Y', 'S', '1'};
constexpr std::uint32_t kFormat = 1;
constexpr char kVehicleMagic[8] = {'C', 'V', 'C', 'V', 'E', 'H', 'S', '1'};
constexpr char kRutMagic[8] = {'C', 'V', 'C', 'R', 'U', 'T', 'S', '1'};
constexpr char kSurfaceMagic[8] = {'C', 'V', 'C', 'S', 'U', 'R', 'F', '1'};
constexpr char kHullMagic[8] = {'C', 'V', 'C', 'H', 'U', 'L', 'L', '1'};
constexpr char kBoatMagic[8] = {'C', 'V', 'C', 'B', 'O', 'A', 'T', '1'};
constexpr char kWakeMagic[8] = {'C', 'V', 'C', 'W', 'A', 'K', 'E', '2'};
// The wakes' section from before shores and depths (each wake's shore and the depths kept): its
// states restore as wakes without shores.
constexpr char kWakeMagic1[8] = {'C', 'V', 'C', 'W', 'A', 'K', 'E', '1'};

struct state_header {
  char magic[8];
  std::uint32_t format;
  std::uint32_t backend;
  std::uint64_t tick;
  double origin[3];
  std::uint64_t bodies;
  std::uint64_t materials;
  std::uint64_t engine_bytes;
};

} // namespace

// --- world ------------------------------------------------------------------
//
// Thread safety: one mutex guards the whole world. Every public call takes it,
// and step() holds it for the whole engine step, so the backend (and Jolt, whose
// body interface must not be used during an update) only ever sees one caller.
// The impl's own methods expect the lock to be held.

struct world::impl {
  mutable std::mutex mutex;
  world_config cfg;
  std::unique_ptr<detail::world_backend> be;
  std::vector<material> materials;
  std::uint64_t tick = 0;
  std::vector<contact_event> contacts;
  step_report last;
  std::optional<cvc::clock_follower> follower;
  // The field time, at which free surfaces are read: field_t0 at tick field_tick0, advancing
  // fixed_dt a step. follow() anchors it to its clock's time; set_field_time sets it.
  double field_t0 = 0.0;
  std::uint64_t field_tick0 = 0;
  detail::field_set fields;
  detail::vehicle_set vehicles;
  detail::boat_set boats;

  double field_time() const {
    const double steps = tick >= field_tick0 ? static_cast<double>(tick - field_tick0)
                                             : -static_cast<double>(field_tick0 - tick);
    return field_t0 + steps * cfg.fixed_dt;
  }
  // Every body, for get_body, set_body and snapshot(): what it was added as, its settings,
  // and a static body's state, which only set_state, restore and rebase change.
  struct body_info {
    motion_type motion = motion_type::dynamic;
    bool convex = false; // a sphere, box or hull: one material for the whole body
    std::uint64_t user_data = 0;
    body_settings settings;
    body_state fixed;
    std::uint32_t group = 0;   // set_collision_group (OW7i)
    bool meets_moving = true;  // set_meets_moving
    bool meets_statics = true; // set_meets_statics
  };
  std::map<std::uint32_t, body_info> bodies;
  // Bumped whenever a static body is added, removed, moved or given a material, so
  // snapshot() rebuilds its shared list of them only then.
  std::uint64_t static_version = 0;
  std::shared_ptr<const std::vector<body_snapshot>> static_list;
  std::uint64_t static_list_version = 0;
  // add_outside_contact's touches for the coming step, by body pair (lower id first), and the
  // pairs the last step reported.
  std::map<std::pair<std::uint32_t, std::uint32_t>, contact_event> outside_next;
  std::set<std::pair<std::uint32_t, std::uint32_t>> outside_last;

  // The outside touches into the step's contact events, as contact reporting asks.
  void report_outside() {
    const contact_reporting rep = cfg.contacts;
    std::set<std::pair<std::uint32_t, std::uint32_t>> now;
    const auto alive = [this](const std::pair<std::uint32_t, std::uint32_t> &p) {
      // The second may be no body (an invalid id: nothing stands for the outside solver's).
      return bodies.count(p.first) != 0 &&
             (p.second == body_id{}.value || bodies.count(p.second) != 0);
    };
    for (const auto &kv : outside_next) {
      if (!alive(kv.first))
        continue;
      now.insert(kv.first);
      contact_event e = kv.second;
      e.type = outside_last.count(kv.first) ? contact_event::kind::persisted
                                            : contact_event::kind::added;
      if (rep == contact_reporting::none ||
          (e.type == contact_event::kind::persisted && rep != contact_reporting::all))
        continue;
      contacts.push_back(e);
    }
    if (rep != contact_reporting::none)
      for (const auto &p : outside_last)
        if (!now.count(p) && alive(p)) {
          contact_event e;
          e.type = contact_event::kind::removed;
          e.body_a.value = p.first;
          e.body_b.value = p.second;
          e.outside = true;
          contacts.push_back(e);
        }
    outside_last = std::move(now);
    outside_next.clear();
  }

  void note_body(body_id id, const body_desc &d) {
    body_info b;
    b.motion = d.motion;
    b.convex = std::holds_alternative<sphere>(d.shape) || std::holds_alternative<box>(d.shape) ||
               std::holds_alternative<convex_hull>(d.shape);
    b.user_data = d.user_data;
    b.settings.material = d.material;
    if (d.motion == motion_type::dynamic) {
      const double m = be->body_mass(id); // the engine's, from the density when d.mass is 0
      b.settings.mass = m > 0.0 ? m : d.mass;
    }
    b.settings.linear_damping = d.linear_damping;
    b.settings.angular_damping = d.angular_damping;
    b.settings.allow_sleeping = d.allow_sleeping;
    if (d.motion == motion_type::static_) {
      b.fixed = be->state(id);
      ++static_version;
    }
    bodies[id.value] = b;
  }

  void forget_body(body_id id) {
    const auto it = bodies.find(id.value);
    if (it == bodies.end())
      return;
    if (it->second.motion == motion_type::static_)
      ++static_version;
    bodies.erase(it);
  }

  void reread_static() {
    for (auto &e : bodies)
      if (e.second.motion == motion_type::static_) {
        body_id id;
        id.value = e.first;
        e.second.fixed = be->state(id);
      }
    ++static_version;
  }

  body_snapshot snapshot_of(std::uint32_t id, const body_info &b) const {
    body_snapshot s;
    s.id.value = id;
    s.motion = b.motion;
    s.settings = b.settings;
    s.user_data = b.user_data;
    s.state = b.motion == motion_type::static_ ? b.fixed : be->state(s.id);
    s.fields = fields.load(s.id);
    return s;
  }

  material_id add_material(const material &m) {
    validate(m);
    if (materials.size() >= 65535)
      throw cvc::physics_error("add_material: too many materials");
    const material_id id = static_cast<material_id>(materials.size());
    guarded([&] { be->add_material(id, m); });
    materials.push_back(m);
    return id;
  }

  // world::add_body under the lock (defined below, after the shape checks).
  body_id add_body(const body_desc &d);

  step_report step() {
    step_report r;
    contacts.clear();
    const auto t0 = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point tf = t0, te0 = t0, te1 = t0;
    guarded([&] {
      fields.apply(*be, cfg, field_time());
      tf = std::chrono::steady_clock::now();
      vehicles.pre_step(*be, fields, cfg, materials, field_time());
      boats.pre_step(*be, fields, cfg, field_time());
      te0 = std::chrono::steady_clock::now();
      be->step(contacts, r);
      report_outside();
      te1 = std::chrono::steady_clock::now();
      vehicles.post_step(*be, fields, cfg);
    });
    const auto t1 = std::chrono::steady_clock::now();
    r.fields_ms = std::chrono::duration<double, std::milli>(tf - t0).count();
    r.engine_ms = std::chrono::duration<double, std::milli>(te1 - te0).count();
    std::sort(contacts.begin(), contacts.end(), [](const contact_event &a, const contact_event &b) {
      return std::make_tuple(a.body_a.value, a.sub_shape_a, a.body_b.value, a.sub_shape_b,
                             static_cast<int>(a.type)) <
             std::make_tuple(b.body_a.value, b.sub_shape_a, b.body_b.value, b.sub_shape_b,
                             static_cast<int>(b.type));
    });
    ++tick;
    r.tick = tick;
    r.step_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    r.contacts = contacts.size();
    last = r;
    return r;
  }

  step_report step(std::uint64_t n) {
    step_report r = last;
    for (std::uint64_t i = 0; i < n; ++i)
      r = step();
    return r;
  }

  std::vector<std::uint8_t> save() const {
    const std::string engine = guarded([&] { return be->save_engine(); });
    state_header h{};
    std::memcpy(h.magic, kMagic, sizeof(kMagic));
    h.format = kFormat;
    h.backend = static_cast<std::uint32_t>(cfg.backend);
    h.tick = tick;
    h.origin[0] = cfg.origin.x;
    h.origin[1] = cfg.origin.y;
    h.origin[2] = cfg.origin.z;
    h.bodies = be->body_count();
    h.materials = materials.size();
    h.engine_bytes = engine.size();
    // The facade's vehicle state (actuators, driver memory, the last wheels) follows the
    // engine's bytes, only when there are vehicles, so a world without them saves as before.
    std::string trailer;
    if (vehicles.size() > 0) {
      trailer.assign(kVehicleMagic, sizeof(kVehicleMagic));
      vehicles.save(*be, trailer);
    }
    // Then the ruts of rutted media (field::ruts): world state like the bodies'.
    if (fields.has_ruts()) {
      trailer.append(kRutMagic, sizeof(kRutMagic));
      fields.save_ruts(trailer);
    }
    // Then, when a fluid has a free surface, the field time's anchor and each surface's
    // digest: the surface is part of what the next step does, so state_hash covers it.
    if (fields.has_surfaces()) {
      trailer.append(kSurfaceMagic, sizeof(kSurfaceMagic));
      trailer.append(reinterpret_cast<const char *>(&field_t0), sizeof(field_t0));
      trailer.append(reinterpret_cast<const char *>(&field_tick0), sizeof(field_tick0));
      fields.save_surfaces(trailer);
    }
    // Then, when a body has a hull (body_desc::hull), each hull's digest and its triangles' last
    // wetted areas, which the next step's slamming reads.
    if (fields.has_hulls()) {
      trailer.append(kHullMagic, sizeof(kHullMagic));
      fields.save_hulls(trailer);
    }
    // Then, when there are boats, each boat's description digest, controls, actuators and last
    // forces.
    if (boats.size() > 0) {
      trailer.append(kBoatMagic, sizeof(kBoatMagic));
      boats.save(trailer);
    }
    // Then, when a fluid has a wake (field::wake), its window and its bodies' waves. A wake a fluid
    // follows (field::followed_wake) is an input, not state: nothing of it is saved, so it is in
    // no state_hash() and a restore never refuses a state over it.
    if (fields.has_wakes()) {
      trailer.append(kWakeMagic, sizeof(kWakeMagic));
      fields.save_wakes(trailer);
    }
    std::vector<std::uint8_t> out(sizeof(h) + engine.size() + trailer.size());
    std::memcpy(out.data(), &h, sizeof(h));
    if (!engine.empty())
      std::memcpy(out.data() + sizeof(h), engine.data(), engine.size());
    if (!trailer.empty())
      std::memcpy(out.data() + sizeof(h) + engine.size(), trailer.data(), trailer.size());
    return out;
  }
};

world::world(const world_config &cfg) : _impl(std::make_unique<impl>()) {
  validate(cfg);
  _impl->cfg = cfg;
  switch (cfg.backend) {
  case physics::backend::null:
    _impl->be = detail::make_null_backend(cfg);
    break;
  case physics::backend::jolt:
#ifdef CVC_WITH_JOLT
    _impl->be = guarded([&] { return detail::make_jolt_backend(cfg); });
    break;
#else
    throw cvc::unsupported_exception("cvc::physics: this libcvc was built without Jolt "
                                     "(CVC_WITH_JOLT); available backends: null");
#endif
  }
  const std::uint32_t caps = backend_capabilities(cfg.backend);
  const std::uint32_t need = cfg.determinism == determinism::cross_platform
                                 ? cap_determinism_cross_platform
                                 : cap_determinism_same_binary;
  if (!(caps & need))
    throw cvc::unsupported_exception(std::string("cvc::physics: the ") + backend_name(cfg.backend) +
                                     " backend in this build cannot deliver the requested "
                                     "determinism mode; it is refused, not downgraded");
  if (cfg.threads > 0 && !(caps & cap_threads))
    throw cvc::unsupported_exception(std::string("cvc::physics: the ") + backend_name(cfg.backend) +
                                     " backend in this build cannot use worker threads "
                                     "(world_config::threads must be 0)");
  _impl->add_material(material{"default"});
  // The media vehicles' wheels sink into: the fields' own sampler, read-only during a step.
  _impl->be->set_medium_probe(
      [fields = &_impl->fields](const vec3 &p, const vec3 &, detail::wheel_medium &out) {
        return fields->medium_under(p, out);
      });
}

world::~world() = default;
world::world(world &&) noexcept = default;
world &world::operator=(world &&) noexcept = default;

world_config world::config() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->cfg;
}

backend world::backend() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->cfg.backend;
}

std::uint32_t world::capabilities() const { return backend_capabilities(backend()); }

material_id world::add_material(const material &m) {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->add_material(m);
}

void world::set_material(material_id id, const material &m) {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  if (id >= _impl->materials.size())
    throw cvc::physics_error("set_material: unknown material id " + std::to_string(id));
  validate(m);
  guarded([&] { _impl->be->set_material(id, m); });
  _impl->materials[id] = m;
}

void world::reconfigure(const world_config &cfg) {
  validate(cfg);
  std::lock_guard<std::mutex> lock(_impl->mutex);
  const world_config &now = _impl->cfg;
  const auto fixed = [](const char *name, bool same) {
    if (!same)
      throw cvc::physics_error(std::string("reconfigure: ") + name +
                               " is fixed when the world is built");
  };
  fixed("backend", cfg.backend == now.backend);
  fixed("fixed_dt", cfg.fixed_dt == now.fixed_dt);
  fixed("threads", cfg.threads == now.threads);
  fixed("determinism", cfg.determinism == now.determinism);
  fixed("max_bodies", cfg.max_bodies == now.max_bodies);
  fixed("max_body_pairs", cfg.max_body_pairs == now.max_body_pairs);
  fixed("max_contact_constraints", cfg.max_contact_constraints == now.max_contact_constraints);
  fixed("temp_allocator_bytes", cfg.temp_allocator_bytes == now.temp_allocator_bytes);
  fixed("origin (use rebase)", cfg.origin.x == now.origin.x && cfg.origin.y == now.origin.y &&
                                   cfg.origin.z == now.origin.z);
  guarded([&] { _impl->be->reconfigure(cfg); });
  _impl->cfg = cfg;
}

material world::get_material(material_id id) const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  if (id >= _impl->materials.size())
    throw cvc::physics_error("get_material: unknown material id " + std::to_string(id));
  return _impl->materials[id];
}

std::size_t world::material_count() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->materials.size();
}

namespace {

// Checks a body's shape and flattens it for the backend (backend_impl.h): the
// primitives as they are, meshes and terrain read out of the world's geometry with
// every face's or cell's material resolved to a world material id.
struct shape_prep {
  const std::vector<material> &materials;
  const body_desc &d;

  void need_material(material_id id, const char *what) const {
    if (id >= materials.size())
      throw cvc::physics_error(std::string(what) + ": unknown material id " + std::to_string(id));
  }
  void positive(double v, const char *what) const {
    if (!(v > 0.0) || !std::isfinite(v))
      throw cvc::physics_error(std::string(what) + " must be finite and > 0");
  }
  // A surface id (a face or cell material) as this world's material id.
  material_id resolve(cvc::face_material_t surface, const std::vector<material_id> &table,
                      const char *what) const {
    material_id id = surface;
    if (!table.empty()) {
      if (surface >= table.size())
        throw cvc::physics_error(std::string(what) + ": surface id " + std::to_string(surface) +
                                 " is outside the materials table");
      id = table[surface];
    }
    need_material(id, what);
    return id;
  }

  detail::engine_shape operator()(const sphere &s) const {
    positive(s.radius, "sphere radius");
    return s;
  }
  detail::engine_shape operator()(const box &b) const {
    positive(b.half_extents.x, "box half extent");
    positive(b.half_extents.y, "box half extent");
    positive(b.half_extents.z, "box half extent");
    return b;
  }
  detail::engine_shape operator()(const convex_hull &h) const {
    if (h.points.size() < 4)
      throw cvc::physics_error("convex_hull needs at least 4 points");
    for (const vec3 &p : h.points)
      if (!finite(p))
        throw cvc::physics_error("convex_hull: a point is not finite");
    return h;
  }

  detail::engine_shape operator()(const mesh &m) const {
    if (d.motion != motion_type::static_)
      throw cvc::physics_error("mesh bodies must be static");
    if (!m.geometry)
      throw cvc::physics_error("mesh: no geometry");
    const cvc::geometry &g = *m.geometry;
    const auto &pts = g.const_points();
    if (pts.size() > 0xffffffffu)
      throw cvc::physics_error("mesh: more vertices than an engine mesh can index");
    detail::mesh_data out;
    out.vertices.reserve(pts.size());
    for (const auto &p : pts) {
      const vec3 v{p[0], p[1], p[2]};
      if (!finite(v))
        throw cvc::physics_error("mesh: a vertex is not finite");
      out.vertices.push_back(v);
    }
    const bool per_face = g.has_face_materials();
    const material_id body = d.material;
    auto face = [&](std::uint64_t f, cvc::index_t a, cvc::index_t b, cvc::index_t c) {
      if (a >= pts.size() || b >= pts.size() || c >= pts.size())
        throw cvc::physics_error("mesh: an index is out of range");
      out.indices.push_back(static_cast<std::uint32_t>(a));
      out.indices.push_back(static_cast<std::uint32_t>(b));
      out.indices.push_back(static_cast<std::uint32_t>(c));
      out.triangle_materials.push_back(per_face ? resolve(g.face_material(f), m.materials, "mesh")
                                                : body);
    };
    const auto &tris = g.const_tris();
    for (std::size_t i = 0; i < tris.size(); ++i)
      face(i, tris[i][0], tris[i][1], tris[i][2]);
    const auto &quads = g.const_quads();
    for (std::size_t i = 0; i < quads.size(); ++i) {
      // Split as cvc::geometry::tri_surface does: (0, 1, 3) and (1, 2, 3).
      face(tris.size() + i, quads[i][0], quads[i][1], quads[i][3]);
      face(tris.size() + i, quads[i][1], quads[i][2], quads[i][3]);
    }
    if (out.indices.empty())
      throw cvc::physics_error("mesh: the geometry has no triangles or quads");
    return out;
  }

  detail::engine_shape operator()(const terrain &t) const {
    if (d.motion != motion_type::static_)
      throw cvc::physics_error("terrain bodies must be static");
    if (!t.field)
      throw cvc::physics_error("terrain: no height field");
    positive(t.max_error, "terrain max_error");
    const cvc::height_field &h = *t.field;
    if (h.rows() < 2 || h.cols() < 2)
      throw cvc::physics_error("terrain: the height field is empty");
    detail::terrain_data out;
    out.rows = h.rows();
    out.cols = h.cols();
    out.dx = h.dx();
    out.dy = h.dy();
    out.origin = {h.x0(), h.y0(), 0.0};
    out.heights = h.heights().data();
    out.max_error = t.max_error;
    const auto &cells = h.cell_materials();
    if (cells.empty()) {
      out.palette.push_back(d.material);
      return out;
    }
    // A palette of the world materials the cells use, in order of first use.
    std::map<material_id, std::uint8_t> slot;
    out.cells.reserve(cells.size());
    for (const cvc::face_material_t surface : cells) {
      const material_id id = resolve(surface, t.materials, "terrain");
      auto it = slot.find(id);
      if (it == slot.end()) {
        if (out.palette.size() == 256)
          throw cvc::physics_error("terrain: more than 256 distinct materials");
        it = slot.emplace(id, static_cast<std::uint8_t>(out.palette.size())).first;
        out.palette.push_back(id);
      }
      out.cells.push_back(it->second);
    }
    return out;
  }
};

} // namespace

body_id world::add_body(const body_desc &d) {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->add_body(d);
}

body_id world::impl::add_body(const body_desc &d) {
  if (d.motion > motion_type::dynamic)
    throw cvc::physics_error("add_body: bad motion type");
  if (!finite(d.position) || !finite(d.rotation) || !finite(d.linear_velocity) ||
      !finite(d.angular_velocity))
    throw cvc::physics_error("add_body: position, rotation and velocities must be finite");
  if (!unit_length(d.rotation))
    throw cvc::physics_error("add_body: rotation must be a unit quaternion");
  if (!(d.mass >= 0.0) || !std::isfinite(d.mass) || !(d.density > 0.0) || !std::isfinite(d.density))
    throw cvc::physics_error("add_body: mass must be >= 0 and density > 0");
  if (!(d.linear_damping >= 0.0) || !(d.angular_damping >= 0.0))
    throw cvc::physics_error("add_body: damping must be >= 0");
  if (!(d.displacement >= 0.0) || !std::isfinite(d.displacement))
    throw cvc::physics_error("add_body: displacement must be finite and >= 0");
  if (d.hull && d.motion != motion_type::dynamic)
    throw cvc::physics_error("add_body: only a dynamic body has a hull");
  if (d.material >= materials.size())
    throw cvc::physics_error("add_body: unknown material id " + std::to_string(d.material));
  const detail::engine_shape shape = std::visit(shape_prep{materials, d}, d.shape);
  return guarded([&] {
    const body_id id = be->add_body(d, shape);
    try {
      fields.body_added(*be, id, d);
      note_body(id, d);
    } catch (...) {
      fields.body_removed(id);
      be->remove_body(id);
      throw;
    }
    return id;
  });
}

void world::remove_body(body_id id) {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  if (_impl->vehicles.is_chassis(id))
    throw cvc::physics_error("remove_body: body " + std::to_string(id.value) +
                             " is a vehicle's chassis; remove the vehicle");
  if (_impl->boats.is_hull(id))
    throw cvc::physics_error("remove_body: body " + std::to_string(id.value) +
                             " is a boat's hull; remove the boat");
  guarded([&] { _impl->be->remove_body(id); });
  _impl->fields.body_removed(id);
  _impl->forget_body(id);
}

bool world::contains(body_id id) const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->be->contains(id);
}

std::size_t world::body_count() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->be->body_count();
}

body_state world::state(body_id id) const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return guarded([&] { return _impl->be->state(id); });
}

state_batch world::states(const std::vector<body_id> &ids) const {
  state_batch out;
  out.states.reserve(ids.size());
  std::lock_guard<std::mutex> lock(_impl->mutex);
  out.tick = _impl->tick;
  guarded([&] {
    for (const body_id id : ids) {
      if (_impl->be->contains(id))
        out.states.emplace_back(_impl->be->state(id));
      else
        out.states.emplace_back();
    }
  });
  return out;
}

void world::set_state(body_id id, const body_state &s) {
  if (!finite(s.position) || !finite(s.rotation) || !finite(s.linear_velocity) ||
      !finite(s.angular_velocity) || !unit_length(s.rotation))
    throw cvc::physics_error("set_state: finite values and a unit rotation are required");
  std::lock_guard<std::mutex> lock(_impl->mutex);
  guarded([&] {
    _impl->be->set_state(id, s);
    const auto it = _impl->bodies.find(id.value);
    if (it != _impl->bodies.end() && it->second.motion == motion_type::static_) {
      it->second.fixed = _impl->be->state(id);
      ++_impl->static_version;
    }
  });
}

void world::set_collision_group(body_id id, std::uint32_t group) {
  if (group == 0xFFFFFFFFu)
    throw cvc::physics_error("set_collision_group: group 4294967295 is reserved");
  std::lock_guard<std::mutex> lock(_impl->mutex);
  const auto it = _impl->bodies.find(id.value);
  if (it == _impl->bodies.end())
    throw cvc::physics_error("set_collision_group: unknown or removed body id " +
                             std::to_string(id.value));
  if (it->second.group == group)
    return;
  guarded([&] { _impl->be->set_collision_group(id, group); });
  it->second.group = group;
}

std::uint32_t world::collision_group(body_id id) const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  const auto it = _impl->bodies.find(id.value);
  return it == _impl->bodies.end() ? 0u : it->second.group;
}

body_settings world::get_body(body_id id) const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  const auto it = _impl->bodies.find(id.value);
  if (it == _impl->bodies.end())
    throw cvc::physics_error("get_body: unknown or removed body id " + std::to_string(id.value));
  return it->second.settings;
}

void world::set_body(body_id id, const body_settings &s) {
  if (!std::isfinite(s.mass) || !(s.mass >= 0.0) || !std::isfinite(s.linear_damping) ||
      !(s.linear_damping >= 0.0) || !std::isfinite(s.angular_damping) ||
      !(s.angular_damping >= 0.0))
    throw cvc::physics_error("set_body: mass and damping must be finite and >= 0");
  std::lock_guard<std::mutex> lock(_impl->mutex);
  const auto it = _impl->bodies.find(id.value);
  const std::string which = "set_body: body " + std::to_string(id.value);
  if (it == _impl->bodies.end())
    throw cvc::physics_error("set_body: unknown or removed body id " + std::to_string(id.value));
  if (_impl->vehicles.is_chassis(id))
    throw cvc::physics_error(which + " is a vehicle's chassis; tune the vehicle with set_vehicle");
  impl::body_info &b = it->second;
  if (s.material >= _impl->materials.size())
    throw cvc::physics_error("set_body: unknown material id " + std::to_string(s.material));
  if (s.material != b.settings.material && !b.convex)
    throw cvc::physics_error(which + " is a mesh or terrain: its materials are its triangles' or "
                                     "cells' (set_material changes those)");
  const bool moved = s.mass != b.settings.mass || s.linear_damping != b.settings.linear_damping ||
                     s.angular_damping != b.settings.angular_damping ||
                     s.allow_sleeping != b.settings.allow_sleeping;
  if (b.motion == motion_type::static_ && moved)
    throw cvc::physics_error(which + " is static: only its material may change");
  const bool new_mass = s.mass != b.settings.mass;
  if (new_mass && b.motion != motion_type::dynamic)
    throw cvc::physics_error(which + " is not dynamic: it has no mass");
  if (new_mass && !(s.mass > 0.0))
    throw cvc::physics_error(which + ": a dynamic body's mass must be > 0");
  guarded([&] {
    _impl->be->set_body_settings(id, s, new_mass);
    if (new_mass)
      _impl->fields.set_mass(id, s.mass);
  });
  if (b.motion == motion_type::static_ && s.material != b.settings.material)
    ++_impl->static_version;
  b.settings = s;
}

void world::set_displacement(body_id id, double share) {
  if (!(share >= 0.0) || !std::isfinite(share))
    throw cvc::physics_error("set_displacement: the share must be finite and >= 0");
  std::lock_guard<std::mutex> lock(_impl->mutex);
  const auto it = _impl->bodies.find(id.value);
  if (it == _impl->bodies.end())
    throw cvc::physics_error("set_displacement: unknown or removed body id " +
                             std::to_string(id.value));
  if (_impl->vehicles.is_chassis(id))
    throw cvc::physics_error("set_displacement: body " + std::to_string(id.value) +
                             " is a vehicle's chassis; its wading sets its displacement");
  if (it->second.motion != motion_type::dynamic)
    return;
  guarded([&] {
    _impl->fields.set_displacement(id, share);
    _impl->be->wake(id); // it may be asleep, floating where its old share held it
  });
}

void world::add_force(body_id id, const vec3 &f) {
  if (!finite(f))
    throw cvc::physics_error("add_force: the force must be finite");
  std::lock_guard<std::mutex> lock(_impl->mutex);
  guarded([&] { _impl->be->add_force(id, f); });
}

void world::add_force_at(body_id id, const vec3 &f, const vec3 &p) {
  if (!finite(f))
    throw cvc::physics_error("add_force_at: the force must be finite");
  if (!finite(p))
    throw cvc::physics_error("add_force_at: the point must be finite");
  std::lock_guard<std::mutex> lock(_impl->mutex);
  guarded([&] { _impl->be->add_force_at(id, f, p); });
}

void world::add_torque(body_id id, const vec3 &t) {
  if (!finite(t))
    throw cvc::physics_error("add_torque: the torque must be finite");
  std::lock_guard<std::mutex> lock(_impl->mutex);
  guarded([&] { _impl->be->add_torque(id, t); });
}

void world::add_impulse(body_id id, const vec3 &j) {
  if (!finite(j))
    throw cvc::physics_error("add_impulse: the impulse must be finite");
  std::lock_guard<std::mutex> lock(_impl->mutex);
  guarded([&] { _impl->be->add_impulse(id, j); });
}

std::vector<outside_body> world::bodies_in(const vec3 &lo, const vec3 &hi) const {
  if (!finite(lo) || !finite(hi))
    throw cvc::physics_error("bodies_in: the box must be finite");
  std::lock_guard<std::mutex> lock(_impl->mutex);
  std::vector<outside_body> out;
  guarded([&] {
    for (const auto &kv : _impl->bodies) {
      if (kv.second.motion == motion_type::static_)
        continue;
      body_id id;
      id.value = kv.first;
      outside_body o;
      vec3 blo, bhi;
      if (!_impl->be->outside_view(id, o, blo, bhi))
        continue;
      if (bhi.x < lo.x || bhi.y < lo.y || bhi.z < lo.z || blo.x > hi.x || blo.y > hi.y ||
          blo.z > hi.z)
        continue;
      o.id = id;
      o.motion = kv.second.motion;
      o.material = kv.second.settings.material;
      const bool known = o.material < _impl->materials.size();
      o.friction = known ? _impl->materials[o.material].friction : 0.0;
      o.restitution = known ? _impl->materials[o.material].restitution : 0.0;
      o.group = kv.second.group;
      out.push_back(o);
    }
  });
  return out;
}

std::vector<static_face> world::static_faces(const vec3 &lo, const vec3 &hi,
                                             std::size_t max) const {
  if (!finite(lo) || !finite(hi))
    throw cvc::physics_error("static_faces: the box must be finite");
  std::lock_guard<std::mutex> lock(_impl->mutex);
  std::vector<static_face> out;
  if (max == 0)
    return out;
  guarded([&] { _impl->be->static_faces(lo, hi, max, out); });
  const std::vector<material> &mats = _impl->materials;
  for (static_face &f : out) {
    const bool known = f.material < mats.size();
    f.friction = known ? mats[f.material].friction : 0.0;
    f.restitution = known ? mats[f.material].restitution : 0.0;
  }
  return out;
}

void world::add_outside_contact(body_id id, body_id by, const vec3 &impulse,
                                const vec3 &angular_impulse, const vec3 &point) {
  if (!finite(impulse) || !finite(angular_impulse) || !finite(point))
    throw cvc::physics_error("add_outside_contact: the impulses and the point must be finite");
  std::lock_guard<std::mutex> lock(_impl->mutex);
  const auto a = _impl->bodies.find(id.value), b = _impl->bodies.find(by.value);
  const bool none = !by.valid(); // nothing of this world stands for the solver's body
  if (a == _impl->bodies.end() || (!none && b == _impl->bodies.end()) || id.value == by.value)
    throw cvc::physics_error("add_outside_contact: unknown or removed body id " +
                             std::to_string(a == _impl->bodies.end() ? id.value : by.value));
  guarded([&] {
    if (a->second.motion == motion_type::dynamic) {
      if (impulse.x != 0.0 || impulse.y != 0.0 || impulse.z != 0.0)
        _impl->be->add_impulse(id, impulse);
      if (angular_impulse.x != 0.0 || angular_impulse.y != 0.0 || angular_impulse.z != 0.0)
        _impl->be->add_angular_impulse(id, angular_impulse);
    }
  });
  const bool first = id.value < by.value;
  const auto key = first ? std::make_pair(id.value, by.value) : std::make_pair(by.value, id.value);
  contact_event e;
  e.body_a.value = key.first;
  e.body_b.value = key.second;
  const material_id mby = none ? material_id(0) : b->second.settings.material;
  const material_id ma = first ? a->second.settings.material : mby;
  const material_id mb = first ? mby : a->second.settings.material;
  e.material_a = ma;
  e.material_b = mb;
  const std::vector<material> &mats = _impl->materials;
  if (ma < mats.size() && mb < mats.size())
    e.friction = mats[ma].friction * mats[mb].friction;
  e.point = point;
  // The impulse on `id` points away from `by`: from b toward a when a is `by`.
  const double n = std::sqrt(impulse.x * impulse.x + impulse.y * impulse.y + impulse.z * impulse.z);
  if (n > 0.0)
    e.normal = impulse * ((first ? -1.0 : 1.0) / n);
  e.outside = true;
  _impl->outside_next.emplace(key, e);
}

void world::set_meets_moving(body_id id, bool on) {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  const auto it = _impl->bodies.find(id.value);
  if (it == _impl->bodies.end())
    throw cvc::physics_error("set_meets_moving: unknown or removed body id " +
                             std::to_string(id.value));
  if (it->second.motion == motion_type::static_)
    throw cvc::physics_error("set_meets_moving: a static body meets only the moving ones");
  if (it->second.meets_moving == on)
    return;
  guarded([&] { _impl->be->set_meets(id, on, it->second.meets_statics); });
  it->second.meets_moving = on;
}

void world::set_meets_statics(body_id id, bool on) {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  const auto it = _impl->bodies.find(id.value);
  if (it == _impl->bodies.end())
    throw cvc::physics_error("set_meets_statics: unknown or removed body id " +
                             std::to_string(id.value));
  if (it->second.motion == motion_type::static_)
    throw cvc::physics_error("set_meets_statics: a static body meets only the moving ones");
  if (it->second.meets_statics == on)
    return;
  guarded([&] { _impl->be->set_meets(id, it->second.meets_moving, on); });
  it->second.meets_statics = on;
}

bool world::meets_moving(body_id id) const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  const auto it = _impl->bodies.find(id.value);
  return it == _impl->bodies.end() || it->second.meets_moving;
}

bool world::meets_statics(body_id id) const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  const auto it = _impl->bodies.find(id.value);
  return it == _impl->bodies.end() || it->second.meets_statics;
}

void world::move_kinematic(body_id id, const vec3 &p, const quat &q) {
  if (!finite(p) || !finite(q) || !unit_length(q))
    throw cvc::physics_error("move_kinematic: a finite position and a unit rotation are required");
  std::lock_guard<std::mutex> lock(_impl->mutex);
  guarded([&] { _impl->be->move_kinematic(id, p, q); });
}

field_id world::add_field(const field &f) {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return guarded([&] { return _impl->fields.add(*_impl->be, f); });
}

void world::set_field(field_id id, const field &f) {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  guarded([&] { _impl->fields.set(*_impl->be, id, f); });
}

field world::get_field(field_id id) const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return guarded([&] { return _impl->fields.get(id); });
}

void world::remove_field(field_id id) {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  _impl->fields.remove(id);
}

std::size_t world::field_count() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->fields.size();
}

rut_map world::field_ruts(field_id id) const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return guarded([&] { return _impl->fields.ruts(id); });
}

wake_info world::field_wake_info(field_id id) const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return guarded([&] { return _impl->fields.wake(id, _impl->cfg.fixed_dt); });
}

double world::field_wake_height(field_id id, double x, double y) const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return guarded([&] { return _impl->fields.wake_height(id, x, y); });
}

vehicle_id world::add_vehicle(const vehicle_desc &d, const vec3 &position, const quat &rotation) {
  if (!finite(position) || !finite(rotation) || !unit_length(rotation))
    throw cvc::physics_error("add_vehicle: a finite position and a unit rotation are required");
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return guarded([&] {
    const vehicle_id id = _impl->vehicles.add(*_impl->be, _impl->fields, d, position, rotation);
    body_desc chassis; // as vehicle_set::add built it
    chassis.shape = box{d.half_extents};
    chassis.mass = d.mass;
    chassis.linear_damping = 0.0;
    _impl->note_body(_impl->vehicles.chassis(id), chassis);
    return id;
  });
}

void world::remove_vehicle(vehicle_id id) {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  guarded([&] {
    const body_id chassis = _impl->vehicles.chassis(id);
    _impl->vehicles.remove(*_impl->be, _impl->fields, id);
    _impl->forget_body(chassis);
  });
}

std::size_t world::vehicle_count() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->vehicles.size();
}

void world::drive(vehicle_id id, const drive_command &c) {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  _impl->vehicles.drive(id, c);
}

void world::set_controls(vehicle_id id, const vehicle_controls &c) {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  _impl->vehicles.set_controls(id, c);
}

void world::set_vehicle_steer(vehicle_id id, double steer) {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  _impl->vehicles.set_steer(id, steer);
}

physics::vehicle_state world::vehicle_state(vehicle_id id) const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return guarded([&] { return _impl->vehicles.state(*_impl->be, id); });
}

vehicle_desc world::get_vehicle(vehicle_id id) const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->vehicles.desc(id);
}

void world::set_vehicle(vehicle_id id, const vehicle_desc &d) {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  guarded([&] { _impl->vehicles.tune(*_impl->be, id, d); });
}

boat_id world::add_boat(const boat_desc &d, const vec3 &position, const quat &rotation) {
  if (!finite(position) || !finite(rotation) || !unit_length(rotation))
    throw cvc::physics_error("add_boat: a finite position and a unit rotation are required");
  detail::boat_set::validate(d);
  body_desc hull = d.hull;
  hull.position = position;
  hull.rotation = rotation;
  std::lock_guard<std::mutex> lock(_impl->mutex);
  const body_id body = _impl->add_body(hull);
  try {
    return _impl->boats.add(d, body);
  } catch (...) {
    _impl->be->remove_body(body);
    _impl->fields.body_removed(body);
    _impl->forget_body(body);
    throw;
  }
}

void world::remove_boat(boat_id id) {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  const body_id hull = _impl->boats.remove(id);
  guarded([&] { _impl->be->remove_body(hull); });
  _impl->fields.body_removed(hull);
  _impl->forget_body(hull);
}

std::size_t world::boat_count() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->boats.size();
}

void world::set_boat_controls(boat_id id, const boat_controls &c) {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  _impl->boats.set_controls(id, c);
}

physics::boat_state world::boat_state(boat_id id) const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return guarded(
      [&] { return _impl->boats.state(*_impl->be, _impl->fields, id, _impl->field_time()); });
}

boat_desc world::get_boat(boat_id id) const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->boats.desc(id);
}

field_load world::field_load_on(body_id id) const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->fields.load(id);
}

water_sample world::water_at(const vec3 &p) const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  water_sample out;
  detail::field_set::wake_read wake;
  wake.on = true; // every body's waves
  _impl->fields.water_at(p, _impl->field_time(), out, wake);
  return out;
}

water_sample world::water_at(const vec3 &p, body_id self) const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  water_sample out;
  detail::field_set::wake_read wake;
  wake.on = true;
  wake.body = self; // the others' waves, as self feels them
  _impl->fields.water_at(p, _impl->field_time(), out, wake);
  return out;
}

step_report world::step() {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->step();
}

step_report world::step(std::uint64_t n) {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->step(n);
}

std::uint64_t world::follow(const cvc::world_clock &clock) {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  if (!_impl->follower) {
    _impl->follower = cvc::clock_follower::for_step(clock, _impl->cfg.fixed_dt);
    // The field time is the clock's from here on, so a renderer drawing a free surface at the
    // clock's time draws what the bodies feel.
    _impl->field_t0 = clock.t();
    _impl->field_tick0 = _impl->tick;
    return 0;
  }
  const std::uint64_t n = _impl->follower->take(clock);
  _impl->step(n);
  return n;
}

std::uint64_t world::tick() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->tick;
}

double world::time() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return static_cast<double>(_impl->tick) * _impl->cfg.fixed_dt;
}

double world::field_time() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->field_time();
}

void world::set_field_time(double t) {
  if (!std::isfinite(t))
    throw cvc::physics_error("set_field_time: the time must be finite");
  std::lock_guard<std::mutex> lock(_impl->mutex);
  _impl->field_t0 = t;
  _impl->field_tick0 = _impl->tick;
}

std::vector<contact_event> world::contacts() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->contacts;
}

step_report world::last_report() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->last;
}

std::optional<ray_hit> world::raycast(const vec3 &from, const vec3 &to) const {
  if (!finite(from) || !finite(to))
    throw cvc::physics_error("raycast: the segment must be finite");
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return guarded([&] { return _impl->be->raycast(from, to); });
}

std::vector<std::uint8_t> world::save() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->save();
}

void world::restore(const std::vector<std::uint8_t> &state) {
  state_header h{};
  if (state.size() < sizeof(h))
    throw cvc::physics_error("restore: the state is truncated");
  std::memcpy(&h, state.data(), sizeof(h));
  if (std::memcmp(h.magic, kMagic, sizeof(kMagic)) != 0 || h.format != kFormat)
    throw cvc::physics_error("restore: not a cvc::physics state, or an unknown format");
  if (h.engine_bytes > state.size() - sizeof(h))
    throw cvc::physics_error("restore: the state's length does not match its header");
  std::lock_guard<std::mutex> lock(_impl->mutex);
  if (h.backend != static_cast<std::uint32_t>(_impl->cfg.backend))
    throw cvc::physics_error("restore: the state was saved by a different backend");
  if (h.bodies != _impl->be->body_count() || h.materials != _impl->materials.size())
    throw cvc::physics_error("restore: this world does not hold the bodies and materials the "
                             "state was saved with");
  const std::string engine(reinterpret_cast<const char *>(state.data()) + sizeof(h),
                           static_cast<size_t>(h.engine_bytes));
  const vec3 origin{h.origin[0], h.origin[1], h.origin[2]};
  // After the engine's bytes: the vehicles' section exactly when the world has vehicles, then
  // the ruts' exactly when it has rutted media.
  const std::string rest(reinterpret_cast<const char *>(state.data()) + sizeof(h) +
                             static_cast<size_t>(h.engine_bytes),
                         state.size() - sizeof(h) - static_cast<size_t>(h.engine_bytes));
  const auto section = [&](std::size_t at, const char(&magic)[8]) {
    return rest.size() >= at + sizeof(magic) &&
           std::memcmp(rest.data() + at, magic, sizeof(magic)) == 0;
  };
  const bool want_vehicles = _impl->vehicles.size() > 0;
  const bool want_ruts = _impl->fields.has_ruts();
  const bool want_surfaces = _impl->fields.has_surfaces();
  const bool want_hulls = _impl->fields.has_hulls();
  const bool want_boats = _impl->boats.size() > 0;
  const bool want_wakes = _impl->fields.has_wakes();
  if (want_vehicles != section(0, kVehicleMagic) ||
      (!want_vehicles && !want_ruts && !want_surfaces && !want_hulls && !want_boats &&
       !want_wakes && !rest.empty()))
    throw cvc::physics_error("restore: this world does not hold the vehicles the state was "
                             "saved with");
  guarded([&] { _impl->be->restore_engine(engine, origin); });
  std::size_t pos = 0;
  if (want_vehicles) {
    pos = sizeof(kVehicleMagic);
    _impl->vehicles.restore(*_impl->be, rest, pos);
  }
  if (want_ruts) {
    if (!section(pos, kRutMagic))
      throw cvc::physics_error("restore: this world's rutted media differ from the state's");
    pos += sizeof(kRutMagic);
    _impl->fields.restore_ruts(rest, pos);
  }
  double field_t0 = _impl->field_t0;
  std::uint64_t field_tick0 = _impl->field_tick0;
  if (want_surfaces) {
    if (!section(pos, kSurfaceMagic) ||
        pos + sizeof(kSurfaceMagic) + sizeof(field_t0) + sizeof(field_tick0) > rest.size())
      throw cvc::physics_error("restore: this world's free surfaces differ from the state's");
    pos += sizeof(kSurfaceMagic);
    std::memcpy(&field_t0, rest.data() + pos, sizeof(field_t0));
    pos += sizeof(field_t0);
    std::memcpy(&field_tick0, rest.data() + pos, sizeof(field_tick0));
    pos += sizeof(field_tick0);
    _impl->fields.check_surfaces(rest, pos);
  }
  if (want_hulls) {
    if (!section(pos, kHullMagic))
      throw cvc::physics_error("restore: this world's hulls differ from the state's");
    pos += sizeof(kHullMagic);
    _impl->fields.restore_hulls(rest, pos);
  }
  if (want_boats) {
    if (!section(pos, kBoatMagic))
      throw cvc::physics_error("restore: this world's boats differ from the state's");
    pos += sizeof(kBoatMagic);
    _impl->boats.restore(rest, pos);
  }
  if (want_wakes) {
    const int version = section(pos, kWakeMagic) ? 2 : section(pos, kWakeMagic1) ? 1 : 0;
    if (version == 0)
      throw cvc::physics_error("restore: this world's wakes differ from the state's");
    pos += sizeof(kWakeMagic);
    _impl->fields.restore_wakes(rest, pos, version);
  }
  if (pos != rest.size())
    throw cvc::physics_error("restore: the state's length does not match its sections");
  _impl->cfg.origin = origin;
  _impl->field_t0 = field_t0;
  _impl->field_tick0 = field_tick0;
  _impl->tick = h.tick;
  _impl->contacts.clear();
  guarded([&] { _impl->reread_static(); });
}

std::uint64_t world::state_hash() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  const std::vector<std::uint8_t> s = _impl->save();
  return fnv1a(s.data(), s.size());
}

world_snapshot world::snapshot() const {
  world_snapshot out;
  std::lock_guard<std::mutex> lock(_impl->mutex);
  out.tick = _impl->tick;
  out.time = static_cast<double>(_impl->tick) * _impl->cfg.fixed_dt;
  out.config = _impl->cfg;
  out.report = _impl->last;
  out.materials = _impl->materials;
  out.contacts = _impl->contacts;
  guarded([&] {
    // The moving bodies' states in one batch read.
    std::vector<body_id> ids;
    std::vector<const impl::body_info *> infos;
    ids.reserve(_impl->bodies.size());
    infos.reserve(_impl->bodies.size());
    for (const auto &e : _impl->bodies)
      if (e.second.motion != motion_type::static_) {
        body_id id;
        id.value = e.first;
        ids.push_back(id);
        infos.push_back(&e.second);
      }
    std::vector<body_state> states;
    _impl->be->states(ids, states);
    out.bodies.resize(ids.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
      body_snapshot &b = out.bodies[i];
      b.id = ids[i];
      b.motion = infos[i]->motion;
      b.settings = infos[i]->settings;
      b.user_data = infos[i]->user_data;
      b.state = states[i];
      b.fields = _impl->fields.load(ids[i]);
    }
    if (!_impl->static_list || _impl->static_list_version != _impl->static_version) {
      auto statics = std::make_shared<std::vector<body_snapshot>>();
      for (const auto &e : _impl->bodies)
        if (e.second.motion == motion_type::static_)
          statics->push_back(_impl->snapshot_of(e.first, e.second));
      _impl->static_list = std::move(statics);
      _impl->static_list_version = _impl->static_version;
    }
    out.static_bodies = _impl->static_list;
    out.static_version = _impl->static_version;
    _impl->fields.snapshot(out.fields);
    _impl->vehicles.snapshot(*_impl->be, out.vehicles);
  });
  return out;
}

world_snapshot world::snapshot(const std::vector<body_id> &bodies,
                               const std::vector<vehicle_id> &vehicles,
                               const std::vector<field_id> &fields) const {
  world_snapshot out;
  auto statics = std::make_shared<std::vector<body_snapshot>>();
  std::vector<std::uint32_t> body_ids, vehicle_ids, field_ids;
  for (const body_id id : bodies)
    body_ids.push_back(id.value);
  for (const vehicle_id id : vehicles)
    vehicle_ids.push_back(id.value);
  for (const field_id id : fields)
    field_ids.push_back(id.value);
  for (std::vector<std::uint32_t> *ids : {&body_ids, &vehicle_ids, &field_ids}) {
    std::sort(ids->begin(), ids->end());
    ids->erase(std::unique(ids->begin(), ids->end()), ids->end());
  }
  std::lock_guard<std::mutex> lock(_impl->mutex);
  out.tick = _impl->tick;
  out.time = static_cast<double>(_impl->tick) * _impl->cfg.fixed_dt;
  out.config = _impl->cfg;
  out.report = _impl->last;
  out.materials = _impl->materials;
  out.static_version = _impl->static_version;
  guarded([&] {
    for (const std::uint32_t id : body_ids) {
      const auto it = _impl->bodies.find(id);
      if (it == _impl->bodies.end())
        continue;
      (it->second.motion == motion_type::static_ ? *statics : out.bodies)
          .push_back(_impl->snapshot_of(id, it->second));
    }
    for (const std::uint32_t id : vehicle_ids) {
      vehicle_snapshot v;
      v.id.value = id;
      if (!_impl->vehicles.contains(v.id))
        continue;
      v.desc = _impl->vehicles.desc(v.id);
      v.state = _impl->vehicles.state(*_impl->be, v.id);
      out.vehicles.push_back(std::move(v));
    }
    if (!field_ids.empty()) {
      std::vector<field_snapshot> every;
      _impl->fields.snapshot(every);
      for (field_snapshot &f : every)
        if (std::binary_search(field_ids.begin(), field_ids.end(), f.id.value))
          out.fields.push_back(std::move(f));
    }
  });
  out.static_bodies = std::move(statics);
  return out;
}

vec3 world::origin() const {
  std::lock_guard<std::mutex> lock(_impl->mutex);
  return _impl->cfg.origin;
}

void world::rebase(const vec3 &new_origin) {
  if (!finite(new_origin))
    throw cvc::physics_error("rebase: the origin must be finite");
  std::lock_guard<std::mutex> lock(_impl->mutex);
  guarded([&] {
    _impl->be->rebase(new_origin);
    _impl->reread_static();
  });
  _impl->cfg.origin = new_origin;
}

} // namespace physics
} // namespace cvc

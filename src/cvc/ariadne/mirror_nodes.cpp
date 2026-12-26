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

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

// mirror_nodes.cpp -- the node types a MirrorSceneAdapter draws besides geometry and groups
// (mirror_scene_adapter.h): a nav_swarm and its swarm_layer children, an entity_layer (the world's
// vehicles), a generated_world. Each is the neutral half of its cvcGL realizer: the swarm's layers
// as cvcGL's swarm_nodes.cpp makes them (the same meshes, colours and sizes, its LOD rungs left to
// the renderer), a fleet as entity_view.cpp poses it (each vehicle on its chassis body, posed
// between the last two physics steps, its wheels where its plant has them), a generated world's
// meshes and its theme's models as world_nodes.cpp draws them.

#include <algorithm>
#include <boost/any.hpp>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cvc/ariadne/bind.h>
#include <cvc/ariadne/color_value.h>
#include <cvc/ariadne/mirror_scene_adapter.h>
#include <cvc/ariadne/scene_caps.h>
#include <cvc/ariadne/scene_swarm.h>
#include <cvc/ariadne/scene_world.h>
#include <cvc/ariadne/world_vehicles.h>
#include <cvc/core/app.h>
#include <cvc/core/scene_clocks.h>
#include <cvc/core/world_clock.h>
#include <cvc/geometry/geometry.h>
#include <cvc/physics/pose_binding.h>
#include <cvc/physics/pose_tracker.h>
#include <cvc/state/state.h>
#include <cvc/world/generated_world.h>
#include <cvc/world/model_assets.h>
#include <cvc/world/world_geometry.h>
#include <map>
#include <memory>
#include <unordered_map>

namespace cvc {
namespace ariadne {

namespace {

constexpr double kPi = 3.14159265358979323846;

void warn(std::vector<std::string> *w, const std::string &m) {
  if (w)
    w->push_back(m);
}

// A template mesh (forward +x, up +z): `verts` [3V] lifted by z, `tris` [3T].
std::shared_ptr<const cvc::geometry> template_mesh(const std::vector<double> &verts,
                                                   const std::vector<std::uint32_t> &tris,
                                                   double z = 0.0) {
  cvc::geometry g;
  for (std::size_t k = 0; k + 2 < verts.size(); k += 3)
    g.points().push_back({verts[k], verts[k + 1], verts[k + 2] + z});
  for (std::size_t t = 0; t + 2 < tris.size(); t += 3)
    g.tris().push_back({static_cast<cvc::geometry::index_t>(tris[t]),
                        static_cast<cvc::geometry::index_t>(tris[t + 1]),
                        static_cast<cvc::geometry::index_t>(tris[t + 2])});
  return std::make_shared<const cvc::geometry>(std::move(g));
}

// A vehicle's size from its physics (as vehicle_view.cpp's shape_of).
mirror_vehicle_size size_of(const physics::vehicle_desc &d) {
  mirror_vehicle_size s;
  s.length = 2.0 * d.half_extents.x;
  s.width = 2.0 * d.half_extents.y;
  s.height = 2.0 * d.half_extents.z;
  s.wheelbase = d.wheelbase();
  s.track = d.track();
  s.wheel_radius = d.axles.empty() ? 0.4 : d.axles.front().wheel_radius;
  if (!d.axles.empty()) {
    double lo = d.axles.front().x, hi = lo;
    for (const physics::axle_desc &a : d.axles) {
      lo = std::min(lo, a.x);
      hi = std::max(hi, a.x);
    }
    s.axle_x = 0.5 * (lo + hi);
  }
  return s;
}

// ---------------------------------------------------------------------------------------------
// nav_swarm, swarm_layer
// ---------------------------------------------------------------------------------------------

// A number prop, or a state key's number (read each frame, never seeded): swarm_nodes.cpp's.
struct live_number {
  double value = 0.0;
  std::string key;
  double read(cvc::app &app) const {
    return key.empty() ? value : read_or<double>(app, key, value);
  }
};
live_number live_prop(const Value &props, const std::string &name, double def,
                      const std::string &prefix) {
  live_number n;
  n.value = def;
  const Value *v = props.find(name);
  if (!v)
    return n;
  if (v->is_map()) {
    n.value = v->num("default", def);
    const std::string b = v->str("bind");
    if (!b.empty())
      n.key = resolve_bind(prefix, b);
    return n;
  }
  const double d = v->as_double(std::nan(""));
  if (std::isfinite(d))
    n.value = d;
  else if (!v->as_string().empty())
    n.key = resolve_bind(prefix, v->as_string());
  return n;
}

void layer_rgb(const Value &props, double rgb[3]) {
  const Value *v = props.find("color");
  if (!v)
    return;
  float c[3];
  if (v->is_seq() && v->items.size() >= 3) {
    for (int k = 0; k < 3; ++k)
      rgb[k] = std::clamp(v->items[k].as_double(rgb[k]), 0.0, 1.0);
  } else if (parse_color_text(v->as_string(), c)) {
    for (int k = 0; k < 3; ++k)
      rgb[k] = c[k];
  }
}

struct swarm_driver;

// One swarm_layer node: its parts under its group.
struct mlayer {
  SceneNode spec;
  mirror_id group = 0;
  std::map<std::string, mirror_id> parts;
  virtual ~mlayer() = default;
  virtual void build(swarm_driver &v, SceneMirror &m) = 0;
  virtual void tick(swarm_driver &v, SceneMirror &m, bool fresh) = 0;

  // A part of the layer (its mesh, its lines), with the defaults given and then the layer's
  // material: (swarm_nodes.cpp's layer::mesh).
  mirror_node *part(SceneMirror &m, const std::string &suffix, mirror_kind kind, double ambient,
                    double diffuse, double specular = 0.0, double power = 1.0) {
    drop(m, suffix);
    const mirror_id id = m.add(group, spec.id + suffix, kind, "swarm_layer");
    parts[suffix] = id;
    mirror_node *n = m.edit(id, 0);
    mirror_material &mt = n->material;
    mt.vertex_colors = true; // a layer's colours are its own (each vehicle's, each plane's)
    mt.ambient = static_cast<float>(ambient);
    mt.diffuse = static_cast<float>(diffuse);
    mt.specular = static_cast<float>(specular);
    mt.specular_power = static_cast<float>(power);
    if (spec.has_specular) {
      mt.specular = spec.specular;
      mt.specular_power = spec.specular_power;
    }
    if (spec.has_opacity && spec.opacity_bind.empty())
      mt.opacity = std::clamp(spec.opacity, 0.0f, 1.0f);
    if (spec.has_casts_shadow)
      mt.casts_shadow = spec.casts_shadow;
    return n;
  }
  mirror_id find(const std::string &suffix) const {
    const auto it = parts.find(suffix);
    return it == parts.end() ? 0 : it->second;
  }
  void drop(SceneMirror &m, const std::string &suffix) {
    if (const auto it = parts.find(suffix); it != parts.end()) {
      m.remove(it->second);
      parts.erase(it);
    }
  }
};

// What a nav_swarm node keeps: its swarm, its city's source and its layers (swarm_view).
struct swarm_driver : mirror_driver {
  cvc::app &app;
  std::string id, prefix;
  std::shared_ptr<SceneSwarm> swarm;
  std::vector<std::shared_ptr<mlayer>> layers;
  SceneMirror *mirror = nullptr;
  std::uint64_t gen = 0;
  long frame = 0;
  double speed0 = 0.0;

  std::string city, city_path, city_seen;
  bool synthetic = false, has_arena = false;
  swarm_arena arena;
  int grid = 96;
  double top = 0.0;

  std::string restarts_key, restarts_seen;
  std::string lockstep_key, follow_key, fps_key;
  std::chrono::steady_clock::time_point last_frame{};
  double fps = 0.0, since_fps = 0.0;

  int trail_k = 0, trail_every = 3;
  long trail_frames = 0;
  std::vector<double> trail_xyz;
  std::vector<float> trail_last;
  std::vector<int> trail_wr;
  std::uint64_t trail_rev = 0;

  explicit swarm_driver(cvc::app &a) : app(a) {}

  int follow() const { return read_or<int>(app, follow_key, -1); }

  swarm_city fallback_city() const {
    if (has_arena) {
      swarm_city c = arena_swarm_city(arena, grid);
      if (c.rows >= 2)
        return c;
    }
    return synthetic_swarm_city(grid);
  }

  void use(swarm_city c) {
    top = c.max_z;
    swarm->set_city(std::move(c));
  }

  void watch_city() {
    if (city.empty()) {
      if (!synthetic) {
        synthetic = true;
        use(fallback_city());
      }
      return;
    }
    const std::string status = read_or<std::string>(app, city_path + ".status", "");
    if (status == "error") {
      if (!synthetic) {
        std::fprintf(
            stderr, "nav_swarm '%s': the city %s failed to load (%s); the synthetic city\n",
            id.c_str(), city.c_str(), read_or<std::string>(app, city_path + ".error", "").c_str());
        synthetic = true;
        use(fallback_city());
      }
      return;
    }
    if (status != "ready")
      return;
    const std::string rev = read_or<std::string>(app, city_path + ".rev", "");
    if (rev.empty() || rev == city_seen)
      return;
    city_seen = rev;
    cvc::state *w = read_node(app, city_path + ".world");
    std::shared_ptr<const cvc::world::world_geometry> world;
    if (w) {
      try {
        world = boost::any_cast<std::shared_ptr<const cvc::world::world_geometry>>(w->data());
      } catch (const boost::bad_any_cast &) {
      }
    }
    if (!world) {
      std::fprintf(stderr, "nav_swarm '%s': the dataset %s has no world; the synthetic city\n",
                   id.c_str(), city.c_str());
      if (!synthetic) {
        synthetic = true;
        use(fallback_city());
      }
      return;
    }
    const std::string name = read_or<std::string>(
        app, city_path + ".canonical", read_or<std::string>(app, city_path + ".uri", city));
    swarm_city c = swarm_city_from_world(*world, grid, name);
    if (c.rows < 2)
      return;
    top = c.max_z;
    synthetic = false;
    swarm->set_city(std::move(c));
  }

  void keep_trails(const SceneSwarm::frame &f, const swarm_city &c) {
    if (trail_k <= 0)
      return;
    const int n = f.n;
    if (static_cast<int>(trail_wr.size()) != n) {
      trail_last.assign(f.pos.begin(), f.pos.end());
      trail_wr.assign(n, 0);
      trail_xyz.assign(static_cast<std::size_t>(3) * 2 * trail_k * n, 0.0);
      for (int i = 0; i < n; ++i) {
        const double z = f.ground[i] + 0.35;
        for (int s = 0; s < 2 * trail_k; ++s) {
          const std::size_t o = (static_cast<std::size_t>(i) * 2 * trail_k + s) * 3;
          trail_xyz[o] = f.pos[2 * i];
          trail_xyz[o + 1] = f.pos[2 * i + 1];
          trail_xyz[o + 2] = z;
        }
      }
      ++trail_rev;
      return;
    }
    if (++trail_frames % std::max(1, trail_every))
      return;
    const double jump = std::max(3.0, 3.0 * swarm->vehicle_length());
    const float jump2 = static_cast<float>(jump * jump);
    bool any = false;
    for (int i = 0; i < n; ++i) {
      const float dx = f.pos[2 * i] - trail_last[2 * i],
                  dy = f.pos[2 * i + 1] - trail_last[2 * i + 1];
      const float m2 = dx * dx + dy * dy;
      if (m2 < 1.0f)
        continue;
      if (m2 > jump2) {
        trail_last[2 * i] = f.pos[2 * i];
        trail_last[2 * i + 1] = f.pos[2 * i + 1];
        continue;
      }
      const std::size_t v = (static_cast<std::size_t>(i) * trail_k + trail_wr[i]) * 2;
      trail_xyz[3 * v] = trail_last[2 * i];
      trail_xyz[3 * v + 1] = trail_last[2 * i + 1];
      trail_xyz[3 * v + 2] = c.ground(trail_last[2 * i], trail_last[2 * i + 1]) + 0.35;
      trail_xyz[3 * (v + 1)] = f.pos[2 * i];
      trail_xyz[3 * (v + 1) + 1] = f.pos[2 * i + 1];
      trail_xyz[3 * (v + 1) + 2] = f.ground[i] + 0.35;
      trail_last[2 * i] = f.pos[2 * i];
      trail_last[2 * i + 1] = f.pos[2 * i + 1];
      trail_wr[i] = (trail_wr[i] + 1) % trail_k;
      any = true;
    }
    if (any)
      ++trail_rev;
  }

  void measure() {
    const auto t = std::chrono::steady_clock::now();
    if (last_frame.time_since_epoch().count() != 0) {
      const double dt = std::chrono::duration<double>(t - last_frame).count();
      if (dt > 0.0) {
        const double a = dt / (dt + 1.0);
        fps = fps <= 0.0 ? 1.0 / dt : fps + a * (1.0 / dt - fps);
        since_fps += dt;
        if (since_fps >= 0.5) {
          since_fps = 0.0;
          char b[32];
          std::snprintf(b, sizeof b, "%.1f", fps);
          write(app, fps_key, std::string(b));
        }
      }
    }
    last_frame = t;
  }

  bool adopt(const SceneNode &child, mirror_id gid, std::vector<std::string> *warnings) override;

  void tick(mirror_frame &f) override {
    ++frame;
    measure();
    if (speed0 <= 0.0)
      speed0 = std::max(1e-6, cvc::scene_clock(app, prefix).scale());
    watch_city();
    const std::string restarts = read_or<std::string>(app, restarts_key, "");
    if (restarts != restarts_seen) {
      const bool first = restarts_seen.empty() && frame == 1;
      restarts_seen = restarts;
      if (!first && swarm->has_city())
        swarm->restart();
    }
    const bool fresh = swarm->update(read_bool_or(app, lockstep_key, 0) != 0);
    if (!swarm->running())
      return;
    if (swarm->generation() != gen) {
      gen = swarm->generation();
      trail_wr.clear();
      trail_frames = 0;
      for (const auto &l : layers)
        l->build(*this, f.mirror);
    }
    if (fresh)
      keep_trails(swarm->now(), swarm->city());
    for (const auto &l : layers)
      l->tick(*this, f.mirror, fresh);
  }
};

// Every instance at its agent: T(x, y, ground) Rz(heading) S(scale).
void agent_poses(const SceneSwarm::frame &f, double scale, const double *z_over,
                 std::vector<double> &out) {
  out.resize(static_cast<std::size_t>(16) * f.n);
  for (int i = 0; i < f.n; ++i) {
    const double z = z_over ? z_over[i] : f.ground[i];
    const std::array<double, 16> m =
        mirror_yaw_pose(f.pos[2 * i], f.pos[2 * i + 1], z, f.heading[i], scale);
    std::copy(m.begin(), m.end(), out.begin() + 16 * i);
  }
}

// The vehicles.
struct agents_layer : mlayer {
  std::string look = "humvee";
  bool lod = true;
  bool model_read = false, have_model = false;
  vehicle_look resolved;
  mirror_vehicle_size size; // a Humvee's: the model is read at its chassis box's length
  void load_look() {
    model_read = true;
    if (look == "arrow" || look == "none")
      return;
    std::vector<std::string> why;
    resolved = vehicle_look_named(look, &why);
    if (resolved.kind == "file") {
      try {
        size = size_of(vehicle_desc_of(vehicle_archetype{}));
      } catch (const std::exception &) {
      }
      have_model = true; // the renderer reads it; cvcGL falls back to arrows where it cannot
    }
    for (const std::string &w : why)
      std::fprintf(stderr, "nav_swarm: %s\n", w.c_str());
  }
  void build(swarm_driver &v, SceneMirror &m) override {
    SceneSwarm &s = *v.swarm;
    if (!model_read)
      load_look();
    const double len = s.vehicle_length();
    // swarm_nodes.cpp's: one mesh without lod, its rungs' (the finest's material) with it.
    const bool rungs = lod && have_model;
    mirror_node *n = rungs ? part(m, "_body", mirror_kind::instances, 0.34, 0.9, 0.18, 18.0)
                           : part(m, "_body", mirror_kind::instances, 0.32, 0.9, 0.2, 18.0);
    mirror_instances &in = n->instances;
    in.look.name = look;
    if (have_model) {
      in.look.k = mirror_look::kind::vehicle;
      in.look.vehicle = resolved;
      in.look.size = size;
      in.look.size.base_z = 0.0; // resting on the agent's ground
    } else {
      const double tip = len, back = -0.45 * len, half = 0.42 * len;
      in.look.k = mirror_look::kind::mesh;
      in.look.mesh.geometry =
          template_mesh({tip, 0.0, 0.0, back, half, 0.0, back, -half, 0.0}, {0, 1, 2}, 0.6);
    }
    in.count = static_cast<std::size_t>(s.size());
    in.colors.assign(s.colors().begin(), s.colors().end());
    in.poses.assign(16 * in.count, 0.0);
    n->props = spec.props; // its lod: hints (near_cap, lod_px) for a renderer's own LOD
  }
  void tick(swarm_driver &v, SceneMirror &m, bool fresh) override {
    const SceneSwarm::frame &f = v.swarm->now();
    const mirror_id id = find("_body");
    const mirror_node *n = m.node(id);
    if (!n || f.n <= 0 || static_cast<std::size_t>(f.n) != n->instances.count || !fresh)
      return;
    const double k = n->instances.look.k == mirror_look::kind::vehicle && size.length > 1e-9
                         ? v.swarm->vehicle_length() / size.length
                         : 1.0;
    mirror_node *e = m.edit(id, mirror_dirty::instances);
    agent_poses(f, k, nullptr, e->instances.poses);
    // White while wall-following, green once there, else its colour, every second frame: as cvcGL
    // draws an untextured swarm without lod (with lod, each its colour).
    if (!(lod && have_model) && v.frame % 2 == 0) {
      std::vector<float> &c = e->instances.colors;
      const std::vector<float> &base = v.swarm->colors();
      c.resize(base.size());
      for (int i = 0; i < f.n; ++i)
        for (int q = 0; q < 3; ++q)
          c[3 * i + q] = f.reached[i] ? (q == 0   ? 110
                                         : q == 1 ? 190
                                                  : 130) /
                                            255.0f
                         : f.mode[i] == 1 ? 1.0f
                                          : base[3 * i + q];
      e->dirty |= mirror_dirty::colors;
    }
  }
};

// A flag on a pole over each vehicle, flying to its left.
struct flags_layer : mlayer {
  void build(swarm_driver &v, SceneMirror &m) override {
    SceneSwarm &s = *v.swarm;
    const double gsz = s.vehicle_length();
    const double ph = gsz * 1.5, pr = gsz * 0.03, fw = gsz * 0.7, fh = gsz * 0.4;
    const std::vector<double> fv = {-pr, -pr, 0.0,     pr,  -pr, 0.0, pr,  pr,  0.0,
                                    -pr, pr,  0.0,     -pr, -pr, ph,  pr,  -pr, ph,
                                    pr,  pr,  ph,      -pr, pr,  ph,  0.0, 0.0, ph - fh,
                                    0.0, -fw, ph - fh, 0.0, -fw, ph,  0.0, 0.0, ph};
    const std::vector<std::uint32_t> ft = {0, 2, 1, 0, 3, 2, 4,  5, 6,  4,  6, 7,  0, 1, 5,  0,
                                           5, 4, 1, 2, 6, 1, 6,  5, 2,  3,  7, 2,  7, 6, 3,  0,
                                           4, 3, 4, 7, 8, 9, 10, 8, 10, 11, 8, 10, 9, 8, 11, 10};
    mirror_node *n = part(m, "_mesh", mirror_kind::instances, 0.6, 0.7);
    n->instances.look.name = "flag";
    n->instances.look.mesh.geometry = template_mesh(fv, ft);
    n->instances.count = static_cast<std::size_t>(s.size());
    n->instances.colors.assign(s.colors().begin(), s.colors().end());
    n->instances.poses.assign(16 * n->instances.count, 0.0);
  }
  void tick(swarm_driver &v, SceneMirror &m, bool fresh) override {
    const SceneSwarm::frame &f = v.swarm->now();
    const mirror_id id = find("_mesh");
    const mirror_node *n = m.node(id);
    if (fresh && n && static_cast<std::size_t>(f.n) == n->instances.count)
      agent_poses(f, 1.0, nullptr, m.edit(id, mirror_dirty::instances)->instances.poses);
  }
};

// A tall beacon over each goal, its apex on the spot; sunk (hidden) once its vehicle is there.
struct goals_layer : mlayer {
  std::uint64_t targets_seen = 0;
  void build(swarm_driver &v, SceneMirror &m) override {
    SceneSwarm &s = *v.swarm;
    const double span = s.city().span(), wall_h = s.wall_height();
    const double phys = s.vehicle_radius() / s.city().scale;
    const double gh = std::min(0.006 * span, 2.5 * phys);
    const double ght = std::min(1.2 * wall_h, 22.0 * phys);
    const std::vector<double> pv = {0,   0,  0,  -gh, -gh, ght, gh, -gh,
                                    ght, gh, gh, ght, -gh, gh,  ght};
    const std::vector<std::uint32_t> pt = {0, 1, 2, 0, 2, 3, 0, 3, 4, 0, 4, 1, 1, 3, 2, 1, 4, 3};
    mirror_node *n = part(m, "_mesh", mirror_kind::instances, 0.5, 0.75, 0.15);
    n->instances.look.name = "beacon";
    n->instances.look.mesh.geometry = template_mesh(pv, pt);
    n->instances.count = static_cast<std::size_t>(s.size());
    n->instances.colors.assign(s.colors().begin(), s.colors().end());
    n->instances.poses.assign(16 * n->instances.count, 0.0);
    n->instances.hidden.assign(n->instances.count, 0);
    targets_seen = ~std::uint64_t(0);
  }
  void tick(swarm_driver &v, SceneMirror &m, bool) override {
    SceneSwarm &s = *v.swarm;
    const mirror_id id = find("_mesh");
    const mirror_node *n = m.node(id);
    if (!n || static_cast<std::size_t>(s.size()) != n->instances.count)
      return;
    if (s.targets_revision() != targets_seen) { // a target moved: its beacons go with it
      targets_seen = s.targets_revision();
      mirror_node *e = m.edit(id, mirror_dirty::instances | mirror_dirty::colors);
      const std::vector<float> &gw = s.goals();
      for (int i = 0; i < s.size(); ++i) {
        const std::array<double, 16> p = mirror_yaw_pose(
            gw[2 * i], gw[2 * i + 1], s.city().ground(gw[2 * i], gw[2 * i + 1]), 0.0);
        std::copy(p.begin(), p.end(), e->instances.poses.begin() + 16 * i);
      }
      e->instances.hidden.assign(e->instances.count, 0);
    }
    const SceneSwarm::frame &f = s.now();
    if (v.frame % 5 == 0 && f.n == s.size()) {
      const mirror_node *c = m.node(id);
      bool changed = false;
      for (int i = 0; i < f.n && !changed; ++i)
        changed = f.reached[i] && !c->instances.hidden[i];
      if (changed) {
        mirror_node *e = m.edit(id, mirror_dirty::colors);
        for (int i = 0; i < f.n; ++i)
          if (f.reached[i])
            e->instances.hidden[i] = 1;
      }
    }
  }
};

// Line segments over the trails' rings: every vehicle's (trails) or the followed one's (path).
void ring_lines(mirror_lines &l, int n, int k, const float *color, double dim,
                const float *fixed_rgb) {
  l.points.assign(static_cast<std::size_t>(6) * n * k, 0.0);
  l.colors.resize(static_cast<std::size_t>(6) * n * k);
  l.segments.resize(static_cast<std::size_t>(2) * n * k);
  for (int i = 0; i < n; ++i)
    for (int s = 0; s < k; ++s)
      for (int e = 0; e < 2; ++e) {
        const std::size_t v = (static_cast<std::size_t>(i) * k + s) * 2 + e;
        for (int q = 0; q < 3; ++q)
          l.colors[3 * v + q] =
              fixed_rgb ? fixed_rgb[q] : static_cast<float>(dim * color[3 * i + q]);
        l.segments[v] = static_cast<std::uint32_t>(v);
      }
}

struct trails_layer : mlayer {
  live_number width;
  std::uint64_t seen = 0;
  int n = 0;
  void build(swarm_driver &v, SceneMirror &m) override {
    n = v.swarm->size();
    mirror_node *nd = part(m, "_lines", mirror_kind::lines, 1.0, 0.0);
    ring_lines(nd->lines, n, v.trail_k, v.swarm->colors().data(), 0.45, nullptr);
    nd->lines.width = width.read(v.app);
    nd->material.depth_offset = 1.0;
    if (!spec.has_casts_shadow)
      nd->material.casts_shadow = false;
    seen = 0;
  }
  void tick(swarm_driver &v, SceneMirror &m, bool) override {
    const mirror_id id = find("_lines");
    const mirror_node *nd = m.node(id);
    if (!nd)
      return;
    const double w = width.read(v.app);
    if (nd->lines.width != w)
      m.edit(id, mirror_dirty::lines)->lines.width = w;
    if (v.trail_rev != seen && v.trail_xyz.size() == static_cast<std::size_t>(6) * v.trail_k * n) {
      seen = v.trail_rev;
      m.edit(id, mirror_dirty::lines)->lines.points = v.trail_xyz;
    }
  }
};

struct path_layer : mlayer {
  live_number width;
  std::uint64_t seen = 0;
  int shown = -2;
  void build(swarm_driver &v, SceneMirror &m) override {
    static const float yellow[3] = {1.0f, 0.85f, 0.10f};
    mirror_node *nd = part(m, "_lines", mirror_kind::lines, 1.0, 0.0);
    ring_lines(nd->lines, 1, v.trail_k, nullptr, 1.0, yellow);
    nd->lines.width = width.read(v.app);
    nd->material.depth_offset = 2.0; // over the fleet's trails
    nd->material.casts_shadow = false;
    nd->visible = false;
    seen = 0;
    shown = -2;
  }
  void tick(swarm_driver &v, SceneMirror &m, bool) override {
    const mirror_id id = find("_lines");
    if (!m.node(id))
      return;
    const int fol = v.follow();
    const int n = v.swarm->size();
    const bool on =
        fol >= 0 && fol < n && v.trail_xyz.size() == static_cast<std::size_t>(6) * v.trail_k * n;
    if ((on ? fol : -1) != shown) {
      shown = on ? fol : -1;
      m.set_visible(id, on);
      seen = 0;
    }
    if (!on)
      return;
    const double w = width.read(v.app);
    if (m.node(id)->lines.width != w)
      m.edit(id, mirror_dirty::lines)->lines.width = w;
    if (v.trail_rev == seen)
      return;
    seen = v.trail_rev;
    const std::size_t s = static_cast<std::size_t>(6) * v.trail_k;
    m.edit(id, mirror_dirty::lines)
        ->lines.points.assign(v.trail_xyz.begin() + static_cast<std::ptrdiff_t>(fol * s),
                              v.trail_xyz.begin() + static_cast<std::ptrdiff_t>((fol + 1) * s));
  }
};

// The walls the fleet has sensed: a box per discovered wall cell, see-through, in the colours of
// the planes that saw it, cycling where several did, with a gentle pulse.
struct belief_layer : mlayer {
  double height = 0.0;
  std::uint64_t seen = ~std::uint64_t(0);
  std::size_t cells = ~std::size_t(0);
  std::vector<int> vert_cell;
  std::vector<double> cell_rgb;
  void build(swarm_driver &, SceneMirror &m) override {
    drop(m, "_mesh");
    seen = ~std::uint64_t(0);
    cells = ~std::size_t(0);
    vert_cell.clear();
  }
  void paint(swarm_driver &v, double phase) {
    const auto &walls = v.swarm->sensed_walls();
    const auto &pc = v.swarm->plane_colors();
    const int M = static_cast<int>(pc.size() / 3);
    const double pulse = 0.6 + 0.4 * (0.5 + 0.5 * std::sin(phase * 2.0 * kPi));
    cell_rgb.assign(walls.size() * 3, 0.0);
    for (std::size_t w = 0; w < walls.size(); ++w) {
      const auto &pl = walls[w].planes;
      const int ns = static_cast<int>(pl.size());
      if (ns == 0)
        continue;
      const double pos = phase * ns;
      const int a = static_cast<int>(pos) % ns, b = (a + 1) % ns;
      const double fr = pos - std::floor(pos);
      const int pa = std::clamp(pl[a], 0, std::max(0, M - 1)),
                pb = std::clamp(pl[b], 0, std::max(0, M - 1));
      for (int k = 0; k < 3; ++k) {
        const double c = M > 0 ? pc[3 * pa + k] * (1 - fr) + pc[3 * pb + k] * fr : 0.8;
        // As cvcGL's (a byte a channel).
        cell_rgb[3 * w + k] =
            static_cast<unsigned char>(std::clamp(c * 255.0 * pulse, 0.0, 255.0)) / 255.0;
      }
    }
  }
  void tick(swarm_driver &v, SceneMirror &m, bool) override {
    SceneSwarm &s = *v.swarm;
    const double phase = std::fmod(cvc::scene_clock(v.app, v.prefix).t() / (5.0 * v.speed0), 1.0);
    if (s.coverage_revision() != seen) {
      seen = s.coverage_revision();
      if (s.sensed_walls().size() != cells) {
        cells = s.sensed_walls().size();
        remesh(v, m, phase);
        return;
      }
    }
    const mirror_id id = find("_mesh");
    const mirror_node *nd = m.node(id);
    if (nd && v.frame % 3 == 0 && !vert_cell.empty() && nd->mesh.geometry) {
      paint(v, phase);
      cvc::geometry g = *nd->mesh.geometry; // copy-on-write: only the colours are new
      auto &cols = g.colors();
      for (std::size_t q = 0; q < vert_cell.size() && q < cols.size(); ++q)
        cols[q] = {cell_rgb[3 * vert_cell[q]], cell_rgb[3 * vert_cell[q] + 1],
                   cell_rgb[3 * vert_cell[q] + 2]};
      m.edit(id, mirror_dirty::geometry)->mesh.geometry =
          std::make_shared<const cvc::geometry>(std::move(g));
    }
  }
  void remesh(swarm_driver &v, SceneMirror &m, double phase) {
    SceneSwarm &s = *v.swarm;
    const swarm_city &c = s.city();
    const auto &walls = s.sensed_walls();
    if (walls.empty()) {
      drop(m, "_mesh");
      vert_cell.clear();
      return;
    }
    const double h = height > 0.0 ? height : std::min(40.0, 0.013 * c.span());
    const double dx = c.span() / std::max(1, c.cols - 1),
                 dy = (c.max_y - c.min_y) / std::max(1, c.rows - 1);
    std::vector<std::uint8_t> sensed(static_cast<std::size_t>(c.rows) * c.cols, 0);
    for (const auto &w : walls)
      sensed[w.cell] = 1;
    const auto at = [&](int r, int k) {
      return r >= 0 && k >= 0 && r < c.rows && k < c.cols &&
             sensed[static_cast<std::size_t>(r) * c.cols + k];
    };
    paint(v, phase);
    cvc::geometry g;
    vert_cell.clear();
    const auto quad = [&](const double a[3], const double b[3], const double e[3],
                          const double f[3], int w) {
      const auto base = static_cast<cvc::geometry::index_t>(g.points().size());
      for (const double *q : {a, b, e, f}) {
        g.points().push_back({q[0], q[1], q[2]});
        g.colors().push_back({cell_rgb[3 * w], cell_rgb[3 * w + 1], cell_rgb[3 * w + 2]});
        vert_cell.push_back(w);
      }
      g.tris().push_back({base, base + 1, base + 2});
      g.tris().push_back({base, base + 2, base + 3});
    };
    for (std::size_t w = 0; w < walls.size(); ++w) {
      const int i = walls[w].cell, r = i / c.cols, k = i % c.cols;
      const double xc = c.min_x + k * dx, yc = c.min_y + r * dy;
      const double x0 = xc - 0.5 * dx, x1 = xc + 0.5 * dx, y0 = yc - 0.5 * dy, y1 = yc + 0.5 * dy;
      const double z0 = c.ground(xc, yc), z1 = z0 + h;
      const int wi = static_cast<int>(w);
      const double t0[3] = {x0, y0, z1}, t1[3] = {x1, y0, z1}, t2[3] = {x1, y1, z1},
                   t3[3] = {x0, y1, z1};
      quad(t0, t1, t2, t3, wi);
      if (!at(r, k - 1)) {
        const double a[3] = {x0, y0, z0}, b[3] = {x0, y1, z0}, e[3] = {x0, y1, z1},
                     f[3] = {x0, y0, z1};
        quad(a, b, e, f, wi);
      }
      if (!at(r, k + 1)) {
        const double a[3] = {x1, y1, z0}, b[3] = {x1, y0, z0}, e[3] = {x1, y0, z1},
                     f[3] = {x1, y1, z1};
        quad(a, b, e, f, wi);
      }
      if (!at(r - 1, k)) {
        const double a[3] = {x1, y0, z0}, b[3] = {x0, y0, z0}, e[3] = {x0, y0, z1},
                     f[3] = {x1, y0, z1};
        quad(a, b, e, f, wi);
      }
      if (!at(r + 1, k)) {
        const double a[3] = {x0, y1, z0}, b[3] = {x1, y1, z0}, e[3] = {x1, y1, z1},
                     f[3] = {x0, y1, z1};
        quad(a, b, e, f, wi);
      }
    }
    mirror_id id = find("_mesh");
    if (!m.node(id)) {
      mirror_node *nd = part(m, "_mesh", mirror_kind::mesh, 0.9, 0.2);
      if (!spec.has_opacity)
        nd->material.opacity = 0.55f; // see-through: the city shows through
      nd->material.depth_offset = 1.0;
      id = nd->id;
    }
    m.edit(id, mirror_dirty::geometry)->mesh.geometry =
        std::make_shared<const cvc::geometry>(std::move(g));
  }
};

// Markers for a map: a pentagon per vehicle over the city's highest point.
struct dots_layer : mlayer {
  void build(swarm_driver &v, SceneMirror &m) override {
    SceneSwarm &s = *v.swarm;
    mirror_node *nd = part(m, "_mesh", mirror_kind::points, 1.0, 0.0);
    nd->points.g = mirror_points::glyph::pentagon;
    nd->points.size = std::max(s.vehicle_length() * 20.0, s.city().span() * 0.008);
    nd->points.colors.assign(s.colors().begin(), s.colors().end());
    nd->points.points.assign(static_cast<std::size_t>(3) * s.size(), 0.0);
    nd->points.headings.assign(s.size(), 0.0f);
    nd->material.lit = false;
    if (!spec.has_casts_shadow)
      nd->material.casts_shadow = false;
  }
  void tick(swarm_driver &v, SceneMirror &m, bool fresh) override {
    const SceneSwarm::frame &f = v.swarm->now();
    const mirror_id id = find("_mesh");
    const mirror_node *nd = m.node(id);
    if (!fresh || !nd || nd->points.headings.size() != static_cast<std::size_t>(f.n))
      return;
    mirror_points &p = m.edit(id, mirror_dirty::points)->points;
    for (int i = 0; i < f.n; ++i) {
      p.points[3 * i] = f.pos[2 * i];
      p.points[3 * i + 1] = f.pos[2 * i + 1];
      p.points[3 * i + 2] = v.top + 2.0;
      p.headings[i] = f.heading[i];
    }
  }
};

// The rally points on a map: a disc in a dark ring each, in its team's colour.
struct targets_layer : mlayer {
  std::uint64_t seen = ~std::uint64_t(0);
  void build(swarm_driver &, SceneMirror &) override { seen = ~std::uint64_t(0); }
  void tick(swarm_driver &v, SceneMirror &m, bool) override {
    SceneSwarm &s = *v.swarm;
    if (s.targets_revision() == seen)
      return;
    seen = s.targets_revision();
    mirror_node *nd = part(m, "_mesh", mirror_kind::points, 1.0, 0.0);
    nd->points.g = mirror_points::glyph::disc;
    nd->points.size = s.city().span() * 0.012;
    const auto &tp = s.targets();
    const auto &tc = s.target_colors();
    for (std::size_t t = 0; t < tp.size() / 2; ++t) {
      nd->points.points.insert(nd->points.points.end(), {tp[2 * t], tp[2 * t + 1], v.top + 4.0});
      nd->points.colors.insert(nd->points.colors.end(), {tc[3 * t], tc[3 * t + 1], tc[3 * t + 2]});
    }
    nd->material.lit = false;
    if (!spec.has_casts_shadow)
      nd->material.casts_shadow = false;
  }
};

// The synthetic city, or an arena: its walls and its ground, which shows the fleet's fog.
struct city_layer : mlayer {
  std::uint64_t seen = ~std::uint64_t(0);
  bool fog_on = false, leds = false;
  int px = 1;
  void build(swarm_driver &v, SceneMirror &m) override {
    SceneSwarm &s = *v.swarm;
    drop(m, "_walls");
    drop(m, "_ground");
    const swarm_city &c = s.city();
    if (c.real)
      return; // a real city: the data node draws it
    static const double wall_rgb[3] = {0.58, 0.58, 0.64}, arena_rgb[3] = {0.42, 0.44, 0.50},
                        ground_rgb[3] = {0.20, 0.23, 0.27};
    mirror_node *w = part(m, "_walls", mirror_kind::mesh, 0.35, 0.8, 0.1);
    w->mesh.geometry = std::make_shared<const cvc::geometry>(
        swarm_city_walls(c, s.wall_height(), c.arena ? arena_rgb : wall_rgb, c.arena ? 0.0 : 0.45));
    mirror_node *g = part(m, "_ground", mirror_kind::mesh, 0.65, 0.5);
    g->mesh.geometry = std::make_shared<const cvc::geometry>(swarm_city_ground(c, 0.0, ground_rgb));
    g->material.vertex_colors = false;
    fog_on = s.fog();
    px = leds ? 3 : 1;
    if (fog_on || leds) {
      g->material.color = {1.0f, 1.0f, 1.0f};
      if (leds) {
        g->material.ambient = 1.0f;
        g->material.diffuse = 0.0f;
      }
      g->mesh.texture = paint(s);
    } else {
      g->material.color = {static_cast<float>(ground_rgb[0]), static_cast<float>(ground_rgb[1]),
                           static_cast<float>(ground_rgb[2])};
    }
    seen = s.coverage_revision();
  }
  // Never seen near black, seen dim, in view lit; image row 0 is the grid's top (max y) row.
  std::shared_ptr<const mirror_texture> paint(SceneSwarm &s) const {
    const swarm_city &c = s.city();
    const auto &cov = s.coverage();
    const auto &bel = s.belief();
    auto t = std::make_shared<mirror_texture>();
    t->width = px * c.cols;
    t->height = px * c.rows;
    t->rgba.assign(static_cast<std::size_t>(4) * t->width * t->height, 255);
    static const unsigned char tiers[3][3] = {{20, 22, 26}, {40, 44, 50}, {62, 68, 78}};
    static const unsigned char wall[3] = {217, 64, 56}, ghost[3] = {242, 184, 64};
    const int W = t->width;
    for (int r = 0; r < c.rows; ++r)
      for (int k = 0; k < c.cols; ++k) {
        const std::size_t i = static_cast<std::size_t>(r) * c.cols + k;
        const int tier = !fog_on ? 2 : (i < cov.size() ? cov[i] : 0);
        const int b = leds && i < bel.size() ? bel[i] : 0;
        const int ir = c.rows - 1 - r;
        for (int sy = 0; sy < px; ++sy)
          for (int sx = 0; sx < px; ++sx) {
            unsigned char *p =
                t->rgba.data() + 4 * (static_cast<std::size_t>(px * ir + sy) * W + px * k + sx);
            const bool gutter = px > 1 && (sx == px - 1 || sy == px - 1);
            const unsigned char *col = b && !gutter ? (b == 2 ? ghost : wall) : tiers[tier];
            p[0] = col[0];
            p[1] = col[1];
            p[2] = col[2];
            p[3] = 255;
          }
      }
    return t;
  }
  void tick(swarm_driver &v, SceneMirror &m, bool) override {
    const mirror_id id = find("_ground");
    if (!m.node(id) || !(fog_on || leds) || v.swarm->coverage_revision() == seen)
      return;
    seen = v.swarm->coverage_revision();
    m.edit(id, mirror_dirty::geometry)->mesh.texture = paint(*v.swarm);
  }
};

// The ghosts: the cells the fleet's map blocks that the city does not, a see-through amber wall.
struct ghosts_layer : mlayer {
  double height = 0.0;
  double rgb[3] = {0.95, 0.72, 0.25};
  int shown = -1;
  void build(swarm_driver &, SceneMirror &m) override {
    drop(m, "_mesh");
    shown = -1;
  }
  void tick(swarm_driver &v, SceneMirror &m, bool) override {
    SceneSwarm &s = *v.swarm;
    const int n = s.ghosts();
    if (n == shown)
      return;
    shown = n;
    mirror_id id = find("_mesh");
    if (n <= 0) {
      if (m.node(id))
        m.set_visible(id, false);
      return;
    }
    swarm_city g = s.city();
    const auto &bel = s.belief();
    g.occ.assign(g.occ.size(), 0);
    for (std::size_t i = 0; i < bel.size() && i < g.occ.size(); ++i)
      g.occ[i] = bel[i] == 2 ? 1 : 0;
    g.prior.clear();
    g.terrain.reset();
    auto mesh = std::make_shared<const cvc::geometry>(
        swarm_city_walls(g, height > 0.0 ? height : s.wall_height(), rgb, 0.0));
    if (!m.node(id)) {
      mirror_node *nd = part(m, "_mesh", mirror_kind::mesh, 0.9, 0.2);
      if (!spec.has_opacity)
        nd->material.opacity = 0.45f;
      if (!spec.has_casts_shadow)
        nd->material.casts_shadow = false;
      id = nd->id;
    }
    m.edit(id, mirror_dirty::geometry)->mesh.geometry = std::move(mesh);
    m.set_visible(id, true);
  }
};

// The followed vehicle's place: a group a track camera follows by its id.
struct follow_layer : mlayer {
  void build(swarm_driver &, SceneMirror &) override {}
  void tick(swarm_driver &v, SceneMirror &m, bool) override {
    const int i = v.follow();
    const SceneSwarm::frame &f = v.swarm->now();
    if (i < 0 || i >= f.n)
      return;
    m.set_local(group, mirror_yaw_pose(f.pos[2 * i], f.pos[2 * i + 1], f.ground[i], f.heading[i]));
  }
};

bool swarm_driver::adopt(const SceneNode &n, mirror_id gid, std::vector<std::string> *warnings) {
  if (n.type != "swarm_layer")
    return false;
  const std::string kind = n.props.str("layer");
  std::shared_ptr<mlayer> l;
  if (kind == "agents") {
    auto a = std::make_shared<agents_layer>();
    a->look = n.props.str("look", "humvee");
    a->lod = n.props.flag("lod", true);
    l = a;
  } else if (kind == "flags") {
    l = std::make_shared<flags_layer>();
  } else if (kind == "goals") {
    l = std::make_shared<goals_layer>();
  } else if (kind == "trails" || kind == "path") {
    trail_k = std::max(trail_k, std::clamp(static_cast<int>(n.props.num("segments", 12)), 1, 1024));
    if (n.props.find("every") || kind == "trails")
      trail_every = std::max(1, static_cast<int>(n.props.num("every", 3)));
    if (kind == "trails") {
      auto t = std::make_shared<trails_layer>();
      t->width = live_prop(n.props, "width", 1.5, prefix);
      l = t;
    } else {
      auto p = std::make_shared<path_layer>();
      p->width = live_prop(n.props, "width", 4.0, prefix);
      l = p;
    }
  } else if (kind == "belief") {
    auto b = std::make_shared<belief_layer>();
    b->height = n.props.num("height", 0.0);
    l = b;
  } else if (kind == "dots") {
    l = std::make_shared<dots_layer>();
  } else if (kind == "targets") {
    l = std::make_shared<targets_layer>();
  } else if (kind == "city") {
    auto c = std::make_shared<city_layer>();
    c->leds = n.props.flag("belief", false);
    l = c;
  } else if (kind == "ghosts") {
    auto g = std::make_shared<ghosts_layer>();
    g->height = n.props.num("height", 0.0);
    layer_rgb(n.props, g->rgb);
    l = g;
  } else if (kind == "follow") {
    l = std::make_shared<follow_layer>();
  } else if (kind == "plan" || kind == "route" || kind == "sensor") {
    // cvcGL draws these (swarm_nodes.cpp); the mirror does not yet.
    warn(warnings, "ari: swarm_layer '" + n.id + "': layer '" + kind +
                       "' is not mirrored yet; its group stays empty");
    return true;
  } else {
    warn(warnings, "ari: swarm_layer '" + n.id + "': no layer '" + kind +
                       "' (agents, flags, goals, trails, path, belief, dots, targets, city, "
                       "ghosts, plan, route, sensor, follow)");
    return true;
  }
  l->spec = n;
  l->spec.children.clear();
  l->group = gid;
  layers.push_back(l);
  return true;
}

mirror_id realize_nav_swarm(mirror_context &ctx, const SceneNode &n, mirror_id parent,
                            std::shared_ptr<mirror_driver> &driver) {
  auto view = std::make_shared<swarm_driver>(ctx.app);
  view->id = n.id;
  view->prefix = ctx.prefix;
  view->mirror = &ctx.mirror;
  const std::string keys = resolve_bind(ctx.prefix, n.props.str("keys", "swarm"));
  swarm_spec spec = swarm_spec::from_props(n.props);
  spec.max_agents = static_cast<int>(scene_cap(n, "agents", spec.max_agents));
  if (!n.process.empty())
    spec.max_private_cells = kSceneProcessPrivateBeliefCells;
  view->grid = spec.grid;
  try {
    view->swarm = std::make_shared<SceneSwarm>(ctx.app, keys, spec);
  } catch (const std::exception &e) {
    warn(ctx.warnings, "ari: nav_swarm '" + n.id + "': " + e.what());
    return 0;
  }
  view->city = n.props.str("city");
  view->has_arena = spec.has_arena;
  view->arena = spec.arena;
  if (!view->city.empty())
    view->city_path = resolve_bind(ctx.prefix, "data." + view->city);
  view->restarts_key = resolve_bind(ctx.prefix, "sim.restarts");
  view->restarts_seen = read_or<std::string>(ctx.app, view->restarts_key, "");
  view->lockstep_key = keys + ".lockstep";
  view->follow_key = keys + ".follow";
  view->fps_key = keys + ".stats.fps";
  driver = view;
  return ctx.mirror.add(parent, n.id, mirror_kind::group, n.type);
}

mirror_id realize_stray_layer(mirror_context &ctx, const SceneNode &n, mirror_id,
                              std::shared_ptr<mirror_driver> &) {
  warn(ctx.warnings,
       "ari: swarm_layer '" + n.id + "': it draws a swarm, so it goes under a nav_swarm node");
  return 0;
}

// ---------------------------------------------------------------------------------------------
// entity_layer
// ---------------------------------------------------------------------------------------------

// The world's vehicles, one instances node an archetype, each on its chassis body (posed between
// the last two physics steps by the adapter's pose_binding), its wheels where its plant has them.
struct entity_driver : mirror_driver {
  std::string node_name;
  mirror_id id = 0;
  std::uint64_t rev = ~std::uint64_t(0);
  physics::pose_binding *bound = nullptr;
  physics::pose_binding::group_id group = 0;
  bool grouped = false;
  struct kind {
    mirror_id node = 0;
    std::vector<std::uint64_t> ids;
  };
  std::map<std::string, kind> kinds;
  // A chassis body's slot: its kind's node and its instance there.
  std::shared_ptr<std::map<physics::body_id, std::pair<mirror_id, std::size_t>>> slots;

  void rebuild(mirror_frame &f, WorldVehicles &v) {
    SceneMirror &m = f.mirror;
    if (grouped && bound == f.poses)
      f.poses->unbind_group(group);
    grouped = false;
    for (auto &[name, k] : kinds)
      m.remove(k.node);
    kinds.clear();
    slots = std::make_shared<std::map<physics::body_id, std::pair<mirror_id, std::size_t>>>();
    rev = v.revision();
    bound = f.poses;
    std::vector<physics::body_id> chassis;
    for (const entity_info &e : v.entities()) {
      if (!e.placed)
        continue;
      const vehicle_archetype *a = nullptr;
      for (const vehicle_archetype &x : v.archetypes())
        if (x.id == e.spec.archetype)
          a = &x;
      if (!a)
        continue;
      kind &k = kinds[a->id];
      if (!k.node) {
        k.node = m.add(id, node_name + "_" + a->id, mirror_kind::instances, "entity_layer");
        mirror_node *n = m.edit(k.node, 0);
        n->material.vertex_colors = true;
        mirror_look &look = n->instances.look;
        look.k = mirror_look::kind::vehicle;
        look.vehicle = a->look;
        look.name = a->id;
        try {
          const physics::vehicle_desc desc = vehicle_desc_of(*a, e.spec.mass, e.spec.max_speed);
          look.size = size_of(desc);
          look.size.base_z = e.posed ? -stand_height(desc) : -ride_height(desc, e.plant);
        } catch (const std::exception &) {
        }
      }
      mirror_node *n = m.edit(k.node, mirror_dirty::instances | mirror_dirty::colors);
      mirror_instances &in = n->instances;
      const std::size_t slot = in.count++;
      in.ids.push_back(e.id);
      in.colors.insert(in.colors.end(), e.spec.color.begin(), e.spec.color.end());
      in.colors2.insert(in.colors2.end(), e.spec.color2.begin(), e.spec.color2.end());
      // Where it is now, until its body's first pose.
      const std::array<double, 16> p = mirror_yaw_pose(e.x, e.y, e.z, e.yaw);
      in.poses.insert(in.poses.end(), p.begin(), p.end());
      k.ids.push_back(e.id);
      (*slots)[e.chassis] = {k.node, slot};
      chassis.push_back(e.chassis);
    }
    if (!chassis.empty() && f.poses) {
      SceneMirror *mp = &m;
      const auto table = slots;
      try {
        group = f.poses->bind_group(
            chassis, [mp, table](const std::vector<physics::pose_tracker::sample> &samples) {
              double w[16];
              for (const physics::pose_tracker::sample &s : samples) {
                const auto it = table->find(s.id);
                if (it == table->end())
                  continue;
                mirror_node *n = mp->edit(it->second.first, mirror_dirty::instances);
                if (!n || 16 * it->second.second + 16 > n->instances.poses.size())
                  continue;
                physics::pose_matrix(s.pose, w);
                std::copy(w, w + 16, n->instances.poses.begin() + 16 * it->second.second);
              }
            });
        grouped = true;
      } catch (const std::exception &ex) {
        f.app.log(1, std::string("ari: mirror entity layer: ") + ex.what() + "\n");
      }
    }
  }

  void tick(mirror_frame &f) override {
    WorldVehicles *v = f.world ? f.world->vehicles() : nullptr;
    if (!v)
      return;
    if (v->revision() != rev || bound != f.poses)
      rebuild(f, *v);
    // Each vehicle's wheels, where its plant has them (vehicle_view's pose_vehicle_wheels).
    for (auto &[name, k] : kinds) {
      const mirror_node *n = f.mirror.node(k.node);
      if (!n)
        continue;
      std::vector<double> wheels;
      int per = -1;
      for (const std::uint64_t eid : k.ids) {
        const std::vector<entity_wheel> ws = v->wheels(eid);
        if (per < 0)
          per = static_cast<int>(ws.size());
        for (int j = 0; j < per; ++j) {
          if (j < static_cast<int>(ws.size())) {
            const entity_wheel &w = ws[j];
            wheels.insert(wheels.end(), {w.x, w.y, w.z, w.steer, w.spin, w.down ? 1.0 : 0.0});
          } else {
            wheels.insert(wheels.end(), {0.0, 0.0, 0.0, 0.0, 0.0, 0.0});
          }
        }
      }
      per = std::max(per, 0);
      if (n->instances.wheels_per != per || n->instances.wheels != wheels) {
        mirror_node *e = f.mirror.edit(k.node, mirror_dirty::wheels);
        e->instances.wheels_per = per;
        e->instances.wheels = std::move(wheels);
      }
    }
  }
};

mirror_id realize_entity_layer(mirror_context &ctx, const SceneNode &n, mirror_id parent,
                               std::shared_ptr<mirror_driver> &driver) {
  if (!ctx.world) {
    warn(ctx.warnings, "ari: entity_layer '" + n.id + "': the scene has no world to draw");
    return 0;
  }
  auto d = std::make_shared<entity_driver>();
  d->node_name = n.id;
  d->id = ctx.mirror.add(parent, n.id, mirror_kind::group, n.type);
  driver = d;
  return d->id;
}

// ---------------------------------------------------------------------------------------------
// generated_world
// ---------------------------------------------------------------------------------------------

// A generated world's meshes (its terrain, roads, buildings, props and foliage, its pines'
// needles as lines) and its theme's models, one instances node an asset, as the scene's world
// has it (SceneWorld::generated_world), again each time it is generated again.
struct generated_driver : mirror_driver {
  std::string node_name;
  mirror_id id = 0;
  mirror_material base;
  std::shared_ptr<const cvc::world::generated_world> seen;
  std::vector<mirror_id> parts;

  void mesh_part(SceneMirror &m, const std::string &suffix, const cvc::geometry &g,
                 const mirror_material &mt) {
    if (g.const_points().empty())
      return;
    const mirror_id p = m.add(id, node_name + suffix, mirror_kind::mesh, "generated_world");
    mirror_node *n = m.edit(p, 0);
    n->mesh.geometry = std::make_shared<const cvc::geometry>(g);
    n->material = mt;
    parts.push_back(p);
  }

  void tick(mirror_frame &f) override {
    if (!f.world)
      return;
    const std::shared_ptr<const cvc::world::generated_world> w =
        f.world->generated_world(node_name);
    if (!w || w == seen)
      return;
    seen = w;
    for (mirror_id p : parts)
      f.mirror.remove(p);
    parts.clear();
    SceneMirror &m = f.mirror;
    mirror_material own = base; // each vertex's own colour
    own.vertex_colors = true;
    own.shader.clear();
    if (w->terrain)
      mesh_part(m, "_terrain", *w->terrain, base);
    mesh_part(m, "_roads", w->roads, own);
    mesh_part(m, "_buildings", w->buildings, own);
    mesh_part(m, "_props", w->props, own);
    mesh_part(m, "_foliage", w->foliage, own);
    if (!w->needles.const_lines().empty()) {
      const mirror_id p = m.add(id, node_name + "_needles", mirror_kind::lines, "generated_world");
      mirror_node *n = m.edit(p, 0);
      for (const auto &q : w->needles.const_points())
        n->lines.points.insert(n->lines.points.end(), {q[0], q[1], q[2]});
      const auto &cols = w->needles.const_colors();
      for (std::size_t i = 0; i < w->needles.const_points().size(); ++i)
        if (i < cols.size())
          n->lines.colors.insert(n->lines.colors.end(),
                                 {static_cast<float>(cols[i][0]), static_cast<float>(cols[i][1]),
                                  static_cast<float>(cols[i][2])});
        else
          n->lines.colors.insert(n->lines.colors.end(), {0.2f, 0.35f, 0.2f});
      for (const auto &l : w->needles.const_lines())
        n->lines.segments.insert(n->lines.segments.end(), {static_cast<std::uint32_t>(l[0]),
                                                           static_cast<std::uint32_t>(l[1])});
      parts.push_back(p);
    }
    // The theme's models: each asset's glb (its own frame, model_assets.h's model_to_world), at
    // T(x, y, z) Rz(yaw) S(scale).
    std::map<int, mirror_id> by_asset;
    for (const auto &mi : w->models) {
      if (mi.asset < 0 || mi.asset >= static_cast<int>(w->model_assets.size()))
        continue;
      mirror_id &node = by_asset[mi.asset];
      if (!node) {
        const cvc::world::model_asset &a = w->model_assets[mi.asset];
        node = m.add(id, node_name + "_model_" + a.name, mirror_kind::instances, "generated_world");
        mirror_node *n = m.edit(node, 0);
        n->instances.look.name = a.name;
        n->instances.look.mesh.uri = a.path(0);
        n->material = own;
        parts.push_back(node);
      }
      mirror_node *n = m.edit(node, 0);
      const std::array<double, 16> p = mirror_yaw_pose(mi.x, mi.y, mi.z, mi.yaw, mi.scale);
      n->instances.poses.insert(n->instances.poses.end(), p.begin(), p.end());
      ++n->instances.count;
    }
  }
};

mirror_id realize_generated_world(mirror_context &ctx, const SceneNode &n, mirror_id parent,
                                  std::shared_ptr<mirror_driver> &driver) {
  if (!ctx.world) {
    warn(ctx.warnings, "ari: generated_world '" + n.id + "': the scene has no world to draw");
    return 0;
  }
  auto d = std::make_shared<generated_driver>();
  d->node_name = n.id;
  d->base = mirror_material_of(n);
  d->id = ctx.mirror.add(parent, n.id, mirror_kind::group, n.type);
  driver = d;
  return d->id;
}

} // namespace

void register_mirror_node_types(MirrorSceneAdapter &adapter) {
  adapter.register_node_type("nav_swarm", realize_nav_swarm);
  adapter.register_node_type("swarm_layer", realize_stray_layer);
  adapter.register_node_type("entity_layer", realize_entity_layer);
  adapter.register_node_type("generated_world", realize_generated_world);
}

} // namespace ariadne
} // namespace cvc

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
#include <cstdint>
#include <cstdio>
#include <cstdlib> // strtoull
#include <cvc/ariadne/arena_world.h>
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/scene_world.h>
#include <cvc/ariadne/world_people.h> // the world's people (OW3)
#include <cvc/ariadne/world_spawns.h> // open_ground_spawn_points
#include <cvc/ariadne/world_vehicles.h>
#include <cvc/core/process.h>  // find_mujoco_menagerie: beside the program
#include <cvc/core/sim_tick.h> // holon_config_at: a world's rate
#include <cvc/geometry/height_field.h>
#include <cvc/nav/world_grid.h>
#include <cvc/physics/g1_walker.h>
#include <cvc/physics/world.h>
#include <cvc/world/world_geometry.h>
#include <exception>
#include <filesystem>
#include <iterator>
#include <stdexcept>
#include <string>
#include <variant>

namespace cvc {
namespace ariadne {

namespace {
// Observer order within a frame: integrate the sim (step phase), THEN record the
// presentation alpha (frame phase) -- matching tick_scene's advance -> follow ->
// present, so a frame observer never reads a pose the step observer has not yet
// produced this frame.
constexpr int kOrderIntegrate = 10;
constexpr int kOrderPresent = 10;

// Peer playout (holon::display_pose). Until this many samples have arrived the timeline snaps to
// its target (the first one read can be a still peer's heartbeat-old pose, whose tick says nothing
// of the delay); after it, it eases, and snaps only when this far (ticks) out.
constexpr int kSettleSamples = 3;
constexpr double kRetimeSnapTicks = 60.0;
// It follows its target through a lag of this time constant (s): each arrival nudges the target a
// fraction of a tick, and taking that up within a frame would twitch the peer's speed.
constexpr double kRetimeLagS = 0.5;
// The best arrival lead decays at this fraction of real time, so a slower route is adopted.
constexpr double kLeadDecay = 0.02;
// Lateness rises fast and falls slowly (a burst of late samples widens the delay at once, and it
// narrows again over seconds); the interval follows at this rate.
constexpr double kLateRise = 0.25, kLateFall = 0.02, kIntervalRate = 0.1;
constexpr std::size_t kMaxPeerSamples = 64;
constexpr double kStillSpeed = 0.05; // m/s: a sample this slow is a peer standing still
// The joint blocks kept for a participant: 0.8 s of them at 30 Hz, past any playout delay.
constexpr std::size_t kMaxJointBlocks = 24;

using cvc::physics::quat;
using cvc::physics::vec3;

double length(const vec3 &v) { return std::sqrt(cvc::physics::dot(v, v)); }
bool all_finite(const vec3 &v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}
quat mul(const quat &a, const quat &b) {
  return quat{
      a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z, a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
      a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
}
quat conj(const quat &q) { return quat{q.w, -q.x, -q.y, -q.z}; }
// Normalized, on the w >= 0 side (the shorter way round from the identity).
quat unit(quat q) {
  if (q.w < 0.0)
    q = quat{-q.w, -q.x, -q.y, -q.z};
  const double n = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
  return n > 0.0 && std::isfinite(n) ? quat{q.w / n, q.x / n, q.y / n, q.z / n} : quat{};
}

// The walker's jump speed (m/s) under controller C: its jump_speed, 4 m/s (about 0.8 m) when it
// names none.
double jump_speed_of(const avatar_controller &c) { return c.param("jump_speed", 4.0); }

// The swimming C does (OW9c): walker@2's knobs, off for anything else.
avatar_swim swim_of(const avatar_controller &c) {
  return c.kernel == "walker" && c.version == 2 ? avatar_swim_of(c.params) : avatar_swim{};
}

// The robot's MuJoCo ground (humanoid@1): a height field it can take whole, holes-free and at
// most this many samples (a generated world's 1200 m at 5 m is 241 x 241); else null, a flat
// floor at each robot's feet.
constexpr std::size_t kMaxRobotTerrain = 2048u * 2048u;
std::shared_ptr<const cvc::height_field> robot_terrain(std::shared_ptr<const cvc::height_field> f) {
  if (!f || f->rows() < 2 || f->cols() < 2 ||
      static_cast<std::size_t>(f->rows()) * static_cast<std::size_t>(f->cols()) > kMaxRobotTerrain)
    return nullptr;
  for (float z : f->heights())
    if (!std::isfinite(z))
      return nullptr;
  return f;
}

// The terrain of SCENE's world on (a generated world's, else a terrain node's body), or without a
// scene the statics' (a geometry's height field, or a terrain body's): what the robots walk on.
// SURFACES gets the names of the world materials its cells' surface ids are, where they are known
// (avatar_humanoid::terrain_surfaces): a geometry's surface registry (add_world_geometry names its
// materials after it), a terrain body's materials, or a terrain body without cell surfaces' own
// material; empty otherwise.
std::shared_ptr<const cvc::height_field> terrain_of(SceneWorld *scene,
                                                    const std::vector<avatar_static> &statics,
                                                    std::vector<std::string> &surfaces) {
  namespace ph = cvc::physics;
  std::shared_ptr<const cvc::height_field> f;
  surfaces.clear();
  const auto names = [](const cvc::world::surface_registry &r) {
    std::vector<std::string> out;
    for (std::size_t s = 0; s < r.size(); ++s)
      out.push_back(r[static_cast<std::uint16_t>(s)].name);
    return out;
  };
  if (scene) {
    std::shared_ptr<const cvc::nav::world_grid> grid;
    scene->vehicle_ground(grid, f);
    if (f)
      surfaces = scene->terrain_surfaces();
    for (const SceneWorldBody &b : scene->bodies()) {
      if (f)
        break;
      if (b.ground && !b.moves && b.desc)
        if (const auto *t = std::get_if<ph::terrain>(&b.desc->shape)) {
          f = t->field;
          // Its cells' materials are the scene world's (the body's own without cell surfaces).
          const ph::world &w = scene->world();
          const std::size_t count = w.material_count();
          const auto name = [&w, count](std::size_t id) {
            return id < count ? w.get_material(static_cast<ph::material_id>(id)).name
                              : std::string();
          };
          if (f && f->cell_materials().empty())
            surfaces = {name(b.desc->material)};
          else if (t->materials.empty())
            for (std::size_t s = 0; s < count; ++s)
              surfaces.push_back(name(s));
          else
            for (const ph::material_id id : t->materials)
              surfaces.push_back(name(id));
        }
    }
    if (!robot_terrain(f))
      surfaces.clear();
    return robot_terrain(f);
  }
  for (const avatar_static &s : statics) {
    if (f)
      break;
    if (!s.ground)
      continue;
    if (s.type == avatar_static::kind::geometry && s.geometry) {
      for (const cvc::world::geometry_item &it : s.geometry->items())
        if ((f = it.height_field())) {
          surfaces = names(s.geometry->surfaces());
          break;
        }
    } else if (s.type == avatar_static::kind::body && s.body) {
      if (const auto *t = std::get_if<ph::terrain>(&s.body->shape)) {
        f = t->field;
        // Its own material, made in the avatars' world under its name (set_statics); a field with
        // cell surfaces names another world's materials, unknown here.
        if (f && f->cell_materials().empty() && s.material)
          surfaces = {s.material->name};
      }
    }
  }
  if (!robot_terrain(f))
    surfaces.clear();
  return robot_terrain(f);
}

// humanoid@1 as controller C (section 18.12): the robot's knobs, model and ground (TERRAIN); off
// for any other controller, for a client that predicts with the walker, and where the model cannot
// be found or run (WHY says which, for the last two).
avatar_humanoid humanoid_of(const avatar_controller &c, const holon_config &cfg, holon_role role,
                            std::shared_ptr<const cvc::height_field> terrain,
                            const std::vector<std::string> &surfaces, std::string &why) {
  if (!(c.kernel == "humanoid" && c.version == 1))
    return {};
  if (role == holon_role::client && !cfg.humanoid_prediction)
    return {};
  if (!cvc::physics::g1_walker::available()) {
    why = "this build has no MuJoCo";
    return {};
  }
  const std::string dir = find_mujoco_menagerie(cfg.mujoco_menagerie);
  if (dir.empty()) {
    why = "no MuJoCo Menagerie: the host's setting (arisrv --mujoco-menagerie), "
          "CVC_MUJOCO_MENAGERIE, or share/mujoco-menagerie beside the program";
    return {};
  }
  avatar_humanoid h = avatar_humanoid_of(c.params);
  h.model = dir + "/unitree_g1/scene.xml";
  h.terrain = std::move(terrain);
  if (h.terrain)
    h.terrain_surfaces = surfaces;
  return h;
}

// An avatar that is person A under R (avatar_world's kind): A's body, and its controller's jump,
// swimming and robot (humanoid_of; WHY as there).
avatar_kind kind_of(const avatar_archetype &a, const world_rules &r, const holon_config &cfg,
                    holon_role role, const std::shared_ptr<const cvc::height_field> &terrain,
                    const std::vector<std::string> &surfaces, std::string &why) {
  const avatar_controller &c = r.controller_of(a);
  avatar_kind k;
  k.body = a.body;
  k.jump_speed = jump_speed_of(c);
  k.walk_speed = controller_walk_speed(c);
  k.run_speed = controller_run_speed(c);
  k.swim = swim_of(c);
  k.humanoid = humanoid_of(c, cfg, role, terrain, surfaces, why);
  // A robot this holon does not run: its box stands in, and books none of the robot's energy.
  k.robot_stand_in = c.kernel == "humanoid" && c.version == 1 && !k.humanoid.on;
  k.energy = r.policy_of(c).energy; // its controller's budget, over the room's
  return k;
}
} // namespace

std::string find_mujoco_menagerie(const std::string &given) {
  if (!given.empty())
    return given;
  if (const char *e = std::getenv("CVC_MUJOCO_MENAGERIE"))
    if (*e)
      return e;
  const std::filesystem::path self = cvc::process::self_path();
  if (self.empty())
    return std::string();
  const std::filesystem::path dir = self.parent_path().parent_path() / "share" / "mujoco-menagerie";
  std::error_code ec;
  if (std::filesystem::is_regular_file(dir / "unitree_g1" / "scene.xml", ec))
    return dir.generic_string();
  return std::string();
}

void holon::apply_kinds(avatar_world &w, const world_rules &r, SceneWorld *scene) {
  std::string why;
  std::vector<std::string> surfaces;
  const std::shared_ptr<const cvc::height_field> terrain =
      terrain_of(scene, _statics_list, surfaces);
  // The room's person, every avatar's kind but those whose participants picked another.
  const avatar_kind room = kind_of(r.avatar(), r, _cfg, _role, terrain, surfaces, why);
  w.set_body(room.body);
  w.set_jump_speed(room.jump_speed);
  w.set_gait(room.walk_speed, room.run_speed);
  w.set_swim(room.swim);
  w.set_robot_stand_in(room.robot_stand_in);
  try {
    w.set_humanoid(room.humanoid);
  } catch (const std::exception &e) {
    why = e.what();
    w.set_humanoid(avatar_humanoid{});
    w.set_robot_stand_in(room.humanoid.on);
  }
  for (const auto &[pid, p] : _participants) {
    if (!w.has_avatar(pid))
      continue;
    const avatar_archetype &a = person_of(p, r);
    if (a.id == r.avatar().id) {
      w.clear_kind(pid);
      continue;
    }
    avatar_kind k = kind_of(a, r, _cfg, _role, terrain, surfaces, why);
    try {
      w.set_kind(pid, k);
    } catch (const std::exception &e) { // its robot cannot be made: the box
      why = e.what();
      k.robot_stand_in = k.humanoid.on;
      k.humanoid = avatar_humanoid{};
      w.set_kind(pid, k);
    }
  }
  if (!why.empty() && why != _humanoid_note)
    std::fprintf(stderr, "holon: humanoid@1's avatars walk as boxes (%s)\n", why.c_str());
  _humanoid_note = why;
}

holon_config holon_config_at(holon_config cfg, double hz) {
  if (!cvc::sim_rate_valid(hz))
    throw std::invalid_argument("holon_config_at: " + std::to_string(hz) +
                                " Hz is not a world's rate (a whole number from 10 to 240)");
  const double from = cfg.clock.fixed_dt;
  const double to = cvc::sim_quantum(hz);
  const auto span = [&](std::uint64_t &ticks) {
    ticks = std::max<std::uint64_t>(
        1, static_cast<std::uint64_t>(std::llround(static_cast<double>(ticks) * from / to)));
  };
  span(cfg.max_skew_ticks);
  span(cfg.stale_reading_ticks);
  span(cfg.lead_slack_behind_ticks);
  span(cfg.lead_slack_ahead_ticks);
  span(cfg.max_peer_span_ticks);
  span(cfg.peer_max_delay_ticks);
  span(cfg.peer_interval_ticks);
  span(cfg.peer_max_extrapolate_ticks);
  span(cfg.max_intent_lead_ticks);
  cfg.clock.max_steps_per_advance =
      std::max(1, static_cast<int>(std::lround(cfg.clock.max_steps_per_advance * from / to)));
  cfg.clock.fixed_dt = to;
  return cfg;
}

holon::holon(holon_role role, holon_config cfg)
    : _role(role), _cfg(cfg), _clock(cfg.clock), _driver(_clock) {
  _rules.emplace(0, _cfg.rules);
  _applied = _cfg.rules;
  if (_cfg.physics) {
    try {
      _world = std::make_unique<avatar_world>(_clock.fixed_dt(), _cfg.rules.avatar().body,
                                              _cfg.rules.policy_of(_cfg.rules.avatar()).energy);
      // The room's shared reserve: the server runs it, a client follows the server's.
      _world->set_shared_follower(role == holon_role::client);
      _world->set_shared_policy(_cfg.rules.shared_reserve);
      _world->set_gravity(_cfg.rules.physics.gravity);
      apply_kinds(*_world, _cfg.rules, nullptr);
      const world_physics &wp = _cfg.rules.physics; // the room's wind (O14)
      _world->set_wind(
          {wp.wind_speed, wp.wind_dir * 3.14159265358979323846 / 180.0, wp.wind_gustiness},
          wp.wind_base);
    } catch (const std::exception &e) {
      std::fprintf(stderr,
                   "holon: no avatar physics in this build (%s); avatars move kinematically and "
                   "do not collide\n",
                   e.what());
    }
  }
  _driver.add_step_observer(kOrderIntegrate,
                            [this](const cvc::clock_driver::clock_frame &f) { on_step(f); });
  _driver.add_frame_observer(kOrderPresent,
                             [this](const cvc::clock_driver::clock_frame &f) { on_present(f); });
}

void holon::add_participant(const std::string &pid, bool local,
                            const cvc::physics::body_state &start, bool pose_known) {
  participant p;
  p.local = local;
  // One of the world's people (its pid says so): the relay's world runs it, and a client shows it
  // as a peer it never predicts; either way it is no participant (participants()).
  if (std::uint64_t id = 0; world_person_id(pid, id))
    p.person = id;
  p.pose_known = pose_known || _role == holon_role::server;
  p.sim.set_state(start);
  p.predicted = predicted_avatar(start);
  p.newest = start;
  p.spawn = start;
  p.obstacle_key = _next_obstacle_key++;
  _participants[pid] = p;
  // In the world: the server simulates everyone, a client its own avatar; a client's peers are
  // kinematic, held where they are shown -- once there is somewhere to show them (a peer whose
  // pose is not known yet gets its body with its first sample, apply_authoritative).
  if (!_world || _arena) // an arena's participants have no body
    return;
  const bool dynamic = _role == holon_role::server || local;
  if (dynamic || p.pose_known)
    add_body(pid, start, dynamic);
  else
    _world->remove_avatar(pid); // re-registered pose-less: no body left at its old pose
}

void holon::set_avatar_spawns(const spawn_rules &spawns) { _avatar_spawns = spawns; }

bool holon::ground_at(double x, double y, double z_from, double &z) const {
  if (!_world)
    return false;
  const cvc::physics::world &w = _world->world();
  constexpr double kBottom = -1.0e5;
  double top = z_from;
  // Past whatever moves (an avatar, a vehicle, a boat), to the first static surface: no mass (a
  // static or kinematic body) and not moving (a static body is never active; a kinematic one
  // standing still is taken for ground too).
  for (int i = 0; i < 64 && top > kBottom; ++i) {
    const std::optional<cvc::physics::ray_hit> hit = w.raycast({x, y, top}, {x, y, kBottom});
    if (!hit)
      return false;
    if (w.get_body(hit->body).mass == 0.0 && !w.state(hit->body).active) {
      z = hit->point.z;
      return true;
    }
    top = std::min(top, hit->point.z) - 0.05;
  }
  return false;
}

std::vector<const spawn_point *> holon::avatar_points() {
  // The points that serve avatars, in the world on; else the ones its ground offers.
  const world_rules &r = rules();
  const std::string on = _scene ? _scene->world_on() : std::string();
  std::vector<const spawn_point *> pts;
  for (const spawn_point &sp : _avatar_spawns.points) {
    bool avatar = sp.archetype.empty() || sp.archetype == "avatar";
    for (const avatar_archetype &a : r.archetypes)
      avatar = avatar || sp.archetype == a.id;
    if (avatar && (sp.world.empty() || sp.world == on))
      pts.push_back(&sp);
  }
  if (pts.empty()) {
    read_ground_spawns();
    for (const spawn_point &sp : _ground_spawns)
      pts.push_back(&sp);
  }
  return pts;
}

void holon::read_ground_spawns() {
  if (!_scene || !_world) {
    _ground_spawns.clear();
    return;
  }
  const std::uint64_t rev = _scene->ground_rev();
  const std::string &on = _scene->world_on();
  if (rev == _ground_spawns_rev && on == _ground_spawns_world)
    return;
  _ground_spawns_rev = rev;
  _ground_spawns_world = on;
  _ground_spawns.clear();
  // The ground: the static bodies SceneWorld counts as ground (a terrain, a flat ground's own
  // body; not a city's buildings, trees or walls).
  std::vector<cvc::physics::body_id> ground;
  std::vector<std::string> ground_nodes;
  for (const SceneWorldBody &b : _scene->bodies())
    if (b.ground && !b.moves) {
      ground.push_back(b.id);
      if (std::find(ground_nodes.begin(), ground_nodes.end(), b.node) == ground_nodes.end())
        ground_nodes.push_back(b.node);
    }
  // Its grid: the world on's, as its vehicles have it; in a scene with no worlds bound, the first
  // ground node's own.
  std::shared_ptr<const cvc::nav::world_grid> grid;
  std::shared_ptr<const cvc::height_field> terrain;
  _scene->vehicle_ground(grid, terrain);
  constexpr double kCell = 2.0; // m, the world block's default
  for (std::size_t i = 0; !grid && i < ground_nodes.size(); ++i)
    grid = _scene->grid(ground_nodes[i], kCell);
  if (!grid || ground.empty())
    return; // nothing to read yet: the ring, until the ground comes (and ground_rev moves)
  // The middle: the origin, or the grid's centre when the origin is off it.
  const bool origin_on =
      grid->min_x <= 0.0 && 0.0 <= grid->max_x && grid->min_y <= 0.0 && 0.0 <= grid->max_y;
  const double cx = origin_on ? 0.0 : grid->center_x(), cy = origin_on ? 0.0 : grid->center_y();
  constexpr int kPoints = 8;         // spots, so a few joiners at once don't share one
  constexpr double kSpacing = 4.0;   // m between them
  constexpr double kClearance = 2.0; // m from a wall or anything else blocked
  constexpr double kMaxSlope = 0.6;  // rise over run, about 31 degrees
  constexpr double kReach = 100.0;   // m round the middle first, then wider
  // A ray down from high above must land on the ground: past whatever moves, the first static
  // body is a ground body, not a roof, a tree or anything else the grid doesn't block.
  const cvc::physics::world &w = _world->world();
  const auto lands = [&w, &ground](double x, double y, double) {
    constexpr double kBottom = -1.0e5;
    double top = 1.0e4;
    for (int i = 0; i < 64 && top > kBottom; ++i) {
      const std::optional<cvc::physics::ray_hit> hit = w.raycast({x, y, top}, {x, y, kBottom});
      if (!hit)
        return false;
      if (w.get_body(hit->body).mass == 0.0 && !w.state(hit->body).active)
        return std::find(ground.begin(), ground.end(), hit->body) != ground.end();
      top = std::min(top, hit->point.z) - 0.05;
    }
    return false;
  };
  _ground_spawns = open_ground_spawn_points(*grid, cx, cy, kPoints, kSpacing, kClearance,
                                            _avatar_spawns.ford_depth, kMaxSlope, kReach, lands);
}

cvc::physics::body_state holon::grounded(cvc::physics::body_state s) const {
  double ground = 0.0;
  if (ground_at(s.position.x, s.position.y, 1.0e4, ground))
    s.position.z = ground + 0.05;
  s.linear_velocity = s.angular_velocity = cvc::physics::vec3{0.0, 0.0, 0.0};
  return s;
}

cvc::physics::body_state holon::spawn_for(const std::string &pid) {
  const std::vector<const spawn_point *> pts = avatar_points();
  const auto draw = [this](std::size_t n) {
    _spawn_draw = _spawn_draw * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<std::size_t>((_spawn_draw >> 33) % n);
  };
  double x = 0.0, y = 0.0, heading = 0.0;
  if (!pts.empty()) {
    // The ground's own points go first free, nearest the middle first: whatever the document's
    // policy says of its own points, joiners don't stack on one spot.
    const bool from_ground = !_ground_spawns.empty() && pts.front() == _ground_spawns.data();
    const std::string &policy = from_ground ? std::string("nearest_free") : _avatar_spawns.policy;
    std::size_t k = 0;
    if (policy == "fixed") {
      k = 0;
    } else if (policy == "round_robin") {
      k = _spawn_cursor++ % pts.size();
    } else if (policy == "nearest_free") {
      k = pts.size();
      for (std::size_t i = 0; i < pts.size() && k == pts.size(); ++i) {
        bool free = true;
        for (const auto &kv : _participants) {
          if (kv.first == pid || !_world || !_world->has_avatar(kv.first))
            continue;
          const cvc::physics::vec3 at = _world->state(kv.first).position;
          if (std::hypot(at.x - pts[i]->x, at.y - pts[i]->y) < 1.5)
            free = false;
        }
        if (free)
          k = i;
      }
      if (k == pts.size())
        k = draw(pts.size());
    } else {
      k = draw(pts.size());
    }
    x = pts[k]->x;
    y = pts[k]->y;
    heading = pts[k]->heading;
  } else {
    // The ring: each joiner at the next golden-angle step, so they never stack.
    constexpr double kSpawnRadius = 4.0;
    constexpr double kGoldenAngle = 2.39996322972865332; // radians
    const double a = kGoldenAngle * static_cast<double>(_spawned++);
    x = kSpawnRadius * std::cos(a);
    y = kSpawnRadius * std::sin(a);
  }
  return placed(x, y, heading);
}

cvc::physics::body_state holon::placed(double x, double y, double heading) const {
  cvc::physics::body_state s;
  s.position = {x, y, 0.0};
  const double half = 0.5 * heading * 3.14159265358979323846 / 180.0; // about +z
  s.rotation = {std::cos(half), 0.0, 0.0, std::sin(half)};
  return grounded(s);
}

void holon::respawn_if_lost(const std::string &pid, participant &p) {
  const cvc::physics::body_state now = _world->state(pid);
  double ground = 0.0;
  if (ground_at(now.position.x, now.position.y, now.position.z + 0.5, ground)) {
    if (now.position.z - ground < 2.0) { // standing, or near enough
      p.last_ground_z = ground;
      p.stood = true;
    }
    return;
  }
  // No ground beneath: back once below respawn_below_z, or respawn_depth under where it stood.
  const double floor = p.stood
                           ? std::max(p.last_ground_z - _cfg.respawn_depth, _cfg.respawn_below_z)
                           : _cfg.respawn_below_z;
  if (now.position.z < floor) {
    // A spawn point when the world has avatar spawns, else where it joined; on the ground there.
    // One of the world's people goes back to its start.
    const cvc::physics::body_state back =
        p.person != 0 || avatar_points().empty() ? grounded(p.spawn) : spawn_for(pid);
    _world->place(pid, back);
    p.last_ground_z = back.position.z;
    p.stood = false;
  }
}

void holon::respawn_all_on_new_ground() {
  const std::uint64_t now = _scene->ground_rev();
  if (now == _scene_ground)
    return;
  _scene_ground = now;
  apply_kinds(*_world, _applied, _scene); // the robots on the new ground's terrain
  for (auto &kv : _participants) {
    participant &p = kv.second;
    if (p.person != 0)
      continue; // the world's people go back to their starts on it (sync_people)
    if (p.drives != 0 && p.drives != p.body)
      get_out(kv.first, p); // drives end; the vehicle is placed again by the world's vehicles
    if (!_world->has_avatar(kv.first))
      continue; // in its own body (a vehicle archetype), which the world's vehicles place
    const cvc::physics::body_state back = spawn_for(kv.first);
    _world->place(kv.first, back);
    p.last_feet = back;
    p.last_ground_z = back.position.z;
    p.stood = false;
  }
}

void holon::remove_participant(const std::string &pid) {
  const auto it = _participants.find(pid);
  if (it != _participants.end() && _role == holon_role::client && it->second.have_seen) {
    _left[pid] = it->second.last_seen;
    if (_left.size() > kMaxLeft)
      _left.erase(_left.begin() == _left.find(pid) ? std::next(_left.begin()) : _left.begin());
  }
  if (it != _participants.end() && it->second.drives != 0)
    get_out(pid, it->second); // the vehicle goes back to its controller
  if (it != _participants.end() && it->second.body != 0)
    if (WorldVehicles *v = _scene ? _scene->vehicles() : nullptr)
      v->despawn(it->second.body); // its body goes with it
  _participants.erase(pid);
  if (_world)
    _world->remove_avatar(pid);
}

namespace {
// A driver's pose and the entities' (entity_ride), in SCENE's world when there is one.
cvc::physics::body_state ride_of(const entity_info &e, const SceneWorld *scene) {
  return entity_ride(e, scene ? &scene->world() : nullptr);
}

// The heading of a rotation (about z, from x), whatever its pitch and roll.
double heading_of(const cvc::physics::quat &q) {
  return std::atan2(2.0 * (q.w * q.z + q.x * q.y), 1.0 - 2.0 * (q.y * q.y + q.z * q.z));
}
bool find_entity(const WorldVehicles &v, std::uint64_t id, entity_info &out) {
  for (const entity_info &e : v.entities())
    if (e.id == id) {
      out = e;
      return true;
    }
  return false;
}
} // namespace

bool holon::set_driver(const std::string &pid, std::uint64_t id, std::string *why) {
  const auto fail = [&](const std::string &m) {
    if (why)
      *why = m;
    return false;
  };
  if (_role != holon_role::server)
    return fail("a client asks the server to drive; the server sets the driver");
  const auto it = _participants.find(pid);
  if (it == _participants.end())
    return fail("no participant '" + pid + "'");
  participant &p = it->second;
  WorldVehicles *v = _scene ? _scene->vehicles() : nullptr;
  if (id == 0) {
    if (p.drives != 0)
      get_out(pid, p);
    return true;
  }
  if (!v)
    return fail("no world with vehicles attached (attach_world)");
  entity_info e;
  if (!find_entity(*v, id, e) || !e.placed)
    return fail("no entity " + std::to_string(id) + " in the world");
  if (!e.spec.driver.empty() && e.spec.driver != pid)
    return fail("entity " + std::to_string(id) + " is driven by '" + e.spec.driver + "'");
  if (p.drives == id)
    return true;
  if (p.drives != 0)
    get_out(pid, p);
  // Into the vehicle: the person leaves the world, its feet and reserve kept.
  if (_world->has_avatar(pid)) {
    p.parked_feet = _world->state(pid);
    p.parked_reserve = _world->energy(pid).reserve;
    _world->remove_avatar(pid);
  }
  v->set_driver(id, pid);
  p.drives = id;
  p.ride = ride_of(e, _scene);
  p.ride_steer = e.steer;
  // The envelope its drive axes are shares of (avatar_intent).
  p.envelope = drive_envelope{};
  for (const vehicle_archetype &a : v->archetypes())
    if (a.id == e.spec.archetype) {
      try {
        const cvc::physics::vehicle_desc d = vehicle_desc_of(a, e.spec.mass, e.spec.max_speed);
        p.envelope.max_steer = d.max_steer;
        p.envelope.max_accel = d.max_accel;
        p.envelope.max_decel = d.max_decel;
      } catch (const std::exception &) {
      }
      p.envelope.floats = vehicle_plant_floats(e.plant.empty() ? a.plant : e.plant);
      break;
    }
  return true;
}

holon::drive_cmd holon::drive_command(const avatar_intent &in, const drive_envelope &env,
                                      double speed, double dt) {
  const auto axis = [](double x) { return std::isfinite(x) ? x : 0.0; };
  const double steer = std::clamp(axis(in.steer), -1.0, 1.0);
  const double throttle = std::clamp(axis(in.throttle), -1.0, 1.0);
  const double brake = env.floats ? 0.0 : std::clamp(axis(in.brake), 0.0, 1.0);
  drive_cmd out;
  out.steer = steer * env.max_steer;
  if (brake > 0.0) {
    // Toward a stop and no further: what stops it within the tick, at most the brake's share.
    const double cap = brake * env.max_decel;
    out.accel = std::clamp(-speed / std::max(dt, 1e-6), -cap, cap);
  } else if (throttle >= 0.0) {
    out.accel = throttle * env.max_accel;
  } else if (env.floats) {
    out.accel = throttle * env.max_decel; // the propeller astern (a boat's max_decel)
  } else {
    // Reverse: braking while it still rolls forward, then backing up from rest (the plant backs
    // up on a negative command from rest).
    out.accel = throttle * (speed > kRollingForward ? env.max_decel : env.max_accel);
  }
  return out;
}

bool holon::get_in(const std::string &pid, std::uint64_t id, std::string *why) {
  const auto fail = [&](const std::string &m) {
    if (why)
      *why = m;
    return false;
  };
  if (_role == holon_role::server && _participants.count(pid)) {
    const participant &p = _participants.at(pid);
    if (p.body != 0 && id != p.body) // its body is a vehicle: it is in it for good
      return fail(id == 0 ? "you are your vehicle: pick a person to get out"
                          : "you are a vehicle: pick a person to get in another");
    if (p.body != 0)
      return true;
  }
  if (id == 0 || _role != holon_role::server || !_participants.count(pid))
    return set_driver(pid, id, why);
  WorldVehicles *v = _scene ? _scene->vehicles() : nullptr;
  entity_info e;
  if (!v || !find_entity(*v, id, e) || !e.placed)
    return set_driver(pid, id, why); // its own refusal
  const vehicle_archetype *a = nullptr;
  for (const vehicle_archetype &x : v->archetypes())
    if (x.id == e.spec.archetype)
      a = &x;
  if (!a || !a->drivable)
    return fail("entity " + std::to_string(id) + " (" + e.spec.archetype + ") is not drivable");
  if (_participants.at(pid).drives != id) {
    // Its feet to the chassis box, in the vehicle's frame, in plan.
    double hx = 2.0, hy = 1.0;
    try {
      const cvc::physics::vehicle_desc d = vehicle_desc_of(*a, e.spec.mass, e.spec.max_speed);
      hx = d.half_extents.x;
      hy = d.half_extents.y;
    } catch (const std::exception &) {
    }
    const cvc::physics::body_state feet = state(pid);
    const double dx = feet.position.x - e.x, dy = feet.position.y - e.y;
    const double c = std::cos(e.yaw), s = std::sin(e.yaw);
    const double lx = c * dx + s * dy, ly = -s * dx + c * dy;
    const double gap =
        std::hypot(std::max(0.0, std::fabs(lx) - hx), std::max(0.0, std::fabs(ly) - hy));
    if (gap > a->reach) {
      char m[96];
      std::snprintf(m, sizeof m, "%.1f m away (reach %.1f m)", gap, a->reach);
      return fail(m);
    }
  }
  return set_driver(pid, id, why);
}

std::uint64_t holon::drives(const std::string &pid) const {
  const auto it = _participants.find(pid);
  return it == _participants.end() ? 0 : it->second.drives;
}

bool holon::set_archetype(const std::string &pid, const std::string &archetype, std::string *why) {
  const auto fail = [&](const std::string &m) {
    if (why)
      *why = m;
    return false;
  };
  if (_role != holon_role::server)
    return fail("a client asks the server for an archetype; the server sets it");
  const auto it = _participants.find(pid);
  if (it == _participants.end())
    return fail("no participant '" + pid + "'");
  participant &p = it->second;
  const world_rules &r = rules();
  const avatar_archetype *want = archetype.empty()
                                     ? (r.archetypes.empty() ? nullptr : &r.archetypes.front())
                                     : r.find_avatar(archetype);
  if (!want && !archetype.empty())
    return fail("no avatar archetype '" + archetype + "'");
  const std::string id = want ? want->id : std::string();
  const std::string have =
      p.archetype.empty() && !r.archetypes.empty() ? r.archetypes.front().id : p.archetype;
  if (id == have && (want == nullptr || want->vehicle.empty() || p.body != 0))
    return true;
  WorldVehicles *v = _scene ? _scene->vehicles() : nullptr;
  if (want && !want->vehicle.empty() && !v)
    return fail("archetype '" + id + "' is a vehicle, and there is no world to spawn it in");
  // Out of the vehicle it is now, if it is one: it stands beside it, and the vehicle goes.
  if (p.body != 0) {
    const std::uint64_t old = p.body;
    p.body = 0;
    if (p.drives != 0)
      get_out(pid, p);
    if (v)
      v->despawn(old);
  }
  if (want && !want->vehicle.empty()) {
    // Where its person stands, facing its way: out of the world first, so the two never overlap.
    cvc::physics::body_state feet = state(pid);
    if (p.drives != 0) { // in someone else's vehicle: out of that one first
      get_out(pid, p);
      feet = state(pid);
    }
    if (_world->has_avatar(pid)) {
      p.parked_feet = _world->state(pid);
      p.parked_reserve = _world->energy(pid).reserve;
      _world->remove_avatar(pid);
    }
    const cvc::physics::quat &q = feet.rotation;
    entity_spec spec;
    spec.archetype = want->vehicle;
    spec.name = pid;
    spec.metadata["avatar"] = pid;
    for (const vehicle_archetype &a : v->archetypes())
      if (a.id == want->vehicle &&
          std::find(a.controllers.begin(), a.controllers.end(), "external") != a.controllers.end())
        spec.controller = "external"; // its driver's intent alone; the archetype's first else
    spec.placed = true;
    spec.x = feet.position.x;
    spec.y = feet.position.y;
    spec.yaw = std::atan2(2.0 * (q.w * q.z + q.x * q.y), 1.0 - 2.0 * (q.y * q.y + q.z * q.z));
    std::string refused;
    const std::uint64_t body = v->spawn(spec, &refused);
    if (body == 0) { // back on its feet, as it was
      add_body(pid, p.parked_feet, /*dynamic=*/true);
      _world->set_reserve(pid, p.parked_reserve);
      return fail("the world will not spawn vehicle '" + want->vehicle + "': " + refused);
    }
    p.body = body;
    set_driver(pid, body); // not placed yet (no grid): scene_step seats it once it is
  }
  p.archetype = id;
  if (_world) // a person's body and controller: its own, or the room's again
    apply_kinds(*_world, _applied, _scene);
  return true;
}

bool holon::take_archetype(const std::string &pid, const std::string &archetype) {
  if (_role != holon_role::client)
    return false;
  const auto it = _participants.find(pid);
  if (it == _participants.end())
    return false;
  if (it->second.archetype == archetype)
    return true;
  it->second.archetype = archetype;
  if (_world)
    apply_kinds(*_world, _applied, _scene);
  return true;
}

const avatar_archetype &holon::person_of(const participant &p, const world_rules &r) {
  if (!p.archetype.empty())
    if (const avatar_archetype *a = r.find_avatar(p.archetype); a && a->vehicle.empty())
      return *a;
  return r.avatar();
}

const avatar_body &holon::avatar_body_of(const std::string &pid) const {
  const auto it = _participants.find(pid);
  return it == _participants.end() ? body() : person_of(it->second, rules()).body;
}

avatar_policy holon::policy_of(const std::string &pid) const {
  const auto it = _participants.find(pid);
  const world_rules &r = rules();
  return it == _participants.end() ? r.policy_of(r.avatar()) : policy_of(it->second, r);
}

const avatar_controller &holon::controller_of(const std::string &pid) const {
  const auto it = _participants.find(pid);
  const world_rules &r = rules();
  return it == _participants.end() ? r.controller() : r.controller_of(person_of(it->second, r));
}

bool holon::dives(const participant &p, const world_rules &r) const {
  return _world && swim_of(r.controller_of(person_of(p, r))).on;
}

void holon::add_body(const std::string &pid, const cvc::physics::body_state &feet, bool dynamic) {
  _world->add_avatar(pid, feet, dynamic);
  const auto it = _participants.find(pid);
  if (it != _participants.end() && person_of(it->second, _applied).id != _applied.avatar().id)
    apply_kinds(*_world, _applied, _scene);
}

std::string holon::archetype_of(const std::string &pid) const {
  const auto it = _participants.find(pid);
  return it == _participants.end() ? std::string() : it->second.archetype;
}

std::uint64_t holon::embodies(const std::string &pid) const {
  const auto it = _participants.find(pid);
  return it == _participants.end() ? 0 : it->second.body;
}

void holon::get_out(const std::string &pid, participant &p) {
  const std::uint64_t id = p.drives;
  p.drives = 0;
  WorldVehicles *v = _scene ? _scene->vehicles() : nullptr;
  cvc::physics::body_state feet = p.parked_feet;
  entity_info e;
  if (v && find_entity(*v, id, e)) {
    v->set_driver(id, std::string());
    v->clear_intent(id); // back to its controller
    // A clear point beside it: off its left side, past half its width, on the ground under it.
    double half_w = 1.0;
    for (const vehicle_archetype &a : v->archetypes())
      if (a.id == e.spec.archetype) {
        try {
          half_w = vehicle_desc_of(a, e.spec.mass, e.spec.max_speed).half_extents.y;
        } catch (const std::exception &) {
        }
        break;
      }
    const double out = half_w + 0.5 * person_of(p, _applied).body.width + 0.5;
    feet = cvc::physics::body_state{};
    feet.position = {e.x - std::sin(e.yaw) * out, e.y + std::cos(e.yaw) * out, e.ground_z};
    feet.rotation = {std::cos(0.5 * e.yaw), 0.0, 0.0, std::sin(0.5 * e.yaw)};
  }
  if (_world && !_world->has_avatar(pid)) {
    add_body(pid, feet, /*dynamic=*/true);
    _world->set_reserve(pid, p.parked_reserve);
  }
  p.last_feet = feet;
}

void holon::update_rides() {
  WorldVehicles *v = _scene ? _scene->vehicles() : nullptr;
  if (!v)
    return;
  bool any = false;
  for (const auto &kv : _participants)
    any = any || kv.second.drives != 0;
  if (!any)
    return;
  const std::vector<entity_info> all = v->entities();
  for (auto &kv : _participants) {
    participant &p = kv.second;
    if (p.drives == 0)
      continue;
    for (const entity_info &e : all)
      if (e.id == p.drives) {
        p.ride = ride_of(e, _scene);
        p.ride_steer = e.steer;
        break;
      }
  }
}

std::vector<holon::entity> holon::entities() const {
  std::vector<entity> out;
  std::map<std::uint64_t, person_info> people;
  if (const WorldPeople *wp = _scene ? _scene->people() : nullptr)
    for (person_info &pi : wp->people())
      people[pi.id] = std::move(pi);
  const std::string walker = rules().controller().id;
  for (const auto &kv : _participants) {
    entity e;
    if (kv.second.person != 0) {
      const auto it = people.find(kv.second.person);
      e.id = "n" + std::to_string(kv.second.person);
      e.kind = it == people.end() || it->second.archetype.empty() ? std::string("person")
                                                                  : it->second.archetype;
      e.controller = walker;
      e.driver = it == people.end() ? std::string("none") : it->second.driver;
      e.owner = "server";
      e.policy = it == people.end() ? std::string() : it->second.policy;
      e.in_world = !_world || _world->has_avatar(kv.first);
      e.state = state(kv.first);
      out.push_back(std::move(e));
      continue;
    }
    e.id = "p:" + kv.first;
    e.kind = "person";
    e.controller = "walker@1";
    e.driver = "participant:" + kv.first;
    e.owner = kv.first;
    e.in_world = !_arena && (!_world || _world->has_avatar(kv.first));
    e.state = kv.second.drives != 0 ? kv.second.parked_feet : state(kv.first);
    out.push_back(std::move(e));
  }
  if (const WorldVehicles *v = _scene ? _scene->vehicles() : nullptr)
    for (const entity_info &info : v->entities()) {
      entity e;
      e.id = "e" + std::to_string(info.id);
      e.kind = info.spec.archetype;
      e.controller = info.plant;
      e.driver =
          info.spec.driver.empty() ? info.spec.controller : "participant:" + info.spec.driver;
      e.owner = info.spec.driver.empty() ? "server" : info.spec.driver;
      e.policy = info.spec.policy;
      e.in_world = info.placed;
      e.state = ride_of(info, _scene);
      out.push_back(std::move(e));
    }
  return out;
}

void holon::set_statics(const std::vector<avatar_static> &statics, const section_stamp &stamp,
                        const std::vector<cvc::physics::field> &water) {
  _statics = stamp;
  _statics_list = statics;
  _water = water;
  _water_after.clear();  // the water as it is now, from the start
  _water_trimmed = false;
  ++_water_gen;          // the avatars' water again at their next step (avatar_water_for)
  if (_world && !_scene) { // with a world attached, its bodies are the statics
    _world->set_statics(statics);
    apply_kinds(*_world, _applied, nullptr); // the robots on the statics' terrain
  }
  // A jolt vehicle's or a boat's model runs on the statics (OW5i, OW5j), and a dynamic plant's
  // meets them (OW5p): its world again, the vehicle where it is (a dynamic plant's with its drive
  // as it was).
  for (auto &[pid, p] : _participants) {
    if (!p.vdyn)
      continue;
    try {
      const jolt_vehicle_world jw = jolt_world();
      auto model = std::make_shared<dynamic_vehicle_model>(p.vdyn->drive(), _clock.fixed_dt(),
                                                           _vground, &jw);
      p.dnow = model->at(dynamic_vehicle_state(p.dnow), _clock.tick(),
                         p.vdyn->jolt() ? nullptr : &p.dnow);
      p.dprev = p.dnow;
      p.vlog.clear();
      p.vdyn = std::move(model);
    } catch (const std::exception &) {
    }
  }
}

void holon::set_water(const std::vector<cvc::physics::field> &water, std::uint64_t from_tick,
                      std::uint64_t revision) {
  _water_rev = revision;
  while (!_water_after.empty() && _water_after.back().from_tick >= from_tick)
    _water_after.pop_back();
  _water_after.push_back({from_tick, water});
  if (_water_after.size() > dynamic_vehicle_model::kWaterKept) {
    _water_after.erase(_water_after.begin());
    _water_trimmed = true;
  }
  ++_water_gen;
  for (auto &[pid, p] : _participants)
    if (p.vdyn && p.vdyn->is_boat())
      p.vdyn->set_water(water, from_tick);
}

void holon::avatar_water_for(std::uint64_t tick) {
  // As a boat's model takes it (dynamic_vehicle_model::water_for): the newest water in by the step
  // ending on TICK, its from_tick behind it (the relay's world puts a keyframe's field in at the
  // first step that ends past it); before them all, the oldest kept.
  if (!_world || _scene)
    return;
  std::size_t i = _water_trimmed && !_water_after.empty() ? 1 : 0;
  for (std::size_t j = 0; j < _water_after.size(); ++j)
    if (_water_after[j].from_tick == 0 || tick > _water_after[j].from_tick)
      i = j + 1;
  if (_avatar_water_gen == _water_gen && _avatar_water_index == i)
    return;
  _world->set_water(i == 0 ? _water : _water_after[i - 1].water);
  _avatar_water_gen = _water_gen;
  _avatar_water_index = i;
}

jolt_vehicle_world holon::jolt_world() const {
  jolt_vehicle_world jw;
  jw.statics = _statics_list;
  jw.water = _water;
  jw.water_after = _water_after;
  jw.gravity = _applied.physics.gravity;
  // Room for the entities held (OW5o): a box for each, and two more of each size and mass, so one
  // coming into view seldom needs the model made again.
  std::vector<std::pair<vehicle_obstacle, int>> sizes;
  for (const vehicle_obstacle &o : held_obstacles()) {
    auto it = std::find_if(sizes.begin(), sizes.end(), [&](const auto &s) {
      const cvc::physics::vec3 &a = s.first.half_extents, &b = o.half_extents;
      return std::fabs(a.x - b.x) < 1e-6 && std::fabs(a.y - b.y) < 1e-6 &&
             std::fabs(a.z - b.z) < 1e-6 && std::fabs(s.first.mass - o.mass) < 1e-6;
    });
    if (it == sizes.end())
      sizes.emplace_back(o, 1);
    else
      ++it->second;
  }
  for (const auto &[o, n] : sizes)
    for (int i = 0; i < n + 2; ++i)
      jw.obstacle_room.push_back(o);
  return jw;
}

std::vector<vehicle_obstacle> holon::held_obstacles() const {
  std::vector<vehicle_obstacle> out;
  for (const auto &kv : _held) {
    const held &e = kv.second;
    vehicle_obstacle o;
    o.key = kv.first;
    o.half_extents = e.half_extents;
    o.mass = e.mass;
    o.at = e.at;
    // On from where it was shown, along its velocity, as the walker's world holds it.
    o.at.position =
        e.at.position + e.at.linear_velocity * (static_cast<double>(e.steps) * _clock.fixed_dt());
    out.push_back(o);
  }
  // The peers' avatars (OW5p), as the walker's world holds them (world_step_client): where each is
  // shown, its box upright over its feet, moving at its newest sample's velocity. On the relay an
  // avatar is a frictionless box of the avatar body's mass that a car shoves; so is this one.
  if (_role != holon_role::client || !_world)
    return out;
  for (const auto &[pid, p] : _participants) {
    if (p.local || p.aboard || !_world->has_avatar(pid))
      continue;
    const avatar_body &body = person_of(p, _applied).body;
    const cvc::physics::pose feet = display_pose(pid);
    vehicle_obstacle o;
    o.key = p.obstacle_key;
    o.half_extents = cvc::physics::vec3{0.5 * body.width, 0.5 * body.width, 0.5 * body.height};
    o.mass = body.mass;
    o.walk_force = policy_of(p, _applied).energy.force_max;
    o.at.position = feet.position + cvc::physics::vec3{0.0, 0.0, 0.5 * body.height};
    o.at.rotation = feet.rotation;
    if (all_finite(p.newest.linear_velocity))
      o.at.linear_velocity = p.newest.linear_velocity;
    out.push_back(o);
  }
  return out;
}

void holon::set_aboard(const std::string &pid, bool aboard) {
  auto it = _participants.find(pid);
  if (it != _participants.end())
    it->second.aboard = aboard;
}

bool holon::attach_world(SceneWorld *world, std::string *why) {
  const auto fail = [&](const std::string &m) {
    if (why)
      *why = m;
    return false;
  };
  if (world == _scene)
    return true;
  if (world && _role != holon_role::server)
    return fail("a client holon runs the server's world as its replica, not a scene's");
  if (world && _arena)
    return fail("an arena is attached: a holon runs one or the other");
  if (!_world)
    return fail("no avatar physics (holon_config::physics off, or no Jolt in this build)");
  if (world && std::fabs(world->world().config().fixed_dt - _clock.fixed_dt()) > 1e-12)
    return fail("the world steps " + std::to_string(world->world().config().fixed_dt) +
                " s, the holon's quantum is " + std::to_string(_clock.fixed_dt()) + " s");
  drop_people(); // the old world's people stay with it (the new one's come at its next step)
  for (auto &kv : _participants) // out of the old world's vehicles first
    if (kv.second.drives != 0)
      get_out(kv.first, kv.second);
  // Where everyone stands, and what they carry, before the move.
  std::map<std::string, cvc::physics::body_state> feet;
  std::map<std::string, avatar_energy> energy;
  for (const auto &kv : _participants)
    if (_world->has_avatar(kv.first)) {
      feet[kv.first] = _world->state(kv.first);
      energy[kv.first] = _world->energy(kv.first);
    }
  if (_world->shares_world())
    _world->release(); // out of the old scene's world
  std::unique_ptr<avatar_world> next;
  if (world) {
    next = std::make_unique<avatar_world>(world->world(), _applied.avatar().body,
                                          _applied.policy_of(_applied.avatar()).energy);
  } else {
    next = std::make_unique<avatar_world>(_clock.fixed_dt(), _applied.avatar().body,
                                          _applied.policy_of(_applied.avatar()).energy);
    next->set_gravity(_applied.physics.gravity);
    const world_physics &wp = _applied.physics; // the room's wind (O14)
    next->set_wind({wp.wind_speed, wp.wind_dir * 3.14159265358979323846 / 180.0, wp.wind_gustiness},
                   wp.wind_base);
    next->set_statics(_statics_list);
  }
  // The shared reserve as it stood.
  next->set_shared_follower(_role == holon_role::client);
  next->set_shared_policy(_applied.shared_reserve);
  if (_applied.shared_reserve.enabled)
    next->set_shared_reserve(_world->shared_reserve().level, _world->shared_reserve().share);
  for (auto &kv : _participants) {
    const auto it = feet.find(kv.first);
    if (it == feet.end())
      continue;
    next->add_avatar(kv.first, it->second, /*dynamic=*/true);
    next->set_reserve(kv.first, energy[kv.first].reserve);
    kv.second.last_feet = it->second;
  }
  apply_kinds(*next, _applied, world); // their kinds, robots on the new ground
  if (_scene && _scene != world)
    if (WorldVehicles *v = _scene->vehicles()) {
      v->set_movers({}); // the avatars have left that world
      v->set_people({});
    }
  _world = std::move(next);
  _scene = world;
  _scene_world = world ? static_cast<const void *>(&world->world()) : nullptr;
  _scene_ground = world ? world->ground_rev() : 0; // the ground they were placed on
  _avatar_water_gen =
      ~std::uint64_t{0}; // a world of its own again takes the water at its next step
  return true;
}

bool holon::attach_arena(arena_world *arena, std::string *why) {
  const auto fail = [&](const std::string &m) {
    if (why)
      *why = m;
    return false;
  };
  if (arena == _arena)
    return true;
  if (arena && _role != holon_role::server)
    return fail("a client holon does not run the server's arena");
  if (arena && _scene)
    return fail("a world is attached: a holon runs one or the other");
  if (arena && !arena->take_clock(_clock.tick(), _clock.fixed_dt(), why))
    return false;
  const bool had = _arena != nullptr;
  _arena = arena;
  if (arena && had)
    return true; // nobody had a body
  for (auto &[pid, p] : _participants) {
    if (arena) { // out of the avatars' world, where they stood
      if (!_world || !_world->has_avatar(pid))
        continue;
      cvc::physics::body_state feet = _world->state(pid);
      feet.linear_velocity = feet.angular_velocity = {0.0, 0.0, 0.0};
      p.sim.set_state(feet);
      _world->remove_avatar(pid);
      continue;
    }
    const cvc::physics::body_state feet = spawn_for(pid);
    p.sim.set_state(feet);
    p.spawn = p.last_feet = feet;
    if (_world)
      add_body(pid, feet, /*dynamic=*/true);
  }
  return true;
}

void holon::arena_step(std::uint64_t first_tick, int steps) {
  if (steps <= 0)
    return;
  // The clock may have been put at another tick since (a seek): the game goes on from there. When
  // it went back, what was queued for the old ticks takes effect at the first: it would hold up
  // every later intent until its tick came again (queue_intent keeps their order).
  if (_arena->tick() > first_tick)
    for (auto &kv : _participants)
      for (participant::queued_intent &q : kv.second.queued)
        q.at = std::min(q.at, first_tick + 1);
  // At a rate no arena runs at (a clock configured anew under it) it stands still.
  if (!_arena->take_clock(first_tick, _clock.fixed_dt()))
    return;
  const arena_world::input_fn in_force = [this](const std::string &pid, avatar_intent &in,
                                                std::uint64_t &stamp) {
    return intent(pid, in, stamp);
  };
  for (int i = 0; i < steps; ++i) {
    const std::uint64_t tick = first_tick + 1 + static_cast<std::uint64_t>(i);
    for (auto &kv : _participants)
      take_queued(kv.second, tick);
    _arena->step(tick, in_force);
  }
}

void holon::scene_step() {
  // The world's owner replaced its physics world (a restart): the avatars go into the new one.
  if (static_cast<const void *>(&_scene->world()) != _scene_world) {
    std::map<std::string, cvc::physics::body_state> feet;
    for (const auto &kv : _participants)
      feet[kv.first] = kv.second.last_feet;
    _world->move_to(_scene->world(), feet);
    _scene_world = &_scene->world();
  }
  sync_people(); // the world's people's bodies, as its people are now
  // A body spawned before the world could place it (set_archetype): seated once it is placed.
  for (auto &kv : _participants)
    if (kv.second.body != 0 && kv.second.drives == 0)
      set_driver(kv.first, kv.second.body);
  // The world's navigators steer around the avatars (section 18.4), where they stood after the
  // last step.
  // And their bodies are people's: a car's touch on one is a person's, not an obstacle's.
  if (WorldVehicles *v = _scene->vehicles()) {
    std::vector<std::array<double, 2>> movers;
    std::vector<cvc::physics::body_id> people;
    for (auto &kv : _participants) {
      participant &p = kv.second;
      if (_world->has_avatar(kv.first)) {
        movers.push_back({p.last_feet.position.x, p.last_feet.position.y});
        people.push_back(_world->body_of(kv.first));
      }
    }
    v->set_movers(std::move(movers));
    v->set_people(std::move(people));
  }
  // The world's people steer round the participants as round each other.
  WorldPeople *wp = _scene->people();
  if (wp) {
    std::vector<std::array<double, 2>> others;
    for (const auto &kv : _participants)
      if (kv.second.person == 0 && _world->has_avatar(kv.first))
        others.push_back({kv.second.last_feet.position.x, kv.second.last_feet.position.y});
    wp->set_movers(std::move(others));
  }
  // A driver's drive axes in place of its vehicle's controller (section 18.4), after each step:
  // the intent in force at that step's tick and the vehicle as the step left it, for the
  // navigator's next tick. Per step, not per frame, so a client predicting the vehicle runs the
  // same commands (predict_vehicle) whatever the relay's frame rate.
  const auto drive = [this](WorldVehicles &v) {
    bool any = false;
    for (const auto &kv : _participants)
      any = any || kv.second.drives != 0;
    if (!any)
      return;
    const std::vector<entity_info> all = v.entities();
    for (auto &kv : _participants) {
      participant &p = kv.second;
      if (p.drives == 0)
        continue;
      for (const entity_info &e : all)
        if (e.id == p.drives) {
          p.ride = ride_of(e, _scene);
          p.ride_steer = e.steer;
          break;
        }
      const double yaw = heading_of(p.ride.rotation);
      const double speed =
          p.ride.linear_velocity.x * std::cos(yaw) + p.ride.linear_velocity.y * std::sin(yaw);
      const drive_cmd c = drive_command(p.intent, p.envelope, speed, v.tick_seconds());
      entity_intent in;
      in.command = entity_intent::mode::replace;
      in.steer = c.steer;
      in.accel = c.accel;
      if (v.intent(p.drives) != in)
        v.set_intent(p.drives, in);
    }
  };
  _scene->follow(
      _clock, nullptr,
      [this, wp](std::uint64_t tick) {
        world_rules_for(tick);
        _world->refill(); // each battery's refill for this tick, from the shared reserve
        for (auto &kv : _participants) {
          participant &p = kv.second;
          take_queued(p, tick);
          // One of the world's people: what its navigator asks of it until its next tick (it
          // ticked just now, before this hook, when the step is a tick's).
          if (avatar_intent in; p.person != 0 && wp && wp->intent(p.person, in))
            p.intent = finite_intent(in);
          if (_world->has_avatar(kv.first))
            _world->drive(kv.first, veto(p.intent, policy_of(p, _applied), dives(p, _applied)));
        }
      },
      [this, &drive, wp](std::uint64_t) {
        respawn_all_on_new_ground(); // a switch or a Regenerate: everyone on the new ground
        for (auto &kv : _participants) {
          if (!_world->has_avatar(kv.first))
            continue;
          respawn_if_lost(kv.first, kv.second);
          kv.second.last_feet = _world->state(kv.first);
          if (kv.second.person != 0 && wp) // where its navigator plans from at its next tick
            wp->set_feet(kv.second.person, kv.second.last_feet);
        }
        if (WorldVehicles *v = _scene->vehicles())
          drive(*v);
      });
  update_rides();
}

void holon::set_statics(const std::vector<avatar_static> &statics, std::uint64_t revision,
                        const std::vector<cvc::physics::field> &water) {
  section_stamp s;
  s.rev = revision;
  set_statics(statics, s, water);
}

std::uint64_t holon::left_tick(const std::string &pid) const {
  const auto it = _left.find(pid);
  return it == _left.end() ? 0 : it->second;
}

bool holon::has_participant(const std::string &pid) const {
  return _participants.find(pid) != _participants.end();
}

bool holon::is_local(const std::string &pid) const {
  const auto it = _participants.find(pid);
  return _role == holon_role::client && it != _participants.end() && it->second.local;
}

bool holon::pose_known(const std::string &pid) const {
  auto it = _participants.find(pid);
  return it != _participants.end() && it->second.pose_known;
}

bool holon::has_body(const std::string &pid) const {
  return _world && _participants.count(pid) && _world->has_avatar(pid);
}

std::vector<std::string> holon::participants() const {
  std::vector<std::string> out;
  out.reserve(_participants.size());
  for (const auto &kv : _participants)
    if (kv.second.person == 0)
      out.push_back(kv.first);
  return out;
}

std::vector<std::string> holon::people() const {
  std::vector<std::string> out;
  for (const auto &kv : _participants)
    if (kv.second.person != 0)
      out.push_back(kv.first);
  return out;
}

void holon::drop_people() {
  for (auto it = _participants.begin(); it != _participants.end();) {
    if (it->second.person == 0) {
      ++it;
      continue;
    }
    if (_world)
      _world->remove_avatar(it->first);
    it = _participants.erase(it);
  }
  _people_rev = ~std::uint64_t{0};
}

void holon::sync_people() {
  const WorldPeople *wp = _scene ? _scene->people() : nullptr;
  if (!wp) {
    if (_people_rev != ~std::uint64_t{0})
      drop_people();
    return;
  }
  if (wp->revision() == _people_rev)
    return;
  _people_rev = wp->revision();
  const std::vector<person_info> ppl = wp->people();
  std::map<std::uint64_t, const person_info *> by_id;
  for (const person_info &pi : ppl)
    if (pi.placed)
      by_id[pi.id] = &pi;
  // The bodies of people the world no longer has, or has off its ground.
  for (auto it = _participants.begin(); it != _participants.end();) {
    if (it->second.person == 0 || by_id.count(it->second.person)) {
      ++it;
      continue;
    }
    _world->remove_avatar(it->first);
    it = _participants.erase(it);
  }
  // Each one's body at its start, on the ground there: a newcomer's, and one put back at its start
  // (a new epoch).
  for (const auto &[id, pi] : by_id) {
    const std::string pid = world_person_pid(id);
    auto it = _participants.find(pid);
    if (it != _participants.end() && it->second.person_epoch == pi->epoch)
      continue;
    cvc::physics::body_state at;
    at.position = {pi->x, pi->y, 0.0};
    const double half = 0.5 * pi->yaw;
    at.rotation = {std::cos(half), 0.0, 0.0, std::sin(half)};
    at = grounded(at);
    if (it == _participants.end()) {
      add_participant(pid, false, at);
      it = _participants.find(pid);
      it->second.person = id;
      it->second.archetype = pi->archetype;
    } else {
      _world->place(pid, at);
      it->second.spawn = at;
      it->second.queued.clear();
    }
    it->second.person_epoch = pi->epoch;
    it->second.last_feet = at;
    it->second.last_ground_z = at.position.z;
    it->second.stood = false;
    it->second.intent = avatar_intent{};
    it->second.intent.yaw = pi->yaw;
  }
}

std::string world_person_pid(std::uint64_t id) { return "~n" + std::to_string(id); }

bool world_person_id(const std::string &pid, std::uint64_t &id) {
  if (pid.size() <= 2 || pid[0] != '~' || pid[1] != 'n')
    return false;
  for (std::size_t i = 2; i < pid.size(); ++i)
    if (pid[i] < '0' || pid[i] > '9')
      return false;
  id = std::strtoull(pid.c_str() + 2, nullptr, 10);
  return true;
}

avatar_intent holon::finite_intent(const avatar_intent &in) {
  avatar_intent out = in;
  if (!all_finite(in.move))
    out.move = cvc::physics::vec3{0.0, 0.0, 0.0};
  constexpr double kPi = 3.14159265358979323846;
  if (!std::isfinite(out.yaw))
    out.yaw = 0.0;
  else if (out.yaw > kPi || out.yaw < -kPi)
    out.yaw = std::remainder(out.yaw, 2.0 * kPi);
  // The drive axes are shares (avatar_intent): held to their ranges; none stays none.
  if (std::isfinite(out.steer))
    out.steer = std::clamp(out.steer, -1.0, 1.0);
  if (std::isfinite(out.throttle))
    out.throttle = std::clamp(out.throttle, -1.0, 1.0);
  if (std::isfinite(out.brake))
    out.brake = std::clamp(out.brake, 0.0, 1.0);
  return out;
}

avatar_intent holon::blown(const avatar_intent &in, const participant &p,
                           const cvc::physics::vec3 &feet, std::uint64_t tick) {
  const world_rules &r = rules_at(tick);
  const world_physics &wp = r.physics;
  if (!(wp.wind_speed > 0.0))
    return in;
  if (!_kinematic_wind || !(wp == _kinematic_wind_for)) {
    _kinematic_wind = std::make_shared<const cvc::physics::wind_flow>(
        cvc::algo::wind_state{wp.wind_speed, wp.wind_dir * 3.14159265358979323846 / 180.0,
                              wp.wind_gustiness},
        wp.wind_base);
    _kinematic_wind_for = wp;
  }
  avatar_intent out = in;
  out.move = out.move + avatar_wind_drift(*_kinematic_wind, person_of(p, r).body,
                                          policy_of(p, r).energy.force_max, feet,
                                          double(tick) * _clock.fixed_dt());
  return out;
}

avatar_intent holon::veto(const avatar_intent &in, const avatar_policy &p, bool dives) {
  avatar_intent out = in;
  if (!p.allow_vertical)
    out.move.z = dives ? std::clamp(out.move.z, -1.0, 1.0) : 0.0;
  const double h2 = out.move.x * out.move.x + out.move.y * out.move.y;
  if (h2 > p.max_speed * p.max_speed) {
    const double k = p.max_speed / std::sqrt(h2);
    out.move.x *= k;
    out.move.y *= k;
  }
  return out;
}

avatar_intent holon::sanitize_intent(const avatar_intent &in) const {
  return veto(finite_intent(in), rules().policy_of(rules().avatar()),
              _world && swim_of(rules().controller()).on);
}

namespace {
bool same_intent(const avatar_intent &a, const avatar_intent &b) {
  // Bitwise-ish: a NaN in `a` differs from whatever sanitize_intent made of it.
  return a.move.x == b.move.x && a.move.y == b.move.y && a.move.z == b.move.z && a.yaw == b.yaw;
}
} // namespace

void holon::set_intent(const std::string &pid, const avatar_intent &in) {
  auto it = _participants.find(pid);
  if (it == _participants.end())
    return;
  // A client may drive only its OWN (local) avatar; it cannot move a peer.
  if (_role == holon_role::client && !it->second.local)
    return;
  if (_role == holon_role::server &&
      !same_intent(
          in, veto(finite_intent(in), policy_of(it->second, rules()), dives(it->second, rules()))))
    ++_vetoes;
  it->second.intent = finite_intent(in); // the policy's part applies at each step
  it->second.intent_stamp = 0;
  it->second.have_intent = true;
  it->second.queued.clear();
}

bool holon::intent(const std::string &pid, avatar_intent &out, std::uint64_t &stamp) const {
  const auto it = _participants.find(pid);
  if (_role != holon_role::server || it == _participants.end() || !it->second.have_intent)
    return false;
  out = it->second.intent;
  stamp = it->second.intent_stamp;
  return true;
}

void holon::drop_intents(const std::string &pid) {
  const auto it = _participants.find(pid);
  if (_role != holon_role::server || it == _participants.end())
    return;
  it->second.intent = avatar_intent{};
  it->second.intent_stamp = 0;
  it->second.have_intent = false;
  it->second.queued.clear();
}

void holon::take_queued(participant &p, std::uint64_t tick) {
  while (!p.queued.empty() && p.queued.front().at <= tick) {
    p.intent = p.queued.front().in;
    p.intent_stamp = p.queued.front().stamp;
    p.have_intent = true;
    p.queued.pop_front();
  }
}

bool holon::override_state(const std::string &pid, const cvc::physics::body_state &feet) {
  if (_role != holon_role::server)
    return false;
  auto it = _participants.find(pid);
  if (it == _participants.end())
    return false;
  if (_world && !_arena)
    _world->place(pid, feet);
  else
    it->second.sim.set_state(feet);
  return true;
}

const world_rules &holon::rules_at(std::uint64_t tick) const {
  return std::prev(_rules.upper_bound(tick))->second; // the first entry is at 0
}

template <class Edit>
void holon::update_rules(rules_section which, const section_stamp &stamp, Edit edit) {
  section_stamp &held = _stamps[static_cast<int>(which)];
  // A new run (a restarted relay): the old one's schedule goes with it. A section's first version,
  // or its first of this run, is in force from the start: what came before it is unknown.
  const bool new_run = _have_epoch && stamp.epoch != _epoch;
  const bool from_start = !held.written() || stamp.epoch != held.epoch;
  held = stamp;
  _epoch = stamp.epoch;
  _have_epoch = true;
  const std::uint64_t now = _clock.tick();
  std::uint64_t from = 0;
  if (new_run) {
    world_rules r = rules_at(now);
    edit(r);
    _rules.clear();
    _rules.emplace(0, std::move(r));
  } else if (from_start) {
    for (auto &kv : _rules)
      edit(kv.second);
  } else {
    // At its tick; at once for 0, and for a server whose tick has passed it.
    from = stamp.at == 0 || (_role == holon_role::server && stamp.at <= now) ? now + 1 : stamp.at;
    const auto it = _rules.lower_bound(from);
    const bool have = it != _rules.end() && it->first == from;
    world_rules r = have ? world_rules{} : rules_at(from); // the set in force there until now
    for (auto j = it; j != _rules.end(); ++j)
      edit(j->second);
    if (!have) {
      edit(r);
      _rules.emplace(from, std::move(r));
    }
    // Sets no step can reach any more: older than a replay goes back (the log, 20 s). The one in
    // force at that horizon stays, from the start.
    const std::uint64_t horizon =
        now > predicted_avatar::kMaxLog ? now - predicted_avatar::kMaxLog : 0;
    const auto keep = std::prev(_rules.upper_bound(horizon));
    if (keep != _rules.begin()) {
      _rules.erase(_rules.begin(), keep);
      auto node = _rules.extract(_rules.begin());
      node.key() = 0;
      _rules.insert(std::move(node));
    }
  }
  ++_rules_gen;
  if (!_world)
    return;
  world_rules_for(now);
  // CLIENT: the local avatar's steps from FROM on ran under the old rules: re-run them, from the
  // second logged step at the earliest (a re-run starts where the step before it left off).
  if (_role != holon_role::client)
    return;
  for (auto &kv : _participants) {
    participant &p = kv.second;
    if (!p.local || !_world->has_avatar(kv.first))
      continue;
    std::size_t i = 0;
    while (i < p.log.size() && p.log[i].tick < from)
      ++i;
    if (i < p.log.size())
      replay_log(kv.first, p, std::max<std::size_t>(i, 1));
  }
}

void holon::set_physics(const world_physics &p, const section_stamp &stamp) {
  update_rules(rules_section::physics, stamp, [&](world_rules &r) { r.physics = p; });
}

void holon::set_archetypes(const std::vector<avatar_archetype> &a, const section_stamp &stamp) {
  update_rules(rules_section::archetypes, stamp, [&](world_rules &r) { r.archetypes = a; });
}

void holon::set_policy(const avatar_policy &p, const section_stamp &stamp) {
  update_rules(rules_section::policy, stamp, [&](world_rules &r) { r.policy = p; });
}

void holon::set_policy(const avatar_policy &p, const avatar_shared_policy &shared,
                       const section_stamp &stamp) {
  update_rules(rules_section::policy, stamp, [&](world_rules &r) {
    r.policy = p;
    r.shared_reserve = shared;
  });
}

void holon::set_controllers(const std::vector<avatar_controller> &c, const section_stamp &stamp) {
  update_rules(rules_section::controllers, stamp, [&](world_rules &r) { r.controllers = c; });
}

void holon::set_energy_policy(const avatar_energy_policy &p, std::uint64_t revision) {
  avatar_policy policy = rules().policy;
  policy.energy = p;
  section_stamp s = rules_stamp(rules_section::policy);
  s.rev = revision;
  s.at = 0;
  set_policy(policy, s);
}

void holon::apply_world_rules(const world_rules &r) {
  if (!_world)
    return;
  if (!(r.physics == _applied.physics)) {
    _world->set_gravity(r.physics.gravity);
    const world_physics &wp = r.physics; // the room's wind (O14)
    _world->set_wind(
        {wp.wind_speed, wp.wind_dir * 3.14159265358979323846 / 180.0, wp.wind_gustiness},
        wp.wind_base);
  }
  // The world's budget: the room's person's controller's (every avatar's but one of its own kind).
  if (const avatar_energy_policy e = r.policy_of(r.avatar()).energy;
      e != _applied.policy_of(_applied.avatar()).energy)
    _world->set_energy_policy(e);
  if (!(r.shared_reserve == _world->shared_policy())) // what every battery refills from
    _world->set_shared_policy(r.shared_reserve);
  apply_kinds(*_world, r, _scene); // the room's person, and each participant's own
  _applied = r;
}

void holon::world_rules_for(std::uint64_t tick) {
  const auto it = std::prev(_rules.upper_bound(tick));
  if (it->first == _applied_key && _applied_gen == _rules_gen)
    return;
  apply_world_rules(it->second);
  _applied_key = it->first;
  _applied_gen = _rules_gen;
}

bool holon::energy(const std::string &pid, avatar_energy &out) const {
  if (!_world || !_world->has_avatar(pid))
    return false;
  out = _world->energy(pid);
  return true;
}

bool holon::set_reserve(const std::string &pid, double joules) {
  if (_role != holon_role::server || !_world || !_world->has_avatar(pid))
    return false;
  _world->set_reserve(pid, joules);
  return true;
}

bool holon::shared_reserve(avatar_shared_reserve &out) const {
  if (!_world)
    return false;
  out = _world->shared_reserve();
  return true;
}

void holon::apply_shared_reserve(std::uint64_t server_tick, double level, double share) {
  if (_role != holon_role::client || !_world)
    return;
  if (_have_shared_tick && server_tick <= _shared_tick)
    return;
  _shared_tick = server_tick, _have_shared_tick = true;
  _world->set_shared_reserve(level, share);
}

bool holon::set_shared_reserve(double joules) {
  if (_role != holon_role::server || !_world || !_world->shared_policy().enabled)
    return false;
  _world->set_shared_reserve(joules, _world->shared_reserve().share);
  return true;
}

bool holon::intent(const std::string &pid, avatar_intent &out) const {
  const auto it = _participants.find(pid);
  if (it == _participants.end())
    return false;
  out = it->second.intent;
  return true;
}

const cvc::physics::g1_walker *holon::walker(const std::string &pid) const {
  return _world ? _world->walker_of(pid) : nullptr;
}

bool holon::humanoid_pose(const std::string &pid, cvc::ariadne::humanoid_pose &out) const {
  const cvc::physics::g1_walker *g = walker(pid);
  if (!g) { // not run here: the relay's newest
    const auto it = _participants.find(pid);
    if (it == _participants.end() || it->second.relay_joints.empty())
      return false;
    out = it->second.relay_joints.back();
    return true;
  }
  const cvc::physics::body_state feet = _world->state(pid);
  out.skeleton = "g1";
  out.tick = tick();
  out.pelvis = g->pelvis_position() - feet.position;
  out.pelvis_rotation = g->pelvis_rotation();
  const cvc::physics::g1_joints a = g->joint_angles();
  out.joints.assign(a.begin(), a.end());
  return true;
}

namespace {
// The joints at server tick T, eased between the two blocks around it (Q: oldest first); before
// the oldest the oldest. Past the newest they carry on as the last two blocks moved them for at
// most AHEAD ticks (a block lost on the way, the next one late), then hold. Two blocks that do not
// fit together (another skeleton, another joint count) are not eased: the nearer is shown.
cvc::ariadne::humanoid_pose joints_at(const std::deque<cvc::ariadne::humanoid_pose> &q, double t,
                                      double ahead) {
  if (!(t > static_cast<double>(q.front().tick)))
    return q.front();
  if (t >= static_cast<double>(q.back().tick)) {
    if (q.size() < 2 || !(ahead > 0.0))
      return q.back();
    t = std::min(t, static_cast<double>(q.back().tick) + ahead);
  }
  std::size_t i = 0;
  while (i + 2 < q.size() && static_cast<double>(q[i + 1].tick) <= t)
    ++i;
  const cvc::ariadne::humanoid_pose &a = q[i], &b = q[i + 1];
  const double u = (t - static_cast<double>(a.tick)) / static_cast<double>(b.tick - a.tick);
  if (a.skeleton != b.skeleton || a.joints.size() != b.joints.size())
    return u < 0.5 ? a : b;
  cvc::ariadne::humanoid_pose out = a;
  for (std::size_t k = 0; k < out.joints.size(); ++k)
    out.joints[k] = a.joints[k] + (b.joints[k] - a.joints[k]) * u;
  const cvc::physics::pose pelvis =
      cvc::physics::interpolate(cvc::physics::pose{a.pelvis, a.pelvis_rotation},
                                cvc::physics::pose{b.pelvis, b.pelvis_rotation}, u);
  out.pelvis = pelvis.position;
  out.pelvis_rotation = pelvis.rotation;
  return out;
}
} // namespace

bool holon::shown_humanoid_pose(const std::string &pid, cvc::ariadne::humanoid_pose &out) const {
  if (walker(pid))
    return humanoid_pose(pid, out); // run here: its robot's now
  const auto it = _participants.find(pid);
  if (it == _participants.end() || it->second.relay_joints.empty())
    return false;
  const participant &p = it->second;
  const std::deque<cvc::ariadne::humanoid_pose> &q = p.relay_joints;
  if (_role != holon_role::client || p.joints_seen < 2) {
    out = q.back();
    return true;
  }
  // The delay a peer's samples are played out at (present_peer): one interval, the jitter margin
  // and a tick; a peer's joints never ahead of where its root is shown.
  const double hi =
      std::max(p.joints_interval + 1.0, static_cast<double>(_cfg.peer_max_delay_ticks));
  const double delay =
      std::min(hi, p.joints_interval + _cfg.peer_jitter_margin * p.joints_lateness + 1.0);
  double t = _peer_clock + p.joints_lead - delay;
  if (!p.local && p.have_sample)
    t = std::min(t, p.render_tick);
  out = joints_at(q, t, p.joints_interval);
  out.tick = q.back().tick;
  return true;
}

void holon::apply_humanoid_pose(const std::string &pid, const cvc::ariadne::humanoid_pose &pose) {
  const auto it = _participants.find(pid);
  if (it == _participants.end())
    return;
  participant &p = it->second;
  std::deque<cvc::ariadne::humanoid_pose> &q = p.relay_joints;
  if (!q.empty() && pose.tick < q.back().tick)
    return; // an older one, out of order (the fast lane)
  if (!q.empty() && pose.tick == q.back().tick) {
    q.back() = pose;
    return;
  }
  // The timeline (shown_humanoid_pose), measured as a peer's samples' is (receive_peer_sample).
  const double now = _peer_clock;
  const double lead = static_cast<double>(pose.tick) - now;
  if (q.empty()) {
    p.joints_lead = lead;
    p.joints_last_arrival = now;
    p.joints_lateness = 0.0;
    p.joints_seen = 1;
  } else {
    const std::uint64_t span = pose.tick - q.back().tick;
    p.joints_lead -= kLeadDecay * std::max(0.0, now - p.joints_last_arrival);
    p.joints_last_arrival = now;
    if (lead > p.joints_lead)
      p.joints_lead = lead;
    const double late = p.joints_lead - lead;
    p.joints_lateness +=
        (late > p.joints_lateness ? kLateRise : kLateFall) * (late - p.joints_lateness);
    // The relay sends a block only when the joints changed, at most every joints_interval_ticks:
    // a gap longer than two blocks lost on the way (the pose stream's fast lane drops some) is
    // joints that held still, then moved within the last interval. Hold them until then, and
    // learn the interval only from blocks on the move. A shorter gap is eased across: lost blocks
    // held back would be a jump, and a pause that short eased is a move begun a little early.
    const bool gap =
        p.joints_seen >= 2 && static_cast<double>(span) > 3.0 * p.joints_interval + 1.0;
    if (gap) {
      const auto step = static_cast<std::uint64_t>(std::max(1.0, std::round(p.joints_interval)));
      cvc::ariadne::humanoid_pose hold = q.back();
      hold.tick = pose.tick - step;
      q.push_back(hold);
    } else {
      const auto spanned =
          static_cast<double>(std::min<std::uint64_t>(span, _cfg.max_peer_span_ticks));
      p.joints_interval = p.joints_seen < 2
                              ? spanned
                              : p.joints_interval + kIntervalRate * (spanned - p.joints_interval);
      p.joints_seen = 2;
    }
  }
  q.push_back(pose);
  while (q.size() > kMaxJointBlocks)
    q.pop_front();
}

bool holon::motion(const std::string &pid, avatar_motion &out) const {
  if (!_world || !_world->has_avatar(pid))
    return false;
  out = _world->motion(pid);
  return true;
}

void holon::apply_authoritative_reserve(const std::string &pid, std::uint64_t server_tick,
                                        double joules) {
  if (_role != holon_role::client || !_world || !_world->has_avatar(pid))
    return;
  const auto it = _participants.find(pid);
  if (it == _participants.end() || !it->second.local)
    return;
  participant &p = it->second;
  if (server_tick <= p.reserve_tick)
    return; // already applied (a pump re-reads the tree every frame)
  p.reserve_tick = server_tick;
  const double now = _world->energy(pid).reserve;
  for (participant::logged &e : p.log)
    if (e.tick == server_tick) {
      // Off by D at that tick: so is everything predicted since (the replay's spending is the
      // same either way, until a limit bites, which the next correction catches).
      const double d = joules - e.reserve_after;
      if (d == 0.0)
        return;
      for (participant::logged &f : p.log)
        if (f.tick > server_tick)
          f.reserve_before += d, f.reserve_after += d;
      e.reserve_after = joules;
      _world->set_reserve(pid, now + d);
      return;
    }
  // Too old for the log (or not yet in it): the server's value stands, unless the prediction is
  // close enough that the difference is the inputs in flight.
  const double tol = 0.02 * energy_policy().reserve_max;
  if (std::fabs(joules - now) > tol)
    _world->set_reserve(pid, joules);
}

bool holon::set_mass(const std::string &pid, double kg) {
  if (_role != holon_role::server || !_world || !(kg > 0.0) || !std::isfinite(kg))
    return false;
  if (!_participants.count(pid) || _arena) // an arena's participants have no body
    return false;
  _world->set_mass(pid, kg);
  return true;
}

void holon::queue_intent(const std::string &pid, const avatar_intent &in, std::uint64_t tick) {
  if (_role != holon_role::server)
    return;
  auto it = _participants.find(pid);
  if (it == _participants.end())
    return;
  participant &p = it->second;
  if (p.have_stamp && tick == p.last_stamp)
    return; // already queued (the host re-reads an unchanged intent)
  p.have_stamp = true;
  p.last_stamp = tick;
  // The quantum it can still take effect at: its own tick if that is still to come, else the
  // next one (late), and never before what is already queued (stamps from a client whose clock
  // moved backwards keep their arrival order). Stamped beyond the allowed lead: at once.
  const std::uint64_t next = _clock.tick() + 1;
  std::uint64_t at = tick < next ? next : tick;
  if (at > next + _cfg.max_intent_lead_ticks)
    at = next;
  if (!p.queued.empty() && at < p.queued.back().at)
    at = p.queued.back().at;
  const avatar_intent ok = finite_intent(in);
  if (!same_intent(in, veto(ok, policy_of(p, rules_at(at)), dives(p, rules_at(at)))))
    ++_vetoes;
  p.queued.push_back({at, ok, tick}); // the policy's part applies at its step
}

void holon::read_clock(std::uint64_t server_tick) {
  // Count the server's ticks (see the header): re-align whenever the replica is more
  // than max_skew_ticks away -- on the first sample when the client joined a running
  // server, and after a stall. A replica already within the skew is left alone, so its
  // logged inputs still line up with the server's ticks and replay correctly.
  const std::uint64_t now = _clock.tick();
  const std::uint64_t target = server_tick + _lead;
  const bool behind = now < target;
  const std::uint64_t skew = behind ? target - now : now - target;
  const std::uint64_t tol = _lead == 0 ? _cfg.max_skew_ticks
                            : behind   ? _cfg.lead_slack_behind_ticks
                                       : _cfg.lead_slack_ahead_ticks;
  // Within reach, slew instead (holon_config::lead_slew): the logged inputs stay valid, so the
  // next sample reconciles without a jump. Keep slewing until within a tick of the target. The
  // first sample (joining) seeks if it must: there is nothing logged to keep yet, and slewing into
  // it would leave the inputs late meanwhile. After it, slew -- whether that sample seeked or found
  // the clock already in step (a client that started with the server never seeks to join).
  const bool can_slew = _lead > 0 && _cfg.lead_slew > 0.0 && skew <= _cfg.max_skew_ticks && _synced;
  _synced = true;
  if (can_slew && (skew > tol || (_slewing && skew > 1))) {
    _clock.set_scale(_cfg.clock.scale * (behind ? 1.0 + _cfg.lead_slew : 1.0 - _cfg.lead_slew));
    if (!_slewing)
      ++_slews;
    _slewing = true;
  } else if (_slewing) {
    _clock.set_scale(_cfg.clock.scale);
    _slewing = false;
  }
  if (skew > tol && !can_slew) {
    ++_realigns;
    _clock.seek_tick(target);
    // The logged inputs' ticks are on the old timeline: keep the state only. (Peers play out on
    // wall time, display_pose, so the seek does not move them.)
    for (auto &kv : _participants) {
      participant &q = kv.second;
      if (q.local) {
        q.predicted = predicted_avatar(q.predicted.state());
        q.log.clear();
        q.acked = false;
      }
    }
  }
}

void holon::apply_authoritative(const std::string &pid, const cvc::physics::body_state &auth,
                                std::uint64_t server_tick, std::optional<double> steer) {
  if (_role != holon_role::client)
    return; // the server IS the authority; nothing to apply
  auto it = _participants.find(pid);
  if (it == _participants.end())
    return;
  if (it->second.have_seen && server_tick <= it->second.last_seen)
    return; // seen already (an unchanged pose re-read), or older
  it->second.have_seen = true;
  it->second.last_seen = server_tick;
  it->second.pose_known = true;
  _left.erase(pid); // a real sample: whatever it left behind before is superseded
  // A clock reading only when no newer tick has been applied, from anyone (see the header): far
  // older is a restarted relay, whose ticks start again near zero.
  if (!_have_reading || server_tick >= _newest_reading ||
      _newest_reading - server_tick > _cfg.stale_reading_ticks) {
    _newest_reading = server_tick;
    _have_reading = true;
    read_clock(server_tick);
  }

  participant &p = it->second;
  if (p.local && p.vehicle) {
    vehicle_reconcile(p, auth, server_tick, steer);
  } else if (p.local && _world) {
    world_reconcile(pid, p, auth, server_tick);
  } else if (p.local) {
    const cvc::physics::vec3 before = p.predicted.state().position;
    if (p.predicted.reconcile(auth, server_tick, _clock.fixed_dt(), _cfg.reconcile_tol)) {
      const cvc::physics::vec3 d = p.predicted.state().position - before;
      p.correction = p.correction + d;
      p.render_prev.position = p.render_prev.position + d;
    }
  } else {
    // A peer. Reject a stale/duplicate/reordered sample (server_tick <= the newest
    // one applied), exactly as predicted_avatar does for the local path: otherwise
    // an out-of-order sample would rewind the interpolation window (prev <- newer,
    // newest <- older) and visibly jerk the peer backward, or a duplicate would
    // collapse the window (prev == newest) and freeze it.
    if (p.have_sample && server_tick <= p.last_sample_tick)
      return;
    // A peer registered before its pose was known has no body yet: its first sample is the first
    // place it can be held (world_step_client keeps it at its shown pose from here on).
    if (_world && !_world->has_avatar(pid))
      add_body(pid, auth, /*dynamic=*/false);
    receive_peer_sample(p, auth, server_tick);
    p.last_sample_tick = server_tick;
  }
}

void holon::receive_peer_sample(participant &p, const cvc::physics::body_state &auth,
                                std::uint64_t server_tick) {
  const double now = _peer_clock;
  const double lead = static_cast<double>(server_tick) - now;
  if (!p.have_sample) {
    p.have_sample = true;
    p.samples.assign(1, participant::sample{server_tick, auth});
    p.newest = auth;
    p.samples_seen = 1;
    p.arrival_lead = lead;
    p.last_arrival = now;
    p.lateness = 0.0;
    p.interval = static_cast<double>(_cfg.peer_interval_ticks);
    p.interval_known = false;
    p.last_moved = false;
    p.play_offset = -now + static_cast<double>(server_tick); // held at it (present_peer)
    p.have_shown = false;
    return;
  }
  const participant::sample last = p.samples.back();
  const std::uint64_t span = server_tick - last.tick;
  const double fixed_dt = _clock.fixed_dt();
  const double span_s = static_cast<double>(span) * fixed_dt;
  // Still: its velocity says so and it had not moved since the sample before (a velocity is not
  // trusted alone: a sender may leave it out).
  const bool was_still = length(last.s.linear_velocity) < kStillSpeed && !p.last_moved;

  // The timeline: the best lead decays while no sample beats it, then this one is measured
  // against it; the interval learns from samples of a peer on the move (a still one's heartbeat
  // gap is no interval).
  p.arrival_lead -= kLeadDecay * std::max(0.0, now - p.last_arrival);
  p.last_arrival = now;
  if (lead > p.arrival_lead)
    p.arrival_lead = lead;
  const double late = p.arrival_lead - lead;
  p.lateness += (late > p.lateness ? kLateRise : kLateFall) * (late - p.lateness);
  if (!was_still) {
    const auto spanned =
        static_cast<double>(std::min<std::uint64_t>(span, _cfg.max_peer_span_ticks));
    p.interval = p.interval_known ? p.interval + kIntervalRate * (spanned - p.interval) : spanned;
    p.interval_known = true;
  }
  if (p.samples_seen < kSettleSamples)
    ++p.samples_seen;

  // A move no walk explains (a teleport, a respawn): start the path again at it, shown at once.
  const double reach = (3.0 * policy_of(p, rules()).max_speed +
                        0.5 * (length(last.s.linear_velocity) + length(auth.linear_velocity))) *
                           span_s +
                       1.0;
  if (!(length(auth.position - last.s.position) <= reach)) {
    p.samples.assign(1, participant::sample{server_tick, auth});
    p.newest = auth;
    p.last_moved = false;
    p.have_shown = false;
    return;
  }
  // A peer standing still sends only a heartbeat, so whatever moved it happened within the last
  // interval before this sample, not across the whole gap: hold it until then.
  const auto step = static_cast<std::uint64_t>(std::max(1.0, std::round(p.interval)));
  if (was_still && span > step + 2) {
    participant::sample hold{server_tick - step, last.s};
    hold.s.linear_velocity = vec3{0.0, 0.0, 0.0};
    hold.s.angular_velocity = vec3{0.0, 0.0, 0.0};
    p.samples.push_back(hold);
  }
  p.samples.push_back(participant::sample{server_tick, auth});
  p.last_moved = length(auth.position - last.s.position) > 1e-3;
  while (p.samples.size() > kMaxPeerSamples)
    p.samples.pop_front();
  p.newest = auth;
  // Whatever this sample changes about the path where it is shown now eases out from here: the
  // shown pose stays put this instant (shown = path + ease, the path moved, the ease takes up the
  // difference).
  if (p.have_shown) {
    const cvc::physics::pose now_path = peer_path(p, p.render_tick);
    p.ease_pos = p.ease_pos + (p.path.position - now_path.position);
    p.ease_rot = unit(mul(p.ease_rot, mul(p.path.rotation, conj(now_path.rotation))));
    p.path = now_path;
    if (!(length(p.ease_pos) <= _cfg.peer_snap_distance)) {
      p.ease_pos = vec3{0.0, 0.0, 0.0};
      p.ease_rot = quat{};
    }
  }
}

cvc::physics::pose holon::peer_path(const participant &p, double t) const {
  const std::deque<participant::sample> &q = p.samples;
  const participant::sample &first = q.front(), &last = q.back();
  if (!(t > static_cast<double>(first.tick)))
    return cvc::physics::pose{first.s.position, first.s.rotation};
  const double fixed_dt = _clock.fixed_dt();
  if (t >= static_cast<double>(last.tick)) {
    // Past the newest: on along its velocity, for a while.
    const double ahead = std::min(t - static_cast<double>(last.tick),
                                  static_cast<double>(_cfg.peer_max_extrapolate_ticks)) *
                         fixed_dt;
    const vec3 v =
        all_finite(last.s.linear_velocity) ? last.s.linear_velocity : vec3{0.0, 0.0, 0.0};
    return cvc::physics::pose{last.s.position + v * ahead, last.s.rotation};
  }
  std::size_t i = 0;
  while (i + 2 < q.size() && static_cast<double>(q[i + 1].tick) <= t)
    ++i;
  const participant::sample &a = q[i], &b = q[i + 1];
  const double span = static_cast<double>(b.tick - a.tick);
  const double u = (t - static_cast<double>(a.tick)) / span;
  const double h = span * fixed_dt;
  // A cubic Hermite through both samples with their velocities as tangents: the peer moves with
  // the speed it had, accelerating and turning between samples rather than at them. A velocity
  // that does not fit the move (a sample whose velocity is missing, or one the physics clipped)
  // would overshoot; then the segment is a straight line.
  const vec3 d = b.s.position - a.s.position;
  const double fit = std::max(0.5 * length(d), 0.02);
  const vec3 va = a.s.linear_velocity, vb = b.s.linear_velocity;
  const bool use_vel =
      all_finite(va) && all_finite(vb) && length(va * h - d) <= fit && length(vb * h - d) <= fit;
  cvc::physics::pose out =
      cvc::physics::interpolate(cvc::physics::pose{a.s.position, a.s.rotation},
                                cvc::physics::pose{b.s.position, b.s.rotation}, u);
  if (use_vel) {
    const double u2 = u * u, u3 = u2 * u;
    out.position = a.s.position * (2.0 * u3 - 3.0 * u2 + 1.0) + va * (h * (u3 - 2.0 * u2 + u)) +
                   b.s.position * (3.0 * u2 - 2.0 * u3) + vb * (h * (u3 - u2));
  }
  return out;
}

bool holon::shown_tick(const std::string &pid, double &tick) const {
  const auto it = _participants.find(pid);
  if (_role != holon_role::client || it == _participants.end() || it->second.local ||
      it->second.samples.empty())
    return false;
  tick = it->second.render_tick;
  return true;
}

bool holon::path_at(const std::string &pid, double tick, cvc::physics::pose &out) const {
  const auto it = _participants.find(pid);
  if (_role != holon_role::client || it == _participants.end() || it->second.local ||
      it->second.samples.empty())
    return false;
  out = peer_path(it->second, tick);
  return true;
}

cvc::physics::body_id holon::body_of(const std::string &pid) const {
  if (!_world || !_world->has_avatar(pid))
    return cvc::physics::body_id{};
  return _world->body_of(pid);
}

void holon::present_peer(participant &p, double frame_ticks) {
  // The delay: one interval, the jitter margin and a tick for the frame the arrival is measured
  // at; at least an interval, at most peer_max_delay_ticks. The shown tick follows it at no more
  // than peer_retime of real time and through a lag (kRetimeLagS), or snaps while the timeline
  // settles or when far out.
  const double hi = std::max(p.interval + 1.0, static_cast<double>(_cfg.peer_max_delay_ticks));
  const double delay = std::min(hi, p.interval + _cfg.peer_jitter_margin * p.lateness + 1.0);
  // With one sample there is no delay to know yet: hold it until the second (which then starts the
  // walk from it, not from a guess it would have to step back from).
  const double want = p.samples_seen < 2 ? static_cast<double>(p.samples.back().tick) - _peer_clock
                                         : p.arrival_lead - delay;
  const double gap = want - p.play_offset;
  const double most = _cfg.peer_retime * frame_ticks;
  if (p.samples_seen < kSettleSamples || std::fabs(gap) > kRetimeSnapTicks)
    p.play_offset = want;
  else
    p.play_offset += std::clamp(
        gap * (1.0 - std::exp(-frame_ticks * _clock.fixed_dt() / kRetimeLagS)), -most, most);
  p.render_tick = _peer_clock + p.play_offset;
  // Samples wholly behind the shown tick are spent; keep the one it walks on from.
  while (p.samples.size() > 1 && static_cast<double>(p.samples[1].tick) <= p.render_tick)
    p.samples.pop_front();
  p.path = peer_path(p, p.render_tick);
  if (!p.have_shown) {
    p.ease_pos = vec3{0.0, 0.0, 0.0};
    p.ease_rot = quat{};
  } else {
    const double k =
        std::exp(-frame_ticks * _clock.fixed_dt() / std::max(1e-6, _cfg.peer_smoothing_s));
    p.ease_pos = p.ease_pos * k;
    p.ease_rot = unit(
        quat{1.0 + (p.ease_rot.w - 1.0) * k, p.ease_rot.x * k, p.ease_rot.y * k, p.ease_rot.z * k});
  }
  p.shown =
      cvc::physics::pose{p.path.position + p.ease_pos, unit(mul(p.ease_rot, p.path.rotation))};
  p.have_shown = true;
}

void holon::world_step_client(const std::string &self, const avatar_intent &in,
                              std::uint64_t tick) {
  world_rules_for(tick);
  // Peers are kinematic: hold each where it is shown, so we bump into what we see; a robot's
  // limbs too, as its joints are shown (avatar_world::set_peer_joints).
  for (const auto &kv : _participants)
    if (!kv.second.local && _world->has_avatar(kv.first)) {
      _world->move_kinematic(kv.first, display_pose(kv.first));
      cvc::ariadne::humanoid_pose joints;
      if (!kv.second.relay_joints.empty() && shown_humanoid_pose(kv.first, joints))
        _world->set_peer_joints(kv.first, joints);
    }
  // So are the entities held (hold_entity): each on from where it was shown, along its velocity.
  for (const auto &kv : _held) {
    const held &e = kv.second;
    const double t = static_cast<double>(e.steps) * _clock.fixed_dt();
    _world->hold_obstacle(
        kv.first, e.half_extents,
        cvc::physics::pose{e.at.position + e.at.linear_velocity * t, e.at.rotation});
  }
  const auto me = _participants.find(self);
  _world->refill(); // our refill, the server's share of it
  _world->drive(
      self, veto(in, me != _participants.end() ? policy_of(me->second, _applied) : _applied.policy,
                 me != _participants.end() && dives(me->second, _applied)));
  _world->set_time(double(tick) * _clock.fixed_dt()); // the wind's gusts at the tick's time
  avatar_water_for(tick); // the water this step ends in, as the relay's (OW9a)
  _world->step();
}

void holon::replay_log(const std::string &pid, participant &p, std::size_t first) {
  if (first == 0 || first >= p.log.size())
    return;
  const cvc::physics::vec3 before = _world->state(pid).position;
  world_rules_for(p.log[first].tick); // the restored reserve is held to that tick's policy
  place_predicted(pid, p.log[first - 1].after, p.log[first - 1].robot.get());
  _world->set_reserve(pid, p.log[first].reserve_before);
  for (std::size_t i = first; i < p.log.size(); ++i) {
    participant::logged &e = p.log[i];
    e.reserve_before = _world->energy(pid).reserve;
    world_step_client(pid, e.in, e.tick);
    e.after = _world->state(pid);
    e.reserve_after = _world->energy(pid).reserve;
    e.robot = _world->save_humanoid(pid);
  }
  const cvc::physics::vec3 d = _world->state(pid).position - before;
  p.correction = p.correction + d;
  p.render_prev.position = p.render_prev.position + d; // the interpolation moves with it
}

void holon::place_predicted(const std::string &pid, const cvc::physics::body_state &feet,
                            const avatar_world::humanoid_state *robot) {
  // A robot back as it was predicted at that tick, carried to FEET: it keeps its gait. Else (no
  // robot, or none logged) stood there afresh.
  if (!robot || !_world->restore_humanoid(pid, *robot, feet))
    _world->place(pid, feet);
}

bool holon::world_reconcile(const std::string &pid, participant &p,
                            const cvc::physics::body_state &auth, std::uint64_t server_tick) {
  // predicted_avatar::reconcile over the world: a stale or duplicate ack is a no-op; a prediction
  // within tolerance at server_tick holds; otherwise snap to the authority and replay the logged
  // inputs after it (the peers held where they are shown now).
  if (p.acked && server_tick <= p.last_acked)
    return false;
  p.acked = true;
  p.last_acked = server_tick;
  const double tol2 = _cfg.reconcile_tol * _cfg.reconcile_tol;
  std::shared_ptr<const avatar_world::humanoid_state> robot; // as predicted at server_tick
  bool logged = false;
  for (const participant::logged &e : p.log)
    if (e.tick == server_tick) {
      robot = e.robot;
      logged = true;
      const cvc::physics::vec3 d = e.after.position - auth.position;
      const double d2 = cvc::physics::dot(d, d), err = std::sqrt(d2);
      ++p.pstats.checked;
      p.pstats.sum_error += err;
      p.pstats.sum_sq_error += d2;
      p.pstats.max_error = std::max(p.pstats.max_error, err);
      if (d2 <= tol2) {
        while (!p.log.empty() && p.log.front().tick <= server_tick)
          p.log.pop_front();
        return false;
      }
      ++p.pstats.corrected;
      break;
    }
  if (!logged)
    ++p.pstats.unlogged;
  const cvc::physics::vec3 before = _world->state(pid).position;
  world_rules_for(server_tick + 1); // the replay's first step's rules, before its reserve is set
  place_predicted(pid, auth, robot.get());
  while (!p.log.empty() && p.log.front().tick <= server_tick)
    p.log.pop_front();
  // Replay from the reserve the first replayed step began with, so the steps are not paid twice.
  if (!p.log.empty())
    _world->set_reserve(pid, p.log.front().reserve_before);
  for (participant::logged &e : p.log) {
    e.reserve_before = _world->energy(pid).reserve;
    world_step_client(pid, e.in, e.tick);
    e.after = _world->state(pid);
    e.reserve_after = _world->energy(pid).reserve;
    e.robot = _world->save_humanoid(pid);
  }
  const cvc::physics::vec3 d = _world->state(pid).position - before;
  p.correction = p.correction + d;
  p.render_prev.position = p.render_prev.position + d; // the interpolation moves with it
  return true;
}

void holon::on_step(const cvc::clock_driver::clock_frame &f) {
  const double dt = f.fixed_dt;
  const int steps = f.step.steps;
  if (_arena) {
    arena_step(f.step.first_tick, steps);
    return;
  }
  if (_world) {
    // One world: the scene's, on this clock (attach_world).
    if (_scene) {
      scene_step();
      return;
    }
    // Rigid bodies. Nothing moves until the room's statics exist (there is nothing to stand on).
    if (!_statics.written())
      return;
    for (int i = 0; i < steps; ++i) {
      const std::uint64_t tick = f.step.first_tick + 1 + static_cast<std::uint64_t>(i);
      if (_role == holon_role::server) {
        world_rules_for(tick);
        _world->refill(); // each battery's refill for this tick, from the shared reserve
        for (auto &kv : _participants) {
          participant &p = kv.second;
          take_queued(p, tick);
          _world->drive(kv.first, veto(p.intent, policy_of(p, _applied), dives(p, _applied)));
        }
        _world->set_time(double(tick) * dt); // the wind's gusts at the tick's time, as the clients
        avatar_water_for(tick);              // and the water, as theirs (OW9a)
        _world->step();
        for (auto &kv : _participants)
          if (_world->has_avatar(kv.first))
            respawn_if_lost(kv.first, kv.second);
      } else {
        const auto self = std::find_if(_participants.begin(), _participants.end(),
                                       [](const auto &kv) { return kv.second.local; });
        if (self == _participants.end())
          continue;
        for (auto &kv : _held) // each held entity a step on along its velocity
          ++kv.second.steps;
        if (self->second.vehicle) { // driving: the vehicle's step, not the walker's
          vehicle_step(self->second, self->second.intent, tick);
          continue;
        }
        self->second.render_prev = _world->state(self->first);
        self->second.have_render_prev = true;
        participant::logged e;
        e.reserve_before = _world->energy(self->first).reserve;
        world_step_client(self->first, self->second.intent, tick);
        e.tick = tick;
        e.in = self->second.intent;
        e.after = _world->state(self->first);
        e.reserve_after = _world->energy(self->first).reserve;
        e.robot = _world->save_humanoid(self->first);
        self->second.log.push_back(e);
        if (self->second.log.size() > predicted_avatar::kMaxLog)
          self->second.log.pop_front();
      }
    }
    return;
  }
  for (auto &kv : _participants) {
    participant &p = kv.second;
    if (_role == holon_role::server) {
      // Authoritative integration: advance over every quantum that fell due this
      // frame, each by the intent in force at its tick (a stamped intent takes over
      // at the tick it was queued for).
      for (int i = 0; i < steps; ++i) {
        const std::uint64_t tick = f.step.first_tick + 1 + static_cast<std::uint64_t>(i);
        take_queued(p, tick);
        p.sim.step(
            blown(veto(p.intent, policy_of(p, rules_at(tick))), p, p.sim.state().position, tick),
            dt);
      }
    } else if (p.local) {
      // Client prediction: predict the local avatar one quantum at a time, tagging
      // each with its tick so reconcile can replay the right suffix.
      for (int i = 0; i < steps; ++i) {
        const std::uint64_t tick = f.step.first_tick + 1 + static_cast<std::uint64_t>(i);
        if (p.vehicle) { // driving: the vehicle's step
          vehicle_step(p, p.intent, tick);
          continue;
        }
        p.render_prev = p.predicted.state();
        p.have_render_prev = true;
        p.predicted.predict(tick,
                            blown(veto(p.intent, policy_of(p, rules_at(tick))), p,
                                  p.predicted.state().position, tick),
                            dt);
      }
    }
    // Peers integrate nothing: they are driven by apply_authoritative samples.
  }
}

bool holon::hold_entity(std::uint64_t id, const std::array<double, 3> &size,
                        const cvc::physics::body_state &at, double mass) {
  if (_role != holon_role::client || !_world)
    return false;
  for (double d : size)
    if (!std::isfinite(d) || d <= 0.0)
      return false;
  held &e = _held[id];
  e.half_extents = cvc::physics::vec3{0.5 * size[0], 0.5 * size[1], 0.5 * size[2]};
  e.at = at;
  e.steps = 0;
  e.mass = std::isfinite(mass) && mass > 0.0 ? mass : 0.0;
  _world->hold_obstacle(id, e.half_extents, cvc::physics::pose{at.position, at.rotation});
  return true;
}

void holon::release_entity(std::uint64_t id) {
  if (_held.erase(id) && _world)
    _world->remove_obstacle(id);
}

std::vector<std::uint64_t> holon::held_entities() const {
  std::vector<std::uint64_t> ids;
  for (const auto &kv : _held)
    ids.push_back(kv.first);
  return ids;
}

bool holon::held_entity_state(std::uint64_t id, cvc::physics::body_state &out) const {
  if (!_held.count(id) || !_world || !_world->has_obstacle(id))
    return false;
  out = _world->obstacle_state(id);
  return true;
}

bool holon::predict_vehicle(const std::string &pid, const kinematic_drive &drive) {
  if (_role != holon_role::client || !drive.valid())
    return false;
  const auto it = _participants.find(pid);
  if (it == _participants.end() || !it->second.local)
    return false;
  participant &p = it->second;
  if (p.vehicle && !p.vdyn && p.vdrive == drive)
    return true;
  // Other numbers (a navigator built again): on from where it is. New: where it stands until its
  // first sample places it.
  p.vnow = kinematic_vehicle_at(drive, state(pid), _clock.tick(), _clock.fixed_dt());
  p.vprev = p.vnow;
  p.vehicle = true;
  p.vdrive = drive;
  p.vdyn.reset();
  p.vlog.clear();
  if (_world && _world->has_avatar(pid))
    _world->remove_avatar(pid); // its person is out of the world while it drives
  return true;
}

bool holon::predict_vehicle(const std::string &pid, const dynamic_drive &drive) {
  if (_role != holon_role::client || !drive.valid())
    return false;
  const auto it = _participants.find(pid);
  if (it == _participants.end() || !it->second.local)
    return false;
  participant &p = it->second;
  if (p.vehicle && p.vdyn && p.vdyn->drive() == drive)
    return true;
  std::shared_ptr<dynamic_vehicle_model> model;
  try {
    // A jolt vehicle's or a boat's statics, water and gravity (OW5i, OW5j).
    const jolt_vehicle_world jw = jolt_world();
    model = std::make_shared<dynamic_vehicle_model>(drive, _clock.fixed_dt(), _vground, &jw);
  } catch (const std::exception &) {
    return false; // a preset this build does not know, Jolt not in it, a boat without water
  }
  // As the kinematic plant's: on from where it is, or where it stands until a sample places it.
  const cvc::physics::body_state now = state(pid);
  const bool was = p.vehicle && p.vdyn;
  p.dnow = model->at(now, _clock.tick(), was ? &p.dnow : nullptr);
  p.dprev = p.dnow;
  p.vehicle = true;
  p.vdyn = std::move(model);
  p.vlog.clear();
  if (_world && _world->has_avatar(pid))
    _world->remove_avatar(pid);
  return true;
}

void holon::set_vehicle_ground(std::function<double(double, double)> ground,
                               std::uint64_t revision) {
  if (revision == _vground_rev)
    return;
  _vground = std::move(ground);
  _vground_rev = revision;
  // Each model on the new ground, its vehicle's state kept (a dynamic4w model's heights are from
  // the relay's datum on any ground).
  for (auto &[pid, p] : _participants) {
    if (!p.vdyn || p.vdyn->jolt()) // a jolt vehicle or a boat goes on the statics
      continue;
    try {
      // With the statics and the room it meets (OW5p), its world placed where it is.
      const jolt_vehicle_world jw = jolt_world();
      auto model = std::make_shared<dynamic_vehicle_model>(p.vdyn->drive(), _clock.fixed_dt(),
                                                           _vground, &jw);
      if (model->meets_world()) {
        p.dnow = model->at(dynamic_vehicle_state(p.dnow), _clock.tick(), &p.dnow);
        p.dprev = p.dnow;
        p.vlog.clear();
      }
      p.vdyn = std::move(model);
    } catch (const std::exception &) {
    }
  }
}

bool holon::predicts_vehicle(const std::string &pid) const {
  const auto it = _participants.find(pid);
  return it != _participants.end() && it->second.vehicle;
}

bool holon::predicted_vehicle(const std::string &pid, kinematic_vehicle &out) const {
  const auto it = _participants.find(pid);
  if (it == _participants.end() || !it->second.vehicle || it->second.vdyn)
    return false;
  out = it->second.vnow;
  return true;
}

bool holon::predicted_vehicle(const std::string &pid, dynamic_vehicle &out) const {
  const auto it = _participants.find(pid);
  if (it == _participants.end() || !it->second.vehicle || !it->second.vdyn)
    return false;
  out = it->second.dnow;
  return true;
}

cvc::physics::body_state holon::vehicle_body(const participant &p, bool before) {
  if (p.vdyn)
    return dynamic_vehicle_state(before ? p.dprev : p.dnow);
  return kinematic_vehicle_state(before ? p.vprev : p.vnow);
}

namespace {
// The vehicle one step at TICK on IN, as the relay's world runs it: the step, then the command
// the navigator's next tick takes (WorldVehicles' kinematic plant; holon::scene_step's drive).
void step_vehicle(kinematic_vehicle &v, const kinematic_drive &k, const avatar_intent &in,
                  std::uint64_t tick, double dt) {
  kinematic_vehicle_step(v, k, tick, dt);
  holon::drive_envelope env;
  env.max_steer = k.max_steer;
  env.max_accel = k.max_accel;
  env.max_decel = k.max_decel;
  const double yaw = v.box[3];
  const double speed = v.vx * std::cos(yaw) + v.vy * std::sin(yaw);
  const holon::drive_cmd c =
      holon::drive_command(in, env, speed, static_cast<double>(k.tick_steps) * dt);
  v.steer_cmd = c.steer;
  v.accel_cmd = c.accel;
}

// The command a driver's drive axes give the dynamic plant's vehicle V for the navigator's next
// tick, as holon::scene_step's drive gives it on the relay: from its box's speed along its yaw.
void command_vehicle(dynamic_vehicle &v, const dynamic_drive &k, const avatar_intent &in,
                     double dt) {
  holon::drive_envelope env;
  env.max_steer = k.max_steer;
  env.max_accel = k.max_accel;
  env.max_decel = k.max_decel;
  const double speed = v.vx * std::cos(v.box[3]) + v.vy * std::sin(v.box[3]);
  const holon::drive_cmd c =
      holon::drive_command(in, env, speed, static_cast<double>(k.tick_steps) * dt);
  v.steer_cmd = c.steer;
  v.accel_cmd = c.accel;
}

// The dynamic plant's vehicle one step at TICK on IN: its model's step, then the next command.
void step_vehicle(dynamic_vehicle &v, dynamic_vehicle_model &m, const avatar_intent &in,
                  std::uint64_t tick) {
  m.step(v, tick);
  command_vehicle(v, m.drive(), in, m.fixed_dt());
}
} // namespace

void holon::vehicle_step(participant &p, const avatar_intent &in, std::uint64_t tick) {
  if (!p.vehicle_placed)
    return; // nothing to run until a sample places it
  participant::vlogged e;
  if (p.vdyn) {
    p.dprev = p.dnow;
    // A jolt vehicle or a boat meets the room's vehicles as the client shows them (OW5o), and so
    // does a dynamic plant's (OW5p): their boxes in its model's world. Without room for them (a
    // dynamic plant's model made without a world has none), the model again with room, the
    // vehicle where it is (as a change of statics does).
    {
      const std::vector<vehicle_obstacle> obstacles = held_obstacles();
      if (!p.vdyn->hold_obstacles(p.dnow, obstacles)) {
        try {
          const jolt_vehicle_world jw = jolt_world();
          auto model = std::make_shared<dynamic_vehicle_model>(p.vdyn->drive(), _clock.fixed_dt(),
                                                               _vground, &jw);
          p.dnow = model->at(dynamic_vehicle_state(p.dnow), tick - 1,
                             p.vdyn->jolt() ? nullptr : &p.dnow);
          p.dprev = p.dnow;
          p.vlog.clear();
          p.vdyn = std::move(model);
          ++_vehicle_rebuilds;
          p.vdyn->hold_obstacles(p.dnow, obstacles);
        } catch (const std::exception &) {
        }
      }
    }
    step_vehicle(p.dnow, *p.vdyn, in, tick);
    e.dafter = p.dnow;
  } else {
    p.vprev = p.vnow;
    step_vehicle(p.vnow, p.vdrive, in, tick, _clock.fixed_dt());
    e.after = p.vnow;
  }
  e.tick = tick;
  e.in = in;
  p.vlog.push_back(e);
  if (p.vlog.size() > predicted_avatar::kMaxLog)
    p.vlog.pop_front();
}

bool holon::moves_as_predicted(double yaw, double vx, double vy,
                               const cvc::physics::body_state &auth) const {
  const cvc::physics::quat &q = auth.rotation;
  const double auth_yaw =
      std::atan2(2.0 * (q.w * q.z + q.x * q.y), 1.0 - 2.0 * (q.y * q.y + q.z * q.z));
  if (std::fabs(std::remainder(yaw - auth_yaw, 2.0 * 3.14159265358979323846)) >
      _cfg.reconcile_yaw_tol)
    return false;
  const double dvx = vx - auth.linear_velocity.x, dvy = vy - auth.linear_velocity.y;
  return dvx * dvx + dvy * dvy <= _cfg.reconcile_speed_tol * _cfg.reconcile_speed_tol;
}

void holon::vehicle_reconcile(participant &p, const cvc::physics::body_state &auth,
                              std::uint64_t server_tick, std::optional<double> steer) {
  if (p.acked && server_tick <= p.last_acked)
    return;
  p.acked = true;
  p.last_acked = server_tick;
  if (p.vdyn) {
    dynamic_reconcile(p, auth, server_tick, steer);
    return;
  }
  const double dt = _clock.fixed_dt();
  const double tol2 = _cfg.reconcile_tol * _cfg.reconcile_tol;
  // The input in force at the sample's tick: its command is the one the next navigator tick takes.
  avatar_intent at = p.intent;
  for (const participant::vlogged &e : p.vlog)
    if (e.tick == server_tick) {
      const double dx = e.after.box[0] - auth.position.x, dy = e.after.box[1] - auth.position.y;
      if (dx * dx + dy * dy <= tol2 &&
          moves_as_predicted(e.after.box[3], e.after.vx, e.after.vy, auth)) {
        while (!p.vlog.empty() && p.vlog.front().tick <= server_tick)
          p.vlog.pop_front();
        return;
      }
      at = e.in;
      break;
    }
  const cvc::physics::vec3 before = kinematic_vehicle_state(p.vnow).position;
  // From the sample, with the command it left for the next tick...
  kinematic_vehicle v = kinematic_vehicle_at(p.vdrive, auth, server_tick, dt);
  {
    drive_envelope env;
    env.max_steer = p.vdrive.max_steer;
    env.max_accel = p.vdrive.max_accel;
    env.max_decel = p.vdrive.max_decel;
    const double speed = v.vx * std::cos(v.box[3]) + v.vy * std::sin(v.box[3]);
    const drive_cmd c =
        drive_command(at, env, speed, static_cast<double>(p.vdrive.tick_steps) * dt);
    v.steer_cmd = c.steer;
    v.accel_cmd = c.accel;
  }
  while (!p.vlog.empty() && p.vlog.front().tick <= server_tick)
    p.vlog.pop_front();
  if (!p.vehicle_placed) {
    // ...placed for the first time: on to now on the input in force, logged.
    p.vehicle_placed = true;
    p.vlog.clear();
    p.vnow = p.vprev = v;
    for (std::uint64_t t = server_tick + 1; t <= _clock.tick(); ++t)
      vehicle_step(p, p.intent, t);
    return;
  }
  // ...then the inputs since, again.
  kinematic_vehicle prev = v;
  for (participant::vlogged &e : p.vlog) {
    prev = v;
    step_vehicle(v, p.vdrive, e.in, e.tick, dt);
    e.after = v;
  }
  p.vnow = v;
  p.vprev = prev;
  const cvc::physics::vec3 d = kinematic_vehicle_state(p.vnow).position - before;
  p.correction = p.correction + d;
}

void holon::dynamic_reconcile(participant &p, const cvc::physics::body_state &auth,
                              std::uint64_t server_tick, std::optional<double> steer) {
  const double tol2 = _cfg.reconcile_tol * _cfg.reconcile_tol;
  dynamic_vehicle_model &m = *p.vdyn;
  // The input in force at the sample's tick, and the model as predicted for it: what the pose
  // stream does not carry (the driver; the spin and the steering from a relay before OW5n) comes
  // from there.
  avatar_intent at = p.intent;
  const dynamic_vehicle *like = p.vehicle_placed ? &p.dnow : nullptr;
  for (const participant::vlogged &e : p.vlog)
    if (e.tick == server_tick) {
      const double dx = e.dafter.box[0] - auth.position.x, dy = e.dafter.box[1] - auth.position.y;
      if (dx * dx + dy * dy <= tol2 &&
          moves_as_predicted(e.dafter.box[3], e.dafter.vx, e.dafter.vy, auth)) {
        while (!p.vlog.empty() && p.vlog.front().tick <= server_tick)
          p.vlog.pop_front();
        return;
      }
      at = e.in;
      like = &e.dafter;
      break;
    }
  const cvc::physics::vec3 before = dynamic_vehicle_state(p.dnow).position;
  // From the sample, with the command it left for the next tick...
  dynamic_vehicle v = m.at(auth, server_tick, like, steer);
  command_vehicle(v, m.drive(), at, m.fixed_dt());
  while (!p.vlog.empty() && p.vlog.front().tick <= server_tick)
    p.vlog.pop_front();
  if (!p.vehicle_placed) {
    // ...placed for the first time: on to now on the input in force, logged.
    p.vehicle_placed = true;
    p.vlog.clear();
    p.dnow = p.dprev = v;
    for (std::uint64_t t = server_tick + 1; t <= _clock.tick(); ++t)
      vehicle_step(p, p.intent, t);
    return;
  }
  // ...then the inputs since, again.
  dynamic_vehicle prev = v;
  for (participant::vlogged &e : p.vlog) {
    prev = v;
    step_vehicle(v, m, e.in, e.tick);
    e.dafter = v;
  }
  p.dnow = v;
  p.dprev = prev;
  const cvc::physics::vec3 d = dynamic_vehicle_state(p.dnow).position - before;
  p.correction = p.correction + d;
}

void holon::on_present(const cvc::clock_driver::clock_frame &f) {
  _alpha = f.alpha;
  if (_role != holon_role::client)
    return;
  // The peers' clock: wall time, at the rate the server's clock runs (its configured scale; this
  // replica's own clock is slewed and re-aligned toward its lead, which a peer must not see).
  const double frame_ticks =
      f.wall_dt > 0.0 && f.fixed_dt > 0.0 ? f.wall_dt * _cfg.clock.scale / f.fixed_dt : 0.0;
  _peer_clock += frame_ticks;
  for (auto &kv : _participants)
    if (!kv.second.local && kv.second.have_sample)
      present_peer(kv.second, frame_ticks);
}

void holon::advance(double wall_dt) { _driver.advance(wall_dt); }

cvc::physics::body_state holon::state(const std::string &pid) const {
  const participant &p = _participants.at(pid);
  if (p.drives != 0)
    return p.ride; // driving: where its vehicle is
  if (p.vehicle)
    return vehicle_body(p); // driving, predicted
  if (_world && !_arena && (_role == holon_role::server || p.local))
    return _world->state(pid);
  if (_role == holon_role::server)
    return p.sim.state();
  if (p.local)
    return p.predicted.state();
  return p.newest;
}

double holon::steer(const std::string &pid) const {
  const participant &p = _participants.at(pid);
  return p.drives != 0 ? p.ride_steer : 0.0;
}

cvc::physics::pose holon::display_pose(const std::string &pid) const {
  const participant &p = _participants.at(pid);
  if (p.drives != 0)
    return cvc::physics::pose{p.ride.position, p.ride.rotation};
  if (p.vehicle) // driving, predicted: between its last two quanta
    return interpolate_peer(vehicle_body(p, true), vehicle_body(p), _alpha);
  // The client's own avatar: between its last two quanta, by the frame's alpha.
  if (_role == holon_role::client && p.local && p.have_render_prev)
    return interpolate_peer(p.render_prev, _world ? _world->state(pid) : p.predicted.state(),
                            _alpha);
  if (_world && !_arena && (_role == holon_role::server || p.local)) {
    const cvc::physics::body_state s = _world->state(pid);
    return cvc::physics::pose{s.position, s.rotation};
  }
  if (_role == holon_role::server) {
    const cvc::physics::body_state &s = p.sim.state();
    return cvc::physics::pose{s.position, s.rotation};
  }
  if (p.local) {
    const cvc::physics::body_state &s = p.predicted.state();
    return cvc::physics::pose{s.position, s.rotation};
  }
  // Peer: where this frame's playout put it (present_peer); before its first frame, its first
  // sample (or the pose it was added with).
  if (p.have_shown)
    return p.shown;
  if (p.have_sample)
    return cvc::physics::pose{p.samples.front().s.position, p.samples.front().s.rotation};
  return cvc::physics::pose{p.newest.position, p.newest.rotation};
}

holon::prediction_stats holon::prediction(const std::string &pid) const {
  const auto it = _participants.find(pid);
  return it == _participants.end() ? prediction_stats{} : it->second.pstats;
}

void holon::reset_prediction(const std::string &pid) {
  if (auto it = _participants.find(pid); it != _participants.end())
    it->second.pstats = prediction_stats{};
}

cvc::physics::vec3 holon::take_correction(const std::string &pid) {
  auto it = _participants.find(pid);
  if (it == _participants.end())
    return cvc::physics::vec3{0.0, 0.0, 0.0};
  const cvc::physics::vec3 c = it->second.correction;
  it->second.correction = cvc::physics::vec3{0.0, 0.0, 0.0};
  return c;
}

} // namespace ariadne
} // namespace cvc

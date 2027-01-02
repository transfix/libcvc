/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The world half of a scene, with no renderer (scene_world.h). The body rules were cvcGL's
// realize_physics; cvcGL now builds its world here too.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/bind.h>
#include <cvc/ariadne/data.h>
#include <cvc/ariadne/scene.h>
#include <cvc/ariadne/scene_boat.h>
#include <cvc/ariadne/scene_generated_world.h>
#include <cvc/ariadne/scene_geometry.h>
#include <cvc/ariadne/scene_water.h>
#include <cvc/ariadne/scene_weather.h> // WeatherFriction: the rain's friction
#include <cvc/ariadne/scene_wind.h>
#include <cvc/ariadne/scene_world.h>
#include <cvc/ariadne/world_people.h>
#include <cvc/ariadne/world_vehicles.h>
#include <cvc/core/app.h>
#include <cvc/core/clock_follower.h>
#include <cvc/core/sim_tick.h>
#include <cvc/core/world_clock_binding.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/height_field.h>
#include <cvc/nav/world_grid.h>
#include <cvc/physics/world.h>
#include <cvc/physics/world_geometry.h>
#include <cvc/state/state.h>
#include <cvc/state/state_key.h>
#include <cvc/volume/volume.h> // a data node's still water
#include <cvc/world/generated_world.h>
#include <cvc/world/world_geometry.h>
#include <deque>
#include <exception>
#include <limits>
#include <optional>
#include <set>
#include <sstream>
#include <thread>

namespace cvc {
namespace ariadne {

namespace ph = cvc::physics;

namespace {

// SH17d-8b an input of the physics world's (kPhysicsInputs) or the worlds' (kSceneWorldInputs),
// named at compile time: a pattern its list lacks does not compile. Each one's key below `under`.
consteval world_input_name physics_input(std::string_view pattern) {
  return world_input_name(kPhysicsInputs, pattern);
}
consteval world_input_name scene_world_input(std::string_view pattern) {
  return world_input_name(kSceneWorldInputs, pattern);
}

// ARIADNE_SPEC.md `body:` the pose a document gives a node's kinematic body: its leaves under
// <physics>.bodies.<node>.pose, in this order (node_pose_from).
constexpr world_input_name kNodePose[] = {
    physics_input("bodies.{node}.pose.x"),     physics_input("bodies.{node}.pose.y"),
    physics_input("bodies.{node}.pose.z"),     physics_input("bodies.{node}.pose.heading"),
    physics_input("bodies.{node}.pose.pitch"), physics_input("bodies.{node}.pose.roll"),
    physics_input("bodies.{node}.pose.t"),     physics_input("bodies.{node}.pose.matrix")};
constexpr std::size_t kNodePoseLeaves = std::size(kNodePose);
// m: a pose farther than this from where the body is drawn is taken at once, and pushes nothing
// (a pose entity's default, WorldVehicles::pose_jump).
constexpr double kNodePoseJump = 20.0;
std::string input_key(const std::string &under, const world_input_name &in) {
  return under + cvc::state::SEPARATOR + world_input_key(in);
}

void warn(std::vector<std::string> *w, const std::string &m) {
  if (w)
    w->push_back(m);
}

bool node_has_world(const SceneNode &n) {
  if ((n.body.present && n.source_data.empty()) || !n.world.empty())
    return true;
  for (const SceneNode &c : n.children)
    if (node_has_world(c))
      return true;
  return false;
}

void world_matrices(const SceneNode &n, const double parent[16],
                    std::map<const SceneNode *, std::array<double, 16>> &out) {
  double local[16], w[16];
  scene_node_local_matrix(n, local);
  multiply_matrix4(parent, local, w);
  std::array<double, 16> &dst = out[&n];
  std::copy(w, w + 16, dst.begin());
  for (const SceneNode &c : n.children)
    world_matrices(c, w, out);
}

// A rigid pose and per-axis scale from a node's world matrix (row-major 4x4): the translation, the
// rotation with each column's length divided out, and those lengths. `skewed` is set when the
// columns are not orthogonal (a non-uniform scale under a rotated parent), which a rigid body
// cannot follow.
void decompose(const double m[16], ph::vec3 &t, ph::quat &q, double scale[3], bool &skewed,
               bool &mirrored) {
  t = {m[3], m[7], m[11]};
  double r[3][3];
  for (int c = 0; c < 3; ++c) {
    const double s = std::sqrt(m[c] * m[c] + m[4 + c] * m[4 + c] + m[8 + c] * m[8 + c]);
    scale[c] = s;
    for (int k = 0; k < 3; ++k)
      r[k][c] = s > 0.0 ? m[4 * k + c] / s : (k == c ? 1.0 : 0.0);
  }
  const auto col_dot = [&](int a, int b) {
    return r[0][a] * r[0][b] + r[1][a] * r[1][b] + r[2][a] * r[2][b];
  };
  skewed = std::fabs(col_dot(0, 1)) > 1e-6 || std::fabs(col_dot(0, 2)) > 1e-6 ||
           std::fabs(col_dot(1, 2)) > 1e-6;
  const double det = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) -
                     r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
                     r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
  mirrored = det < 0.0;
  // Shepperd's method.
  const double tr = r[0][0] + r[1][1] + r[2][2];
  if (tr > 0.0) {
    const double s = std::sqrt(tr + 1.0) * 2.0;
    q = {0.25 * s, (r[2][1] - r[1][2]) / s, (r[0][2] - r[2][0]) / s, (r[1][0] - r[0][1]) / s};
  } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
    const double s = std::sqrt(1.0 + r[0][0] - r[1][1] - r[2][2]) * 2.0;
    q = {(r[2][1] - r[1][2]) / s, 0.25 * s, (r[0][1] + r[1][0]) / s, (r[0][2] + r[2][0]) / s};
  } else if (r[1][1] > r[2][2]) {
    const double s = std::sqrt(1.0 + r[1][1] - r[0][0] - r[2][2]) * 2.0;
    q = {(r[0][2] - r[2][0]) / s, (r[0][1] + r[1][0]) / s, 0.25 * s, (r[1][2] + r[2][1]) / s};
  } else {
    const double s = std::sqrt(1.0 + r[2][2] - r[0][0] - r[1][1]) * 2.0;
    q = {(r[1][0] - r[0][1]) / s, (r[0][2] + r[2][0]) / s, (r[1][2] + r[2][1]) / s, 0.25 * s};
  }
  const double n = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
  q = {q.w / n, q.x / n, q.y / n, q.z / n};
}

ph::vec3 rotate(const ph::quat &q, const ph::vec3 &v) {
  // v' = q v q*
  const double tx = 2 * (q.y * v.z - q.z * v.y), ty = 2 * (q.z * v.x - q.x * v.z),
               tz = 2 * (q.x * v.y - q.y * v.x);
  return {v.x + q.w * tx + (q.y * tz - q.z * ty), v.y + q.w * ty + (q.z * tx - q.x * tz),
          v.z + q.w * tz + (q.x * ty - q.y * tx)};
}

bool near_one(double s) { return std::fabs(s - 1.0) < 1e-6; }

// A rotation's heading, pitch and roll (R = Rz Ry Rx, as pose_quat makes it).
void angles_of(const ph::quat &q, entity_pose &p) {
  const double r00 = 1.0 - 2.0 * (q.y * q.y + q.z * q.z), r10 = 2.0 * (q.x * q.y + q.w * q.z);
  const double r20 = 2.0 * (q.x * q.z - q.w * q.y), r21 = 2.0 * (q.y * q.z + q.w * q.x);
  const double r22 = 1.0 - 2.0 * (q.x * q.x + q.y * q.y);
  p.pitch = std::asin(std::clamp(-r20, -1.0, 1.0));
  p.heading = std::atan2(r10, r00);
  p.roll = std::atan2(r21, r22);
}

// A number, the whole text of it: false for anything else.
bool pose_number(const std::string &t, double &out) {
  if (t.empty())
    return false;
  char *end = nullptr;
  const double x = std::strtod(t.c_str(), &end);
  if (end != t.c_str() + t.size())
    return false;
  out = x;
  return true;
}

// The pose a node's pose leaves say (kNodePose's order): `matrix`, 16 numbers row-major (its
// rotation and translation; a scale in it is divided out), when it is one; else x, y and z, all
// three needed, and the angles in rad, 0 when not given. `t` its time (s), when given. A value
// that is not a number counts as not given. False: no pose.
bool node_pose_from(const std::array<std::string, kNodePoseLeaves> &v, entity_pose &out) {
  entity_pose p;
  std::vector<double> m;
  std::string tok;
  bool numbers = !v[7].empty();
  for (const char ch : v[7] + " ") {
    if (ch == ',' || ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
      double x = 0.0;
      if (!tok.empty() && !pose_number(tok, x))
        numbers = false;
      else if (!tok.empty())
        m.push_back(x);
      tok.clear();
    } else {
      tok += ch;
    }
  }
  if (numbers && m.size() == 16) {
    ph::vec3 t;
    ph::quat q;
    double s[3];
    bool skewed = false, mirrored = false;
    decompose(m.data(), t, q, s, skewed, mirrored);
    p.x = t.x;
    p.y = t.y;
    p.z = t.z;
    angles_of(q, p);
  } else {
    if (!pose_number(v[0], p.x) || !pose_number(v[1], p.y) || !pose_number(v[2], p.z))
      return false;
    pose_number(v[3], p.heading);
    pose_number(v[4], p.pitch);
    pose_number(v[5], p.roll);
  }
  pose_number(v[6], p.time);
  if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
      !std::isfinite(p.heading) || !std::isfinite(p.pitch) || !std::isfinite(p.roll) ||
      std::isinf(p.time))
    return false;
  out = p;
  return true;
}

// 17 significant digits, as an ostream at precision(17) writes them (%g), without the stream.
std::string num(double v) {
  char buf[40];
  std::snprintf(buf, sizeof(buf), "%.17g", v);
  return buf;
}

bool is_identity(const std::array<double, 16> &m) {
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c)
      if (std::fabs(m[4 * r + c] - (r == c ? 1.0 : 0.0)) > 1e-12)
        return false;
  return true;
}

// What a data node's body: collides with, from the dataset at `store`: its source: { item }, else
// the first of its world, geometry and terrain it has (a volume has no body). Null when it has
// none of those.
std::shared_ptr<const cvc::world::world_geometry> dataset_colliders(cvc::state &root,
                                                                    const std::string &store,
                                                                    const std::string &item_key,
                                                                    const std::string &node) {
  const std::vector<std::string> keys =
      item_key.empty() ? std::vector<std::string>{"world", "geometry", "terrain", "volume"}
                       : std::vector<std::string>{item_key};
  boost::any obj;
  for (const std::string &k : keys)
    if (cvc::state *s = root.findDescendant(store + cvc::state::SEPARATOR + k)) {
      obj = s->data();
      if (!obj.empty())
        break;
    }
  using world_ptr = std::shared_ptr<const cvc::world::world_geometry>;
  using geometry_ptr = std::shared_ptr<const cvc::geometry>;
  using field_ptr = std::shared_ptr<const cvc::height_field>;
  if (const world_ptr *w = boost::any_cast<world_ptr>(&obj))
    return *w;
  cvc::world::geometry_item item;
  item.name = node;
  if (const field_ptr *f = boost::any_cast<field_ptr>(&obj))
    item.geometry = *f;
  else if (const geometry_ptr *g = boost::any_cast<geometry_ptr>(&obj))
    item.geometry = *g;
  else
    return nullptr;
  auto out = std::make_shared<cvc::world::world_geometry>();
  out->add(std::move(item));
  return out;
}

// A data node's dataset, as the node names it: <prefix>.data.<name>, or an absolute state path.
std::string data_path(const std::string &bind_prefix, const SceneNode &n) {
  return resolve_bind(bind_prefix, n.source_data[0] == '/'
                                       ? n.source_data
                                       : std::string(kDataRoot) + "." + n.source_data);
}

// The still water over a world's terrain at `level` (ARIADNE_WORLDS 18.8): w with a fluid field
// named "water" (1000 kg/m^3) over the terrain's extent, from 1 m under its lowest ground (a wheel
// on the deepest bed is in it) up to the level, inertial so its damping holds only heave (a wading
// vehicle still drives through it; transfix/libcvc#1348). w itself when no ground is under the
// level, it has no terrain, or it has water already.
std::shared_ptr<const cvc::world::world_geometry>
with_still_water(cvc::app &app, std::shared_ptr<const cvc::world::world_geometry> w, double level) {
  if (!w || !std::isfinite(level) || w->find_volume("water") || w->find("water"))
    return w;
  const std::shared_ptr<const cvc::height_field> t = w->terrain();
  if (!t)
    return w;
  double lowest = level;
  for (const float z : t->heights())
    lowest = std::min(lowest, static_cast<double>(z));
  if (!(lowest < level))
    return w;
  auto box = std::make_shared<cvc::volume>(
      app, cvc::dimension(2, 2, 2), cvc::Float,
      cvc::bounding_box(t->x0(), t->y0(), lowest - 1.0, t->max_x(), t->max_y(), level));
  box->fill(1000.0); // kg/m^3
  cvc::world::volume_item water;
  water.name = "water";
  water.field.kind = ph::field_kind::fluid;
  water.field.volume = box;
  water.field.drag_coefficient = 1.0;
  water.field.damping = 1.0e4;
  water.field.inertial = true;
  auto out = std::make_shared<cvc::world::world_geometry>(*w);
  out->add_volume(std::move(water));
  return out;
}

// A node's region: [min_x, min_y, max_x, max_y] in world metres (ARIADNE_WORLDS 18.8), the cut its
// dataset's world takes before the physics and the navigator see it. None when it has no region:
// (or a bad one, which warns).
std::optional<cvc::world::world_rect> node_region(const SceneNode &n,
                                                  std::vector<std::string> *warnings) {
  const Value *v = n.props.find("region");
  if (!v)
    return std::nullopt;
  if (v->is_seq() && v->items.size() == 4) {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    cvc::world::world_rect r;
    r.min_x = v->items[0].as_double(nan);
    r.min_y = v->items[1].as_double(nan);
    r.max_x = v->items[2].as_double(nan);
    r.max_y = v->items[3].as_double(nan);
    if (r.valid())
      return r;
  }
  warn(warnings, "ari: scene node '" + n.id +
                     "': region: is [min_x, min_y, max_x, max_y], each max past its min; ignored");
  return std::nullopt;
}

const char *const kDataNeedsPhysics =
    "body: needs the scene's physics: block for a dataset's bodies";

} // namespace

bool scene_has_world(const Scene &scene) {
  if (scene.physics.present || scene.world.present)
    return true;
  for (const SceneNode &n : scene.nodes)
    if (node_has_world(n))
      return true;
  return false;
}

void scene_world_matrices(const Scene &scene,
                          std::map<const SceneNode *, std::array<double, 16>> &out) {
  double identity[16];
  for (int k = 0; k < 16; ++k)
    identity[k] = (k % 5 == 0) ? 1.0 : 0.0;
  for (const SceneNode &n : scene.nodes)
    world_matrices(n, identity, out);
}

cvc::world_clock_keys scene_clock_keys(const SceneClock &clock) {
  cvc::world_clock_keys k;
  const std::pair<const std::string *, std::string> named[] = {{&clock.speed_key, ".speed"},
                                                               {&clock.paused_key, ".paused"},
                                                               {&clock.time_key, ".time"},
                                                               {&clock.tick_key, ".tick"}};
  for (const auto &n : named) {
    const std::string &key = *n.first;
    const std::string &leaf = n.second;
    if (key.size() > leaf.size() && key.compare(key.size() - leaf.size(), leaf.size(), leaf) == 0) {
      k = cvc::world_clock_keys::under(key.substr(0, key.size() - leaf.size()));
      break;
    }
  }
  k.speed = clock.speed_key;
  k.paused = clock.paused_key;
  k.time = clock.time_key;
  k.tick = clock.tick_key;
  return k;
}

// ── SceneClockDriver ─────────────────────────────────────────────────────────────────────────────

struct SceneClockDriver::impl {
  impl(cvc::app &a, const SceneClock &c, cvc::world_clock *w) : app(a), clock(c), own(w) {}
  cvc::app &app;
  SceneClock clock;
  cvc::world_clock *own;                             // the clock it drives; null: app.world_clock()
  std::unique_ptr<cvc::world_clock_binding> binding; // made by the first drive()
  std::chrono::steady_clock::time_point last{};
  bool primed = false;
};

SceneClockDriver::SceneClockDriver(cvc::app &app, const SceneClock &resolved,
                                   cvc::world_clock *clock)
    : _impl(std::make_unique<impl>(app, resolved, clock)) {}
SceneClockDriver::~SceneClockDriver() = default;

cvc::world_clock::step_result SceneClockDriver::drive(double wall_dt) {
  impl &d = *_impl;
  if (!d.binding) {
    cvc::world_clock &wc = d.own ? *d.own : d.app.world_clock();
    // The declared initial rate and pause go on the clock before the binding exists: the binding
    // seeds every still-unset key from the clock, so a sim_transport widget shows them on frame 0,
    // and they stand for good on a lane the scene left unbound (an empty key).
    wc.set_scale(d.clock.scale);
    if (d.clock.paused)
      wc.set_mode(cvc::world_clock::mode::paused);
    else if (wc.current_mode() == cvc::world_clock::mode::paused)
      wc.set_mode(cvc::world_clock::mode::live);
    // The scene's max_lag is the catch-up one frame may run, at 1x and growing with the speed; a
    // world on a worker trails the clock by as much at most (world_worker::options::max_lag).
    if (d.clock.max_lag > 0.0) {
      wc.set_max_steps_per_advance(cvc::sim_catchup_quanta(d.clock.max_lag, wc.fixed_dt()));
      wc.set_cap_scales_with_rate(true);
    }
    d.binding = std::make_unique<cvc::world_clock_binding>(d.app, wc, scene_clock_keys(d.clock));
  }
  // Wall delta: a caller's fixed dt (deterministic capture, a test) when non-negative, else the
  // real time since the last drive (no crawl under a slow frame rate).
  double dt = wall_dt;
  if (dt < 0.0) {
    const auto now = std::chrono::steady_clock::now();
    dt = d.primed ? std::chrono::duration<double>(now - d.last).count() : 0.0;
    d.last = now;
    d.primed = true;
  }
  // pull (speed / paused / mode / lockstep / step requests), advance, push (time, tick, ...).
  return d.binding->drive(dt);
}

cvc::world_clock::step_result SceneClockDriver::hold() {
  impl &d = *_impl;
  d.last = std::chrono::steady_clock::now(); // what passed until now is not booked
  d.primed = true;
  return drive(0.0);
}

// ── SceneWorld ───────────────────────────────────────────────────────────────────────────────────

struct SceneWorld::impl {
  cvc::app *app = nullptr;
  cvc::world_clock *clock = nullptr; // the clock it steps on (build); null: app->world_clock()
  std::unique_ptr<ph::world> world;
  std::vector<SceneWorldBody> bodies;
  // A tracked node's fields (its colliders' volumes: a water node's water), swapped with its
  // bodies, so a new revision does not leave the old field in the world.
  struct node_field {
    std::string node;
    ph::field_id id;
  };
  std::vector<node_field> node_fields;
  std::string stats; // "<stats_key>.stats", or empty
  std::optional<cvc::clock_follower> follower;
  ph::step_report last;
  // set_deferred: follow() steps, publish_due() syncs and publishes on the host's thread.
  bool deferred = false;
  std::function<void()> capture;   // after each step while deferred (a view's pose_tracker)
  std::function<void()> restarted; // at the end of a restart() while deferred
  std::uint64_t unpublished = 0;   // steps run while deferred since the last publish_due()

  // A node whose colliders come at run time: a generated world's, or a dataset's.
  struct tracked {
    std::string node;
    std::shared_ptr<SceneColliders> colliders;
    std::uint64_t applied = 0; // the revision its bodies are from (0: none yet)
    std::string item;          // a data node's source: { item }
    std::string data_path;     // a data node's dataset, or empty
    std::string target, rev;   // the store node and its rev last taken
    // The node's region: its dataset's world cut to it (crop_world_geometry), so the bodies, the
    // edge walls and the grid follow one cut.
    std::optional<cvc::world::world_rect> region;
    // A data node's water_level: (NaN: none): the still water over its ground, else its dataset's.
    double water_level = std::numeric_limits<double>::quiet_NaN();
    // A data node (not a generated_world node, whose water its own water node runs): its world
    // gets a still-water field at that level.
    bool still_water = false;
  };
  std::vector<tracked> tracked_nodes;
  std::vector<std::unique_ptr<GeneratedWorldRuntime>> generated; // run here (from_scene)
  std::vector<std::unique_ptr<WaterRuntime>> waters;             // run here (from_scene)
  std::vector<std::string> warnings;                             // follow()'s syncs'

  // The scene's worlds (bind_worlds): each by name, its nodes and what each is, in the document's
  // order; the world on, the nodes of the others (their bodies out), and the keys.
  struct world_def {
    std::string name;
    std::vector<std::string> nodes, kinds;
  };
  std::vector<world_def> worlds;
  std::string world_key; // <prefix>.scene.world, or "" (no worlds)
  std::string on;
  std::set<std::string> off;
  double grid_cell = 0.0, grid_half = 0.0;
  std::uint64_t world_rev = 0;
  std::uint64_t ground_rev = 0; // ground_rev(): a switch, or a ground node's new bodies
  std::string on_sig;      // what the world on was made from at the last rev
  std::string refused;     // a source key's value that names no world, warned about once
  std::string enabled_key; // <stats_key>.enabled, or ""
  std::string hash_key;    // <stats_key>.hash, or "": "1" publishes the state hash
  std::deque<double> step_history;
  std::string step_history_text; // step_history as published: each step's ms formatted once
  // The keys published or read every frame, kept resolved (cvc::state_key): publish_stats' leaves
  // (made for `stats`), the enabled key and the world's source key.
  struct stat_keys {
    std::string base;
    cvc::state_key tick, time, step_ms, bodies, active, contacts, saturated, history, nodes,
        vehicles, hash, hash_on;
  };
  std::unique_ptr<stat_keys> stat;
  mutable cvc::state_key enabled, world_source;
  // The telemetry rate (`<stats>.telemetry_hz`, rate_key): the period of it the lines were last
  // written in, the world tick they were last written at in full (at the rate, or where the world
  // stopped), and the clock's time at the last follow (a clock held there: the world stopped).
  std::string rate_key;
  cvc::state_key rate_in;
  std::uint64_t telemetry_period = std::numeric_limits<std::uint64_t>::max();
  std::uint64_t telemetry_tick = std::numeric_limits<std::uint64_t>::max();
  double followed_at = std::numeric_limits<double>::quiet_NaN();
  double published_at = std::numeric_limits<double>::quiet_NaN(); // publish_due's host clock
  // Whether this frame's steps crossed into a new period of the telemetry rate (kSceneTelemetryHz
  // while the key is unset or not a number >= 0; 0: every frame): a period is
  // round(1 / (rate x fixed_dt)) steps, counted from tick 0, so the lines are written at the same
  // ticks at any frame rate.
  bool telemetry_due() {
    double hz = kSceneTelemetryHz;
    if (!rate_key.empty() && app) {
      if (rate_in.path() != rate_key || rate_in.context() != app)
        rate_in = cvc::state_key(*app, rate_key);
      if (cvc::state *k = rate_in.find()) {
        const std::string v = k->value();
        char *end = nullptr;
        const double x = v.empty() ? -1.0 : std::strtod(v.c_str(), &end);
        if (!v.empty() && end && *end == '\0' && std::isfinite(x) && x >= 0.0)
          hz = x;
      }
    }
    if (hz <= 0.0)
      return true;
    const double steps = std::round(1.0 / (hz * world->config().fixed_dt));
    const std::uint64_t every = steps >= 1.0 ? static_cast<std::uint64_t>(steps) : 1;
    const std::uint64_t period = world->tick() / every;
    if (period == telemetry_period)
      return false;
    telemetry_period = period;
    return true;
  }
  // The telemetry: what each frame that steps writes, and with `lines` the rest (the lines, at the
  // telemetry rate).
  void publish_stats(bool lines);
  stat_keys &stat_for(const std::string &base) {
    if (!stat || stat->base != base) {
      stat = std::make_unique<stat_keys>();
      stat->base = base;
      const auto leaf = [&](const char *l) { return cvc::state_key(*app, base + "." + l); };
      stat->tick = leaf("tick");
      stat->time = leaf("time");
      stat->step_ms = leaf("step_ms");
      stat->bodies = leaf("bodies");
      stat->active = leaf("active_bodies");
      stat->contacts = leaf("contact_events");
      stat->saturated = leaf("saturated");
      stat->history = leaf("step_ms_history");
      stat->nodes = leaf("nodes");
      stat->vehicles = leaf("vehicles");
      stat->hash = leaf("hash");
      stat->hash_on = cvc::state_key(*app, hash_key);
    }
    return *stat;
  }
  // The vehicles (bind_vehicles), on the grid `ground_grid` of the world on.
  std::unique_ptr<WorldVehicles> vehicles;
  std::shared_ptr<const cvc::nav::world_grid> ground_grid;
  bool ground_given = false;
  // The people (bind_people), on the same grid.
  std::unique_ptr<WorldPeople> people;
  // The scene's wind (bind_wind): its keys' root, the base its profile is over, the wind its field
  // was made for and the field (invalid: none in the world).
  bool wind_bound = false;
  std::string wind_prefix;
  double wind_base = 0.0;
  std::optional<SceneWind> wind_applied;
  ph::field_id wind_field;
  std::shared_ptr<const ph::flow_velocity> wind_flow;
  std::vector<std::uint64_t> storm_revs; // the weathers' revisions the field has (StormWindFlow)
  // The clock's time less the world's field time, from where the world anchored on the clock
  // (follow), and the one the storms' air was made with: the storms are the clock's.
  double clock_offset = 0.0, storm_offset = 0.0;
  // The kSceneWindFrontPeriod the sleeping bodies were last woken under the fronts in.
  std::uint64_t wake_period = std::numeric_limits<std::uint64_t>::max();
  bool warned_periods = false; // a follow ran over more than one period (warned once)
  // Whether the water's sea steps on the clock's periods: a scene wind and a weather node, whose
  // fronts move the wind on their own. Not whether a front blows now: weather.gust_front can turn
  // the fronts off or on mid-run, and the sea settling after them stays on the clock.
  bool clocked() const { return wind_applied.has_value() && !weathers.empty(); }
  // Bodies asleep under a storm's gust front wake (F6). The field step pushes only the bodies that
  // are awake, and the storms' air is a function of time that is never set again, so a front
  // arriving would leave a sleeping crate at rest. On the first step of each kSceneWindFrontPeriod
  // (counted in clock ticks, so at the same step at every frame rate), each moving body asleep
  // where a front blows (over kWakeFront) is woken (a zero force), before the step.
  static constexpr double kWakeFront = 0.5; // m/s
  void wake_in_fronts(std::uint64_t tick, double dt) {
    const auto *storm = dynamic_cast<const StormWindFlow *>(wind_flow.get());
    if (!storm || !wind_field.valid())
      return;
    const std::uint64_t p = tick / scene_clock_period_ticks(kSceneWindFrontPeriod, dt);
    if (p == wake_period)
      return;
    wake_period = p;
    const double t = world->field_time();
    for (const SceneWorldBody &b : bodies) {
      if (!b.moves)
        continue;
      const ph::body_state s = world->state(b.id);
      if (s.active)
        continue;
      double fx, fy;
      storm->front(s.position.x, s.position.y, t, fx, fy);
      if (fx * fx + fy * fy > kWakeFront * kWakeFront)
        world->add_force(b.id, {0.0, 0.0, 0.0});
    }
  }
  // A terrain node's field as its body has it (placed), and a node's own bodies' XY extent (min_x,
  // min_y, max_x, max_y): what grid() makes a terrain's or a flat ground's grid from.
  std::map<std::string, std::shared_ptr<const cvc::height_field>> fields;
  std::map<std::string, std::array<double, 4>> footprints;
  // A static node's height range (min_z, max_z), beside its footprint: what stands on a flat
  // ground (grid_of_world_on).
  std::map<std::string, std::array<double, 2>> heights;
  // A world's grid with what stands on its flat ground blocked, by world, while its ground's grid
  // (`base`) is the one it was made from.
  struct world_grid_cache {
    std::shared_ptr<const cvc::nav::world_grid> base, grid;
  };
  std::map<std::string, world_grid_cache> world_grids;

  const world_def *find_world(const std::string &name) const {
    for (const world_def &w : worlds)
      if (w.name == name)
        return &w;
    return nullptr;
  }
  // The ground the vehicles drive on: the bodies of the world on's nodes, as they are now.
  std::vector<ph::body_id> ground_bodies() const {
    std::vector<ph::body_id> out;
    if (const world_def *w = find_world(on))
      for (const std::string &node : w->nodes)
        for (const SceneWorldBody &b : bodies)
          if (b.node == node && b.ground)
            out.push_back(b.id);
    return out;
  }
  void remove_bodies_of(const std::string &node) {
    for (auto it = bodies.begin(); it != bodies.end();) {
      if (it->node == node) {
        world->remove_body(it->id);
        it = bodies.erase(it);
      } else {
        ++it;
      }
    }
  }
  // Node `node`'s bodies back in the world, as build() made them (a tracked node's: its colliders
  // as they are now).
  void add_bodies_of(const std::string &node, std::vector<std::string> *w) {
    for (tracked &t : tracked_nodes)
      if (t.node == node && t.colliders->revision > 0)
        apply(t, w);
    for (const entry &e : entries) {
      if (e.tracked >= 0 || e.body.node != node)
        continue;
      SceneWorldBody b = e.body;
      try {
        b.id = world->add_body(e.desc);
      } catch (const std::exception &ex) {
        warn(w, "ari: scene node '" + node + "': body: " + ex.what());
        continue;
      }
      bodies.push_back(b);
    }
  }
  bool stepping() const {
    if (enabled_key.empty() || !app)
      return true;
    if (enabled.path() != enabled_key || enabled.context() != app)
      enabled = cvc::state_key(*app, enabled_key);
    cvc::state *k = enabled.find();
    if (!k)
      return true;
    const std::string v = k->value();
    return !(v == "0" || v == "false");
  }

  // grid()'s last grid per node, and what it was made from.
  struct grid_cache {
    std::uint64_t revision = 0;
    double cell = 0.0, half = 0.0;
    double level = std::numeric_limits<double>::quiet_NaN(); // its water's (NaN: none)
    bool made = false; // made from these (grid null: it failed, and warned once)
    std::shared_ptr<const cvc::nav::world_grid> grid;
  };
  std::map<std::string, grid_cache> grids;
  // Each water node's ground node (its ground:), by the water node, and its level when a
  // renderer runs the node (bind_boats reads the props; from_scene's runtimes give theirs).
  std::map<std::string, std::string> water_ground;
  std::map<std::string, double> water_levels;
  // The boat nodes (bind_boats), and the ground of the water each floats on ("" for none).
  std::vector<std::unique_ptr<BoatRuntime>> boats;
  // The weather nodes' friction (bind_weather): the rain into the surfaces' friction, set inside
  // the physics step (follow) on the world clock's ticks.
  std::vector<std::unique_ptr<WeatherFriction>> weathers;
  std::string boat_ground(const BoatRuntime &b) const {
    const std::string &water = b.spec().water;
    if (!water.empty()) {
      const auto it = water_ground.find(water);
      return it == water_ground.end() ? std::string() : it->second;
    }
    return water_ground.empty() ? std::string() : water_ground.begin()->second;
  }
  // The still water over node `id`'s ground: a water node's level on it, else a generated world's
  // water level when it has bodies of water; NaN for none.
  double water_level_of(const std::string &id, const cvc::world::generated_world *gw) const {
    for (const auto &w : waters)
      if (const auto it = water_ground.find(w->node());
          it != water_ground.end() && it->second == id)
        return w->level();
    for (const auto &[water, ground] : water_ground) // a water node a renderer runs
      if (ground == id)
        if (const auto it = water_levels.find(water); it != water_levels.end())
          return it->second;
    for (const tracked &t : tracked_nodes) // a data node's: the level its still water has
      if (t.node == id && t.still_water)
        return dataset_water_level(t);
    if (gw && gw->water.wet_cells() > 0)
      return gw->water.params.level_m;
    return std::numeric_limits<double>::quiet_NaN();
  }

  // How the world was built, for restart(): its config, its materials in order, and each body in
  // the order build() made it (a node's own, or a tracked node's colliders: its index).
  ph::world_config cfg;
  double quanta_per_step = 1.0; // the clock's quanta in each physics step (cfg.fixed_dt's)
  std::vector<ph::material> materials;
  struct entry {
    int tracked = -1; // a tracked node's index, or -1 for a node's own body
    ph::body_desc desc;
    SceneWorldBody body;
  };
  std::vector<entry> entries;

  // ARIADNE_SPEC.md `body:` each node's kinematic body a document may pose: one for each such body
  // build() made on a node whose id is a key segment, when the world has a stats key.
  struct posed_node {
    std::string node;
    cvc::state_key pose; // <stats_key>.bodies.<node>.pose
    std::string seen;    // its leaves as last read
    pose_track track;    // the poses it was given (as its node's origin)
    entity_pose drawn;   // its node's pose at the end of the last step
    bool moving = false; // its body was moved over the last step (it has a velocity)
  };
  std::vector<posed_node> posed;
  void pose_nodes();

  // A water node's one field with a wake (field::wake, C5) is set in place: it keeps its id and the
  // wake its waves under the new sea. Without a wake a node's fields are made again, as always.
  bool set_in_place(tracked &t, std::vector<std::string> *w) {
    const cvc::world::world_geometry &g = *t.colliders->geometry;
    const cvc::world::volume_item *v = nullptr;
    int collide = 0;
    for (const cvc::world::volume_item &it : g.volumes())
      if (it.has(cvc::world::role_collide)) {
        v = &it;
        ++collide;
      }
    if (collide != 1 || !v->field.wake.on() || !g.items().empty())
      return false;
    for (const SceneWorldBody &b : bodies)
      if (b.node == t.node)
        return false;
    int had = 0;
    ph::field_id id;
    for (const node_field &f : node_fields)
      if (f.node == t.node) {
        id = f.id;
        ++had;
      }
    if (had != 1)
      return false;
    t.applied = t.colliders->revision;
    try {
      world->set_field(id, v->field);
    } catch (const std::exception &e) {
      warn(w, "ari: scene node '" + t.node + "': body: " + e.what());
    }
    return true;
  }

  // Swap node t's bodies for its colliders' current geometry.
  // A data node's dataset, when it is ready and new (its first load, a reload, a replacement, a
  // generated world's Regenerate): its colliders, a revision on. False when there is nothing new.
  bool take_dataset(tracked &t, std::vector<std::string> *warnings) {
    if (t.data_path.empty() || !app)
      return false;
    cvc::state &root = cvc::state::instance(*app);
    cvc::state *node = root.findThroughLinks(t.data_path);
    if (!node)
      return false;
    const std::string store = node->fullName();
    cvc::state *status = root.findDescendant(store + cvc::state::SEPARATOR + "status");
    if (!status || status->value() != "ready")
      return false;
    cvc::state *rev = root.findDescendant(store + cvc::state::SEPARATOR + "rev");
    const std::string r = rev ? rev->value() : std::string();
    if (store == t.target && r == t.rev)
      return false;
    t.target = store;
    t.rev = r;
    t.colliders->geometry = dataset_colliders(root, store, t.item, t.node);
    if (t.region && t.colliders->geometry)
      try {
        t.colliders->geometry = std::make_shared<const cvc::world::world_geometry>(
            cvc::world::crop_world_geometry(*t.colliders->geometry, *t.region));
      } catch (const std::exception &e) {
        warn(warnings,
             "ari: scene node '" + t.node + "': region: " + e.what() + "; the whole world is used");
      }
    // A data node's still water (its water_level:, else its dataset's), unless a water node runs
    // the water over it.
    if (t.still_water && !water_ground_of(t.node))
      t.colliders->geometry = with_still_water(*app, t.colliders->geometry, dataset_water_level(t));
    ++t.colliders->revision;
    return true;
  }

  // Whether a scene water node stands on node `id` (its ground:).
  bool water_ground_of(const std::string &id) const {
    for (const auto &[water, ground] : water_ground)
      if (ground == id)
        return true;
    return false;
  }

  // A data node's water level: its water_level:, else its dataset's (a version 2 bundle's
  // manifest, a made world's); NaN for none.
  double dataset_water_level(const tracked &t) const {
    if (std::isfinite(t.water_level))
      return t.water_level;
    if (app && !t.target.empty())
      if (cvc::state *s = cvc::state::instance(*app).findDescendant(
              t.target + cvc::state::SEPARATOR + "water_level");
          s && !s->value().empty()) {
        char *end = nullptr;
        const double level = std::strtod(s->value().c_str(), &end);
        if (end && *end == '\0' && std::isfinite(level))
          return level;
      }
    return std::numeric_limits<double>::quiet_NaN();
  }

  void apply(tracked &t, std::vector<std::string> *w) {
    if (t.colliders->geometry && set_in_place(t, w))
      return;
    if (!t.data_path.empty()) // a generated world's or a dataset's: the ground (a water has none)
      ++ground_rev;
    for (auto it = bodies.begin(); it != bodies.end();) {
      if (it->node == t.node) {
        world->remove_body(it->id);
        it = bodies.erase(it);
      } else {
        ++it;
      }
    }
    for (auto it = node_fields.begin(); it != node_fields.end();) {
      if (it->node == t.node) {
        world->remove_field(it->id);
        it = node_fields.erase(it);
      } else {
        ++it;
      }
    }
    t.applied = t.colliders->revision;
    if (!t.colliders->geometry)
      return;
    try {
      const ph::world_bodies made = ph::add_world_geometry(*world, *t.colliders->geometry);
      for (const auto &b : made.bodies) {
        SceneWorldBody body;
        body.node = t.node;
        body.id = b.second;
        body.moves = false;
        body.ground = false;
        for (const cvc::world::geometry_item &it : t.colliders->geometry->items())
          if (it.name == b.first && it.height_field())
            body.ground = true;
        body.body_from_visual = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        bodies.push_back(body);
      }
      for (const ph::body_id id : made.edges) { // the terrain's edge: the node's, not ground
        SceneWorldBody body;
        body.node = t.node;
        body.id = id;
        body.moves = false;
        body.ground = false;
        body.body_from_visual = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        bodies.push_back(body);
      }
      for (const auto &f : made.fields)
        node_fields.push_back({t.node, f.second});
    } catch (const std::exception &e) {
      warn(w, "ari: scene node '" + t.node + "': body: " + e.what());
    }
  }
};

SceneWorld::SceneWorld() : _impl(std::make_unique<impl>()) {}
SceneWorld::~SceneWorld() {
  // Its storms' front goes with it (the app may hold another scene next).
  if (_impl && _impl->app && _impl->wind_bound && !_impl->weathers.empty())
    write_scene_wind_front(*_impl->app, _impl->wind_prefix, 0.0, 0.0);
}

ph::world &SceneWorld::world() { return *_impl->world; }
const ph::world &SceneWorld::world() const { return *_impl->world; }
const std::vector<SceneWorldBody> &SceneWorld::bodies() const { return _impl->bodies; }

std::vector<ph::body_id> SceneWorld::ground_bodies() const { return _impl->ground_bodies(); }

ph::body_id SceneWorld::body(const std::string &id) const {
  for (const SceneWorldBody &b : _impl->bodies)
    if (b.node == id)
      return b.id;
  return ph::body_id{};
}

std::unique_ptr<SceneWorld> SceneWorld::build(
    cvc::app &app, const ScenePhysics &spec, const std::vector<SceneBodyInput> &bodies,
    const std::map<std::string, std::shared_ptr<const cvc::height_field>> &fields,
    const std::string &stats_key, std::vector<std::string> *warnings, cvc::world_clock *clock) {
  ph::world_config cfg;
  cfg.gravity = {spec.gravity[0], spec.gravity[1], spec.gravity[2]};
  const bool have_jolt = ph::backend_available(ph::backend::jolt);
  if (spec.backend == "null") {
    cfg.backend = ph::backend::null;
  } else if (spec.backend == "jolt" || spec.backend == "auto" || spec.backend.empty()) {
    cfg.backend = have_jolt ? ph::backend::jolt : ph::backend::null;
    if (!have_jolt)
      warn(warnings, "ari: physics: this build has no Jolt; bodies are placed but never move "
                     "(the null backend)");
  } else {
    cfg.backend = have_jolt ? ph::backend::jolt : ph::backend::null;
    warn(warnings, "ari: physics: backend '" + spec.backend +
                       "' is not auto, jolt or null; using " + ph::backend_name(cfg.backend));
  }
  // One physics step is a whole number of the clock's quanta (a clock follower needs that).
  const double quantum = (clock ? *clock : app.world_clock()).fixed_dt();
  double steps = 1.0;
  if (spec.fixed_dt > 0.0) {
    steps = std::max(1.0, std::round(spec.fixed_dt / quantum));
    if (std::fabs(steps * quantum - spec.fixed_dt) > 1e-9)
      warn(warnings, "ari: physics: fixed_dt " + std::to_string(spec.fixed_dt) +
                         " s is not a whole number of the clock's " + std::to_string(quantum) +
                         " s quanta; using " + std::to_string(steps * quantum) + " s");
  }
  cfg.fixed_dt = steps * quantum;
  // The fields' free-surface reads (a water node's floating bodies) on up to three workers
  // beside the stepping thread: the same values in the same order, so a run is the same.
  const unsigned hw = std::thread::hardware_concurrency();
  cfg.field_threads = hw > 1 ? static_cast<int>(std::min(3u, hw - 1)) : 0;
  // Jolt's own workers inside each step, wherever there are threads (as the swarm's plant host
  // has them): its vehicles' wheels and suspensions (step listeners, eight to a job), its
  // collisions and its islands run on them beside the stepping thread. A run is the same on any
  // number (Jolt is deterministic across them). Up to three natively; in a browser built with
  // threads, up to two, which its pre-spawned pthread pool has room for. A Jolt world only: the
  // null backend has no workers to give, and refuses a world that asks for them.
  if (cfg.backend == ph::backend::jolt) {
#if !defined(__EMSCRIPTEN__)
    cfg.threads = hw > 2 ? static_cast<int>(std::min(3u, hw - 2)) : 0;
#elif defined(__EMSCRIPTEN_PTHREADS__)
    cfg.threads = hw > 2 ? static_cast<int>(std::min(2u, hw - 2)) : 0;
#endif
  }

  std::unique_ptr<SceneWorld> out(new SceneWorld());
  out->_impl->app = &app;
  out->_impl->clock = clock;
  if (!stats_key.empty()) {
    out->_impl->stats = stats_key + ".stats";
    out->_impl->enabled_key = input_key(stats_key, physics_input("enabled"));
    out->_impl->hash_key = input_key(stats_key, physics_input("hash"));
    out->_impl->rate_key = input_key(stats_key, physics_input("telemetry_hz"));
    cvc::state &rate = cvc::state::instance(app)(out->_impl->rate_key);
    if (rate.value().empty())
      rate.value(num(kSceneTelemetryHz));
    cvc::state &enabled = cvc::state::instance(app)(out->_impl->enabled_key);
    if (enabled.value().empty())
      enabled.value("1");
  }
  try {
    out->_impl->world = std::make_unique<ph::world>(cfg);
    out->_impl->cfg = cfg;
    out->_impl->quanta_per_step = steps;
  } catch (const std::exception &e) {
    warn(warnings, std::string("ari: physics: ") + e.what());
    return nullptr;
  }
  ph::world &w = *out->_impl->world;

  std::map<std::string, ph::material_id> materials;
  for (const ScenePhysicsMaterial &m : spec.materials) {
    try {
      const ph::material made{m.name, static_cast<float>(m.friction),
                              static_cast<float>(m.restitution)};
      materials[m.name] = w.add_material(made);
      out->_impl->materials.push_back(made);
    } catch (const std::exception &e) {
      warn(warnings, "ari: physics: material '" + m.name + "': " + e.what());
    }
  }

  for (const SceneBodyInput &p : bodies) {
    const SceneNode &n = *p.spec;
    const SceneBody &b = n.body;
    const auto bad = [&](const std::string &m) {
      warn(warnings, "ari: scene node '" + n.id + "': body: " + m);
    };
    if (p.colliders || !p.data_path.empty()) {
      // Colliders made at run time: a generated world's now, a dataset's once it is ready (sync).
      if (!is_identity(p.world))
        bad("its colliders stay where they were made; the node's transform does not move them");
      if (!b.shape.empty() && b.shape != "auto")
        bad("shape '" + b.shape + "' is ignored: the body is the colliders the node makes");
      if (!b.motion.empty() && b.motion != "static")
        bad("its colliders are static");
      impl::tracked t;
      t.node = n.id;
      t.item = n.source_item;
      t.data_path = p.data_path;
      if (!p.data_path.empty()) {
        t.region = node_region(n, warnings);
        if (n.type != "generated_world") { // a generated world's water_level is its generator's
          t.water_level = n.props.num("water_level", t.water_level);
          t.still_water = true;
        }
      }
      t.colliders = p.colliders ? p.colliders : std::make_shared<SceneColliders>();
      out->_impl->tracked_nodes.push_back(std::move(t));
      impl::entry e;
      e.tracked = static_cast<int>(out->_impl->tracked_nodes.size()) - 1;
      out->_impl->entries.push_back(std::move(e));
      // A generated world's colliders now; a dataset's now too when it is already ready (a
      // generated world's, which its node put before the world was built), else at a sync.
      out->_impl->take_dataset(out->_impl->tracked_nodes.back(), warnings);
      if (out->_impl->tracked_nodes.back().colliders->revision > 0)
        out->_impl->apply(out->_impl->tracked_nodes.back(), warnings);
      continue;
    }
    if (!p.geometry) {
      bad("needs a geometry node; skipped");
      continue;
    }
    const cvc::geometry &geom = *p.geometry;

    ph::vec3 t;
    ph::quat q;
    double s[3];
    bool skewed = false, mirrored = false;
    decompose(p.world.data(), t, q, s, skewed, mirrored);
    if (skewed || mirrored)
      bad(std::string("the node's world transform is ") + (skewed ? "skewed" : "mirrored") +
          "; the body follows its rotation and per-axis scale only");

    std::string motion = b.motion.empty() ? (n.has_heightfield ? "static" : "dynamic") : b.motion;
    if (motion != "dynamic" && motion != "kinematic" && motion != "static") {
      bad("motion '" + motion + "' is not dynamic, kinematic or static; using dynamic");
      motion = "dynamic";
    }
    std::string shape = b.shape.empty() ? "auto" : b.shape;
    if (shape == "auto")
      shape = n.has_heightfield                ? "terrain"
              : n.source_primitive == "box"    ? "box"
              : n.source_primitive == "sphere" ? "sphere"
              : n.source_primitive == "plane"  ? "plane"
              : motion == "static"             ? "mesh"
                                               : "hull";

    ph::body_desc d;
    d.motion = motion == "static"      ? ph::motion_type::static_
               : motion == "kinematic" ? ph::motion_type::kinematic
                                       : ph::motion_type::dynamic;
    // The shape's centre in the node's (scaled) frame: the body sits there, and the node is drawn
    // at body pose x translate(-centre) x scale.
    ph::vec3 centre;
    const cvc::bounding_box e = geom.extents();
    const double half[3] = {0.5 * (e.maxx - e.minx) * s[0], 0.5 * (e.maxy - e.miny) * s[1],
                            0.5 * (e.maxz - e.minz) * s[2]};
    const ph::vec3 mid{0.5 * (e.minx + e.maxx) * s[0], 0.5 * (e.miny + e.maxy) * s[1],
                       0.5 * (e.minz + e.maxz) * s[2]};
    bool placed_by_grid = false;
    if (shape == "terrain") {
      auto it = fields.find(n.id);
      if (it == fields.end() || !it->second) {
        bad("shape 'terrain' needs a heightfield source; skipped");
        continue;
      }
      if (d.motion != ph::motion_type::static_)
        bad("a terrain is static; making it static");
      d.motion = ph::motion_type::static_;
      const bool rotated = std::fabs(std::fabs(q.w) - 1.0) > 1e-9;
      if (rotated || !near_one(s[0]) || !near_one(s[1]) || !near_one(s[2]))
        bad("a terrain collides unrotated and unscaled, at the node's position; draw it without "
            "rotation or scale so the ground you see is the ground bodies rest on");
      std::shared_ptr<const cvc::height_field> field = it->second;
      if (t.x != 0.0 || t.y != 0.0 || t.z != 0.0) {
        // The same grid moved to the node's position (the field itself stays the node's own).
        std::vector<float> h = field->heights();
        for (float &z : h)
          z += static_cast<float>(t.z);
        field = std::make_shared<cvc::height_field>(field->rows(), field->cols(), field->x0() + t.x,
                                                    field->y0() + t.y, field->dx(), field->dy(),
                                                    std::move(h), field->cell_materials());
      }
      d.shape = ph::terrain{field};
      out->_impl->fields[n.id] = field;
      placed_by_grid = true;
    } else if (shape == "box") {
      if (n.source_primitive == "box")
        d.shape = ph::box{
            {0.5 * n.box_size[0] * s[0], 0.5 * n.box_size[1] * s[1], 0.5 * n.box_size[2] * s[2]}};
      else {
        d.shape =
            ph::box{{std::max(half[0], 1e-3), std::max(half[1], 1e-3), std::max(half[2], 1e-3)}};
        centre = mid;
      }
    } else if (shape == "sphere") {
      if (!near_one(s[1] / s[0]) || !near_one(s[2] / s[0]))
        bad("a sphere scales uniformly; using the largest scale");
      const double smax = std::max(s[0], std::max(s[1], s[2]));
      if (n.source_primitive == "sphere") {
        d.shape = ph::sphere{n.sphere_radius * smax};
      } else {
        d.shape = ph::sphere{std::max({half[0], half[1], half[2], 1e-3})};
        centre = mid;
      }
    } else if (shape == "plane") {
      // A thin slab under the plane, its top face on the plane.
      const double thick = 0.05;
      d.shape = ph::box{{0.5 * n.plane_size * s[0], 0.5 * n.plane_size * s[1], thick}};
      centre = {0.0, 0.0, -thick};
    } else if (shape == "hull" || shape == "mesh") {
      if (shape == "mesh" && d.motion != ph::motion_type::static_) {
        bad("a mesh body is static; using its convex hull");
        shape = "hull";
      }
      if (shape == "hull") {
        ph::convex_hull h;
        for (const auto &pt : geom.const_points())
          h.points.push_back({pt[0] * s[0], pt[1] * s[1], pt[2] * s[2]});
        d.shape = std::move(h);
      } else {
        auto scaled = std::make_shared<cvc::geometry>(geom);
        if (!near_one(s[0]) || !near_one(s[1]) || !near_one(s[2]))
          for (auto &pt : scaled->points())
            pt = {pt[0] * s[0], pt[1] * s[1], pt[2] * s[2]};
        d.shape = ph::mesh{scaled};
      }
    } else {
      bad("shape '" + shape + "' is not auto, box, sphere, hull, mesh or terrain; skipped");
      continue;
    }

    if (!placed_by_grid) {
      d.position = t + rotate(q, centre);
      d.rotation = q;
    }
    d.mass = b.mass;
    d.density = b.density;
    if (!b.material.empty()) {
      auto mt = materials.find(b.material);
      if (mt != materials.end())
        d.material = mt->second;
      else
        bad("no physics material called '" + b.material + "'; using the default");
    }
    d.linear_velocity = {b.velocity[0], b.velocity[1], b.velocity[2]};
    d.angular_velocity = {b.angular_velocity[0], b.angular_velocity[1], b.angular_velocity[2]};
    if (b.has_linear_damping)
      d.linear_damping = b.linear_damping;
    if (b.has_angular_damping)
      d.angular_damping = b.angular_damping;

    ph::body_id id;
    try {
      id = w.add_body(d);
    } catch (const std::exception &ex) {
      bad(ex.what());
      continue;
    }
    SceneWorldBody made;
    made.node = n.id;
    made.id = id;
    made.moves = d.motion != ph::motion_type::static_;
    // body_from_visual = translate(-centre) x scale, row-major.
    made.body_from_visual = {s[0], 0, 0,    -centre.x, 0, s[1], 0, -centre.y,
                             0,    0, s[2], -centre.z, 0, 0,    0, 1};
    made.desc = std::make_shared<const ph::body_desc>(d);
    out->_impl->bodies.push_back(made);
    impl::entry ent;
    ent.desc = d;
    ent.body = made;
    out->_impl->entries.push_back(std::move(ent));
    // The node's footprint: its mesh's box, placed (a flat ground's grid covers it); and a static
    // one's height range (what stands on a flat ground blocks its grid).
    std::array<double, 4> &fp =
        out->_impl->footprints.emplace(n.id, std::array<double, 4>{1e300, 1e300, -1e300, -1e300})
            .first->second;
    std::array<double, 2> zr{1e300, -1e300};
    for (int k = 0; k < 8; ++k) {
      const double x = (k & 1) ? e.maxx : e.minx, y = (k & 2) ? e.maxy : e.miny,
                   z = (k & 4) ? e.maxz : e.minz;
      const double *m = p.world.data();
      const double wx = m[0] * x + m[1] * y + m[2] * z + m[3];
      const double wy = m[4] * x + m[5] * y + m[6] * z + m[7];
      const double wz = m[8] * x + m[9] * y + m[10] * z + m[11];
      fp = {std::min(fp[0], wx), std::min(fp[1], wy), std::max(fp[2], wx), std::max(fp[3], wy)};
      zr = {std::min(zr[0], wz), std::max(zr[1], wz)};
    }
    if (!made.moves) {
      std::array<double, 2> &h =
          out->_impl->heights.emplace(n.id, std::array<double, 2>{1e300, -1e300}).first->second;
      h = {std::min(h[0], zr[0]), std::max(h[1], zr[1])};
    }
  }
  if (!stats_key.empty())
    for (const SceneWorldBody &b : out->_impl->bodies)
      if (b.desc && b.desc->motion == ph::motion_type::kinematic &&
          cvc::state::isValidStateName(b.node)) {
        impl::posed_node n;
        n.node = b.node;
        const std::string x = world_input_key(kNodePose[0], {b.node}); // bodies.<node>.pose.x
        n.pose = cvc::state_key(app, stats_key + cvc::state::SEPARATOR + x.substr(0, x.rfind('.')));
        out->_impl->posed.push_back(std::move(n));
      }
  return out;
}

// Before each step: each posed node's keys (a change, from what they read last, is a new pose),
// then its body on its way to where it is at the step's end, as a pose entity's chassis moves
// (WorldVehicles): along the way, so it pushes what it passes; at once for a jump; and held still
// where its last pose put it. A node out of the world (its world off) takes its keys afresh when
// it is back.
void SceneWorld::impl::pose_nodes() {
  const double dt = world->config().fixed_dt;
  const std::uint64_t now = world->tick();
  for (posed_node &n : posed) {
    const SceneWorldBody *b = nullptr;
    if (!off.count(n.node))
      for (const SceneWorldBody &x : bodies)
        if (x.node == n.node && x.desc) {
          b = &x;
          break;
        }
    if (!b) {
      n.track = pose_track{};
      n.seen.clear();
      n.moving = false;
      continue;
    }
    // The body's centre in the node's frame (body_from_visual's translation, negated).
    const ph::vec3 centre{-b->body_from_visual[3], -b->body_from_visual[7],
                          -b->body_from_visual[11]};
    std::array<std::string, kNodePoseLeaves> v;
    std::string sig;
    if (cvc::state *base = n.pose.find())
      for (std::size_t j = 0; j < kNodePoseLeaves; ++j) {
        const std::string_view pat = kNodePose[j].pattern();
        if (cvc::state *leaf = base->findDescendant(std::string(pat.substr(pat.rfind('.') + 1))))
          v[j] = leaf->value();
        sig += v[j] + "|";
      }
    if (sig != n.seen) {
      n.seen = sig;
      entity_pose p;
      if (node_pose_from(v, p)) {
        if (!n.track.has_pose) { // where it is now: where the document put it, or its velocity
          const ph::body_state s = world->state(b->id);
          n.drawn = entity_pose{};
          angles_of(s.rotation, n.drawn);
          const ph::vec3 o = s.position - rotate(s.rotation, centre);
          n.drawn.x = o.x;
          n.drawn.y = o.y;
          n.drawn.z = o.z;
          n.moving = true; // stopped exactly where its first pose is, if it is there already
        }
        n.track.take(p, &n.drawn, now, kNodePoseJump);
      }
    }
    if (!n.track.has_pose)
      continue;
    const entity_pose p = n.track.at(now + 1, dt);
    const ph::quat q = pose_quat(p.heading, p.pitch, p.roll);
    const ph::vec3 at = ph::vec3{p.x, p.y, p.z} + rotate(q, centre);
    const double dx = p.x - n.drawn.x, dy = p.y - n.drawn.y, dz = p.z - n.drawn.z;
    const bool still = dx == 0.0 && dy == 0.0 && dz == 0.0 && p.heading == n.drawn.heading &&
                       p.pitch == n.drawn.pitch && p.roll == n.drawn.roll;
    try {
      if (still && !n.moving) {
        // at rest where it is
      } else if (still || std::sqrt(dx * dx + dy * dy + dz * dz) > kNodePoseJump) {
        ph::body_state s; // there now, with no velocity
        s.position = at;
        s.rotation = q;
        world->set_state(b->id, s);
        n.moving = false;
      } else {
        world->move_kinematic(b->id, at, q);
        n.moving = true;
      }
    } catch (const std::exception &ex) {
      if (!deferred) // a holon's worker steps a deferred world: its warnings are not kept here
        warn(&warnings, "ari: scene node '" + n.node + "': body: its pose: " + ex.what());
    }
    n.drawn = p;
  }
}

void SceneWorld::restart(std::vector<std::string> *warnings, double quantum) {
  if (quantum > 0.0)
    _impl->cfg.fixed_dt = _impl->quanta_per_step * quantum;
  restart(warnings);
}

void SceneWorld::restart(std::vector<std::string> *warnings) {
  impl &d = *_impl;
  // The same world object, built afresh: a view holding it keeps a valid reference.
  *d.world = ph::world(d.cfg);
  for (const ph::material &m : d.materials)
    d.world->add_material(m);
  d.bodies.clear();
  d.node_fields.clear(); // the fields went with the old world: none to remove from the new one
  for (impl::tracked &t : d.tracked_nodes)
    t.applied = 0;
  for (const impl::entry &e : d.entries) {
    if (e.tracked >= 0) { // the node's colliders as they are now (sync applies later ones)
      impl::tracked &t = d.tracked_nodes[static_cast<std::size_t>(e.tracked)];
      if (t.colliders->revision > 0 && !d.off.count(t.node))
        d.apply(t, warnings);
      continue;
    }
    if (d.off.count(e.body.node)) // a world that is off keeps out
      continue;
    SceneWorldBody b = e.body;
    try {
      b.id = d.world->add_body(e.desc);
    } catch (const std::exception &ex) {
      warn(warnings, "ari: scene node '" + b.node + "': body: " + ex.what());
      continue;
    }
    d.bodies.push_back(b);
  }
  for (impl::posed_node &n : d.posed) { // each takes its keys afresh, from where it starts again
    n.track = pose_track{};
    n.seen.clear();
    n.moving = false;
  }
  d.follower.reset(); // the next follow() anchors on the clock again
  d.last = ph::step_report{};
  d.step_history.clear();
  d.step_history_text.clear();
  d.telemetry_period = std::numeric_limits<std::uint64_t>::max(); // the restarted world's at once
  d.wind_field = ph::field_id{}; // the wind's field went with the old world: sync adds it again
  d.wind_applied.reset();
  d.wake_period = std::numeric_limits<std::uint64_t>::max();
  if (d.vehicles) { // the vehicles went with the old world: each back to its start, on its ground
    d.vehicles->world_reset(d.ground_bodies());
    d.vehicles->publish();
  }
  if (d.people) // and the people, each back at its start (its holon puts its body there)
    d.people->world_reset();
  for (const auto &b : d.boats) // so did the boats: each goes in again at the next sync
    b->world_gone();
  for (const auto &wf : d.weathers) // and its materials, dry: the friction again at the next step
    wf->world_gone();
  publish_stats();
  if (d.deferred && d.restarted)
    d.restarted(); // its stepper anchors it again (set_deferred)
}

void SceneWorld::use_vehicle_clock(cvc::app &app, const Scene &scene,
                                   std::vector<std::string> *warnings) {
  use_vehicle_clock(app.world_clock(), scene, warnings);
}

void SceneWorld::use_vehicle_clock(cvc::world_clock &clock, const Scene &scene,
                                   std::vector<std::string> *warnings) {
  // The simulation clock (the scene's rate, clock: { hz }, else cvc::kSimQuantum, the scenes' own
  // 1/120 s; with a real-time catch-up of cvc::kSimCatchup), of which the vehicles' tick
  // (cvc::sim_tick) is whole quanta. A clock that has ticked keeps its quantum, and the tick is
  // then held to whole physics steps of it.
  const bool rated = scene.clock.hz > 0.0;
  if (!rated && scene.vehicles.empty())
    return;
  const double quantum = rated ? cvc::sim_quantum(scene.clock.hz) : cvc::kSimQuantum;
  if (!cvc::adopt_sim_clock(clock, quantum))
    warn(warnings, std::string(rated ? "ari: scene: clock: hz" : "ari: world: vehicles") +
                       ": the clock has already run at " + std::to_string(clock.fixed_dt()) +
                       " s quanta; the world keeps them, and the vehicles' tick is held to whole "
                       "physics steps of it");
}

std::unique_ptr<SceneWorld> SceneWorld::from_scene(cvc::app &app, const Scene &scene,
                                                   const std::string &bind_prefix,
                                                   const std::string &stats_key,
                                                   std::vector<std::string> *warnings,
                                                   cvc::world_clock *clock) {
  seed_scene_wind(app, scene, bind_prefix); // before the water reads its wind (scene_wind.h)
  if (!scene_has_world(scene)) {
    // A data node's bodies need the physics: block (as cvcGL says when it draws the dataset).
    const std::function<void(const SceneNode &)> data = [&](const SceneNode &n) {
      if (n.body.present && !n.source_data.empty())
        warn(warnings, "ari: scene node '" + n.id + "': " + kDataNeedsPhysics);
      for (const SceneNode &c : n.children)
        data(c);
    };
    for (const SceneNode &n : scene.nodes)
      data(n);
    return nullptr;
  }
  if (clock)
    use_vehicle_clock(*clock, scene, warnings);
  else
    use_vehicle_clock(app, scene, warnings);
  std::map<const SceneNode *, std::array<double, 16>> matrices;
  scene_world_matrices(scene, matrices);

  std::vector<SceneBodyInput> inputs;
  std::map<std::string, std::shared_ptr<const cvc::height_field>> fields;
  std::map<std::string, std::shared_ptr<const cvc::geometry>> assets; // read once each
  std::set<std::string> failed_assets;

  std::vector<std::unique_ptr<GeneratedWorldRuntime>> generated;
  std::vector<std::unique_ptr<WaterRuntime>> waters;
  std::map<std::string, std::string> water_ground;
  const std::function<void(const SceneNode &)> visit = [&](const SceneNode &n) {
    if (n.type == "generated_world" && n.source_data.empty()) {
      // The world runs the node: its world made now, its keys seeded as a renderer's would be.
      // Its body is its world's dataset (publish_generated_world), as a data node's is.
      generated.push_back(std::make_unique<GeneratedWorldRuntime>(app, n, bind_prefix, warnings));
      if (n.body.present) {
        SceneBodyInput in;
        in.spec = &n;
        in.world = matrices[&n];
        in.data_path =
            resolve_bind(bind_prefix, std::string(kDataRoot) + "." + generated_world_data_name(n));
        inputs.push_back(std::move(in));
      }
    } else if (n.type == "water" && n.body.present) {
      // The water's field (scene_water.h) over its ground (`ground:`): a generated world named
      // earlier in the document, followed through its regenerates, or a height-field node's.
      // `world:` is the scene world the water is in, not its ground (ARIADNE_SPEC.md 9.6).
      const std::string groundId = n.props.str("ground");
      std::function<std::shared_ptr<const cvc::height_field>()> ground;
      for (const auto &g : generated)
        if (g->node() == groundId) {
          const GeneratedWorldRuntime *gw = g.get();
          ground = [gw]() -> std::shared_ptr<const cvc::height_field> {
            // The terrain the physics has: the world's dataset's.
            const auto c = gw->colliders();
            if (c && c->geometry)
              if (auto t = c->geometry->terrain())
                return t;
            const auto w = gw->world();
            return w ? w->terrain : nullptr;
          };
        }
      if (!ground)
        if (auto f = fields.find(groundId); f != fields.end()) {
          std::shared_ptr<const cvc::height_field> hf = f->second;
          ground = [hf]() { return hf; };
        }
      if (!ground) {
        warn(warnings, "ari: scene node '" + n.id + "' (water): " +
                           (groundId.empty() ? std::string("no ground:")
                                             : "no ground '" + groundId + "' before it") +
                           " (ground: a generated_world, or a height field with a body:); no "
                           "water in the world");
      } else {
        waters.push_back(std::make_unique<WaterRuntime>(app, n, bind_prefix, std::move(ground)));
        water_ground[n.id] = groundId;
        SceneBodyInput in;
        in.spec = &n;
        in.world = matrices[&n];
        in.colliders = waters.back()->colliders();
        inputs.push_back(std::move(in));
      }
    } else if (n.body.present && !n.source_data.empty()) {
      SceneBodyInput in;
      in.spec = &n;
      in.world = matrices[&n];
      in.data_path = data_path(bind_prefix, n);
      DataStore::of(app)->touch(in.data_path); // a lazy dataset loads now
      inputs.push_back(std::move(in));
    } else if (n.body.present) {
      SceneBodyInput in;
      in.spec = &n;
      in.world = matrices[&n];
      if (n.type == "geometry") {
        if (!n.source_asset.empty()) {
          auto hit = assets.find(n.source_asset);
          if (hit != assets.end()) {
            in.geometry = hit->second;
          } else if (!failed_assets.count(n.source_asset)) {
            const SceneAsset *asset = nullptr;
            for (const SceneAsset &a : scene.assets)
              if (a.id == n.source_asset)
                asset = &a;
            cvc::geometry g;
            std::shared_ptr<const cvc::height_field> field;
            if (!asset) {
              warn(warnings, "ari: scene node '" + n.id + "': no asset '" + n.source_asset +
                                 "' in the document's assets:");
              failed_assets.insert(n.source_asset);
            } else if (read_scene_node_geometry(app, asset->source, g, field, warnings)) {
              in.geometry = std::make_shared<const cvc::geometry>(std::move(g));
              assets[n.source_asset] = in.geometry;
            } else {
              failed_assets.insert(n.source_asset);
            }
          }
        } else {
          cvc::geometry g;
          std::shared_ptr<const cvc::height_field> field;
          if (read_scene_node_geometry(app, n, g, field, warnings)) {
            in.geometry = std::make_shared<const cvc::geometry>(std::move(g));
            if (field)
              fields[n.id] = field;
          }
        }
        if (in.geometry)
          inputs.push_back(std::move(in));
      } else {
        warn(warnings, "ari: scene node '" + n.id + "' (" + n.type +
                           "): body: only a geometry node's body runs without a renderer; "
                           "skipped");
      }
    }
    for (const SceneNode &c : n.children)
      visit(c);
  };
  for (const SceneNode &n : scene.nodes)
    visit(n);
  std::unique_ptr<SceneWorld> out =
      build(app, scene.physics, inputs, fields, stats_key, warnings, clock);
  if (out) {
    out->_impl->generated = std::move(generated);
    out->_impl->waters = std::move(waters);
    out->_impl->water_ground = std::move(water_ground);
    out->bind_worlds(scene, resolve_bind(bind_prefix, "scene.world"), warnings);
    out->bind_vehicles(scene.vehicles, resolve_bind(bind_prefix, "vehicles"),
                       resolve_bind(bind_prefix, "entities"), scene.spawns,
                       resolve_bind(bind_prefix, "spawns"));
    out->bind_boats(scene, bind_prefix, warnings);
    if (out->vehicles()) {
      out->vehicles()->set_intents_key(resolve_bind(bind_prefix, scene.vehicle_intents));
      out->vehicles()->set_poses_key(resolve_bind(bind_prefix, scene.vehicle_poses));
      out->vehicles()->spawn_starts(scene.vehicle_starts, warnings);
    }
    out->bind_people(scene.person_starts, avatar_swim{}.swim_depth, warnings);
    if (WorldPeople *people = out->people())
      people->set_keys(&app, resolve_bind(bind_prefix, "people"));
    out->bind_wind(scene, bind_prefix);
    out->bind_weather(scene, bind_prefix);
  }
  return out;
}

std::vector<std::pair<std::string, ph::field_id>> SceneWorld::node_fields() const {
  std::vector<std::pair<std::string, ph::field_id>> out;
  for (const impl::node_field &f : _impl->node_fields)
    out.emplace_back(f.node, f.id);
  return out;
}

std::vector<ph::body_id> SceneWorld::bodies_of(const std::string &id) const {
  std::vector<ph::body_id> out;
  for (const SceneWorldBody &b : _impl->bodies)
    if (b.node == id)
      out.push_back(b.id);
  return out;
}

std::shared_ptr<const cvc::world::generated_world>
SceneWorld::generated_world(const std::string &id) const {
  for (const auto &g : _impl->generated)
    if (g->node() == id)
      return g->world();
  // A renderer runs it: the world its dataset holds (publish_generated_world's `generated`).
  if (_impl->app)
    for (const impl::tracked &t : _impl->tracked_nodes)
      if (t.node == id && !t.data_path.empty())
        return dataset_generated_world(*_impl->app, t.data_path);
  return nullptr;
}

std::shared_ptr<const cvc::world::world_geometry>
SceneWorld::world_geometry(const std::string &id, std::uint64_t *revision) const {
  for (const impl::tracked &t : _impl->tracked_nodes)
    if (t.node == id && t.colliders) {
      if (revision)
        *revision = t.colliders->revision;
      return t.colliders->geometry;
    }
  if (revision)
    *revision = 0;
  return nullptr;
}

std::shared_ptr<const cvc::nav::world_grid> SceneWorld::grid(const std::string &id, double cell,
                                                             double half,
                                                             std::vector<std::string> *warnings) {
  std::uint64_t rev = 0;
  std::shared_ptr<const cvc::world::world_geometry> geometry = world_geometry(id, &rev);
  const auto field = _impl->fields.find(id);
  const auto footprint = _impl->footprints.find(id);
  if (!geometry && field == _impl->fields.end() && footprint == _impl->footprints.end())
    return nullptr;
  bool tracked = false;
  for (const impl::tracked &t : _impl->tracked_nodes)
    tracked = tracked || t.node == id;
  if (tracked && !geometry)
    return nullptr; // its world is still to come
  impl::grid_cache &c = _impl->grids[id];
  const std::shared_ptr<const cvc::world::generated_world> gw = generated_world(id);
  const double level = _impl->water_level_of(id, gw.get());
  const bool same_level = std::isnan(level) ? std::isnan(c.level) : c.level == level;
  if (c.made && c.revision == rev && c.cell == cell && c.half == half && same_level)
    return c.grid;
  try {
    if (!geometry && field != _impl->fields.end()) { // a terrain: its field, as its body has it
      auto terrain = std::make_shared<cvc::world::world_geometry>();
      terrain->add({id, field->second});
      geometry = terrain;
    }
    if (geometry) {
      auto g = std::make_shared<cvc::nav::world_grid>(cvc::nav::make_grid(*geometry, cell, half));
      if (std::isfinite(level)) // the water's depth over it, for spawns and boats
        cvc::nav::set_water(*g, level);
      c.grid = std::move(g);
    } else { // a flat ground: an open walled grid over its footprint
      std::array<double, 4> f = footprint->second;
      if (half > 0.0) {
        const double cx = 0.5 * (f[0] + f[2]), cy = 0.5 * (f[1] + f[3]);
        const double h = std::min({half, 0.5 * (f[2] - f[0]), 0.5 * (f[3] - f[1])});
        f = {cx - h, cy - h, cx + h, cy + h};
      }
      c.grid = std::make_shared<const cvc::nav::world_grid>(
          cvc::nav::flat_grid(f[0], f[1], f[2], f[3], cell));
    }
  } catch (const std::exception &e) {
    if (warnings)
      warnings->push_back("node '" + id + "': no grid: " + e.what());
    c.grid = nullptr;
  }
  c.made = true;
  c.revision = rev;
  c.cell = cell;
  c.half = half;
  c.level = level;
  return c.grid;
}

void SceneWorld::sync(std::vector<std::string> *warnings) {
  if (_impl->clock) {
    sync(*_impl->clock, warnings);
  } else if (_impl->app) {
    sync(_impl->app->world_clock(), warnings);
  } else {
    const cvc::world_clock none;
    sync(none, warnings);
  }
}

void SceneWorld::sync(const cvc::world_clock &clock, std::vector<std::string> *warnings) {
  impl &d = *_impl;
  // The weather nodes: each its ground's height field once there is one (the storms' area), then
  // its keys. The friction itself is set in follow(), inside the physics step. First, so the wind
  // below has their storms.
  for (const auto &wf : d.weathers) {
    if (!wf->has_ground()) {
      std::shared_ptr<const cvc::height_field> field;
      if (const auto g = world_geometry(wf->ground()))
        field = g->terrain();
      if (!field)
        if (const auto f = d.fields.find(wf->ground()); f != d.fields.end())
          field = f->second;
      if (field)
        wf->set_ground(std::move(field));
    }
    wf->read_keys(&clock);
  }
  sync_wind();          // the scene wind's field, before anything steps in it
  publish_front(clock); // and the storms' gust front, before the water reads its wind
  // With storms, the runtimes whose changes follow the clock (the water's sea) make them on its
  // periods, and the world puts them in on the clock (SceneColliders::clock_period, from_tick).
  {
    const double period = d.clocked() ? kSceneWindFrontPeriod : 0.0;
    for (impl::tracked &t : d.tracked_nodes)
      t.colliders->clock_period = period;
  }
  if (!d.world_key.empty() && d.app) {
    // The source key: another world's name switches to it.
    const std::string source = input_key(d.world_key, scene_world_input("source"));
    if (d.world_source.path() != source || d.world_source.context() != d.app)
      d.world_source = cvc::state_key(*d.app, source);
    cvc::state *k = d.world_source.find();
    const std::string want = k ? k->value() : std::string();
    if (!want.empty() && want != d.on) {
      if (d.find_world(want)) {
        set_world(want, warnings);
      } else {
        if (want != d.refused)
          warn(warnings,
               "ari: scene.world: no world called '" + want + "'; '" + d.on + "' stays on");
        d.refused = want;
      }
    }
  }
  for (const auto &g : d.generated)
    g->tick(warnings);
  for (const auto &w : d.waters) // after the worlds: a regenerated ground is their ground
    w->tick(&clock);
  for (impl::tracked &t : d.tracked_nodes) {
    // A revision built off the frame (a water's sea keyframe) that goes in by the clock's tick now:
    // made now, so the step it is due at has it, however the frames fall (F4).
    if (t.colliders->settle)
      t.colliders->settle(clock.tick());
    d.take_dataset(t, warnings); // a dataset that is ready and new: its colliders
    // A change timed on the clock goes in at its step (follow), unless that step has gone by.
    const std::uint64_t at = t.colliders->from_tick;
    const bool due = at == 0 || !d.follower || d.follower->last_tick() > at;
    if (t.colliders->revision != t.applied && due && !d.off.count(t.node))
      d.apply(t, warnings);
  }
  publish_worlds(false);
  if (d.vehicles || d.people) {
    // The ground: the grid of the world on (its first node that has one), and its bodies. A new
    // grid (a switch, a Regenerate, a reload) places the vehicles again, and the people.
    std::shared_ptr<const cvc::nav::world_grid> g;
    std::shared_ptr<const cvc::world::world_geometry> made; // its roads, for the spawn points
    ground_of_world_on(g, made);
    if (d.vehicles) {
      std::vector<ph::body_id> ground = d.ground_bodies();
      if (g != d.ground_grid || !d.ground_given) {
        d.ground_grid = g;
        d.ground_given = true;
        d.vehicles->set_ground(g, std::move(ground), d.on, std::move(made));
      }
      d.vehicles->poll();
    }
    if (d.people) {
      d.people->set_vehicles(d.vehicles.get());
      d.people->set_ground(g); // nothing when it is the grid they have
      d.people->poll();        // a program's goals for them
    }
  }
  // The boats: each in once its water's grid is ready, then its keys.
  for (const auto &b : d.boats) {
    if (!b->placed()) {
      const std::string ground = d.boat_ground(*b);
      std::string why;
      if (ground.empty())
        continue;
      const double cell = d.grid_cell > 0.0 ? d.grid_cell : 2.0;
      if (!b->place(*d.world, grid(ground, cell, d.grid_half, warnings), &why) && !why.empty())
        warn(warnings, "ari: scene node '" + b->spec().node + "' (boat): " + why);
    }
    b->read_keys();
    b->publish();
  }
  // A weather's ground made by this sync (a generated world's first): the storms' area now, and the
  // wind's storms with it. (wind.front follows at the next sync: the water has read this one's.)
  bool grounded = false;
  for (const auto &wf : d.weathers) {
    if (wf->has_ground())
      continue;
    std::shared_ptr<const cvc::height_field> field;
    if (const auto g = world_geometry(wf->ground()))
      field = g->terrain();
    if (!field)
      if (const auto f = d.fields.find(wf->ground()); f != d.fields.end())
        field = f->second;
    if (field) {
      wf->set_ground(std::move(field));
      grounded = true;
    }
  }
  if (grounded)
    sync_wind();
}

void SceneWorld::bind_worlds(const Scene &scene, const std::string &world_key,
                             std::vector<std::string> *warnings) {
  impl &d = *_impl;
  d.worlds.clear();
  const std::function<void(const SceneNode &)> visit = [&](const SceneNode &n) {
    if (!n.world.empty()) {
      impl::world_def *w = nullptr;
      for (impl::world_def &x : d.worlds)
        if (x.name == n.world)
          w = &x;
      if (!w) {
        d.worlds.push_back({n.world, {}, {}});
        w = &d.worlds.back();
      }
      w->nodes.push_back(n.id);
      w->kinds.push_back(n.type == "generated_world" && n.source_data.empty() ? "generated"
                         : !n.source_data.empty()                             ? "data"
                         : n.has_heightfield                                  ? "terrain"
                                                                              : "flat");
    }
    for (const SceneNode &c : n.children)
      visit(c);
  };
  for (const SceneNode &n : scene.nodes)
    visit(n);
  if (d.worlds.empty())
    return;
  d.world_key = world_key;
  d.grid_cell = scene.world.cell;
  d.grid_half = scene.world.half;
  // The key's world if it names one (a host or --set may have), else the block's, else the first.
  std::string want;
  if (d.app && !world_key.empty())
    if (cvc::state *k = cvc::state::instance(*d.app).findDescendant(
            input_key(world_key, scene_world_input("source"))))
      want = k->value();
  if (!d.find_world(want)) {
    if (!scene.world.source.empty() && !d.find_world(scene.world.source))
      warn(warnings, "ari: scene: world: no node has world: " + scene.world.source +
                         "; starting with '" + d.worlds.front().name + "'");
    want = d.find_world(scene.world.source) ? scene.world.source : d.worlds.front().name;
  }
  d.on.clear();
  set_world(want, warnings);
}

const std::string &SceneWorld::world_on() const { return _impl->on; }

void SceneWorld::bind_vehicles(const std::vector<vehicle_archetype> &archetypes,
                               const std::string &vehicles_key, const std::string &entities_key,
                               const spawn_rules &spawns, const std::string &spawns_key) {
  impl &d = *_impl;
  if (d.people)
    d.people->set_vehicles(nullptr); // the ones it walked round go
  d.vehicles.reset();
  d.ground_grid.reset();
  d.ground_given = false;
  if (archetypes.empty())
    return;
  d.vehicles = std::make_unique<WorldVehicles>(d.app, *d.world, archetypes, vehicles_key,
                                               entities_key, spawns, spawns_key);
  if (d.people)
    d.people->set_vehicles(d.vehicles.get());
}

void SceneWorld::bind_people(const std::vector<person_start> &starts, double swim_depth,
                             std::vector<std::string> *warnings) {
  impl &d = *_impl;
  d.people.reset();
  if (starts.empty())
    return;
  d.people = std::make_unique<WorldPeople>(d.world->config().fixed_dt, swim_depth);
  d.people->set_vehicles(d.vehicles.get());
  d.people->spawn_starts(starts, warnings);
}

WorldPeople *SceneWorld::people() { return _impl->people.get(); }
const WorldPeople *SceneWorld::people() const { return _impl->people.get(); }

void SceneWorld::bind_boats(const Scene &scene, const std::string &bind_prefix,
                            std::vector<std::string> *warnings) {
  impl &d = *_impl;
  for (const auto &b : d.boats)
    b->world_gone();
  d.boats.clear();
  std::map<const SceneNode *, std::array<double, 16>> matrices;
  scene_world_matrices(scene, matrices);
  const std::function<void(const SceneNode &)> visit = [&](const SceneNode &n) {
    if (n.type == "water" && n.body.present && !d.water_ground.count(n.id)) {
      // A water node a renderer runs (from_scene runs its own): its ground and level, for the
      // grids' water and the boats.
      const std::string ground = n.props.str("ground");
      if (!ground.empty()) {
        d.water_ground[n.id] = ground;
        d.water_levels[n.id] = n.props.num("level", 0.0);
      }
    }
    if (n.type == "boat") {
      const auto m = matrices.find(&n);
      std::array<double, 16> world{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
      if (m != matrices.end())
        world = m->second;
      d.boats.push_back(
          std::make_unique<BoatRuntime>(d.app, scene_boat_spec(n, world, bind_prefix, warnings)));
    }
    for (const SceneNode &c : n.children)
      visit(c);
  };
  for (const SceneNode &n : scene.nodes)
    visit(n);
}

const std::vector<std::unique_ptr<BoatRuntime>> &SceneWorld::boats() const { return _impl->boats; }

BoatRuntime *SceneWorld::boat(const std::string &node) {
  for (const auto &b : _impl->boats)
    if (b->spec().node == node)
      return b.get();
  return nullptr;
}

const WaterRuntime *SceneWorld::water(const std::string &node) const {
  for (const auto &w : _impl->waters)
    if (w->node() == node)
      return w.get();
  return nullptr;
}

std::vector<std::string> SceneWorld::water_nodes() const {
  std::vector<std::string> out;
  for (const auto &w : _impl->waters)
    out.push_back(w->node());
  return out;
}

bool SceneWorld::follow_weather(const std::string &node, const std::string &events, double gust,
                                std::uint64_t gust_from) {
  for (const auto &wf : _impl->weathers)
    if (wf->node() == node)
      return wf->follow(events, gust, gust_from);
  return false;
}

bool SceneWorld::follow_sea(const std::string &node, const SceneWaterKeyframe &k) {
  for (const auto &w : _impl->waters)
    if (w->node() == node) {
      w->follow_sea(k);
      return true;
    }
  return false;
}

WorldVehicles *SceneWorld::vehicles() { return _impl->vehicles.get(); }
const WorldVehicles *SceneWorld::vehicles() const { return _impl->vehicles.get(); }

void SceneWorld::bind_wind(const Scene &scene, const std::string &bind_prefix) {
  impl &d = *_impl;
  if (!d.app)
    return;
  seed_scene_wind(*d.app, scene, bind_prefix);
  d.wind_bound = true;
  d.wind_prefix = bind_prefix;
  d.wind_base = scene.wind.base;
  d.wind_applied.reset();
  sync_wind();
}

ph::field_id SceneWorld::wind_field() const { return _impl->wind_field; }
std::shared_ptr<const ph::flow_velocity> SceneWorld::wind() const { return _impl->wind_flow; }

void SceneWorld::bind_weather(const Scene &scene, const std::string &bind_prefix) {
  impl &d = *_impl;
  d.weathers.clear();
  const std::function<void(const SceneNode &)> visit = [&](const SceneNode &n) {
    if (n.type == "weather")
      d.weathers.push_back(std::make_unique<WeatherFriction>(d.app, n, bind_prefix,
                                                             scene_weather_deck_base(scene, n)));
    for (const SceneNode &c : n.children)
      visit(c);
  };
  for (const SceneNode &n : scene.nodes)
    visit(n);
  // No storms: no front, and none left from a scene this app held before.
  if (d.weathers.empty() && d.app)
    write_scene_wind_front(*d.app, bind_prefix, 0.0, 0.0);
}

const std::vector<std::unique_ptr<WeatherFriction>> &SceneWorld::weathers() const {
  return _impl->weathers;
}

void SceneWorld::sync_wind() {
  impl &d = *_impl;
  if (!d.wind_bound || !d.app || !d.world)
    return;
  const std::optional<SceneWind> w = scene_wind_set(*d.app, d.wind_prefix);
  // The weathers whose storms blow gust fronts (F4), by their models' revisions.
  std::vector<std::uint64_t> revs;
  for (const auto &wf : d.weathers)
    if (wf->model().params().front_speed > 0.0)
      revs.push_back(wf->revision());
  if (w != d.wind_applied || (w && !d.wind_field.valid()) || (w && revs != d.storm_revs) ||
      (w && !revs.empty() && d.storm_offset != d.clock_offset)) {
    std::vector<cvc::world::weather> storms;
    for (const auto &wf : d.weathers)
      if (wf->model().params().front_speed > 0.0)
        storms.push_back(wf->model());
    d.wind_applied = w;
    d.storm_revs = revs;
    d.storm_offset = d.clock_offset;
    if (!w) {
      if (d.wind_field.valid())
        d.world->remove_field(d.wind_field);
      d.wind_field = ph::field_id{};
    } else {
      // Air everywhere (a flow with a wind and no volume: 1.225 kg/m^3, field.h); the wind's
      // profile is 0 under its base, so a body under water feels none. With storms, the wind with
      // their gust fronts in it (StormWindFlow), read by each body at the step's own time.
      ph::field f;
      f.kind = ph::field_kind::flow;
      f.drag_coefficient = 1.0;
      if (storms.empty())
        f.wind = scene_wind_flow(*w, d.wind_base);
      else
        f.wind = std::make_shared<const StormWindFlow>(w->state(), d.wind_base, std::move(storms),
                                                       d.clock_offset);
      d.wind_flow = f.wind;
      if (d.wind_field.valid())
        d.world->set_field(d.wind_field, f);
      else
        d.wind_field = d.world->add_field(f);
    }
    if (!w)
      d.wind_flow.reset();
  }
  if (d.vehicles) // the plants that do not feel the field (WorldVehicles::set_wind)
    d.vehicles->set_wind(d.wind_flow);
  // The air into each runtime's slot (SceneColliders::air), here at a sync and within the steps
  // alike: the water's ripples read the storms' fronts from it at each step (F4).
  for (impl::tracked &t : d.tracked_nodes)
    if (t.colliders->air && *t.colliders->air != d.wind_flow)
      *t.colliders->air = d.wind_flow;
}

void SceneWorld::publish_front(const cvc::world_clock &clock) {
  impl &d = *_impl;
  if (!d.wind_bound || !d.app || d.weathers.empty())
    return; // a scene without a weather node never writes wind.front
  // The front where the first weather's storms are centred: one wind for the nodes that read one
  // for all they draw. It is the front at the start of the clock's kSceneWindFrontPeriod (counted
  // in ticks), so it changes on the clock, never with a frame, and the water's physics sea, which
  // steps on the same periods, is the same at every frame rate. Without a scene wind, none.
  double fx = 0.0, fy = 0.0;
  if (const auto *storm = dynamic_cast<const StormWindFlow *>(d.wind_flow.get())) {
    const cvc::world::weather_params &p = d.weathers.front()->model().params();
    const std::uint64_t ticks = scene_clock_period_ticks(kSceneWindFrontPeriod, clock.fixed_dt());
    const double t = static_cast<double>(clock.tick() / ticks * ticks) * clock.fixed_dt();
    for (const cvc::world::weather &m : storm->weathers()) {
      double x, y;
      m.gust_front(m.at(t), p.cx, p.cy, x, y);
      fx += x;
      fy += y;
    }
  }
  write_scene_wind_front(*d.app, d.wind_prefix, fx, fy);
}

bool SceneWorld::regenerate_world(std::uint64_t seed) {
  impl &d = *_impl;
  const impl::world_def *w = d.find_world(d.on);
  if (!w || !d.app)
    return false;
  bool asked = false;
  for (const std::unique_ptr<GeneratedWorldRuntime> &g : d.generated) {
    if (std::find(w->nodes.begin(), w->nodes.end(), g->node()) == w->nodes.end())
      continue;
    const GeneratedWorldKeys &k = g->keys();
    try {
      if (cvc::world::world_seed_from_text(read_or<std::string>(*d.app, k.seed, std::string())) ==
          seed)
        continue;
    } catch (const std::exception &) { // no seed there yet
    }
    write<std::string>(*d.app, k.seed, cvc::world::world_seed_text(seed));
    write<std::string>(*d.app, k.request, "regenerate");
    asked = true;
  }
  return asked;
}

std::vector<std::string> SceneWorld::world_nodes(const std::string &name) const {
  const impl::world_def *w = _impl->find_world(name);
  return w ? w->nodes : std::vector<std::string>{};
}

void SceneWorld::ground_of_world_on(std::shared_ptr<const cvc::nav::world_grid> &g,
                                    std::shared_ptr<const cvc::world::world_geometry> &made) {
  impl &d = *_impl;
  g.reset();
  made.reset();
  if (const impl::world_def *w = d.find_world(d.on)) {
    g = grid_of_world_on(d.grid_cell > 0.0 ? d.grid_cell : 2.0, nullptr);
    for (const std::string &node : w->nodes)
      if (!made)
        made = world_geometry(node);
  }
}

std::shared_ptr<const cvc::nav::world_grid>
SceneWorld::grid_of_world_on(double cell, std::vector<std::string> *warnings) {
  impl &d = *_impl;
  const impl::world_def *w = d.find_world(d.on);
  if (!w)
    return nullptr;
  std::shared_ptr<const cvc::nav::world_grid> g;
  std::string ground;
  for (const std::string &node : w->nodes)
    if ((g = grid(node, cell, d.grid_half, warnings))) {
      ground = node;
      break;
    }
  // A generated world's grid, a dataset's or a terrain's has what stands on it already.
  if (!g || world_geometry(ground) || d.fields.count(ground))
    return g;
  // A flat ground's: the world's other static nodes stand on it.
  constexpr double kStands = 0.5; // over the ground (m): lower, a vehicle drives over it
  std::vector<std::string> standing;
  for (const std::string &node : w->nodes)
    if (node != ground && d.footprints.count(node) && d.heights.count(node))
      standing.push_back(node);
  if (standing.empty())
    return g;
  impl::world_grid_cache &c = d.world_grids[w->name];
  if (c.base == g && c.grid)
    return c.grid;
  auto out = std::make_shared<cvc::nav::world_grid>(*g);
  const double h = out->cell();
  if (h > 0.0)
    for (const std::string &node : standing) {
      const std::array<double, 4> &f = d.footprints.at(node);
      const double top = d.heights.at(node)[1];
      // The samples whose points lie under its footprint.
      const int c0 = std::max(0, static_cast<int>(std::ceil((f[0] - out->min_x) / h - 1e-9)));
      const int c1 =
          std::min(out->cols - 1, static_cast<int>(std::floor((f[2] - out->min_x) / h + 1e-9)));
      const int r0 = std::max(0, static_cast<int>(std::ceil((f[1] - out->min_y) / h - 1e-9)));
      const int r1 =
          std::min(out->rows - 1, static_cast<int>(std::floor((f[3] - out->min_y) / h + 1e-9)));
      for (int r = r0; r <= r1; ++r)
        for (int k = c0; k <= c1; ++k) {
          const std::size_t i = static_cast<std::size_t>(r) * out->cols + k;
          if (top - out->height[i] < kStands)
            continue;
          out->occupancy[i] = 1;
          if (!out->solid.empty())
            out->solid[i] = 1;
        }
    }
  c.base = g;
  c.grid = out;
  return out;
}

void SceneWorld::vehicle_ground(std::shared_ptr<const cvc::nav::world_grid> &grid,
                                std::shared_ptr<const cvc::height_field> &terrain) {
  std::shared_ptr<const cvc::world::world_geometry> made;
  ground_of_world_on(grid, made);
  terrain = made ? made->terrain() : nullptr;
}

std::vector<std::string> SceneWorld::terrain_surfaces() {
  std::shared_ptr<const cvc::nav::world_grid> grid;
  std::shared_ptr<const cvc::world::world_geometry> made;
  ground_of_world_on(grid, made);
  std::vector<std::string> out;
  if (!made || !made->terrain())
    return out;
  const cvc::world::surface_registry &r = made->surfaces();
  for (std::size_t s = 0; s < r.size(); ++s)
    out.push_back(r[static_cast<std::uint16_t>(s)].name);
  return out;
}

std::vector<std::string> SceneWorld::generated_nodes() const {
  std::vector<std::string> out;
  for (const std::unique_ptr<GeneratedWorldRuntime> &g : _impl->generated)
    out.push_back(g->node());
  return out;
}

bool SceneWorld::generated_params(const std::string &node,
                                  cvc::world::generated_world_params &out) const {
  const impl &d = *_impl;
  if (!d.app)
    return false;
  for (const std::unique_ptr<GeneratedWorldRuntime> &g : d.generated) {
    if (g->node() != node)
      continue;
    const std::shared_ptr<const cvc::world::generated_world> w = g->world();
    if (!w)
      return false;
    out = w->params;
    out.terrain_file = read_or<std::string>(*d.app, g->keys().terrain_file, std::string());
    return true;
  }
  return false;
}

bool SceneWorld::follow_generated(const std::string &node,
                                  const cvc::world::generated_world_params &params,
                                  std::vector<std::string> *warnings) {
  impl &d = *_impl;
  if (!d.app)
    return false;
  for (const std::unique_ptr<GeneratedWorldRuntime> &g : d.generated) {
    if (g->node() != node)
      continue;
    if (g->world() && g->identity().request_of(params) == g->identity().id())
      return false; // the world it has
    cvc::app &app = *d.app;
    const GeneratedWorldKeys &k = g->keys();
    // A new preset quick-sets the counts, relief and water level when the keys are next read: let
    // it, then set them as asked.
    if (read_or<double>(app, k.preset, -1.0) != double(params.preset)) {
      write<double>(app, k.preset, double(params.preset));
      g->tick(warnings);
    }
    write_generated_world_keys(app, k, params);
    // A follow, not the panel's Regenerate: never sent on to a relay (GeneratedWorldRelay).
    write<std::string>(app, k.request, "follow");
    return true;
  }
  return false;
}

bool SceneWorld::follow_generated(const std::string &node, const cvc::world::world_spec &spec,
                                  std::vector<std::string> *warnings) {
  impl &d = *_impl;
  if (!d.app)
    return false;
  for (const std::unique_ptr<GeneratedWorldRuntime> &g : d.generated) {
    if (g->node() != node)
      continue;
    if (g->world() && cvc::world::world_id(spec) == g->identity().id())
      return false; // the world it has
    cvc::app &app = *d.app;
    const GeneratedWorldKeys &k = g->keys();
    // A new preset quick-sets the counts when the keys are next read: let it, then set them.
    if (read_or<double>(app, k.preset, -1.0) != double(spec.params.preset)) {
      write<double>(app, k.preset, double(spec.params.preset));
      g->tick(warnings);
    }
    write_generated_world_spec_keys(app, k, spec);
    g->identity().follow(spec); // that spec's world exactly, at the "follow"
    write<std::string>(app, k.request, "follow");
    return true;
  }
  return false;
}

cvc::world::world_spec SceneWorld::world_spec(const std::string &node) const {
  const impl &d = *_impl;
  for (const std::unique_ptr<GeneratedWorldRuntime> &g : d.generated)
    if (g->node() == node)
      return g->identity().spec();
  if (d.app)
    for (const impl::tracked &t : d.tracked_nodes)
      if (t.node == node && !t.data_path.empty()) {
        std::string spec;
        if (dataset_world_identity(*d.app, t.data_path, &spec, nullptr, nullptr) && !spec.empty())
          try {
            return cvc::world::world_spec_from_json(spec);
          } catch (const std::exception &) {
          }
      }
  return {};
}

std::string SceneWorld::world_id(const std::string &node) const {
  const impl &d = *_impl;
  for (const std::unique_ptr<GeneratedWorldRuntime> &g : d.generated)
    if (g->node() == node)
      return g->identity().id();
  std::string id;
  if (d.app)
    for (const impl::tracked &t : d.tracked_nodes)
      if (t.node == node && !t.data_path.empty() &&
          dataset_world_identity(*d.app, t.data_path, nullptr, &id, nullptr))
        return id;
  return {};
}

cvc::world::world_digest_result SceneWorld::world_digest(const std::string &node) const {
  const impl &d = *_impl;
  for (const std::unique_ptr<GeneratedWorldRuntime> &g : d.generated)
    if (g->node() == node)
      return g->identity().digest();
  cvc::world::world_digest_result out;
  if (d.app)
    for (const impl::tracked &t : d.tracked_nodes)
      if (t.node == node && !t.data_path.empty() &&
          dataset_world_identity(*d.app, t.data_path, nullptr, nullptr, &out.digest))
        return out;
  return out;
}

const GeneratedWorldIdentity *SceneWorld::generated_identity(const std::string &node) const {
  for (const std::unique_ptr<GeneratedWorldRuntime> &g : _impl->generated)
    if (g->node() == node)
      return &g->identity();
  return nullptr;
}

std::string SceneWorld::world_id_of(const std::string &node,
                                    const cvc::world::generated_world_params &params) const {
  for (const std::unique_ptr<GeneratedWorldRuntime> &g : _impl->generated)
    if (g->node() == node) {
      std::string id = g->identity().request_of(params);
      return id.size() == 64 && id.find(' ') == std::string::npos ? id : std::string();
    }
  return {};
}

bool SceneWorld::set_world(const std::string &name, std::vector<std::string> *warnings) {
  impl &d = *_impl;
  const impl::world_def *target = d.find_world(name);
  if (!target) {
    warn(warnings, "ari: scene.world: no world called '" + name + "'");
    return false;
  }
  // The others' nodes out, then this one's back in (a node in two worlds stays).
  std::set<std::string> keep(target->nodes.begin(), target->nodes.end());
  for (const impl::world_def &w : d.worlds)
    for (const std::string &node : w.nodes)
      if (!keep.count(node) && d.off.insert(node).second)
        d.remove_bodies_of(node);
  for (const std::string &node : target->nodes)
    if (d.off.erase(node))
      d.add_bodies_of(node, warnings);
  d.on = name;
  d.refused.clear();
  ++d.ground_rev;
  publish_worlds(true);
  return true;
}

std::uint64_t SceneWorld::ground_rev() const noexcept { return _impl->ground_rev; }

void SceneWorld::publish_worlds(bool force) {
  impl &d = *_impl;
  if (d.world_key.empty() || !d.app)
    return;
  const impl::world_def *w = d.find_world(d.on);
  if (!w)
    return;
  // What the world on is now: its name and each tracked node's world revision.
  std::string sig = d.on;
  bool ready = true;
  for (const std::string &node : w->nodes)
    for (const impl::tracked &t : d.tracked_nodes)
      if (t.node == node) {
        sig += "|" + node + "@" + std::to_string(t.colliders->revision);
        ready = ready && t.colliders->geometry != nullptr;
      }
  if (!force && sig == d.on_sig)
    return;
  d.on_sig = sig;
  ++d.world_rev;
  cvc::state &root = cvc::state::instance(*d.app);
  const auto put = [&](const std::string &leaf, const std::string &v) {
    root(d.world_key + cvc::state::SEPARATOR + leaf).value(v);
  };
  std::string names, nodes, kind;
  for (const impl::world_def &x : d.worlds)
    names += (names.empty() ? "" : "\n") + x.name;
  for (std::size_t i = 0; i < w->nodes.size(); ++i) {
    nodes += (i ? "," : "") + w->nodes[i];
    if (kind.empty() || w->kinds[i] == "generated" || w->kinds[i] == "data")
      kind = w->kinds[i]; // a world with a generated or data node is that
  }
  put("sources", names);
  // The world on's generated worlds by their identity (WORLD_IDENTITY.md section 6).
  std::string ids, digests;
  for (std::size_t i = 0; i < w->nodes.size(); ++i)
    if (w->kinds[i] == "generated") {
      const std::string id = world_id(w->nodes[i]);
      ids += (ids.empty() ? "" : ",") + id;
      digests += (digests.empty() ? "" : ",") + world_digest(w->nodes[i]).digest;
    }
  put("id", ids);
  put("digest", digests);
  cvc::state &source = root(d.world_key + cvc::state::SEPARATOR + "source");
  if (source.value() != d.on)
    source.value(d.on);
  put("node", nodes);
  put("kind", kind);
  for (const impl::world_def &x : d.worlds)
    for (const std::string &node : x.nodes)
      put("on" + std::string(cvc::state::SEPARATOR) + node,
          std::find(w->nodes.begin(), w->nodes.end(), node) != w->nodes.end() ? "1" : "0");
  std::string summary;
  if (ready && d.grid_cell > 0.0) {
    if (std::shared_ptr<const cvc::nav::world_grid> g =
            grid_of_world_on(d.grid_cell, &d.warnings)) {
      put("grid.rows", std::to_string(g->rows));
      put("grid.cols", std::to_string(g->cols));
      put("grid.cell", num(g->cell()));
      const std::size_t occupied = g->occupied_count();
      put("grid.occupied", std::to_string(occupied));
      std::ostringstream os;
      os << g->rows << " x " << g->cols << " at " << num(g->cell()) << " m, "
         << (100 * occupied / std::max<std::size_t>(1, std::size_t(g->rows) * g->cols))
         << "% blocked";
      summary = os.str();
    }
  }
  put("grid.summary", summary);
  put("ready", ready ? "1" : "0");
  put("status", d.on + " (" + kind + ", " + nodes + "): " +
                    (ready            ? "ready"
                     : kind == "data" ? "waiting for its dataset"
                                      : "waiting for its world"));
  put("rev", std::to_string(d.world_rev)); // last: a watcher of rev sees the rest written
}

std::vector<std::string> SceneWorld::take_warnings() {
  std::vector<std::string> out;
  out.swap(_impl->warnings);
  return out;
}

std::uint64_t SceneWorld::follow(const cvc::world_clock &clock,
                                 const std::function<void()> &after_step) {
  return follow(clock, after_step, nullptr, nullptr);
}

std::uint64_t SceneWorld::follow(const cvc::world_clock &clock,
                                 const std::function<void()> &after_step,
                                 const step_hook &before_each, const step_hook &after_each) {
  impl &d = *_impl;
  // What the clock times, on the clock this world steps on (OW5q). Deferred, publish_due() syncs
  // on the host's thread instead, on the host's clock, which a world_worker's holon follows tick
  // for tick.
  if (!d.deferred)
    sync(clock, &d.warnings);
  // Deferred, the world's own capture follows each step a holon runs (it gives no after_step).
  const std::function<void()> &capture = after_step || !d.deferred ? after_step : d.capture;
  if (!d.follower) {
    d.follower = cvc::clock_follower::for_step(clock, d.world->config().fixed_dt);
    // The world's steps follow the clock from here, and so does its field time, as world::follow
    // anchors it: its water's waves are read at the clock's time (the step ending on tick T at
    // T x fixed_dt), as the drawn sea is, however late it anchored. So a holon's client reads the
    // relay's waves at a tick from the tick alone (OW5l). The storms in its air are read at the
    // clock's time too (StormWindFlow's offset, now 0 from here).
    d.world->set_field_time(clock.t());
    d.clock_offset = clock.t() - d.world->field_time();
    sync_wind();
    if (capture)
      capture();
    return 0;
  }
  const std::uint64_t last_tick = d.follower->last_tick();
  const std::uint64_t n = d.follower->take(clock);
  // A world that stops (physics off, or the clock held where it was) shows the telemetry of where
  // it stopped: what the rate left unwritten since, written once. Not deferred: then the steps run
  // on a world_worker's thread and only publish_due() writes, on the host's.
  const bool held = clock.t() == d.followed_at;
  d.followed_at = clock.t();
  const bool off = n > 0 && !d.stepping();
  if (!d.deferred && (off || (n == 0 && held)) && d.telemetry_tick != d.world->tick()) {
    if (d.vehicles)
      d.vehicles->publish(true);
    d.publish_stats(true);
    d.telemetry_tick = d.world->tick();
  }
  if (off)
    return 0; // physics off: the steps due are let go, and the world holds still
  // The clock tick each step ends on, for the work keyed to the clock rather than to how many
  // steps a frame took (the rain's friction): the first tick a step falls due on after the last,
  // then a step's ticks apart.
  const std::uint64_t period = d.follower->period();
  std::uint64_t tick = last_tick + 1;
  tick += (d.follower->phase() + period - tick % period) % period;
  // The water's sea, while it steps on the clock's periods, is the same at every frame rate only
  // if the world syncs at least once a period (its sea steps, and wind.front changes, at a sync).
  // A live host's clock runs at most a few quanta a frame; a follow that runs the clock across more
  // than one period's start (a long seek, a stalled host) warns, once.
  if (n > 0 && d.clocked() && !d.warned_periods) {
    const std::uint64_t ticks = scene_clock_period_ticks(kSceneWindFrontPeriod, clock.fixed_dt());
    const std::uint64_t last = tick + (n - 1) * period;
    if (last / ticks > last_tick / ticks + 1) {
      d.warned_periods = true;
      warn(&d.warnings, "ari: storms: one frame ran the clock over more than one " +
                            num(kSceneWindFrontPeriod) +
                            " s period; the water's sea steps once a period, so floating bodies "
                            "may now differ from another frame rate's run");
    }
  }
  for (std::uint64_t i = 1; i <= n; ++i, tick += period) {
    // First what the clock times: a change of the colliders (a water's sea keyframe while the
    // scene has storms) at the first step that ends past its tick, and a new storm-wind peak
    // (weather.gust_front), the air made again with it; so the plants below read the field and
    // the air this step has. Then the sleeping bodies under the fronts wake.
    for (impl::tracked &t : d.tracked_nodes)
      if (t.colliders->revision != t.applied && t.colliders->from_tick != 0 &&
          tick > t.colliders->from_tick && !d.off.count(t.node))
        d.apply(t, &d.warnings);
    bool gust = false;
    for (const auto &wf : d.weathers)
      gust = wf->switch_gust(tick) || gust;
    for (const auto &wf : d.weathers) // a steering wind or time scale changed live (F4)
      gust = wf->switch_steering(tick) || gust;
    if (gust)
      sync_wind();
    d.wake_in_fronts(tick, clock.fixed_dt());
    if (!d.posed.empty())
      d.pose_nodes(); // the nodes' kinematic bodies on their way to the poses the document gave
    if (d.vehicles)
      d.vehicles->before_step(tick); // the navigators' tick notes the clock tick it ran on
    if (d.people)
      d.people->before_step(); // theirs, after the cars' (whose poses it walks round)
    for (const auto &b : d.boats)
      b->before_step();
    for (const auto &wf : d.weathers)
      wf->before_step(*d.world, tick, clock.fixed_dt());
    if (before_each)
      before_each(tick);
    d.last = d.world->step();
    for (const auto &b : d.boats)
      b->after_step();
    if (d.vehicles)
      d.vehicles->after_step();
    if (after_each)
      after_each(tick);
    d.step_history.push_back(d.last.step_ms);
    d.step_history_text += (d.step_history_text.empty() ? "" : ",") + num(d.last.step_ms);
    if (d.step_history.size() > 120) {
      d.step_history.pop_front();
      const std::size_t comma = d.step_history_text.find(',');
      d.step_history_text.erase(0, comma == std::string::npos ? comma : comma + 1);
    }
    // A view draws between the last two ticks, not the first and the last of a batch.
    if (capture && i + 1 >= n)
      capture();
  }
  if (n > 0 && d.deferred)
    d.unpublished += n; // publish_due() writes them, on the host's thread
  else if (n > 0)
    publish_steps();
  return n;
}

void SceneWorld::publish_steps() {
  impl &d = *_impl;
  // What changes every step at the telemetry rate (telemetry_due), the rest each frame; the
  // vehicles first, so a watcher of the stats sees them written, and their list (a spawn, a
  // removal) at once, with the lines that list them.
  const bool due = d.telemetry_due();
  const bool listed = d.vehicles && d.vehicles->publish(due);
  d.publish_stats(due || listed);
  if (due)
    d.telemetry_tick = d.world->tick();
  for (const auto &b : d.boats)
    b->publish();
  for (const auto &wf : d.weathers)
    wf->publish();
}

void SceneWorld::set_deferred(bool on, std::function<void()> capture,
                              std::function<void()> restarted) {
  impl &d = *_impl;
  d.deferred = on;
  d.capture = on ? std::move(capture) : nullptr;
  d.restarted = on ? std::move(restarted) : nullptr;
  if (!on && d.unpublished > 0) { // what ran deferred is published now
    d.unpublished = 0;
    publish_steps();
  }
}

bool SceneWorld::deferred() const { return _impl->deferred; }

bool SceneWorld::anchored() const { return _impl->follower.has_value(); }

struct SceneWorld::saved_state::data {
  WorldVehicles::saved_state vehicles;
  std::vector<std::uint8_t> physics; // with no vehicles
  std::uint64_t physics_tick = 0;
  cvc::clock_follower follower{1, 0, 0};
  double clock_offset = 0.0, field_time = 0.0;
  ph::step_report last;
  std::vector<SceneWorld::impl::posed_node> posed; // the posed nodes' poses (their keys not kept)
};

std::uint64_t SceneWorld::saved_state::clock_tick() const {
  return d_ ? d_->follower.last_tick() : 0;
}
std::uint64_t SceneWorld::saved_state::physics_tick() const { return d_ ? d_->physics_tick : 0; }

namespace {
// Why `d`'s state can't be kept, or "".
template <class Impl> std::string unkept(const Impl &d) {
  if (!d.world)
    return "it has no physics world";
  if (!d.follower)
    return "it is not anchored on a clock (follow() has not run)";
  if (d.deferred)
    return "it steps on a holon's worker";
  if (!d.waters.empty())
    return "its water steps on its own (its sea is not kept)";
  if (d.wind_applied || !d.weathers.empty())
    return "its wind and weather step on their own (they are not kept)";
  if (d.vehicles && !d.vehicles->people().empty())
    return "people's bodies are in it";
  return {};
}
} // namespace

SceneWorld::saved_state SceneWorld::save_state() const {
  const impl &d = *_impl;
  if (const std::string why = unkept(d); !why.empty())
    throw std::runtime_error("SceneWorld::save_state: " + why);
  auto x = std::make_shared<saved_state::data>();
  if (d.vehicles)
    x->vehicles = d.vehicles->save_state();
  else
    x->physics = d.world->save();
  x->physics_tick = d.world->tick();
  x->follower = *d.follower;
  x->clock_offset = d.clock_offset;
  x->field_time = d.world->field_time();
  x->last = d.last;
  x->posed = d.posed;
  saved_state s;
  s.d_ = std::move(x);
  return s;
}

void SceneWorld::restore_state(const saved_state &s) {
  impl &d = *_impl;
  if (!s.d_)
    throw std::runtime_error("SceneWorld::restore_state: no saved state");
  if (const std::string why = unkept(d); !why.empty())
    throw std::runtime_error("SceneWorld::restore_state: " + why);
  const saved_state::data &x = *s.d_;
  if (static_cast<bool>(d.vehicles) != static_cast<bool>(x.vehicles))
    throw std::runtime_error(std::string("SceneWorld::restore_state: the saved world ") +
                             (x.vehicles ? "has" : "has no") + " vehicles, this one " +
                             (d.vehicles ? "has" : "has none"));
  if (d.follower->period() != x.follower.period() || d.follower->phase() != x.follower.phase())
    throw std::runtime_error("SceneWorld::restore_state: the saved world follows its clock "
                             "with another period or phase");
  if (x.posed.size() != d.posed.size() ||
      !std::equal(
          x.posed.begin(), x.posed.end(), d.posed.begin(),
          [](const impl::posed_node &a, const impl::posed_node &b) { return a.node == b.node; }))
    throw std::runtime_error("SceneWorld::restore_state: the saved world poses other nodes");
  if (d.vehicles)
    d.vehicles->restore_state(x.vehicles);
  else
    d.world->restore(x.physics);
  d.world->set_field_time(x.field_time);
  for (std::size_t i = 0; i < d.posed.size(); ++i) { // each its own key, the saved poses
    impl::posed_node &n = d.posed[i];
    const impl::posed_node &k = x.posed[i];
    n.seen = k.seen;
    n.track = k.track;
    n.drawn = k.drawn;
    n.moving = k.moving;
  }
  d.follower = x.follower;
  d.clock_offset = x.clock_offset;
  d.last = x.last;
  d.followed_at = std::numeric_limits<double>::quiet_NaN();
  d.telemetry_tick = std::numeric_limits<std::uint64_t>::max();
  d.telemetry_period = std::numeric_limits<std::uint64_t>::max();
}

std::uint64_t SceneWorld::publish_due(std::vector<std::string> *warnings) {
  impl &d = *_impl;
  sync(warnings ? warnings : &d.warnings);
  const std::uint64_t n = d.unpublished;
  d.unpublished = 0;
  // A world whose host's clock held where it was shows the telemetry of where it stopped, written
  // once, as follow() writes it for a world it steps itself (OW7h): after the steps a holon's
  // thread ran since the last call, which come to the host's thread a call late.
  const cvc::world_clock *host = d.clock ? d.clock : d.app ? &d.app->world_clock() : nullptr;
  const bool held = host && host->t() == d.published_at;
  d.published_at = host ? host->t() : d.published_at;
  if (n > 0)
    publish_steps();
  if (held && d.telemetry_tick != d.world->tick()) {
    if (d.vehicles)
      d.vehicles->publish(true);
    d.publish_stats(true);
    d.telemetry_tick = d.world->tick();
  }
  return n;
}

void SceneWorld::publish_stats() { _impl->publish_stats(true); }

void SceneWorld::impl::publish_stats(bool lines) {
  impl &d = *this;
  if (d.stats.empty() || !d.app)
    return;
  // Every leaf is kept resolved (impl::stat_for), and each step's ms was formatted once, when it
  // stepped (step_history_text).
  impl::stat_keys &k = d.stat_for(d.stats);
  const auto put = [](cvc::state_key &key, const std::string &v) { key.get().value(v); };
  put(k.tick, std::to_string(d.world->tick()));
  put(k.time, num(d.world->time()));
  put(k.step_ms, num(d.last.step_ms));
  put(k.bodies, std::to_string(d.world->body_count()));
  put(k.active, std::to_string(d.last.active_bodies));
  put(k.contacts, std::to_string(d.last.contacts));
  put(k.saturated, d.last.saturated ? "true" : "false");
  // The world's state hash (physics::world::state_hash, 16 hex digits), while <stats_key>.hash is
  // 1: it saves the whole world, so a test or a check asks for it.
  if (!d.hash_key.empty())
    if (cvc::state *h = k.hash_on.find(); h && h->value() == "1") {
      char buf[24];
      std::snprintf(buf, sizeof(buf), "%016llx",
                    static_cast<unsigned long long>(d.world->state_hash()));
      put(k.hash, buf);
    }
  if (!lines)
    return; // the rest at the telemetry rate
  put(k.history, d.step_history_text);
  // A line per node with bodies, in the order they were made: its bodies and the ones awake. A
  // node's bodies are made together, so a body is counted with the one before it unless its node
  // differs.
  struct node_count {
    const std::string *node;
    std::size_t bodies = 0, awake = 0;
  };
  std::vector<node_count> per;
  std::map<std::string, std::size_t> at; // a node's entry in `per`
  for (const SceneWorldBody &b : d.bodies) {
    std::size_t i = per.size();
    if (!per.empty() && *per.back().node == b.node) {
      i = per.size() - 1;
    } else if (const auto it = at.find(b.node); it != at.end()) {
      i = it->second;
    } else {
      at.emplace(b.node, i);
      per.push_back({&b.node});
    }
    ++per[i].bodies;
    if (b.moves && d.world->state(b.id).active)
      ++per[i].awake;
  }
  std::string nodes;
  for (const node_count &n : per)
    nodes += (nodes.empty() ? "" : "\n") + *n.node + "  " + std::to_string(n.bodies) + "  " +
             std::to_string(n.awake);
  put(k.nodes, nodes);
  // A line per vehicle: its speed, power, energy and the wheels' load.
  if (d.vehicles)
    put(k.vehicles, d.vehicles->stats_lines());
}

} // namespace ariadne
} // namespace cvc

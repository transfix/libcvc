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
#include <cstdlib>
#include <cvc/ariadne/arena_world.h>                // the pump of a room with an arena
#include <cvc/ariadne/bind.h>                       // resolve_bind
#include <cvc/ariadne/conference/room_arena.h>      // ... and its leaves
#include <cvc/ariadne/conference/room_avatar.h>     // each reserve
#include <cvc/ariadne/conference/room_entities.h>   // entity pids, the entities section
#include <cvc/ariadne/conference/room_intrinsics.h> // room_participant_path, room_roster
#include <cvc/ariadne/conference/room_rules.h>      // the world rules sections
#include <cvc/ariadne/conference/room_scene.h>      // read_scene_objects, scene_stamp
#include <cvc/ariadne/data.h>                       // kDataRoot: a generated world's dataset
#include <cvc/ariadne/holon.h>                      // cvc::ariadne::holon (server_pump)
#include <cvc/ariadne/holon_sync.h>
#include <cvc/ariadne/loader.h>                // load_file: the world document
#include <cvc/ariadne/scene_generated_world.h> // generated_world_data_name
#include <cvc/ariadne/scene_water.h>           // the relay's seas (OW5q)
#include <cvc/ariadne/scene_weather.h>         // the relay's storms (OW5q)
#include <cvc/ariadne/scene_world.h>           // world_replica's world
#include <cvc/ariadne/shown_clock.h>           // the relay's time, shown (OW5q)
#include <cvc/ariadne/uri.h>                   // resolve
#include <cvc/ariadne/world_pack.h>            // world_replica's packs
#include <cvc/ariadne/world_vehicles.h>        // vehicle_ground_height
#include <cvc/core/app.h>
#include <cvc/core/sim_tick.h> // the room's rate (on_room_clock)
#include <cvc/physics/types.h> // vec3, quat
#include <cvc/physics/world.h> // the replica world's water (snapshot)
#include <cvc/state/state.h>   // cvc::state, SEPARATOR, findDescendant
#include <initializer_list>
#include <limits>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {

namespace {

// The bind prefix a world_replica builds its world under: its keys (the world switch, a dataset's)
// apart from the client's document.
constexpr const char *kReplicaPrefix = "world_replica";

// Round-trip-safe double text (17 significant digits exactly recovers a binary64),
// portable across every CI toolchain (no std::to_chars floating-point dependency).
std::string fmt(double d) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.17g", d);
  return std::string(buf);
}

// A leaf path <participant>.<segs...>, joined with cvc::state::SEPARATOR (never an
// embedded literal separator, so this holds whatever SEPARATOR is).
std::string leaf(const std::string &room, const std::string &pid,
                 std::initializer_list<const char *> segs) {
  std::string s = conference::room_participant_path(room, pid);
  for (const char *seg : segs) {
    s += cvc::state::SEPARATOR;
    s += seg;
  }
  return s;
}

// touch-before-value, so a just-created node's first write is not lost to the
// distributed-state adapter's attach race (the room tree's set_replicated idiom). Every call
// re-sends the leaf, changed or not, which is what an intent wants: proposing it again reaches a
// relay whose copy has diverged. Poses use set_pose_leaf instead.
void set_replicated(cvc::app &app, const std::string &path, const std::string &val) {
  cvc::state &n = app.root()(path);
  n.touch();
  n.value(val);
}

// The reads pin the node they read: a connection's thread applies its peer's deletes to the tree
// itself, so a bare state* may be freed under the pump. The pose writes below walk bare: `pose` is
// the relay's (room_write_gate), and only the thread that writes it removes it.
double read_double(cvc::app &app, const std::string &path) {
  const cvc::state::state_ptr n = app.root().findDescendantShared(path);
  return n ? std::strtod(n->value().c_str(), nullptr) : 0.0;
}
bool node_present(cvc::app &app, const std::string &path) {
  return static_cast<bool>(app.root().findDescendantShared(path));
}
bool leaf_valued(cvc::app &app, const std::string &path) {
  const cvc::state::state_ptr n = app.root().findDescendantShared(path);
  return n && !n->value().empty();
}

// A pose leaf write that journals ONE mutation, where set_replicated journals two for a leaf whose
// value changes (touch fires valueChanged, then value() fires it again), doubling pose egress,
// backfill and journal growth. A leaf that is new, or exists but has never held a value, may not
// be observed by the distributed-state adapter yet (creating a node signals nothing; the adapter
// attaches it on the childChanged a touch emits), so it keeps touch-before-value and its value is
// the one write that journals. A leaf with a value is observed: a new value alone journals. FORCE
// re-sends an unchanged leaf with a touch (one mutation carrying the current value, for a peer
// that missed it); without it an unchanged leaf costs nothing.
void set_pose_leaf(cvc::app &app, const std::string &path, const std::string &val, bool force) {
  cvc::state *n = app.root().findDescendant(path);
  const std::string cur = n ? n->value() : std::string();
  if (cur.empty()) {
    cvc::state &m = n ? *n : app.root()(path);
    m.touch();
    m.value(val);
  } else if (cur != val) {
    n->value(val);
  } else if (force) {
    n->touch();
  }
}

// set_pose_leaf unless the leaf already holds V to within kPoseEpsilon; true when it wrote. A
// resting rigid body jitters in its last float bits every step; that is not news worth a write.
constexpr double kPoseEpsilon = 1e-4; // m, m/s, quaternion units
bool set_if_changed(cvc::app &app, const std::string &path, double v) {
  if (cvc::state *n = app.root().findDescendant(path);
      n && !n->value().empty() &&
      std::fabs(std::strtod(n->value().c_str(), nullptr) - v) <= kPoseEpsilon)
    return false;
  set_pose_leaf(app, path, fmt(v), /*force=*/false);
  return true;
}

} // namespace

void write_pose(cvc::app &app, const std::string &room, const std::string &pid,
                const cvc::physics::body_state &s, std::uint64_t server_tick,
                std::uint64_t heartbeat_ticks) {
  // Heartbeat 0 is the forced rewrite: every leaf goes out (once), changed or not.
  const bool all = heartbeat_ticks == 0;
  bool changed = false;
  const auto put = [&](std::initializer_list<const char *> parts, double v) {
    const std::string path = leaf(room, pid, parts);
    if (all)
      set_pose_leaf(app, path, fmt(v), /*force=*/true), changed = true;
    else
      changed = set_if_changed(app, path, v) || changed;
  };
  put({"pose", "pos", "x"}, s.position.x);
  put({"pose", "pos", "y"}, s.position.y);
  put({"pose", "pos", "z"}, s.position.z);
  put({"pose", "orient", "w"}, s.rotation.w);
  put({"pose", "orient", "x"}, s.rotation.x);
  put({"pose", "orient", "y"}, s.rotation.y);
  put({"pose", "orient", "z"}, s.rotation.z);
  put({"pose", "vel", "lin", "x"}, s.linear_velocity.x);
  put({"pose", "vel", "lin", "y"}, s.linear_velocity.y);
  put({"pose", "vel", "lin", "z"}, s.linear_velocity.z);
  put({"pose", "vel", "ang", "x"}, s.angular_velocity.x);
  put({"pose", "vel", "ang", "y"}, s.angular_velocity.y);
  put({"pose", "vel", "ang", "z"}, s.angular_velocity.z);
  const std::string tick_path = leaf(room, pid, {"pose", "server_tick"});
  if (!changed) {
    // Nothing moved: re-stamp only on the heartbeat (clients re-align their clocks on it).
    cvc::state *t = app.root().findDescendant(tick_path);
    const std::uint64_t last = t ? std::strtoull(t->value().c_str(), nullptr, 10) : 0;
    if (t && server_tick >= last && server_tick - last < heartbeat_ticks)
      return;
  }
  set_pose_leaf(app, tick_path, std::to_string(static_cast<unsigned long long>(server_tick)), all);
}

bool read_pose(cvc::app &app, const std::string &room, const std::string &pid,
               cvc::physics::body_state &out, std::uint64_t &out_server_tick) {
  // A sample is whole once its position, orientation and tick have all arrived: the leaves
  // replicate one by one (live mutations, or a push's entries), so a reader can catch a subtree
  // half applied -- a position with no orientation yet, which is no rotation at all, or no tick.
  const std::string tick_path = leaf(room, pid, {"pose", "server_tick"});
  if (!leaf_valued(app, leaf(room, pid, {"pose", "pos", "x"})) ||
      !leaf_valued(app, leaf(room, pid, {"pose", "orient", "w"})) || !leaf_valued(app, tick_path))
    return false; // the pose subtree has not been (wholly) written/replicated yet
  cvc::physics::body_state s;
  s.position = {read_double(app, leaf(room, pid, {"pose", "pos", "x"})),
                read_double(app, leaf(room, pid, {"pose", "pos", "y"})),
                read_double(app, leaf(room, pid, {"pose", "pos", "z"}))};
  s.rotation = {read_double(app, leaf(room, pid, {"pose", "orient", "w"})),
                read_double(app, leaf(room, pid, {"pose", "orient", "x"})),
                read_double(app, leaf(room, pid, {"pose", "orient", "y"})),
                read_double(app, leaf(room, pid, {"pose", "orient", "z"}))};
  const double qn = std::sqrt(s.rotation.w * s.rotation.w + s.rotation.x * s.rotation.x +
                              s.rotation.y * s.rotation.y + s.rotation.z * s.rotation.z);
  if (!std::isfinite(qn) || qn < 1e-6)
    return false; // malformed, or caught between its orientation leaves
  s.rotation = {s.rotation.w / qn, s.rotation.x / qn, s.rotation.y / qn, s.rotation.z / qn};
  s.linear_velocity = {read_double(app, leaf(room, pid, {"pose", "vel", "lin", "x"})),
                       read_double(app, leaf(room, pid, {"pose", "vel", "lin", "y"})),
                       read_double(app, leaf(room, pid, {"pose", "vel", "lin", "z"}))};
  s.angular_velocity = {read_double(app, leaf(room, pid, {"pose", "vel", "ang", "x"})),
                        read_double(app, leaf(room, pid, {"pose", "vel", "ang", "y"})),
                        read_double(app, leaf(room, pid, {"pose", "vel", "ang", "z"}))};
  s.active = true;
  const cvc::state::state_ptr t = app.root().findDescendantShared(tick_path);
  out = s;
  out_server_tick =
      t ? static_cast<std::uint64_t>(std::strtoull(t->value().c_str(), nullptr, 10)) : 0;
  return true;
}

void write_intent(cvc::app &app, const std::string &room, const std::string &pid,
                  const avatar_intent &intent, std::uint64_t tick) {
  set_replicated(app, leaf(room, pid, {"intent", "move", "x"}), fmt(intent.move.x));
  set_replicated(app, leaf(room, pid, {"intent", "move", "y"}), fmt(intent.move.y));
  set_replicated(app, leaf(room, pid, {"intent", "move", "z"}), fmt(intent.move.z));
  set_replicated(app, leaf(room, pid, {"intent", "yaw"}), fmt(intent.yaw));
  // The drive axes (a vehicle the participant drives; shares, avatar_intent), "nan" when it has
  // none, and the walker's jump.
  set_replicated(app, leaf(room, pid, {"intent", "steer"}), fmt(intent.steer));
  set_replicated(app, leaf(room, pid, {"intent", "throttle"}), fmt(intent.throttle));
  set_replicated(app, leaf(room, pid, {"intent", "brake"}), fmt(intent.brake));
  set_replicated(app, leaf(room, pid, {"intent", "jump"}), intent.jump ? "1" : "0");
  set_replicated(app, leaf(room, pid, {"intent", "tick"}),
                 std::to_string(static_cast<unsigned long long>(tick)));
}

bool read_intent(cvc::app &app, const std::string &room, const std::string &pid, avatar_intent &out,
                 std::uint64_t *out_tick) {
  if (!node_present(app, leaf(room, pid, {"intent", "move", "x"})))
    return false;
  out.move = {read_double(app, leaf(room, pid, {"intent", "move", "x"})),
              read_double(app, leaf(room, pid, {"intent", "move", "y"})),
              read_double(app, leaf(room, pid, {"intent", "move", "z"}))};
  out.yaw = read_double(app, leaf(room, pid, {"intent", "yaw"}));
  // The drive axes: absent (an older client) is none.
  const auto axis = [&](const char *name) {
    const std::string path = leaf(room, pid, {"intent", name});
    return node_present(app, path) ? read_double(app, path)
                                   : std::numeric_limits<double>::quiet_NaN();
  };
  out.steer = axis("steer");
  out.throttle = axis("throttle");
  out.brake = axis("brake");
  const double jump = axis("jump");
  out.jump = std::isfinite(jump) && jump != 0.0;
  if (out_tick) {
    const cvc::state::state_ptr t =
        app.root().findDescendantShared(leaf(room, pid, {"intent", "tick"}));
    *out_tick = t ? std::strtoull(t->value().c_str(), nullptr, 10) : 0;
  }
  return true;
}

std::uint64_t request_drive(cvc::app &app, const std::string &room, const std::string &pid,
                            std::uint64_t entity) {
  const std::string path = leaf(room, pid, {"drive"});
  std::uint64_t seq = read_drive_status(app, room, pid).seq;
  if (const cvc::state::state_ptr n = app.root().findDescendantShared(path))
    seq = std::max<std::uint64_t>(seq, std::strtoull(n->value().c_str(), nullptr, 10));
  ++seq;
  set_replicated(app, path,
                 std::to_string(static_cast<unsigned long long>(seq)) + ":" +
                     std::to_string(static_cast<unsigned long long>(entity)));
  return seq;
}

std::uint64_t read_driving(cvc::app &app, const std::string &room, const std::string &pid) {
  const cvc::state::state_ptr n = app.root().findDescendantShared(leaf(room, pid, {"driving"}));
  return n ? std::strtoull(n->value().c_str(), nullptr, 10) : 0;
}

drive_status read_drive_status(cvc::app &app, const std::string &room, const std::string &pid) {
  drive_status out;
  const cvc::state::state_ptr n =
      app.root().findDescendantShared(leaf(room, pid, {"drive_status"}));
  if (!n)
    return out;
  const std::string v = n->value();
  char *end = nullptr;
  out.seq = std::strtoull(v.c_str(), &end, 10);
  const std::string rest = end ? std::string(end) : std::string();
  out.ok = rest == " ok";
  const std::string refused = " refused: ";
  if (rest.compare(0, refused.size(), refused) == 0)
    out.why = rest.substr(refused.size());
  return out;
}

void serve_drive(holon &h, cvc::app &app, const std::string &room, const std::string &pid) {
  // A new ask: "<seq>:<entity>", answered once (its seq in drive_status).
  if (const cvc::state::state_ptr ask =
          app.root().findDescendantShared(leaf(room, pid, {"drive"}))) {
    const std::string v = ask->value();
    const std::size_t colon = v.find(':');
    char *end = nullptr;
    const std::uint64_t seq = colon == std::string::npos ? 0 : std::strtoull(v.c_str(), &end, 10);
    if (seq != 0 && end == v.c_str() + colon && read_drive_status(app, room, pid).seq != seq) {
      const std::uint64_t entity = std::strtoull(v.c_str() + colon + 1, nullptr, 10);
      std::string why;
      const bool ok = h.get_in(pid, entity, &why);
      set_replicated(app, leaf(room, pid, {"drive_status"}),
                     std::to_string(static_cast<unsigned long long>(seq)) +
                         (ok ? std::string(" ok") : " refused: " + why));
    }
  }
  // What it drives, when that changed (a get-in, a get-out, the vehicle gone); nothing written for
  // one that never drove.
  const std::uint64_t now = h.drives(pid);
  const std::string driving = leaf(room, pid, {"driving"});
  if (node_present(app, driving) ? read_driving(app, room, pid) != now : now != 0)
    set_replicated(app, driving, std::to_string(static_cast<unsigned long long>(now)));
}

void request_archetype(cvc::app &app, const std::string &room, const std::string &pid,
                       const std::string &archetype) {
  set_replicated(app, leaf(room, pid, {"avatar", "archetype"}), archetype);
}

std::string read_requested_archetype(cvc::app &app, const std::string &room,
                                     const std::string &pid) {
  const cvc::state::state_ptr n =
      app.root().findDescendantShared(leaf(room, pid, {"avatar", "archetype"}));
  return n ? n->value() : std::string();
}

archetype_status read_archetype_status(cvc::app &app, const std::string &room,
                                       const std::string &pid) {
  // "<archetype>:ok" or "<archetype>:refused: <why>"
  archetype_status out;
  const cvc::state::state_ptr n =
      app.root().findDescendantShared(leaf(room, pid, {"archetype_status"}));
  if (!n || n->value().empty())
    return out;
  const std::string v = n->value();
  const std::size_t colon = v.find(':');
  if (colon == std::string::npos)
    return out;
  out.answered = true;
  out.archetype = v.substr(0, colon);
  const std::string rest = v.substr(colon + 1);
  out.ok = rest == "ok";
  const std::string refused = "refused: ";
  if (rest.compare(0, refused.size(), refused) == 0)
    out.why = rest.substr(refused.size());
  return out;
}

void serve_archetype(holon &h, cvc::app &app, const std::string &room, const std::string &pid) {
  const std::string want = read_requested_archetype(app, room, pid);
  const archetype_status st = read_archetype_status(app, room, pid);
  // Ruled on already (a refusal waits for a new ask) -- unless it is a person granted that this
  // holon does not have it as (one built again: a new rate), which it is given again.
  const avatar_archetype *person = want.empty() ? nullptr : h.rules().find_avatar(want);
  const bool lost = st.ok && person && person->vehicle.empty() && h.archetype_of(pid) != want;
  if (st.answered && st.archetype == want && !lost)
    return;
  std::string why;
  const bool ok = h.set_archetype(pid, want, &why);
  // Said when it was asked for, refused, made a vehicle, or back to the first after another: a
  // person who never asked writes nothing.
  if (!want.empty() || !ok || h.embodies(pid) != 0 || st.answered)
    set_replicated(app, leaf(room, pid, {"archetype_status"}),
                   want + (ok ? std::string(":ok") : ":refused: " + why));
}

std::uint64_t drive_target(const entity_playout &entities, const cvc::physics::vec3 &feet,
                           double facing, double *out_gap) {
  std::uint64_t best = 0;
  double best_score = 1e300, best_gap = 0.0;
  for (const conference::room_entity &e : entities.entities()) {
    cvc::physics::pose at;
    if (!e.drivable || !e.avatar.empty() || !entities.pose(e.id, at))
      continue; // someone's body is not a ride
    // Its feet to the chassis box, in the vehicle's frame, in plan (holon::get_in's rule).
    const cvc::physics::quat &q = at.rotation;
    const double yaw =
        std::atan2(2.0 * (q.w * q.z + q.x * q.y), 1.0 - 2.0 * (q.y * q.y + q.z * q.z));
    const double dx = feet.x - at.position.x, dy = feet.y - at.position.y;
    const double c = std::cos(yaw), s = std::sin(yaw);
    const double lx = c * dx + s * dy, ly = -s * dx + c * dy;
    const double gap = std::hypot(std::max(0.0, std::fabs(lx) - 0.5 * e.size[0]),
                                  std::max(0.0, std::fabs(ly) - 0.5 * e.size[1]));
    if (gap > e.reach)
      continue;
    // Ahead of it first: one behind it scores as if a reach further away.
    const bool ahead = -dx * std::cos(facing) - dy * std::sin(facing) >= 0.0;
    const double score = gap + (ahead ? 0.0 : e.reach);
    if (score < best_score) {
      best = e.id;
      best_score = score;
      best_gap = gap;
    }
  }
  if (out_gap)
    *out_gap = best_gap;
  return best;
}

bool read_current_intent(cvc::app &app, const std::string &room, const std::string &pid,
                         std::uint64_t proposed_tick, avatar_intent &out) {
  avatar_intent tree;
  std::uint64_t stamp = 0;
  if (!read_intent(app, room, pid, tree, &stamp))
    return false;
  if (stamp != 0 && stamp < proposed_tick)
    return false; // an echo of an earlier proposal
  out = tree;
  return true;
}

holon_config room_holon_config() {
  holon_config cfg;
  cfg.physics = true; // the rest is the room's: its rules sections (sync_rules)
  return cfg;
}

holon_config room_holon_config(double hz) {
  return hz > 0.0 ? holon_config_at(room_holon_config(), hz) : room_holon_config();
}

holon_config room_holon_config(cvc::app &app, const std::string &room) {
  return room_holon_config(conference::read_room_clock(app, room));
}

std::vector<carried_participant> carry_participants(const holon &h) {
  std::vector<carried_participant> out;
  for (const holon::entity &e : h.entities()) {
    if (e.id.rfind("p:", 0) != 0)
      continue;
    carried_participant c;
    c.pid = e.id.substr(2);
    c.feet = e.state;
    c.feet.linear_velocity = {0.0, 0.0, 0.0};
    c.feet.angular_velocity = {0.0, 0.0, 0.0};
    c.archetype = h.archetype_of(c.pid);
    avatar_energy en;
    if (h.energy(c.pid, en)) {
      c.has_reserve = true;
      c.reserve = en.reserve;
    }
    out.push_back(std::move(c));
  }
  return out;
}

void restore_participants(holon &h, const std::vector<carried_participant> &carried) {
  for (const carried_participant &c : carried) {
    h.add_participant(c.pid, /*local=*/false, c.feet);
    if (!c.archetype.empty())
      h.set_archetype(c.pid, c.archetype);
    if (c.has_reserve)
      h.set_reserve(c.pid, c.reserve);
  }
}

bool on_room_clock(const holon &h, cvc::app &app, const std::string &room) {
  const double hz = conference::read_room_clock(app, room);
  const double quantum = cvc::sim_quantum(hz > 0.0 ? hz : cvc::kSimRateDefault);
  return std::fabs(h.clock().fixed_dt() - quantum) < 1e-12;
}

std::vector<avatar_static> room_statics(cvc::app &app, const std::string &room) {
  constexpr double kDeg = 3.14159265358979323846 / 180.0;
  const auto axis_quat = [](double rad, int axis) {
    cvc::physics::quat q{std::cos(0.5 * rad), 0.0, 0.0, 0.0};
    (axis == 0 ? q.x : axis == 1 ? q.y : q.z) = std::sin(0.5 * rad);
    return q;
  };
  const auto mul = [](const cvc::physics::quat &a, const cvc::physics::quat &b) {
    return cvc::physics::quat{a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
                              a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                              a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                              a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
  };
  std::vector<avatar_static> out;
  for (const cvc::ariadne::SceneNode &n : conference::read_scene_objects(app, room)) {
    avatar_static s;
    s.center = {n.position[0], n.position[1], n.position[2]};
    // X, then Y, then Z: q = qz * qy * qx.
    s.rotation = mul(axis_quat(n.rotation[2] * kDeg, 2),
                     mul(axis_quat(n.rotation[1] * kDeg, 1), axis_quat(n.rotation[0] * kDeg, 0)));
    if (n.source_primitive == "plane") {
      // A slab 0.2 m thick whose top face is the plane: the ground.
      constexpr double kSlab = 0.1;
      s.ground = true;
      s.half_extents = {0.5 * n.plane_size * n.scale[0], 0.5 * n.plane_size * n.scale[1], kSlab};
      s.center.z -= kSlab;
    } else if (n.source_primitive == "box") {
      s.half_extents = {0.5 * n.box_size[0] * n.scale[0], 0.5 * n.box_size[1] * n.scale[1],
                        0.5 * n.box_size[2] * n.scale[2]};
    } else if (n.source_primitive == "sphere") {
      s.type = avatar_static::kind::sphere;
      s.radius = n.sphere_radius * std::max({n.scale[0], n.scale[1], n.scale[2]});
    } else {
      continue; // a mesh file: no physical shape yet
    }
    out.push_back(s);
  }
  return out;
}

namespace {
// Physics: reload the statics when the room scene changed (its stamp moved: a new revision, or a
// restarted relay's revision 1 under a new epoch).
void sync_statics(holon &h, cvc::app &app, const std::string &room,
                  world_replica *world = nullptr) {
  if (!h.physics())
    return;
  // The world document's statics, once this client holds the relay's document (OW5c).
  if (world) {
    world->pump(app, room, &h.clock()); // on the relay's ticks, as the holon counts them
    if (world->ground_revision() != h.vehicle_ground_revision())
      h.set_vehicle_ground(world->ground(), world->ground_revision()); // OW5g
    if (world->ready()) {
      if (!world->stamp().same(h.statics_stamp()))
        h.set_statics(world->statics(), world->stamp(), world->water());
      // The relay's sea grew (OW5q): the boat's model floats on it after the tick it went in after.
      if (world->water_revision() != h.water_revision())
        h.set_water(world->water(), world->water_from_tick(), world->water_revision());
      return;
    }
  }
  const section_stamp s = conference::scene_stamp(app, room);
  if (s.written() && !s.same(h.statics_stamp()))
    h.set_statics(room_statics(app, room), s);
}
} // namespace

namespace {

// The room's rules sections (room_rules.h) into H, each whenever its stamp moves: the relay's holon
// and each client's run under the same ones, read from the same leaves, each from its activation
// tick (holon::set_physics). Controllers before the archetypes that name them.
void sync_rules(holon &h, cvc::app &app, const std::string &room) {
  if (const section_stamp s = conference::room_physics_stamp(app, room);
      s.written() && !s.same(h.rules_stamp(rules_section::physics))) {
    world_physics p;
    if (conference::read_room_physics(app, room, p))
      h.set_physics(p, s);
  }
  if (const section_stamp s = conference::room_controllers_stamp(app, room);
      s.written() && !s.same(h.rules_stamp(rules_section::controllers))) {
    std::vector<avatar_controller> c;
    if (conference::read_room_controllers(app, room, c))
      h.set_controllers(c, s);
  }
  if (const section_stamp s = conference::avatar_archetypes_stamp(app, room);
      s.written() && !s.same(h.rules_stamp(rules_section::archetypes))) {
    std::vector<avatar_archetype> a;
    if (conference::read_avatar_archetypes(app, room, a))
      h.set_archetypes(a, s);
  }
  if (const section_stamp s = conference::avatar_policy_stamp(app, room);
      s.written() && !s.same(h.rules_stamp(rules_section::policy))) {
    avatar_policy p;
    avatar_shared_policy shared = h.rules().shared_reserve;
    if (conference::read_avatar_policy(app, room, p) &&
        conference::read_avatar_shared_policy(app, room, shared))
      h.set_policy(p, shared, s);
  }
}

// Publish PID's reserve when it has moved by half a percent of the most it can hold, when it
// first empties or fills, and otherwise every HEARTBEAT ticks while it still differs from the
// published one. A reserve that has stopped moving (full, at rest) needs no re-stamp: the client's
// prediction refills to the same value, and it was corrected on the way there.
void write_reserve(holon &h, cvc::app &app, const std::string &room, const std::string &pid,
                   std::uint64_t heartbeat) {
  avatar_energy e;
  if (!h.energy(pid, e))
    return;
  double last = 0.0;
  std::uint64_t last_tick = 0;
  const bool have = conference::read_avatar_reserve(app, room, pid, last, last_tick);
  const double full = h.energy_policy().reserve_max;
  const double now = std::floor(e.reserve + 0.5); // published in whole joules
  const bool moved = !have || std::fabs(now - last) >= 0.005 * full ||
                     ((now == 0.0 || now == std::floor(full + 0.5)) && now != last);
  const bool beat = h.tick() < last_tick || (now != last && h.tick() - last_tick >= heartbeat);
  if (moved || beat)
    conference::write_avatar_reserve(app, room, pid, e.reserve, h.tick());
}

// Publish the room's shared reserve when the share its refills give changes, when its level has
// moved by half a percent of what it holds, and otherwise every HEARTBEAT ticks while it still
// differs from the published one.
void write_shared(holon &h, cvc::app &app, const std::string &room, std::uint64_t heartbeat) {
  avatar_shared_reserve sr;
  if (!h.shared_reserve(sr) || !h.rules().shared_reserve.enabled)
    return;
  double level = 0.0, share = 1.0;
  std::uint64_t last_tick = 0;
  const bool have = conference::read_shared_reserve(app, room, level, share, last_tick);
  const double now = std::floor(sr.level + 0.5); // published in whole joules
  const double cap = h.rules().shared_reserve.capacity;
  const bool moved = !have || std::fabs(sr.share - share) >= 5e-5 ||
                     std::fabs(now - level) >= 0.005 * cap ||
                     ((now == 0.0 || now == std::floor(cap + 0.5)) && now != level);
  const bool beat = h.tick() < last_tick || (now != level && h.tick() - last_tick >= heartbeat);
  if (moved || beat)
    conference::write_shared_reserve(app, room, sr.level, sr.share, h.tick());
}

// What the robot the relay runs for PID draws (humanoid@1), every PERIOD ticks: for its owner's
// Avatar window, whose own world may run only a box in its place.
void write_robot_energy(holon &h, cvc::app &app, const std::string &room, const std::string &pid,
                        std::uint64_t period) {
  avatar_energy e;
  if (!h.energy(pid, e) || !(e.robot_mass > 0.0))
    return;
  conference::avatar_robot_energy last;
  if (h.tick() % period != 0 && conference::read_avatar_robot_energy(app, room, pid, last))
    return;
  conference::write_avatar_robot_energy(app, room, pid, conference::avatar_robot_energy_of(e));
}

} // namespace

void write_spawn_near(cvc::app &app, const std::string &room, const std::string &pid,
                      const spawn_hint &hint) {
  set_replicated(app, leaf(room, pid, {"spawn_near", "x"}), fmt(hint.x));
  set_replicated(app, leaf(room, pid, {"spawn_near", "y"}), fmt(hint.y));
  set_replicated(app, leaf(room, pid, {"spawn_near", "heading"}), fmt(hint.heading));
  set_replicated(app, leaf(room, pid, {"spawn_near", "sha256"}), hint.sha256);
}

bool read_spawn_near(cvc::app &app, const std::string &room, const std::string &pid,
                     spawn_hint &out) {
  const std::string x = leaf(room, pid, {"spawn_near", "x"});
  const std::string y = leaf(room, pid, {"spawn_near", "y"});
  const cvc::state::state_ptr sha =
      app.root().findDescendantShared(leaf(room, pid, {"spawn_near", "sha256"}));
  if (!leaf_valued(app, x) || !leaf_valued(app, y) || !sha || sha->value().empty())
    return false;
  out.x = read_double(app, x);
  out.y = read_double(app, y);
  out.heading = read_double(app, leaf(room, pid, {"spawn_near", "heading"}));
  out.sha256 = sha->value();
  return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.heading);
}

cvc::physics::body_state join_spawn(holon &h, cvc::app &app, const std::string &room,
                                    const std::string &pid) {
  spawn_hint hint;
  conference::room_world_source src;
  if (h.avatar_spawns().near_ok && read_spawn_near(app, room, pid, hint) &&
      conference::read_room_world_source(app, room, src) && !src.sha256.empty() &&
      src.sha256 == hint.sha256)
    return h.placed(hint.x, hint.y, hint.heading);
  return h.spawn_for(pid);
}

namespace {
// server_pump's frame for a holon that runs GAME (holon::attach_arena): who is in the room, what
// they ask of the game and their intents; the steps; and the game's leaves. No participant has an
// avatar, so the room's scene, its rules, the poses, the vehicles and the reserves have no part.
void arena_pump(holon &h, arena_world &game, cvc::app &app, const std::string &room, double wall_dt,
                bool advance) {
  std::vector<conference::room_participant> roster = conference::room_roster(app, room);
  std::sort(roster.begin(), roster.end(),
            [](const auto &a, const auto &b) { return a.pid < b.pid; }); // the order events go in
  std::vector<arena_world::attendee> here;
  here.reserve(roster.size());
  std::set<std::string> present;
  for (const conference::room_participant &p : roster) {
    present.insert(p.pid);
    if (!h.has_participant(p.pid))
      h.add_participant(p.pid, /*local=*/false, {});
    arena_world::attendee a;
    a.pid = p.pid;
    avatar_intent in;
    std::uint64_t stamp = 0;
    if (read_intent(app, room, p.pid, in, &stamp)) {
      a.proposed = arena_world::proposal_of(in, stamp);
      if (!game.leftover(p.pid, a.proposed)) {
        if (stamp == 0)
          h.set_intent(p.pid, in);
        else
          h.queue_intent(p.pid, in, stamp);
      }
    }
    a.seat = conference::read_arena_seat_request(app, room, p.pid);
    a.pause = conference::read_arena_pause_request(app, room, p.pid);
    here.push_back(std::move(a));
  }
  for (const std::string &pid : h.participants())
    if (!present.count(pid))
      h.remove_participant(pid);
  std::vector<std::string> stalled;
  game.attend(here, &stalled);
  for (const std::string &pid : stalled)
    h.drop_intents(pid); // or the axis it left full would come back with it
  if (advance)
    h.advance(wall_dt);
  conference::write_room_arena(app, room, game);
}
} // namespace

void server_pump(holon &h, cvc::app &app, const std::string &room, double wall_dt, bool write_poses,
                 double pose_heartbeat_s, bool advance) {
  if (arena_world *game = h.attached_arena()) {
    arena_pump(h, *game, app, room, wall_dt, advance);
    return;
  }
  sync_statics(h, app, room);
  sync_rules(h, app, room);
  // The present participants, straight from the replicated room tree.
  const std::vector<conference::room_participant> roster = conference::room_roster(app, room);
  // Add any newcomer at a spawn point (holon::spawn_for: the world's avatar spawns, else the
  // 4 m golden-angle ring round the origin, its feet on the ground there) -- then feed each
  // one's latest proposed intent to the holon.
  for (const conference::room_participant &p : roster) {
    if (!h.has_participant(p.pid))
      h.add_participant(p.pid, /*local=*/false, join_spawn(h, app, room, p.pid));
    avatar_intent in;
    std::uint64_t stamp = 0;
    if (read_intent(app, room, p.pid, in, &stamp)) {
      if (stamp != 0)
        h.queue_intent(p.pid, in, stamp); // applied at its tick (no-op when already queued)
      else
        h.set_intent(p.pid, in); // untimed (a DSL verb, a departure's reset): at once
    }
  }
  // Drop anyone who left (room_leave): the holon stops integrating them, and a later rejoin under
  // the same id respawns them at a spawn point rather than wherever a stale intent carried them.
  std::set<std::string> present;
  for (const conference::room_participant &p : roster)
    present.insert(p.pid);
  for (const std::string &pid : h.participants())
    if (!present.count(pid))
      h.remove_participant(pid);
  // Each one's archetype (a vehicle is its body), then getting in and out of the world's vehicles
  // (section 18.6).
  for (const conference::room_participant &p : roster) {
    serve_archetype(h, app, room, p.pid);
    serve_drive(h, app, room, p.pid);
  }
  // One authoritative frame, unless the holon's owner steps it.
  if (advance)
    h.advance(wall_dt);
  // Publish each participant's authoritative pose (these are local writes on the
  // relay's shard; the caller fans them to the clients): what changed, and a
  // heartbeat of POSE_HEARTBEAT_S for an avatar standing still -- unless the caller
  // streams the poses this step (WRITE_POSES false).
  const std::uint64_t heartbeat =
      std::max<std::uint64_t>(1, static_cast<std::uint64_t>(1.0 / h.clock().fixed_dt()));
  const auto pose_heartbeat = std::max<std::uint64_t>(
      1, static_cast<std::uint64_t>(std::llround(pose_heartbeat_s / h.clock().fixed_dt())));
  if (write_poses)
    for (const conference::room_participant &p : roster)
      write_pose(app, room, p.pid, h.state(p.pid), h.tick(), pose_heartbeat);
  // And each one's reserve, every step: no snapshot carries it, and write_reserve thins it by its
  // own rule, not the poses'. A robot's draw, every half second. And its motion (walker@2), when
  // it changes. (A humanoid's joint block
  // rides the pose stream: room_pose_relay.)
  const auto robot_period = std::max<std::uint64_t>(
      1, static_cast<std::uint64_t>(std::llround(0.5 / h.clock().fixed_dt())));
  write_shared(h, app, room, 5 * heartbeat); // and what every battery refills from
  for (const conference::room_participant &p : roster) {
    write_reserve(h, app, room, p.pid, 5 * heartbeat);
    write_robot_energy(h, app, room, p.pid, robot_period);
    avatar_motion m;
    if (h.motion(p.pid, m))
      conference::write_avatar_motion(app, room, p.pid, m);
  }
}

namespace {
// client_pump's ENTITIES: each one shown that SELF_PID does not drive or embody, held where it is
// shown; the rest released.
void hold_entities(holon &h, cvc::app &app, const std::string &room, const std::string &self_pid,
                   const entity_playout *entities) {
  std::set<std::uint64_t> keep;
  std::set<std::string> aboard; // the peers a vehicle shown carries (OW5p: their pose is its)
  if (entities && h.physics()) {
    const std::uint64_t driving = read_driving(app, room, self_pid);
    for (const conference::room_entity &e : entities->entities()) {
      if (!e.driver.empty())
        aboard.insert(e.driver);
      if (!e.avatar.empty())
        aboard.insert(e.avatar);
      if (e.id == driving || e.driver == self_pid || e.avatar == self_pid)
        continue;
      cvc::physics::body_state at;
      // Its mass when the relay's world can push it (a jolt vehicle, a dynamic plant's box: its
      // model's numbers carry it), else a kinematic box (OW5o).
      const double mass = e.dynamics.valid() ? e.dynamics.mass : 0.0;
      if (entities->state(e.id, at) && h.hold_entity(e.id, e.size, at, mass))
        keep.insert(e.id);
    }
  }
  for (std::uint64_t id : h.held_entities())
    if (!keep.count(id))
      h.release_entity(id);
  for (const std::string &pid : h.participants())
    if (pid != self_pid)
      h.set_aboard(pid, aboard.count(pid) != 0);
}
} // namespace

void client_pump(holon &h, cvc::app &app, const std::string &room, const std::string &self_pid,
                 double wall_dt, const entity_playout *entities, world_replica *world) {
  if (world) // the relay's wakes, in the water sync_statics hands the holon (C6)
    world->follow_wakes(app, room, h, entities, self_pid);
  sync_statics(h, app, room, world);
  sync_rules(h, app, room);
  const std::vector<conference::room_participant> roster = conference::room_roster(app, room);
  std::set<std::string> present;
  for (const conference::room_participant &p : roster) {
    present.insert(p.pid);
    cvc::physics::body_state s;
    std::uint64_t server_tick = 0;
    bool have = read_pose(app, room, p.pid, s, server_tick);
    // A peer back after leaving (an in-process reconnect keeps its pid) still has the pose subtree
    // it left in our tree, which the relay withholds updates to while it is departed: until a
    // newer sample arrives that is no pose -- registering it from that would show it where it left
    // and seek our clock back to the old tick. "Newer" allows for a restarted relay, whose ticks
    // start again near zero: only a tick within kLeftoverTicks at or below the one it left at is
    // the leftover.
    constexpr std::uint64_t kLeftoverTicks = 1200; // 10 s at the 120 Hz holon quantum
    const std::uint64_t left = h.left_tick(p.pid);
    if (have && left != 0 && server_tick <= left && left - server_tick <= kLeftoverTicks)
      have = false;
    // A participant the roster lists before its pose has replicated is registered pose-less: no
    // body and no marker at the placeholder origin until its first sample (holon::pose_known).
    // Driving, our pose is the vehicle's: predicted when the room's entities say how it runs (the
    // kinematic plant, section 18.5, OW5b; the dynamic plants, OW5d and OW5e), else played out as a
    // peer's; out, the walker again.
    const conference::room_entity *ride = nullptr;
    bool local = p.pid == self_pid;
    if (p.pid == self_pid) {
      const std::uint64_t driving = read_driving(app, room, p.pid);
      ride = driving != 0 && entities ? entities->find(driving) : nullptr;
      if (ride && !ride->drive.valid() && !ride->dynamics.valid())
        ride = nullptr;
      local = driving == 0 || ride;
      if (h.has_participant(p.pid) && (local != h.is_local(p.pid) ||
                                       (local && (ride != nullptr) != h.predicts_vehicle(p.pid)))) {
        const cvc::physics::body_state now = h.state(p.pid);
        h.remove_participant(p.pid);
        h.add_participant(p.pid, local, now, /*pose_known=*/true);
      }
    }
    if (!h.has_participant(p.pid))
      h.add_participant(p.pid, local, have ? s : cvc::physics::body_state{},
                        /*pose_known=*/have);
    // Its person as the relay ruled (a G1 among people, section 18.12): our prediction's body and
    // controller, or a peer's box. A refusal leaves what it had.
    if (const archetype_status st = read_archetype_status(app, room, p.pid); st.answered && st.ok)
      h.take_archetype(p.pid, st.archetype);
    if (ride && ride->drive.valid())
      h.predict_vehicle(p.pid, ride->drive); // a no-op while its numbers stay the same
    else if (ride)
      h.predict_vehicle(p.pid, ride->dynamics); // a dynamic plant's (OW5d, OW5e)
    if (p.pid == self_pid) {
      // The server's reserve before the pose: a reconcile trims the log the reserve is checked
      // against.
      double reserve = 0.0;
      std::uint64_t reserve_tick = 0;
      if (conference::read_avatar_reserve(app, room, p.pid, reserve, reserve_tick))
        h.apply_authoritative_reserve(p.pid, reserve_tick, reserve);
      // And the room's shared reserve, whose share of each ask our refills get.
      double level = 0.0, share = 1.0;
      std::uint64_t shared_tick = 0;
      if (conference::read_shared_reserve(app, room, level, share, shared_tick))
        h.apply_shared_reserve(shared_tick, level, share);
    }
    if (have)
      h.apply_authoritative(p.pid, s, server_tick);
  }
  for (const std::string &pid : h.participants())
    if (!present.count(pid))
      h.remove_participant(pid);
  // The room's people (OW3): peers the relay's world runs, pose-less until their first sample.
  if (entities && entities->people_known()) {
    std::set<std::string> listed;
    for (const conference::room_person &p : entities->people()) {
      const std::string pid = world_person_pid(p.id);
      listed.insert(pid);
      if (!h.has_participant(pid))
        h.add_participant(pid, false, cvc::physics::body_state{}, /*pose_known=*/false);
    }
    for (const std::string &pid : h.people())
      if (!listed.count(pid))
        h.remove_participant(pid);
  }
  hold_entities(h, app, room, self_pid, entities);
  h.advance(wall_dt);
}

namespace {
// S to ENTITIES (null: dropped) when it is an entity's sample or a gone one: an entity's gone
// sample lets the entity go, a participant's is ignored (the roster says who is in the room).
// True when S was handled here, counting an entity sample applied in APPLIED; false for a
// participant's live sample, which is the caller's.
bool apply_entity_sample(entity_playout *entities, const pose_sample &s, std::uint64_t server_tick,
                         std::size_t &applied) {
  if (s.gone) {
    if (entities && conference::is_entity_pid(s.pid))
      entities->forget(s.pid);
    return true;
  }
  if (!conference::is_entity_pid(s.pid))
    return false;
  if (entities && entities->apply(s.pid, s.state, server_tick))
    ++applied;
  return true;
}
} // namespace

std::size_t apply_pose_snapshot(holon &h, pose_stream_decoder &decoder,
                                const cvc::pose_snapshot &snap, entity_playout *entities) {
  std::vector<pose_sample> samples;
  if (!decoder.decode(snap, samples))
    return 0;
  return apply_pose_samples(h, samples, snap.server_tick, entities);
}

std::size_t apply_pose_samples(holon &h, const std::vector<pose_sample> &samples,
                               std::uint64_t server_tick, entity_playout *entities) {
  std::size_t applied = 0;
  for (const pose_sample &s : samples) {
    if (apply_entity_sample(entities, s, server_tick, applied))
      continue;
    if (h.has_participant(s.pid)) {
      h.apply_authoritative(s.pid, s.state, server_tick, s.steer);
      humanoid_pose joints; // a humanoid's joint block, when the entry carried one
      joints.tick = server_tick;
      if (!s.joints.empty() && decode_humanoid_pose(s.joints, joints))
        h.apply_humanoid_pose(s.pid, joints);
      ++applied;
    }
  }
  return applied;
}

std::size_t apply_pose_snapshot(entity_playout &entities, pose_stream_decoder &decoder,
                                const cvc::pose_snapshot &snap) {
  std::vector<pose_sample> samples;
  if (!decoder.decode(snap, samples))
    return 0;
  std::size_t applied = 0;
  for (const pose_sample &s : samples)
    apply_entity_sample(&entities, s, snap.server_tick, applied); // a participant's: skipped
  return applied;
}

namespace {
holon_config entity_config(holon_config cfg) {
  cfg.physics = false; // no bodies: an entity is only shown
  return cfg;
}
} // namespace

entity_playout::entity_playout(holon_config cfg)
    : _holon(std::make_unique<holon>(holon_role::client, entity_config(std::move(cfg)))) {}
entity_playout::~entity_playout() = default;

bool entity_playout::apply(const std::string &pid, const cvc::physics::body_state &state,
                           std::uint64_t server_tick) {
  if (!conference::is_entity_pid(pid))
    return false;
  if (!_holon->has_participant(pid)) {
    _holon->add_participant(pid, /*local=*/false, state, /*pose_known=*/true);
    ++_rev;
  }
  _holon->apply_authoritative(pid, state, server_tick);
  std::uint64_t &last = _sampled[pid];
  last = std::max(last, server_tick);
  _newest = std::max(_newest, server_tick);
  return true;
}

bool entity_playout::forget(const std::string &pid) {
  _sampled.erase(pid);
  if (!_holon->has_participant(pid))
    return false;
  _holon->remove_participant(pid);
  ++_rev;
  return true;
}

void entity_playout::pump(cvc::app &app, const std::string &room, double wall_dt) {
  const section_stamp stamp = conference::read_room_entities_stamp(app, room);
  if (!stamp.same(_stamp)) {
    _stamp = stamp;
    _entities = conference::read_room_entities(app, room);
    ++_rev;
  }
  const section_stamp people = conference::read_room_people_stamp(app, room);
  if (!people.same(_people_stamp)) {
    _people_stamp = people;
    _people = conference::read_room_people(app, room);
  }
  // An entity the section has dropped leaves the playout; until the section is written at all
  // (it replicates after the first samples, perhaps), every sampled one stays.
  if (_stamp.written()) {
    std::set<std::string> present;
    for (const conference::room_entity &e : _entities)
      present.insert(conference::entity_pid(e.id));
    for (const std::string &pid : _holon->participants())
      if (!present.count(pid))
        forget(pid);
  }
  // One with no sample for kStaleS behind the newest: no longer on this client's stream.
  const double dt = _holon->clock().fixed_dt();
  const auto stale = static_cast<std::uint64_t>(std::llround(kStaleS / (dt > 0.0 ? dt : 1.0)));
  for (const std::string &pid : _holon->participants()) {
    const auto it = _sampled.find(pid);
    if (it != _sampled.end() && _newest > it->second + stale)
      forget(pid);
  }
  _holon->advance(wall_dt);
}

const conference::room_entity *entity_playout::find(std::uint64_t id) const {
  for (const conference::room_entity &e : _entities)
    if (e.id == id)
      return &e;
  return nullptr;
}

std::vector<std::uint64_t> entity_playout::shown() const {
  std::vector<std::uint64_t> out;
  for (const std::string &pid : _holon->participants()) {
    std::uint64_t id = 0;
    if (conference::parse_entity_pid(pid, id))
      out.push_back(id);
  }
  std::sort(out.begin(), out.end());
  return out;
}

bool entity_playout::pose(std::uint64_t id, cvc::physics::pose &out) const {
  const std::string pid = conference::entity_pid(id);
  if (!_holon->has_participant(pid))
    return false;
  out = id != 0 && id == _predicted ? _predicted_at : _holon->display_pose(pid);
  return true;
}

void entity_playout::show_predicted(std::uint64_t id, const cvc::physics::pose &at) {
  _predicted = id;
  _predicted_at = at;
}

bool entity_playout::state(std::uint64_t id, cvc::physics::body_state &out) const {
  cvc::physics::pose shown;
  if (!pose(id, shown))
    return false;
  out = _holon->state(conference::entity_pid(id));
  out.position = shown.position;
  out.rotation = shown.rotation;
  return true;
}

world_replica::world_replica() : _packs(world_pack_dirs_from_env()) {
  // Its own epoch, so its stamps are never the room scene's (holon::set_statics takes either).
  std::random_device rd;
  do
    _stamp.epoch = ((static_cast<std::uint64_t>(rd()) << 21) ^ rd()) & ((1ull << 53) - 1);
  while (_stamp.epoch == 0);
}

void world_replica::add_pack(const std::string &dir) { _packs.push_back(dir); }

std::string world_replica::from_packs(const std::string &sha256, std::string &why) const {
  for (const std::string &dir : _packs) {
    try {
      const world_pack pack(dir);
      const std::string path = pack.find(sha256);
      if (path.empty())
        continue;
      std::string bad;
      if (!pack.verify(&bad)) {
        why += (why.empty() ? "" : "; ") + std::string("the pack ") + dir + " has it, but " + bad;
        continue;
      }
      return path;
    } catch (const std::exception &e) {
      why += (why.empty() ? "" : "; ") + std::string(e.what());
    }
  }
  return {};
}

world_replica::~world_replica() = default;

conference::room_world_on world_on_of(const SceneWorld &world) {
  conference::room_world_on on;
  on.world = world.world_on();
  // The world on's nodes; a scene without worlds has every node on.
  for (const std::string &node :
       on.world.empty() ? world.generated_nodes() : world.world_nodes(on.world)) {
    conference::room_generated_world g;
    g.node = node;
    if (world.generated_params(node, g.params)) {
      // Its identity (GB5 part 2): a client makes the spec's world and checks its digest.
      g.id = world.world_id(node);
      if (!g.id.empty()) {
        g.spec = cvc::world::world_spec_json(world.world_spec(node));
        const cvc::world::world_digest_result d = world.world_digest(node);
        g.digest = d.digest;
        g.layers = d.layers;
      }
      on.generated.push_back(std::move(g));
    }
  }
  // Each water node's sea, its last keyframe (OW5q): a client's replica makes the same sea.
  for (const std::string &node : world.water_nodes()) {
    const WaterRuntime *w = world.water(node);
    const SceneWaterKeyframe k = w ? w->keyframe() : SceneWaterKeyframe{};
    if (k.keyframe == 0)
      continue;
    conference::room_water_sea s;
    s.node = node;
    s.keyframe = k.keyframe;
    s.from_tick = k.from_tick;
    s.from_speed = k.from.speed_mps;
    s.from_dir = k.from.dir_rad;
    s.from_fetch = k.from.fetch_m;
    s.to_speed = k.to.speed_mps;
    s.to_dir = k.to.dir_rad;
    s.to_fetch = k.to.fetch_m;
    s.t0 = k.t0;
    s.t1 = k.t1;
    on.seas.push_back(std::move(s));
  }
  // Each weather node's storms (OW5q): a live weather.events, a new storm-wind peak.
  for (const auto &wf : world.weathers()) {
    conference::room_weather x;
    x.node = wf->node();
    x.events = wf->events_text();
    x.gust = wf->gust_front();
    x.gust_from = wf->gust_from();
    on.weathers.push_back(std::move(x));
  }
  return on;
}

bool publish_world_on(cvc::app &app, const std::string &room, const SceneWorld &world) {
  const conference::room_world_on now = world_on_of(world);
  conference::room_world_on had;
  if (conference::read_room_world_on(app, room, had) && had == now)
    return false;
  conference::write_room_world_on(app, room, now);
  return true;
}

void world_replica::follow(cvc::app &app, const std::string &room) {
  const section_stamp s = conference::room_world_on_stamp(app, room);
  if (s.same(_on_stamp))
    return;
  _on_stamp = s;
  conference::room_world_on on;
  if (!conference::read_room_world_on(app, room, on))
    return;
  std::vector<std::string> warnings;
  if (!on.world.empty() && on.world != _world->world_on())
    _world->set_world(on.world, &warnings);
  // Each generated world by its spec when the relay sends one (GB5 part 2), else by its params.
  for (const conference::room_generated_world &g : on.generated) {
    std::optional<cvc::world::world_spec> spec;
    if (!g.spec.empty())
      try {
        spec = cvc::world::world_spec_from_json(g.spec);
      } catch (const std::exception &e) {
        warnings.push_back("world_replica: " + g.node + "'s spec: " + e.what());
      }
    if (spec)
      _world->follow_generated(g.node, *spec, &warnings);
    else
      _world->follow_generated(g.node, g.params, &warnings);
  }
  _relay_worlds = on.generated;
  // The relay's storms (OW5q): its events and storm-wind peak; the air is made again at the sync.
  for (const conference::room_weather &x : on.weathers)
    if (_world->follow_weather(x.node, x.events, x.gust, x.gust_from)) {
      _sea_new = true; // the air with the water, after the tick the peak went in after
      _sea_from = std::max(_sea_from, x.gust_from);
    }
  // The relay's seas (OW5q), each made here as the relay made it; their fields go in at the sync.
  for (const conference::room_water_sea &s : on.seas) {
    const WaterRuntime *w = _world->water(s.node);
    if (!w)
      continue;
    SceneWaterKeyframe k;
    k.from = {s.from_speed, s.from_dir, s.from_fetch};
    k.to = {s.to_speed, s.to_dir, s.to_fetch};
    k.t0 = s.t0;
    k.t1 = s.t1;
    k.keyframe = s.keyframe;
    k.from_tick = s.from_tick;
    if (w->following() && w->keyframe().keyframe == k.keyframe && w->keyframe().t0 == k.t0 &&
        w->keyframe().t1 == k.t1)
      continue; // the sea it has
    _world->follow_sea(s.node, k);
    _sea_new = true;
    _sea_from = std::max(_sea_from, k.from_tick);
  }
}

void world_replica::pump(cvc::app &app, const std::string &room, const cvc::world_clock *clock) {
  const section_stamp s = conference::room_world_source_stamp(app, room);
  if (!s.same(_source_stamp)) {
    _source_stamp = s;
    _on_stamp = section_stamp{}; // a new world follows what the relay has on afresh
    _built_on.clear();
    _ground_grid.reset();
    _ground_terrain.reset();
    if (_ground_rev)
      ++_ground_rev; // none now
    _world.reset();
    _nodes.clear();
    _drawn.clear();
    _relay_worlds.clear();
    _verify.clear();
    _taken.clear();
    _statics.clear();
    _water.clear();
    _ready = false;
    conference::room_world_source src;
    if (!conference::read_room_world_source(app, room, src) || src.uri.empty()) {
      _status = "the room names no world document";
    } else {
      const UriResult found = resolve(app, src.uri);
      std::string path, why, pack_note;
      if (!found.ok || found.canonical.empty()) {
        why = "not here" + (found.error.empty() ? "" : " (" + found.error + ")");
      } else if (conference::file_sha256(found.canonical) != src.sha256 || src.sha256.empty()) {
        why = "not the relay's document (its SHA-256 differs)";
      } else {
        path = found.canonical;
      }
      if (path.empty() && !src.sha256.empty() && !_packs.empty()) {
        // The relay's bytes by their hash, in a pack this client was pointed at (OW5k).
        std::string packs_why;
        path = from_packs(src.sha256, packs_why);
        if (!path.empty())
          pack_note = " (from a world pack: " + path + ")";
        else
          why += packs_why.empty() ? "; in no world pack" : "; " + packs_why;
      }
      if (path.empty()) {
        _status = src.uri + ": " + why;
      } else {
        LoadResult r = load_file(app, path);
        if (!r.ok) {
          _status = src.uri + ": " + r.error;
        } else {
          // Its static world alone: the vehicles are the relay's to run (the room's entities), and
          // so are its people (the room's people, OW3).
          r.scene.vehicles.clear();
          r.scene.person_starts.clear();
          std::vector<std::string> warnings;
          // Its keys (the world switch, a dataset's) under a prefix of its own, apart from the
          // client's document.
          _world = SceneWorld::from_scene(app, r.scene, kReplicaPrefix, "", &warnings);
          ++_world_rev;
          // Its water and weather nodes' keys, for a document of the same nodes (OW5q).
          _water_keys.clear();
          _weather_keys.clear();
          const std::function<void(const std::vector<SceneNode> &)> keyed =
              [&](const std::vector<SceneNode> &nodes) {
                for (const SceneNode &n : nodes) {
                  if (n.type == "water" && !n.id.empty())
                    _water_keys[n.id] = {node_key(n, "water.sea"), {}, {}};
                  if (n.type == "weather" && !n.id.empty())
                    _weather_keys[n.id] = {
                        {}, node_key(n, "weather.events"), node_key(n, "weather.gust_front")};
                  keyed(n.children);
                }
              };
          keyed(r.scene.nodes);
          _status = src.uri + (_world ? ": built" + pack_note : ": its world could not be made");
          const std::function<void(const std::vector<SceneNode> &)> ids =
              [&](const std::vector<SceneNode> &nodes) {
                for (const SceneNode &n : nodes) {
                  if (!n.id.empty())
                    _nodes.push_back(n.id);
                  if (!n.id.empty() && (n.type == "generated_world" || n.type == "water")) {
                    SceneNode d = n; // what a client draws its world with (room_view, OW9e)
                    d.children.clear();
                    _drawn.push_back(std::move(d));
                  }
                  ids(n.children);
                }
              };
          ids(r.scene.nodes);
        }
      }
    }
  }
  if (!_world)
    return;
  follow(app, room); // the relay's world on, its generated worlds' params and its seas
  std::vector<std::string> warnings;
  if (clock) // a generated world's colliders, as they become ready
    _world->sync(*clock, &warnings);
  else
    _world->sync(&warnings);
  check_worlds(app); // the worlds made against the relay's
  // Ready once every generated world has its colliders (its terrain is the ground); the statics
  // again whenever the world on or a node's colliders change.
  // A water node's colliders are its field, not statics: a new sea is the water alone (OW5q).
  bool pending = false, changed = !_ready || _world->world_on() != _built_on, wet = false;
  for (const std::string &id : _nodes) {
    std::uint64_t rev = 0;
    const bool has = _world->world_geometry(id, &rev) != nullptr;
    if (!has && _world->generated_world(id))
      pending = true;
    const auto it = _taken.find(id);
    if (has && (it == _taken.end() || it->second != rev)) {
      if (_world->water(id)) {
        wet = true;
        _taken[id] = rev;
      } else {
        changed = true;
      }
    }
  }
  // The air (the scene's wind with the storms' fronts) is with the water: a new one, the water
  // again.
  if (_ready && _world->wind() != _air)
    wet = true;
  if (pending && !_ready)
    return;
  if (changed) {
    build_statics(app); // the water with the statics, under their stamp
  } else if (wet || _sea_new) {
    take_water(app); // the water alone: the relay's new sea goes in after its tick (OW5q)
    _water_from = _sea_new ? _sea_from : 0;
    ++_water_rev;
  }
  _sea_new = false;
  _sea_from = 0;
  _ready = true;
  refresh_ground();
}

void world_replica::check_worlds(cvc::app &app) {
  for (const conference::room_generated_world &g : _relay_worlds) {
    const GeneratedWorldIdentity *mine = _world->generated_identity(g.node);
    if (!mine)
      continue;
    const std::string now = verify_generated_world(g, *mine, false);
    std::string &had = _verify[g.node];
    if (now == had)
      continue;
    had = now;
    for (const SceneNode &n : _drawn)
      if (n.id == g.node && n.type == "generated_world")
        cvc::state::instance(app)(resolve_bind(kReplicaPrefix, node_key(n, "world.verify")))
            .value(now);
  }
}

void world_replica::refresh_ground() {
  std::shared_ptr<const cvc::nav::world_grid> g;
  std::shared_ptr<const cvc::height_field> t;
  _world->vehicle_ground(g, t);
  if (g == _ground_grid && t == _ground_terrain)
    return;
  _ground_grid = std::move(g);
  _ground_terrain = std::move(t);
  ++_ground_rev;
}

std::string world_replica::dataset_path(const std::string &node) const {
  // Where its world's GeneratedWorldRuntime publishes it (SceneWorld::from_scene's data path).
  for (const SceneNode &n : _drawn)
    if (n.id == node && n.type == "generated_world")
      return resolve_bind(kReplicaPrefix,
                          std::string(kDataRoot) + "." + generated_world_data_name(n));
  return {};
}

std::function<double(double, double)> world_replica::ground() const {
  if (!_ground_grid && !_ground_terrain)
    return {};
  std::shared_ptr<const cvc::nav::world_grid> g = _ground_grid;
  std::shared_ptr<const cvc::height_field> t = _ground_terrain;
  return [g, t](double x, double y) { return vehicle_ground_height(g.get(), t.get(), x, y); };
}

void world_replica::build_statics(cvc::app &app) {
  _statics.clear();
  _water.clear();
  _taken.clear();
  _built_on = _world->world_on();
  // What is in its physics world now: a scene's worlds are on one at a time (SceneWorld::world_on),
  // and the others' bodies are out.
  const auto in_world = [this](const SceneWorldBody &b) {
    for (const cvc::physics::body_id id : _world->bodies_of(b.node))
      if (id.value == b.id.value)
        return true;
    return false;
  };
  // The ground the relay's vehicles drive on (OW5p): the bodies of its world on that are ground.
  const std::vector<cvc::physics::body_id> ground = _world->ground_bodies();
  for (const SceneWorldBody &b : _world->bodies())
    if (!b.moves && b.desc && in_world(b)) {
      avatar_static s;
      s.type = avatar_static::kind::body;
      s.body = b.desc;
      s.ground = std::any_of(ground.begin(), ground.end(),
                             [&](const cvc::physics::body_id &g) { return g.value == b.id.value; });
      // Its surface as the relay's world has it (OW5h): the document's material, by value.
      s.material = std::make_shared<const cvc::physics::material>(
          _world->world().get_material(b.desc->material));
      _statics.push_back(std::move(s));
    }
  for (const std::string &id : _nodes) {
    std::uint64_t rev = 0;
    std::shared_ptr<const cvc::world::world_geometry> g = _world->world_geometry(id, &rev);
    if (g && _world->water(id)) {
      _taken[id] = rev; // its field: the water below, not a static
    } else if (g && !_world->bodies_of(id).empty()) {
      avatar_static s;
      s.type = avatar_static::kind::geometry;
      s.geometry = std::move(g);
      s.ground = true; // its terrain (a world's node's colliders: SceneWorld's ground)
      _statics.push_back(std::move(s));
      _taken[id] = rev;
    }
  }
  take_water(app);
  ++_stamp.rev;
}

void world_replica::take_water(cvc::app &app) {
  // The water (OW5j): its world's fluid fields, else the still water the relay's boats float on;
  // then its air (OW5q), the scene's wind with the storms' fronts, which blows on a hull as on the
  // relay's.
  _water.clear();
  _air = _world->wind();
  const cvc::physics::world_snapshot snap = _world->world().snapshot();
  std::map<std::uint32_t, std::string> node_of; // a field's water node
  for (const auto &[node, id] : _world->node_fields())
    node_of[id.value] = node;
  for (const cvc::physics::field_snapshot &f : snap.fields)
    if (f.desc.kind == cvc::physics::field_kind::fluid) {
      cvc::physics::field w = f.desc;
      // A wake is the bodies that made it (C6): never one of the client's own, which would come
      // from bodies it only holds where it shows them; the relay's, mirrored, when it has one.
      if (w.wake.on()) {
        w.wake = cvc::physics::field_wake{};
        const auto n = node_of.find(f.id.value);
        const auto it = n == node_of.end() ? _wakes.end() : _wakes.find(n->second);
        if (it != _wakes.end() && it->second.follow)
          w.followed_wake = it->second.follow;
      }
      _water.push_back(std::move(w));
    }
  std::shared_ptr<const cvc::nav::world_grid> grid;
  std::shared_ptr<const cvc::height_field> terrain;
  _world->vehicle_ground(grid, terrain);
  if (grid)
    if (const std::optional<cvc::physics::field> still =
            boat_still_water(app, *grid, _world->world()))
      _water.push_back(*still);
  for (const cvc::physics::field_snapshot &f : snap.fields)
    if (f.desc.kind == cvc::physics::field_kind::flow)
      _water.push_back(f.desc);
}

const cvc::physics::wake_replica *world_replica::wake_mirror(const std::string &node) const {
  const auto it = _wakes.find(node);
  return it == _wakes.end() ? nullptr : it->second.mirror.get();
}

void world_replica::follow_wakes(cvc::app &app, const std::string &room, const holon &h,
                                 const entity_playout *entities, const std::string &self_pid) {
  namespace ph = cvc::physics;
  if (!_ready || !_world)
    return;
  bool changed = false;
  // The record, when it moved: a mirror for each wake whose water this client has, on the relay's
  // phase and window.
  const section_stamp stamp = conference::read_room_wakes_stamp(app, room);
  if (!stamp.same(_wakes_stamp)) {
    _wakes_stamp = stamp;
    const std::vector<conference::room_wake> records = conference::read_room_wakes(app, room);
    std::set<std::string> kept;
    for (const conference::room_wake &r : records) {
      ph::field_id id;
      for (const auto &[node, fid] : _world->node_fields())
        if (node == r.node)
          id = fid;
      if (!id.valid())
        continue;
      const ph::field water = _world->world().get_field(id);
      if (water.wake.shore_digest() != r.shore)
        continue; // another coast: not the relay's wake
      kept.insert(r.node);
      followed &f = _wakes[r.node];
      const ph::field_wake params = r.params(water.wake.shore);
      if (!f.mirror || !(params == f.params)) {
        try {
          f.mirror = std::make_unique<ph::wake_replica>(params, h.clock().fixed_dt(),
                                                        std::fabs(h.rules().physics.gravity.z));
        } catch (const std::exception &) {
          _wakes.erase(r.node);
          kept.erase(r.node);
          changed = true;
          continue;
        }
        f.params = params;
        f.follow.reset();
      }
      f.record = r;
      f.mirror->set_phase(r.phase);
      f.mirror->pin(r.placed, r.ci, r.cj, r.moved_at);
    }
    for (auto it = _wakes.begin(); it != _wakes.end();)
      if (kept.count(it->first)) {
        ++it;
      } else {
        it = _wakes.erase(it);
        changed = true;
      }
  }
  if (_wakes.empty()) {
    if (changed) {
      take_water(app);
      ++_water_rev;
    }
    return;
  }
  // This client's own body: the vehicle it drives, else its avatar.
  const std::uint64_t driving = read_driving(app, room, self_pid);
  const std::string own_pid = driving != 0 ? conference::entity_pid(driving) : self_pid;
  const holon *shown_entities = entities ? &entities->playout() : nullptr;
  for (auto &[node, f] : _wakes) {
    std::uint32_t own = ph::wake_replica::kNobody;
    for (const conference::room_wake_source &s : f.record.sources)
      if (!s.pid.empty() && s.pid == own_pid)
        own = s.body;
    if (!f.follow || own != f.own) {
      f.own = own;
      f.follow = f.mirror->follow(own);
      changed = true;
    }
    // The tick: the earliest its sources are shown at (each peer's playout has its own).
    double shown = std::numeric_limits<double>::infinity();
    struct heard {
      const conference::room_wake_source *s;
      const holon *by;
      std::string pid;
    };
    std::vector<heard> who;
    for (const conference::room_wake_source &s : f.record.sources) {
      if (s.pid.empty() || s.pid == own_pid)
        continue; // not sent, or ours (we read the others' waves)
      const holon *by = conference::is_entity_pid(s.pid) ? shown_entities : &h;
      double t = 0.0;
      if (!by || !by->shown_tick(s.pid, t))
        continue;
      shown = std::min(shown, t);
      who.push_back({&s, by, s.pid});
    }
    if (!std::isfinite(shown) || shown < 0.0)
      continue;
    const std::uint64_t tick = static_cast<std::uint64_t>(std::floor(shown));
    std::vector<ph::wake_source> sources;
    for (const heard &w : who) {
      // Its shape: a boat's hull (its preset's), or an avatar's box (its person's body); made once
      // per pid.
      std::shared_ptr<const ph::wake_shape> &shape = _wake_shapes[w.pid];
      const avatar_body &body = h.avatar_body_of(w.pid);
      bool avatar = false;
      if (std::uint64_t id = 0; conference::parse_entity_pid(w.pid, id)) {
        const conference::room_entity *e = entities ? entities->find(id) : nullptr;
        if (!e || e->dynamics.plant != "dynamicboat")
          continue; // a car makes no waves
        if (!shape) {
          vehicle_archetype a;
          a.plant = "dynamicboat";
          a.preset = e->dynamics.preset;
          try {
            shape = ph::wake_shape::of(
                boat_desc_of(a, e->dynamics.mass, e->dynamics.max_speed).boat.hull);
          } catch (const std::exception &) {
            continue;
          }
        }
      } else {
        avatar = true;
        if (!shape) {
          ph::body_desc d;
          d.shape = ph::box{ph::vec3{0.5 * body.width, 0.5 * body.width, 0.5 * body.height}};
          d.motion = ph::motion_type::dynamic;
          d.mass = body.mass;
          d.displacement = avatar_displacement(body, body.mass);
          shape = ph::wake_shape::of(d);
        }
      }
      if (!shape)
        continue;
      ph::pose at;
      if (!w.by->path_at(w.pid, static_cast<double>(tick), at))
        continue;
      ph::wake_source src;
      src.id = w.s->body;
      src.shape = shape;
      src.position = at.position;
      if (avatar) // the stream has its feet; its body's origin is its box's middle
        src.position = src.position + ph::vec3{0.0, 0.0, 0.5 * body.height};
      src.rotation = at.rotation;
      sources.push_back(std::move(src));
    }
    std::sort(sources.begin(), sources.end(),
              [](const ph::wake_source &a, const ph::wake_source &b) { return a.id < b.id; });
    ph::field_id id;
    for (const auto &[n, fid] : _world->node_fields())
      if (n == node)
        id = fid;
    if (!id.valid())
      continue;
    try {
      _wake_steps += static_cast<std::uint64_t>(
          f.mirror->step(tick, static_cast<double>(tick) * h.clock().fixed_dt(), sources,
                         _world->world().get_field(id)));
    } catch (const std::exception &) {
    }
  }
  if (changed) {
    take_water(app);
    ++_water_rev;
  }
}

std::size_t show_relay_seas(cvc::app &app, const std::string &room, const holon &h,
                            const world_replica &world, const std::string &bind_prefix) {
  conference::room_world_on on;
  if (!world.ready() || !conference::read_room_world_on(app, room, on))
    return 0;
  cvc::state &root = cvc::state::instance(app);
  std::size_t wrote = 0;
  // A key the document has (its node seeded it), set when it differs.
  const auto put = [&](const std::string &rel, const std::string &value) {
    if (rel.empty())
      return;
    cvc::state *k = root.findDescendant(resolve_bind(bind_prefix, rel));
    if (!k || k->value() == value)
      return;
    k->value(value);
    ++wrote;
  };
  // The scene drawn at the relay's time (shown_clock.h).
  char now[64];
  std::snprintf(now, sizeof(now), "%.17g", h.clock().t());
  put(kShownClockKey, now);
  // The sun: the relay's key light (the room's scene env, lit by its document).
  conference::room_scene_env env;
  if (conference::read_scene_env(app, room, env))
    for (const SceneLight &l : env.lights)
      if (l.has_key) {
        char az[64], el[64];
        std::snprintf(az, sizeof(az), "%.17g", static_cast<double>(l.key_azimuth));
        std::snprintf(el, sizeof(el), "%.17g", static_cast<double>(l.key_elevation));
        put("lighting.key_azimuth", az);
        put("lighting.key_elevation", el);
        break;
      }
  for (const conference::room_water_sea &s : on.seas) {
    const auto it = world.water_keys().find(s.node);
    if (it == world.water_keys().end())
      continue;
    SceneWaterKeyframe k;
    k.from = {s.from_speed, s.from_dir, s.from_fetch};
    k.to = {s.to_speed, s.to_dir, s.to_fetch};
    k.t0 = s.t0;
    k.t1 = s.t1;
    k.keyframe = s.keyframe;
    k.from_tick = s.from_tick;
    put(it->second.sea, format_sea_keyframe(k));
  }
  for (const conference::room_weather &x : on.weathers) {
    const auto it = world.weather_keys().find(x.node);
    if (it == world.weather_keys().end())
      continue;
    if (!x.events.empty())
      put(it->second.events, x.events);
    char gust[64];
    std::snprintf(gust, sizeof(gust), "%.17g", x.gust);
    put(it->second.gust, gust);
  }
  return wrote;
}

std::uint64_t propose_intent(holon &h, cvc::app &app, const std::string &room,
                             const std::string &self_pid, const avatar_intent &intent) {
  // The holon predicts with it from its next quantum; stamp it with that tick.
  h.set_intent(self_pid, intent);
  const std::uint64_t stamp = h.tick() + 1;
  write_intent(app, room, self_pid, intent, stamp);
  return stamp;
}

} // namespace ariadne
} // namespace cvc

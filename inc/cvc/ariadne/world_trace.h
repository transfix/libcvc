/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// A document's world as an input trace (cvc/core/input_trace.h; OW7j, ARIADNE_WORLDS.md
// §18.11): the world's starting state as a trace's header, the entities' verbs as trace events, a
// hash of the world's state, and a headless replay. What sim_world's trace is to a nav world
// (cvc/nav/sim_world_trace.h), this is to the world an AppRuntime runs: its physics and its
// entities, the document's own and the host's.
//
// Recording, in a host whose runtime has loaded a document and run its first drain (the world
// anchored on the clock at tick 0, before its first step):
//
//   cvc::ariadne::world_trace_options o;
//   o.world_id = "scrub";
//   cvc::input_trace_recorder rec(app, app.world_clock());
//   rec.start(cvc::ariadne::world_trace_header(rt, o), "session.trace");
//   ... the frame loop: rec.check(world_state_hash(*rt.scene_world())) after a drain, then the
//       host's verbs through cvc::ariadne::trace_set_goal(v, &rec, id, x, y) and the like ...
//
// A check is the state the steps up to its tick left, so the host makes it before that tick's
// verbs: a replay compares it before it applies them (input_trace_player), and a check made after
// a verb at the same tick holds a state the replay hasn't reached yet.
//   rec.finish(cvc::ariadne::world_state_hash(*rt.scene_world()));
//
// and checking it, in a fresh app: replay_world_trace(app, cvc::input_trace::read(path)).
//
// v1 limits.
//   * The trace starts at tick 0, on the world the document builds. A replay loads the document
//     again (the header holds its path and sha256), so a world a host changed before recording
//     (an entity spawned, a pose set) can't be described: the replay refuses one whose entities
//     are not the header's.
//   * The trace holds the verbs a host records, not the tree: the world's input keys
//     (entities.<id>.intent.*, the fleets' requests) and the scene's settings are not watched.
//   * Only the entities' verbs: a holon's participants (the people walking in it) and the
//     scene's own changes (a regenerated world, the water, the weather) are not recorded.
//   * A world stepped on a worker's thread is refused: its tick lags the clock the recorder
//     stamps by. On the frame's thread (world_holon::frame) or with no holon it is the same.
//   * No save and restore yet: a replay seeks backwards by loading the document again and
//     replaying from tick 0.
//   * Determinism is the world's: Jolt is deterministic across platforms (pinned by its golden
//     hash), the navigators' policies and the dynamic models within one build.

#ifndef CVC_ARIADNE_WORLD_TRACE_H
#define CVC_ARIADNE_WORLD_TRACE_H

#include <cstdint>
#include <cvc/ariadne/world_vehicles.h>
#include <cvc/core/input_trace.h>
#include <cvc/core/namespace.h>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

class AppRuntime;
class SceneWorld;

// The kind a header's world section names.
inline constexpr const char *kWorldTraceKind = "cvc.ariadne.world/v1";

// The hash of a world's state, as "sha256:<hex>": sha256 over its physics world's tick and
// state_hash (physics::world::state_hash, the bodies, their velocities, the contacts, the
// vehicles and the fields), and, for each entity by id, its id, archetype, whether it is placed,
// its pose (x, y, z, yaw), speed and velocity, steering, goal and whether it has reached it, the
// command its plant took and its intent (the double bits). Two worlds hash alike when those are
// identical. What it leaves out shows up a tick later in what it holds (a navigator's belief,
// its draws) or is not the world's (the telemetry).
std::string world_state_hash(const SceneWorld &w);

struct world_trace_options {
  std::string world_id;    // the host's name for the world
  std::uint64_t seed = 0;  // the host's seed
  std::string meta = "{}"; // the header's meta: a JSON object of the host's own
};

// A trace header for the world `rt` runs now. Its world section names the document (the path
// rt loaded, and its sha256), the runtime's prefix and, for a world with vehicles, its
// navigators' nav_scale (WorldVehicles::set_nav_scale), which a replay sets before its first
// step; its agents are the entities, with their starts and goals (x, y, yaw in metres and
// radians) and policies. Throws std::invalid_argument,
// saying why, for a world v1 cannot describe: no document, no world, a world not anchored on the
// clock (the runtime's first drain anchors it), a clock or world past tick 0, or a world stepped
// on a worker's thread. An entity the host made before recording isn't caught here: the replay,
// whose document makes the world without it, refuses the trace.
input_trace_header world_trace_header(const AppRuntime &rt, const world_trace_options &o = {});

// The entities' verbs as trace events. Each applies the verb to the world's vehicles and, when it
// took and with a recorder, records it at the clock's tick (the world applies it at its next
// step, as the replay does). Entities are named by id. False (0 for a spawn), and nothing
// recorded, when the world refused it.
//   world.spawn        {"id": id, "spec": {archetype, name, team, ..., x, y, yaw}}
//   world.despawn      {"id": id}
//   entity.intent      {"id": id, "intent": {command, steer, accel, weight, force, force_steers}}
//   entity.clear_intent {"id": id}
//   entity.goal        {"id": id, "goal": [x, y]}
//   entity.policy      {"id": id, "policy": path, "sha256": hex}
//   entity.pose        {"id": id, "pose": {x, y, z, heading, pitch, roll, speed, steer, time,
//                        rear_axle}}
//   entity.command     {"id": id, "command": [steer, accel]}
//   world.wander       {"on": bool}
//   world.nav_scale    {"scale": s}  (WorldVehicles::set_nav_scale; recorded only when it
//                       changes the scale, and it sends every vehicle back to its start)
std::uint64_t trace_spawn(WorldVehicles &v, input_trace_recorder *rec, const entity_spec &spec,
                          std::string *why = nullptr);
bool trace_despawn(WorldVehicles &v, input_trace_recorder *rec, std::uint64_t id);
bool trace_set_intent(WorldVehicles &v, input_trace_recorder *rec, std::uint64_t id,
                      const entity_intent &intent);
bool trace_clear_intent(WorldVehicles &v, input_trace_recorder *rec, std::uint64_t id);
bool trace_set_goal(WorldVehicles &v, input_trace_recorder *rec, std::uint64_t id, double x,
                    double y);
bool trace_set_policy(WorldVehicles &v, input_trace_recorder *rec, std::uint64_t id,
                      const std::string &policy, const std::string &sha256 = "",
                      std::string *why = nullptr);
bool trace_set_pose(WorldVehicles &v, input_trace_recorder *rec, std::uint64_t id,
                    const entity_pose &pose);
bool trace_command(WorldVehicles &v, input_trace_recorder *rec, std::uint64_t id, double steer,
                   double accel);
void trace_set_wander(WorldVehicles &v, input_trace_recorder *rec, bool wander);
// Throws std::invalid_argument, recording nothing, for a scale that is not finite and > 0.
void trace_set_nav_scale(WorldVehicles &v, input_trace_recorder *rec, double scale);

// Apply one of the events above to a world's vehicles. `policy_files` replaces an entity's
// policy file (by id) in entity.policy and world.spawn, with no hash check: one trace replayed on
// another policy. False for an event that is not one of these; throws std::runtime_error, naming
// the tick, for one whose arguments are malformed or that the world refuses (an id it doesn't
// have, a spawn that comes out with another id).
bool apply_world_trace_event(WorldVehicles &v, const input_trace_record &e,
                             const std::map<std::uint64_t, std::string> &policy_files = {});

struct world_replay_options {
  std::string document;       // the document to load: "" the header's path
  bool check_document = true; // refuse a document whose sha256 isn't the header's
  std::map<std::uint64_t, std::string> policy_files; // as apply_world_trace_event's
  // After every quantum, its tick and every entity's id, x, y, yaw and speed.
  bool keep_poses = false;
};

struct world_replay_result {
  bool matched = false;               // every hash the trace holds matched, the end's among them
  bool has_end = false;               // the trace has an end record
  std::uint64_t ticks = 0;            // quanta replayed
  std::string hash;                   // the replay's final state hash
  std::string expected;               // the trace's (its end's), "" with no end
  std::size_t compared = 0;           // hashes compared (checks and the end)
  std::size_t agreed = 0;             // of those, matched
  bool diverged = false;              // one differed
  std::uint64_t first_divergence = 0; // the tick of the first that differed
  std::vector<std::string> notes;     // what the replay changed: a document, a policy file
  // keep_poses: every quantum's tick, and per quantum every entity's [id, x, y, yaw, speed].
  std::vector<std::uint64_t> pose_ticks;
  std::vector<std::vector<double>> poses;
};

// Replay a world trace headlessly, on `app` (a fresh one: an AppRuntime at the header's prefix
// loads the document there, and the clock is driven in replay mode): load the document, check
// that its entities are the header's, play the events at their ticks, step the world on each
// quantum, and compare its hash with each the trace holds. Throws std::runtime_error for a trace
// it cannot replay: not a world trace, a document that is gone or changed (check_document), a
// world that loads with other entities, or an event that isn't the world's.
world_replay_result replay_world_trace(cvc::app &app, const input_trace &t,
                                       const world_replay_options &o = {});

// What a replay found, as `cvc-cli trace verify` prints a nav replay.
std::string describe(const world_replay_result &r);

// ---------------
// cvc::ariadne::world_replay (OW7j (b))
// ---------------
// A world trace's replay that seeks, as a scrub bar does. It loads the document as
// replay_world_trace does and stands at the trace's start tick; seek(t) moves the world to tick t.
// Forward, it plays the quanta between. Backward, it takes up the latest keyframe at or before t
// and plays on from there:
//   - A keyframe is the world as it was on its tick, after that tick's frame and before its events
//     (SceneWorld::save_state), kept in memory: every `keyframe_every` ticks as it plays (0: none
//     but those keyframe() keeps), and at the start.
//   - With nothing spawned, despawned, posed or given a policy since the keyframe, the world is
//     put back as it was there in place.
//   - Otherwise the document is loaded again, the events before the keyframe are applied with no
//     step between them (so the world makes the same bodies in the same order), and the keyframe is
//     put back onto it.
// Either way the world steps on from there as it did, bit for bit, so the hashes the trace holds
// match again. The state tree's settings are not taken back: a world trace watches no keys.
// Throws std::runtime_error as replay_world_trace does, and for a world SceneWorld::save_state
// can't keep while keyframes are asked for.
class world_replay {
public:
  world_replay(cvc::app &app, input_trace trace, world_replay_options o = {},
               std::uint64_t keyframe_every = 0);
  ~world_replay();
  world_replay(const world_replay &) = delete;
  world_replay &operator=(const world_replay &) = delete;

  std::uint64_t tick() const;       // the clock tick the world stands at
  std::uint64_t start_tick() const; // the trace's
  std::uint64_t last_tick() const;  // the trace's
  void seek(std::uint64_t tick);    // clamped to [start_tick(), last_tick()]
  void run();                       // seek(last_tick())
  void keyframe();                  // keep one at the tick it stands at

  // What the seeks cost: the keyframes kept, the quanta played, the keyframes taken up in place,
  // and the documents loaded (the first among them).
  std::size_t keyframes() const;
  std::uint64_t quanta_played() const;
  std::size_t restored_in_place() const;
  std::size_t loads() const;

  // Every hash compared so far, as replay_world_trace's result: a check passed again after a seek
  // back is compared again. `ticks` is quanta_played(); `hash` the world's state hash now.
  world_replay_result result() const;
  SceneWorld &world();
  const input_trace &trace() const;

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

} // namespace ariadne
} // namespace cvc

#endif

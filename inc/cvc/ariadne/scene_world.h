/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The world half of a document's scene: its physics world (`scene.physics:`) and every node's
// `body:`, with no renderer. A headless host (ari, ari test, pycvc's AriApp, arix, a gym worker)
// runs a scene's world through this; cvcGL builds the same world through it and binds its nodes to
// the bodies, so one document runs the same world drawn or not (ARIADNE_WORLDS.md section 14,
// "Headless first").
//
//   auto w = SceneWorld::from_scene(app, scene, prefix, "physics", &warnings); // the bodies
//   SceneClockDriver clock(app, scene.clock);                                  // the scene's clock
//   ... per frame: clock.drive(wall_dt); w->follow(app.world_clock());
//
// Some nodes make what their body: collides with at run time, and the world swaps those bodies
// when it changes (sync(), which follow() runs first):
//   * a `source: { data }` node: its dataset's world, terrain or geometry, once the dataset is
//     ready (at once when it already is) and again each time it changes (its rev). It needs the
//     scene's physics: block.
//   * a `generated_world` node: the same, its dataset the world it made (scene_generated_world.h,
//     publish_generated_world: the world as a version 2 bundle, read back). Headless, the world
//     runs the node itself (GeneratedWorldRuntime: its world.* keys and Regenerate); drawn,
//     cvcGL's node does. Either way each new world replaces the dataset, and the bodies follow.
// Those colliders are static and placed as they were made: the node's transform does not move
// them. A water node's field is swapped the same way when its sea changes, except one with a wake
// (`wake_push`, cvc::physics::field_wake), which is set in place, so it keeps its id and the wake
// its waves.
//
// The world steps on the app's world clock, never on frames, so N quanta give one state whether a
// window draws them or not.
//
// Each frame that steps publishes its telemetry under `<stats>.stats` (stats_key, "physics" by
// default, resolved against the host's bind prefix):
//   tick, time            the world's tick and its time in seconds
//   step_ms               the wall time of the last step
//   bodies                the bodies in the world
//   active_bodies         the ones awake (moving)
//   contact_events        the last step's contact events
//   saturated             an engine buffer filled and contacts were dropped
//   hash                  the world's state hash, while `<stats>.hash` is 1
// and, at the telemetry rate (below), its lines and its vehicles' keys (WorldVehicles::publish):
//   step_ms_history       the last 120 steps' step_ms, oldest first, comma-separated (a plot:)
//   nodes                 a line per node with bodies: "<node>  <bodies>  <awake>"
//   vehicles              a line per vehicle (WorldVehicles::stats_lines)
// `<stats>.telemetry_hz` (seeded kSceneTelemetryHz, 10) is that rate, in the world's seconds: the
// first frame whose steps cross into a new 1 / rate of world time writes them (every
// round(1 / (rate x fixed_dt)) steps, counted from tick 0, so at the same ticks at any frame
// rate; 0 writes them every frame that steps). A world that stops (physics off, or the clock
// held) writes them once more, so they show where it stopped. `<stats>.enabled` (seeded 1) turns
// the stepping off and on: off, the steps due are let go, so the world holds still while the
// clock runs on and carries on from there when it is back on.
//
// A scene's worlds (bind_worlds; SceneWorldSpec): the nodes with `world: <name>` are the worlds a
// scene can be (a generated world, a data bundle's city, a terrain, a flat ground), and one is on
// at a time. The others' bodies are out of the physics world (and cvcGL does not draw them). Under
// the world key (<prefix>.scene.world):
//   source                the world on: write another world's name to switch (world_source.ari)
//   sources               the worlds' names, one per line, in the document's order
//   node, kind            the world's nodes (comma-separated) and what it is: generated, data,
//                         terrain or flat
//   ready                 1 once every node of it has its world (a generated world made, a dataset
//                         loaded); the bodies come with it
//   rev                   goes up each time the world on changes: a switch, a new world from it
//   status                a line saying so
//   on.<node>             1 for each node of the world on, 0 for the others' (their visible:)
//   grid.{rows,cols,cell,occupied,summary}   with the block's cell: the world on's grid (grid())
//   id, digest            the world on's generated worlds by their identity (world_id,
//                         world_digest; WORLD_IDENTITY.md section 6), comma-separated in its
//                         nodes' order; empty for a world with none

#ifndef __CVC_ARIADNE_SCENE_WORLD_H__
#define __CVC_ARIADNE_SCENE_WORLD_H__

#include <array>
#include <chrono>
#include <cstdint>
#include <cvc/ariadne/world_inputs.h> // world_input_name: kPhysicsInputs, kSceneWorldInputs
#include <cvc/core/world_clock.h>
#include <cvc/physics/field.h>
#include <cvc/physics/types.h>
#include <cvc/world/world_spec.h> // a generated world's identity: world_spec, world_id, world_digest
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace cvc {

class app;
class geometry;
class height_field;
class world_clock_binding;
struct world_clock_keys;

namespace physics {
class world;
struct body_desc;
}
namespace nav {
struct world_grid;
}
namespace world {
struct generated_world;
struct generated_world_params;
class world_geometry;
}

namespace ariadne {

class GeneratedWorldIdentity;
struct Scene;
struct SceneClock;
struct SceneNode;
struct ScenePhysics;
struct SceneWorldSpec;
struct SceneColliders;
struct vehicle_archetype;
struct person_start;
struct spawn_rules;

// The world's telemetry rate by default (`<stats>.telemetry_hz`): how many times a second of world
// time its lines and its vehicles' keys are written (SceneWorld::follow).
inline constexpr double kSceneTelemetryHz = 10.0;
class WorldVehicles;
class WorldPeople;
class BoatRuntime;
class WaterRuntime;
struct SceneWaterKeyframe;
class WeatherFriction;

// Whether a scene has a world to run: a `physics:` block, a `world:` block, or a node (at any
// depth) with a `body:` or a `world:` (a data node's bodies come with its dataset, so its body
// alone does not count).
bool scene_has_world(const Scene &scene);

// Every node's world matrix (row-major 4x4) from the scene alone: its local transform composed with
// its ancestors', by node. The pointers are into `scene`.
void scene_world_matrices(const Scene &scene,
                          std::map<const SceneNode *, std::array<double, 16>> &out);

// The clock keys a scene's `clock:` block names (sim.speed, sim.paused, ...), as given.
cvc::world_clock_keys scene_clock_keys(const SceneClock &clock);

// Drives the app's world clock for a scene that runs on it: a `clock:` block, or a physics world
// (which runs as if it declared `clock: {}`). The clock's keys must already be resolved against the
// host's bind prefix. The declared rate and pause go on the clock when the first drive() binds it.
class SceneClockDriver {
public:
  // `clock` is the clock it drives: null, the app's (app.world_clock()); a mounted scene's own
  // (cvc::scene_clock, ARIADNE_SHELL.md 4.4) otherwise, which must outlive this driver.
  SceneClockDriver(cvc::app &app, const SceneClock &resolved, cvc::world_clock *clock = nullptr);
  ~SceneClockDriver();
  SceneClockDriver(const SceneClockDriver &) = delete;
  SceneClockDriver &operator=(const SceneClockDriver &) = delete;

  // Pull the clock's keys (speed, pause, mode, step requests), advance by `wall_dt` seconds (< 0:
  // the real time since the last call, 0 on the first), push its time and tick.
  cvc::world_clock::step_result drive(double wall_dt);
  // As drive(), but the clock runs no time and the wall time since the last call is let go: a
  // world stepped on a worker that has fallen behind (world_worker::behind) runs slower than its
  // speed, as one too heavy for the frame's thread would, instead of further behind.
  cvc::world_clock::step_result hold();

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

// A body the world builds from a node: where the node is and the mesh it has. A node that makes
// its colliders at run time gives `colliders` (a generated world) or `data_path` (a data node's
// dataset, an absolute state path) instead of a mesh.
struct SceneBodyInput {
  const SceneNode *spec = nullptr;
  std::array<double, 16> world{};                // the node's world matrix, row-major
  std::shared_ptr<const cvc::geometry> geometry; // the node's mesh (its source:, fitted)
  std::shared_ptr<SceneColliders> colliders;     // what the node makes, swapped on each revision
  std::string data_path;                         // <prefix>.data.<name>
};

// A body the world made, and the node it came from.
struct SceneWorldBody {
  std::string node;
  physics::body_id id;
  bool moves = false; // dynamic or kinematic; a static body never moves
  // Ground a vehicle drives on, when its node is one of the scene's worlds: a node's own body,
  // and of the colliders a node makes (a generated or data world's) its terrain, a height field.
  // A world's buildings are not: a vehicle touching one has hit something.
  bool ground = true;
  // Where the node is drawn relative to the body: body pose x body_from_visual (row-major).
  std::array<double, 16> body_from_visual{};
  // What the body was made from (its shape, mass, motion) when a node declared it; null for the
  // bodies of a node's colliders (a generated world's, a dataset's). A water node's wake reads it.
  std::shared_ptr<const physics::body_desc> desc;
};

// The physics world's inputs (world_inputs.h), under its stats key (the mount's physics): whether
// it steps, how often it publishes, whether it publishes the state's hash, and the poses a
// document gives its nodes' kinematic bodies (ARIADNE_SPEC.md `body:`). Its stats.* are the
// world's.
inline constexpr std::string_view kPhysicsInputs[] = {"enabled",
                                                      "telemetry_hz",
                                                      "hash",
                                                      "bodies.{node}.pose.x",
                                                      "bodies.{node}.pose.y",
                                                      "bodies.{node}.pose.z",
                                                      "bodies.{node}.pose.heading",
                                                      "bodies.{node}.pose.pitch",
                                                      "bodies.{node}.pose.roll",
                                                      "bodies.{node}.pose.t",
                                                      "bodies.{node}.pose.matrix"};
// The worlds' input, under scene.world: which world is on (a menu or the Source combo writes it).
// The rest (sources, id, digest, node, kind, on.*, grid.*, ready, status, rev) is the world's.
inline constexpr std::string_view kSceneWorldInputs[] = {"source"};

class SceneWorld {
public:
  // A scene with vehicles (world: vehicles:) or a rate of its own (clock: { hz }) runs on the
  // simulation hosts' clock (cvc/core/sim_tick.h): app.world_clock() goes to the scene's quantum
  // (1/hz; 1/120 s by default) that the vehicles' tick divides into, with real time's 0.25 s
  // catch-up, unless it has already ticked at another (it warns then). Call it before the scene's
  // physics world is made: from_scene does, and a host that builds the world itself (cvcGL's
  // realize_scene) does too.
  static void use_vehicle_clock(cvc::app &app, const Scene &scene,
                                std::vector<std::string> *warnings = nullptr);
  // The same on `clock`: a mounted scene's own (ARIADNE_SHELL.md 4.4).
  static void use_vehicle_clock(cvc::world_clock &clock, const Scene &scene,
                                std::vector<std::string> *warnings = nullptr);
  // The world of `scene` from its spec alone: the node transforms composed, each body node's mesh
  // read from its source: (a primitive, a heightfield, a file or an asset), its heightfield's grid
  // for a terrain; each generated_world node run here (its world made now, its world.* keys under
  // `bind_prefix`), its colliders a body: on it; each data node's dataset watched (under
  // `bind_prefix`). `stats_key` is the absolute state path the telemetry goes under ("" = none).
  // Null when the scene has no world or its world could not be made (it warns). `clock` is the
  // clock it steps on, as build()'s: null, the app's; a mounted scene's own otherwise.
  static std::unique_ptr<SceneWorld> from_scene(cvc::app &app, const Scene &scene,
                                                const std::string &bind_prefix,
                                                const std::string &stats_key,
                                                std::vector<std::string> *warnings,
                                                cvc::world_clock *clock = nullptr);

  // The world from bodies a renderer already holds: their nodes, world matrices and meshes, and
  // the heightfields by node id for terrain bodies. Problems warn, naming the node, and leave that
  // body out. Null only when the physics world itself could not be made.
  // `clock` is the clock it steps on (its physics step is whole quanta of it, and sync() times
  // with it): null, the app's; a mounted scene's own (ARIADNE_SHELL.md 4.4), which must outlive it.
  static std::unique_ptr<SceneWorld>
  build(cvc::app &app, const ScenePhysics &spec, const std::vector<SceneBodyInput> &bodies,
        const std::map<std::string, std::shared_ptr<const cvc::height_field>> &fields,
        const std::string &stats_key, std::vector<std::string> *warnings,
        cvc::world_clock *clock = nullptr);

  ~SceneWorld();
  SceneWorld(const SceneWorld &) = delete;
  SceneWorld &operator=(const SceneWorld &) = delete;

  physics::world &world();
  const physics::world &world() const;
  const std::vector<SceneWorldBody> &bodies() const;
  // The ground its vehicles drive on: the bodies of the world on's nodes that are ground
  // (SceneWorldBody::ground), as they are now.
  std::vector<physics::body_id> ground_bodies() const;
  // The body node `id` declared (an invalid id when it has none); a node with colliders has a
  // body per collider, and this is the first.
  physics::body_id body(const std::string &id) const;
  // The bodies node `id` has now.
  std::vector<physics::body_id> bodies_of(const std::string &id) const;
  // The fields the scene's nodes have in the world now (a water node's water), each with its node,
  // in the order they went in.
  std::vector<std::pair<std::string, physics::field_id>> node_fields() const;

  // The world a generated_world node made: the one this world runs (from_scene), else the one its
  // dataset holds (a renderer's node, or a data node on a made dataset: its `generated`). Null for
  // any other node.
  std::shared_ptr<const cvc::world::generated_world> generated_world(const std::string &id) const;
  // The world node `id` makes at run time (a generated world's, a dataset's) as it is now, and its
  // revision, which each new world bumps (0: none yet). Null for any other node, or before it has
  // one. The bodies take a new world at the next sync().
  std::shared_ptr<const cvc::world::world_geometry>
  world_geometry(const std::string &id, std::uint64_t *revision = nullptr) const;
  // Goes up each time the ground of the world on changes: a switch to another world (set_world),
  // or a new world's bodies put in for one of its nodes (a generated world's Regenerate, a
  // dataset loaded or reloaded). A water's sea changing doesn't count. A server's holon respawns
  // everyone when it moves (holon::attach_world).
  std::uint64_t ground_rev() const noexcept;
  // That world as the navigator sees it (cvc::nav::world_grid): `cell` m samples over its terrain,
  // or a square `half` m either side of the terrain's centre. A terrain node's grid is its height
  // field's; a node with a body of its own is a flat ground: an open walled grid over its
  // footprint (the world's grid, scene.world.grid and the vehicles', also blocks what stands on it:
  // the world's other static nodes). Made once per world revision, cell and half, and kept until
  // the next. Null when the node has no world yet, no body, or its world has no terrain (it warns).
  std::shared_ptr<const cvc::nav::world_grid> grid(const std::string &id, double cell,
                                                   double half = 0.0,
                                                   std::vector<std::string> *warnings = nullptr);

  // Run the generated_world nodes this world runs (a request or an edit makes a new world), take a
  // ready or changed dataset's colliders, and swap the bodies of each node whose colliders changed.
  // follow() runs it first, on the clock it follows. Problems warn, naming the node.
  //
  // What the clock times (the water's sea while the scene has storms, the storms' gust front in
  // wind.front, a new storm-wind peak) is timed on CLOCK: the one this world steps on. Without
  // one, the app's world clock (a world its host steps on that clock). A holon steps a server
  // document's world on a clock of its own (holon::attach_world) and the app's is not driven, so
  // follow() passes the clock it follows (OW5q).
  void sync(std::vector<std::string> *warnings = nullptr);
  void sync(const cvc::world_clock &clock, std::vector<std::string> *warnings = nullptr);

  // Run the steps due on `clock` since the last call and publish the telemetry when any ran. The
  // first call anchors at the clock's tick and runs none. `after_step` is called after the last two
  // steps of a batch (and once on the first call), where a view captures the poses it draws
  // between (pose_tracker::capture). Returns the steps run. The first call also sets the world's
  // field time to the clock's time (world::set_field_time), as world::follow does, so its water's
  // waves are read at the clock's time from then on.
  std::uint64_t follow(const cvc::world_clock &clock,
                       const std::function<void()> &after_step = nullptr);
  // The same, with `before_each` called before each step (after the vehicles, boats and weather
  // have put their forces in, just before the world steps) and `after_each` after it (after the
  // vehicles have read theirs), each with the clock tick the step ends on. A holon that runs this
  // world puts its avatars' drives in the first and reads them in the second (holon::attach_world).
  using step_hook = std::function<void(std::uint64_t tick)>;
  std::uint64_t follow(const cvc::world_clock &clock, const std::function<void()> &after_step,
                       const step_hook &before_each, const step_hook &after_each);

  // Stepped on a thread of its own (world_worker, a drawn host's D3): follow() then only steps. It
  // runs no sync() and writes no key, since a state subscriber runs on the thread that writes, and
  // after each step it calls `capture` when it is given no after_step of its own (a holon's follow
  // gives none), where a view's pose_tracker captures. The host's thread calls publish_due() in
  // their place, under the lock the steps take. `restarted` runs at the end of each restart() (on
  // the host's thread), where the stepper anchors the world on its own clock again: the host's
  // clock went back (sim.restart), and may be past where it was by the time the stepper looks. Off
  // (the default), follow() does all of it.
  void set_deferred(bool on, std::function<void()> capture = nullptr,
                    std::function<void()> restarted = nullptr);
  bool deferred() const;
  // Whether follow() has anchored the world on a clock since it was built or restarted (its first
  // call does, and runs no step). A world trace starts on an anchored world (world_trace.h).
  bool anchored() const;

  // The world as it is between two follows, kept in memory (OW7j, world_trace.h's keyframes): its
  // vehicles' state (WorldVehicles::save_state, which holds the physics world's) or, with none, the
  // physics world's (physics::world::save), and where it follows its clock from.
  // restore_state(s) puts it back on a world made the same way (the same document, its entities
  // spawned and despawned in the same order), anchored on the same clock: the next follow() steps
  // from there as the saved world did. Both throw std::runtime_error, saying why, for a world
  // whose state they don't hold: one not anchored, deferred to a holon's worker, with water, a
  // scene wind or weather (which step on their own), or with people's bodies in it; restore_state
  // also for a world not made the same way.
  class saved_state {
  public:
    explicit operator bool() const { return static_cast<bool>(d_); }
    std::uint64_t clock_tick() const;   // the clock tick the world had stepped to
    std::uint64_t physics_tick() const; // the physics world's

  private:
    friend class SceneWorld;
    struct data;
    std::shared_ptr<const data> d_;
  };
  saved_state save_state() const;
  void restore_state(const saved_state &s);
  // While deferred, on the host's thread: sync(), then the telemetry follow() leaves out when any
  // step ran since the last call, or, when none did and the host's clock held where it was, the
  // telemetry of where the world stopped, once (as follow() writes it). Returns how many ran.
  std::uint64_t publish_due(std::vector<std::string> *warnings = nullptr);

  // Rebuild the world as build() made it: the same object, a fresh physics world with the same
  // config and materials, each node's body where the document put it (at rest unless it declared
  // a velocity), and each tracked node's colliders as they are now. Its bodies are made in the
  // order build() made them, so their ids are the same, and stepping it runs as a world built
  // now. The next follow() anchors on the clock again (sim.restart resets the clock to tick 0).
  // Problems warn, naming the node.
  void restart(std::vector<std::string> *warnings = nullptr);
  // ... at another clock QUANTUM (a world's rate changed while it runs, ARIADNE_WORLDS.md section
  // 18.9): each physics step the same whole number of quanta as build() made it, now of QUANTUM,
  // and the vehicles' navigator tick again the whole steps nearest its 0.06 s. QUANTUM <= 0 keeps
  // the world's own.
  void restart(std::vector<std::string> *warnings, double quantum);

  // The telemetry, all of it, written now (as a frame that steps at the telemetry rate does).
  void publish_stats();
  // Take on the scene's worlds: each node with `world: <name>` (at any depth, with a body or not),
  // and the scene's `world:` block. The world on starts as `<world_key>.source` says if it names
  // one of them, else as the block does, else the first; the others' bodies leave the physics
  // world. Then sync() follows the key, and the keys above are written under `world_key` (an
  // absolute state path, <prefix>.scene.world). from_scene does this itself; a renderer that
  // build()s the world calls it. A scene without world nodes writes nothing.
  void bind_worlds(const Scene &scene, const std::string &world_key,
                   std::vector<std::string> *warnings = nullptr);
  // The world on ("" without worlds), and switch to another: false (and a warning) when the scene
  // has no world of that name. The key follows.
  const std::string &world_on() const;
  bool set_world(const std::string &name, std::vector<std::string> *warnings = nullptr);
  // The nodes of world `name`, in the scene's order (empty: no such world).
  std::vector<std::string> world_nodes(const std::string &name) const;
  // The generated_world nodes this world runs (from_scene), in the scene's order.
  std::vector<std::string> generated_nodes() const;
  // The ground the scene's vehicles drive on in the world on (OW5g): its first node's grid (the
  // world block's cell, 2 m without one, and half) and its terrain, when the node makes one (a
  // generated world's). vehicle_ground_height (world_vehicles.h) reads the two as WorldVehicles
  // does. Either may be null (no grid yet, no terrain); a grid is made once per world revision.
  void vehicle_ground(std::shared_ptr<const cvc::nav::world_grid> &grid,
                      std::shared_ptr<const cvc::height_field> &terrain);
  // The surfaces of that terrain's cells by id (its geometry's surface registry): the names of the
  // world materials add_world_geometry made of them (a robot's ground friction, avatar_humanoid::
  // terrain_surfaces). Empty without a generated world's terrain.
  std::vector<std::string> terrain_surfaces();
  // The world on made again with `seed`, when it is a generated world this world runs (from_scene)
  // and that is not its seed now: each of its generated_world nodes' seed key is set (exactly:
  // world::world_seed_text) and its request key asks for a new world, which the next sync() makes.
  // False when there is nothing to make (no such node, or the seed is already its).
  bool regenerate_world(std::uint64_t seed);
  // A generated_world node this world runs (from_scene): the params its world was made from, its
  // terrain_file as its key names it (the made world's is the path it resolved to). False for any
  // other node, or before it has a world.
  bool generated_params(const std::string &node, cvc::world::generated_world_params &out) const;
  // Make that node's world from `params` (ARIADNE_WORLDS.md section 18.5, OW5f: a client following
  // the relay's): when they are not the params of the world it has, its keys take them (a new
  // preset first, so it does not quick-set the counts over them) and ask for a new world, which
  // the next sync() makes. True when it asked. The params no key holds (the cell, the terrain's
  // and the raster's caps, the waterline slivers) stay the document's.
  bool follow_generated(const std::string &node, const cvc::world::generated_world_params &params,
                        std::vector<std::string> *warnings = nullptr);
  // The same from a spec (the relay's, WORLD_IDENTITY.md section 6): when its id is not the world
  // the node has, its keys take its params and the next sync() makes that spec's world exactly
  // (GeneratedWorldIdentity::follow). True when it asked.
  bool follow_generated(const std::string &node, const cvc::world::world_spec &spec,
                        std::vector<std::string> *warnings = nullptr);
  // A generated_world node's world by its identity (WORLD_IDENTITY.md section 6): its spec, its id
  // and its digest, layer by layer. A node this world runs (from_scene) has all three; one a
  // renderer runs has what its dataset says (publish_generated_world): its spec and id, and its
  // digest without the layers. Empty (an id "") for any other node, or before it has a world.
  cvc::world::world_spec world_spec(const std::string &node) const;
  std::string world_id(const std::string &node) const;
  cvc::world::world_digest_result world_digest(const std::string &node) const;
  // The id a generated_world node's world would have from `params` on this host (its inputs: the
  // node's building library, the terrain_file by content): what follow_generated(params) makes.
  // "" for any other node, or when the params cannot make a world here (a terrain_file not to be
  // had).
  std::string world_id_of(const std::string &node,
                          const cvc::world::generated_world_params &params) const;
  // A generated_world node this world runs (from_scene): its identity (its inputs, and the world
  // shown's spec, id, digest and note). Null for any other node.
  const GeneratedWorldIdentity *generated_identity(const std::string &node) const;

  // Take on the scene's vehicles (Scene::vehicles, the document's world: vehicles:): a
  // WorldVehicles under `vehicles_key` and `entities_key` (absolute state paths, <prefix>.vehicles
  // and <prefix>.entities), driving on the world that is on (its grid: the world block's cell, 2 m
  // without one). from_scene does this itself; a renderer that build()s the world calls it. No
  // archetypes: nothing.
  // `spawns` are the document's spawn points and policy, under `spawns_key` (<prefix>.spawns).
  void bind_vehicles(const std::vector<vehicle_archetype> &archetypes,
                     const std::string &vehicles_key, const std::string &entities_key,
                     const spawn_rules &spawns, const std::string &spawns_key);
  // The vehicles (null before bind_vehicles, or without archetypes).
  WorldVehicles *vehicles();
  const WorldVehicles *vehicles() const;

  // Take on the people the world starts with (Scene::person_starts, the document's world: avatars:
  // start:; ARIADNE_WORLDS.md section 18.4, OW3): a WorldPeople, their navigator, walking on the
  // world on's grid as the vehicles drive on it (water deeper than `swim_depth` m blocked), round
  // its vehicles, its navigator's tick before each step. Their bodies are a holon's
  // (holon::attach_world), which runs them as it runs its participants. from_scene does this
  // itself; a renderer that build()s the world calls it. No starts: nothing (null).
  void bind_people(const std::vector<person_start> &starts, double swim_depth = 1.2,
                   std::vector<std::string> *warnings = nullptr);
  // The people (null before bind_people, or without starts).
  WorldPeople *people();
  const WorldPeople *people() const;

  // Take on the scene's boat nodes (type: boat, at any depth; scene_boat.h): a BoatRuntime each,
  // its keys under `bind_prefix`. Each boat goes in at a sync() once its water's grid (the water
  // node's ground's, with the water's depth) is ready and has water where it starts; it steps with
  // the world. from_scene does this itself; a renderer that build()s the world calls it.
  void bind_boats(const Scene &scene, const std::string &bind_prefix,
                  std::vector<std::string> *warnings = nullptr);
  // The boat nodes' runtimes, in the document's order, and one by its node's id (null for none).
  const std::vector<std::unique_ptr<BoatRuntime>> &boats() const;
  BoatRuntime *boat(const std::string &node);
  // A water node's runtime this world runs (from_scene's; a renderer runs its own), or null.
  const WaterRuntime *water(const std::string &node) const;
  // The water nodes this world runs, in the document's order.
  std::vector<std::string> water_nodes() const;
  // Water node NODE's sea is K from now on, another host's (WaterRuntime::follow_sea; a client's
  // replica follows the relay's, OW5q); its field goes in at the next sync. False for no such node.
  bool follow_sea(const std::string &node, const SceneWaterKeyframe &k);
  // Weather node NODE's storms are another host's from now on (WeatherFriction::follow; a client's
  // replica follows the relay's, OW5q); the air is made again with them at the next sync. True when
  // they changed.
  bool follow_weather(const std::string &node, const std::string &events, double gust,
                      std::uint64_t gust_from);
  // Take on the scene's wind (scene_wind.h, O14): seed its keys from `scene: wind:` and, while
  // wind.speed is set under bind_prefix, keep a flow field of air (1.225 kg/m^3, C_d 1) whose
  // velocity is that wind (cvc::physics::wind_flow, its profile over the document's wind base)
  // in the world, so every dynamic body in the air is pushed by it and a vehicle's aero drag
  // reads it; a kinematic or model-driven vehicle feels it through WorldVehicles::set_wind.
  // sync() follows the keys (a change swaps the field). from_scene does this itself; a renderer
  // that build()s the world calls it.
  void bind_wind(const Scene &scene, const std::string &bind_prefix);
  // The wind's flow field now (invalid without a scene wind), and its air (null without one): a
  // wind_flow, or a StormWindFlow with the weathers' gust fronts. What a body outside the world
  // reads the same wind from: a MuJoCo robot's set_wind(wind(), world().field_time() at its
  // start). The air is read at the world's field time (it adds its own offset to the clock for its
  // storms), so pass that, not the clock's time.
  cvc::physics::field_id wind_field() const;
  std::shared_ptr<const cvc::physics::flow_velocity> wind() const;
  // Take on the scene's weather nodes (type: weather, at any depth; scene_weather.h): a
  // WeatherFriction each, its keys under `bind_prefix`, which sets the surface materials'
  // friction from the rain inside the physics step, on the world clock's ticks, so every host
  // applies the same friction at the same step. from_scene does this itself; a renderer that
  // build()s the world calls it.
  // With a scene wind, the weather's storms are in it too (F4): the wind's field is then a
  // StormWindFlow (the gust fronts in space and time, read at each step's own time), and each
  // sync() writes the front at the first weather's centre to wind.front (scene_wind.h), before
  // the water reads its wind.
  void bind_weather(const Scene &scene, const std::string &bind_prefix);
  // The weather nodes' friction runtimes, in the document's order.
  const std::vector<std::unique_ptr<WeatherFriction>> &weathers() const;

  // The warnings follow()'s syncs gathered since the last call.
  std::vector<std::string> take_warnings();

private:
  SceneWorld();
  // The telemetry of steps that ran: the stats, the vehicles', the boats' and the weathers' keys.
  void publish_steps();
  // The world on's first grid and the world its node makes (its terrain, its roads), as the
  // vehicles take them.
  void ground_of_world_on(std::shared_ptr<const cvc::nav::world_grid> &grid,
                          std::shared_ptr<const cvc::world::world_geometry> &made);
  // The world on's grid, as the navigator sees it: its first node's that has one (grid()). A flat
  // ground's has the world's other static nodes over it blocked: each sample under one's footprint
  // that its top stands 0.5 m or more over. Kept while that ground's grid is the same.
  std::shared_ptr<const cvc::nav::world_grid> grid_of_world_on(double cell,
                                                               std::vector<std::string> *warnings);
  // The scene.world keys, when the world on changed since the last time (or `force`).
  void publish_worlds(bool force);
  // The wind's field after the scene wind's keys (bind_wind) and the weathers' storms.
  void sync_wind();
  // wind.front: the storms' gust front at the first weather's centre at the start of CLOCK's
  // kSceneWindFrontPeriod.
  void publish_front(const cvc::world_clock &clock);
  struct impl;
  std::unique_ptr<impl> _impl;
};

} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_SCENE_WORLD_H__

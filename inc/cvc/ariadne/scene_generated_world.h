/*
  Copyright 2007-2011 The University of Texas at Austin

        Authors: Joe Rivera <transfix@ices.utexas.edu>
        Advisor: Chandrajit Bajaj <bajaj@cs.utexas.edu>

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

// A document's `type: generated_world` node in core libcvc: its params, its world.* keys, the
// requests a panel sends (Regenerate, Randomize, Stop), its stats and its colliders. Both hosts use
// these: cvcGL's realizer (world_nodes.cpp) draws the world and builds a new one as a sliced task,
// and a headless host (cvc::ariadne::SceneWorld::from_scene) runs it with no renderer
// (ARIADNE_WORLDS.md section 14, "Headless first"). The world itself is cvc::world::generate_world
// (cvc/world/generated_world.h).
//
//   GeneratedWorldRuntime rt(app, node, prefix, &warnings); // seeds world.*, makes the first world
//   rt.world();       // the cvc::world::generated_world: terrain, raster, roads, buildings, water
//   rt.colliders();   // what the node's body: collides with: the terrain and the buildings
//   rt.tick();        // a request or (world.auto) an edit makes a new world, at once
//
// Each world the node makes is also its dataset (ARIADNE_WORLDS section 18.8), <prefix>.data.<name>
// (the node's `data:` prop, else its id): the world written as a version 2 city bundle and read
// back, as `data-generate` makes one and as a loaded city is. Its physics is that dataset's
// world, so a generated world and a loaded one reach the physics, the navigator and the renderer
// the same way; `generated` beside it is the world as made (its raster, roads and props).

#ifndef __CVC_ARIADNE_SCENE_GENERATED_WORLD_H__
#define __CVC_ARIADNE_SCENE_GENERATED_WORLD_H__

#include <cstdint>
#include <cvc/ariadne/data.h>
#include <cvc/world/generated_world.h>
#include <cvc/world/world_spec.h> // a node's world identity: its spec, id and digest
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace cvc {

class app;

namespace world {
class world_geometry;
}
namespace physics {
class flow_velocity;
}

namespace ariadne {

namespace conference {
struct room_generated_world;
}
struct GeneratedWorldKeys;
struct GeneratedWorldPoll;
struct ResolvedFile;
struct SceneNode;
struct SceneSourceOrigin;

// What a node's body: collides with when the node makes it at run time (a generated world, a
// dataset): static geometry, replaced whole. Whoever owns it bumps `revision` with each new
// geometry, and the scene's world swaps the node's bodies at its next sync, or, for a change timed
// on the world clock, at the physics step that `from_tick` names.
struct SceneColliders {
  std::shared_ptr<const cvc::world::world_geometry> geometry; // null: none
  std::uint64_t revision = 0;
  // When this revision goes in: 0 at the world's next sync; else at the first physics step that
  // ends past the world clock's tick `from_tick`, so every host and frame rate puts it in at the
  // same step (a water's sea keyframe in a scene with storms, scene_water.h). One whose step has
  // gone by (the physics was off) goes in at the next sync.
  std::uint64_t from_tick = 0;
  // Set by the scene's world each sync: the period (s of world-clock time) on which a runtime
  // whose changes follow the clock makes them (the water's sea while the scene has storms:
  // kSceneWindFrontPeriod), or 0 for whenever it ticks.
  double clock_period = 0.0;
  // Set by a runtime that builds a revision off the frame (a water's sea keyframe while the scene
  // has storms, scene_water.h): the scene's world calls it each sync with the clock's tick before
  // it puts anything in, and the runtime makes the revision there and then if it goes in after
  // that tick or earlier, so the step it is due at has it. Null: nothing is built off the frame.
  std::function<void(std::uint64_t tick)> settle;
  // Set by the scene's world each sync, and again whenever it makes its air again within the steps
  // (a storm-wind peak or a steering change switched on the clock): the air its bodies are in (a
  // StormWindFlow while the scene has storms, scene_weather.h; null without a scene wind). A slot
  // of its own, so a runtime's physics reads the world's air as it is at each step without holding
  // the colliders: the water's ripples under the storms' fronts (F4).
  std::shared_ptr<std::shared_ptr<const cvc::physics::flow_velocity>> air =
      std::make_shared<std::shared_ptr<const cvc::physics::flow_velocity>>();
};

// The params a generated_world node states: its preset's counts and relief, then the counts,
// relief, water level, ontology and generators it gives. Its seed is read exactly
// (world::world_seed_from_text).
cvc::world::generated_world_params generated_world_params_from(const SceneNode &n);

// The building archetypes for node n: its `building_library` (a URI or a path relative to the
// document), then where every host looks (world::building_library_search: $CVC_NAV_BUNDLE, the
// wasm mount /bundle/buildings.glb). The first that loads wins, each loaded once per app (with its
// model handlers); empty when none does (the city's buildings are then procedural, and the world's
// spec names no library). SH17d-6f a node in a process of its own (SceneNode::process) has its
// own library parsed there, as generated_world_library_file says.
const cvc::world::building_library &generated_world_library(cvc::app &app, const SceneNode &n,
                                                            std::vector<std::string> *warnings);
// The same from a building_library URI (empty: none) relative to `base_dir`; `owner` names who
// asked in a warning.
const cvc::world::building_library &generated_world_library(cvc::app &app, const std::string &uri,
                                                            const std::string &base_dir,
                                                            const std::string &owner,
                                                            std::vector<std::string> *warnings);
// The same with its file: its path and its bytes as the spec's building_library input.
//
// SH17d-6f with an `origin` in a process (SceneSourceOrigin::process: an application in a process
// of its own) the library `uri` names is a stranger's file: it is resolved here and parsed in that
// process (read_scene_source_model, as "building_library"), its archetypes made here from the
// model that comes back (world::building_library_from_model), once per process and bytes for as
// long as the app lives. Its bytes are hashed here for the spec, nothing parsed. When the process
// cannot read it, or it holds no buildings, that is warned and the search goes on where every
// host looks, as for a file that cannot be read here: those are this host's own files, read here.
cvc::world::building_library_file
generated_world_library_file(cvc::app &app, const std::string &uri, const std::string &base_dir,
                             const std::string &owner, std::vector<std::string> *warnings,
                             const SceneSourceOrigin *origin = nullptr);

// SH17d-6f the relief a world made from params `p` (its terrain_file resolved to `f`, which the
// document names `uri`) has when `origin` is in a process: the built-in "dem" generator over the
// DEM's samples read there (read_scene_source_dem, as "terrain_file"), for world_builder's
// `terrain`. The samples are read as the builder makes the relief, so `f` must outlive the builder.
// Empty (the app's generator, which reads the file here) when origin has no process or p has no
// terrain_file. Throws std::runtime_error for another generator's terrain_file: a generator the
// host registered takes the path, and would parse it here. The relief, when it is made, throws the
// process's reason ("terrain_file 'dem.npy': its sandbox process is not running").
cvc::world::terrain_generator generated_world_terrain(cvc::app &app,
                                                      const SceneSourceOrigin &origin,
                                                      const cvc::world::generated_world_params &p,
                                                      const std::string &uri,
                                                      std::shared_ptr<const ResolvedFile> f);

// A document's world by its id (WORLD_IDENTITY.md section 6): a generated_world node with
//   world: { id: <id or a prefix of 8 or more>, registry: worlds.jsonl }   or
//   world: { spec: world.json }
// (each file a URI or a path relative to the document; the registry's specs and the spec are
// added to the app's registry) starts with that world, its params in its keys. Empty when the
// node names none; a world it names that cannot be resolved warns and is empty.
std::optional<cvc::world::world_spec> document_world_spec(cvc::app &app, const SceneNode &n,
                                                          std::vector<std::string> *warnings);

// A generated_world node's identity (WORLD_IDENTITY.md section 6, WI3): what it makes its worlds
// from beyond its keys, its building library and its terrain_file, both by content, and the spec,
// id and digest of the world it shows, which it publishes as world.spec, world.id and
// world.digest. Each host's node holds one (GeneratedWorldRuntime, cvcGL's realizer).
class GeneratedWorldIdentity {
public:
  GeneratedWorldIdentity();
  // Node n's: its building library found (generated_world_library_file, with n's origin: SH17d-6f
  // parsed in n's process when it has one) and its document's directory, for a relative
  // terrain_file.
  GeneratedWorldIdentity(cvc::app &app, const SceneNode &n, std::vector<std::string> *warnings);
  ~GeneratedWorldIdentity();
  GeneratedWorldIdentity(GeneratedWorldIdentity &&) noexcept;
  GeneratedWorldIdentity &operator=(GeneratedWorldIdentity &&) noexcept;

  // The node's building library (empty: the city's buildings are procedural).
  const cvc::world::building_library &library() const;

  // The spec of the world params `p` make here (p as the keys hold them: its terrain_file a URI or
  // a path relative to the document): the building library and the terrain_file as inputs, by
  // content, the terrain_file resolved and hashed once per name. Throws std::runtime_error when the
  // terrain_file cannot be had, std::invalid_argument for params no spec holds.
  cvc::world::world_spec spec_of(const cvc::world::generated_world_params &p);
  // What the rebuild check compares (poll_generated_world, F7): spec_of(p)'s id, or, when it cannot
  // be made, a text that says why (never an id).
  std::string request_of(const cvc::world::generated_world_params &p);
  // What a spec's world is made from here: its params with its terrain_file's local path (`file`
  // keeps a fetched one alive until the world is made) and its building library, every input found
  // here and checked against its SHA-256. Throws std::invalid_argument naming an input that is
  // not here or differs. SH17d-6f for a node in a process a library found anywhere but where
  // every host looks is parsed in that process, as generated_world_library_file parses the node's.
  cvc::world::generated_world_params params_of(const cvc::world::world_spec &s, ResolvedFile &file,
                                               const cvc::world::building_library **library);
  // SH17d-6f the relief `made` (params_of(s, *file, ...)) is made with: generated_world_terrain
  // for this node's origin, the DEM named as spec s names its terrain_file input. Empty for a node
  // with no process: the app's generator.
  cvc::world::terrain_generator terrain_for(const cvc::world::world_spec &s,
                                            const cvc::world::generated_world_params &made,
                                            std::shared_ptr<const ResolvedFile> file) const;

  // A spec to make at the next "follow" request (SceneWorld::follow_generated,
  // GeneratedWorldRelay): the relay's, exactly, rather than what the keys make here. Taken by
  // poll_generated_world.
  void follow(const cvc::world::world_spec &s);
  std::optional<cvc::world::world_spec> take_follow();

  // What a poll's rebuild is made from here: params_of(poll.spec). A follow's spec that cannot be
  // made exactly here (an input not here, or not its bytes) is not an error (WORLD_IDENTITY.md Q5):
  // the world is made from the spec's params with this host's inputs, `spec` becomes that world's
  // spec, and note() says which input was not the relay's until a world is made exactly again.
  // Throws as params_of does for any other rebuild.
  cvc::world::generated_world_params made_from(const GeneratedWorldPoll &poll,
                                               cvc::world::world_spec &spec, ResolvedFile &file,
                                               const cvc::world::building_library **library);
  const std::string &note() const;

  // The world shown: made from `s` (registered in the app's world_registry), with digest `d`.
  // world.spec, world.id and world.digest say so.
  void shown(cvc::app &app, const GeneratedWorldKeys &k, const cvc::world::world_spec &s,
             const cvc::world::world_digest_result &d);
  // Its spec, id ("" before the first world) and digest.
  const cvc::world::world_spec &spec() const;
  const std::string &id() const;
  const cvc::world::world_digest_result &digest() const;

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

// ── A generated world as a dataset (data.h; ARIADNE_WORLDS section 18.8) ──

// The data generator `generated_world` (register_data_generator's built-in): the world for
// d.spec.params (a JSON object: generated_world_params_json's fields, any left out the defaults,
// a `preset` first quick-setting the counts it names, and a `building_library` URI), relative to
// d.spec.base, as a version 2 city bundle's files; `generated` under d.node is the world as made.
std::vector<cvc::archive::file> generated_world_dataset(DataDecode &d);

// The name node n's world goes under as a dataset: its `data:` prop, else its id.
std::string generated_world_data_name(const SceneNode &n);

// World w, which node n made, as n's dataset, now: <bind_prefix>.data.<generated_world_data_name>
// linked to it (DataStore::put), its bundle's files decoded as a loaded city's are and
// `generated` the world as made. `bundle` is w's bundle when it was written already (off the
// frame thread: cvc::world::generated_world_bundle), else it is written here. Where no glb can be
// written (Assimp off), `bundle` is empty, or the bundle fails (it warns), the dataset is the
// world as made. With `identity` (the world shown's), the dataset records its spec, id and digest
// (world_spec, world_id and world_digest beside `generated`: dataset_world_identity). Returns the
// store path.
std::string publish_generated_world(cvc::app &app, const std::string &bind_prefix,
                                    const SceneNode &n,
                                    std::shared_ptr<const cvc::world::generated_world> w,
                                    std::vector<std::string> *warnings,
                                    const cvc::world::city_bundle_files *bundle = nullptr,
                                    const GeneratedWorldIdentity *identity = nullptr);
// The identity a generated world's dataset records (publish_generated_world): its spec's JSON,
// its id and its digest, each where asked. False when it records none.
bool dataset_world_identity(cvc::app &app, const std::string &path, std::string *spec,
                            std::string *id, std::string *digest);

// A dataset's world (its `world`, the colliders a body on it gets) and the generated world that
// made it (its `generated`), from its store path or a link to it; null when it has none.
std::shared_ptr<const cvc::world::world_geometry> dataset_world(cvc::app &app,
                                                                const std::string &path);
std::shared_ptr<const cvc::world::generated_world> dataset_generated_world(cvc::app &app,
                                                                           const std::string &path);

// The world.* keys a world_controls panel drives, as absolute state paths: world.<k>, or under the
// node's `keys:` prop (node_key) so two worlds keep separate panels.
struct GeneratedWorldKeys {
  std::string seed, half, trees, rocks, buildings, tree_gen, amp, water_level, preset, ontology,
      color, request, status, props, building_count, occupied, terrain, water, terrain_gen, city,
      terrain_file, edge, busy, progress, phase, autoregen, pending;
  std::string theme; // world.theme: the world theme by name (empty: none)
  // Save (a "save" request): world.save.file, world.save.exports, world.save.status.
  std::string save_file, save_exports, save_status;
  // What the relay did with this world, while this host is joined to one that runs it
  // (GeneratedWorldRelay): world.server.status; and the rcon password an "rcon" request sends,
  // world.server.password (cleared as it is sent).
  std::string server_status, server_password;
  // The world shown, by its identity (WORLD_IDENTITY.md section 6): world.spec (its spec's JSON),
  // world.id (its id; writing another id, or a prefix of 8 or more, loads that world from the
  // app's registry) and world.digest (its digest). While joined to a relay that runs the node,
  // world.verify: the world shown against the relay's (verify_generated_world).
  std::string spec, id, digest, verify;
  // SH17d-6b the most trees, rocks, buildings and L-system generations its keys may ask for: an
  // application in a process of its own has caps on them (scene_cap); none otherwise.
  double max_trees = 1e9, max_rocks = 1e9, max_buildings = 1e9, max_tree_gen = 1e9;
};

// The keys for node n under `bind_prefix`, each seeded from `base` (and `color`, a
// cvc::world::surface_color) where it has no value yet; world.request, .pending, .busy, .progress
// and .phase start empty or 0, and world.generators.terrain / .city list the registered generators
// one per line.
GeneratedWorldKeys generated_world_keys(cvc::app &app, const SceneNode &n,
                                        const std::string &bind_prefix,
                                        const cvc::world::generated_world_params &base, int color);

// The params the keys hold now, `base` where a key has none.
cvc::world::generated_world_params
read_generated_world_params(cvc::app &app, const GeneratedWorldKeys &k,
                            const cvc::world::generated_world_params &base);

// The params as one string, for a person to read. It leaves out the cell, the terrain's and the
// raster's caps and the waterline slivers, and prints reals to six places, so it does not tell two
// worlds apart: the rebuild check compares world ids (GeneratedWorldIdentity::request_of).
std::string generated_world_signature(const cvc::world::generated_world_params &p);

// Set the keys to p's params: the seed, the size, the counts, the relief, the water level, the
// ontology, the edge, the generators and the terrain file (not the preset, which quick-sets the
// counts when it changes: the caller sets it first, and lets a poll see it, or moves the poll's
// `preset` along with it).
void write_generated_world_keys(cvc::app &app, const GeneratedWorldKeys &k,
                                const cvc::world::generated_world_params &p);
// Set the keys to spec s's: its preset first, then its params (write_generated_world_keys), its
// terrain_file the name its input was given. The caller moves the poll's `preset` along with it.
void write_generated_world_spec_keys(cvc::app &app, const GeneratedWorldKeys &k,
                                     const cvc::world::world_spec &s);

// p with its terrain_file a local path (a URI, or a path relative to `base_dir`); `f` keeps a
// fetched file alive until the world is made. Throws std::runtime_error when it cannot be had.
cvc::world::generated_world_params
resolve_generated_world_file(cvc::app &app, cvc::world::generated_world_params p,
                             const std::string &base_dir, ResolvedFile &f);

// The world for p, at once: `exact`'s world when given (a document's world by its id,
// document_world_spec), else the world p makes with the node's inputs. On a failure (an unknown
// generator, a missing DEM, an input not here) world.status says why, a warning names node n, and
// the world is made from the default generators instead, which the keys then name; `p` is left as
// the params of the world made. `id` shows it (GeneratedWorldIdentity::shown).
std::shared_ptr<cvc::world::generated_world>
first_generated_world(cvc::app &app, const GeneratedWorldKeys &k, const SceneNode &n,
                      cvc::world::generated_world_params &p, GeneratedWorldIdentity &id,
                      std::vector<std::string> *warnings,
                      const cvc::world::world_spec *exact = nullptr);

// world.stats.{props, buildings, occupied, terrain} and world.status for w.
void publish_generated_world_stats(cvc::app &app, const GeneratedWorldKeys &k,
                                   const cvc::world::generated_world &w);

// What the keys ask for this frame. Regenerate (or Randomize, which steps world.seed with
// world::next_world_seed first) asks for a new world from the keys as they are; so does any changed
// key while world.auto is on. Otherwise an edit only marks the world pending (world.pending). A new
// preset quick-sets the counts, relief and water level. Writing world.id another world's id (or a
// prefix of 8 or more) loads that world: its spec from the app's registry, its params into the
// keys; one the registry does not have says so in world.status, and world.id goes back to the
// world shown. Stop ends a job under way. `preset` is the preset the counts last came from and
// `sig` the request (GeneratedWorldIdentity::request_of, the id) of the world shown or being made;
// both are updated, and the request key is cleared. A "follow" request (SceneWorld::
// follow_generated, GeneratedWorldRelay) makes a new world as Regenerate does, the spec it was
// given (GeneratedWorldIdentity::follow) when there is one, but it is not the panel's: `asked`
// stays false.
struct GeneratedWorldPoll {
  bool stop = false;    // a "stop" request
  bool save = false;    // a "save" request: save_generated_world
  bool rcon = false;    // an "rcon" request: GeneratedWorldRelay::login
  bool rebuild = false; // make a new world from `spec` (its params are `params`)
  bool asked = false;   // the rebuild is the panel's (Regenerate, Randomize, an edit with
                        // world.auto on, a world loaded by id), not a follow
  bool follow = false;  // the rebuild is a follow's
  cvc::world::generated_world_params params;
  // The world to make. When it cannot be made here (its terrain_file is not to be had), `error`
  // says why and the spec is empty: the host says so in world.status and makes nothing.
  cvc::world::world_spec spec;
  std::string error;
};
GeneratedWorldPoll poll_generated_world(cvc::app &app, const GeneratedWorldKeys &k,
                                        const cvc::world::generated_world_params &base, int &preset,
                                        std::string &sig, GeneratedWorldIdentity &id);

// A "save" request (world_controls' Save, ARIADNE_WORLDS section 18.8, GB4): the node's dataset at
// `data_path`, the world shown, saved as world.save.file (data_save_files: a directory beside the
// document, or a zip when it ends in .zip; in a browser a zip download), with its files for other
// software (export/: the terrain as a glb, a 16-bit height map) when world.save.exports is on.
// world.save.status says where it went, or "error: " and why. Returns true when it saved.
bool save_generated_world(cvc::app &app, const GeneratedWorldKeys &k, const std::string &data_path,
                          const std::string &base_dir);

// A world shown against the relay's (WORLD_IDENTITY.md section 6, GB5 part 2), as world.verify says
// it: "same" when its digest is the relay's; "differs: <layers>" (the layers whose digests are not
// the relay's, comma-separated) when not, with the input that was not the relay's here in
// brackets when there was one (GeneratedWorldIdentity::note); "pending" while the relay's world or
// this one (`making`) is still being made; "unchecked: the relay sends no digest" for a relay from
// before identities. A difference is reported, not an error (Q5).
std::string verify_generated_world(const conference::room_generated_world &relay,
                                   const GeneratedWorldIdentity &mine, bool making);

// A generated_world node while this host is joined to a relay whose world document runs the same
// node (ARIADNE_WORLDS section 18.8, GB5). The relay's world is the room's, so the panel edits it,
// and the node shows what the relay made:
//   - follow(), each frame before poll_generated_world: when the relay's world_on
//     (conf.rooms.<room>.world_on, publish_world_on) lists the node with params that are not the
//     world shown or being made, the keys take them and ask for a "follow", which the poll makes at
//     once (and never sends back). It looks again only when world_on's stamp moves.
//   - ask(), after the poll: a rebuild the panel asked for (poll.asked) goes to the relay as
//     (room-call "server.regenerate" NODE PARAMS-JSON), and the node makes nothing itself. The
//     relay makes it only for a connection rcon made an admin (server.rcon); anyone else is
//     refused, and world.server.status says so. A world the relay makes comes back through
//     world_on, to every client.
//   - login(), on an "rcon" request: world.server.password to the relay as (room-call "server.rcon"
//     PASSWORD), which makes this connection an admin; the key is cleared as it goes.
//   - check(), each frame after the poll: world.verify, the world shown against the relay's
//     (verify_generated_world).
// The relay's world comes by its spec when the relay sends one (GB5 part 2): the node makes that
// spec's world exactly (GeneratedWorldIdentity::follow), and from its params with this host's own
// inputs where it cannot.
// The room is the one room_call_client::for_app(app) joined. A host that joined none, or a relay
// that runs no such node, leaves the node alone: it makes its worlds itself, as it always has.
// The node is matched by its id alone.
class GeneratedWorldRelay {
public:
  GeneratedWorldRelay();
  ~GeneratedWorldRelay();
  GeneratedWorldRelay(const GeneratedWorldRelay &) = delete;
  GeneratedWorldRelay &operator=(const GeneratedWorldRelay &) = delete;

  // The relay's world for `node` into the keys, when it is new and not `sig`'s (the world shown or
  // being made, as GeneratedWorldIdentity::request_of names it); `preset` moves with it
  // (poll_generated_world's). Also writes the relay's reply to the last ask() into
  // world.server.status, once it has come. True when it asked for a follow.
  bool follow(cvc::app &app, const GeneratedWorldKeys &k, const std::string &node, int &preset,
              const std::string &sig, GeneratedWorldIdentity &id);
  // Send the panel's rebuild to the relay, when this host is joined to one that runs `node`.
  // True when it went: the caller makes nothing, and puts the poll's `sig` back as it was.
  bool ask(cvc::app &app, const GeneratedWorldKeys &k, const std::string &node,
           const cvc::world::generated_world_params &p);
  // Log in as the relay's admin with world.server.password, clearing it. False when this host has
  // joined no relay (world.server.status says so).
  bool login(cvc::app &app, const GeneratedWorldKeys &k);
  // world.verify for the world shown (`id`) against the relay's, `making` while a world is being
  // made here; empty while this host is joined to no relay that runs `node`.
  void check(cvc::app &app, const GeneratedWorldKeys &k, const std::string &node,
             const GeneratedWorldIdentity &id, bool making);

private:
  struct impl;
  std::shared_ptr<impl> _impl;
};

// The world's colliders: its terrain and its buildings (cvc::world::generated_world::geometry, the
// collide items).
std::shared_ptr<const cvc::world::world_geometry>
generated_world_colliders(const cvc::world::generated_world &w);

// A generated_world node run with no renderer: its keys seeded, its first world made, and each
// tick() a request or (world.auto) an edit makes a new world at once, its colliders replaced.
// world.busy stays 0 (nothing runs in the background); Stop has nothing to end.
class GeneratedWorldRuntime {
public:
  GeneratedWorldRuntime(cvc::app &app, const SceneNode &n, const std::string &bind_prefix,
                        std::vector<std::string> *warnings);
  ~GeneratedWorldRuntime();
  GeneratedWorldRuntime(const GeneratedWorldRuntime &) = delete;
  GeneratedWorldRuntime &operator=(const GeneratedWorldRuntime &) = delete;

  const std::string &node() const;
  std::shared_ptr<const cvc::world::generated_world> world() const;
  const std::shared_ptr<SceneColliders> &colliders() const;
  const GeneratedWorldKeys &keys() const;
  // The world's dataset (publish_generated_world): its store path. The colliders are its world.
  const std::string &data_path() const;
  // The world's identity: its spec, id and digest, and the node's inputs.
  GeneratedWorldIdentity &identity();
  const GeneratedWorldIdentity &identity() const;

  // Read the keys and requests; make a new world when asked. True when one was made. A failure
  // keeps the world and says why in world.status (and in `warnings`).
  bool tick(std::vector<std::string> *warnings = nullptr);

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_SCENE_GENERATED_WORLD_H__

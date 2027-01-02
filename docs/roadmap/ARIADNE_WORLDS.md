# Ariadne worlds: the server's document defines the world, and every client runs it

> **Status: WD0 and WD1 BUILT (2026-11-07); the rest is planned.** The relay seeds each room from
> a world document, look included (§15). Q1 is settled: the light rig lives in the server (§16).
> The other decisions are open. One server holds many rooms, each its own world
> (§10); it says which conference features it offers, and stock components follow (§11); clients
> may already hold the world, or fetch it as they need it (§12); a private room is end-to-end
> encrypted, its world simulated by its members, and the relay only forwards it (§13). The same
> world also runs with no relay, as the lab and gym that agents and people drive locally (§14,
> phases L0–L4). It runs with no rendering too: a headless runtime runs the physics and the whole
> world, and a window only adds a view (§14, settled). Parent
> roadmap: [`ARIADNE_CONFERENCE_ROADMAP.md`](ARIADNE_CONFERENCE_ROADMAP.md) (§2 "Server is an `.ari`
> app too", §5g, §5h, §5i, §5k). The server side rides
> [`ARIADNE_SCRIPTING_HOSTS.md`](ARIADNE_SCRIPTING_HOSTS.md) §6 (S0–S7) and §8 (wasm guests).

## 0. The ask

The owner's request, 2026-11-07:

1. **The server side is an Ariadne document too.** It defines the world's geometry and assets, the
   default avatars, the controller types, whether physics is on, and the rest of the rules.
2. **A client copies the world from the server.** On connecting, it takes the world and its
   settings, then runs the physics ticks and its local controllers itself.
3. **One authority, many local simulations.** The holon on the server is authoritative for physics,
   geometry and where entities are. Each client runs its own copy of the server's simulation.
4. **The server tells the client how to interact with it.** Content on the server can change while
   people are in it, and every client's copy follows.
5. **Clients bring their own content.** Avatar assets and controller logic, once designed.

The goal is a persistent, large-scale, real-time world built on what exists: the `.ari` document
model, the replicated state tree, message passing, streams, and scheduled state execution.

**The lab ask, 2026-11-06,** folded in here because it is the same world without a relay: a strong
lab and gym, a digital world that agents and users interact with. Its pieces are components any
document imports, general beyond GRL-SNAM and `cvc::nav`:

- **A world module** that sets the world for vehicles and the navigator, in place of the Austin
  bundle or synthetic city blocks.
- **A vehicle selector.** It previews the vehicle alone in its own lit, shadowed view; shows its
  size, mass, power and top speed; holds its settings and whether it drives the default or a trained
  network; and spawns it, with a name, a team, a primary and secondary colour, and key/value
  metadata.
- **Spawn points and a spawn policy,** set on a minimap: which vehicle type or team uses which
  points, picked at random, round-robin, and so on.
- **A physics panel:** physics on or off, and stats on the active entities and forces.

**The delivery, rooms and privacy ask, 2026-11-07:**

- **Clients may already have the world.** A client may hold the same scene locally, have
  downloaded it before, or ship bundled with a set of assets. Worlds will grow large, with many
  assets, so a client should not have to download hundreds of megabytes at once. An application may
  be deployed with its client side and its server side each holding a copy of the world up front.
  A client without the world, its controllers or anything else must still be able to download all
  of it.
- **The server defines the conference features, and the client detects them** so it can join
  conferences. Conference widgets belong in the stock component set.
- **One server, many rooms,** each with its own scene, world, physics, actors and entities.
- **End-to-end encryption through the relay.** Users talk to each other so that the server cannot
  see what they say: it only relays. They can make a private room with a private conference and a
  private world holon of their own; the stock default world is enough for now. txwtf's encrypted
  messaging is the model.

**The headless ask, 2026-11-07:** a headless runtime must still run physics and support the world
with no local rendering. The relay, a gym worker, a test and a terminal host run the same world a
window draws (§14, "Headless first").

## 1. What exists

Checked against master 797ba4d9; the lab's rows, from "Vehicles and their navigator" down, against 19423da3.

| Part | Today | Where |
|---|---|---|
| World geometry | A world document (WD1). `arisrv` runs `cvc://worlds/default.ari` (a 20 m ground plane and a 1 m reference box), `--scene large` runs `cvc://worlds/large.ari` (a 100 m plane and 24 meshes, the built-in bunny), and a `--doc` whose document has a `scene:` is the world instead. The relay publishes it in one revision at start-up. The C++ twins `default_world()` / `large_world()` are the fallback when the file can't be found; a test pins each equal to its document. | `src/cvc/ariadne/worlds/`; `room_world_from_scene`, `write_room_world` in `src/cvc/ariadne/conference/room_scene.cpp`; `src/arisrv/main.cpp` |
| Wire format | Scalar leaves under `conf.rooms.<room>.scene.{epoch, at, rev, env.*, objects.<id>.*}`: a subset of the document's `Scene` / `SceneNode` / `SceneLight`. Meshes go by `source.uri`. A removed entry is deleted from the tree (deletes replicate since transfix/libcvc#1473); a reader takes only entries with `present = 1`, which a write sets last. The scene is a revisioned section (§3): `rev` is written last, beside its writer's `epoch`, and `at` is 0 (it applies on arrival). Each light, object and fit carries the epoch it was written in, so a reader skips what an earlier relay left behind. | `inc/cvc/ariadne/conference/room_scene.h` |
| Look | The world's (Q1, WD1). The world document declares the light rig and the shadows, and the relay publishes them through `scene.env.lights.*` and `scene.env.shadows.*`, which now carry a rig's tuning knobs (stage, key, fill, back, warmth, environment, ambient, wash, sun) and the shadows' re-bake interval. The conference document has no `scene:` block. | `default_room_rig`, `write_scene_env` in `room_scene.cpp`; `src/cvc/ariadne/worlds/default.ari` |
| Who writes the scene | Only the relay. A client may write only its own participant subtree (bound writes, default on). | `room_write_gate.h` |
| Client realization | `room_view` rebuilds the scene from the tree whenever the scene's stamp moves (a new `rev`, or a restarted relay's under a new `epoch`), with the same realizer a document's `scene:` uses. The holon's physics statics follow the same stamp. | `src/cvcGL/ariadne/room_view.cpp` (`sync_scene`) |
| Physics statics | Built from the scene objects: a plane becomes a 0.2 m slab, and boxes and spheres become themselves. Meshes are skipped, so the bunnies don't collide. | `room_statics` in `src/cvc/ariadne/holon_sync.cpp` |
| Avatar looks | A catalog the relay seeds: ten colours plus an automatic hue, and seven accessories. A participant picks from it; every client draws the pick the same way. | `default_avatar_catalog`, `seed_avatar_catalog` in `room_avatar.cpp` |
| Body | **The world's** (WD2): its archetype's, published in `avatars.archetypes`. Every avatar has the first archetype; the holon re-creates the bodies where they stand when it changes, and `room_view` draws the markers at its size. `kAvatarWidth` / `kAvatarHeight` remain as the default person's, which the accessory envelope and the catalog are designed on. | `world_rules.h`; `room_rules.h`; `avatar_world::set_body` |
| Controller | **The world's** (WD2): the first its archetype allows, from `controllers.*` (a kernel by name and version, and its params). This build runs one kernel, `walker@1`, and the relay refuses a world naming another. The avatar panel shows the controller's id, and arigl's walk keys ask for its `walk_speed`. | `drive_walker` in `avatar_physics.cpp`; `controller_kernel_known` in `world_rules.cpp` |
| Energy policy | **Replicated**, a section of the world's rules since WD2: `conf.rooms.<room>.avatars.policy.{energy.*, max_speed, allow_vertical}`, stamped `{epoch, at, rev}`. The world document sets the numbers; `--avatar-energy` and `--avatar-empty` override it. | `write_avatar_policy` in `room_rules.cpp`; `sync_rules` in `holon_sync.cpp` |
| Speed veto | **The world's** (WD2): the policy's `max_speed` and `allow_vertical`. Each step applies them under the policy in force at its tick. | `holon::veto` in `holon.cpp` |
| Gravity | **The world's** (WD2): its scene's `physics: gravity`, published in `physics.gravity`; the walker prices carrying a body by it (it was 9.81 compiled in). | `avatar_world::set_gravity` |
| Holon | One world clock at 120 Hz. The relay simulates every avatar in Jolt. A client simulates its own avatar too, predicts it, and snaps and replays past 5 cm. Peers are kinematic, played from a buffer. Intents go up; pose snapshots come down at 60, 30 or 20 Hz depending on round-trip time. | `inc/cvc/ariadne/holon.h`, `holon_sync.h`, `room_pose_relay.cpp`, `inc/cvc/core/world_clock.h` |
| Determinism | Jolt runs in cross-platform determinism mode. A golden state hash pins it on Windows, Linux, macOS, x86_64 and arm64, and wasm-mt (its own CI job). | `physics_world_test.cpp` (`exact_scene_hash`), `physics_parity_test.cpp`; ci.yml "physics replay (wasm-mt, node)" |
| Documents on the server | `arisrv --doc server.ari` (S0, transfix/libcvc#1046) runs one headless: DSL programs on the relay's loop once per room step, the holon's world clock at `sim.tick`, the room read-only at `room`, `server: publish:` namespaces sent to every client, and `requires: [relay]`. A `scene:` with nodes or lights is the room's world, which the relay publishes before `init:` runs (WD1). Its physics and bodies are kept on `ServerDocument::scene()` but not simulated yet, and the load warns so: §14's headless world runtime will simulate them as the holon's one physics world. | ARIADNE_SCRIPTING_HOSTS.md §6.1, §6.5.3; `inc/cvc/ariadne/server_document.h` |
| What a document can already say | Far more than the room tree carries: `scene:` with primitives, meshes with `fit:`, heightfields, light rigs and shadows, and the custom node types `generated_world` and `cloud_sky`. `scene.physics:` gives gravity, `fixed_dt`, materials and per-node bodies (dynamic, kinematic or static; box, sphere, hull, mesh or terrain). All of it parses in core libcvc, with no GL. | `docs/ARIADNE.md` (Scene, Physics); `src/cvc/ariadne/loader.cpp` |
| Persistence | None. The room lives in memory, and a restart re-seeds it. Only the device-key pins can go to a file. `distributed_state_config::blob_store_path` is not read. | `src/arisrv/main.cpp` (`--device-pins`); DISTRIBUTED_STATE_ROADMAP.md |
| Scale pieces | Built but unused by the conference: hash partitioning (`state_hash_partition`, `state_cluster_shard::partition()`) and delegation leases (`state_delegation_manager`). | `inc/cvc/state/` |
| Vehicles and their navigator | `cvc::nav::sim_world` runs agents on an occupancy raster. **L0's third part:** agents are added and removed at run time (`add_agent`, `remove_agent`), each with an id that is never reused; each agent has a policy (`set_policy`: nav@1's, a `.cvcnav` loaded once per content hash by `policy_library`, run as one batch per policy by `drive_step_policies`); and each has an identity (name, team, primary and secondary colours, metadata), bound to Python and published under `<prefix>.nav.agents.<id>.*`. With a plant set, the plant adds and drops the agents' vehicles (`vehicle_plant::add_vehicle`, with each chassis body entering and leaving the physics world). An agent can have a belief plane of its own (`agent_spec::own_plane`, `add_plane`, `remove_plane`). Agents come and go while nav_stats is armed too: an added one counts from its first step, a removed one keeps its finished record (`nav_stats_collector::add_agent`, `remove_agent`). | `inc/cvc/nav/sim_world.h`; `inc/cvc/nav/policy_library.h`; `src/cvc/nav/sim_world_binding.cpp` |
| Vehicle plants | `plant_host` puts each agent on a plant: nav's kinematic bicycle, a Jolt vehicle, the dynamic single track or the dynamic four-wheel model. Presets `vehicle_desc::humvee()` and `roboracer()` carry mass, wheelbase, track, engine and `max_speed`. | `inc/cvc/physics/plant_host.h`, `inc/cvc/physics/vehicle.h` |
| Generated worlds in a document | The `generated_world` node builds terrain, roads, buildings, trees and water and publishes its height field (`RealizedScene::height_fields`), so `ground:` stands on it. **L0's second part:** the node's params, `world.*` keys, requests, stats and colliders are core libcvc (`scene_generated_world.h`); its `body:` is its terrain and buildings, replaced when it regenerates; headless, the scene's world runs the node and `SceneWorld::generated_world(id)` hands over the whole world (raster, roads, buildings, water). | `inc/cvc/ariadne/scene_generated_world.h`; `src/cvcGL/ariadne/world_nodes.cpp` |
| World to navigator | **L0's last part, built:** core `cvc::nav::world_grid` makes any world (generated, a data bundle's city, a flat square) the navigator's grid: occupancy walled at the edge, the terrain's height, the signed distance, free points drawn the same on every platform, and a `sim_world` config. `SceneWorld::grid(node, cell, half)` gives a generated or data node's grid, made once per world; pycvc's `nav_world_grid` and `AriApp.grid`. The `pycvc_gl.cars` template still has its own Python copy until it moves onto the gym (L4). | `inc/cvc/nav/world_grid.h`; `inc/cvc/ariadne/scene_world.h`; `bindings/pycvc/pymod_gl/cars.py` |
| Physics with no rendering | **L0's first part, built:** a document's `scene.physics:` world and its geometry nodes' `body:`s are core libcvc's `cvc::ariadne::SceneWorld` (`scene_world.h`), built from the scene alone. A headless `AppRuntime` (`ari`, `ari test`, pycvc's `AriApp`, `arix`) runs it on the world clock; cvcGL builds the same world through it and binds its nodes, and a test pins the two worlds' state hashes equal. The `scene.physics` token. L0's second part runs a `generated_world` node's body and a data node's headless too, and a test pins a generated world's state hash equal drawn and not. Still renderer-only: another custom node's body. | `inc/cvc/ariadne/scene_world.h`; `src/cvcGL/ariadne/scene_realize.cpp` |
| Physics stats | `physics::world_binding` writes `tick`, `step_ms`, `bodies`, `active_bodies`, `contact_events` and a snapshot to its prefix. A document's scene world publishes `physics.stats.{tick, time, step_ms, bodies, active_bodies, contact_events, saturated}`, drawn or not (L0). | `inc/cvc/physics/world_binding.h`; `inc/cvc/ariadne/scene_world.h` |
| Step and restart | `sim_transport.ari`'s Step and Restart buttons raise `sim.step` and `sim.restart`. **Built in (L0):** every `AppRuntime` handles them. A step runs one more quantum on the scene's clock, and a restart puts the clock back to tick 0 and rebuilds the scene's world as the document built it (`SceneWorld::restart`, headless and drawn), which then steps as a fresh world; `<prefix>.sim.restarts` counts restarts. A host may replace either. | `src/cvc/ariadne/components/sim_transport.ari`; `inc/cvc/core/world_clock_binding.h` |
| Rooms | One room per relay: `arisrv --room <id>` (default `standup`). The tree is already shaped for more, `conf.rooms.<room>.*`, and the area-of-interest, avatar and scene paths all take a room id. | `src/arisrv/main.cpp`; `inc/cvc/ariadne/conference/` |
| Conference in documents | The stock components include `room_users.ari` (the Users window) and `chat.ari`. The rest of a conference (joining, media controls, tiles, the avatar panel, the 3D room) is in the example documents `conference_roster.ari`, `conference_media.ari`, `conference_live.ari` and in C++ widgets (`room_view`, `stream_view`). | `src/cvc/ariadne/components/`; `examples/ariadne/documents/` |
| Feature detection | A document's `requires:` names host features (`gl.scene`, `net`, `media.player`, ...) and the host says whether it has them. Nothing asks the *server* what it offers. | `src/cvc/ariadne/requires.cpp` |
| Asset cache | A document's `data:` block fetches cvcpkg archives checked against the registry's sha256 and keeps them in a local cache by hash (`CVC_DATA_CACHE`, else the user's cache directory). A browser has no cache: downloads are not kept. | `inc/cvc/ariadne/data.h` |
| Keys and encryption | Each device has an Ed25519 key (a 32-byte seed, OpenSSL) and the relay pins it. Links to the relay use TLS, so the relay reads everything it forwards. SFrame end-to-end media is planned (§6g of the conference roadmap); no end-to-end encryption is built. | `src/cvc/state/state_device_key.cpp`; `inc/cvc/ariadne/stream/stream_relay.h` |
| Views | A document's `viewport` widgets draw the scene from cameras of their own, with per-view overrides, and `scenes:` gives a viewport a scene of its own: a studio set for one vehicle costs no host code. **L0:** a click in an `input: pick` view gives a world point and the node it hit, under the view's `pick:` key and to its `on_pick:` (`SceneViews::pick`). | `docs/ARIADNE.md` §5.18; `src/cvcGL/ariadne/scene_views.cpp` |

**What that adds up to.** The data already flows the way the ask wants: the server holds the state,
and each client rebuilds its view and its physics from the tree. Until WD2 most of the *rules* were
compiled into both binaries: the body, the controller and the speed veto. Prediction was right
because the client and the relay ran the same code, not because the relay told the client how its
world works.

**The energy policy was the exception, and it was the model.** It was a revisioned section the
server wrote, with its revision written last, and both the relay's holon and every client read it
from the same leaves. WD2 generalized that pattern to the world's rules: the body, the controller,
the veto and gravity are sections now too, each with an activation tick (§3).

**Two loose ends, fixed by WD0:**

- The comment above the seeding in `src/arisrv/main.cpp` said the world is lit "under a sun"; no
  light was seeded. The world's rig lights it now (WD1).
- `--set` was applied before the scene was seeded, and seeding happened only at revision 0. A
  `--set` of `scene.rev` therefore stopped the default world from being seeded at all, and a
  `--set` of an object's leaves was overwritten by the seed or quietly added to it. `--set` now
  comes after the world and the room's policies (and before a server document's `init:`, so its
  `ariadne.limits.*` still bound the document), and the world is published whatever the
  revision.

## 2. Two documents: the world and the viewer

| Document | Runs on | Says | Today |
|---|---|---|---|
| **World document** | the relay: `arisrv --doc world.ari` (S0) | the scene, its look and its physics; avatar archetypes and the look catalog; the controllers on offer; the movement and energy policy; entities; room rules and server programs | C++ seeds and flags |
| **Viewer document** | each client | windows, HUD, camera, input bindings, the client's own preferences | the conference document, which also owns the look |

- **libcvc ships default worlds** as components: `cvc://worlds/default.ari` (today's 20 m room) and
  `cvc://worlds/large.ari` (today's `--scene large`). `--scene default|large` becomes a shorthand
  for those documents and is kept for compatibility.
- **A site ships its own world document** beside its viewer document, and the relay runs it.
- **The look is the world's** (Q1, settled 2026-11-07). The light rig and the shadows move from the
  viewer document into the world document. The relay publishes them through `scene.env.lights.*`
  and `scene.env.shadows.*`, which the wire already carries and `read_room_scene` already turns
  into the scene's lights, rigs included.
- **Clients never receive the world document's source.** The relay publishes what the document
  *derives*: the sections in §3. The document can hold room rules, server programs, and anything
  else the operator doesn't want sent to clients. Clients need the world, not the program that
  built it.

A world document, as proposed syntax. `scene:` is today's syntax, and so is the `world:` block's
`avatars: archetypes:`, `avatars: policy:` and `controllers:` since WD2 (`world_rules.h`; `catalog:`
is still a warning). The `conference.world` token and `room-rules-step` do not exist yet. S0's `relay` token holds in every
server document, and `conference.world` would build on it.

```yaml
# world.ari -- run by the relay: arisrv --doc world.ari
requires: [conference.world]

scene:
  lights:
    - {light: sun_rig, rig: three_point, stage: {center: [0, 0, 1], radius: 10}}
  shadows: {enabled: true, resolution: 2048}
  physics: {gravity: [0, 0, -9.80665]}
  nodes:
    - node: ground
      source: {plane: {size: 20}}
      body: static
    - node: ref
      source: {box: {size: [1, 1, 1]}}
      transform: {position: [0, 0, 0.5]}
      body: static
    - node: crate
      source: {box: {size: [0.6, 0.6, 0.6]}}
      transform: {position: [3, 0, 2]}
      body: {motion: dynamic, mass: 20}     # a server-dynamic entity (section 4)

world:
  avatars:
    archetypes:
      person:
        body: {mass: 70, width: 0.5, height: 1.7}
        controllers: [walker@1]
    catalog: {colors: auto, accessories: [cap, tophat, halo, backpack]}
    policy:
      max_speed: 4.0
      energy: {enabled: true, force_max: 840, power_max: 1200, reserve_max: 30000, empty: rest}
  controllers:
    walker@1: {kernel: walker, version: 1, params: {walk_speed: 2.0}}

on_tick: (room-rules-step)                  # server programs (S0's DSL; S1's Python on arisrvx)
```

## 3. Publish definitions, not just state

The relay turns the world document into **sections** in the room tree. Each section has its own
revision, written last, exactly as `avatars.policy` does today.

| Section | Path under `conf.rooms.<room>.` | Holds | Today |
|---|---|---|---|
| scene | `scene.*` | objects, lights, shadows, background | built (objects; lights unused) |
| world descriptor | `scene.world.*` | a generator, its params and seed (GENERATED-WORLD-ROADMAP.md G5) | planned there |
| physics | `physics.*` | on/off, gravity, `fixed_dt`, materials; bodies per scene object | built (gravity; WD2) |
| archetypes | `avatars.archetypes.<i>.*` | body, look envelope, allowed controllers | built (body, controllers; WD2) |
| catalog | `avatars.catalog.*` | colours, accessories | built |
| policy | `avatars.policy.*` | energy, `max_speed`, later per-controller limits | built (energy, `max_speed`, `allow_vertical`; WD2) |
| controllers | `controllers.<i>.*` | kernel or guest, version, params, content hash | built (native kernels; WD2) |
| entities | `entities.<id>.*` | §4 | new |
| spawns | `spawns.*` | spawn points (position, heading, tags) and the spawn policy (§14) | new |
| stats | `physics.stats.*` | bodies, active bodies, contacts, step time; per entity its energy and forces. Read-only, written by whoever simulates: the relay, or a local world | new |
| manifest | `world.*` | the world's name, version, and the revision of every section | new |

**Rules for the sections:**

- **Assets go by URI plus content hash.** Meshes, textures and controller modules are fetched over
  HTTP through the existing URI cache, never through the relay's state stream. The hash makes a
  cached copy safe to reuse and a changed asset impossible to mistake for the old one.
- **The relay hosts what it publishes.** An asset's URI points at the relay's own origin or a CDN it
  names. This matters once users bring assets (§6): peers never fetch from an address another user
  chose.
- **Changes that affect the simulation carry an activation tick** (Q4, built in WD2). When
  `physics.*`, `controllers.*`, an archetype or the policy changes, the section says which
  world-clock tick it takes effect on (`at`), and the relay switches on that tick. The holon keeps
  the rules by tick, and every step, the relay's, a client's prediction and its replay, runs under
  the rules in force at its tick. A client that learns of a change late re-runs its prediction from
  that tick; the relay's samples correct it until then, as its reconcile always has. A change while
  the room runs takes effect half a second ahead (`rules_activation_tick`), so clients that hear of
  it in time switch with the relay. Cosmetic sections (lights, looks) apply on arrival. An admin
  changes a running room's rules with `server.rules` (ARISRV_IDENTITY.md ID3): a `world:` block
  that amends the rules in force (one controller's params or own policy, say), until the relay
  restarts.
- **Each controller may set its own policy** (`controllers: <id>: policy:`): its avatars' speed
  cap, and their energy budget, battery, refill rates and ledger, over the room's `avatars:
  policy:` key by key (`world_rules::policy_of`). The room's shared reserve, which every battery
  refills from, is the room's alone (`avatars: shared_reserve:`, section 18.13). A person and a robot in one room each move and spend under their
  own; the controllers section carries only the keys a controller sets.
- **Each section carries its writer's epoch** (`section.h`), beside its revision. A restarted relay
  writes its sections again at revision 1, which a client that outlived the old relay already holds;
  the epoch tells them apart, and a new one replaces the old run's schedule. The room scene is
  stamped the same way, so such a client rebuilds its drawn room and its physics statics.
- **A client keeps what an old relay wrote.** A snapshot deletes nothing, and the new relay never
  removes an id it never knew, so a client that outlived a relay still holds that relay's
  objects and lights. Lists that a reader takes `count` entries of (the rules' sections) are
  immune. Entries keyed by id are not: the scene stamps each light, object and fit with the epoch
  it was written in, and a reader takes only the entries of the scene's own epoch (unstamped ones
  too: a writer from before epochs, or a `--set`). Any new keyed section needs the same.
- **The relay is still the only writer.** A section is written by the relay's own code: the world
  document's programs and the script thread, through S0's `server: publish:` rule (§6.5.3).

This is how "the server tells the client how to interact with it" works: the client's simulation is
built entirely from these sections, so when the world document changes a section, every client's
copy changes with it.

## 4. Entities: one table for everything that moves

Today two kinds of things exist: the scene's statics and the participants' avatars. A world needs
props, vehicles, doors and characters the server drives. Each **entity** has:

- an **archetype** (body, look, allowed controllers);
- a **controller**, or none;
- an **owner**: the server, or a participant;
- an **identity**: a name, a team, a primary and secondary colour, and key/value metadata. The
  colours drive the archetype's look; the team is a label that spawn rules filter on (§14); the
  metadata is the user's own and nothing reads it;
- a **simulation class**:

| Class | Who simulates it | Clients | Example |
|---|---|---|---|
| static | everyone, from the scene | build it once per revision | the ground, walls, a building |
| server-dynamic | the relay | interpolate its pose stream | a pushed crate, a door, an NPC |
| client-predicted | the relay, and its owner's client | the owner predicts and reconciles; others interpolate | your avatar, a car you drive, an object you hold |
| cosmetic | each client alone | never replicated | particles, idle animation |

- **Avatars become entities whose owner is a participant.** Today's split (my avatar predicted, my
  peers kinematic) is exactly this table with two rows filled in.
- **Entities live under `conf.rooms.<room>.entities.<id>.*`.** Server-dynamic and client-predicted
  poses ride the pose stream (`room_pose_relay`, with its interest tiers), not the tree.
- **Meshes get colliders.** The document's `body: {shape: hull | mesh}` already exists; `room_statics`
  gains the shapes it skips today.

## 5. Controllers: code the server ships, run the same on both sides

A controller is a pure step:

```text
(body state, intent, dt, params, contacts) -> forces and torques (or a wanted velocity)
```

- **The server's rules clamp whatever it returns.** The energy budget, the force limit and the speed
  veto are applied after the controller, by the holon. A controller can be wrong; it cannot cheat.
- **It runs on the relay for authority, and on the owner's client for prediction.** No other client
  runs it: they interpolate the result.

**Two kinds:**

1. **Native kernels, chosen by data.** A registry of kernels by `name@version`, compiled into libcvc:
   `walker@1` is today's `drive_walker`. The second is a vehicle on the Jolt vehicle plant
   (NAV-VEHICLE-PHYSICS-ROADMAP.md; §5k's Humvee); a flyer might follow. The world document picks
   kernels and sets their params.
   - **`nav@1` is the navigator** (§14): `sim_world`'s planner over the entity's plant. Its params
     name a policy by URI and content hash (a trained `.cvcnav`), or none for `default_biased`.
     Entities naming the same policy share one loaded copy, so a policy per entity costs nothing
     extra. It runs as one batch over every entity that uses it, as `sim_world` does today.
2. **Portable guests.** Logic the world, or later a user, ships as a module: a wasm guest (scripting
   §8) or a DSL program. The same module runs on the relay and on the owner's client.

**What makes prediction work:**

- **A determinism gate per kernel.** The physics world already has one: a golden state hash on every
  target, wasm included. Each controller kernel gets the same gate: a scripted run whose state hash
  is pinned and must never be re-baselined per platform. The vehicle plants a client predicts with
  have theirs in `plant_gate_test` (section 18.7): `exact` (every step's hash) or `bounded` (within
  1 um and 1 urad of the trace over 9 s), with each kernel's drift printed on every platform.
- **Guests are metered the same on both sides.** That means the install-time gas transform (scripting
  §8.5, G2), not wasmtime's fuel, which exists only natively.
  Guests are built without relaxed SIMD, and NaNs are canonicalized. Guests run as scheduler citizens
  under the DSL's limits, as §8.5 requires of every guest.
- **Capability negotiation.** A client says which kernels and guest engines it has. If it lacks the
  one its avatar's controller needs, it doesn't predict: it interpolates its own avatar, which feels
  slower but stays correct.

**Python's place** is the relay's script thread (S1): NPC planners, room rules, services, anything
that decides intents at a few hertz and can land a tick or two late. It is not a per-tick controller
language: the browser has no Python host yet (W1), and a controller must run in the owner's client.

## 6. Bringing your own

Each tier keeps the rule in conference roadmap §5k: what a user brings, the server validates and
runs; it never trusts it.

| Tier | The user brings | The server | Phase |
|---|---|---|---|
| 1. Pick | a choice from the catalog | offers the catalog | built |
| 2. Look | a mesh or texture by hash | checks size, triangle count, texture pixels and the envelope; then hosts the asset itself (§3); the physics body stays the archetype's | WD6 |
| 3. Body | a mass and size | clamps them to the archetype's ranges; the energy budget is the same for everyone, so size and mass are trade-offs, not advantages | WD6 |
| 4. Controller | a guest module | runs it sandboxed and metered on the relay; the owner's client runs it for prediction; the holon clamps its output | WD7 |

- **Every tier is keyed on a principal** (S5): who brought it, so who can be refused or rate-limited.
- **Tier 4 needs a threat model first** (§5i D4). The output clamp bounds what a controller does to
  the world; the threat model covers what it costs the relay (gas, memory, time per tick) and what
  it can read.

## 7. Server programs and live changes

The world document's programs run on the relay. Through them the world changes while people are in
it.

- **Room rules and spawns in the DSL** (S0): `on_tick`, events, and verbs that spawn, move and remove
  entities, change sections, and answer `room-call`s. They run under the DSL's step and time caps.
- **Python on `arisrvx`** (S1): the script thread, for anything heavier. Its writes land on a later
  relay tick.
- **Editing the world live.** A changed world document reloads into new section revisions. Static
  edits apply on arrival; simulation edits take effect on their activation tick (§3).

## 8. Persistence

- **Separate the definition from the state.**
  - The **definition** is the world document and its assets: versioned, content-addressed, and
    never mutated in place.
  - The **state** is what happened in the world: placed entities, edits, server-dynamic poses at
    rest, and per-principal saved state such as a parked car.
- **The state is snapshotted and journaled.** A restart is the document, then the latest snapshot,
  then the journal since. `blob_store_path` is the obvious hook (DISTRIBUTED_STATE_ROADMAP.md).
- **Not everything persists.** Intents, live poses and media don't. Last-known positions might, per
  principal.

## 9. Scale

- **Cells.** A large world is split into cells, each a subtree with its own section revisions
  (`scene.cells.<i>_<j>`, conference roadmap §5h H3). A client pages cells in and out by interest,
  as the spatial interest filter (§5h.1) already filters poses and media.
- **Generated worlds chunk the same way.** `generated_world`'s terrain chunks and LOD tiers should
  line up with cells, so a cell's world descriptor, assets and statics come together.
- **One holon per region.** H3's subdelegation gives a region to a subordinate server under a
  delegation lease. H4 hands an entity's authority across a boundary. The partitioning and lease
  machinery exists and is unused.
- **Persistence per cell.** A cell's snapshot and journal move with it when its region moves.

## 10. Rooms: one server, many worlds

A relay serves one room today. A world server serves many, and each room is a world of its own.

- **The server's document declares its rooms.** Each room names a world document
  (`cvc://worlds/default.ari`, or the site's own) or defines its world inline. Several rooms can
  share one world definition; each still has its own copy of the state.
- **Each room has its own everything:** sections (§3), entities, policy, holon and world clock. A
  room's physics, controllers and rules never reach into another room.
- **A lobby section lists the rooms:** `conf.lobby.rooms.<id>.{title, world, features, capacity,
  occupancy, access}`, where access is open, by token, by invitation or private (§13). A client
  reads the lobby before it joins anything.
- **Rooms can be made at run time,** by the server's programs (§7), or by a participant where the
  server's rules allow it: a private room (§13) or a copy of a template world.
- **A client reads only the rooms it joined.** Bound reads keep other rooms' trees off its link,
  as bound writes already keep it to its own participant subtree.
- **Rooms spread over servers** the way cells do (§9): a room is a natural unit for a holon and for
  the partitioning and leases that exist and are unused.

## 11. What a server offers: conference features, detected

The server says what it offers; a client's stock components show what is there.

- **A features section per room, and one for the server:** `conf.features.*` and
  `conf.rooms.<room>.features.*`, revisioned like the others. Entries name a feature and its
  version and limits: `conference.chat`, `conference.media` (audio and video, with codecs and
  simulcast), `conference.screen`, `conference.avatars`, `conference.world` (a shared scene and
  holon), `conference.e2ee` (§13), `conference.rooms` (the lobby and making rooms).
- **The client learns it on connect.** Before it shows anything, it reads the server's features
  and the lobby. `requires:` gains server tokens beside the host's (`server.conference.media`, ...),
  so a document can say what it needs from a server as it does from its host.
- **The conference is stock components.** A document gets a conference by importing them and
  pointing them at a server: `cvc://conference/` with `lobby` (rooms, join, create), `room_users`
  and `chat` (moved there), `media_bar` (camera, microphone, screen, devices), `tiles` (the stream
  views), `avatar_panel`, `room_view` (the 3D room), `room_settings`, and `e2ee_status` (keys,
  verification, who is in a private room). Each hides itself when the server doesn't offer its
  feature.
- **The example conference documents shrink** to a layout over those components, and a
  site's viewer document is the same components in its own layout.

## 12. Getting the world to a client: bundled, cached or fetched

Worlds will be large. A client should be able to start without downloading all of one, and one that
already holds the world should download nothing.

- **The manifest lists every asset by hash, size and priority.** Priority says when an asset is
  needed: the statics' colliders first, then by cell (§9) and level of detail, coarse before fine.
  Controllers that are guests (§5) are assets too. A native kernel is not: the client has it or
  says it hasn't (§5's capability negotiation).
- **A client looks for an asset by hash, nearest first:**
  1. the application's own bundle: a client built or packaged with a world pack;
  2. the local content cache: what it fetched before, or a pack copied in ahead of time;
  3. a world pack the client was pointed at: a cvcpkg package, an archive from a URL, or a data
     directory on disk (below);
  4. the relay's origin, or the CDN it names (§3).
  The hash makes every local copy safe to use without asking the server.
- **A world pack** is a world document and its assets, versioned and content-addressed. The relay
  is deployed with one, and the same pack can be bundled with a client. When the server's world
  moves on, the client fetches only the assets whose hashes it lacks.
- **A pack can come from anywhere** (Q16, settled 2026-11-07). What makes it a pack is its index
  (the world document, every asset's hash and size, and where in the pack each one is), not how it
  arrived:
  - a cvcpkg package, checked against the registry's sha256, as a document's `data:` archives are
    today;
  - a generic archive downloaded from a URL (zip or tar), checked against a hash the manifest or
    the user gives;
  - a data directory on disk: a mounted share, a checkout, an unpacked archive, an application's
    install folder.
  Each asset is checked against its hash as it is read, so a pack from an untrusted place can't
  substitute content: it can only be missing things, which the client then fetches from the relay.
  A client is pointed at packs by its viewer document, a command-line flag or an environment
  variable, and may use several at once.
- **Fetch by need, not up front.** A client fetches the room it joins: the statics' colliders
  where it spawns first, then the cells near it, coarse level of detail before fine. Until an
  asset arrives the client draws a stand-in (its bounds, or a coarser level), and until a cell's
  colliders arrive it interpolates there rather than predicting. Later cells stream as the client
  moves.
- **Everything is fetchable.** A client with nothing still gets the whole world from the relay: the
  manifest names every asset, guest controller and texture. Bundles and packs only make that
  faster.
- **The browser needs a content cache:** the Cache API or OPFS, keyed by hash, so a page that
  loaded a world once doesn't fetch it again.
- **Live edits list changed hashes** in the section revision that carries them, so a client fetches
  only what changed.
- **As built (OW5k, a pack as a directory):** `cvc::ariadne::world_pack` (world_pack.h) is a
  directory with an index, `world-pack.index` at its root: one line per file,
  `<sha256> <size> <path>`, the path relative to the root. `write_world_pack_index` writes one for
  every file under a directory. A client is pointed at packs by `CVC_WORLD_PACKS` (directories,
  separated as PATH's are) or `world_replica::add_pack`. When the room's document URI does not
  give the relay's bytes here, the replica finds the document by the SHA-256 the room names
  (`room_world_source`), in the first pack that lists it and whose files all match its index
  (`world_pack::verify`: each file's size and SHA-256). It builds the world from there, and the
  document's assets resolve inside the pack. A pack with a file that differs from its index is
  refused, and the replica's status says which file (`AriadneOneWorld`). Still to come: packs from
  a cvcpkg package or an archive at a URL, a viewer document's and a command-line flag's packs,
  the relay deployed with a pack, the manifest's priorities, and fetching from the relay.

## 13. Private rooms: end-to-end encrypted, the relay only forwards

A private room's members talk, share media and run a world together; the relay forwards their
traffic and cannot read it. txwtf's encrypted messaging (`docs/ENCRYPTED_MESSAGING.md` there) is the
model: X3DH, the Double Ratchet, keys only in clients.

**What the relay can and can't see.**

- **It can't see content:** chat, media payloads, and the private room's world (sections, entity
  state, intents, poses) reach it as ciphertext.
- **It sees metadata,** as txwtf's server does: who is in the room, who sends, when and how much. It
  routes on a small clear envelope: room, sender, sequence, kind, and for media the RTP header
  SFrame leaves clear (enough for routing, simulcast layers and the active speaker).
- **It is not defended against** traffic analysis, a malicious member's client, or a weak backup
  passphrase.

**Keys.**

| Key | Type | Purpose | The relay holds |
|---|---|---|---|
| Device key | Ed25519 | today's device identity; signs the keys below | public only (pinned today) |
| Identity DH key | X25519 | X3DH | public only |
| Signed prekey | X25519, signed | X3DH, rotated | public only |
| One-time prekeys | X25519 | X3DH, used once, replenished | public only |
| Sender key | a chain key per member per room | encrypts what a member sends to the room | never |
| Backup | AEAD ciphertext, Argon2id from a passphrase | restoring keys on a new device | opaque ciphertext |

- **A key directory on the relay** holds the public keys (txwtf's E1). A user's devices group under
  their principal once S5 exists; before then a device is its own identity.
- **Verification is the users'.** The relay could hand out its own keys, so clients show a safety
  number (both devices' key fingerprints) to compare, and warn when a member's key changes.

**Sessions and room keys.**

- **Pairwise sessions:** X3DH to start, the Double Ratchet per message, between every two members.
  They carry direct messages and nothing else but keys.
- **Room traffic uses sender keys** (txwtf's group design): each member has a chain key for the room
  and sends it to every other member over their pairwise sessions; a member's messages are
  encrypted once under its chain and fanned out by the relay. Someone leaving makes everyone
  rotate. txwtf's per-message fan-out of a fresh key (`grp-dr-v1`) is right for chat but not for
  120 Hz intents and media frames; sender keys are.
- **Media is SFrame,** its keys derived from the sender key, as the conference roadmap's §6g plans.
- **Joining needs a member, not the relay.** An invitation is a room id and a secret passed out of
  band or over a pairwise session; a member admits the newcomer by sending it the sender keys. The
  relay can admit someone to the traffic, never to the content.
- **Larger rooms may want MLS** (RFC 9420): rekeying in log n instead of n. Sender keys first (Q13).

**The private world.**

- **The relay can't be its authority:** it can't see the poses. The members simulate it.
  - **Proposed first: one member's client is the authority** (the room's creator), running the
    holon that the relay runs for a public room. The others predict and reconcile against it, as
    they do against the relay. When it leaves, the next member takes over from its last snapshot.
  - **Later: lockstep.** Every member runs the same deterministic simulation from everyone's
    intents. Jolt's cross-platform determinism gate makes it possible; there is then no authority
    to trust or lose.
- **The world is the stock default world** (`cvc://worlds/default.ari`). Every client has it bundled
  (§12), so a private room fetches no assets and leaks nothing by fetching them.
- **A private world of one's own comes later,** with assets encrypted the way txwtf's media store
  does it: a content key per asset (XChaCha20-Poly1305), sealed to each member's key; the relay
  stores and serves only ciphertext.
- **What doesn't work in a private room:** anything the relay does by reading content. The speed
  veto and the energy policy are enforced by the authority member instead; area-of-interest
  filtering by position doesn't work unless members put a coarse cell id in the clear envelope
  (Q15); the relay keeps no world state and no history.

**Crypto library (Q12).** txwtf uses libsodium (X25519, Ed25519, XChaCha20-Poly1305, Argon2id) and
its sumo build in the browser. libcvc's device key uses OpenSSL, which has X25519, Ed25519, HKDF and
ChaCha20-Poly1305 but not XChaCha20, and Argon2 only from 3.2. Proposed: libsodium for the
end-to-end layer, through a cvcpkg recipe, on every target including wasm.

## 14. Local worlds: the lab and gym

The world document doesn't need a relay. Run in arigl, in the browser, from pycvc or headless, the
process runs the world document itself and is its own authority: it writes the sections of §3 into
its own state tree and simulates every entity. That is the lab: people and agents drive vehicles in
a world, change it, and measure what happens. With reset, step and observe from Python it is a gym.

- **One runtime, two places.** A C++ **world runtime** reads the sections and runs the entities:
  their plants, their controllers, physics, spawning. Locally it is the authority. On the relay
  (WD1 on) the same runtime is the holon's authority, and clients build theirs from the published
  sections. Nothing in the lab is a second implementation that the relay later replaces.
- **The lab comes first** because it needs no server: no S0, no prediction, no determinism gate.
  Each piece it builds is a piece WD2–WD5 need anyway.
- **The components are panels over sections.** Locally a panel writes the section. In a room the
  same panel sends a request that the world's rules check before the relay writes it (§6's tier 1).

**Headless first** (settled, owner, 2026-11-07). The world runtime needs no rendering. With no GL,
no window and no scene graph it still runs physics and the whole world: the physics world and its
bodies, the entities, their plants and controllers, spawning, the world clock, the sections and
`physics.stats.*`. Rendering is a view onto that world, never its owner. That holds on the relay, in
`ari` and `ari test`, in `pycvc.AriApp` and `Host(mode="headless")`, in `arix`, in a gym worker that
runs many worlds at once, and in wasm under node.

- **Scene realization splits in two.** Today it is all in cvcGL (§1, "Physics with no rendering").
  - **The world half moves to core libcvc.** `scene.physics:` and every node's `body:` become a
    `cvc::physics::world` with its bodies and materials. The shapes those bodies need (primitives,
    meshes for `hull` and `mesh` bodies, height fields) are built from data, not from VTK.
    `generated_world` produces its terrain, buildings, occupancy, roads and water in core, which
    the navigator's rasters and the plants' colliders need anyway.
  - **The view half stays in cvcGL.** It holds the SceneGraph nodes and binds them to the world's
    poses: `physics_scene_binding` reads from the core world instead of owning it.
  - So one document runs headless or in a window, and in a window it is the same world plus a view.
- **The loader runs a scene headless.** A headless host no longer drops `scene:`: its world half
  runs and its draw half is skipped.
  - A token says so. Proposed: `scene.physics`, meaning "the scene's physics and bodies run", which
    holds on every host, headless ones included. `gl.scene` keeps meaning "the scene is drawn".
  - A document that needs the world but no picture requires `scene.physics` and loads headless.
  - A computed `bind:` or a view-only node still needs `gl.scene`.
- **The same world, drawn or not.** The world steps on the world clock, never on frames.
  - A test pins it: one document's state hash after N ticks is the same headless and in
    `arigl --offscreen`.
  - The determinism gate (§5) runs headless.
- **On the relay** the headless runtime is the holon's world: one `cvc::physics::world` holds the
  document's bodies and the avatars, never two worlds side by side (Q9). S0's server-document
  runtime is the runtime this attaches to (ARIADNE_SCRIPTING_HOSTS.md §6.1).

**The four components,** each an `.ari` file a document imports (`cvc://` or `load:`, with
`link:` holes for the prefix and the viewport):

| Component | What it does | Sections | Built on |
|---|---|---|---|
| `world_source` | Picks the world: generated (today's world controls), a data bundle such as Austin, a flat square or a file. Regenerates it, with progress and a ready revision other panels wait on. | `scene.world.*` | `generated_world`; the world runtime turns the world into the navigator's rasters and the plants' colliders, buildings included |
| `vehicle_selector` | A list of the world's vehicle archetypes. The chosen one is drawn alone on a lit, shadowed studio set in its own viewport (a `scenes:` entry). Stats from the archetype's body: size, mass, power, top speed, wheelbase. Settings within the archetype's ranges. The policy: default or a trained network. Identity: name, team, two colours, metadata. A Spawn button. | `vehicles.*` (as built: the catalog, the selection, the spawn keys), `entities.*` | §4's identity, §5's `nav@1`, runtime spawning |
| `spawn_points` | A top-down minimap viewport: click to add a point, click one to remove or tag it (team, archetype). The policy: fixed, random, round-robin or nearest-free, per team or archetype. Points are checked against the world's occupancy and the water's depth for each archetype's medium (land or water); candidates are suggested along the roads, or over the water for a boat. | `spawns.*` | click-to-world picking; the road graph; the grid's water layer |
| `world_physics` | Physics on or off, speed, step and restart. A table of entities: bodies, active, contacts, step time; per vehicle its energy and forces. | `physics.*`, `physics.stats.*` | stats from the world runtime; built-in step and restart |

**Vehicles are archetypes.** The vehicle catalog is the world document's archetypes, beside
`person`: each names its plant (`kinematic`, `jolt`, `dynamic`, `dynamic4w`, `dynamicboat`), its
body (a `vehicle_desc` preset or its fields; a boat preset), its look (a mesh, or the generated
Humvee), and the controllers it allows. libcvc's default worlds ship the built-in vehicles; a site adds its own in
its own world document.

- **As built (L2).** The catalog is `world: vehicles: archetypes:`, a list of its own beside
  `avatars:`, so the holon's avatar (the first avatar archetype) is unchanged
  (`world_rules::vehicles`, [world_rules.h](../../inc/cvc/ariadne/world_rules.h)).
  - Plants (L2b, built 2026-11-14): every plant runs in the world's own `cvc::physics::world`,
    stepped once a step, on the clock. `jolt` is a Jolt vehicle (`nav_plant` with `step_world`
    off). `dynamic` and `dynamic4w` (`dyn_bike_plant`, `dyn_4w_plant`, with `step_world` off) take
    one substep around each of the world's steps (`before_world_step`, `after_world_step`), their
    chassis boxes bodies the world's contacts push back into the models. `kinematic` is nav's
    bicycle with a kinematic box that pushes what it meets. Each plant's entities have a
    navigator of their own on the grid; `physics.stats.vehicles` names each one's plant; cvcGL
    poses a box look's wheels where its plant has them. A spawn may name a plant of its own
    (`entity_spec::plant`), as a gym's agents do (L4).
  - Looks: a humvee is the vehicle-humvee package's Humvee when it is installed (found under the
    cvcpkg prefixes): in parts, its wheels turning, where the package has its `humvee/` parts
    (1.0.0+cvc.5 on; ARIADNE.md, "A model in parts"), else the one-piece `Humvee.glb`, oriented
    and scaled to the chassis as the nav demos do it; else its chassis box in the entity's colours
    with a cabin and wheels. `look: { model: | file: | asset: }` names another mesh.
  - Controllers: `nav@1` (with a policy per entity, by `policy_library`), `none`, or `external`.
  - Intents (L2a, built 2026-11-14): any entity takes a wanted steer and acceleration that
    replaces or blends with its controller's command (`sim_world::override_command`, which takes
    a blend weight on a plant), an external planar force on its drive (`cvc::nav::ext_force`),
    or both. They come from the entity's keys (`entities.<id>.intent.*`, `.force.*`), a second
    table the world block names (`world: vehicles: intents:`, a relay's published namespace, so
    a server document's program steers them), a thread-safe `WorldVehicles::set_intent`, and
    Python (`pycvc.WorldEntities`). An `external` entity is driven by its intent alone, and holds
    still without one. An intent-driven run reaches the same state hash headless and drawn.
  - Poses (built 2026-11-19): an entity with the `pose` controller is placed from outside, by a
    simulation the world does not run, and no plant integrates it. Its chassis is a kinematic box
    in the world's physics world, moved to each pose at the next step, so it keeps its archetype's
    look and label, casts shadows, is picked, pushes what it meets and is a foreign agent the
    navigators steer around; it needs no grid. Its poses come from its keys
    (`entities.<id>.pose.{x,y,z,heading,pitch,roll,speed,steer,t,ref}` or `.matrix`), a packed
    value of many (`entities.poses`, a text record a line, so a relay carries it), a table the
    world block names (`world: vehicles: poses:`, whose entries naming an archetype spawn and
    remove the entities too), and a thread-safe `WorldVehicles::set_pose` / `set_poses` (pycvc
    `WorldEntities.set_pose`, `set_poses` from numpy). Timed poses are drawn between the last
    two, a tick behind; a jump is taken at once. The box look's wheels steer by the pose's steer
    and roll at its speed, and so do a parted look's (built 2026-11-22: `look: { chassis:,
    wheel:, rig: }`, a chassis mesh, one wheel's and a rig, each wheel drawn on its own where
    `WorldVehicles::wheels` has it; ARIADNE.md, "A model in parts"). Every plant's wheels roll
    too. A scripted track is followed exactly, and its state hash is pinned
    headless, drawn and under `arigl snapshot` (`physics.hash`: 1 publishes
    `physics.stats.hash`). A drawn world now spawns `world: vehicles: start:` too, as a headless
    one does.
  - The runtime is `WorldVehicles` ([world_vehicles.h](../../inc/cvc/ariadne/world_vehicles.h)),
    one per `SceneWorld`, with nothing process-wide: a relay that runs a world per room (RM1,
    WD3) runs one per room, and each room's panels name its keys by their root (`world_source`'s
    `world:`, `world_physics`' `physics:`, `vehicle_selector`'s `vehicles:` and `entities:`).
  - Boats and spawns by medium (L3b, built 2026-11-16). `plant: dynamicboat` (or
    `dynamicboat:<preset>`, `launch` or `jonboat`; `vehicle:` overrides `mass` and `max_speed`) is
    a boat on `cvc::physics::dyn_boat_plant`, its hull a body in the world's physics world afloat
    on the world's water: the field a `water` node puts there, or, where the world has none over
    the grid's water (a generated world's sea with no water node), a still field at the water's
    level that `WorldVehicles` adds. The boats' navigator plans on the inverse grid: water at least
    the deepest boat's draft and `keel_clearance` deep, land and shallows blocked.
    - The grid's water layer: `nav::world_grid::water_depth` (the level less the ground at each
      sample, `nav::set_water`) and `solid` (what blocks a sample other than a water surface), and
      `nav::medium_grid(g, medium, depth)`, a car's grid with water deeper than a ford blocked or
      a boat's with only deep enough water free. `SceneWorld::grid` sets the water from a water
      node over the node's ground (its level) or a generated world's bodies of water.
    - The medium: each archetype's comes from its plant (`vehicle_plant::medium()`, `land` but for
      `dyn_boat_plant`'s `water`), with a boat's draft (`dyn_boat_plant::draft`: its keel or its
      propeller, the deepest boat's for every boat, which share a navigator) and half its length
      (`WorldSpawns::set_needs`). A car starts where the water is no deeper than `ford_depth`; a
      boat where it is at least the draft and `keel_clearance` deep and open water reaches half its
      length and `shore_clearance` more round it (`world: spawns:` knobs, 0.3, 0.3 and 0 m).
    - The filter: `WorldSpawns::choose`, `add`, `points()` (`free`, and `medium`: land, water, both
      or none) and the free-point fallback all take each archetype's medium's grid
      (`WorldSpawns::ground_for`). An untagged point serves only the archetypes whose medium it is
      on; a tagged point off its archetype's medium serves nothing. `suggest` follows the tag's
      archetype: roads on land (out of ford-deep water), or `water_spawn_points` over the water deep
      and open enough, spread over each body of water with room. A placed start off its medium (a
      car in a lake, a boat ashore) moves to a free point of its medium, as a blocked start always
      has: a regenerated world can flood a start a document gave.
    - `dyn_boat_plant` checks the ground under a start too (a ray from the hull's top to its
      deepest point), not only the field's box, which knows nothing of the terrain in it.
    - Boats are drawn as hulls (transfix/libcvc#1316: `add_hull_node`, a floating plant's box or
      default look as its hull). Not yet: boats in pycvc.
  - **The vehicles a world starts with.** `world: vehicles: start:` lists them (archetype, count up
    to 256, name, team, controller, plant, policy, `at`/`heading`), spawned when the world's
    vehicles are made. A document's `init:` runs before its world exists, and a spawn request
    already set when the vehicles start is ignored (a reload would spawn again), so this is how a
    document populates its world; `vehicles.spawn.count` spawns several at one request.
  - **On the relay** (the hand-off, WD3's first part). A server document (`arisrv --doc`) runs its
    scene's world headless, as any runtime without a scene adapter does, on the room's steps
    (`ServerDocument`; its physics world is the document's, apart from the holon's). Its vehicles go
    to every client as the room's entities (`conference::room_entities`): who they are in the
    revisioned section `conf.rooms.<room>.entities` (name, archetype, plant, controller, team,
    colours, chassis size, wheels, the look with a file's name alone), where they are on the pose
    stream beside the participants under entity pids (`~e<id>`, at most 30 Hz each, in every
    keyframe). A client plays them out with `entity_playout` (a client holon without physics: the
    participants' peer playout, no bodies) and `room_view` draws each as its vehicle's box look.
    `cvc://worlds/traffic.ari` is the stock server world: twelve blocks and eighteen vehicles.
    Not yet: an area of interest for entities (every viewer gets every one), one physics world for
    the avatars and the vehicles, a model look drawn on the client (it draws the box), the
    controller catalog's prediction (WD4: a client interpolates server-dynamic entities, so none is
    needed to watch them).
  - **Server-simulated entities by state** (a step toward WD3's server-dynamic entities, built
    2026-11-19 with the `pose` controller). A server that simulates its vehicles itself (a server
    document's program, or arisrvx's Python over a simulation of its own) publishes a table of
    poses (`server: publish: [fleet]`): an entry per vehicle naming its archetype and identity,
    and a packed value of their poses each step. A client's own world document names the table
    (`world: vehicles: poses: /fleet`) and its archetypes; its world spawns a `pose` entity per
    entry and places each where the server says, timed poses drawn a tick behind, so stock
    clients (arigl, arigl-web) draw them with the world's looks, labels and shadows, in a world
    that also runs physics of its own. The relay replicates values, not an entry's removal, so a
    server takes an entity out by emptying its entry's archetype. The pose stream (above) stays
    the path for a server document's own world's vehicles in a conference room; this one needs
    no room.
  - Not yet: the default meeting worlds' built-in vehicles (a stock world named by `--scene` is
    published, not run; `traffic.ari` is the server world with vehicles, and `world_lab.ari`
    declares its own); the model from a document's data package (the Austin package carries a
    copy, which `pycvc_gl.cars` reads).

**The gym** is the world runtime driven from Python or headless: `reset(seed)`, `step(actions)`,
`observe()`, a reward the user writes, and an episode log. It absorbs the glue in `pycvc_gl.cars`
(rasters, colliders, plants), which then becomes a thin layer over it. Training runs many worlds
headless; the same document opens in arigl to watch one.

- **As built (L4).** `cvc::ariadne::WorldGym` ([world_gym.h](../../inc/cvc/ariadne/world_gym.h))
  and `pycvc.WorldGym`:
  - **One app per gym.** Each loads its document headless on an app of its own (its state tree,
    clock, physics world and vehicles), so a process runs many; it pauses the clock, so only
    `step()` steps the world.
  - **reset(seed).** The world rebuilt as the document built it, every draw seeded (starts,
    goals, the spawn policy: `WorldVehicles::reseed`, `WorldSpawns::reseed`), and the agents
    spawned (`count` of the first archetype with nav@1, or a list of specs).
  - **step(steer, accel).** One navigator tick. Each agent's command replaces its controller's
    for the tick (`WorldVehicles::command`); NaN leaves it to the controller, so nav@1 is the
    baseline in the same loop. Goals are held (`set_wander(false)`).
  - **observe().** Per agent, as flat arrays: pose, velocity, steering, goal, contacts (counted
    after every physics step, `WorldVehicles::after_step`), out of the world, ray ranges on the
    grid, body and envelope.
  - **The reward and the log.** A reward the user writes, in C++ or Python (the default is
    progress, less collisions, plus arrival); a row per agent per step, to CSV or numpy;
    `<prefix>.gym.*` keys.
  - **The end.** Terminated when every agent with a goal is at it or one leaves the world (off
    its grid, or through its ground); truncated at `max_steps`.
  - **`pycvc_gl.cars`.** `GymCars` gives the template's `CarsState` and `step` over a gym, with
    `world_from_gym` for its rollouts and rasters; `--gym DOC` runs the template on it.
  - **The example.** `examples/ariadne/python/world_gym.ari` and `world_gym.py`: world_lab's
    worlds headless (`scene.physics` alone), arigl draws the same document.
  - **Fixed on the way.** `SceneWorld::restart` gives the vehicles the new ground bodies (a
    generated world's colliders come back with new ids), so a restart no longer counts the
    terrain as an obstacle.
  - **Then (the L4 follow-up).** Every plant in a scene world (`jolt`, `kinematic`, `dynamic`,
    `dynamic4w`; `entity_spec::plant`, `vehicles.spawn.plant`), so `GymCars` runs the cars
    template's plants in a world document (`--vehicle kinematic`, `dynamic:roboracer`); a
    world's buildings are obstacles, not ground (`SceneWorldBody::ground`: the height-field
    colliders alone); and `regenerate` makes a generated world per episode from the reset's seed
    (`SceneWorld::regenerate_world`).
  - **Not yet.** Vehicles do not steer around each other: the world runtime turns on none of the
    navigator's separation, yield or gap keeping, and freezes its sensing, so vehicles meet only
    physically, on one plant or several; the cars template's own worlds (its data, generated and
    flat builders) stay its own, beside the gym's.
- **As built (L4's twin).** What a differentiable twin of the gym's world reads, so a trainer can
  backpropagate through a model of it while the gym (Jolt, the physics worlds) stays the judge, as
  P8 did for the Jolt vehicle:
  - `WorldGym::fields()`: the navigator's grid and signed distance with its gradient, the
    ground's height and grip, and the navigator's settings;
  - `WorldGym::plants()` (`WorldVehicles::plants`): each agent's plant as a `cvc::nav::diff`
    model in SI, with its parameters, limits and state. On the dynamic plants it is the plant's
    own model, with what the model took of the last command in each substep after the driver.
    On `dynamic4w`, away from a collision, the replay is bit for bit
    (`AriadneWorldGym.ThePlantsAreModelsATwinReplays`).
  - GRL-SNAM's `grl_snam.gym_twin` is the torch twin over these.
  - **Not yet:** a twin of the driver (`dyn_driver`), of contact on the four-wheel model and of
    its `grade_force`; per-cell grip; a C++ twin rollout over a gym.
- **The tick (2026-11-15).** A world with vehicles runs on the simulation hosts' clock (0.01 s
  quanta, physics at 100 Hz; WORLD-CLOCK-SYNC-ROADMAP, "One tick"), and its vehicles tick at
  libcvc's one simulation tick, 0.06 s (`cvc::kSimTick`; `WorldVehicles::set_tick`,
  `gym_options::tick`). It was 0.05 s on the scenes' 1/120 s quanta.

**What the runtime needs that isn't there** (§1):

- `sim_world` takes agents at run time: add and remove, with a stable entity id each, on a plant
  too, and with a belief plane of their own if they need one. *(Built, L0's third part.)*
- A policy per agent, as `nav@1`'s params, loaded once per hash. *(Built: `policy_library`.)*
- A name per agent, and the team bound to Python and to documents. *(Built: identity in pycvc and
  under `<prefix>.nav.agents.<id>.*`.)*
- `generated_world` gives the runtime its whole world (buildings, occupancy, road graph, water),
  not only the height field, and the world-to-navigator glue moves from Python to C++. *(Built:
  the colliders, L0's second part; the grid, `cvc::nav::world_grid` and `SceneWorld::grid`, its
  last. The roads, for `spawn_points` (L3), come as the world's road mesh: its asphalt
  items, sampled for points along them.)*
- The document's physics publishes `physics.stats.*`. *(Built, L0's first part.)*
- Built-in handlers for `sim.step` and `sim.restart`. *(Built: `AppRuntime::step_world` /
  `restart_world`, `SceneWorld::restart`.)*
- A viewport click gives a world point (a ray against the scene, or the ground's height field).
  *(Built: `input: pick`, a cell pick against what the view draws, the ground included.)*

## 15. Phases

Each phase leaves the conference working. **WD** = world document. (S, G, W, H and D are the
scripting-hosts, wasm-guest, ariglx-web, holon and DSL-citizen phases in the documents above; G5 is
GENERATED-WORLD-ROADMAP.md's.)

| Phase | What | Depends on | Size |
|---|---|---|---|
| WD0 | **Done** (2026-11-07). The loose ends: `--set` after seeding, or a guard so a `--set` can't suppress the default world; the "under a sun" comment. Built as `--set` after the world and the room's policies, before a server document's `init:` (§1) | — | S |
| WD1 | **Done** (2026-11-07). **The world document seeds the room.** `arisrv --doc world.ari` publishes the document's `scene:` (objects, lights, shadows), in one revision (`write_room_world`). `cvc://worlds/default.ari` and `large.ari` replace the C++ seeds, and `--scene` names them. The light rig and shadows move from the conference document to the world document (Q1), and the conference document drops its `scene:` block. As built: the wire gained a rig's knobs and the shadows' interval; `room_world_from_scene` leaves out, with a warning, what the wire can't hold (other node types and sources, children, textures, shaders), and publishes every body as a static until WD3; `--scene` together with a `--doc` that has a `scene:` is refused; the C++ twins are the fallback | S0 (met by transfix/libcvc#1046) | M |
| WD2 | **Done** (2026-11-08). **The rules come from the document.** The physics, archetype, policy and controller sections (§3), with the activation tick. The holon and `room_view` read them instead of `avatar_body{}`, `kAvatarWidth`, `max_speed = 4.0` and the panel's "walker" literal. As built: the revisioned-section writer in core (`section.h`: `{epoch, at, rev}`, the revision last); the `world:` block (`world_rules.h`), whose stock worlds' twin is `default_world_rules()`; the four sections (`room_rules.h`), lists indexed since `walker@1` is no state name; the holon's rules by tick (`holon::set_physics` and the rest), the veto applied at each step, a late client's re-run from the tick, and a body change re-creating the avatars where they stand; gravity from the scene's `physics:`; `fixed_dt` stays the room's 1/120 s (a document's other value is a warning). Every avatar has the first archetype until WD4 and WD6 let a participant pick. | WD1 | M |
| WD3 | **Started** (2026-11-17: the vehicles). **Entities.** The entities table (§4); server-dynamic props and NPC bodies from the document and from server programs, simulated on the relay by L0's headless runtime; their poses on the pose stream; colliders for meshes. As built so far: a server document's world runs on the relay, and its vehicles reach every client as the room's entities (an identity section and pose-stream entries, played out and drawn: §14, "On the relay"); and (2026-11-19) entities a server simulates itself reach each client's own world by state, as `pose` entities placed from a published table of poses (§14, "Server-simulated entities by state"). | WD2, L0 | L |
| WD4 | **A controller catalog.** Kernels by `name@version`, a determinism gate per kernel, capability negotiation with an interpolation fallback; the vehicle as the second kernel. A participant picks from the archetype's list (§5k phase 3). | WD2 | L |
| WD5 | **Generated worlds** through the world document: G5's descriptor, height-field statics on the relay. | WD1, G5 | M |
| WD6 | **User looks and bodies.** Assets by hash, checked and rehosted by the relay; bodies clamped to the archetype (§5k phase 4). | WD2, S5 | M |
| WD7 | **User controllers as guests**, on the relay and the owner's client, metered and clamped; the threat model first (§5k phase 5, §5i D4). | WD4, G2, G4, S5 | L |
| WD8 | **Persistence.** Snapshot and journal of the world's state; restart restores it; per-principal saved state. | WD3, S5 | M |
| WD9 | **Cells and many holons.** Cell sections and paging, then subdelegation and handoff. | WD8, H3, H4 | L |

Rooms, features, delivery and privacy. **RM** = rooms, **CF** = conference features, **AD** =
asset delivery, **E** = end-to-end encryption.

| Phase | What | Depends on | Size |
|---|---|---|---|
| RM1 | **Many rooms on one relay,** each its own world, sections, holon and clock; the lobby section; bound reads per room. | WD1 | M |
| RM2 | **Rooms made at run time,** by server programs and by participants where the rules allow. | RM1, S0 | S |
| CF1 | **The features sections** and server tokens in `requires:`. | RM1 | S |
| CF2 | **The stock conference components** under `cvc://conference/`; the example documents become layouts over them. | CF1 | M |
| AD1 | **Started** (2026-11-23, OW5k: a pack as a directory with its index; a client finds the relay's document in one by its hash). **Assets by hash** in the manifest, with size and priority; the lookup order (bundle, cache, pack, relay); world packs from a cvcpkg package, an archive at a URL or a directory, each read through its index. | WD1 | M |
| AD2 | **Fetch by need:** colliders first, cells near the client, coarse before fine; stand-ins; the browser's content cache. | AD1, WD9 for cells | M |
| E0 | **Keys:** X25519 identity and prekeys signed by the device key, the key directory on the relay, safety numbers, the libsodium recipe. | — | M |
| E1 | **Encrypted direct messages:** X3DH and the Double Ratchet; `chat.ari` gets txwtf's lock. | E0 | M |
| E2 | **Private rooms:** invitations, admission by a member, sender keys, encrypted chat and membership. | E1, RM2 | M |
| E3 | **SFrame media** in private rooms. | E2 | M |
| E4 | **The private world:** a member's client as the authority over the stock default world; handover when it leaves. | E2, WD2 | L |
| E5 | **Private worlds of one's own:** encrypted assets sealed to members; lockstep as an option; MLS for large rooms. | E4, AD1 | L |

The lab's phases (§14). **L** = local world. They need no relay, so they can start before S0;
each builds what a WD phase needs.

| Phase | What | Feeds | Size |
|---|---|---|---|
| L0 | **Done** (2026-11-09). **The world runtime, local and headless.** The world half of scene realization moves to core libcvc (§14, "Headless first"): the document's physics world and bodies, and `generated_world`'s terrain, buildings and occupancy, with no GL. The `scene.physics` token; a test that a document's state hash after N ticks is the same headless and in `arigl --offscreen`. It reads a document's world sections and runs entities: `sim_world` with agents added and removed at run time; `nav@1` with a policy per entity; identity on entities; the whole generated world handed to the runtime, with its rasters and colliders built in C++; `physics.stats.*`; built-in step and restart; click-to-world picking in a viewport. pycvc bindings for all of it. | WD2, WD3, WD4, WD5 | L |
| L1 | **Built** (2026-11-09). **`world_source` and `world_physics`,** the two panels on pieces that already exist. As built: a node's `world: <name>` names the scene's worlds (generated, data, terrain, flat), and the scene's `world: { source, cell, half }` picks one. `SceneWorld::bind_worlds` keeps the others out of the physics world, and their nodes follow `scene.world.on.<node>`, so they are not drawn. It publishes `scene.world.*`: source, sources, node, kind, ready, rev, status, and the grid of the world on. `physics.enabled` (Q11 as proposed: off pauses the world), plus `physics.stats.step_ms_history` and `.nodes`. Per-vehicle energy and forces wait for L2's archetypes. | WD5 | M |
| L2 | **Built** (2026-11-11). **Vehicle archetypes and `vehicle_selector`,** with the studio preview. As built: `world: vehicles: archetypes:` (plant, preset and overrides, look, ranges, controllers); `WorldVehicles`, the scene world's entities, spawned as Jolt vehicles into its own physics world and driven by `nav@1` (a policy each) or held still (`none`), placed again on a world switch and back at their starts on restart; the `vehicles.*` and `entities.*` keys, and `physics.stats.vehicles` (speed, power, energy, wheel load) in `world_physics`; cvcGL draws each on its chassis (the Humvee model when installed), and `type: vehicle_preview` draws the selected one on a studio scene. No demo until L3 (owner, 2026-11-11). | WD4 | M |
| L2a | **Built** (2026-11-14). **Entity intents.** A document, a script, a server document or a C++ / Python host steers any world entity: a steer and acceleration in place of its controller's command or blended with it, a planar force on its drive, and the `external` controller (its intent alone). Keys `entities.<id>.intent.*` and `.force.*`, read each navigator tick; `world: vehicles: intents:` for a published namespace; `WorldVehicles::set_intent` from any thread; `pycvc.WorldEntities`. | WD4 | S |
| L2b | **Built** (2026-11-14). **Every plant in a scene world.** `kinematic`, `dynamic[:preset]` and `dynamic4w[:preset]` beside `jolt`, all in the scene's one physics world on its clock: the dynamic plants step there (a substep around each world step, `step_world` off) with their chassis against its buildings; the kinematic bicycle's box pushes what it meets. `physics.stats.vehicles` for each, and each look drawn (a dynamic4w wheel by wheel). | WD4 | M |
| L3 | **Built** (2026-11-11). **`spawns.*` and `spawn_points`,** with the minimap and road suggestions. As built: `world: spawns:` (points with a heading, team and archetype tags and a world; a policy, fixed, random, round_robin or nearest_free, kept per team, archetype or all); `WorldSpawns`, one per `WorldVehicles`, keeps the points per world, checks them against the grid, picks a spawn's start by the policy (aside when a vehicle sits on it), and suggests points along a generated world's road mesh; a minimap is a `mode: map`, `input: pick` viewport whose picks add, remove or tag points; cvcGL draws them tagged `spawns`. The demo is `world_lab.ari`, with every panel. | WD3 | M |
| L3b | **Built** (2026-11-16). **Boats as world vehicles, and spawns by medium.** `plant: dynamicboat` (launch, jonboat) on the world's water (a water node's field, else a still one at the water's level), its navigator on the inverse grid; the grid's water layer (`nav::world_grid::water_depth`, `nav::medium_grid`); each archetype's medium from its plant, and `world: spawns:`' `ford_depth`, `keel_clearance` and `shore_clearance`, so cars never start in a lake and boats only in water deep and open enough (§14, "Boats and spawns by medium"). | WD3 | M |
| L4 | **Built** (2026-11-12). **The gym:** reset, step, observe, reward, episode logs, headless; `pycvc_gl.cars` moves onto it. As built: `WorldGym` (C++, and `pycvc.WorldGym`), one app per gym, the clock paused so only `step()` steps it; `reset(seed)` rebuilds the world and spawns the agents with every draw seeded; `step(steer, accel)` is a navigator tick (NaN: nav@1 drives); the observation as flat arrays (pose, goal, contacts per physics step, out of the world, ray ranges, envelope); a reward of the user's; a log per agent per step (CSV, numpy); `GymCars` and `--gym` put `pycvc_gl.cars`' controllers on it; `world_gym.ari` and `world_gym.py` are the example. | — | M |

The one-world phases, **OW0** to **OW9**, are in §18.

**The first cut is WD0 + WD1** for the relay, and **L0** for the lab, which can run beside it. E0
and E1 need neither and can start any time. WD1 needs S0, which transfix/libcvc#1046 builds with
world sections in mind:

- **One write path.** The document writes through holes in its chroot, and the relay's shard
  sends `conf` plus the published namespaces. The world sections under `conf.rooms.<room>.*` are
  already in that scope, so WD1 points the same mechanism at them.
- **Revisions by hand.** A section's fields, then its `rev` last, in one program arrive in that
  order; a test pins it. WD1's revisioned-section writer, in core for L0 to share, is sugar over
  that.
- **The scene is kept.** The document's parsed `scene:` stays on its runtime for the world runtime
  to attach to.
- **`--set`** is still applied before the seeds and the document; WD0 moves it last.

## 16. Open decisions

- **Q1. Where does the look live? Settled (owner, 2026-11-07): the rig lives in the server.** The
  world document declares the lights and shadows, and every client draws the world under them.
  Still open: whether a viewer may lower their cost (shadow resolution, LOD, effects off) or adjust
  for accessibility (brightness, contrast). It never changes geometry or physics.
- **Q2. Do clients ever see the world document?** Proposed: no; only the derived sections (§2).
  S0 builds it that way: the document's own state stays under `ui.docs.arisrv`, which the relay
  never sends.
- **Q3. Which guest format for controllers comes first?** Proposed: native kernels now; wasm guests
  for world- and user-supplied controllers once G2 lands. DSL programs are for rules, not per-tick
  controllers, until their cost at 120 Hz per entity is measured.
- **Q4. How does a simulation change take effect mid-motion?** **Settled 2026-11-08** (Joe: "Yes,
  as proposed"): at a relay-stamped activation tick, with late clients replaying (§3). Built in WD2.
- **Q5. Who hosts user assets?** Proposed: the relay or its CDN, after checking them (§3, §6).
- **Q6. Who owns placed entities and saved state?** Proposed: the S5 principal. Open: what a guest
  without an account keeps, and for how long.
- **Q7. What persists, and for how long?** The state in §8, and its retention.
- **Q8. What scale does the first persistent world need?** Users per room or cell, and the world's
  size. This decides when WD9 is needed.
- **Q9. One simulator or two? Settled (owner, 2026-11-19): one, and the holon is the world**
  (§18). The holon runs avatars in Jolt at 120 Hz; `sim_world` runs nav
  agents at its own tick and reaches Jolt through `plant_host`. Proposed before: the entities table is the
  one registry, `sim_world` becomes `nav@1`'s batch kernel over the entities using it, and both run
  on the world clock. L2 builds the local half of it: `WorldVehicles` is the registry, its
  `sim_world` is `nav@1`'s batch kernel over the entities that use it, and their vehicles are in
  the scene's one physics world, stepped on its clock.
- **Q10. What does a team mean?** Proposed: a label and colours that spawn rules filter on, and the
  yielding `sim_world` already does. Rules and scoring by team come later, as server programs (§7).
- **Q11. What does "physics off" mean?** Proposed: `physics.enabled = false` pauses the world.
  Dropping vehicles to the kinematic plant is a per-archetype choice, not this switch. L1 built it
  that way: off, the steps due are dropped and the world holds still while the clock runs on.
- **Q12. Which crypto library for the end-to-end layer?** Proposed: libsodium, as txwtf, on every
  target (§13).
- **Q13. Sender keys or MLS for room keys?** Proposed: sender keys first; MLS if rooms grow past a
  few dozen members.
- **Q14. Who is a private world's authority?** Proposed: one member's client, with handover;
  lockstep later.
- **Q15. May a private room leak a coarse position for area-of-interest filtering?** Proposed: no
  by default; a room may opt in.
- **Q16. What is a world pack? Settled (owner, 2026-11-07):** a world document and its assets
  with an index, from any source: a cvcpkg package, a generic archive from a URL, or a local data
  directory on disk (§12).
- **Settled, headless (owner, 2026-11-07):** a headless runtime still runs physics and the whole
  world without local rendering. The world half of scene realization is core libcvc; cvcGL adds the
  view (§14). Open within it: the token's name (proposed `scene.physics`).
- **Q17. How do loaded and generated worlds meet? Settled (owner, 2026-11-19):** a generated world
  is a bundle (§18.8): the city bundle's format extended, one dataset path into physics, the
  navigator and the renderer, clients sent the bytes (or generating from the seed and comparing
  hashes), and a save in the terrain lab.
- **Settled with C++ for the core (owner, 2026-11-07):** the world runtime is C++, behind a scene
  node and pycvc; the lab's panels are `.ari` components over it.

## 17. Where this plugs in

- [`ARIADNE_CONFERENCE_ROADMAP.md`](ARIADNE_CONFERENCE_ROADMAP.md): §2 (the server is an `.ari` app),
  §5g (the shared scene), §5h (the holon; H2–H4), §5i (the DSL as a holon citizen; D1–D4), §5k
  (look, body, controller, energy).
- [`ARIADNE_SCRIPTING_HOSTS.md`](ARIADNE_SCRIPTING_HOSTS.md): §6 (`arisrvx`, S0–S7), §6.5.3
  (server-published subtrees), §8 (wasm guests, G1–G5).
- [`GENERATED-WORLD-ROADMAP.md`](GENERATED-WORLD-ROADMAP.md): G5 (the conference's world).
- [`WORLD_IDENTITY.md`](WORLD_IDENTITY.md): a world's spec, id and digest, the same world on every client
  and platform (WI1–WI7).
- [`WORLD-GEOMETRY-ROADMAP.md`](WORLD-GEOMETRY-ROADMAP.md): one world representation for rendering,
  physics and navigation.
- [`NAV-VEHICLE-PHYSICS-ROADMAP.md`](NAV-VEHICLE-PHYSICS-ROADMAP.md): the vehicle a second kernel
  comes from.
- [`DISTRIBUTED_STATE_ROADMAP.md`](DISTRIBUTED_STATE_ROADMAP.md): persistence, partitioning,
  subdelegation.
- txwtf's `docs/ENCRYPTED_MESSAGING.md` and `docs/ENCRYPTED_MEDIA.md`: the end-to-end design §13
  follows (X3DH, Double Ratchet, sender keys, sealed content keys).
- [`../CARS.md`](../CARS.md): the multi-car controller template, whose world glue the gym (L4)
  takes over.
- [`TEXMOL-F2DOCK-ARISRV-ROADMAP.md`](TEXMOL-F2DOCK-ARISRV-ROADMAP.md): F2Dock's docking service
  (its F3) is built on the `arisrvx` side as part of this work (Joe, 2026-12-13). A docking lab is
  a room (§10) whose features (§11) include docking, run by `arisrvx`, with the poses in its scene.

## 18. One world: the holon is the world

The owner's decision, 2026-11-19: "We need a single physics world. Everything happens in holons
and should step at 120 hz. The server document should describe the holon scene." Cars avoid people
and avatars, and they are also solid to each other, with real contact: a car pushes, and knocks an
avatar about by the physics. The demos run in the holon, not in a space beside it. Entities are
generic: a user, a navigator, or a trained navigator moves each one, so a vehicle can be a user's
avatar, an avatar can get into a vehicle and drive it, and, where the server allows, an avatar can
simply be a vehicle.

**What this replaces.** Today there are two simulations side by side:

- the holon's avatars, at 120 Hz, in a private Jolt world (`avatar_world`), with the room's
  statics built from the published scene (`room_statics`);
- the server document's world, `SceneWorld` with its `WorldVehicles`, in its own physics world on
  the simulation hosts' clock (0.01 s quanta, physics at 100 Hz; WORLD-CLOCK-SYNC-ROADMAP, "One
  tick").

A car and an avatar never meet: the car's pose reaches clients beside the avatars' on the pose
stream (WD3), and nothing collides them. Q9's proposal (`WorldVehicles` as the entity registry,
`sim_world` as `nav@1`'s batch kernel) stands; what changes is where it runs.

**In 2D.** A canvas game's world runs in the holon too, as a kernel the holon steps instead of a
`SceneWorld`: [ARIADNE_CANVAS_CV10.md](ARIADNE_CANVAS_CV10.md) section 6 (`holon::attach_arena`,
designed 2026-12-25, in the core since BK3a).

### 18.1 The clock: 120 Hz everywhere

- **One quantum, 1/120 s,** for every host and trainer: holons, scene worlds with or without
  vehicles, the gym, `pycvc_gl.cars` and the trainers. `kSimQuantum` becomes 1/120 s and
  `SceneWorld::use_vehicle_clock` stays only for the real-time catch-up. A host on the clock
  builds its plant world at the quantum (the cars template, the swarm); `world_config`'s own
  0.01 s default stays, where the determinism goldens and the trainers' 0.06 s run.
- **The navigator's tick is 7 quanta, 0.0583 s** (owner, 2026-11-19: "7 quanta"), the one default
  (`kSimTick`), still configurable. 1/120 s divides neither the old 0.06 s tick nor the 0.01 s
  quantum; 7 quanta is the nearest whole tick, 3% shorter than the 0.06 s the GRL-SNAM networks
  were trained at. The tick is held as a count of quanta, so no host ever rounds it.
- **Trained policies are checked at the new tick** before anything depends on them, and
  retrained at it if they lose ground. **Checked (OW1):** on Jolt RoboRacers through the city,
  the same 24 s at 0.06 s and at 7/120 s, 20 seeds of 48 agents, the shipped weights reach
  0.519 and 0.522 (+0.003, SE 0.014) and the untrained default 0.522 and 0.548 (+0.026, SE
  0.011); at 0.05 s, 0.515 and 0.501
  (`NavPlantConvergence.PoliciesHoldTheirReachAtTheSimulationTick`, `CVC_NAV_TICK_AB=1`). No
  retraining. The trainers' own defaults (`training_scene::dt`, the city story's 0.06 s, which
  GRL-SNAM's Python stories mirror) move with GRL-SNAM's hosts.
- **Not changed:** the 50 Hz drift-tooling protocol (`plant_log_scene`, `cvc plant-log`), which
  the plant fits were measured at.
- **120 Hz is the default, not a law:** a world may run at a rate of its own, and the relay's
  clients follow it (§18.9).

### 18.2 The world: the holon runs the document's scene

- **The holon owns the world.** It builds a `SceneWorld` from the server document's `scene:` (or
  the stock world `--scene` names) and steps it on its own clock, never the app's. Two holons in
  one process keep two worlds, as they keep two clocks.
- **Avatars are bodies in that world.** `avatar_world` keeps its controllers (the walker, the
  energy books, the veto) but loses its private `cvc::physics::world`: it drives bodies in the
  scene's world. Creation order stays statics first.
- **The scene's bodies are the statics.** `room_statics` goes: the document's own `body:`s are
  what avatars stand on, meshes, terrain and a generated world's buildings included, the same on
  every side.
- **Vehicles are in the same world.** `WorldVehicles` already puts every plant in the scene's
  world (L2b); now that world is the holon's, at 120 Hz.
- **As built (OW2):** `holon::attach_world(SceneWorld *)` on a server holon with physics, for a
  world on its quantum: the avatars move into the scene's physics world where they stood
  (`avatar_world` over a shared world it does not own: no stepping, statics, gravity or air of its
  own; `release`, `move_to` when the owner replaces its world), and the holon steps the world from
  its own step through `SceneWorld::follow`'s per-step hooks, each avatar driven just before each
  step. `AppRuntime::set_world_external` stops the document's runtime stepping it, and `arisrv`
  attaches a server document's world to the room's holon at start-up. A Humvee driven into a
  standing avatar carries it down the road and ends 0.67 m behind the same run without it
  (`AriadneOneWorld`). Clients still build their statics from the published scene (OW5).
- **Local is the same.** A lab, a gym or a demo with no relay runs a server-role holon in its own
  process: the same world, the same entities, the same code path as the relay. `WorldGym`,
  `HostCars` and the GRL-SNAM hosts move onto it.
- **As built (OW7, first part: a drawn host's world on a worker; the fleets roadmap's D3).**
  `cvc::ariadne::world_worker` attaches a scene's `SceneWorld` to a server-role holon of its own
  (physics on, at the world's rate, `holon_config_at`) and steps it on a thread: the holon's clock
  is lockstep, and the thread runs it one quantum at a time behind the host's clock, tick for
  tick, so the world takes the steps the host's own `follow()` would. The world is deferred
  (`SceneWorld::set_deferred`): a step writes no key, since a state subscriber runs on the thread
  that writes, and the host calls `publish_due()` (its syncs and telemetry) under the lock the
  steps take. The host holds that lock for its frame, and the worker yields to a waiting host
  between steps. A restart (the clock back to tick 0) anchors the world on the holon's clock again
  at once. A world behind its clock by the scene's `clock: { max_lag }` (0.25 s by default, at 1x
  and growing with the speed) holds the host's clock (`SceneClockDriver::hold`). On the frame's
  thread, as every single-threaded host (native or browser) steps it, the same setting is the
  catch-up one frame may run, so a document bounds its world's lag the same way on every host. arigl runs it with `--world-thread` (`AriRuntime::set_world_thread`);
  the frame publishes and draws from the poses the worker captured. Tests:
  `AriadneWorldWorker.StepsTheWorldAsTheHostsFollowWould` (24 kinematic and 4 Jolt vehicles,
  through a restart, the same poses bit for bit as the host's own follow, the per-entity keys
  written on the host's thread) and cvcGL's `test_world_worker_drawn` (bodies and their drawn
  poses as the frame's own follow leaves them). Measured on arigl with 200 kinematic vehicles at
  3.6x, alternating runs: 58.3 ms a frame against 66.4 on the frame's thread, the world at 3.6x
  both ways; the rest of the frame is drawing 200 vehicles (the fleets roadmap's FL2). Not yet:
  avatars and participants in that holon (relay-less arigl has none), the `scenes:` entries'
  worlds (they step on the frame's thread), the gym and the GRL-SNAM hosts on it, and the drawn
  host as the holon's client (OW5's entity playout). The fleets roadmap's entity view (FL2,
  `entity_view.h`) draws a world's vehicles at scale in both holons: a scene's own world, posed
  by the physics binding whether the frame or this worker steps it, and a relay's entities on a
  client, posed where its `entity_playout` shows them (`room_view`).
- **As built (OW7a, the gym in a local server-role holon).** `WorldGym` runs its world in a
  server-role holon of its own (`WorldGym::local_holon`), as a relay runs its world: physics on, at
  the world's rate (`holon_config_at`), its clock lockstep, so each step advances it one physics
  step at a time and the world takes the steps the gym's own clock gave it. The runtime steps it no
  more (`set_world_external`). A reset lets the holon go while the restart replaces the physics
  world, then attaches it again at tick 0. Run in the holon or on the gym's own clock
  (`gym_options::holon` off), every body's state is the same at the end of two episodes, to the
  bit, and the same on every run (`AriadneWorldGym`). `GymCars` (pycvc_gl.cars), and the GRL-SNAM
  hosts on it, run on the holon through it.
  - **People.** `gym_options::people` puts avatars in the world at each reset (`gym_person`:
    standing, or walking at a pace along a heading), bodies beside the cars as on a relay: the
    holon drives them and hands them to the navigators to steer around (OW4). The observation has
    their feet and velocity (`gym_observation::person_*`). A car commanded straight at a person
    standing 15 m ahead touches them and carries them off (35 m in 7 s); a car on nav@1 to a goal
    past a person keeps at least 2.9 m from them (centre to feet), touches no one and gets to its
    goal; a walker at 1.2 m/s covers 8.3 m in 7 s.
  - **A person hit is a person's.** The holon tells the vehicles which bodies are its avatars
    (`WorldVehicles::set_people`, with the movers), so a chassis's contact with one is a
    person's (`entity_info::person_contact`), not an obstacle's, on a relay as in the gym: the
    gym's `hit_person`, a collision for its reward.
  - **From Python.** `pycvc.WorldGym(..., people=[{x, y, yaw, walk}], holon=True)`, and
    `GymCars(..., people=...)` through it; the observation dict has `people`, `person_*` and
    `hit_person` (`test_pycvc_gym.py`: the car hits the person, not an obstacle, and shoves them).
- **As built (OW7b, the relay hosting the traffic world with people among its cars).** Composed
  as arisrv's main composes it (the server document `traffic.ari` at the room's 120 Hz, the server
  holon running its world, the runtime stepping it no more), without the transport: six people
  walk the streets at 1.4 m/s for a minute, crossing intersections, among its 18 cars on nav@1.
  All 18 drive (`ServerDocumentTest`). It found that a navigator only steered around a person
  (its separation, a nudge of its carrot) and never braked for one in its lane: a truck at its
  9 m/s ran into a person crossing ahead and carried them off at its speed (25 tick-frames of
  car-person contact a minute, all at speed; the closest a car came, 0.5 m centre to feet). Not
  run live: arisrv needs gRPC, which the Windows workstation's build lacks, so the live check
  (arisrv with `cvc://worlds/traffic.ari` and arigl clients walking) waits for a host with it.
- **As built (OW7c, cars brake for people).** The navigator brakes for a person in its lane
  (`cvc::nav::sim_world::set_people`, `people_brake`), after the drive, keeping the drive's
  steering: its lane is its half-width (its footprint's rr) and the person's radius, widened by
  how far a person walking at up to 1.5 m/s gets while it stops (a 0.3 s reaction and its
  braking); its front a wheelbase and its half-width ahead of its rear axle. It brakes as hard as
  stopping 1 m short needs, up to its braking (a plant's, or the kinematic arm's a_max, the tick
  run again from its start at the drive's turn), and holds a stop while the person is there. A
  vehicle a participant or a gym commands is its commander's to brake (an override_command), as
  is a parked one. `WorldVehicles` hands each fleet the holon's avatars as people with the movers
  (`set_brake_for_people`, on by default). Off, or with no people, the navigator is byte-unchanged.
  In the traffic world with six people for a minute: no car touches a person while moving (0
  touches over 1 m/s; the fastest car at a touch 0.12 m/s, the closest 1.44 m centre to feet),
  where steering alone ran into one at 9 m/s; all 18 cars still drive (`ServerDocumentTest`). The
  touches left are people walking into a car stopped for them: the test's people walk straight on
  whatever is in the way, and one stood against a stopped car most of the minute (15.8 m walked;
  the median 63 m). In the gym a car on nav@1 still keeps 3.1 m from a person and reaches its goal,
  and a car the gym commands still hits one.
- **As built (OW7d, scripted people step around cars; the live check).** A scripted person walks
  round a car in their way (`cvc/ariadne/people_walk.h`, `walker_velocity`): against each car's
  footprint grown by their radius and a margin, in the car's frame and by their motion relative to
  it, a moving car in their path over the next 2 s is waited for, or stepped out of the lane of
  when standing would be reached; a stopped car across their way is walked round its nearer end,
  one along their way passed on its nearer side. `WorldVehicles::footprints()` gives the cars as a
  walker sees them; the gym's walking people take their way from it before each step. In the
  traffic world for a minute with the cars braking: car-person touches go from 79 to 0, none while
  a car moved, the closest 1.12 m centre to feet, and the person who walked least walked 53.9 m
  (15.8 m walking straight on); all 18 cars drive (`ServerDocumentTest`, three runs: both, braking
  alone, steering alone). In the gym a person walking at a car parked across their way passes it
  1.96 m off their line, untouched (`AriadneWorldGym.PeopleAreInTheGymsWorld`).
  **Live:** the Windows workstation builds `arisrv` with gRPC now, from cvcpkg's grpc 1.68.2 and
  protobuf 28.3 (`cvcpkg install grpc protobuf --link shared`, `CVC_ENABLE_GRPC=ON`). `arisrv
  --doc cvc://worlds/traffic.ari` runs the world at 120 Hz with its 18 vehicles as the room's
  entities; one arigl client over gRPC walks its avatar back and forth, another over WebSocket
  stands and joins twice: both build the world document, see each other, and between the second
  client's two snapshots the cars have driven on (one truck gone, three rovers arrived) and the
  walker has walked into its view. Arigl's snapshot is checked by eye; the relay's poses are not
  read by the test document (its state is under its own prefix).

### 18.3 Contact

- **Every entity is a dynamic body of its own mass:** an avatar's 70 kg box, a car's chassis at
  its preset's mass. A car that drives into an avatar shoves it by Jolt's contact; an avatar that
  walks into a car is stopped by it (and a heavy enough push moves a light car).
- **The avatar stays upright.** The walker holds it upright and pulls its velocity back toward its
  intent within its force limit, so a knock is a shove and a slide, with the walker recovering.
  Tumbling and ragdolls are not in scope.
- **The server is the authority** for every contact. A client predicts its own entity against the
  others (§18.5) and is corrected by the server's poses.

### 18.4 Entities: one table

Every thing that moves is an entity in the holon (§4): avatars, vehicles, boats, props.

| Part | What it is |
|---|---|
| Archetype | The body and look: `person`, a vehicle preset, a boat. The world document's `world:` archetypes, avatars and vehicles in one list. |
| Controller | The kernel that turns an intent into forces: `walker@1`, a vehicle drive per plant (`kinematic`, `jolt`, `dynamic`, `dynamic4w`, `dynamicboat`). |
| Driver | Who supplies the intent: a participant, `nav@1` with the default policy, `nav@1` with a trained policy, a server program or script, or nothing. |
| Owner | The server, or a participant. |
| Identity | Name, team, colours, metadata (§4). |

- **An intent is the controller's.** The walker's is today's `avatar_intent` (a velocity and a
  yaw); a vehicle's is a steer and an acceleration (L2a's). The server's rules clamp either
  (§5).
- **A participant's avatar is the entity it owns and drives.** The participants' pose stream
  becomes the entities' pose stream; a participant pid names its entity.
- **As built so far (OW3, server side):** `holon::entities()` lists every mover (each participant's
  person, the world's entities) with its kind, controller, driver, owner and policy.
  `holon::set_driver(pid, entity)` puts a participant in a world vehicle: its person leaves the
  world (feet and reserve kept), its intent's drive axes (`avatar_intent::steer`, `throttle`,
  `brake`, on the wire as `intent.steer` / `.throttle` / `.brake`; §18.6) replace the vehicle's
  command, and it is where the vehicle is; out, the person stands beside it and the vehicle goes
  back to its controller. The room's entities carry `driver`. Not yet: avatars that are vehicles.
- **Built (2026-12-06): a person driven by a navigator.** A world document's people
  (`world: avatars: start:`, `person_start`: archetype, name, count, team, color, driver
  `nav@1` or `none`, policy, speed, at/heading, and a goal, a route with loop, or neither, which
  wanders) are bodies the server owns. `WorldPeople` (world_people.h), which `SceneWorld` runs
  beside its vehicles, is their navigator and nothing else: one `sim_world` on the kinematic arm
  over the world's grid (water deeper than walker@2's swim_depth blocked), a person a small, slow
  vehicle that turns about in place (0.35 m round, its own pace, 1.5 m/s^2, never backing up),
  sized into the trained policy's regime (0.4 normalized units per metre). Each person walks a
  grid A* route (grid_nav's `astar` and `simplify`), corner to corner, its navigator driving
  between them and steering round the others, the participants and the cars; the step's
  displacement over the navigator's tick is the velocity it wants, which `walker_velocity` holds
  clear of the cars' boxes. Their bodies are the holon's, under pid `world_person_pid(id)`
  (`~n<id>`), run as its participants are (the walker, the energy books, a respawn at its start
  when one falls off, the cars' braking and contacts), with the intents their navigator gives;
  `holon::people()` lists them and `participants()` no longer does. A program steers one by
  writing `people.<name or n<id>>.goal` ("x, y"). The relay sends them as the room's people
  (room_people.h: `conf.rooms.<room>.people.n<id>.{name, archetype, team, color, driver,
  policy}`, which only the relay writes; their poses beside the vehicles' on the pose stream), and
  `client_pump` registers each one as a peer: played out, a body its walker meets, never
  predicted. traffic.ari has six of its own: over a minute no car touches one while moving, every
  car drives, and they walk 79 m (median) round the blocks (`ServerDocumentTest`).
- **Navigators avoid everything they don't drive.** `nav@1` takes every other entity as a foreign
  agent (position, velocity, radius), avatars included, and passes on the right
  (`sim_world::set_foreign_agents`, `WorldVehicles::set_avoid`). **As built (OW4):**
  `WorldVehicles::set_movers`, which a holon running the world fills with its avatars before
  each step; a car on `nav@1` swings 3.1 m past a person standing in its lane and drives on,
  where without avoiding it carries them 34 m down the road (`AriadneOneWorld`).
- **Who is sent the entities' poses.** Every participant of the room (the roster) is a viewer of
  the pose stream (`room_pose_relay`), sent the entities in its area of interest (section 18.7).
  **Built (2026-12-25): watchers.** A host that only draws the room's vehicles, a `relay:`
  document's with `entities: true` (ARIADNE.md section 9.8.3), is a viewer without being a
  participant: its session writes its own `conf.rooms.<room>.participants.<pid>.watch.entities`
  = "1" (`room_watch`) and never `presence`, so the roster never lists it and the server holon
  never spawns it. arisrv lists the room's watchers (`room_watchers`, each only while a link
  holds its pid) in its ~1 s link pass and hands them to `room_pose_relay::set_watchers`; a
  watcher is sent the entities alone, no participant, on its connection (never a pose lane). A
  connection that closes is forgotten at once (`room_pose_relay::forget`), so one back on its pid
  starts with a keyframe; `room_departures` keeps a connected watcher's node, which holds its
  leaf, and removes it after the grace once its connection has gone. The client writes the leaf
  again on every join. `relay_session` plays the entities out (`entity_playout`, fed by the
  entity-only `apply_pose_snapshot`) and arigl draws them with `room_view::update_entities`
  (`relay_entities_view`). Tests: `RoomEntities.AWatcherIsSentEveryEntityAndNoParticipant`,
  `RoomEntities.AWatcherAloneIsSent`, `RoomEntities.AWatcherNoLongerListedIsForgotten`,
  `RoomEntities.AParticipantThatWatchesGetsOneStream`,
  `HolonSyncTest.TheEntitiesAloneArePlayedOutFromTheStream`,
  `HolonSyncTest.AWatcherIsListedApartFromTheRoster`,
  `RoomRelayLoopbackTest.ARelaySessionWatchingPlaysOutTheServerWorldsVehicles`, and the ctests
  `arisrv_vehicles_watch_arigl_grpc` and `_ws`.
  **Built (2026-12-25): addressing the drawn vehicles.** A document reaches them as its own
  nodes. By name: `room_view::update_entities` keeps a SceneGraph alias `entity:<name>` on each
  vehicle's own `entity_<id>` node (`SceneGraph::setAlias`, which `getGraphics` consults only
  after a miss; the alias is not a node, so removing by it unlinks nothing), clears it when the
  node goes or the name changes, and promotes past 32 the vehicle the main camera follows by
  name; so a viewport's `track: "entity:ALPHA 1"` follows a callsign across the world's
  rebuilds, where `entity_<id>` would not. By tag: `room_view::set_entity_tags` (default none,
  so a conference client's view of the room is as it was unless its host asks) lists each own
  node in `entity_tagged()` with the tags plus `team<N>`, and the host hands that list to
  `AriRuntime::set_scene_extras` (held weakly); `SceneSlot::extra` carries it to the views,
  whose `show:` / `hide:`, `override:`, `main_view:` and framing walks take it with the realized
  scene's nodes. `relay_entities_view` tags them `entities`, and so does arigl's world link for a
  document whose `relay:` block asked for `entities: true`; arigl's conference mode keeps the
  aliases only, so a conference document's `show:` lists draw the room's vehicles as before. The
  instanced batch past 32 (`room_entities`) is left untagged, since a
  `transform:` override on it would scale the positions in it too. A view writes how many nodes
  its `override:` entries reach to `viewers.<view>.override_nodes`. Tests: `cvcgl_remove` (the
  alias), `cvcgl_room_view` (alias and tags through renames, rebuilds and drops),
  `cvcgl_ariadne_views` (a host's tagged node in `show:`, `hide:` and `override:`, and counted
  in `override_nodes`), and `arisrv_vehicles_watch_arigl_grpc` / `_ws`, end to end: the client
  document's viewport tracks `entity:BRAVO 1`, a parked vehicle, and looks where the server
  parks it, and its viewports' `override:` entries reach the vehicles by `entities` (all four)
  and `team1` (that one).

### 18.5 Clients: the same world, predicted where it is yours

- **The replica builds the same world** from the scene it is sent (§12): the document's bodies,
  not only the statics the wire carries today.
- **Entities it does not drive are kinematic bodies** held where it shows them (the peers'
  playout), so its own entity predicts bumping into them and being pushed. `entity_playout` folds
  into the holon's peer playout.
- **The entity it drives is predicted** with its controller (the walker, or the vehicle's plant)
  and reconciled to the server's poses, as the avatar is today. A client without the kernel
  interpolates its own entity (§5).
- **As built (OW5a):** the room's vehicles are in the client's world. `holon::hold_entity(id,
  size, at)` holds one as a kinematic box of its chassis's size where the client shows it (its
  playout's pose, carried on along its velocity through the frame's steps; a replay holds it
  still), on `avatar_world`'s obstacles; `client_pump(..., entities)` holds every entity the
  `entity_playout` shows except the one the participant drives or is, and releases one the room no
  longer lists. arigl pumps the entities before the holon, so the walk it predicts meets the cars
  it draws: walking into a parked Humvee stops at its side, and a car at 3 m/s pushes the avatar
  along (`HolonPhysicsTest`), where before the prediction walked through and the relay's pose
  snapped it back.
- **As built (OW5b, the kinematic plant):** the vehicle a participant drives (or is) is predicted
  when it runs on the `kinematic` plant, as traffic.ari's trucks and rovers do. That plant is nav's
  bicycle integrated once a navigator tick on the tick's command, its chassis box moved a step at
  a time between where the ticks leave it, and nothing else moves a driven one, so a client that
  knows its numbers runs it step for step: `vehicle_kinematics.h`'s `kinematic_drive` (the
  wheelbase, lock, top speed, the acceleration it is held to, the rear axle, the steps per tick
  and substeps, the envelope) and the clock ticks the navigator ticks on
  (`WorldVehicles::kinematics`; `SceneWorld::follow` passes each step's clock tick to
  `before_step`), carried by the room's entities (`room_entity::drive`). The relay sets a driver's
  command after each step rather than once a frame, from the intent in force at that tick and the
  vehicle as the step left it, so the client's steps match it whatever the relay's frame rate.
  `holon::predict_vehicle` runs the model (`kinematic_vehicle_step`) as the walker is predicted,
  logged by tick, and reconciles to the vehicle's samples: within `reconcile_tol` in plan, nothing;
  else it starts again from the sample (`kinematic_vehicle_at`, which takes the box as moving
  straight through its tick, the pose stream carrying no angular velocity) and replays the inputs
  since. `client_pump` keeps the participant local and predicts the vehicle when its room entity
  carries the numbers, and arigl draws it at the predicted pose (`entity_playout::
  show_predicted`). The model stays within 0.05 mm of the relay's Humvee over 9 s of throttle, a
  turn, the brake and reverse (`AriadneOneWorld`); the holon predicts it with nothing to correct,
  and a 1.5 m push the client cannot know is corrected at the next sample (`HolonVehicleTest`).
- **As built (OW5c, the statics from the document):** the room names the document the relay runs
  (`room_world_source`: `conf.rooms.<room>.world_source.{uri, sha256}`, the URI it was named by and
  the SHA-256 of its bytes; arisrv writes it beside the room scene, none for a C++ twin). A client
  that resolves the same URI to a file with the same hash (a stock world it ships with, the first
  place section 12 looks) builds that document's world as the relay does (`world_replica`:
  `SceneWorld::from_scene`, its vehicles left to the room's entities, its keys under a prefix of its
  own), and its holon's statics are that world's: each static body as the world made it (a mesh's
  triangles, a terrain's field; `avatar_static::kind::body`) and the colliders a node makes at run
  time, as each becomes ready (a generated world's terrain, buildings and edge walls;
  `kind::geometry`, through `add_world_geometry`). Only what is in the world now counts (a scene's
  worlds are on one at a time). `client_pump(..., world)` takes them once the replica is ready,
  and the room scene's plane, boxes and spheres until then or when the document is another; arigl
  passes one and logs what it did. A client on a 1 m dome of terrain stands on it (z 0.99) where
  the room scene's statics put it on the slab below (z 0); on a generated world it stands at
  z 1.23 where the relay's ground is at 1.22 (`AriadneOneWorld`).
- **As built (OW5d, the dynamic plant):** the vehicle a participant drives (or is) on the `dynamic`
  plant is predicted too. That plant is dyn_bike_plant, the dynamic single-track model (tires,
  load transfer, actuator lag, the driver that turns nav's acceleration into a drive force), one
  model substep around each world step; its vehicle is its archetype's preset with five numbers
  (`vehicle_desc_of`), so the room's entities carry those, the navigator's hold on a command (the
  fleet's steering lock, the top speed and the braking a tick's acceleration is held to:
  `sim_world::plant_plan_of`) and the ticks it ticks on (`vehicle_drive.h`'s `dynamic_drive`,
  `WorldVehicles::dynamics`, `room_entity::dynamics`). A client builds the same plant with that
  vehicle alone and no world, one substep a physics step (`vehicle_dynamics.h`'s
  `dynamic_vehicle_model`), and steps it as the relay's world does, the box put where each substep
  starts and carried a step along at the model's velocity; `dyn_bike_plant::save` and `restore`
  keep and put back its state (the model's, the wheels', the driver's, the command), so the holon
  logs it by tick and replays from a sample as for the kinematic plant. The pose stream carries no
  yaw rate, steering angle or driver; a sample takes them from what was predicted for its tick
  (`dynamic_vehicle_model::at`). The client's model stays within 0.007 mm and 0.002 mrad of the relay's Humvee over 9 s of throttle, a turn, the brake and reverse (`AriadneOneWorld`); the holon predicts it with nothing to correct while it turns at up to 0.68 rad/s, and a 1.5 m push is corrected at the next sample, after which it agrees exactly (`HolonVehicleTest`).
- **As built (OW5e, the dynamic4w plant):** the four-wheel plant is predicted the same way.
  dyn_4w_plant is four contact patches, each corner's spring and damper, Ackermann steering and
  the same driver, its heights measured from the ground under its first vehicle's start. The
  room's entities carry the plant and that height with the rest (`dynamic_drive::plant`,
  `dynamic_drive::ground`), and the client's `dynamic_vehicle_model` builds whichever plant the
  vehicle runs on, the four-wheel one alone on flat ground at that height (`dyn_4w_plant::save`,
  `restore`, `box_pose`; a `dynamic_vehicle` holds either plant's state). The box rides at the
  model's height and leans with its pitch and roll, which the client draws. A driver's pose
  carries its heading alone, so a sample takes the suspension (heave, roll, pitch and their rates)
  from what was predicted for its tick, as it takes the yaw rate. The client's model stays within
  0.007 mm and 0.025 mrad of the relay's Humvee on dynamic4w over the same 9 s, its box within
  0.5 mm of the relay's height and 0.7 mrad of its chassis's attitude (`AriadneOneWorld`); the
  holon predicts it with nothing to correct, and corrects a 1.5 m push exactly (`HolonVehicleTest`).
- **Still to come:** for the statics: a document the
  client does not ship with, from a pack it was pointed at (OW5k: a directory), or fetched from
  the relay (section 12). A day-night cycle, set on the world clock or against the system clock,
  is FLEETS_AND_NIGHT_ROADMAP.md's NL5; a connected client takes the server's time of day, which
  OW5q's `shown_clock` already carries to what it draws (Joe, 2026-11-24).
- **As built (OW5f, the relay's world followed):** the relay publishes what its document has on
  (`room_world_on`: `conf.rooms.<room>.world_on`, `publish_world_on`, written when it changes):
  the scene's world that is on, and the params each generated_world node of it (of the scene,
  without worlds) made its world from, its DEM file as its key names it. A client's replica of the
  document follows it: it turns on the same world (`SceneWorld::set_world`) and makes the same
  generated worlds (`SceneWorld::follow_generated`: the node's keys take the params, a new preset
  first so it does not quick-set the counts over them, and a new world is asked for), and builds
  its statics again from the world on. A client on the relay's slab stands on the dome once the
  relay switches to it (z 0.99), and after a Regenerate with another seed and preset its ground is
  the relay's new ground (z -3.963 where it was 8.803; `AriadneOneWorld`). The params no key holds
  (the cell, the terrain's and the raster's caps) stay the document's, which are the relay's;
  a DEM file the client cannot resolve makes its world from the default generators, as the relay
  would.
- **As built (OW5g, the world's ground under the prediction):** the relay's vehicles drive on the
  world on's ground: its terrain where its node makes one (a generated world's), else its first
  node's navigator grid between samples (`vehicle_ground_height`, now public). A client building the
  same document has both (`SceneWorld::vehicle_ground`: the same grid from the world block's cell
  and half, the same terrain), so its replica hands that ground to the holon
  (`world_replica::ground`, a revision more each time its grid or terrain changes; `client_pump`
  calls `holon::set_vehicle_ground`, which rebuilds each predicted model on it, its state kept),
  and the dynamic plants' models drive on it: the slope's grade in the driver and the model, the
  bike's box on the ground and leaning with it (`dyn_bike_plant::box_pose`), the four wheels on
  the ground under each (a sample at rest settles its suspension there). The four-wheel model
  measures its heights from the relay's datum (`dyn_4w_plant_options::reference`, opt-in, unset
  by default), so its heave is the relay's on any ground. Over a 3 m dome the client's model stays
  within 0.5 mm (bike) and 0.6 mm (four wheels) of the relay's vehicle over 9 s as it climbs
  0.7-0.8 m, where on flat ground it strays 3.2 and 4.6 m (`AriadneOneWorld`). The driver's hold
  on a slope is not in the pose stream: a vehicle first predicted while parked on a slope starts
  from a fresh driver, and the relay's samples correct the difference.
- **As built (OW5h, the relay's surfaces):** a static body's material is the document's
  (`physics: { materials: ... }`, a body's `material:`), and its id is the world's own, so a
  client's statics used to take the default surface. The replica's statics now carry each body's
  material by value (`avatar_static::material`, read from its world), and the client's avatar
  world adds each distinct one once and puts the body on it: an ice rink is ice on the client too
  (friction 0.05, restitution 0.1), a rubber track rubber, a plain slab the default
  (`AriadneOneWorld`). A generated world's items carry their own surface classes already. The
  rain's friction (a weather node's, which moves the surfaces' friction with the wetness) is the
  relay's alone: a client's surfaces stay dry.
- **As built (OW5i, the jolt plant):** the vehicle a participant drives on the `jolt` plant is
  predicted too. That plant is a Jolt vehicle in the relay's world (nav_plant): the engine's
  wheels, suspension, powertrain and driver, the navigator's command given to `world::drive`. The
  room's entities carry it as they carry the dynamic plants (`dynamic_drive::plant` `jolt`,
  `WorldVehicles::dynamics`). A client's `dynamic_vehicle_model` runs it in a Jolt world of its
  own, made as the relay's scene world is (its step, gravity and solver settings), with the
  holon's statics (the replica's, each body on its surface: OW5c, OW5h) and that vehicle alone
  (an `avatar_world` made from a `world_config`). The whole of that world, saved each step
  (`world::save`, whose Jolt state holds the vehicle's wheels, gearbox and driver), is the
  vehicle's state (`jolt_vehicle_saved`): the holon logs it by tick, and a sample restores what was
  predicted for its tick, puts the chassis at the sample's position, heading and horizontal
  velocity (its pitch, roll and spin the predicted ones), and replays from there. New statics
  rebuild the model's world, the vehicle placed again where it is. Found: the gearbox, clutch
  and engine are not in the pose stream, and they matter. The relay's Humvee pulls away about half
  a second after a fresh model would (the navigator's hold before the driver got in is left in its
  powertrain), so running the model open loop from a sample strays metres. With the relay's
  sample every 4 ticks, as the holon takes them, each sample finds the model within 3 mm and
  0.6 mrad of the relay's vehicle on flat ground, and 5 mm and 1.7 mrad climbing the 3 m dome;
  its ride height is within 3-5 mm, and its pitch and roll within 0.02 rad (a sample does not
  carry them; `AriadneOneWorld`). Two models on the same statics agree exactly, and a 1.5 m push
  is corrected at the next sample (`HolonVehicleTest`).
- **As built (OW5j, boats):** the boat a participant drives (`dynamicboat`) is predicted too. The
  relay runs it on `dyn_boat_plant`: its hull a body in the world that the water's field floats and
  drags, its driver turning the navigator's command into a throttle and a rudder every world step.
  The room's entities carry it as they carry the other plants (`WorldVehicles::dynamics`; the boat
  is its preset with its mass and top speed, `boat_desc_of`). A client's `dynamic_vehicle_model`
  runs the same plant in a Jolt world of its own made as for a jolt vehicle, with the holon's
  statics and their water. The water comes with the statics (`world_replica::water`,
  `holon::set_statics`): the replica's world's fluid fields (a water node's), else the still water
  the relay adds for its boats over the grid's lake (`boat_still_water`, which `WorldVehicles`
  now calls too). The boat's state is that world, saved each step, and the driver's memory, which
  the save does not hold (its speed and rudder trims, the acceleration it last measured, the
  command it holds: `dyn_boat_plant::remember` and `resume`). A boat goes on the water at its
  first sample over water deep enough for it (`dyn_boat_plant::attach`); until then, and without
  water, it is played out. With the relay's sample every 4 ticks, each finds the model within
  0.8 mm and 0.08 mrad of the relay's launch on a still lake, afloat within 0.03 mm of its height
  and 5 mrad of its pitch and roll (`AriadneOneWorld`). Two models on the same water agree
  exactly, and a 1.5 m push is corrected at the next sample (`HolonVehicleTest`). A sea's waves
  came with OW5l.
- **As built (OW5l, a sea's waves):** the relay's world reads its water's waves at the clock's
  time: `SceneWorld::follow` sets the world's field time to the clock's at its first call, as
  `world::follow` does, so the step ending on tick T reads the sea at T x fixed_dt however long the
  holon ran before the world was attached. (Before, the field time counted from the world's own
  first step, so a world attached late floated its bodies on other waves than the drawn sea, which
  is drawn at the clock's time.) A client's boat model sets its world's field time to the sample's
  tick x fixed_dt (`dynamic_vehicle_model::at`; the holon passes the server's tick), and each step
  adds fixed_dt, so it reads the same waves at the same tick. On a lake with a 14 m/s wind sea
  that heaves the relay's launch 0.71 m, each sample finds the model within 2.2 mm of it and
  6.4 mm of its height; a model reading the waves half a second off is 171 mm off its height
  (`AriadneOneWorld`). A model starts at rest, level, where the relay's hull may already be
  pitching on a wave (the driver's pose carries its heading alone), so its attitude is up to
  145 mrad off in the first second; the same waves bring it within 23 mrad of the hull's pitch and
  roll, and 1.4 mrad of its heading, from then on. The replica's water is its document's: a sea
  the relay's storms change on the clock's periods (a weather node) came with OW5q.
- **As built (OW5m, a vehicle's attitude in its pose):** the pose stream carries an entity's
  chassis's attitude and vertical speed when its chassis is a body in the relay's world (a jolt
  vehicle's, a boat's hull, a dynamic plant's box), for the room's entities the relay streams
  (`conference::entity_pose_subjects`, which every client draws them by) and for a driver's pose
  alike (`entity_ride`); before, a turn about z alone. So a client draws
  the room's vehicles pitched and rolled as they are, and a jolt or boat model takes its chassis's
  pitch, roll and vertical speed from each sample (`dynamic_vehicle_model::at`), its spin still the
  predicted one (the stream does not carry it). A sample with a heading alone, an older relay's,
  keeps the predicted pitch and roll (`HolonVehicleTest`). The driver's pose is within 4e-8 rad of
  the hull's attitude. On the waves of OW5l the model is within 7.9 mrad of the hull's pitch and
  roll from its first sample (145 mrad before) and 2.6 mrad from the second second, and within
  4.7 mm of its height; the jolt Humvee within 3.7 mrad (17.5 before) and 0.4 mm of its height
  (`AriadneOneWorld`). A model reading the waves half a second off now drifts only 18 mm from the
  hull's height between samples, since each puts it back. The driver's drive axes read the
  pose's heading whatever its tilt (holon's `heading_of`).
- **As built (OW5n, a vehicle's spin and steering in its pose):** the pose stream carries each
  entry's angular velocity (mrad/s) and a vehicle's steering angle (microradians), as differences
  like the rest (`PoseEntry.wx, wy, wz, steer`; `PoseSnapshot.carries`, whose kCarriesMotion bit a
  relay before OW5n leaves 0, so its zeros read as not known rather than not turning). The relay
  fills them from the chassis body (`entity_ride`) and the plant's steering (`entity_info::steer`,
  `holon::steer` for a driver), and a client's sample carries them (`pose_sample::steer`) through
  `holon::apply_authoritative` to `dynamic_vehicle_model::at`: the dynamic plants take the
  steering angle and the yaw rate, dynamic4w the roll and pitch rates too, a jolt or boat model
  its chassis's spin. A dynamic4w model also takes its suspension's pitch, roll and heave from the
  sample (the relay's box's attitude, OW5m; the heave from the box's height, `dyn_4w_plant::
  box_pose` inverted); its heave rate stays the predicted one, since the pose's vertical speed is
  the box's after the relay's step under gravity. A client that starts predicting a vehicle the
  relay is already driving starts it as the relay has it, not level, still and with its wheels
  straight: joining a four-wheel Humvee mid-turn through the pose stream, its model is within
  0.7 mrad of the chassis's pitch and roll and 0.3 mrad of its heading (94 to 98 and 10.5 before;
  24 to 25 and 10.4 with the attitude alone), and within 2 mm of its height in the stream's
  millimetres (`AriadneOneWorld`); a sample places the holon's model with the relay's steering and
  yaw rate (`HolonVehicleTest`). The jolt Humvee is now within 1.1 mrad of its chassis's attitude
  (3.7 before) and the boat on OW5l's waves within 3.6 mm of the hull's height (4.7 before); a
  boat model reading the waves half a second off drifts 8 mm between samples, a second off 15 mm.
- **As built (OW5o, the room's vehicles in the car a client drives):** a jolt or boat model's
  world holds a box for each of the room's vehicles the client shows (`dynamic_vehicle_model::
  hold_obstacles`, from the holon's held entities: `holon::held_obstacles`), so the car the client
  predicts meets them as the relay's meets those vehicles, instead of driving into them between
  samples. Before each step each box is put where its vehicle is to be at the step's end, on from
  where it was shown along its velocity, as the walker's world holds them. A vehicle the relay
  moves as it will (the kinematic plant's box) is a kinematic box; one the relay's world can push
  (a jolt vehicle, a dynamic plant's box) a body of its mass (`room_entity::dynamics`, passed to
  `holon::hold_entity`), put where it is shown before each step, so the car shoves it as the
  relay's does. The boxes are made with the model's world (`jolt_vehicle_world::obstacle_room`:
  one for each vehicle held and two more of each size and mass), since its saved states must keep
  the same bodies; a box no vehicle holds waits out of the way. When more come into view than it
  has room for, the holon makes the model again with room, the vehicle where it is, as a change of
  statics does (`holon::vehicle_rebuilds`). The relay's car at full throttle into a parked
  vehicle: the client's model, sampled every 4 ticks through the pose stream, is within 3.9 mm of
  it at each sample holding the parked vehicle's box, 50 mm without (a kinematic-plant vehicle);
  4 mm and 21 mm for a parked jolt Humvee the car shoves 4 m (`AriadneOneWorld`). The car a holon
  predicts stops at a held vehicle and drives through one it does not hold (`HolonVehicleTest`).
  A vehicle is held where it is shown, its playout's delay behind the relay; a parked one is
  where it is. Avatars are not held yet: they could be bodies of their 70 kg as the relay's are,
  less the walker that pulls one back toward its intent. The dynamic plants' models still meet
  nothing, though the relay's boxes for them are bodies whose collisions go back into their
  plants.
- **As built (OW5p, the room's avatars in the car a client drives):** a jolt or boat model's
  world holds each peer on foot too (`holon::held_obstacles`): a box of the avatar body's size and
  mass (0.5 x 0.5 x 1.7 m, 70 kg) upright over its feet where the client shows it, frictionless as
  the relay's avatar is, so the car the client predicts knocks it aside and is slowed by it as the
  relay's is. A peer aboard a vehicle the room shows (its driver, or the vehicle that is its body)
  is not held, its pose being the vehicle's (`holon::set_aboard`, from `client_pump`). Every box
  with a mass is frictionless now: a vehicle shoved along rolls on its wheels. A box with a mass
  the step knocked off where it is shown (more than 0.1 m or 0.5 m/s) is left to the model's world
  until where it is shown catches up with it: shown a playout's delay behind the relay, it would
  otherwise be put back where it stood before the knock and knocked again every step. Within reach
  of the chassis it stays so; clear of it, it is put back after a second whatever. The relay's car
  at full throttle into a standing avatar: the client's model, sampled every 4 ticks, is within
  3.9 mm of it at each sample holding the avatar's box, shown where the relay has it or 12 ticks
  behind, and 4.9 mm without (`AriadneOneWorld`); the 70 kg barely slows a 2.7 t Humvee, so the
  box matters most to what the car does to the avatar. The parked jolt Humvee OW5o's car shoves,
  shown 12 ticks behind: 9.0 mm holding its box, 21 mm without (before this, holding it was worse
  than not: put back each step where it stood, it was hit again and again). A knocked avatar's
  box has its walker (`vehicle_obstacle::walk_force`, the policy's force_max): pushed back toward
  the velocity it is shown at with up to that force each step, upright, as the relay's walker
  pushes the avatar toward its intent; knocked ahead by a car that then brakes, it is at worst
  0.50 m from the relay's avatar (most of it the playout's delay), 2.17 m without. The car a holon
  predicts ends 0.17 m short of where it gets with no one there, and exactly there with the peer
  aboard (`HolonVehicleTest`). The avatar's mass is the rules' avatar body's, as every avatar's
  is on the relay (`holon::set_mass` is not used by a host).
  A dynamic or dynamic4w model meets the room too. Given the statics or room for the room's
  boxes, its plant's chassis box is in a world of its own with them (`dynamic_vehicle_model::
  meets_world`; dyn_bike_plant's and dyn_4w_plant's `options.physics`), and what it hits goes
  back into the model as on the relay; the world is saved with the model's state
  (`dynamic_vehicle::world`) for the holon's replay. Touching the ground is not a hit:
  `avatar_static::ground` marks it as the relay's world does (`SceneWorld::ground_bodies`: the
  world on's ground bodies, a generated world's terrain; the room scene's plane), and
  `avatar_world::ground_bodies` hands it to the plant. A model made without a world has no room,
  so the first vehicle or avatar held makes it again with one. The relay's dynamic or dynamic4w
  car at full throttle into a parked kinematic-plant vehicle: within 0.6-0.7 mm of it at each
  sample holding the parked vehicle's box, 375 mm without; into a standing avatar, 0.6-0.7 mm and
  5.4 mm (`AriadneOneWorld`). The car a holon predicts on either plant stops at a held vehicle
  and drives through one it does not hold (`HolonVehicleTest`).
- **As built (OW5q, a sea the relay's storms grow):** with a scene wind and a weather node, a
  storm's gust front moves the wind on the clock, and a water node's sea, which lags its wind,
  takes a keyframe at most once a crossfade, its field going in after a clock tick it names
  (`SceneColliders::from_tick`). Three parts:
  - **On the relay's clock.** The sea's keyframes, the front in `wind.front` and a new storm-wind
    peak were timed on the app's world clock, which nothing drives once a holon runs the document's
    world on its own clock (`holon::attach_world`, arisrv's `set_world_external`): on the relay the
    front never grew the sea. `SceneWorld::sync(clock)` now times them on the clock the world steps
    on (`follow` passes its own; `WaterRuntime::tick`, `WeatherFriction::read_keys` take it). On a
    holon's clock the storm lake's sea takes the same 3 keyframes as on the app's, and the crate
    floats alike to the bit in all 1080 frames (1 keyframe and 600 frames apart before;
    `AriadneSceneWeather`).
  - **Published.** A sea lags its wind, and the front moved the wind before a client came, so a
    client cannot grow the relay's sea from the document. The relay publishes each water node's
    last keyframe with what it has on (`room_world_on`'s `seas`: the old and new keyframes' winds,
    the crossfade, the count and the tick its field went in after; `SceneWaterKeyframe`,
    `world_on_of`), to 17 digits so they come back to the bit.
  - **Followed.** A client's replica makes the same sea from it (`WaterRuntime::follow_sea`,
    `SceneWaterSeaClock::follow`: the keyframes' h0 and fetch maps from their winds, the old one's
    after the first), in place of its own lag, and hands the holon the new water with that tick
    (`world_replica::water_revision`, `water_from_tick`; `holon::set_water`). A boat's model keeps
    the water by tick (`dynamic_vehicle_model::set_water`, the last 8) and floats each step on the
    water of the tick it ends on (the world's field time tells the tick), so a replay from before
    the tick floats on the water before it; a saved state carries the water it was saved on
    (`jolt_vehicle_saved::water`), since a world restores only onto that sea. A water node's new
    field no longer rebuilds the replica's statics: before, a document with a water node built them
    again every frame, its field never counted as taken.
  The relay's launch crossing a lake as a storm's front grows its sea (3 keyframes in 9 s): the
  client's model, sampled every 4 ticks, is within 0.5 mm of its height, 0.1 mrad of its attitude
  and 0.8 mm of its place following the relay's sea, and 2.5 mm, 0.4 mrad and 1.0 mm on its
  document's; the client's sea is the relay's keyframe for keyframe (`AriadneOneWorld`). A model
  given a 14 m/s keyframe from tick 130 floats as one without it to the bit up to there, 0.19 m
  apart by tick 200, and replayed from tick 100 floats on the calm water again.
  - **The air on the hull.** The replica's air (the scene's wind with the storms' fronts, a flow
    field) goes to the boat's model with the water (`world_replica::water`, after the water), so
    the storm wind blows on its hull as on the relay's; it is the relay's air to the bit at every
    point and time checked, a front of over 8 m/s in it. On that lake, 0.7 mm off the launch's
    place with it, 0.8 mm without (the launch, sampled every 4 ticks, feels little of it
    between samples).
  - **The relay's storms.** Its weather nodes' events (a live `weather.events`) and storm-wind
    peak with the tick it went in after go in `room_world_on`'s `weathers`; the replica's weather
    takes them at once (`WeatherFriction::follow`, `SceneWorld::follow_weather`: nothing steps
    the replica's world to switch a peak in) and makes its air again, which the holon takes as
    new water after that tick.
  - **What the client draws, at the relay's time.** One key under the scene's state prefix,
    `shown_clock` (`shown_clock.h`), is the time the scene is drawn at: every drawn node whose look
    moves with time reads it in place of the app's world clock (the water's waves, the weather
    node's storms, rain and lightning, the cloud sky's drift and morph, the forest's and a
    generated world's foliage's sway, a wave_sea), and seeds it empty. A water node also shows
    another host's sea through its `water.sea` key (a keyframe, `format_sea_keyframe`) in place
    of its own lag (`scene_water_followed`); the drawn node, with a body or without, and
    `WaterRuntime` both read it. arigl writes them each frame after `client_pump`
    (`show_relay_seas`): `shown_clock` the relay's time as the holon counts it; each water node
    of the relay's document its document has, the relay's keyframe; each weather node, the relay's
    events and peak; and the sun, `lighting.key_azimuth` and `lighting.key_elevation` (the rig's,
    which the clouds and the stage lighting are lit from), the relay's key light from the room's
    scene env. No sun moves with time (there is no day cycle), so the relay's sun is the one its
    document lights the room with, followed when it changes. The drawn water's field follows
    `water.sea` at the next frame, and a storm alive at a shown time of 0 is gone 600 s on, 0 again
    what the app's clock gave (`cvcgl_ariadne_physics`). Checked by hand with `arigl snapshot`: on
    a lake, the same shown time draws the same image twice, another time other waves, and a
    25 m/s `water.sea` a rougher, foamier sea; `lsystem_forest.ari` (forest, wave_sea, cloud sky)
    draws the same image twice at one shown time and another at another. A generated world's
    foliage was not rendered; the swarm's pulse and the vehicle studio's turntable keep the app's
    clock (they are not the world's look).
  - **The fetch map is the last keyframe's.** The relay's sea kept its fetch map when the open
    fetch alone changed, where a client following the keyframe made the new one; it now makes it
    again when the fetch moves too (`SceneWaterSeaClock::advance`). A sea followed from each of
    its keyframes, through a stronger wind, a turn and a shorter fetch, is the grown sea's at every
    one: the same h0, full fetches and fetch maps (33 keyframes; the last differed before).

- **As built (OW5r, a sample corrects all of a vehicle's motion):** three gaps OW5n left.
  - **A kinematic vehicle turns through its tick.** The relay's kinematic box goes on a line from
    the bicycle's box at a navigator tick's start to its box at the end, its yaw too
    (`move_kinematic`), so its velocity and yaw rate are the same all through the tick and the
    pose's angular velocity is that rate. `kinematic_vehicle_at` now takes it: the box turns at
    the sample's yaw rate through the rest of the tick, and the bicycle starts the next tick at the
    heading the relay's has there. Before, the box went straight and the next tick started at the
    heading the sample had, short of the rest of the tick's turn. A kinematic Humvee placed from
    the relay's samples every 4 ticks (154 of 180 part-way through a 12-step tick), turning at up
    to 1.47 rad/s: 2.3 mm off at a sample, 4.4 mm without the yaw rate (`AriadneOneWorld`); the
    rest is the bicycle's speed at the tick's end, which one sample does not give.
  - **A jolt vehicle's wheels at the relay's steering.** `world::set_vehicle_steer` puts a
    vehicle's steering actuator at an angle (clamped to its lock), as if it had slewed there, and
    a jolt model placed from a sample that carries the relay's steering puts its actuator there
    (`dynamic_vehicle_model::at`). Joining the relay's jolt Humvee mid-turn: 0.31 mrad of heading
    and 1.26 of attitude off at worst, 2.75 and 4.7 with its wheels straight.
  - **A vehicle turned or sped up in place is placed again.** The holon placed a predicted vehicle
    again only when the sample's place was more than `reconcile_tol` off; a heading a little off
    with its place still close went on uncorrected, off the relay's line, until its place was
    off. Now it is placed again also when its heading or velocity is off by more than
    `holon_config::reconcile_yaw_tol` (0.01 rad) or `reconcile_speed_tol` (0.05 m/s)
    (`holon::moves_as_predicted`). A sample at the predicted place turned 0.05 rad places it
    again at the sample's heading; 0.005 rad leaves it; so does 0.5 m/s faster against 0.02
    (`HolonVehicleTest`). The predictions that already agreed still have nothing to correct.

### 18.6 Driving a vehicle, and being one

- **Getting in is a verb.** A participant asks to drive an entity; the server checks the world's
  rule (which archetypes a person may drive, and whether the seat is free), then moves the
  participant's control to the vehicle. The person's body leaves the world while it drives.
- **Getting out** puts the person back at a clear point beside the vehicle, and the vehicle goes
  back to its driver before (a navigator, or nothing).
- **An avatar can be a vehicle** where the world allows it: its avatar archetypes may include
  vehicles, and a participant picks one when it joins (WD4, WD6).
- **As built (OW6c):** an avatar archetype's `vehicle:` names one of the world's vehicle
  archetypes (`world: avatars: archetypes: { person: {...}, rover: { vehicle: rover } }`). A
  participant picks an archetype beside its look, under the same choice subtree
  (`participants.<pid>.avatar.archetype`, beside `avatar.color` and `avatar.accessory`;
  ARIADNE_CONFERENCE_ROADMAP.md §5g, §5k phase 3), with the Avatar window's Body combo or
  `room-set-archetype`; until it picks, it has the first. The relay rules on it
  (`holon::set_archetype`, from `server_pump`), answers in the relay-owned `archetype_status`, and
  for a vehicle spawns it where the person stands and seats the participant in it for good: it
  drives it with its vehicle scheme, cannot get out or into another, and the vehicle goes when it
  leaves or picks a person again (it stands beside it then). The room's entities carry `avatar`,
  so a client offers no one else that vehicle and shows its owner no get-out prompt. A person's
  body is still the first person archetype's for everyone: bodies that differ by archetype are
  still to come. `traffic.ari` offers a rover body.
- **Mouse look is first person** (OW6c): walking under mouse look, arigl's camera sits at the
  walker's eyes (0.92 of its body's height) and its own avatar is hidden; W walks where you look.
  The Controls window's "Mouse look in first person" (the camera's `settings.first_person`, on by
  default) turns it off for the view over your shoulder. Driving keeps the chase camera.
- **Each thing driven has its own controls** (`cvc/ariadne/controls.h`). A control scheme per
  kind, each with its own bindings (keys and mouse buttons, and a gamepad's buttons, triggers and
  stick halves), so a car's keys are not a person's:

  | Scheme | Actions (default keys) | Gamepad |
  |---|---|---|
  | walk | forward W/Up, backward S/Down, strafe left A/Left, strafe right D/Right, run Left Shift (held), jump Space, mouse look on/off V, get in E (held 0.4 s) | walk on the left stick (as fast as it is pushed), look around on the right, run LB (held), jump A, mouse look on/off the right stick pressed, get in X (held) |
  | car | throttle W/Up, reverse S/Down, brake Space, steer left A/Left, steer right D/Right (each ramps to the lock over 0.25 s), get out E (held) | steer on the left stick, throttle RT, brake LT, reverse LB, look around on the right stick, get out X (held) |
  | boat | the car's, with no brake | the car's, with reverse on LT |

  Getting in switches a participant to its vehicle's scheme (the archetype's `controls:`, car or
  boat, by its plant when it names none), getting out back to walking. arigl keeps the bindings
  where the Controls window changes them: walking's at `<viewer>.avatar.keys.<action>`, the
  vehicles' at `<viewer>.controls.<scheme>.<action>`, a gamepad's at `<viewer>.pad.<scheme>.<action>`.
  The Controls window lists each action's gamepad input beside its keys, with a Change of its own:
  press the new button, pull the trigger or push the stick (`KeyBinding::pad_path`,
  `Runtime::post_pad_press`; Escape keeps the old one).
- **As built (OW6b):** a binding's `pad` names a gamepad's inputs (buttons A, B, X, Y by position,
  LB, RB, the D-pad, the sticks pressed; triggers LT, RT; stick halves `LeftY-`, `LeftX+`, ...);
  each has a deadzone (0.15 of a stick, 0.05 of a trigger), past which the rest of its travel is
  0 to 1, and an action is its keys' value or its gamepad's, the larger (a key's steering ramps, a
  stick's does not). cvcGL's `SdlGamepad` reads the first gamepad SDL finds (one plugged in later
  within a second). Played on the gamepad, arigl faces where the camera looks, as under mouse
  look; the right stick turns the camera (150 degrees a second at a full push, the chase camera
  waiting while it does), and the get-in prompt names the gamepad's button.
- **The drive axes are shares of the vehicle's envelope,** so one scheme drives any vehicle and
  the server holds each to its own: `steer` in [-1, 1] of its lock (`max_steer`), `throttle` in
  [-1, 1] of its `max_accel` (negative is reverse), `brake` in [0, 1] of its `max_decel`
  (`holon::drive_command`). The brake stops the vehicle and never backs it up. Reverse brakes a
  car still rolling forward (faster than 0.5 m/s), then backs it up; a boat has no brake, and its
  reverse is the propeller astern.
- **The walker jumps** (`avatar_intent::jump`, on the wire `intent.jump`) while it is held and
  something is under its feet, at its controller's `jump_speed` (4 m/s by default: about 0.8 m);
  the reserve pays the jump's kinetic energy.
- **As built (OW6a):** the ask is a room leaf, `participants.<pid>.drive = "<seq>:<entity>"` (0
  gets out; `request_drive`, the `room-drive` verb). The relay's `server_pump` answers each ask
  once, in `drive_status` (`"<seq> ok"` or `"<seq> refused: <why>"`), and says what the
  participant drives in `driving`; both are the relay's (`room_write_gate`). The rule
  (`holon::get_in`): the vehicle's archetype is `drivable: true`, and the person stands within its
  `reach:` (3 m by default) of its chassis box. The room's entities carry `drivable`, `reach` and
  `controls`, so a client prompts for the nearest drivable vehicle in reach (`drive_target`, the
  one ahead first): "E  Drive humvee", a ring filling as E is held. While the relay says a client
  drives, its own pose (the vehicle's) is played out from the relay's samples, not predicted
  (OW5 predicts it), its marker is hidden, and arigl's camera swings round behind the moving
  vehicle.

### 18.7 Phases

| Phase | What | Size |
|---|---|---|
| OW0 | This section. | S |
| OW1 | **Built** (2026-11-19). **The clock.** 1/120 s quanta everywhere, the navigator's tick 7 quanta; the trained policies checked at it (§18.1: they hold). | M |
| OW2 | **Built** (2026-11-19, server side). **The holon runs the document's world.** `SceneWorld` on the holon's clock; avatars as bodies in it; `room_statics` replaced by the scene's bodies; vehicles beside the avatars, colliding. A test: a car shoves an avatar, an avatar stops a car. | L |
| OW3 | **Started** (2026-11-19: the table and drivers, server side; 2026-12-06: people a navigator drives, on the relay and in its clients, §18.4). **Generic entities.** One table; controller, driver and owner per entity; controller-shaped intents; participants own entities; one pose stream. | L |
| OW4 | **Built** (2026-11-19). **Navigators avoid avatars.** Every entity a navigator doesn't drive is a foreign agent to it. | S |
| OW5 | **Started** (2026-11-21, OW5a: the room's vehicles as kinematic boxes in the client's world; OW5b: the vehicle it drives predicted, on the kinematic plant; OW5c: the statics from the world document; OW5d: the dynamic plant predicted; OW5e: the dynamic4w plant predicted; OW5f: the relay's world switch and generated worlds followed; OW5g: the prediction on the world's ground; OW5h: the relay's surfaces; OW5i: the jolt plant predicted; OW5j: boats predicted; OW5k: the relay's document from a world pack; OW5l: a sea's waves under a predicted boat; OW5m: a vehicle's attitude in its pose; OW5n: a vehicle's spin and steering in its pose; OW5o: the room's vehicles in the car a client drives; OW5p: the room's avatars in it, and the room in a dynamic plant's car; OW5q: a sea the relay's storms grow; OW5r: a sample corrects all of a vehicle's motion). **Clients build the same world,** others kinematic at their playout, their own entity predicted by its controller. | L |
| OW6 | **Started** (2026-11-20, OW6a: keyboard and mouse; OW6b: gamepads; OW6c: avatars that are vehicles). **Getting in and out of vehicles,** and avatars that are vehicles. OW6a: control schemes per kind (walk, car, boat), the drive axes as shares, brake and reverse apart, the jump, the ask and the rule, the client's prompt and chase camera. OW6b: gamepads (sticks, triggers, buttons per scheme), and their bindings in the Controls window. OW6c: an avatar archetype may be a vehicle, picked beside the look; a first-person walk under mouse look. | M |
| OW7 | **Started** (2026-11-22, first part: a drawn host's world in a local server-role holon on a thread of its own, `world_worker`, arigl `--world-thread`; OW7a: the gym in a local server-role holon, with people, from Python too, a person hit a person's; OW7b: the traffic world hosting people among its cars, measured; OW7c: cars brake for people; OW7d: scripted people step around cars, and the live check, arisrv hosting traffic.ari with arigl clients over gRPC and WebSocket; §18.2). **The demos in the holon:** grl-snam and grl-snam-dbg on a local server-role holon, then `arisrv` hosting the traffic world with clients walking among the cars. The local half, the demos on a local server-role holon, is planned in §18.11 (OW7e to OW7k). | M |
| OW8 | **Built** (2026-11-21, first part). **A world's rate:** the relay chooses it (a scene's `clock: hz`, `arisrv --sim-hz`) and publishes it, and the clients build their holons at it (§18.9). The policies hold at 60 Hz's 4/60 s tick. A change while the relay runs (`server.sim-hz`) built 2026-12-04. | S |
| OW9 | **Built** (2026-11-26 to 28, §18.10; OW9a: the room's water in the client's avatar world, replayed by tick; OW9b: a person's density, floating head-out; OW9c: walker@2, wading, swimming, diving, getting out; OW9d: drawn lying forward, the dive key, a live check; OW9e: a client draws the relay's generated world and its sea, on the relay's keyframe and clock). **Water: wading and swimming.** Today an avatar floats like a cork on the relay and walks on the bed in a client's prediction. OW9a: the same water in the client's avatar world; OW9b: a person's density, floating head-out; OW9c: walker@2, wading slower by depth, swimming at a swimmer's pace and cost, diving, climbing out; OW9d: the swimmer drawn, its controls, the live check. | M |

**Open:**

- **Built (2026-12-04, first part): a determinism gate per vehicle plant.** `plant_gate_test`
  (src/cvc/tests/plant_gate.cpp, a plain main like `physics_replay_test`) drives each kernel a
  client predicts with as the holon drives it: kinematic (`kinematic_vehicle_step`), dynamic and
  dynamic4w (`dynamic_vehicle_model`, flat ground), and jolt (in a world of its own, on a flat
  ground). 1080 steps of 1/120 s, the navigator every 7, a scripted driver's axes through
  `holon::drive_command` after each step, a correction through `at()` at step 540; the state hashed
  after every step, and the position and heading every 12. The trace
  (tests/data/plant_gate_trace.json) was recorded once, on x86_64 MSVC; ctest runs it natively on
  every platform and CI's physics-wasm job under node. Each kernel prints a `[plant-gate]` line with
  its first differing step and its drift. Each run also checks in-process that a copy from step
  540 steps on to the same hashes (a restore). The boat plant keeps its native golden hash
  (`DynBoatPlant.CrossPlatformGoldenHash`); it is not in this gate yet (it needs water).
  Measured (2026-12-05, wasm against the MSVC trace, every gate then `bounded`): every plant within
  the last bits, never bit for bit: kinematic 4.4e-16 m from step 385, dynamic 1.1e-16 m from step
  245, dynamic4w 8.9e-16 m from step 247, jolt its heading 1 ULP from step 19. **Then (2026-12-08):**
  the client models' libm calls go through `det::` (vehicle_kinematics.cpp, vehicle_dynamics.cpp:
  the heading and its sines, the attitude, the reach), and both are built without FMA contraction,
  so kinematic and jolt are `exact`; dynamic and dynamic4w stay `bounded` (1 um and 1 urad over the
  9 s): their remaining libm calls are nav's shared model's (nav/detail/dyn_bike.h, dyn_4w.h),
  whose `det::` would move the relay's trajectories at the last bit and wants the nav and GRL-SNAM
  parity owners' OK.
- **Measured (2026-12-04): the cost of 120 Hz with many vehicles, on the relay.** `relay_world_bench`
  (src/cvc/tests/relay_world_bench.cpp; `relay_world_bench_smoke` keeps it from rotting) runs
  arisrv's room step with no network, in its order: the server document's step, the server pump
  (the holon, which steps the document's world: physics and the navigators' tick), then the
  entities and the pose stream to every person as a viewer (20 ms round trip: a snapshot every
  room step), each snapshot encoded as the transports send it. A fleet of Humvees on one plant
  drives between rally points on a flat square; P people walk in it. The holon runs lockstep at the
  room's 60 Hz (two quanta a room step at 120 Hz). arisrv logs the same split once a minute
  (`[arisrv] room step: p50 p99 max | doc pump room | navigator`), and `WorldVehicles::
  navigator_time()` counts the navigators' ticks.

  Windows, Release, 20 hardware threads, 10 s measured after 2 s; the room step's mean and p99 in
  ms against its 16.67 (the `room` column is the entities and the pose stream):

  | plant, vehicles | people | 120 Hz mean / p99 | room | 60 Hz mean / p99 |
  |---|---|---|---|---|
  | kinematic 50 | 0 | 0.54 / 0.97 | 0.12 | 0.38 / 0.81 |
  | kinematic 200 | 0 | 1.54 / 3.90 | 0.45 | 1.12 / 2.82 |
  | kinematic 500 | 0 | 3.49 / 8.68 | 1.19 | 2.54 / 6.45 |
  | kinematic 1000 | 0 | 7.11 / 18.05 | 2.52 | 4.54 / 10.55 |
  | kinematic 50 | 64 | 10.46 / 15.97 | 4.87 | 8.41 / 13.20 |
  | kinematic 200 | 64 | 16.82 / 25.40 | 11.06 | 14.04 / 21.64 |
  | kinematic 500 | 64 | 35.49 / 50.31 | 28.24 | 37.84 / 70.57 |
  | dynamic 50 / 200 / 500 | 0 | 1.24 / 3.90 / 7.76 | 0.1-0.8 | 1.71 / 5.85 / 16.46 |
  | dynamic4w 50 | 0 | 3.97 / 6.08 | 0.32 | 7.78 / 42.45 |
  | jolt 50 / 120 / 240 | 0 | 12.40 / 26.65 / 45.81 | 0.4-3.3 | 5.77 / 8.10 / 28.85 |

  The kinematic rows ran at a core or more of the process's CPU; the box was shared with other
  builds during the dynamic, dynamic4w and Jolt rows (0.3-0.8 cores), so those are upper bounds,
  and the 60 Hz ones that read above 120 Hz's are that noise. What it shows:
  - **Vehicles alone keep up:** 1000 kinematic vehicles are 43% of the room step at 120 Hz, 27% at
    60 Hz; their navigators' tick, 7.5 ms at 1000, is the p99. Dynamic bicycles keep up to about
    500. Jolt vehicles are the dearest (the FLEETS_AND_NIGHT_ROADMAP FL0 numbers: about 6 ms a
    step at 240), so a world of them runs at 60 Hz (§18.9).
  - **The viewers are the wall, not the vehicles:** 64 people add about 5 ms to the pump (their
    avatars and intents) and, with 200 vehicles, 11 ms to the room step, nearly all of it the pose
    stream's per-viewer encoding (each viewer's snapshot built from every entity: viewers times
    entities, each step). 64 people and 200 kinematic vehicles fill the room step at 120 Hz.
    The levers, in order: each viewer's area of interest for entities (built since: the next item,
    which cuts the entities each viewer is sent), encoding each entity's quantized pose once a step rather than
    once a viewer (pose_stream.cpp's per-viewer copies), and 60 Hz for a world that does not need
    120.
- **Built (2026-12-04): an area of interest for entities.** Each viewer is sent only the entities
  near it (`room_pose_relay::config::entity_enter_m`, `step_entity_interest`): one comes in at once
  within the radius, measured in plan from where the viewer is (its vehicle while it drives one),
  and goes out once it has been past the radius plus a margin (`entity_exit_m`) for the area of
  interest's downgrade dwell. Going out, it is in the viewer's next snapshot's `gone`; the decoder
  reports it (`pose_sample::gone`), and the client's playout lets it go: not drawn, not held as a
  kinematic box, not driven toward. Coming back, it is named again where it is. The entity a
  viewer drives or is, and every one any participant drives or is, are always in. The entities
  section stays room-wide, so a client still knows every entity's identity. A sample that comes
  late by another path cannot leave a stale copy: the playout lets go of an entity with no sample
  for 3 s of server ticks (`entity_playout::kStaleS`). arisrv: `--entity-aoi-m M`, else the server
  document's `server: entity_aoi_m:`, else 250 m; 0 sends every entity to every viewer, and so does
  `--aoi off`. Tests: `RoomEntities.EntityInterestEntersAtOnceAndLeavesAfterItsDwell`,
  `RoomEntities.AViewerGetsOnlyTheEntitiesInItsInterest`, `RoomEntities.AGoneSampleLeavesAParticipantBe`,
  `PoseStream.TheDecoderReportsWhatTheStreamNoLongerCarries`,
  `RoomRelayLoopbackTest.AClientGetsOnlyTheVehiclesNearIt`, `ServerBlockTest.EntityAoiTakesMetres`.
  Not yet: a client-declared interest (a camera following a far vehicle), and a spatial index for
  many viewers times many entities (the relay checks each pair, at each viewer's snapshot rate).
  A watcher (section 18.4: a host that draws the room's vehicles without being in the room)
  stands nowhere, so it has no area of interest and no distance tiers: it is sent every entity
  at `entity_interval_ticks`, keyframed every `keyframe_ticks`, and costs the relay a viewer's
  encoding of the whole table. arisrv has no cap on watchers yet.

### 18.8 World contents: a generated world is a bundle

The owner's decisions, 2026-11-19: a generated world is made as if it had been saved and loaded as
a bundle, so a loaded city (Austin) and a generated world (the terrain lab) are one kind of world
with one path into physics, the navigator and the renderer. The city bundle's format is extended,
not replaced. Clients get a world's bytes, and may instead generate it from its seed and compare
hashes. The terrain lab can save its world, in the browser too, also for import into other
software. Nav materials, water and the wall colliders are in the bundle.

**What it replaces.** Today the two kinds of world are different scene nodes:

- a city is a data node: `data-load ... city_bundle` decodes `terrain.json` and `buildings.glb`
  into a dataset (`world` as `cvc::world::world_geometry`, `terrain`, `buildings`, `bounds`,
  `satellite`), the node is `source: { data: city }`, and `SceneWorld` reads its body through the
  dataset;
- a generated world is a `generated_world` node: `GeneratedWorldRuntime` makes the world and its
  own colliders, a `water` node follows it through `world:`, and cvcGL draws it with its own
  realize (`world_nodes.cpp`), not the data node's.

Both reach Jolt as a `world_geometry` through `cvc::physics::add_world_geometry`, and
`cvc::nav::world_grid` takes either. What is doubled is the node kind, the collider feeder, the
renderer and the contents: a generated world also has roads, props, a painted ground, water and
nav surfaces, which a city bundle cannot carry.

**The bundle, version 2.** A version 1 bundle (`terrain.json`, `buildings.glb`, optional
`buildings_flat.glb` and `satellite.png`) still loads as it does. Version 2 adds a manifest and
files beside them:

| File | What |
|---|---|
| `world.json` | The manifest: `format: cvc.city_bundle`, `version: 2`; the surface table by name (ids in the files are indices into it); every item (name, file, roles, surface, placement); `edge_walls`; an optional `region` the world is cut to; the water (`level`); the generator that made it (name, version, params, seed); and the content hash. |
| `terrain.json` | As version 1. A large world's grid may be `grid_file: terrain.f32` instead of `grid` (little-endian float32, rows x cols, north first, as `grid`). |
| `terrain_surfaces.u16` | One surface per terrain cell (little-endian uint16, north first): the nav and contact materials. |
| `buildings.glb` | As version 1: world metres, z up, at terrain height. |
| `<item>.glb` | Every other mesh item (roads, props, foliage, needles, the props' coarser rungs `props_r1` and `props_r2`), one primitive per surface, the material named by the surface, per-vertex colour where the item has it. |
| `props.json` | The props' render cells: the cell size and, per cell, its bounds and its run of triangles (lines, for the needles) in each prop mesh, so a renderer draws a cell as a ladder of rungs. A cell's points are the ones its faces use. |
| `streets.json` | The street network the roads were extruded from (nodes, and segments with their widths and classes), and the city's counts (buildings, districts, road length). |
| `ground.png` | The painted ground texture (the material colours, north at the top), where a city has `satellite.png`. It is 2048 a side on a world 256 m across or more, and fewer on a smaller one: the fewest, a power of two, at most 0.25 m a texel (`world_ground_size_for`; 1024 on a 200 m world). |

- **Nav materials** are the terrain's cell surfaces and each item's face surfaces, read through
  the one surface table, so the renderer, the physics and the navigator read the same materials
  (`world_grid` keeps them instead of dropping them).
- **The water** is the level in the manifest. The loader builds the bodies of water and the
  water's field from the stored terrain at that level, as `generated_world` does now; the
  navigator's `set_water` and a scene `water` node read the same level, so there is one water
  knob, and deep water is a body to a car, not ground at mu 0.10.
- **The walls** are the manifest's `edge_walls` at the world's edge, which is the `region` when
  there is one: the grid, the colliders and the edge walls follow the same cut, made once.
- **Derived things are not stored:** the terrain's LOD chunks, the water's shore grid and the
  ground under the water are rebuilt from the stored terrain on load.
- **The hash** is SHA-256 over every file but `world.json`, in name order (each name and its
  bytes' SHA-256), so two worlds with the same contents hash the same whatever wrote them.
- **The meshes are written through assimp's glTF 2 exporter** (glb, to memory, so the browser
  writes a bundle as natively does), filling the model handler's `write`, which throws today: one
  primitive per surface, per-vertex colour, triangles and lines. Reading `buildings.glb` already
  goes through assimp, and the published wasm builds have it. The files open in other software
  (Blender, for one).

**As if loaded.** glb positions are 32-bit floats and a mesh's vertices come back in the order
its faces first use them, so the world physics runs is the bundle read back, not the generator's
doubles: written, read and written again, a world gives the same bytes and the same hash.

**One path in.** A generated world is a dataset of the same shape as a decoded bundle:
`data-generate` beside `data-load` fills `world`, `terrain`, `buildings`, `bounds`, the ground
texture and the rest, and the node is `source: { data: world }`. Regenerate bumps the dataset's
revision, which `SceneWorld` already follows for a data node. `generated_world` the node kind
becomes shorthand for a `data-generate` and its data node, so documents that use it keep working.
`SceneWorld`'s public surface (`world`, `follow`, `restart`, `generated_world(id)`, `grid`,
`vehicles`) does not change; `generated_world(id)` reads the dataset.

**One renderer.** cvcGL's generated-world renderer (terrain LOD, the props' cells and rungs, roads,
the painted ground, cloud shade) draws any world dataset, a city's included. A `source: { data }`
node whose dataset is a world makes the drawn world from it with `world_from_bundle` off the frame
thread and puts it in a piece at a time, under the node (world_nodes.h's DataWorldView); a reload
replaces the shown world once the new one is in. The ground is the bundle's `ground.png`, else a
city's `satellite.png` at its own width and height. The data node's plain draw (each item a mesh,
the aerial image draped) is left for a terrain that takes a live texture
(`material: { texture: { stream } }`) and for datasets that are not worlds.

**Getting it to a client.** The server sends the bundle's bytes, content-addressed and cached
(§12, AD1), and a client builds the same world from them, with no generator determinism to pin
across platforms. A client that has the generator named in the manifest may instead generate the
world from its params and seed, write it as a bundle in memory, and compare the hash with the
server's; on a mismatch it takes the bytes.

**Saving.** The terrain lab saves its world as a bundle: natively a directory or a zip, in the
browser a zip handed to the browser as a download. A save for other software adds the terrain as
a mesh (`terrain.glb`) and a 16-bit height map PNG.

Done (GB4): `world_controls`' Save sends `world.request: save`, and the node (cvcGL's and the
headless one alike, `save_generated_world`) saves the world shown, its dataset, with
`data_save_files` (`(data-save-files NAME TARGET [EXPORTS])` in a program): each of the dataset's
files at its path, as a directory, or a zip (`archive::pack_zip`, deflated by stb_image_write's
compressor) when the name ends in `.zip` and always in a browser. "With terrain mesh and height
map" adds `export/` (`world::city_bundle_exports`): `terrain.glb` (a mesh per surface, resampled to
at most 1025 samples a side), `heightmap.png` (16-bit grey, full size, north at the top: `encode_png`
now writes grey u16 at 16 bits) and `heightmap.json` (size, bounds, spacing, height range, water
level). The content hash leaves `export/` out, so a saved world, with or without its exports,
loads back (`uri:` it, `as: city_bundle`) with the hash it was saved with. The save runs on the
frame thread, at once.

Done (GB5, part 1: the lab in One World): a lab joined to a relay whose document runs the same
generated_world node edits the relay's world, which is the room's. The owner, 2026-11-24: "the
client elevates to admin permissions if they have the rcon password, so they can edit the server
world". `GeneratedWorldRelay` (both hosts,
cvcGL's node and the headless one) makes the world the relay's `world_on` names (a "follow" request,
never sent back), and sends the panel's Regenerate, Randomize and `world.auto` edits to the relay
as `server.regenerate` instead of making them. arisrv answers it only for a connection `server.rcon`
made an admin (ARISRV_IDENTITY 2.5); the world is made at the relay's next sync, and
`publish_world_on` takes its params to every client, whose labs and replicas then make it.
`world_controls` has an admin password field, "Log in as admin" (`world.request: rcon`) and the
server status. Still open in GB5: the dataset's hash and revision in `world_on`, so a client
checks the world it made against the relay's, and fetches the bytes by content address when they
differ or it has no generator; a regenerated world going in at a tick (`SceneColliders.from_tick`).

Done (GB5, part 2: the check, through WORLD_IDENTITY.md's WI3): `world_on` carries each generated
world's spec, id and the relay's digest, layer by layer (`g<i>.spec`, `.id`, `.digest`, `.layers`;
the params' leaves stay for older clients). A client's replica (`world_replica`) and a joined lab
(`GeneratedWorldRelay`) make the spec's world exactly, compare its digest with the relay's and say
so in `world.verify`: `same`, `differs: <layers>`, `pending`, or `unchecked` for a relay that sends
no digest. A client that cannot make the spec exactly (an input not here, or not its bytes) makes
the world of its params with its own inputs and keeps running, and `world.verify` names the layers
and the input (the owner's default for WORLD_IDENTITY.md Q5). `server.regenerate` answers with the
new world's id. Still open: the bytes by content address, and a world going in at a tick.

| Phase | What | Size |
|---|---|---|
| GB1 | **The bundle, version 2:** the manifest, glb export through assimp, `write_city_bundle` from a `world_geometry` and a generated world's extras, `load_city_bundle` reading version 2 (items, cell surfaces, water level, region, edge walls, hash). Tests: a world written and read back has the same terrain, cell surfaces, items and face surfaces, and writes the same bytes again; two loads simulate to the same state hash. | M |
| GB2 | **One path in:** `data-generate`; a generated world as a dataset; `SceneWorld` reads only data nodes; `generated_world` as shorthand; the region and the water level on the data node. | L |
| GB3 | **One renderer** for any world dataset. Part 1: everything the renderer draws is in the bundle (the props' rungs and cells, `streets.json`, `ground.png`), and `world_from_bundle` makes the drawn world from any bundle, version 1 included, rebuilding the terrain chunks and the water. Part 2: a data node whose dataset is a world (Austin, a saved or made world) draws with the generated-world renderer: the terrain's LOD chunks on the bundle's ground (a non-square aerial image included), the props' cells, the buildings, roads and water, made in a sliced job and put in a piece at a time. | L |
| GB4 | **Save in the terrain lab:** a directory or zip natively, a zip download in the browser, the terrain mesh and height map for other software. Done: `world.request: save`, `data_save_files`, `archive::pack_zip`, `city_bundle_exports` (`export/`, outside the hash), 16-bit grey `encode_png`. | M |
| GB5 | **Clients:** a world's bytes by content address, cached; a seed and a hash compare as the shortcut. After OW2 and with WD5, AD1. Part 1 done: a joined lab follows the relay's world, and an rcon admin's Regenerate makes it (`server.regenerate`, `GeneratedWorldRelay`). Part 2 done, as [`WORLD_IDENTITY.md`](WORLD_IDENTITY.md)'s WI3: the spec, its id and the relay's digest in `world_on`, compared by every client (`world.verify`); a difference is reported, not fatal. Still open: the bytes by content address, and a world going in at a tick. | M |

### 18.9 A world's rate: the server chooses, the clients follow

The owner, 2026-11-21: "some worlds might not need 120hz and can do 60hz or lower if bandwidth and
compute are an issue." So a world's rate is a knob: the relay picks it, and its clients follow.

- **The knob.** A scene's `clock: { hz: <n> }`, a whole number of ticks a second from 10 to 240
  (`cvc::sim_rate_valid`; 0 or absent is 120). `arisrv --sim-hz <n>` overrides the document's.
  Everything that ticks takes it from there:
  - **the quantum,** 1/hz: the app's world clock (`SceneWorld::use_vehicle_clock` puts it there
    before the physics world is made), a physics step, the holon's clock;
  - **the navigator's tick,** the whole quanta nearest the 0.06 s the policies were trained at
    (`cvc::sim_tick_quanta`): 7 at 120 Hz (`kSimTick`, as before), 6 at 100, 4 at 60 (0.0667 s), 2
    at 30, one at 20 and below. A tick asked for (`WorldVehicles::set_tick`) still wins;
  - **the holon's windows,** which are counted in ticks and were sized for 120 Hz: the skew, the
    lead slack, the peers' playout spans, the intent lead, the catch-up. `holon_config_at` keeps
    each one's time at the new rate (at 60 Hz each is half the ticks), at least one tick.
- **The relay.** `arisrv` takes `--sim-hz`, else the document's (or the stock world's) `clock: hz`,
  else 120. It builds its holon at that rate and the server document's world on it (a load hook
  sets the scene's `hz`, so `attach_world` finds the world on the holon's quantum), logs
  `[arisrv] clock: 60 Hz (...)`, and publishes the rate.
- **The wire.** `conf.rooms.<room>.clock.hz`, a revisioned section (§3) the relay writes once at
  start-up with its epoch (`room_rules.h`: `write_room_clock`, `read_room_clock`). A value that is
  no rate reads as none, and a room with none (a relay from before this) runs at 120 Hz. A client
  never writes it (`room_write_gate`).
- **The clients.** A host builds its holon from `room_holon_config(app, room)`, at the room's rate.
  A holon cannot change its quantum in place (every tick it counts would mean another time), so a
  host whose holon is off the room's clock (`on_room_clock`: it was built before the section came,
  or the relay restarted at another rate) builds it again; the roster puts everyone back at the
  next pump and the stream's next entries bring their poses. `arigl` does this each frame
  (`follow_room_clock`), keeping its lead in seconds.
- **What it saves.** The relay's CPU, mostly: physics, the navigators and the holon's integration
  run per tick. Bandwidth much less, since poses already go out at 60, 30 or 20 Hz by each
  viewer's round trip (room_pose_relay) and the room steps at 60 Hz whatever the rate; a near
  entity's pose is capped at 30 Hz at any rate. Video has its own knobs (`--video-max`,
  `--viewer-kbps-max`, `--aoi`, `--aoi-video-max`).
- **The policies hold at 4/60 s** (2026-11-21), which is the tick at 60 Hz and at 30 Hz. That tick
  is 11% longer than the 0.06 s they were trained at; 7/120 s was 3% shorter. The run is the
  same as OW1's (§18.1): Jolt RoboRacers through the city for 24 s, 20 seeds of 48 agents
  (`NavPlantConvergence.PoliciesHoldTheirReachAtTheSimulationTick`, `CVC_NAV_TICK_AB=1`, which now
  has the 4/60 s arm). Reach at 0.06 s, then at 4/60 s:
  - the shipped weights: 0.519, then 0.512;
  - the untrained default: 0.522, then 0.517.

  Both are within the seeds' noise. No retraining.
- **Built (2026-12-04): a rate change while a relay runs.** An admin's `server.sim-hz HZ` (rcon;
  answers `{hz, from, restarted}`, `restarted` false at the rate it runs at; a rate that is not a
  world's is `invalid`) is applied at the relay's next pass. A holon's rate is fixed when it is
  built, so the relay builds it again (arisrv holds it behind a pointer):
  - every avatar carried on where it stands, at rest, with its archetype and its reserve
    (`carry_participants`, `restore_participants`, `holon::set_reserve`); a driver comes back on
    foot; the room's shared reserve (section 18.13) at its level (`holon::set_shared_reserve`);
  - the document's world restarted at the new rate (`AppRuntime::restart_world_at`,
    `SceneWorld::restart(warnings, quantum)`): each physics step the same whole number of quanta,
    the navigators' tick the whole steps nearest 0.06 s, the bodies and vehicles where the
    document puts them, `sim.restarts` counting it;
  - the new holon's clock carrying on from the old one's tick, so the pose stream, the tree's
    poses and the clients' stamped intents stay in order (world time jumps, as `sim.restarts`
    says);
  - every viewer's pose stream restarted with a keyframe at the new cadences
    (`room_pose_relay::restart`);
  - the room's clock section rewritten, from which every client builds its holon again at the
    new rate (`on_room_clock`, as for a relay restarted at another rate).

  The relay logs `[arisrv] clock: 60 Hz (was 120; server.sim-hz): the world restarted, N avatar(s)
  carried on, from tick T (ms)`. Tests: `AriadneOneWorld.AWorldRestartsAtANewRate`,
  `HolonSyncTest.AServerHolonsParticipantsCarryIntoOneAtAnotherRate`,
  `PoseStream.TheRelayRestartsEveryViewersStream`, ctest `arisrv_sim_hz`. Not yet: a document's own
  verb for it, and a rate that outlives the relay (a restart takes `--sim-hz` or the document's
  again); the area of interest's push interval still counts 120 Hz ticks.
- **Built (2026-12-04): the scene swarm at its scene's rate.** `scene_swarm` keeps a clock on a
  world's rate (a scene's `clock: hz`) instead of putting it on 1/120 s, builds its plant host on
  that quantum (again when the scene's rate moves), and steps its navigator every
  `sim_tick(quantum)` (4/60 s at 60 Hz). A clock on no world's rate still goes on 1/120 s. cvcGL
  puts the scene's clock on its rate before its nodes are made, so a swarm in a scene without
  physics gets it too. Tests: `AriadneSceneSwarm.StepsAtItsScenesRate`,
  `AriadneSceneSwarm.AnOddClockGoesOnTheSuitesQuantum`.

### 18.10 Water: wading and swimming (OW9, designed 2026-11-26)

Joe asked what happens when a user moves their avatar into a body of water: do they swim, or just
sink? Today they do neither. On the relay the avatar floats upright like a cork and keeps walking
across the water at its walk pace. On the player's own screen it is predicted to walk along the
bottom.

**Measured (2026-11-26).** A throwaway probe in `holon_test` walked an avatar at 1.4 m/s from dry
ground into a pool 3 m deep. The water was made as `scene_world` makes a sea: 1000 kg/m^3, C_d 1,
damping 1e4, inertial.

| | feet in the pool | pace | energy |
|---|---|---|---|
| with the water field (the relay's world) | -0.28 m, steady (surface 0, bed -3) | 1.38 m/s | a little more spent (the drag) |
| without water (a client's prediction) | -3.00 m: it walks on the bed | 1.40 m/s | unchanged |

**Why.**

- **The body floats too high.** An avatar is a dynamic 70 kg box, 0.5 x 0.5 x 1.7 m: 0.425 m^3,
  so about 165 kg/m^3. A person is about 985 kg/m^3. The fields push every dynamic body they
  reach (`field_set::body_added`), so the box floats with 0.28 m of it under water, its volume's
  worth of water weighing what it does.
- **The walk never notices the water.** `avatar_world::drive_walker` sets the horizontal velocity
  only, toward the intent, with up to `force_max` (840 N) a step. That overpowers the water's drag,
  and the body is turned back upright every step. There is no swimming, no slower pace in water,
  and no cost beyond the drag.
- **The client and the relay disagree.** Under One World (§18.2) the avatars are in the server
  document's physics world, and its sea is a fluid field there. A client's holon gets the room's
  water (`holon::set_statics`, `holon::set_water`), but only its vehicle models use it (OW5j,
  OW5q). Its avatar world has no fluid field, so the player's own avatar is predicted on the bed
  and reconciled toward the relay's floating pose, a snap of up to the water's depth. Others see
  the relay's pose. This is read from the code, not seen live.

#### 18.10.1 Goals

- **The same water everywhere.** A client predicts its avatar in the same water the relay runs:
  the same fields, the same free surface, on the relay's clock (OW5q). No snap at the shore.
- **People float like people.** Head just out of the water, still, at rest.
- **Wading, then swimming.** In shallow water a person wades, slower the deeper it gets. Out of
  their depth they swim at a swimmer's pace (about 1 m/s, a sprint near 2), can dive and come up,
  and pay a swimmer's energy.
- **The water acts on swimmers as on anything else.** Currents and waves carry them, a boat's
  wake rocks them, a boat can hit them. This needs nothing new once they are in the field.
- **Nobody drowns.** An exhausted swimmer slows to what resting power sustains, as an exhausted
  walker does (`when_empty: rest`). It stays at the surface. Breath and drowning are a later
  rule, off by default, if ever.
- **Rules, not code, set the numbers.** A world's `world:` block names the body's density and the
  swimming controller's knobs. A world without water is byte-unchanged.

#### 18.10.2 Design

**The body: its own density.** An archetype's `avatar_body` gains `density` (kg/m^3, default 985).
The avatar stays a box for contact and prediction. It displaces `mass / density` of water, not the
box's volume. `field_set` already keeps a per-body displacement share for a wading vehicle's
chassis (`field_body::buoyancy`, `mark_vehicle`). An avatar gets the same:
`mark_avatar(id, share)` with `share = (mass / density) / box volume`, 0.167 for the default
person. The default person then floats with 98.5% of the box under water: its top 2.5 cm above
the surface, a head just out. The cells stay spread through the box, so a floating box still
rights itself; the walker holds it upright anyway.

**The controller: walker@2.** Controllers are kernels by name and version (`walker@1`), and a
client predicts with the kernel the relay names, so the water goes in a new version. `walker@1`
stays as it is: an old world, or a client built before walker@2, runs it unchanged. walker@2 is
walker@1 on land. Each step it reads the water at the body (`world::water_at`, at its feet and at
its chest) and is in one of three states:

| state | when | what it does |
|---|---|---|
| walking | dry, or the water below `wade_depth` (default 0.3 m) | walker@1 |
| wading | feet on the bed, the water from `wade_depth` up to `swim_depth` (default 1.2 m, chest-high) | walker@1, the pace cut by the depth: `walk_speed x (1 - wade_slow x (depth - wade_depth) / (swim_depth - wade_depth))`, `wade_slow` 0.6. No jumping above `swim_depth / 2` |
| swimming | the water over `swim_depth`, or the feet off the bed with the chest wet | below |

While swimming:

- **Horizontal:** toward the intent's move, capped at `swim_speed` (default 1.0 m/s; the run modifier up to `swim_sprint`, 1.8), with at most `swim_force` (default 300 N). The water's drag acts too, so a swimmer coasts to a stop.
- **Vertical:** buoyancy holds a still swimmer with its head out. The intent's `move.z` (never used by a walker) dives below 0 and comes up above 0, at up to `dive_speed` (default 0.8 m/s), with `swim_force`. `jump` is a stroke up: it surfaces, and at a bank or a boat's side it climbs out (below).
- **Upright and facing:** as walker@1, the body upright and turned to the intent's yaw. The drawn swimmer lies forward (18.10.3). The body does not, so the box's contact and prediction stay simple.
- **Getting out:** where the bed rises the swimmer finds its feet and wades out. At a steep edge (a quay, a pool's wall, a boat's side) within `climb_height` (default 0.6 m) of the surface, a stroke up toward it lifts the body onto it, as the jump lifts a walker. Higher edges need a ladder or a ramp in the world.

**Energy.** Carrying the body costs `swim_cost x m g |v|` while swimming, `swim_cost` default 0.8:
four times walking's 0.2, about a human swimmer's cost of transport. Wading costs walking's, plus
the extra force the drag takes, which the controller already pays for. Floating still is free.
The ledger books swimming apart (`avatar_ledger::swam`, metres and joules) so the Avatar window
can show it.

**Rules.** In a world's `world:` block, as the other knobs (WD2):

```yaml
world:
  avatars:
    archetypes:
      - id: person
        body: { mass: 70, width: 0.5, height: 1.7, density: 985 }
        controllers: [walker@2]
    controllers:
      - id: walker@2
        params: { walk_speed: 2.0, wade_depth: 0.3, swim_depth: 1.2, wade_slow: 0.6,
                  swim_speed: 1.0, swim_sprint: 1.8, swim_force: 300, dive_speed: 0.8,
                  climb_height: 0.6, swim_cost: 0.8 }
```

The stock worlds (`cvc://worlds/default.ari`, `large.ari`, `traffic.ari`) have no water; they
move to walker@2 anyway, which changes nothing for them. terrain_lab's sea (#1482) is the
first world with water to swim in.

**The same water on the client.** The client's avatar world gets the room's water as fields, not
statics: the fluid fields its vehicle models already get (`holon::_water`, `_water_after` by
tick), added to the avatar world with their free surfaces on the relay's clock (`shown_clock`,
OW5q). A sea that follows a storm (`WaterRuntime::follow_sea`) changes the avatar world's water at
the same tick as the relay's. A replay after a correction runs in the water as it was at each
tick, as the boat model's does. The fields' pushes are libcvc's own C++ (`field_step`), not Jolt,
so their cross-platform determinism is not pinned. This is the same caveat as the dynamic plants
(§18.7, Open). A gate measures the drift: a client swimming for a minute beside the relay.

**Others' avatars.** A client shows other swimmers where the relay's samples put them, as it shows
walkers. Their bodies are kinematic in its world (OW5a) and do not need the water.

**Navigators and people.** A swimmer is a person to the navigators (OW4, OW7c): a boat on nav
brakes for one in its lane. The scripted walkers (`people_walk.h`) do not route round water;
scripted people stay on land unless a script sends them in.

#### 18.10.3 Drawing (arigl)

- **The body where the relay puts it:** mostly under the surface, head out. The water's own
  surface hides what is under it. Nothing new is needed for a first cut.
- **A swimmer's pose:** the look (`room_view`, the avatar's colour and accessory) drawn lying
  forward along its facing while swimming, upright while wading or treading water. The relay
  publishes the controller state (walking, wading, swimming) beside the pose, one small enum.
- **Later:** a stroke animation, a splash going in, a swimmer's wake on the field wake (C6,
  #1532).

**Controls.** The walk keys and stick swim. Space is a stroke up (surfacing, climbing out). A dive
key (C or Ctrl; the left stick pressed on a gamepad) sets `move.z` down while held. A swim scheme
beside walk, car and boat (OW6a); its hints are in the Controls window.

#### 18.10.4 Phases

| Sub-phase | What | Size |
|---|---|---|
| OW9a | **Built** (2026-11-26). **The same water on the client.** The room's water as fields in the client's avatar world, on the relay's clock, replayed by tick. Before any new behaviour: the snap at the shore goes, and the avatar floats in prediction as on the relay. A holon_sync test walks a client into a lake: predicted against the relay's poses, corrections counted. | M |
| OW9b | **Built** (2026-11-26). **People float like people.** `avatar_body::density`, `field_set::mark_avatar`, the rules key. The default person floats head-out (its top 2.5 cm above a still surface, the probe's -0.28 m becomes about -1.68 m). | S |
| OW9c | **Built** (2026-11-27). **walker@2: wading and swimming.** The three states, the knobs, `move.z` diving and surfacing, the stroke up and climbing out, swimming's energy and ledger line, the controller state published. The stock worlds move to walker@2. Tests: the pace by depth, a swimmer's pace and cost, diving and surfacing, a current carrying a swimmer, getting out at a beach and at a quay, a client predicting it. | M |
| OW9d | **Built** (2026-11-27). **Drawn and driven.** The swimmer's pose in arigl, the swim control scheme and its hints, the live check: arisrv hosting a world with terrain_lab's sea and clients swimming over gRPC and WebSocket. | S |
| OW9e | **Built** (2026-11-28). **The world and the sea drawn.** A client draws the relay's generated world and its sea, not only simulates them: `room_view` draws them from the client's world replica, the island from the replica's own dataset of it and the sea over the terrain its physics has, on the relay's keyframe and clock. | S |

- **As built (OW9a, the same water on the client; 2026-11-26).** `avatar_world::set_water` puts
  fluid fields in a world of its own (a shared world's water is its owner's). A holon with a world
  of its own puts the room's water there before each step (`avatar_water_for`), as a boat's model
  takes it: the newest water in by the step ending on the tick, `set_statics`' water from the
  start and `set_water`'s from the step ending past its tick, so a replay from before a change runs
  in the water before it. The client's and the server's own worlds both take it (a relay's One
  World avatars are in its scene's world, whose water is its own). In `holon_test`
  (`AClientPredictsItsAvatarInTheRoomsWater`), a client walks into a lake 3 m deep beside the
  server, a link's 6 frames each way:
  - **The water in both:** the client floats where the server does (0.28 m under, the box's
    draft), with no correction in 15 s.
  - **The water in the server's only (before OW9a):** the client sinks toward the bed between
    corrections, 20 m of corrections in the run, never where the server is.
  - **The water rising half a metre, the client hearing it late:** one correction of 0.075 m (the
    steps it predicted in the old water), then the client floats where the server does, 0.5 m
    higher.

  Not yet (then): the relay's wake (C6) in the client's water, built since (below); a sea's waves
  are read at the same tick on both but their drift across platforms is not measured; not run
  live.
- **Built (2026-12-06): the relay's wake in its clients' water (C6).** A wake is the bodies that
  made it (OCEAN-AND-WEATHER-ROADMAP.md R2), so a client regenerates the relay's waves from the
  same bodies' poses rather than receiving them. The relay publishes a small record of each wake
  (conference/room_wakes.h, `conf.rooms.<room>.wakes.w<i>`: its parameters and shore digest, its
  window, the wave tick it moved at, its phase on the room's clock, and its wave-makers by relay
  body id with the pid each rides the pose stream as), written only when it changes (3 writes in
  8 s of a launch passing a moored one). A client's `world_replica` keeps a mirror of each
  (`cvc::physics::wake_replica`: the relay's `fluid_wake` with the window pinned and the phase
  given) and steps it to the tick the room's peers are shown at, hearing each source where the
  client shows it: a boat of the room's entities by its preset's hull at its streamed origin, a
  peer's avatar by its box. The client's water then has no wake of its own (which would come from
  bodies it only holds where it shows them) and reads the mirror through `field::followed_wake`,
  an input that is no world state (never saved or hashed, so a restore never refuses over it),
  less its own body's waves, frames past the mirror's last stepped on with no sources: its
  avatar world and a boat's model alike. Given the relay's own poses, the mirror is the relay's
  wake to the bit over 240 wave steps; from a client's playout it is 3.3 mm off waves up to
  8.8 cm, 3 ticks behind (`AriadneOneWorld`, `PhysicsWakeReplica`; quantized as the stream sends
  poses, 0.78 mm at worst). The world's people (§18.4) are wave-makers by their pids too.
  Not yet: a body only the relay knows (a scene's boat node, a crate) is missing from a client's
  mirror; the last 0.1-0.25 s of other bodies' waves, which the playout has not shown yet; a
  late joiner's mirror starts empty (the relay's older waves are missing until they leave through
  the sponge); not run live.
- **As built (OW9b, people float like people; 2026-11-26).** `avatar_body::density` (985 kg/m^3,
  the rules' `body: { density: }`, published with the archetypes) sets the share of an avatar's box
  that displaces water: `avatar_displacement`, mass over density over the box's volume, 0.167 for
  the default person, kept when `set_mass` changes the mass. The share went in as a body's own
  setting rather than a `mark_avatar`: `physics::body_desc::displacement` and
  `world::set_displacement`, for any dynamic body without a hull (a vehicle's chassis keeps its
  wading's). It scales the cells' buoyancy and the water's damping on them, since the water a body
  moves aside is what damps it; with the whole box's damping a person took over 10 s to settle and
  a body heavier than water sank at 1.5 cm/s. A flooded chassis keeps the whole damping, so no
  vehicle changes. In `holon_test` (`APersonFloatsHeadOut`), in a still lake for 30 s:
  - **A person (985 kg/m^3):** its top 0.026 m above the surface, 98.5% under.
  - **At 140 kg:** the same, 0.026 m: the depth is the density's.
  - **At 1100 kg/m^3:** on the bed, 3 m down.
  - **At the box's own density (165 kg/m^3, before OW9b):** a cork, 0.28 m in.

  OW9a's lake test now floats both sides at -1.67 m, still with no correction. When the water
  rises half a metre over a floating person, only 1.5% of its weight is left to lift it, so it
  comes back up in about 35 s. That is OW9c's to answer with a stroke up. A relay from before OW9b
  publishes no density, so a client from after it predicts a person where that relay floats a cork.
- **As built (OW9c, walker@2; 2026-11-27).** `avatar_world::set_swim` (`avatar_swim`, the knobs
  above, from walker@2's params) turns it on; a holon does so when the avatar's controller is
  walker@2, and the default person and the stock worlds now name walker@2 with every knob stated.
  walker@1 stays defined in the default rules, first as it was, so a document whose archetype names
  it still runs (arisrv's own `world_rules.ari` does).
  Each drive reads the water at the feet (`world::water_at`, less its own wake) and whether they
  stand on something, and picks the motion from that state alone, with no memory of the last, so a
  replay picks the same: swimming over `swim_depth`, or with the feet off the bed in water over
  half of it; wading on the bed from `wade_depth`; walking below. Against the design:
  - **Wading** cuts the intent's move by the depth's factor rather than capping at `walk_speed`
    times it, so a run wades slower too.
  - **Swimming's pace** is the intent's share of `walk_speed` times `swim_speed`, at most
    `swim_sprint`, through the water: the water's velocity is the frame, so a current carries a
    swimmer and one swimming against it makes its pace less the current. With no move there is no
    push and no cost: the drag brings it to the water's speed.
  - **`move.z`** is a share (-1 to 1) of `dive_speed`, and the veto keeps it, clamped, for a
    walker@2 avatar with physics even without `allow_vertical` (a walker ignores it on land; an
    avatar without physics never moves vertically).
  - **Climbing out** places the body on the edge in one step (half a body past the edge when the top
    goes on), paying m g for the height. Drawing it as a climb is OW9d's.
  - **The water's drag on a body's cells is cut by its displacement share too** (OW9b cut the
    buoyancy and damping), as the body is that share of its box. Without it a swimmer's upright box
    took 420 N of drag at 1 m/s, past `swim_force`; with it, about 70 N, a swimmer's. A wind's drag
    is never cut, and a vehicle's chassis keeps its whole drag.
  - **The ledger** books swimming in `avatar_ledger::swam` (J) and `swam_distance` (m), shares of
    `work`, `carried` and `distance` rather than lines of their own.
  - **The motion** is published at `conf.rooms.<room>.participants.<pid>.motion` when it changes,
    and never for an avatar that has only walked, so a dry room's tree is as it was.

  In `holon_test`, a pool of still water 1000 kg/m^3 under walker@2's defaults:
  - **Wading** (`AWaderIsSlowerTheDeeperTheWater`): 2.00 m/s in 0.2 m of water (walking), 1.39 m/s
    in 0.75 m, 0.93 m/s in 1.1 m; a jump in the shallows, none chest-deep.
  - **Swimming** (`ASwimmerSwimsAtASwimmersPaceAndCost`): 0.99 m/s for a walk; 1.61 m/s for a run,
    held under `swim_sprint` by `power_max` (carrying it costs 990 W at 1.8 m/s); coasting to
    0.09 m/s in 10 s; 9.9 m swum for 6144 J, of which carrying it was 5427 J; floating still free;
    the books balance; head-out throughout.
  - **Diving** (`ASwimmerDivesAndComesUp`): 5 s of `move.z` -1 takes the top 1.86 m under (the
    water's damping holds the dive to about half `dive_speed`); a stroke up surfaces in 4.7 s for
    585 J; let go, the top 0.026 m out.
  - **A 0.5 m/s current** (`ACurrentCarriesASwimmer`): floating, carried at 0.47 m/s after 30 s;
    swimming against it, 0.49 m/s over the bed.
  - **Getting out** (`ASwimmerGetsOutAtABeachAndAQuay`): up a 1 in 10 beach it swims, wades from
    x 17.7 (1.2 m of water) and walks from x 26.7, and walks out; at a quay 0.4 m up a stroke up
    toward it puts it on top for 1391 J; a quay 1 m up it cannot climb.
  - **The client predicts it** (`AClientPredictsItsAvatarInTheRoomsWater`): swimming, a dive and a
    stroke up, a link's 6 frames each way, with no correction.
  - **walker@1 ignores the water** (`Walker1IgnoresTheWater`): 2 m/s through 1 m of it, walking.

  Not yet: drawing the swimmer and its controls (OW9d); a swimmer's own wake; not run live.
- **As built (OW9d, drawn and driven; 2026-11-27).**
  - **Drawn** (`room_view`): a swimmer that swims across lies forward along its facing; one
    wading, walking or treading water stands. `swim_pitch` eases between the two over a quarter
    second, and `avatar_marker_matrix` lays the box with its top where the floating box's top is
    (its centre half its width under it), so the head stays just out. Our own avatar lies while
    its intent asks to move (`holon::intent`), from its prediction's motion (`holon::motion`); a
    peer lies while the relay publishes it swimming and its shown pose moves over 0.4 m/s. A
    floating body drifts with the waves at a few tenths of a metre a second, so a speed alone
    would lay down one treading water (seen live; the first cut's 0.15 m/s did).
  - **Driven**: no scheme of its own. The walk scheme carries swimming, since swimming is the
    walker's motion and a switch at the shore would let go of every held key: its keys swim, Jump
    is a stroke up, and a new action, dive (C or Left Ctrl; the left stick pressed), sends
    `move.z` -1 while held. `(room-set-intent HANDLE X Y Z [YAW [JUMP]])` takes a JUMP, so a
    script can stroke up.
  - **The Avatar window** shows the motion ("in the water"), the body's density and the ledger's
    `swam` line, with the swimming keys in its tooltip.
  - **Live**: arisrv hosted a small island of terrain_lab's world and sea (a `generated_world`
    and a `water` node with bodies, the sea 3 m over the origin where avatars join), with Ann on
    gRPC and Bob on WebSocket (arigl snapshots, the relay's own document printing the room). Ann
    swam at about 1 m/s (published `swimming`), dove from z 1.06 to the seabed at 0.43 and held
    there, stroked up at 0.4 to 0.5 m/s with her head out, and floated at z 1.33 (head-out at the
    3 m sea) swimming on; Bob trod water. Both joined on the seabed under 3 m of water and took
    about 30 s to come up on 1.5% of their weight.

  Not yet (at OW9d): the clients drew the avatars but not the island or its sea, since the room
  did not carry a generated world or water to a client's view, only to its physics (a world
  replica built statics and water, not their meshes). OW9e draws them.

- **As built (OW9e, the world and the sea drawn; 2026-11-28).**
  - **Drawn from the replica** (`room_view::update(h, dt, &world_replica)`): the relay's
    document's generated_world and water nodes (`world_replica::drawn_nodes`) in the world on (a
    node of no world, or of that one) are realized under `room_world_<id>`. A generated world is
    a `source: { data }` node on the replica's own dataset of it (`world_replica::dataset_path`,
    `world_replica.data.<name>`), drawn by the generated world's renderer (DataWorldView) with
    the node's look, water and underside: the world the client's physics stands on, one copy,
    no second generation. A water node is the document's without its body (the replica's physics
    has the sea), over the terrain that physics has (`RealizeOptions::height_fields`, a ground
    the host hands the scene), with the swash on the drawn island's meshes.
  - **In step:** the drawn sea's `water.sea` and the scene's `shown_clock` are under the view's
    bind prefix, where `show_relay_seas` writes the relay's keyframe and time each frame, so the
    waves drawn are the relay's keyframe at the relay's time as the holon counts it: the same
    sea the replica's physics floats the avatars on.
  - **Left to the document:** a node the hosting document draws itself (its own node of the same
    id, as a client running terrain_lab in a terrain_lab room does) is not drawn again.
  - **Drawn again** when the replica builds another document, the world switches, or the
    ground's revision moves (a Regenerate); the island follows its dataset on its own.
  - **arigl** passes its replica; a snapshot's last frame runs the island's drawing to its end
    (`room_view::finish_world`).
  - **Test** (`cvcgl_room_view`): a room on a generated island with a sea: nothing drawn without
    the replica; with it, the island (its terrain and parts from the dataset) and the sea's near
    and far grids; the drawn sea on the relay's keyframe, the one the replica's physics follows,
    at the holon's time; a hosting document's own island left to it; teardown removes them.
  - **Live**: OW9d's check rerun (its relay document, a low island whose 3 m sea covers the
    origin; Ann on gRPC for 2400 frames, Bob on WebSocket for 600 and 1200; arigl snapshots).
    Each client built the relay's document and drew its sea, the FFT waves round the avatars:
    Ann lying forward as she swam, Bob seeing a head just out. A taller wooded island (amp 40,
    half 200) with Cat on gRPC and Dan on WebSocket drew the island's terrain in the sea from
    both. Not looked into yet: the island on a coarse terrain rung in those snapshots, and pale
    rectangular patches in the shallows. Clock re-aligns (a stall over 0.5 s) ran 2 to 15 per
    900 frames for one client on a loaded box, and OW9d's own build, which draws no world,
    gave 5 and 7 there, so the drawing's frame cost is not yet measured apart from the load.

  Not yet: a stroke animation and a splash; a swimmer's own wake; the relay's wake (C6) in the
  drawn sea (the client's water has it since 2026-12-06; the drawn sea does not draw it).

**Open:**

- **A client that does not know walker@2.** Settled by OW9c: no client checks the kernel version
  it is sent, and an older build's avatar world always ran the walker, so it predicts walker@2 as
  walker@1: the same on land, corrected in water.
- **Breath, drowning and depth.** Out of scope. A swimmer can dive to the bed and stay there. A
  `breath` budget beside energy is the natural shape if a world wants one.
- **Water other than a sea.** Rivers, lakes and pools are fluid fields too and work the same,
  as long as a generated world or a document gives them one. A pool made of a box with no field is
  dry.
- **The avatar stays upright in physics.** A swimmer's box is upright, so it is taller in the
  water than a lying swimmer. A swimmer passing under a low dock hits it. A lying box while
  swimming would fix that, at the cost of a shape change mid-run.

### 18.11 The local side: a document's world in a local holon (OW7e to OW7k, planned 2026-12-03)

OW7 has two halves. The relay half is built: `arisrv` runs the traffic world in its server holon,
and arigl clients walk among its cars (OW7b to OW7d, §18.2) and swim in its sea (OW9, §18.10). The local half is the one
OW7 named first: grl-snam and grl-snam-dbg on a local server-role holon, in the process that
draws them, with nav, physics and drawing all from the document's one world. Joe asked
(2026-12-03) whether One World was finished on the local side. It is not, and this section plans
the rest.

**Surveyed (2026-12-03, libcvc master 5f1e52b7d, GRL-SNAM and grl-snam-dbg main).**

- **The worker's holon is empty.** `world_worker` (arigl `--world-thread`) builds a server-role,
  lockstep holon, attaches the scene's `SceneWorld` and steps it on a thread (OW7's first part).
  Its `avatar_world` has no participants and no spawns, and nothing calls `local_holon()`. The
  frame reads poses back through the physics binding's capture, not the holon.
- **Relay-less arigl has no avatar.** `ConferenceSession::setup` returns false without
  `CVC_ARIADNE_RELAY`, so the holon, the entity playout and `room_view` are never made. The path
  from keys to intent to avatar (`step_room`) runs only with a relay. The camera's keys move the
  camera.
- **`scenes:` worlds step on the frame's thread.** The runtime has one worker, for its main
  scene; a holon attaches one world (`holon::attach_world`).
- **Python has no local holon for a document.** `pycvc.WorldGym(..., holon=True)` (OW7a, the
  default) is the only one. `AriApp` has `step_world`, `grid`, `world_geometry` and `entities()`,
  on the runtime's running world, with no holon and no world thread.
- **The demos keep their cars in a world of their own.** No GRL-SNAM port uses `HostCars` or
  `WorldEntities`. live, fleet, scrub and coph_cars run `pycvc_gl.cars.Cars`, which builds a
  `nav_sim_world` and a `plant_host` with its own copy of the colliders (`set_geometry`), paced by
  a Python clock (`SimPacer`) or a fixed number of ticks a frame. The document's SceneWorld (#196,
  #198) gives them only the grid and the colliders. grl-snam-dbg's `arisrvx` convoy also has its
  own `sim_world`, beside a relay holon it does not use; only its `training/gym_twin_comm.py` is on
  the gym's holon (and pushes with `set_intent(force=)`, which the convoy lacks).

**Settled (Joe, 2026-12-03, "Yes, recommended").**

- **The host's world is always a holon.** A local host runs its document's world in a server-role
  holon on the frame's thread by default, and on a worker thread when asked (`--world-thread`, its
  pycvc twin). Native and browser hosts take the same path; a single-threaded host simply never
  starts the worker. The poses must equal today's frame-thread stepping, bit for bit, before the
  old path goes.
- **The local user is a participant of the local holon.** Not a client of it: with nothing
  between them there is nothing to predict, so the user's intent goes straight to the server
  holon (under the worker's lock when there is one) and `room_view` draws the holon's own poses.
  An in-process client holon, the relay's path exactly, stays possible later if parity needs it.
- **Training arms share one world.** Entities that do not collide with one another (a collision
  group per arm) rather than a holon per arm, so the arms see the same terrain, water and clock.
- **The demo ports are prettyhatemachine's,** per the ws:libcvc agreement of 2026-11-19; a claim
  is posted there when OW7h lands.

**Phases.**

| Phase | What | Size | After |
|---|---|---|---|
| OW7e | **Built** (2026-12-03). **The host's world is a local holon.** The runtime's main world in a server-role holon whether or not a worker steps it; participants and the document's spawns in it; a server pump that publishes intents and poses without advancing (the holon's owner advances it). Test: the same poses as today's frame-thread follow, bit for bit, through a restart; a participant walks. | M | |
| OW7f | **Built** (2026-12-04). **Walking without a relay.** Keys, intent, camera and avatar drawing out of `ConferenceSession`, so a relay-less arigl walks, wades and swims its user in the local holon; `room_view` draws markers and entities without realizing a room scene the document already has. | L | OW7e |
| OW7g | **Built** (2026-12-05). **`scenes:` worlds in holons of their own.** One holon (and, threaded, one worker and lock) per world, restart per scene. | M | OW7e |
| OW7h | **Built** (2026-12-04). **Python on the local holon.** The holon on `AriApp` and the drawn runtime, `set_world_thread` bound; `HostCars` steps through the holon; `WorldEntities` calls take the world lock. | M | OW7e |
| OW7i | **Built** (2026-12-07, in three parts: (a) a policy, telemetry and rays per entity; (b) collision groups; (c) an archetype's navigator settings). **What the ports need from entities.** A nav policy per entity (`spawn(..., policy=, sha256=)`, as `nav_sim_world_set_policy`); the navigator's telemetry and world-cast rays per entity; collision groups; the plant and `nav.*` settings on archetypes. | L | OW7h |
| OW7j | **Built** (2026-12-10, in parts: (a) record and replay; (b) restore and keyframed seek; (c) what the run logs read per entity). **Record and replay on the holon world.** Input traces, a state hash, restore and seek, in place of sim_world's `nav_trace_*`. The scrub page's cached run logs come from `Cars`, so they are made again; their 82-logs-identical check does not carry over. | L | OW7h |
| OW7k | **Built** (2026-12-13, in parts: (a) the template's cars on its document's own world; (b) nav_lab's arms on its document's world; (c) `Cars` and its world deleted). **cars.py's own world retired.** CoPH over entities; `Cars`, `World`'s physics role, the world builders (`make_world`, `world_from_data`, `world_from_generated`, `flat_world`, `_rasterize`) and its own drawing deleted. `CarsState`, `CarsLog`, the rasters and the panels stay. | M | OW7i, OW7j |
| ports | **The demos on it** (outside libcvc). GRL-SNAM: vehicle archetypes in live, fleet and scrub; `HostCars` for `Cars`; the torch squad as pose entities; `SimPacer` and the frame-locked ticks gone; traces on the world's. grl-snam-dbg: the convoy in `arisrvx`'s own holon through `WorldEntities`, its comm force as a force. | L | OW7k |

OW7f and OW7h can run side by side after OW7e; OW7g fits anywhere after it.

- **As built (OW7e, the host's world is a local holon; 2026-12-03).**
  - **`world_worker` on the frame's thread.** `options::threaded` false makes the same holon
    (server role, physics, lockstep at the world's rate, the world deferred) with no thread: the
    host calls `catch_up()` where it called `follow()`, which runs the holon one quantum at a time
    to the host's tick (back to it after a restart, as the thread does), then `publish_due()` as
    the threaded path does. It needs no threads, so single-thread wasm has it.
  - **arigl's world is always in it.** `AriRuntime` makes a worker for the main scene's world at
    its first frame, threaded under `--world-thread` (and a live clock), else on the frame's
    thread; `tick_scene` steps it there. A world no holon takes (no Jolt, a quantum no holon runs
    at) is followed by the frame as before. A thread asked for without threads gets the frame's.
    The headless runtime (`AppRuntime`, pycvc's `AriApp`) is OW7h's.
  - **Participants.** The holon is `local_holon()`; a host adds participants and sets intents under
    `lock()`. `server_pump(..., advance=false)` serves a room tree on the host's own app with it:
    the roster and intents in, poses, reserves and motion out, the stepping left to the worker.
  - **Tests.** `AriadneWorldWorker.StepsTheWorldAsTheHostsFollowWould` runs 28 vehicles (24
    kinematic, 4 Jolt) through a restart three ways, followed, in the holon on the frame's thread
    and on its own, the same poses bit for bit and the same keys.
    `AParticipantWalksInTheHostsLocalHolon`: a participant joins a local room, its walk goes in
    through `server_pump` without advancing, and it walks at about 1 m/s across the scene's
    terrain with the room tree's pose at the holon's tick, both ways. cvcGL's `test_world_worker_drawn`: the drawn bodies where `follow()` leaves
    them, bit for bit, both ways.
  - **Measured** (`TheFrameThreadHolonCostsWhatFollowDoes`, `CVC_FLEET_BENCH=1`, alternating runs,
    300 frames): 200 kinematic vehicles 1.82 ms a frame followed, 1.86 ms in the holon on the
    frame's thread (+2%); 24 vehicles 0.505 and 0.502 ms. The holon costs nothing measurable.

  Not yet: the local user (OW7f); a document's spawns as participants of their own (the holon
  places a participant at the world's avatar spawns, `holon::spawn_for`, when it joins).

- **As built (OW7f, walking without a relay; 2026-12-04).**
  - **`walk_controls` (cvcGL).** What `ConferenceSession::step_room` did with the keys and the
    camera, in two halves around the host's pump: `read()` (the facing from a click, a drag that
    steers, mouse look or the gamepad; the scheme, walking or the vehicle driven, its keys and pad
    as the Controls window has them; the intent asked for) and `follow()` (the camera framed once,
    its orbit centre on the avatar, over the shoulder or at the eyes, its floor, the chase behind a
    vehicle, the avatar hidden with the eye inside it). `controls_path`/`pad_path` moved with it.
    The relay client keeps its proposals (rate-limited turns, echoes), getting in and out and its
    prediction, and calls the two halves.
  - **`local_user` (cvcGL).** The user a participant of the world's local holon, served through a
    room (`local`) on the host's own app as a relay serves its clients: the rules published there
    and the holon's spawns set from them, the user joined, then each frame, after the frame stepped
    the holon and under its lock, the intent written when it changes (untimed), `server_pump`
    without advancing, `room_view` drawing the avatars from the holon, and `walk_controls`
    following them. No room scene is published, so `room_view` realizes none: the document's scene
    is the world they walk in, and its vehicles are drawn by it.
  - **Who walks.** `AppRuntime::avatar_rules()`: a document whose world: block has avatars: (as
    arisrv's stock worlds have) is a world to walk in, under the rules a relay serving it would
    publish (`world_rules_from`). `AriRuntime::set_local_walk(document | always | never)` (arigl
    `--walk`, `--no-walk`; a relay's room is `never`), made at a frame once the worker exists and
    stepped at its end; the Controls window lists the avatar's keys and mouse settings for such a
    world (`AppRuntime::set_host_walk_controls`, applied at load).
  - **Tests.** `cvcgl_local_user`, offscreen through AriRuntime on the frame's thread: a world with
    avatars: gets a user; W walks them 3.8 m in 2 s at the 2 m/s walk speed, the room tree has
    their pose at the holon's tick, the marker and the camera follow, and they stand when W comes
    up; `never` takes them away and a world without avatars: has none until `always`. In a lake,
    spawned out of their depth, they swim, and W swims them 1.8 m in 2 s. The relay client runs the
    moved code unchanged in what it does.

  Not yet: getting in and out of the world's vehicles locally (the scheme switches when the room
  says the user drives, but nothing asks yet: drive_target reads a relay's entity playout); the
  user's name over them; a worker made again (`set_world_thread` switched, rare) starts the user
  at a spawn again. Two AriRuntimes framing in turn in one process crash, with or without a world
  (seen while testing this; not from it).

- **As built (OW7h, Python on the local holon; 2026-12-04).**
  - **A headless runtime's world in a holon.** `AppRuntime::set_world_holon(none | frame | thread)`:
    the world it runs itself (no adapter) in a `world_worker` of its own, made at the end of a
    drain that followed it (so it is anchored on the clock), stepped in `drain()` where `follow()`
    was (`frame`) or on its own thread between drains (`thread`; `drain()` holds the world from
    `drain_begin()` to the end of `drain_end()`, and a thread fallen behind holds the clock).
    `none`, the default, keeps the C++ hosts as they were: the gym and arisrv's server document have
    holons of their own, and the terminal hosts follow. pycvc's `AriApp` asks for `frame`.
    One difference from following, as the drawn host's holon already had: a restart anchors the
    world at once, so the restart's first frame runs its quanta.
  - **The world lock, for hosts.** `AppRuntime::running_worker()` (its own holon, else its
    adapter's, `SceneAdapter::scene_worker`) and `AppRuntime::lock_world()`. A thread that holds
    the world may take it again (`world_worker::frame_lock` counts its holds), so a host function
    inside a frame that holds the world reaches it. `restart_world()` holds it.
  - **Python.** `AriApp.set_world_thread`, and on it and on the drawn `pycvc_gl.AriRuntime` (whose
    `set_world_thread` was already bound): `world_holon()` ("thread", "frame" or ""),
    `world_tick()`, `wait_world(timeout)`. `pycvc.ari.Host(world_thread=)`, `Host.world_holon`,
    `Host.world_tick`, `Host.wait_world()`. Every `WorldEntities` call holds the world while it
    reaches it, and lets the GIL go while it waits, so a frame that holds the world and calls into
    Python goes on.
  - **`HostCars`** waits for the world to reach the host's tick before each read and each command,
    so a command lands at the tick the host has reached and a state is one tick's, whichever
    thread steps the world.
  - **Telemetry where a world stopped.** A deferred world (in a holon, drawn or headless) now writes
    the telemetry of where it stopped once when its host's clock holds, as `follow()` does
    (`SceneWorld::publish_due`), after the steps a holon's thread ran since the last call.
  - **Tests.** `AriadneWorldWorker.AHeadlessRuntimeStepsItsWorldInAHolonOfItsOwn`: 28 vehicles
    (24 kinematic, 4 Jolt) through a restart, followed, in the runtime's holon each drain and on
    its thread, with only the runtime's own calls: the same poses bit for bit, the same keys and
    stats, 40 frames of quanta stepped. `AHostThreadMayHoldTheWorldTwice`: a nested hold goes on at
    once, and the worker and another thread wait for the outer one. `test_pycvc_gl_host_cars`: the
    host's world in its holon each frame, the frames' quanta on its tick, and the same cars, run
    each frame and on the holon's thread, bit for bit (positions, headings, speeds, steering,
    goals).

  Not yet: participants for Python (people walking in an `AriApp`'s world, as `WorldGym(people=)`
  has); the mounted documents' worlds (OW7g's).

- **As built (OW7g, `scenes:` and mounted worlds in holons of their own; 2026-12-05).**
  - **Drawn.** Every world the drawn host draws is in a local holon of its own, made as the main
    scene's is (OW7e) at a frame's start, in the same mode, on the clock it follows: the main
    scene's, each `scenes:` entry's, and each mounted document's scene's and its `scenes:`', each
    on its mount's own clock (`RealizedScene::scene_world_clock`). With `set_world_thread`, each
    world has a thread of its own. `frame()` holds every world from its start to its end (the main
    scene's first), so each worker steps while the frame renders. A worker whose step threw goes
    and its scene's physics stops, the others go on. `AriRuntime::scene_worker(mount, id)` is the
    holon of a world other than the main scene's.
  - **Headless.** The worlds of the mounted scenes a headless runtime runs itself (no adapter draws
    them) are in holons of their own in its `set_world_holon` mode, each on its mount's clock, made
    after a drain that followed it, stepped in `drain()` or on its own thread between drains, and
    held by `drain()` as its own world is. `AppRuntime::mount_world(sub)` and `mount_worker(sub)`.
  - **Restart per scene.** `sim.restart` rebuilds the main scene's world and the document's
    `scenes:` worlds, which run on the clock it sends back to tick 0, each in its own holon under
    its own lock. A mount's worlds run on the mount's own clock and go on (restarting the
    application rebuilds them).
  - **Tests.** `AriadneMounts.AHeadlessRuntimeStepsAMountedWorldInAHolonOfItsOwn`: 15 vehicles
    (12 kinematic, 3 Jolt) in a mounted document's world, followed, in a holon each drain and on
    its thread: the same poses bit for bit, the same keys at its sub-prefix, 20 frames of quanta.
    `cvcgl_scene_holons`: a crate falling in the main scene, a `scenes:` entry and a mounted
    document, three holons on the frame's thread and on threads of their own; the document's two
    fall alike bit for bit, through a restart, while the mount's falls on at its own clock's tick.

  Found: a document's `scenes:` entry with physics or animations drives the document's clock as
  the main scene does, so with both the clock runs twice a frame (120 ticks in 15 frames at 30
  fps where it should run 60). A mounted scene's `scenes:` don't (they leave their mount's scene
  to drive it); a `scenes:` entry that shares a clock would need to follow it instead, so its
  animations still step. Not changed here.

  Fixed after OW7g: one scene drives a clock and the others on it follow it
  (`RealizedScene::follow_clock`). The document's main scene drives its clock when it runs on it,
  else the first `scenes:` entry that does (a `scenes:`-only document); a mounted scene drives its
  mount's clock for its `scenes:`. A follower's step is the quanta the clock ran since its last
  frame and the clock's banked fraction, so its physics and animations step once a tick.
  `cvcgl_scene_holons` checks 60 ticks in 15 frames, and a `scenes:` entry's animation at the
  clock's rate with the main scene or another entry driving.

- **As built (OW7i (a), an entity's policy, drive and rays; 2026-12-06).** What the demo ports
  read and set per vehicle on today's `nav_sim_world` (a survey of GRL-SNAM's live, scrub, fleet
  and coph_cars and grl-snam-dbg's convoy, on their `origin/main` of 2026-12-05), on an entity.
  - **A policy of its own after its spawn.** `WorldVehicles::set_policy(id, policy, sha256)`: a
    `.cvcnav` (checked against its sha256 when one is given, loaded once per hash and shared)
    from the entity's next tick, as `nav_sim_world_set_policy` gives one to a vehicle; "" its
    fleet's again, else the built-in net. Refused, saying why, for an id that is no nav@1 entity
    or a policy that cannot be loaded or run; the entity keeps the one it had. `policy_of(id)`:
    the one it was given and the key its navigator drives it with (`nav_sim_world_policy_of`). A
    spawn's (`entity_spec::policy`, which the world already took) from Python too.
  - **Its navigator's drive.** `WorldVehicles::drive_telemetry(id)`: the whole
    `cvc::nav::drive_telemetry` of its last tick (the coefficients, the barrier's clearance, the
    U_nav terms and the tick's work against them) while the navigators keep it
    (`set_drive_telemetry`), as `nav_sim_world_drive_telemetry` gives a vehicle's.
  - **Rays on the world's grid.** `WorldVehicles::rays(count, range, fov, ids)`: each placed
    entity's ranges to the first blocked sample of the grid, as `Cars`'s and the gym's
    observation cast them (`grid_ray_range`, which the gym now calls too: its ranges are the
    same bits).
  - **Python.** `WorldEntities.spawn(policy=, sha256=)`, `set_policy`, `policy`,
    `set_drive_telemetry`, `drive_telemetry()` (a dict of (N,) arrays named as
    `nav_sim_world_drive_telemetry`'s, with the entities' `id`) and `rays(count=16, range=60,
    fov=2 pi, ids=None)` (`id`, `angles`, `ranges` (N, count), `range`).
  - **Tests.** `AriadneWorldVehicles.AnEntityTakesAPolicyAndReportsItsDriveAndRays`: a `.cvcnav`
    given after the spawn and at it, a sha256 it isn't refused, back to the fleet's; the drive
    as `plants()` reports it; rays equal to `grid_ray_range`'s from the gym's angles, and a
    narrow fan. `test_pycvc_world_entities`: the Python calls and their refusals.

  Not yet (OW7i (b), (c)): collision groups (the live and scrub arms are worlds of their own
  today, drawn as ghosts; in one world they must neither touch nor steer around each other); an
  archetype's own navigator settings (reach, sense rays) and plant settings. Not asked for by the
  ports and left: the belief planes per entity (`nav_sim_world_belief_occ`, fleet's panels),
  `nav_stats`' per-vehicle books, `override` and `retarget` beyond `set_intent` and `set_goal`.

- **As built (OW7i (b), collision groups; 2026-12-06).** Training arms share one world (settled
  2026-12-03): the live and scrub arms, worlds of their own today drawn as each other's ghosts, are
  entities in collision groups of their own.
  - **Physics.** `physics::world::set_collision_group(body, group)` (0 none) and
    `collision_group(body)`: two bodies in different groups, neither none, make no contact; a body
    in a group meets those in none (the ground, the scene's bodies) and its own. The Jolt backend
    filters with a `JPH::GroupFilter` on the grouped bodies, and a vehicle's wheel tester finds
    no ground on a body its chassis's group doesn't meet, so two arms' Humvees started in the
    same place each stand on the ground, not on the other. Like `set_body`'s settings, not part of
    `save()`.
  - **Entities.** `entity_spec::collision_group`, at the spawn: the entity's chassis goes in its
    group as it is placed (and again after a restart); each group has navigators of its own (its
    group is a part of the navigator's key, `<plant>[/<fleet>]~<group>`), and an entity in
    another group is none of a navigator's foreign agents, so they don't steer around each other;
    kinematic boxes in two groups don't touch. The world's bodies, the people and the entities in
    no group meet every entity.
  - **Python.** `WorldEntities.spawn(collision_group=)`; `list()` gives each entity's.
  - **Tests.** `AriadneWorldVehicles.EntitiesInOtherCollisionGroupsNeitherTouchNorSteerAround`:
    Jolt Humvees overlapping side by side stay where they were put, both on the ground, in two
    groups, and push apart in one; kinematic boxes overlapping touch only in one group (or with
    one in none); nav@1 vehicles head on drive straight through each other in two groups (under
    0.1 m off their line) and steer around each other in one.

  Not yet: a document's `start:` entries in groups (the hosts spawn arms; a fleet's own
  `collide:` keeps a fleet's vehicles apart), and changing an entity's group after its spawn.

- **As built (OW7i (c), an archetype's navigator settings; 2026-12-06).** The demos keep one set
  of navigator settings per vehicle type (coph_cars sets a RoboRacer's arrival radius; the squad
  asks for sensors per agent, which the native world refuses). The plant and the body were an
  archetype's already (`plant:`, `vehicle:` and its overrides, each entity's own envelope in its
  navigator's columns); now its navigator's settings are too.
  - **`nav:` on an archetype** (`vehicle_nav`): `goal_radius` (m), `rays`, `range` (m), `fov`
    (degrees) and `sense_every`, each the world's when not given. Its vehicles have navigators of
    their own (the archetype is a part of the navigator's key, `<plant>[/<fleet>]@<archetype>`,
    before a collision group's `~<group>`), made with them: the arrival radius, and the sense
    rays, range, field of view and rate under fog. An entity has arrived (`reached`, its `reach`)
    by its archetype's radius.
  - **Tests.** `AriadneWorldVehicles.AnArchetypeHasNavigatorSettingsOfItsOwn`: the block parsed,
    and refused when wrong; a scout's navigator its own beside the Humvee's on the world's; the
    scout arrives 12 m from its goal, farther out than the Humvee may.

  Not yet: the settings per entity (a spawn's own, as `Cars`' per-agent overrides would be:
  each one a navigator of its own), and the drive's other knobs (separation, min_gap) per
  archetype.

- **As built (OW7j (a), record and replay on the holon world; 2026-12-06).** A survey of what the
  ports use (GRL-SNAM origin/main 9624728: only `live` records, through `_trace.py`'s Recorder and
  Player over `nav_trace_*`; scrub reads cached run logs and never steps a world on a seek) and of
  what libcvc has (`input_trace`'s recorder and player, `physics::world::save`/`restore`/
  `state_hash`; nothing that saves or hashes a SceneWorld, its entities or its navigators) put
  the record and the replay first, `cvc/ariadne/world_trace.h` (docs/INPUT_TRACE.md, "A
  document's world").
  - **A world trace.** `world_trace_header(runtime)` describes the world after the runtime's
    first drain anchors it at tick 0: `cvc.ariadne.world/v1`, the document's path and sha256,
    the prefix, and the entities the document made as the agents. Refused, saying why: no
    document or world, a world not anchored or past tick 0, a world on a worker's thread (its
    tick lags the recorder's clock).
  - **The entities' verbs as events.** `trace_spawn` (the whole `entity_spec` and the id it
    got), `trace_despawn`, `trace_set_intent`, `trace_clear_intent`, `trace_set_goal`,
    `trace_set_policy`, `trace_set_pose`, `trace_command`, `trace_set_wander`: applied, and
    recorded at the clock's tick when they took, as nav's `trace_retarget` is.
    `apply_world_trace_event` plays one; a spawn that comes out with another id is refused. The
    recorder watches no keys: the world's keys are its outputs.
  - **A state hash.** `world_state_hash(world)`: the physics world's tick and `state_hash`, and
    each entity's pose, speed, velocity, steering, goal, reached flag, command and intent, by id.
  - **The replay.** `replay_world_trace(app, trace)` loads the document again at the header's
    prefix (refusing one whose sha256 changed), checks its entities are the header's, anchors it
    at the start tick and plays the trace quantum by quantum, comparing hashes; another policy
    per entity (`policy_files`) for the departure test. A seek backwards loads the document
    again, in process: a world's `restart()` keeps the entities a host spawned, so it can't.
  - **Python.** `WorldEntities.record(rec)` records its verbs; `AriApp.world_trace_header`,
    `world_state_hash`, `apply_trace_event`; `pycvc.world_trace_replay(app, trace, ...)`.
  - **Tests.** `AriadneWorldTrace.AHostsRunReplaysTickForTickAndAChangeDiverges`: a host's run
    (kinematic and Jolt entities, goals, a push, a goal moved, wander off) replays in a fresh app
    with every check matching (21, the last at the end's tick), from memory and from its text;
    recorded in a holon on the frame's thread and replayed with none, the same; a goal moved
    half a metre departs at the first check after it; a changed document, a nav trace and a
    host's entity made before recording are refused. `test_pycvc_world_trace`: the same from
    Python, where a check made after a verb at its tick showed why a host checks before them.

  Not yet: OW7j (c), what the run logs read per entity per tick (`tick_arms`' drive telemetry,
  books and `nav_stats`). The spawn's record holds the entity's collision group (OW7i (b)) too.

- **As built (OW7j (b), restore and keyframed seek; 2026-12-09).** A replay that stands at a tick
  and goes back by keyframes, so a scrub bar's seek needn't replay from tick 0.
  - **A navigator's state.** `nav::sim_world::save_state()` keeps a copy of the whole world;
    `restore_state()` puts it back on one made the same way (the same agents added and removed in
    order), keeping its host's wiring: the thread pool, plant, external force, intent channel,
    step profile and what it last published. Neither works with nav_stats armed. The scratch
    buffers and the stats collector are members a copy leaves out (`kept_on_copy`).
  - **The vehicles' state.** `WorldVehicles::save_state()` holds each entity, the intents and
    poses not yet taken, each navigator's state, each plant's save (`nav_plant::save`, the dynamic
    plants' agents, each boat's driver), the kinematic boxes' tick, the draws, the fleets'
    layouts and the physics world's `save`. `restore_state()` checks the entities and navigators
    are made the same way before it changes anything, and puts the bodies back last.
  - **The scene world's.** `SceneWorld::save_state()` adds where the world follows its clock
    from. It refuses a world it can't hold, saying why: one not anchored, deferred to a holon's
    worker, with water, a scene wind or weather, or with people's bodies in it.
  - **The seek.** `world_replay` (world_trace.h; docs/INPUT_TRACE.md, "Seeking") keeps a keyframe
    every `keyframe_every` ticks as it plays. Going back, it puts the latest keyframe at or before
    the tick back in place when nothing was spawned, despawned, posed or given a policy since.
    Otherwise it loads the document again, applies the events before the keyframe with no step
    between them (the same bodies in the same order) and puts the keyframe back onto that.
    `input_trace_player::reposition` stands the player at the keyframe's tick.
    `replay_world_trace` is a `world_replay` run to the end. Python: `pycvc.WorldReplay`.
  - **Tests.** `NavSimWorld.ARestoredWorldStepsOnAsTheSavedOneDid`: a world saved after an agent
    was added and another removed, restored onto itself and onto one made the same way, steps on
    bit for bit (poses, speeds, modes, arrivals, belief planes); another size and nav_stats are
    refused. `AriadneWorldTrace.ASeekBackTakesUpAKeyframeAndPlaysOnAsTheRunDid`: a run with a
    spawn and a despawn mid-way, replayed with keyframes. Back past the despawn is restored in
    place; back across the spawn loads the document again. From either, the world at a check's
    tick has that check's hash and the replay matches through to the end. Vehicles saved with
    other entities are refused. `test_pycvc_world_trace`: the same from Python.

  Not yet: keyframes written to a file (they live in memory), and a world whose water, wind or
  weather steps on its own.

- **As built (OW7j (c), what the run logs read per entity; 2026-12-10).** A survey of GRL-SNAM
  main (c20e9e4) found what `live`'s `tick_arms` takes from each arm's world each tick for its run
  log (`ArmsRun.record`): the pose, speed, goal and size, the drive telemetry, from which the
  ledger's books are computed in Python, and the `nav_stats` collector's JSON, which `begin_stats`
  arms at each leg and which holds the Stats row and the plant ledger. Entities had all but the
  last: `list()` gives the pose, speed, goal and body, and OW7i (a) the drive telemetry.
  - **A leg of nav_stats per entity.** `WorldVehicles::begin_nav_stats(id, params, budget,
    scene_id, seed, checkpoint)` arms the collector on the entity's navigator as
    `sim_world::begin_nav_stats` arms a world's, from where its vehicles stand to their goals.
    Every entity on that navigator starts a leg with it; a training arm, in a collision group of
    its own, has a navigator of its own, so its leg is its own, as with an arm's world today.
    `nav_stats(id)` is the leg so far: the episode's totals are the navigator's, and
    `per_vehicle` holds the entity's own record alone, which is what `tick_arms` reads. Refused,
    saying why, for no such entity or one on no navigator (a `pose` entity, or one not placed);
    an entity on a plant is its navigator's agent whatever drives it. The leg ends when the
    navigator is made again (a new grid or tick, a restart, its fleet's sense or belief
    changed). While a navigator is armed the vehicles can't be saved (OW7j (b)'s
    `save_state` throws).
  - **Python.** `WorldEntities.begin_nav_stats(id, speed_eps_mps=, turn_event_rad=,
    clear_safety_m=, contact_r=, time_budget_s=, eta_multiple=, speed_ref_mps=, fuel_budget=,
    scene_id=, seed=, checkpoint=)`, as `nav_sim_world_begin_nav_stats`; `nav_stats(id)` the JSON
    string, as `nav_sim_world_nav_stats` gives a world's.
  - **Tests.** `AriadneWorldVehicles.AnEntityKeepsALegOfNavStatsOnItsNavigator`:
    - two arms (a kinematic and a Jolt Humvee in collision groups of their own) each keep a leg
      under its own checkpoint, and a's path is the length of its poses' track;
    - two entities sharing a navigator share one leg, each with its own record;
    - a new leg on one arm leaves the other's running;
    - an unknown entity and a posed one are refused;
    - armed, the vehicles can't be saved, and a restart ends the legs.

    `test_pycvc_world_entities`: the same calls from Python, and the JSON read as `tick_arms`
    reads it.

  Not yet: the wall time per arm (`tick_arms` times each arm's world; the arms in one world step
  together), and a leg's arming as a world trace's event (a replay steps the world the same but
  keeps no nav_stats).

- **As built (OW7k (a), the template's cars on its document's own world; 2026-12-10).** A survey of
  cars.py found what `Cars`' callers use that `HostCars` lacked: starts, goals and a policy; a
  plant per car (`humvee,roboracer`, `dynamic:roboracer`); the navigator's settings read live from
  `nav.*`; its drive telemetry and belief; and rays cast the same way for every car. `CophControl`
  needs nothing of `Cars`: it reads a `CarsState`.
  - **C++.** `WorldVehicles::set_nav_keys(on, prefix)`: each navigator runs `sim_world::pull` on
    `<prefix>.nav` before each of its ticks, which seeds an unset key with the navigator's value,
    so a settings panel starts at the effective one. It is off by default, kept by `save_state`,
    and not a trace event. An archetype's own vehicle is a per-agent column, which a
    `nav.vehicle.*` scalar does not override.
  - **Python.** `WorldEntities.spawn(..., plant=)`, `set_nav_keys` and `belief(plant)`.
    `HostCars` takes `starts`, `goals`, `nav_weights` / `sha256`, `collision_group` and `prefix`,
    and a vehicle named as `Cars` names plants over the document's archetypes
    (`host_vehicles`). Its rays are the world's (`WorldEntities.rays`, from each chassis's
    centre), and under the navigator `CarsState.nav` carries the drive telemetry. Its `World`
    samples the grid's height and is named for the world on.
  - **The template.** `cars.ari` carries its worlds in its scene, one node per world (`data`,
    the city cropped by `region:`; `generated`; `flat`, the walled square), and its cars as
    `world: vehicles:` archetypes (`humvee`, `roboracer`). `run()` drives a `HostCars` there by
    default; `--world-doc` and `--gym` are as before. `run.world` sets `scene.world.source`, and
    the cars spawn again once the world is up; a `world.*` setting asks the generated world
    anew; `nav_plant.vehicle` spawns them on another plant. The world draws the cars; the
    template draws their goals, tracks and predicted paths and drives the camera.
    `--controller coph` is `CophControl` over the cars' state (CoPH over entities). `Cars` and
    its world builders are unchanged for nav_lab and scripts, until (b) and (c).
  - **Tests.** `test_pycvc_gl_host_cars`:
    - `host_vehicles`' mapping;
    - cars placed at their starts facing their goals, on the plant asked for;
    - the world's rays matching the grid's;
    - the telemetry and belief;
    - a `nav.*` key seeded and kept.

    `test_pycvc_gl_cars`: the template headless on the flat, generated (its `--set world.*`
    applied) and local-bundle worlds, the navigator, CoPH, `--copy`. Both drawn offscreen too.

  Not yet: `nav_plant.*` (`plant_host`'s margins and latency) has no counterpart for the world's
  plants; the settings a run sets are not in a world trace; `run.crop` is the city node's
  `region:` (fixed in the document) rather than a setting.

- **As built (OW7k (b), nav_lab's arms on its document's world; 2026-12-11).** Per the settled
  "Training arms share one world", nav_lab's arms are the document's vehicles, a collision group
  per arm, rather than a `Cars` (a sim_world and a `plant_host`) per arm.
  - **C++.** `WorldVehicles::begin_arms(ids, arms, options)`: arm a is the nav@1 vehicles
    `ids[a]`, the whole of a navigator of their own (one plant and collision group per arm, all
    placed, agent i the i-th), and a `cvc::nav::arms_run` over those navigators records every
    arm's each time the world's navigator ticks, with its step's wall time (`record`,
    `end_tick`). `arms_retarget` starts a leg in every arm, each vehicle's goal moving with it;
    `arms_log` outlives the run; the run ends, its end line written, before an arm's navigator
    gains or loses a vehicle or is made again. Not in a saved state or a world trace.
    `pull_nav_keys`: the navigators read `<prefix>.nav` now, as their next tick would, so a run's
    log keeps the settings before the first tick.
  - **Python.** `WorldEntities.begin_arms`, `arms_on`, `arms_log` (a `nav_run_log_*` handle),
    `arms_retarget`, `end_arms`, `pull_nav_keys`, and `spawn(color=)` (a box look's colour).
    `HostCars(color=)`; cars.py's `host_world`, `world_ready` and `bring_up_world`, which the
    template's `run()` and nav_lab share; the mesh helpers moved to `pycvc_gl.meshes`.
  - **nav_lab.** `nav_lab_arms.ari` and `nav_lab_replay.ari` carry the template's three worlds
    in their scenes and its archetypes with a box look. `arms` spawns a `HostCars` per arm in
    the arm's colour and collision group, begins the run once they are placed, and draws tags,
    tracks and goal posts over the world's own vehicles. Headless it runs one navigator tick a
    frame on a paused clock; drawn, on the scene's clock (Paused, Speed; Step runs a tick).
    `replay` turns on the recorded world in its document; `scrub` draws its grid itself. nav_lab
    no longer uses `Cars`, `make_world`, `show_world`, `draw_world` or cars.py's meshes.
  - **Tests.** gtest `AriadneWorldVehicles.ArmsOnTheWorldRecordEachArmsNavigator`: the
    refusals, a tick recorded per navigator tick, two arms from the same starts driving the same
    paths, a retarget's leg and goals, another navigator's vehicle coming and going, an arm's
    despawn ending the run with its log kept. `test_pycvc_gl_nav_lab`: three arms on the flat
    world, the trained arm tick for tick as it drives alone, the replay and the scrubber.

  Not yet: `--scale` other than the world's 0.05 is refused; a replay of a log made before (b)
  turns on today's flat world, a walled square, not the one it ran on; the arms' cars are opaque
  boxes, where the ghosts were see-through.

- **As built (OW7k (c), `Cars` and its world deleted; 2026-12-13).** With (a) and (b) nothing in
  libcvc drove a `Cars` or built a world of its own, so `pycvc_gl.cars` loses them:
  - **Deleted.** `Cars` (its `sim_world`, `plant_host` and native CoPH driver), the world
    builders (`make_world`, `world_from_data`, `world_from_generated`, `flat_world`,
    `generate`, `building_library`, `_rasterize`), `show_world`, `draw_world` and the Humvee
    model the template drew for a car of its own. `World` keeps no physics (`geometry`, the flat
    square's `boxes`): it is what a controller, the rasters and the goals read of a document's
    world (`host_world`, `world_from_gym`). `draw_cars` and `update_scene` draw goal posts,
    tracks and predicted paths over a `HostCars`' world, which draws the cars. The Settings panel
    loses its Plant group (no `plant_host` publishes `nav_plant.*` there now); `nav_plant.vehicle`
    still names the cars' plant. `has_cars()` asks for `WorldEntities.set_nav_keys`.
  - **Tests.** `test_pycvc_gl_cars`: a `World` from arrays (its signed distance, free points,
    contacts), the template's flat world through `host_world`, `settings()` over the keys the
    world's navigators seed, rollout, rasters and `CarsLog` on states from `state_from`; the
    template runs (flat, generated, `--uri`, navigator, CoPH), the pieces and `GymCars` as before.
  - **Docs.** docs/CARS.md's "From a script" steps `HostCars` in cars.ari's world.

  Not yet: libcvc's native CoPH driver (`coph_driver`, which reads the grid and the material
  layer) drives no document's vehicles; the template's `--controller coph` is `CophControl`, from
  the cars' state. GRL-SNAM's CI takes the newest pycvc-gl (only its pages build pins a
  release), so its ports moved onto `HostCars` first (CVC-Lab/GRL-SNAM#244 for coph_cars,
  #245 for live, fleet, scrub and its worlds) and (c) merged after them (2026-12-16).

- **As built (after OW7k: the nav scale, 2026-12-17).** A world's navigators plan in one frame,
  nav's normalized units per metre (`WorldVehicles::set_nav_scale`, 0.05 by default;
  transfix/libcvc#1900 made it a world's, for GRL-SNAM's policy at 1/300).
  - **World traces keep it.** The header's world section holds `nav_scale` and the replay sets it
    before its first step; a change on the way is a `world.nav_scale` event
    (`trace_set_nav_scale`, and `WorldEntities.set_nav_scale` while recording), which reshapes
    the world, so a seek back across it loads the document again. A trace without it replays at
    0.05, as before.
  - **nav_lab's `--scale`** is the frame every arm's navigator plans in (`make_fleet(scale=)`,
    `HostCars`' `scale`), and the run log's header keeps it; it no longer refuses one other than
    0.05.
  - **Tests.** gtest `AriadneWorldTrace.ARunAtAnotherNavScaleReplaysAtIt`: a run at 1/300 that
    changes to 0.01 replays tick for tick, seeks back across the change, and diverges with the
    scale taken out. `test_pycvc_gl_nav_lab`: the trained arm at `--scale` 1/300 drives otherwise
    and its log says 1/300; `--scale 0` is refused.
- **As built (for grl-snam-dbg's port: arisrvx's world from Python, 2026-12-19).** The ports row's
  last item puts grl-snam-dbg's convoy in arisrvx's own holon through `WorldEntities`. arisrv
  already ran a server document's vehicles (its holon steps the document's world, `attach_world`)
  and sent them to clients, but arisrvx's program had no way to reach them. Now it does:
  - **`host.entities`** on pycvc.ariadne's Host (ARIADNE.md §9.8.12) is a `WorldEntities` over the
    server document's runtime (`_arihost.runtime()`).
  - **The world's hold.** `world_worker::make_hold` is the lock a frame_lock takes, with no worker
    behind it. arisrv makes one with the server document, gives it to the document's runtime
    (`AppRuntime::set_world_hold`, which `lock_world()` and each drain take), and holds it while
    its holon steps the world (`server_pump`), while the document's load attaches it, and while
    the room step reads it (the entity relay, `publish_world_on`, the wake relay). Each
    `WorldEntities` call from the script thread lands between two steps.
  - **Testing.** `ServerHarness(document=)` runs the document in-process
    (`pycvc.ServerDocumentRuntime`, the relay's `ServerDocument`, its world in a frame holon), and
    `step_world(n)` runs it exactly `n` quanta.
  - **Tests.** `test_pycvc_ariadne_harness_world` covers four things: a client's call spawns a
    vehicle and nav@1 drives it; a force intent pushes it off its line; a second thread lists the
    entities while the world steps; and `host.entities` is refused with no document. ctest
    `arisrvx_entities` does the same in a real arisrvx, the relay's holon driving the vehicle.

**Open:**

- **The relay-less user and a relay.** A document that starts local and then joins a room moves
  its user from the local holon to the relay's; OW7f keeps the two apart and leaves the hand-over
  for later.
  - **Where it stands (surveyed 2026-12-19, master 68faed119).**
    - Who holds the user is decided once, at start. arigl walks the user in the local holon
      (`local_user`, `set_local_walk`) unless a relay holds them. A relay holds them when the
      document has a `relay:` block or the host has `--relay`, which starts the
      `ConferenceSession` (`conf.active`).
    - A document can join a room while it runs: `relay-open` opens a link, and `room-join` joins
      its room. But that link carries state, chat and calls, not the user. Nothing starts a
      `ConferenceSession` on it.
    - So no hand-over happens today, because nothing starts one. The one case close to it is a
      relay link lost and dialled again. That stays with the relay: the user does not walk
      locally while it is down.
  - **Settled (Joe, 2026-12-19, "Accept as proposed").** Not built yet.
    - **What starts it.** A run-time link the document opens for its world:
      `(relay-open ENDPOINT {room: R, world: #t})`, or the shell's "join this world's room" on
      the same verb. Only one link at a time holds the user. A second world link is refused, and
      ordinary links (state, chat, calls) never move the user.
    - **Joining.**
      1. The local user leaves the local holon: `stop_local_user`, then `set_local_walk(never)`
         while the link holds them.
      2. The `ConferenceSession` starts on the link, as a `relay:` block's would.
      3. The relay places the user at one of its spawns, as it places anyone who joins.
      4. Optionally, the join carries the user's local pose as a hint (`spawn_near`). The relay
         uses it only when its world is the same document (what `publish_world_on` records for the
         room names it) and its rules allow it. Otherwise it is ignored.
    - **The document's own world while joined.** Two choices:
      - (a) Its world pauses and its vehicles are hidden, so only the room's entities are drawn
        (`room_view`). This matches the relay already running the same world.
      - (b) It keeps running, drawn under the room's. That fits a document whose world is not the
        room's (a lab beside a lobby), but then the two worlds' vehicles do not meet.
      - Settled: (a) when the room's world is the same document, (b) otherwise.
    - **Leaving.** When the link closes (`relay-close`, the room ends, or the relay refuses), the
      user returns to the local holon. They stand at their last relayed pose if the worlds are
      the same document, and at a local spawn otherwise. The document's world resumes where it
      paused.
    - **Losing the link.** Dialling again keeps the user with the relay, as now, for the link's
      grace. Past it, the link counts as closed (leaving, above).
    - **Tests.**
      - `cvcgl_local_user` grows the hand-over: walk locally, then join a local arisrv's room
        through the verb.
      - The room has the user at a relay spawn, or near the hint when the worlds match.
      - The local holon has no user while joined.
      - After `relay-close`, the user walks locally again from the last relayed pose.
    - **Size.** M, in cvcGL (AriRuntime and the conference session) and the `relay-open` verb.
      Nothing changes on the relay except honouring `spawn_near`.
  - **As built (2026-12-19).**
    - **The verb** (relay_links.h). `relay-open`'s `world: #t` hands the link to the host's
      `world_link_host` (`set_world_link_host`: join, status, leave). A host with none refuses
      it, as does a second world link or a call's. The link has no `relay_session`; its status
      leaves are the host's, and closing it, its document loading again, or its state `ended`
      hands the user back (once).
    - **arigl** (main.cpp). The verb only asks: the hand-over runs at the next frame's pump,
      outside the drain.
      - Joining: refused unless a user walks alone (`local_walker`). The user's pose in the local
        room is the `spawn_near` hint. Then `set_local_walk(never)`, and a second
        `ConferenceSession` starts on the link's URL, room and token (`start(..., world_link)`).
      - That session keeps its own clock (the document's scene drives the app's), seeds no
        conference state, and is narrowed to its own room at once. The host joins the room as
        the user.
      - `joined` once the relay's pose for the user has come back. `ended` when the first dial
        fails, or the link has been down 20 s (`kWorldGraceS`).
      - When the room's `world_source` has the document's SHA-256, the document's world pauses
        (`pause_world`) until the user is back, and is drawn once, the room's:
        - `AriRuntime::set_world_hidden` (`RealizedScene::world_hidden`): SceneViews gathers the
          world's entity nodes each frame (`world_entity_nodes`, vehicle_view.h: each
          `vehicle_<id>` node and the entity view's layer groups) and leaves their props out of
          the main view for its draw, as `main_view:` does, and out of every view of the main
          scene (`prepare`). No node's flag or key changes, so turning it off restores exactly,
          and a vehicle promoted while hidden is never drawn. The water cuts no hulls for them.
        - `room_view::set_host_document` (set when the link's view is made, before its first
          pump, and again when arigl's gallery switches document): at each scene sync the room
          compares its `world_source` SHA-256 with the document's. The same: it realizes none of
          its scene (the relay is the scene's only writer and built it from that document). No
          `world_source` yet: no scene. That decision is made until the room first realizes its
          scene, then kept, so the room never takes a realized scene down to leave it to the
          window (which would take the window's own rig lights with it: they share names; and
          leave the room's background). A room that later comes to run the window's document
          (a relay restarted with it, or the gallery switching to it) goes on drawing its scene
          over the window's. A revision of the room's scene realizes it again, as any room's
          does (the rig-name collision below).
        - arigl's gallery re-hashes the document it switches to (`document_switched`); a room
          no longer running it unhides the world and puts the pause back as it was.
        - Throttled viewports (`refresh_hz`) draw at once when the world is hidden or shown.
        - arigl's log says how many entity nodes it hid once the room draws its own entities,
          and that they are drawn again.
      - Leaving: `room_leave` sent, the session torn down (its scene draw callback and
        `walk_controls` let go, its replica of the room removed), the pause undone, and the user
        made again in the local holon: where the relay had them when the worlds match
        (`set_local_walk_start`), else at one of the document's spawns
        (`set_local_walk_respawn`, which `local_user` takes as `at_spawn`: its old participant is
        moved to `holon::spawn_for`'s point).
      - The dial waits off the frame's thread: before the session starts, a detached thread asks
        the relay's port (`cvc::tcp_answers`, state_identity.h, up to 8 s), and the user walks
        locally meanwhile (the link says `connecting`). A relay that does not answer ends the link
        with why, and no frame waited for it. The session then dials on the frame's thread as
        before, to a relay that is there. A browser build dials at once (no socket to ask with).
    - **The relay** (holon_sync.h). `write_spawn_near`/`read_spawn_near` under
      `participants.<pid>.spawn_near`. `join_spawn` is server_pump's first placement: the hint
      when `spawn_rules::near_ok` (`spawns: near:`, default true) and the room's `world_source`
      SHA-256 match, else `spawn_for`. `holon::placed` grounds it.
    - **Tests.**
      - gtests `AriadneOneWorld.AJoinerFromTheSameWorldStartsWhereItWalked` (the same document's
        hint honoured; another document's, none, or `near: false` take the spawn point) and
        `SpawnsNearParses`.
      - `cvcgl_local_user`: a user made again stands at `set_local_walk_start`'s pose, at a spawn
        after `set_local_walk_respawn`, and where they left after neither.
      - `StateIdentity.TcpAnswersSaysWhyATargetDoesNot`.
      - ctest `arisrv_world_handover_arigl_<scheme>` (src/arisrv/tests/world_handover.ari, the
        relay's document and arigl's): walk locally, open the world link, the relay has the user
        within a metre of where they stood, the document's world pauses, its four parked
        vehicles are hidden from the pause (the log says so once the room draws the relay's),
        `relay-close` puts them back where the relay had them and the vehicles are drawn again.
      - `cvcgl_ariadne_entities` (world entity nodes): each vehicle's own node and each layer's
        group, nothing else; a vehicle followed comes in with its node.
      - `cvcgl_ariadne_views` (hidden world, 40 vehicles: 8 nodes and a layer of copies): the
        vehicles are out of a viewport and of the main view's pixels, their props are back in the
        main renderer after its draw, a view's `hide:` still holds, turning it off draws the same
        frame as before, and one promoted to its own node while hidden is not drawn.
      - `cvcgl_room_view` (host document): no scene while the room has no `world_source`; none
        when it runs the host's document, the host's background kept; the room's scene, an
        unnamed light included, when there is no host document or another one.
    - **Not yet.**
      - With the same document: the document's moving `body:` nodes, `boat` nodes and swarms are
        still drawn, still (the relay sends no live copy); the room draws no entity-layer
        overlays, and labels its entities with their names, not the document's
        `entity_labels:` style; the sea cuts no hulls for the relay's boats; a
        `track: vehicle_<id>` follows the hidden copy.
      - A room that runs another document still draws its lighting rig over the window's: the
        two rigs share light names, and leaving takes the window's rig lights with the room's.
      - A relay that takes the connection but does not answer its handshake still holds the
        frame for the dial's 8 s; so does the session's own redial (3 s) while a link is down.

### 18.12 Humanoids: a walking G1 as the avatar (humanoid@1, 2026-12-06)

Joe asked (2026-12-03) for humanoid agents that walk around, driven by a model or moved by a user
as an avatar. mujoco-characters' `mjchar walk` (0.2.0) walks the Unitree G1 on velocity commands
with a pretrained policy. libcvc evaluates the same policy in C++ (`cvc::physics::g1_walker`,
docs/MUJOCO.md "Walking", transfix/libcvc#1753), and `humanoid@1` makes it an avatar controller.

**Settled (Joe, 2026-12-04):**

- The server holon runs the full model and is authoritative.
- A relay client predicts the root kinematically by default. It may opt in to running the full
  model locally for better prediction, corrected to the server's poses. MuJoCo is deterministic
  only within one build, so a client's robot drifts across platforms and is corrected.
- With no relay, the client's own local holon (OW7e, OW7f) runs the kernel, and nothing is
  predicted.

**As built (humanoid@1).**

- **The controller.** `humanoid@1 { kernel: humanoid, version: 1, params: { max_vx, max_vy,
  max_wz, k_yaw, walk_speed, walk_policy, get_up } }`.
  - The knobs must lie within what the policy tracks: max_vx above 0 and at most 1 m/s, max_vy
    0 to 0.5 m/s, max_wz 0 to 1 rad/s, k_yaw above 0 (2 by default).
  - `walk_policy` picks the robot's walking network (2026-12-27): 0, unitree_rl_gym's, trained
    on flat ground (the default); 1, the same network trained on in MuJoCo over rough and sloped
    ground (`g1_network_rough`, docs/MUJOCO.md, "Rough ground"); 2, that one trained on to
    swing its arms as it walks (`g1_network_arms`, "Arm swing").
  - `get_up` (2026-12-27): a fallen robot gets up with the get-up network
    (`g1_network_getup`, `g1_walker_options::getup`, docs/MUJOCO.md, "Getting up") for up to
    that many seconds, then stands again where it fell as before; 0, the default, stands it
    again at once.
  - `controller_kernel_known` knows it in every build, so a client without MuJoCo takes the
    world's rules and predicts with the walker.
  - The archetype's `body` is the box nav and the other bodies see: about the G1's 1.32 m and
    35 kg.
  - `walk_speed` (what a client's walk keys ask) should be within max_vx, so that the walker's
    prediction asks what the robot does.
- **The kernel** (`avatar_world::set_humanoid`, `avatar_humanoid`, `cvc/ariadne/avatar_physics.h`).
  - Each dynamic avatar whose person is on humanoid@1 is a `g1_walker`: the Menagerie's G1 in MuJoCo, on its own MuJoCo
    ground. That ground is the world's terrain when the holon has one (a generated world's height
    field, a terrain node's body, or the room statics' height field: `terrain_of` in holon.cpp),
    else the model's floor plane raised to the feet the robot is stood on
    (`mujoco_robot_options::floor_height`), so a flat world at any height is a plane, the
    robot's best ground (docs/MUJOCO.md). A height field with holes or of more than 2048 x 2048
    samples is not taken: the floor then. A new ground (a switch, a Regenerate) rebuilds the
    robots on it, and a start off the terrain's extent is held to it.
  - It meets the world's dynamic and kinematic bodies (a vehicle's chassis, a prop, another
    avatar's box), the static ones' surfaces near it (a wall, a building's faces; not the ground
    it stands on) and the other robots in its own MuJoCo, through its contact slots
    (`avatar_humanoid::contact_slots`, the controller's `contact_slots` param, 12 by default;
    docs/MUJOCO.md "Contact with the world"): each drive puts the nearest into slots, each as its
    shape, mass and inertia, moving as it moves (another robot's links as their own geoms with
    their apparent masses, once a tick, by the robot that drives first), and what the robot's
    contacts gave each comes back as an impulse (`physics::world::add_outside_contact`, which the
    step reports as a contact, so a vehicle's plant takes it) or, for another robot, a push on
    its links over its next drive. So the coupling is two-way, body against body: a car knocks
    the robot over and goes on with the robot's share of its momentum gone, the robot pushes a
    crate along with its own hands and shins, two robots push each other, and a wall stops it at
    its face. Each slot gives back its material's restitution against the robot's (the world's
    combine rule; Jolt's max by default), at least the 4.8% the 2 ms step leaves (docs/MUJOCO.md
    "Contact with the world"). On a client, a peer's avatar (a kinematic body there, moved to the
    relay's poses) is met as the relay has it: dynamic, of the avatar's mass, not pushed; a
    peer's robot of the client's own model by its links, posed from the relay's joint blocks on
    a stand-in robot and moving as its last two blocks say (`avatar_world::set_peer_joints`).
    Any host can couple a MuJoCo robot to its world the same way
    (`physics::mujoco_world_contact`).
  - Its body in the holon's Jolt world is a proxy: a dynamic box of the robot's mass (from its model
    with its battery, 35 kg), standing 0.15 m over the feet so it does not rub the ground, set where
    the robot is at each drive, meeting nothing (`world::set_meets_moving` and `set_meets_statics`,
    off): the slots meet the world for it, and rays still find it. With `contact_slots` 0 the proxy
    meets everything: what touched it in the last step (the world's contact events, which a world
    reporting none reports from its first robot on) changed its velocity, and that change, less
    gravity's, is an impulse on the robot's torso, spread over the drive's MuJoCo steps. The water
    does not push the proxy (the robot has no swimming).
  - Its feet slide on the terrain's own friction: `avatar_humanoid::terrain_surfaces` names the
    world material of each of the terrain's cell surfaces (the holon gives them with the terrain:
    a generated world's surface classes, the statics geometry's, a terrain body's own material),
    and each MuJoCo step every collision geom of the robot takes the friction that material has
    now for the cell under it (docs/MUJOCO.md "Ground friction").
  - A drive maps the intent with mjchar's `from_intent` (`humanoid_command`): the move is turned
    into the robot's heading frame and cut to max_vx and max_vy; the turn is k_yaw times the
    wrapped error to the intent's facing, cut to max_wz.
  - The robot then takes the 2 ms MuJoCo steps the holon's time has reached: floor(k dt / 2 ms)
    after k drives, 25 every 6 ticks at 120 Hz, by `g1_walker::advance`. So the policy keeps its
    trained 2 ms step and 20 ms control period at any holon rate, and no time drifts.
  - Its energy is its motors' (docs/MUJOCO.md, "Energy", 2026-12-20). What they draw in its
    MuJoCo steps is booked into the avatar's ledger as lines of its own (`robot_motors`,
    `robot_copper`, `robot_idle`), and its power is that draw: 135 W standing, 345 W walking at
    0.8 m/s. Its battery (the reserve) pays the draw, and refills from the room's shared reserve
    as a person's does (section 18.13): the draw comes off both. A robot whose battery runs out
    stands. The controller's `charge: 0` only shows the draw.
  - With nothing asked, it stands still: the stand mode (`walk_stand`, docs/MUJOCO.md) stops the
    policy, which would otherwise march in place.
  - The run key asks its `run_speed`, its `max_vx` when left out (1 m/s). Its policy tracks
    forward speeds up to 1 m/s, so that is its fastest walk, not a run. What it draws while asked
    to run is its run line (`avatar_ledger::ran`), as a person's run is.
  - A robot that falls stands up again where it fell, since the policy cannot get up. A teleport
    or respawn (`place`) stands the robot afresh.
- **Where it runs** (`holon_config`).
  - A server holon, and so a host's local holon (OW7e's worker holon is a server-role holon),
    runs it for each avatar whose person's controller is humanoid@1: the room's person's, or a
    participant's own pick (below).
  - A client holon runs it only with `humanoid_prediction`; otherwise it predicts its avatar
    with the walker's box. That box books no energy (`avatar_kind::robot_stand_in`). The relay
    publishes the robot's draw every half second (`participants.<pid>.energy.robot`), and the
    Avatar window's Robot section shows it.
  - A client that predicts with it logs its robot's whole state (`avatar_world::save_humanoid`:
    the walker's snapshot and its drives) after each predicted step. A reconcile then takes the
    server's root without starting the stride over: the robot goes back as it was predicted at the
    server's tick, is carried rigidly to the server's root (`g1_walker::move_to`,
    `mujoco_robot::move_base`: its joints and their speeds kept, its velocity turned with it), and
    the inputs after are replayed. Before, the reconcile stood it afresh from its keyframe.
    `HolonHumanoidTest.AReconcileKeepsThePredictedRobotsGait`,
    `G1Walker.AWalkerCarriedMidStrideWalksOnAsItWas`. The joints are the client's prediction at
    that tick, not the server's block: a reconcile corrects the root, which is what it compares.
  - The robot's model is the Menagerie's `unitree_g1/scene.xml`, where `find_mujoco_menagerie`
    finds it: the host's setting (`holon_config::mujoco_menagerie`; the app property
    `kMujocoMenagerieProperty`, which the hosts' local holons take through
    `world_worker::options::mujoco_menagerie`, and which `arisrv --mujoco-menagerie DIR` sets),
    else `CVC_MUJOCO_MENAGERIE` (a web page's config `env:`), else `share/mujoco-menagerie` beside
    the program (a cvcpkg prefix with `mujoco-menagerie` installed). A holon that finds none, a
    model that does not load, or a build without MuJoCo walks the avatars as walker@1's boxes and
    says so on stderr, once per reason; nothing throws.
- **A per-person pick** (Joe, 2026-12-11: "A per-person pick", over making every avatar in the
  room a G1). The rules offer the room's person first and the G1 beside it, and each participant
  picks with the Avatar window's Body picker, which lists the world's archetypes:

  ```yaml
  world:
    avatars:
      archetypes:
        person: { body: { mass: 70, width: 0.5, height: 1.7, density: 985 },
                  controllers: [walker@2] }
        g1: { body: { mass: 35, width: 0.45, height: 1.32 }, controllers: [humanoid@1] }
    controllers:
      humanoid@1: { kernel: humanoid, version: 1, params: { max_vx: 1.0, walk_speed: 0.8 } }
  ```

  - A pick goes through the room as a vehicle archetype's does (section 18.6, OW6c): the client
    asks (`request_archetype`, `participants.<pid>.avatar.archetype`), the relay's
    `serve_archetype` rules (`holon::set_archetype`) and says so in `archetype_status`.
  - An avatar has a kind of its own in the physics world (`avatar_kind`: its body, the walker's
    jump and swimming, and its robot; `avatar_world::set_kind`), in place of the world's, which
    the room's person sets. A participant whose person is another gets its own, made again
    where it stands: a G1 among people is a robot with the G1's box, the people walker@2's boxes
    around it (`holon::apply_kinds`). Picking the room's person again gives it the world's kind
    back, a box at the robot's feet.
  - Each client takes the relay's ruling for every participant (`client_pump` ->
    `holon::take_archetype`): its own prediction runs its pick's body and controller (the
    walker's box for a G1, unless `humanoid_prediction`), and a peer's box is its pick's. A
    refusal leaves what it had.
  - `holon::avatar_body_of(pid)` and `controller_of(pid)` are a participant's own; `body()` and
    `controller()` stay the room's person's. The Avatar window, the walk keys (the G1's
    `walk_speed`), the first-person eye and `room_view`'s markers use the participant's own.
  - Two gaps closed with it: a pick of the first again after another (`""`) is now said in the
    status (it was not, so clients kept the old pick), and a relay holon built again (a new rate)
    gives a granted person pick again (a vehicle's is left as it was).
  - The relay runs MuJoCo only for the robots there are: a room of people pays nothing for it.
  - **Older peers.** A client from before the pick takes these rules as they are (it checks no
    kernel it is sent), and its own avatar is the room's person as before. It draws everyone as
    the room's person, the G1 as a box where the relay has it (its protobuf skips the joint
    field). Its Body picker lists the G1 too: picked, the relay makes it a robot, which every
    client of this build draws as one, while the older client predicts the person at the person's
    walk speed and is pulled back onto its robot at each pose: at most 0.10 m off it at 50 ms
    (a client of this build: 0.06 m; `AnOlderClientThatPicksTheG1IsPulledOntoItsRobot`).
    A client of this build on an older relay is a gap: that relay says a person pick is granted
    but keeps the room's person, so the client would predict a body the relay does not run. A
    deploy gives these rules only to a relay of this build.
- **State.** Each robot is one object, `holon::walker(pid)`, with `save()`, `restore()` and
  `digest()`, which OW7j's world snapshots can take; world traces do not record participants in
  v1. Two server holons given the same inputs end on the same robot digest and box, bit for bit.
- **Joining.** Building a robot used to parse the G1's MJCF, load its meshes and compile it
  every time: 301 ms a join on Windows, in the relay's loop, so the whole room's stream stalled
  while one participant picked the G1. `mujoco_robot` now keeps the last four models it compiled,
  by what they were built from (the MJCF's path and text, the ground in its floor's place, the
  step and energy options), and a robot built again from the same copies one (`mj_copyModel`, the
  same numbers: it walks to the bit as a fresh compile, `G1Walker.ARobotBuiltAgainCopiesItsCompiledModel`).
  The first G1 in a process still compiles it. An MJCF rewritten under its name is compiled again
  (`MujocoRobot.AnMjcfRewrittenUnderItsNameIsCompiledAgain`); the files it includes and the meshes
  are taken to stay as they were.
- **The joint block** (`cvc/ariadne/humanoid_pose.h`): for drawing, beside the root (the box's
  feet) in the pose stream.
  - It holds the pelvis's offset from the feet and its rotation, then the 29 joint angles in the
    Menagerie's (and the Unitree SDK's) order, each an int16 over its joint's range, about 9e-5
    rad a step, after the skeleton's name (`g1`): 75 bytes. Its tick is its snapshot's.
  - Clients do the forward kinematics.
  - **In the pose stream** (Joe, 2026-12-08: "Move joints to stream", over a room key of its
    own). It is an optional block in the participant's entries (`pose_entry::joints`, the wire's
    `PoseEntry.joints`, field 17), absolute rather than a difference. A relay puts it in a
    viewer's stream with the participant's first entry, with a keyframe, and when it changed and
    at least `joints_interval_ticks` (4 at 120 Hz: 30 a second) have passed since the last one it
    sent that viewer, in an entry of its own if the pose has not moved
    (`pose_stream_encoder::set_joints_interval`). `PoseSnapshot.carries` bit 1
    (`kCarriesJoints`) marks a relay that sends them.
  - An older client skips the unknown field (protobuf's rule) and reads the root as before. A
    client of this build reading an older relay gets the poses and no blocks, and draws boxes.
    The client keeps each participant's last blocks in its holon (`apply_pose_samples` ->
    `holon::apply_humanoid_pose`, an older one arriving late ignored), and `humanoid_pose`
    returns the newest where the holon does not run that robot itself.
  - **Played out** (`holon::shown_humanoid_pose`, what `room_view` draws). The blocks come
    about 30 times a second and unevenly, so a client drawing the newest moved the limbs in
    steps while the root glided. Each frame now shows the joints and pelvis eased between the
    two blocks around a server tick that runs with wall time a delay behind the newest block,
    timed as a peer's samples are (the best lead of a block's tick over its arrival, the
    measured lateness, the interval between blocks): for a peer never ahead of where its root is
    shown, for the local avatar on the blocks' own timeline. Past the newest block the joints
    carry on as the last two moved them for at most an interval (a block lost on the way), then
    hold. A gap longer than three intervals is joints that held still (the relay sends a block
    only when they changed), so they are held until an interval before the next; a shorter one is
    blocks lost on the way (two in a row happen), eased across. Measured
    (`HolonTest.AHumanoidsLimbsMoveEveryFrameBetweenItsJointBlocks`: blocks every 4 ticks, up to
    40 ms late, one snapshot in 20 lost, 60 fps): the limbs move every frame but near the
    swing's turns, with no frame's move much past the swing's own, on the true joints at a tick
    a little behind the root; drawn as they came, they held in a third or more of the frames.
  - Bytes per update, measured for one viewer (`PoseStream.TheRelaySendsAG1sJointsToItsViewers`):
    a walking G1's update entry is 13.6 bytes without a block and 91.8 with one, so the block
    adds 78 bytes about 30 times a second. Before, the block was a 103-character
    `participants.<pid>.joints` leaf written into the room tree at 30 Hz, for every client
    whatever it saw. Now it reaches only the viewers that are sent that participant's entries,
    at their area-of-interest rate, with no tree write.
- **Drawing** (`room_view`, so arigl, ariglx and the web pages alike: they are the same C++).
  - A participant with joints is drawn as the robot instead of its box: 30 boxes, each of the
    G1's links from joint to joint plus blocks for its pelvis, torso, head, hands and feet, sized
    from the Menagerie's meshes (`humanoid_bones`, `cvc/ariadne/humanoid_pose.h`). They are built
    once in the participant's look (the head, hands and feet in its visor colour) and posed each
    frame on the shown pose's feet.
  - The poses come from the G1's kinematic tree compiled into every libcvc
    (`cvc::physics::g1_body_poses`, no MuJoCo), which puts every body where MuJoCo has it to
    1.2e-15 m.
  - The joints are the holon's own robot's where it runs one (a host's local holon, a client
    that predicts with it), else the relay's blocks played out (above). A newest block 2 s behind
    the holon's clock is from before the rules changed: the box again.
- **The robot in the browser, measured** (docs/MUJOCO.md, "In a browser").
  - A 20 ms period (the policy and 10 MuJoCo steps) of the 35 kg G1 costs 1.1 ms in Chrome
    (under node, 1.3 to 1.4 times native); one robot takes 5.5% of a 60 Hz frame. MuJoCo and
    the robot add 0.97 MB brotli to arigl-web's 13.2 MB; the G1's files are 7.1 MB brotli more,
    fetched only by a page that runs the robot.
  - Wasm and native part in the first period's bits, but the walking robot stays within
    2.7e-11 m of itself over 60 s: no build makes a client miss.
  - A client in step with the relay predicts its robot exactly. One that joins as clients do now
    misses by 24.3 mm on the mean, as much as the box, because its robot walks in another phase.
    Prediction needs the robot's state sent at join first.
  - Live, arigl-web in Chrome against a local arisrv (2026-12-27, before the battery): the full
    model missed by 24.2 mm on the mean and was corrected on 1.4% of samples; the box missed by
    27.9 mm and was corrected on 19.3%.
  - So: replay for other participants' robots, prediction for a page's own, no full in-browser
    simulation.
- **In a browser** (`cvcpkg/recipes/ariglx-web`, and arigl-web's recipe the same way). A conference page draws a G1 from the relay's
  blocks without MuJoCo or the model. ariglx-web can also run the robot in a page's own holon:
  its recipe depends on `mujoco` and `mujoco-menagerie`, and the page links MuJoCo and ships the
  Menagerie's G1 (37 files, 19.7 MB) in `mujoco-menagerie/unitree_g1/` with
  `unitree_g1.preload.json`, the `preload` and `env` a page config takes to load it
  (`CVC_MUJOCO_MENAGERIE` is `{doc_dir}mujoco-menagerie`, the page's placeholder for where the
  document's files land). `CVC_ARIGLX_WEB_MUJOCO=off` builds the page without them. cvcpkg's
  wasm `mujoco` bundle carries its own miniz (`lib/mujoco/libminiz.a`) and the wasm `assimp`
  bundle has miniz built into its `zip.c`; from `mujoco` 4.0.0+cvc.5 (cy-pca/cvcpkg#672) the
  former's names are its own (`cvc_mujoco_*`), so the two link side by side. With an older
  bundle every `mz_*`/`tdefl_*`/`tinfl_*` symbol is defined twice, and letting one copy win
  would hand the other library a miniz it was not built against, so the recipe's build checks
  the installed archive and stops.
- **Drawn as a character** (`cvc/ariadne/humanoid_skin.h`). An archetype may name a skin, either
  `skin: NAME.skn` or `skin: {file: NAME.skn, texture: IMAGE.png}`. The rules' tree carries it to
  each client, and a skin taken off the archetype goes from the tree too.
  - A client draws that humanoid as the skin's one mesh in place of its boxes. Each vertex is
    carried by the robot's bodies on the same joints (linear blend skinning, as MuJoCo's own
    skins are) and coloured by the texture, else the look's body colour.
  - The file is MuJoCo's SKN, which `mjchar skin` writes (cy-pca/mujoco-characters): a rigged
    character bound to the G1. MuJoCo loads the same file as `<skin file=...>`, but drawing it
    needs no MuJoCo: the bodies come from `g1_body_poses`, as the boxes' do.
  - A client finds its own copy (`find_avatar_skin`): the name as a path, then `CVC_AVATAR_SKINS`,
    then `share/mujoco-characters/skins` under its prefixes. One it has not, or one that will not
    load or pose, draws the boxes, with one warning.
  - Tests: `HumanoidSkinTest.AnSknFileReadsBackAsWritten`,
    `HumanoidSkinTest.ASkinMovesWithTheBodiesCarryingIt` (posed as bound, every vertex where it
    was bound; bent and moved, each vertex moves rigidly with its body, a vertex half on two is
    the mean), `WorldRulesTest.AnAvatarArchetypeMayNameASkin`, and `cvcgl_room_view`'s skinned
    humanoid.
  - Not yet: the asset (the mannequin's SKN and texture in a package) and a room's archetype that
    names it.
- **Tests.**
  - `HolonHumanoidTest.AG1WalksWhereItsIntentSays`: a server holon at 120 Hz. Asked for 0.6 m/s
    east, the G1 walks 3.12 m in 5 s, 0.12 m off its line, its box on the pelvis. Asked for
    0.5 m/s north facing north, it turns to 1.581 rad (π/2 asked) and walks 2.06 m in 5 s. Its
    joint block survives the wire to 1e-4 rad.
  - `TwoServersWalkTheSameG1ToTheBit`, `AClientPredictsWithTheWalkerUnlessAsked`,
    `WithoutItsModelAHumanoidWalksAsABox`, `AnIntentIsTheWalkersCommand`,
    `TheRulesTakeHumanoid1WithinThePolicysRange`, and `HumanoidPoseTest`.
  - The stream (`pose_stream_test`): `PoseStream.TheRelaySendsAG1sJointsToItsViewers` (a G1
    in the server holon through `room_pose_relay` to a viewer's client: 30 blocks a second per
    robot, the client's copy at most one block behind), `AHumanoidsJointsRideItsEntries`,
    `AReaderWithoutTheBlockReadsThePoseAsBefore` (the block stripped, the poses identical; an
    older relay's snapshot gives poses and no joints) and `AClientTakesAHumanoidsJointsFromItsStream`.
    `HolonSyncTest.TheRoomTreeCarriesNoJointBlock`: server_pump writes none.
  - `AriadneWorldWorker.AG1WalksInTheHostsLocalHolon`: the host's local holon over a flat scene,
    the user joined through a local room as OW7f's local user is, walks the G1 at the asked
    pace, its joints the local holon's own robot's (no relay, nothing in the room tree): 3.32 m in
    5.19 s at 0.6 m/s asked, 0.18 m off its line.
  - The per-person pick: `HolonHumanoidTest.AnAvatarWorldHasARobotAmongItsBoxes` (one avatar's
    own kind is a robot; the world's robot settings leave it alone; back to the world's, a box
    at its feet), `AParticipantPicksTheG1AmongPeople` (a server holon: the picker a robot where
    it stood, the person beside it a box: in 2 s the person walks 1.96 m at 1 m/s asked, the G1
    0.82 m at 0.5 m/s), `AClientTakesItsPickAsTheServerRuled`,
    `AnOlderClientThatPicksTheG1IsPulledOntoItsRobot` (a client that never takes the ruling, as
    one from before the pick: at most 0.10 m off its robot at 50 ms, this build's 0.06 m),
    `HolonSyncTest.APickedPersonIsItsBodyOnTheRelayAndEachClient` (through the room tree to two
    clients, a relay holon built again, the first again) and
    `RoomRelayLoopbackTest.AClientPicksTheG1AmongPeople` (over gRPC and WebSocket, with a reader
    that skips the joint field as an older client does: the picker's G1 walks 1.78 m in 3 s,
    every client has its joints and no one else's but that reader, which draws the box, and
    every client shows every avatar within 0.10 m of the relay).
  - `AG1StandsOnTheFloorItIsPlacedOn` (a slab at z = 1.5), `AG1WalksOnTheRoomsTerrain` (a 1 in
    25 slope in the room's statics: 2.95 m up it in 6 s, its feet on the terrain),
    `AWallStopsAG1` (4.97 m in 8 s in the open, stopped at 1.79 m by a wall at 2 m) and
    `ACarKnocksAG1Over` (a 1200 kg block at 6 m/s throws it 2.6 m and knocks it over, and goes
    on at 4.4 m/s, where a kinematic box would have stopped it; it loses more than one robot's
    momentum because the fallen robot stands again in its way and is hit again).
    `AHostFindsTheMenagerie`, `HumanoidPoseTest.TheG1IsDrawnAsBoxesOnItsLinks`, and
    `G1Walker.ItsBodiesStandWhereTheKinematicTreeSays`.
  - cvcGL: `cvcgl_room_view` draws a peer as a G1 from its block, with its head and feet in
    place, and as its box again once the block is stale. `cvcgl_local_user` walks a G1 user in
    the host's local holon with no relay and draws it (0.94 m in 2 s on W).
  - Measured on Windows, MSVC 19.44 Release, MuJoCo 4.0.0 and the Menagerie from cvcpkg. The
    holon suites pass with it: holon_test 75, holon_sync_test 42, and AriadneWorldWorker.
- **Not yet.**
  - A skinned character (mujoco-characters' level 1) in place of the boxes.
  - The full-model prediction's correction to the server's joint block (only the root is
    corrected today).
  - A ground that is neither a height field nor flat (a mesh) is the floor at the feet.
  - A browser client predicting its G1 with the full model in the live room: arigl-web links
    MuJoCo and a page turns it on with `CVC_HUMANOID_PREDICTION` (In a browser, above), but no
    deployed page does yet.

### 18.13 The room's shared reserve: what every battery refills from (2026-12-22)

Every avatar, a person or a robot, has a battery of its own: its reserve (`reserve_max`, 30 kJ by
default), which its moving spends and a robot's motors draw on. Before this, a battery refilled
from nowhere at one rate (`power_rest`, 300 W) whatever its avatar was doing. Now it refills from
the room's shared reserve, at a rate set by what the avatar is doing.

- **The refill, by state** (`avatar_energy_policy::refill_*`, each controller's own over the
  room's). Once a tick, before the drives, each battery asks for its state's refill:

  | State | When | Default |
  |---|---|---|
  | `rest` | moving under 0.1 m/s across the ground | 400 W |
  | `walk` | up to 5% past its controller's walk_speed | 300 W |
  | `run` | faster than that | 100 W |
  | `exhausted` | the battery ran out and has not refilled `recover_fraction` (a quarter) since | 300 W |

  The state comes from the body's velocity before the drive, not the intent, so a client's
  replay after a reconcile reads the same state the server did. A robot (humanoid@1) is the
  exception: its speed is its last command's, as the walker kept it. Its pelvis surges past its
  walk speed within each stride, and only the relay runs one (a client's stand-in asks no
  refill), so there is no replay to agree with. A document's `power_rest: W`
  still reads, as every state's rate (each `refill_*` the same map leaves out).
- **The shared reserve** (`avatar_shared_policy`; `world: avatars: shared_reserve:`). It holds
  up to `capacity`, starts at `start` and regains `regen` of its own. Each tick it regains its
  regen, then grants each battery what it asked while it holds that much. When it holds less, each
  gets the same share of what it asked. What a battery could not hold (it was full) goes straight
  back, so a room standing about draws nothing. Off (`enabled: false`), each battery refills from
  nowhere at its state's rate. Its books balance to the joule: `level = start + regenerated -
  spilled - given - lent + corrections` (`avatar_shared_reserve::residual`). Each battery's
  ledger keeps its own (`refilled`, `overflow`; what it drew is `refilled - overflow`).
- **The defaults, for an average room of several people** (4 to 8, mostly standing and talking,
  sometimes walking, now and then a run):

  | Key | Default | Why |
  |---|---|---|
  | `capacity` | 600 kJ | twenty full batteries |
  | `start` | 600 kJ | a room opens full |
  | `regen` | 1500 W | five people walking at 2 m/s (275 W each) forever |
  | `refill_rest` | 400 W | an empty battery is back in 75 s standing (100 s before) |
  | `refill_walk` | 300 W | as before: a walk at 2 m/s keeps its battery full, and an empty one walks at 2.09 m/s |
  | `refill_run` | 100 W | a full battery runs 30 s at 4 m/s (37.5 s before) |
  | `refill_exhausted` | 300 W | as before: an empty `rest` avatar slows to 2.09 m/s, an empty `stop` one waits 25 s for a quarter |

  What they come to (a 70 kg person, the default walker@2):
  - Standing about, a room draws nothing: every battery is full, and what it is granted goes back.
  - Five people walking without a break draw what it regains. Six draw 148 W more, and empty it
    in 68 minutes.
  - Eight people running until empty and resting until full, over and over, draw some 2.5 kW
    between them (33 kJ each per 105 s). That empties it in about ten minutes. After that each
    gets an eighth of 1.5 kW, about 190 W, and slows to the walk that buys.
  - A G1 under the same defaults: see docs/MUJOCO.md, "Energy".
- **An admin changes it live.** Every key is in the room's rules, so `server.rules` (section 3,
  ARISRV_IDENTITY.md ID3) changes it while the room runs, as it does the rest. Examples:
  `avatars: { shared_reserve: { regen: 3000 } }`,
  `avatars: { policy: { energy: { refill_run: 0 } } }` (no refill while running),
  `controllers: { humanoid@1: { policy: { energy: { reserve_max: 120000 } } } }`.
  A new capacity keeps the level (cut to fit); turning it on fills it to `start`.
- **On the wire** (`room_rules.h`, `room_avatar.h`). The policy section carries the refills and
  the shared reserve's policy (and `power_rest`, the walking refill, for a client from before
  it). The relay publishes the reserve's level and the share its last refill gave under
  `conf.rooms.<room>.avatars.shared_reserve`, when the share changes or the level moves by half a
  percent. A client predicting its own avatar follows it (`avatar_world::set_shared_follower`):
  its refills get the relay's share of what they ask, so its prediction refills as the relay's
  does. A client from before this predicts every state at `power_rest`, and the relay's
  published battery corrects it as before.
- **The Avatar window** shows the battery and its refill now ("300 W walking, from the room's
  reserve"), the room's reserve as a bar with what it regains, what the batteries ask and the
  share they get, and in the ledger what the battery drew from the room.
- **Tests.**
  - `AvatarWorldSharedReserve.*` (holon_test.cpp): the refill by state, a full battery that
    returns its grant, a short reserve shared evenly, the books balancing to the joule.
  - `HolonEnergyTest.TheClientRefillsAsTheRelaysSharedReserveDoes`: a client's prediction
    follows the relay's share.
  - `WorldRulesTest.TheSharedReserveAndRefillsAreRules`, `RoomAvatarTest.*`, and
    `arisrv_rules` (`e2_the_shared_reserve_and_refills_by_state`: an admin changes them live).

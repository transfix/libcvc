# Fleets and night: the swarm as world vehicles, and lights after dark

Status: plan (2026-11-18). Nothing here is built yet. Phase ids: **FL** (fleets) and **NL** (night
lighting). Neither is used by another roadmap.

## 0. The ask

Joe, 2026-11-18, on transfix/libcvc#1358 (nav_city_swarm and nav_city_drive as Ariadne documents):

- Rework it so a swarm is the world's vehicles, not a runtime of its own.
- Add city lights, vehicle headlights and proper nighttime.
- Converge with the scenes the world runtime runs, locally and on a server (ARIADNE_WORLDS.md: L0
  to L4, and WD3's vehicles on the relay).

## 1. Where things stand

**#1358's swarm is a second vehicle runtime.**
- `type: nav_swarm` runs `cvc::ariadne::SceneSwarm` ([scene_swarm.h](../../inc/cvc/ariadne/scene_swarm.h)).
  It has its own `sim_world`, its own `plant_host` physics world and its own `sim_thread`.
- `type: swarm_layer` nodes draw it as about ten merged meshes for 800 vehicles:
  - LOD rungs, welded and decimated, chosen by on-screen size;
  - flags, goals, trails, belief walls, minimap markers;
  - a follow node.
- It is fast. On the reference laptop the documents beat the C++ programs:
  - swarm: 35 to 45 fps, against 9 to 17;
  - drive: 37 to 55 fps, against 19 to 29.
- But it lives outside the world:
  - its vehicles are not in the scene's physics world;
  - they are not entities, so they take no intents;
  - the relay does not send them, and the gym cannot step them;
  - a light cannot be attached to one of them.

**World vehicles are the world's entities**
([world_vehicles.h](../../inc/cvc/ariadne/world_vehicles.h), ARIADNE_WORLDS.md §14).
- Each entity has an identity (name, team, two colours), a controller (`nav@1`, `none`,
  `external`) and intents. Its plant (`jolt`, `dynamic`, `dynamic4w`, `kinematic`,
  `dynamicboat`) runs in the scene's one physics world.
- They run in every runtime:
  - drawn in arigl;
  - headless in ari, arix and `AriApp`;
  - in the gym (`WorldGym`);
  - on the relay (WD3): a server document's world runs headless, and its vehicles reach clients as
    `conf.rooms.<room>.entities` plus pose-stream entries (`~e<id>`, at most 30 Hz each), played
    out by `entity_playout` and drawn as box looks by `room_view`.
- Since #1339 and #1340 they steer around one another and can sense under fog (`vehicles.sense`).

**What world vehicles lack for a fleet of hundreds:**

| Gap | Today |
|---|---|
| Drawing | One scene node per entity (`sync_vehicle_markers`), all rebuilt when the revision moves (each spawn). The C++ demos measured per-vehicle actors falling over at about 63. |
| State | `publish_entities` writes about 25 keys per entity per publish: about 20,000 writes for 800. |
| Belief | One navigator per plant, one belief: shared only. The demos' grouped and private planes are missing. |
| Spawning | One at a time through `vehicles.spawn.*`. No layout (one edge to the other), no count. |
| Goals | `nav@1` wanders, or `set_goal` per entity. No rally points, and no colour by team. |
| Policy | `nav@1`'s default is the **built-in** biased net (`policy_library.h`); trained weights only by URI and hash, entity by entity. The demos (and #1358) default to the **published trained** CoefMLP (`coef_mlp::default_weights_path`), and fall back to the built-in net silently: on the reference laptop both did, because the build's install prefix had no weights. |
| Navigator metric | A world vehicle's navigator plans with its own vehicle's size and limits. The demos plan with the trainer's vehicle (`city_scene`'s rr, d_hat, vmax at 0.05 units a metre), the metric the trained CoefMLP learned in. |
| Threading | The navigator ticks on the frame's thread inside `SceneWorld::follow`. The swarm's ran on a `sim_thread` worker. |
| Relay | Every entity goes to every viewer at 30 Hz, each with its own identity entry. The client draws the box, never the model. |

**Lights.** Free `kind: spot` lights exist, and each casts a shadow map (`LightNode`,
`StridedShadowBaker`). Limits today:
- One baker for every shadow light, with one resolution and one re-bake interval.
- `shadows: { focus }` re-aims every light's map at the camera's sphere. That is right for a sun,
  wrong for a lamp.
- No per-light shadow switch: only `kind: fill` (a 90° cone) casts none.
- No attenuation, so a lamp lights the whole city.
- No way in the DSL to attach a light to a node, although `LightNode` already follows its parent.
- Every shadow light is a sampler in every lit shader: 16 units in WebGL2 (`make_stage_rig`
  already dropped two spots for this).
- On the relay, WD1 publishes the document's lights and a rig's knobs (`scene.env.lights`).

## 2. Design

### 2.1 Fleets: many entities, one declaration (FL1)

A fleet is a named `world: vehicles: start:` entry (settled: the start list grows, no new
block). An entry with `fleet:` is laid out, coloured, grouped into teams and published as one:

```yaml
world:
  vehicles:
    archetypes:
      humvee: { vehicle: humvee, controllers: [nav@1, none, external],
                lights: { headlights: { cone: 30, range: 60, intensity: 1.2 } } }   # NL4
    start:
      - fleet: city                 # a state name: the fleet's keys are vehicles.fleets.city.*
        archetype: humvee
        count: 800                  # up to 4096 for a fleet (256 for an unnamed entry)
        plant: kinematic            # jolt | dynamic[:preset] | dynamic4w[:preset] | kinematic;
                                    # a list cycles over the vehicles; per team: { 0: jolt, ... }
        controller: nav@1
        policy: trained             # trained | builtin | { uri, path, sha256 } | { data: <entry> }
        metric: policy              # trained (the trainer's vehicle) | vehicle (each plant's own)
                                    # | policy (follows the policy, the default)
        sense: fog                  # known | fog
        belief: grouped             # shared | grouped (max(2, n/64)) | private
        spawn: opposed              # opposed | scattered | points (world: spawns:)
        seed: 7
        rally: { count: 16, assign: latitude }   # teams; goals held at the team's rally point
        colors: hsv                 # each team's colour, the entity's identity colour
        keys: summary               # summary (a fleet's default) | all: per-entity keys
```

- **An entry without `fleet:` is what it was:** `count:` vehicles (at most 256) spawned one by
  one, named `name 1`, `name 2`, ..., each with its own free point and wandering goal. A fleet's
  vehicles are named `<fleet> 1`, `<fleet> 2`, ..., unless `name:` says otherwise.
- **Laid out together.** The fleet is placed as a whole once the world's grid exists, from its
  `seed:`: `opposed` starts in the west 30 % and goals in the east 30 % (as the demos'
  `scatter_free`), `scattered` both anywhere free, `points` the world's spawn points. Teams come
  from the goals' latitude (`assign: latitude`, SceneSwarm's `assign_targets`), each team's rally
  point the goal nearest its band's centre; every vehicle's goal is held at its team's point (no
  wander).
- **Each vehicle is still an entity.** It has an id, an identity (team = its rally point, its
  colour), intents, a body in the physics world, and the gym's observation. Everything that works
  on entities works on a fleet's.
- **The plant.** Any plant world vehicles run, in the scene's one physics world, so a Jolt fleet
  collides with the city's buildings and terrain (the data node's `body: {}`), unlike #1358, whose
  `plant_host` drove Jolt vehicles on a flat ground of its own.
  - `jolt` is the drive's default (60 Humvees at their real size and limits). `kinematic` is the
    swarm's: hundreds of physics vehicles do not keep up with the clock, as FL0 will measure.
  - A list cycles over the vehicles, and a map gives each team its plant, so one fleet can mix
    Humvees on Jolt with bicycles.
  - `vehicles.fleets.<name>.plant` switches it live, as `nav_plant.vehicle` does today: the
    vehicles keep their poses and start at rest on the new plant.
- **The policy: trained or not, and which weights.**
  - `trained` (the default) is the published trained CoefMLP, downloaded by default: the
    `grl-snam-weights` package (`cvcpkg://cvc/grl-snam-weights`, its
    `share/grl-snam-weights/coef_sdf.cvcnav`) through the data store, checked against the
    registry's sha256 and cached by hash, so later runs read the cache. It is looked for in this
    order (settled, D8):
    1. `$CVC_NAV_WEIGHTS`, when set: a local override;
    2. a copy installed in the prefix (`coef_mlp::default_weights_path`'s `share/cvc/nav`, or the
       package installed beside libcvc);
    3. the download, when the host's network allows `https://cvcpkg.org` (the document lists `net`
       as an optional requirement, as the city's package does);
    4. none found: the built-in net, said so (below).
  - `builtin` is `coef_mlp::default_biased()`, the constant (1, 3, 4) basin.
  - Other weights by URI: `policy: { uri, path, sha256 }`. The URI is another cvcpkg package
    (`cvcpkg://ORG/NAME[@VERSION]`), an https URL, or a file beside the document; `path` names the
    `.cvcnav` inside an archive or package; `sha256` pins it. `policy: { data: <entry> }` names a
    `data:` entry, so the document's own `data:` block can declare the weights. Each is fetched,
    checked and cached like the city.
  - The fleet's choice goes through `policy_library`, so weights named twice load once. A team or a
    single entity may name another, through the entity spec's `policy` / `policy_sha256`, which
    already exist. That is the nav lab's arms on one city.
  - `vehicles.fleets.<name>.policy` switches it live through `sim_world::set_policy`, with no
    rebuild.
  - **Without the weights, it falls back visibly** (settled, D8). The built-in net drives, and the
    run says so:
    - `stats.policy` names what drives: `trained (cvcpkg://cvc/grl-snam-weights@1.0.0+cvc.1,
      sha256:...)`, `builtin`, or `builtin: no trained weights (<why>: not installed, the network
      off, the download failed)`;
    - one warning goes to the host's log;
    - the swarm panel's status line shows it.

    While a download is under way the fleet drives on the built-in net, and it switches to the
    trained weights live (`set_policy`) once they arrive.
- **The metric** (settled, D9). `trained` plans with the trainer's vehicle, at the metric the
  weights learned in, as the demos do. `vehicle` plans with each plant's own size and limits
  (`nav_plant_options::plan_with_vehicle`), as world vehicles do today. The default (`policy`)
  follows the policy: `trained` with trained weights (and while they are on their way, so their
  arrival does not make the navigator again), `vehicle` with the built-in net. `metric:` overrides
  it (FL1c).
- **The navigator per fleet.** A fleet's entities share one `sim_world`, built with the fleet's
  belief mode (`sim_world::belief_mode`, which #1358's `SceneSwarm` already drives). Fog coverage
  and sensed walls come from the existing `WorldVehicles::belief`, extended per plane.
- **Rally points are keys.** `vehicles.fleets.<name>.rally.<t>.{x,y,color}`. Writing one calls
  `set_goal` for its team, which is how the minimap's drag already works.
  A change of `vehicles.fleets.<name>.restart.request` or `reseed.request` lays the fleet out
  again (the same seed, or the next).
- **Summary publishing.** `vehicles.fleets.<name>.*` holds count, placed, arrived, teams, seed and
  status (FL1a; tick, planes and bounds to come); `vehicles.fleets.names` lists the fleets.
  Per-entity keys are written only for `keys: all`, the entities `vehicles.watch` names (the
  followed or selected one), and entities with an intent. A view reads
  poses through a lock-free snapshot (`WorldVehicles::poses(fleet)`), never through state.
- **Threading (D3).** A drawn host steps its scene world, its physics and its fleets' navigators,
  off the render thread, as the swarm's `sim_thread` did. Built (2026-11-22) as OW7's first part:
  the world runs in a local server-role holon on a thread of its own (`world_worker`, arigl
  `--world-thread`), its clock tick for tick behind the host's, the same steps in the same order.
  It is opt-in for drawn hosts only; the gym, ari test and the relay stay synchronous and
  bit-for-bit. ARIADNE_WORLDS §18.2 has how it is built.
- **What moves out of #1358.**
  - `SceneSwarm`'s pieces (city rasterization, targets by latitude, colours, belief coverage) move
    into fleets.
  - `nav_swarm` and `SceneSwarm` go away.
  - `sim_thread::post` and data nodes' `tint: satellite` stay.
  - The city is the scene's world (`world: data` on the data node). The fleet takes its grid from
    `SceneWorld::grid` at the demos' resolution, with `cell:` derived from `grid:`.

### 2.2 Drawing entities at scale (FL2)

`swarm_layer` becomes **`entity_layer`**, a node that draws one part of a set of entities:

```yaml
- node: city_bodies
  type: entity_layer
  of: { fleet: city }          # or { archetype: humvee } | { team: 3 } | all
  layer: bodies                # bodies flags goals trails path belief dots targets follow headlights
  lod: { near_cap: 10, px: [24, 8, 3] }
```

- **Instanced by archetype.** One merged mesh per archetype per layer, with the LOD rungs from
  #1358 (welded decimation, size floors, culling). An empty rung or an unchanged slot is not
  re-sent.
- **Promotion.** At most K entities (the followed or selected one, then the nearest; `promote: K`)
  are drawn as full per-entity nodes by today's `vehicle_view`. Those get wheels posed by their
  plant, labels, and attached lights (NL4). An entity is demoted as it recedes, with hysteresis.
  Below a threshold (32 entities) every entity is promoted, so `world_lab.ari` looks as it does
  today.
- **The same view on a client of the relay.** The client's entity table (`room_entities` and
  `entity_playout`) feeds the same layers. A server-hosted fleet then draws like a local one, and
  its model looks come from the same cache (WD3's "a model look drawn on the client").
- **As built, first part (2026-11-22; Joe: "make sure this works in the local and server side
  holon").** `cvc::gl::ariadne::entity_view` (`entity_view.h`) is the view of a set of entities,
  whatever feeds it: `set_entities` (who each is: archetype, fleet, team, colours, look and size)
  when they change, `promote` from the camera and the ids followed, then `pose` and `draw` each
  frame. Two feeds: a scene's own world (`update_entity_view`, each frame in `tick_scene`: the
  world's vehicles, posed by the physics binding's group of their chassis bodies,
  `physics_scene_binding::bind_group`, between steps, whether the frame steps the world or a local
  holon on a worker does, D3), and a relay's entities on a client (`room_view::update_entities`:
  the entities section's identities, posed where the client's `entity_playout` shows them, the
  vehicle the client drives promoted). The `bodies` layer only: one mesh per archetype and rung (a
  fitted model's four from #1358's rungs, `decimate_mesh` now shared in `mesh_lod.h`; a box look's
  one; a parted look's, #1471, its chassis with its wheels at rest in a tyre's dark at every rung,
  each colour decimated on its own), posed in 3-D with their normals, culled on the frustum's sides (not its near and far: the
  renderer fits those to what it draws, and an unposed rung is a point). `sync_vehicle_markers`
  draws only the promoted, adding and removing them as they change. With no `entity_layer`, an
  implicit one over every entity (node `entities`, `room_entities` on a client). Test:
  `cvcgl_ariadne_entities` (the implicit layer, follow, keep, the threshold, `of:`, the worker,
  the room, a parted look). Measured on arigl, 200 kinematic at 3.6x with `--world-thread`, alternating runs:
  8 ms a frame against 61 (`threshold: 100000`, each its own node).
- **As built, second part (2026-12-04, FL3's first PR).** The marks: `flags`, `trails`, `path`,
  `dots`, `goals` and `targets` layers, each one mesh over the entities the bodies layers take
  (every member is posed now, promoted or not), or over the fleets' rally points the scene's feed
  gives (`entity_view::set_goals`: each fleet's points on the ground, in their teams' colours,
  remade when one moves). Test: `cvcgl_ariadne_entities`' overlays. Not yet: `belief` (FL3's
  second PR, from the fleet navigator's planes), `headlights` (NL4), `of: { fleet }` on a client
  (the room's identities carry no fleet). `follow` is not needed: a camera tracks the promoted
  `vehicle_<id>` node.

### 2.3 Lights after dark (NL1 to NL5)

**Per light (NL1).** The `lights:` entries gain:

```yaml
lights:
  - light: lamp_12
    kind: spot
    attach: post_12            # or the light is a child of a node in nodes:
    target: [0, 0, -1]         # relative to the attachment when attached
    cone: 55
    softness: 0.3              # the cone's edge (VTK's spot exponent)
    range: 25                  # metres to nothing (VTK attenuation)
    color: { kelvin: 2700 }    # or [r, g, b]
    shadows: auto              # true | false | auto (the budget decides)
    shadow_resolution: 1024
```

- `shadows: { focus }` applies to directional lights only. A spot's map covers its own cone.
- **Per-light baking.** A light re-bakes only when it moved or a caster inside its frustum moved.
  A street lamp's map is baked once; a headlight's every frame its vehicle moves.
- WD1's wire (`scene.env.lights`) carries the new keys, so a server world's lamps reach clients.

**A shadow budget (NL2).** `shadows: { max_lights: N, pick: nearest | brightest }`.
- Each frame the N most important `auto` lights get maps, with hysteresis; the rest light
  unshadowed.
- N is checked against the texture units left after a scene's own textures (16 in WebGL2;
  `CVCGL_TEXTURE_UNITS=16` tests it natively).

**Many lamps: a lamp field (NL3).** Hundreds of street lamps cannot each be a VTK light, because
every light is evaluated for every fragment.
- `lamps:` declares them as data:
  - a list;
  - a dataset layer (a city bundle's street lights, when one has them);
  - or generated along a world's roads, as `spawns.suggest` samples them today.
- Receivers get a shader injection, the way the cloud deck adds its shade:
  - lamp positions, colours and ranges in a texture, binned on a 2-D grid over the city;
  - each fragment loops over its cell's lamps only;
  - no shadows.
- The nearest few lamps are also real spot lights through the budget, so the lamps by the camera
  cast shadows.
- Lamp heads use an `emissive:` material.

**Headlights (NL4).** An archetype's `lights:` (headlights, tail lights) apply to every entity of
it.
- A promoted entity gets real spots attached to its chassis, shadowed within the budget.
- An instanced entity adds its headlights to the lamp field each frame, from the pose snapshot,
  unshadowed. Optionally it paints a light pool on the ground.
- On the relay the archetype carries its lights, so clients add them to the entities they draw.

**Night (NL5).** `scene: sky: { time: 22.5, moon: {...}, exposure: ... }`.
- The rig's sun becomes a sun or moon by the time of day, and ambient, environment and the
  background follow curves.
- The cloud deck, water and weather already read the key light, so they darken with it.
- The world clock can drive a day-night cycle.
- **Its clock (Joe, 2026-11-24).** A document sets the cycle (its length, the time it starts
  at), and can instead set it against the system clock, so the time of day is the local wall
  clock's. A client connected to a server uses the server's time, never its own: the time of day
  follows the relay's clock as the client counts it. ARIADNE_WORLDS.md OW5q already draws a
  client's scene at the relay's time (`shown_clock`, from `show_relay_seas`), so the cycle reads
  that clock where a client draws, and a relay set against its system clock publishes that time.
- A server world publishes the time of day as a section with an activation tick (WD2's
  discipline), so every client agrees.
- The nav city documents get a Night switch.

**Optional (NL6).** Lit building windows at night (a shader on a city's buildings), light-pool
decals, bloom.

### 2.4 Convergence with local and server-hosted scenes

| | Local (arigl) | Headless (ari, gym) | Relay (arisrv --doc) |
|---|---|---|---|
| Fleet | entities in the scene world | the same, synchronous | the server document's world runs it |
| Identity | keys (summary) | keys / `WorldEntities` | **fleet section**: archetype, count, team colours, id range; per-entity overrides only (FL4) |
| Poses | snapshot to the entity view | `observe()` | **fleet pose packets**: batched, quantized, by area of interest (S7's spatial interest) (FL4) |
| Drawing | entity_layer, promotion | none | the client's entity view, the same layers |
| Lights | NL1 to NL5 | none (no GL) | lights, lamps and time of day as world sections |

At 30 Hz, 800 entities would be 24,000 pose entries a second per client. FL4 batches them per
fleet, quantizes them, and sends only what a viewer's area of interest holds.

## 3. Phases

| Phase | What | Needs | Size |
|---|---|---|---|
| **FL0** | **Done** (2026-11-19; §3.1). `AriadneWorldGym.FleetBench` (`CVC_FLEET_BENCH=1`) times kinematic fleets of 100, 400 and 800 (map known and fog) and Jolt fleets of 60, 120 and 240, headless. Two fixes from it: `WorldVehicles::entities()` found kinematic overlaps pair by pair (quadratic; now a grid, linear), and the navigators get the app's pool. D3 decided by the numbers: yes. | — | S |
| **FL1a** | **Done** (2026-11-19). Fleets as named `start:` entries: `fleet:`, up to 4096 vehicles, `spawn:` (opposed, scattered, points), `seed:`, `rally: { count, assign: latitude }` (teams, hsv colours, goals held), `colors:`, `keys:` (summary, all). Laid out once the grid exists (linear: a hashed separation check); rally keys move a team; `restart.request` and `reseed.request`; `vehicles.watch`; `WorldVehicles::fleets`, `rally`, `move_rally`, `restart_fleet`; `entity_info::fleet` and `rally`. Tests: `AFleetIsANamedStartEntry`, `AFleetIsLaidOutInTeamsAtRallyPoints`, `AFleetWithoutRallyPointsHoldsItsOwnGoals`; the bench's `[fleet doc]` rows (§3.1). Left for FL1: sense, belief and policy per fleet, plant lists, the metric, `poses(fleet)`, the gym's fleet. | FL0 | M |
| **FL1b** | **Done** (2026-11-20). A navigator per fleet (one per plant, `<plant>/<fleet>`): `sense:` (known, fog; the world's by default) and `belief:` (shared; grouped, max(2, n / 64) planes by team; private, one per vehicle), both switched by their keys, which make the navigator again with its vehicles at rest where they are; `.planes`. `policy:` `trained` (`$CVC_NAV_WEIGHTS`, an installed copy, else `cvcpkg://cvc/grl-snam-weights` through the data store), `builtin`, a `.cvcnav`, `{ uri, path, sha256 }` or `{ data: <entry> }`; `.policy` switches it live (`set_policy` / `reset_policy`), `.drives` says what drives, and the visible fallback (the built-in net, its reason in `.drives` and once in the host's log). `policy_library::get_bytes`. A fleet refuses `controller: pose`. Test: `AFleetHasANavigatorAndAPolicyOfItsOwn`. Left for FL1: plant lists and per-team plants, the metric (D9), `poses(fleet)` and the gym's fleet; D3 goes with ARIADNE_WORLDS §18 (below). | FL1a | M |
| **FL1c** | **Done** (2026-11-20). A fleet's `plant:` is one plant, a list its vehicles cycle over, or each team's (`{ 0: jolt }`; a team not named on the archetype's), all floating or none, each plant a navigator of the fleet's own; `.plant` switches them live (`fleet_plants::text`: `jolt, kinematic`, `kinematic, 0: jolt`), its vehicles at rest where they are, and a bad one is said in `vehicles.status`. The metric (D9): `metric:` `trained` (the trainer's vehicle, `training_scene`'s rr, d_hat and vmax at the hosts' tick, and the plants' `plan_with_vehicle` off), `vehicle`, or `policy` (the default: trained while weights drive or are on their way, so their arrival does not make the navigator again; vehicle on the built-in net, a fallback's included); `.metric` switches it, `.plans` says which, and a change makes the navigators again. `plants()` reports each fleet's own bicycle. Tests: `AFleetHasPlantsAndAMetric`, `AFleetIsANamedStartEntry`'s plants and metric. Left for FL1: `poses(fleet)`, the summary's tick and bounds, and the gym's fleet. | FL1b | M |
| **FL1d** | **Done** (2026-11-20). `WorldVehicles::poses(fleet)`: a fleet's placed vehicles (`fleet_poses`: ids, chassis centres, headings, speeds, teams, their box and the tick) made each publish and swapped in whole (`std::atomic_store`, as `sim_thread`'s snapshot), read from any thread without a lock; the summary's `.tick` and `.bounds`. The gym's fleets: `gym_options::fleets` (`fleets=` in pycvc) names the document's fleets each reset lays out from their seed plus the reset's, their vehicles the agents (`WorldVehicles::starts`). Tests: `AFleetsPosesAreASnapshot` (a reader thread while it steps), `AriadneWorldGym.AFleetIsTheGymsAgents`. With FL1a-FL1d, FL1 is done but D3 (OW7's local holon; its first part built 2026-11-22, §4). FleetBench re-measured at 120 Hz on 2026-11-21 (§3.1). | FL1c | M |
| **FL1** | **Fleets in `WorldVehicles`.** Named `world: vehicles: start:` entries (`fleet:`; count, archetype, controller, sense, belief per fleet navigator, spawn layout, seed, rally points as teams and colours, goals held), summary publishing, `poses(fleet)`, fleet restart and reseed. Its plant: any world plant, Jolt included, a list or per team, switched live. Its policy: `trained` (downloads `cvcpkg://cvc/grl-snam-weights` unless installed or overridden), `builtin`, or other weights by cvcpkg package, URL, file or `data:` entry, per team or entity, switched live; the visible fallback; the metric following the policy. The gym spawns a fleet. Tests: `ariadne_scene_world_test` fleets (build, step, rally move, restart, belief modes, a Jolt fleet against a building, a mixed fleet, each policy choice, the download and the visible missing-weights fallback); a gym fleet episode. | L2, #1339, #1340 | L |
| **FL2** | **Started** (2026-11-22, first part: the `bodies` layer, promotion and the threshold, in both holons; second part 2026-12-04: the marks, flags to targets; §2.2). **The entity view.** `entity_layer` (bodies with LOD rungs, flags, goals, trails, path, belief, dots, targets, follow) over world vehicles; promotion of K entities to `vehicle_view` nodes; the threshold. #1358's `swarm_layer` code moves here. Test: `cvcgl_ariadne_entities`. | FL1 | M |
| **FL3** | **Started** (2026-12-04). **The nav city documents on fleets**, in three PRs. (1) FL2's marks (above), `vehicles.pick.at` / `.id` (the nearest vehicle to a map point: a minimap click follows it), and `scene: world: { thread: true }` (a document asks for its world on a worker, as `--world-thread`). (2) nav_city_swarm/drive on fleets in the scene's one world (ARIADNE_WORLDS §18): Austin a data world with a fallback world, the fleet controls and minimap components (drag a rally point; click to follow), the belief walls, and the perf gate. A first measurement (800 vehicles on Austin, fog, grouped belief, a loaded box): the navigator's tick 23-52 ms with `collide: true` and 8 m cells, 14-19 ms with nav's soft separation alone and 16 m cells, so the swarm takes those and its world on a worker. (3) nav_fog_ghost on fleets (an arena, a stale map's phantom walls, routes over the belief, its sensor and plan layers), then `nav_swarm`, `SceneSwarm`, `swarm_layer` and the swarm components removed. Perf gate: at least #1358's numbers on the reference laptop. | FL2 | M |
| **FL4** | **Fleets on the relay.** A fleet identity section, batched quantized fleet pose packets, an area of interest for entities, and the client's entity view with model looks. `traffic.ari` becomes a fleet. Test: a relay room with 800 entities, bytes per client. | FL2, WD3 | L |
| **NL1** | **Lights in the DSL.** `shadows:`, `range`, `softness`, `kelvin`, `attach:` or lights as node children, per-light resolution; focus for directional lights only; per-light dirtiness. The world's wire carries them. Tests: a lamp and a headlight offscreen, 16 texture units. | — | M |
| **NL2** | **The shadow budget.** `max_lights`, `pick`, hysteresis, texture-unit accounting. | NL1 | S |
| **NL3** | **The lamp field.** `lamps:` (list, dataset layer, along roads); receivers' shader injection with a 2-D binned lamp texture; emissive lamp heads; the nearest promoted to real shadowed spots (NL2). | NL1, NL2 | L |
| **NL4** | **Headlights.** An archetype's `lights:`: real attached spots on promoted entities, lamp-field entries for instanced ones, optional ground pools; carried by the relay's archetype. | FL2, NL1 to NL3 | M |
| **NL5** | **Night.** `sky:` time of day, sun and moon, ambient and background curves, exposure; the cloud, water and weather read it; a day-night cycle on the world clock, or set against the system clock; a connected client on the server's time; the time of day as a server world section; the nav city documents' Night switch. | NL1 | M |
| NL6 | Lit windows, light-pool decals, bloom. | NL3, NL5 | M |

### 3.1 FL0's numbers

Headless, an open 400 m square, `nav@1` driving every vehicle, on the reference laptop.
Re-measured at OW1's 120 Hz clock (2026-11-22, the median of three runs, after the tick fixes
below). A tick is now 7/120 s of world time, seven physics steps, so at the demos' 3.6x a tick must
take under 16.2 ms. The last column is FL0's first measurement, at 100 Hz: a 0.06 s tick of six
steps.

| Fleet | Tick | Physics | Publishing keys | The rest | Speed it keeps | At 100 Hz |
|---|---|---|---|---|---|---|
| 100 kinematic | 3.4 ms | 0.4 | 1.4 | 1.7 | 17x | 3.7 ms, 16x |
| 400 kinematic | 14.6 ms | 1.6 | 6.2 | 6.8 | 4.0x | 15.8 ms, 3.8x |
| 800 kinematic | 30.3 ms | 3.3 | 12.7 | 14.3 | 1.9x | 32.2 ms, 1.9x |
| 800 kinematic, fog | 37.1 ms | 3.4 | 12.8 | 20.1 | 1.6x | 39.2 ms, 1.5x |
| 60 Jolt | 10.3 ms | 7.6 | 0.9 | 1.6 | 5.6x | 9.4 ms, 6.4x |
| 120 Jolt | 23.0 ms | 19.1 | 2.5 | 1.7 | 2.5x | 20.6 ms, 2.9x |
| 240 Jolt | 50.4 ms | 42.0 | 4.0 | 4.2 | 1.2x | 47.8 ms, 1.3x |

The rest is the navigator, the per-step vehicle hooks and the gym's own observation. Before the
overlap fix, 800 kinematic vehicles took 42 ms a tick and the rest was 26 ms. #1358's swarm held 800
under fog at 3.6x.

What 120 Hz changed:
- **A tick has seven physics steps, not six, and a step costs about what it did.** Jolt's step is
  1.1, 2.7 and 6.0 ms at 60, 120 and 240 vehicles, against 1.1, 2.6 and 7.1 at 100 Hz. So a tick
  costs more, mostly in physics, and a fleet keeps a little less speed. The tick is also 3 %
  shorter in world time (58.3 ms, not 60).
- **The comparison isn't only the clock.** These runs are two days later, after FL1b to FL1d and
  the tick fixes (below), and the machine's load varies from day to day: Jolt, which the fixes
  don't touch, measured 12 to 13 % faster here than on 2026-11-21. Only runs alternated with each
  other compare code with code (below).
- **400 kinematic vehicles keep 3.6x again** (14.6 ms against 16.2; 17.0 on 2026-11-21, before the
  fixes). 60 Jolt do, easily.

What follows:
- **Publishing is the largest cost of a kinematic fleet:** about 16 µs per vehicle per tick for its
  25 keys. FL1's summary publishing removes it (below).
- **Jolt costs about 0.13 to 0.18 ms per vehicle per tick** (0.11 to 0.18 at 100 Hz), in the
  physics step itself. About 60 keep up at 3.6x, as the C++ drive's default assumed. More need a
  slower world, or fewer on Jolt in a mixed fleet.
- **D3: an asynchronous fleet is needed in drawn hosts.** At 3.6x a fleet ticks 62 times a wall
  second, so even 60 Jolt vehicles (10.3 ms a tick) take nearly two thirds of a core, and 800
  kinematic ones all of it. On the frame's thread that is the frame rate. A drawn host steps its
  scene world (its physics and its navigators) off the frame's thread, the frame reading its poses
  lock-free (`poses(fleet)`), as #1358's swarm did with `sim_thread`. Headless hosts, the gym and
  the relay stay synchronous and bit-for-bit. Built 2026-11-22 (§4, D3). On arigl with 200
  kinematic vehicles at 3.6x, alternating runs, it takes 8 ms off a frame (58.3 ms against
  66.4), the world at 3.6x both ways. The rest is drawing them: 200 vehicles are FL2's problem
  well before 800 are physics'. FL2's first part (§2.2) draws them at scale: 200 take 8 ms a frame
  (2.4 of it the frame's own, 5.4 to 6.6 drawing) against 61 with each its own node, and 800 take
  8 ms of drawing, where they took seconds; their world, at 16 to 18 ms a frame waiting on the
  worker, is then the cost.
- Under fog, sensing adds 6 to 7 ms at 800.

**FL1a's numbers** (the bench's `[fleet doc]` rows): a fleet declared in the document, 16 rally
points, an opposed layout, on the built-in net, a tick's seven steps through the runtime
(`step_world`), same machine. Re-measured at 120 Hz with FleetBench above; FL1a's own, at 100 Hz
with six steps a tick, are in brackets.

| Fleet | Load and layout | Tick, `keys: all` | Tick, `keys: summary` | One publish, all / summary | Reseed and a tick, all / summary |
|---|---|---|---|---|---|
| 800 kinematic | 13 ms (48) | 29.4 ms, 2.0x (31.4, 1.9x) | 9.5 ms, 6.1x (11.4, 5.3x) | 14.7 / 0.23 ms (14.6 / 0.12) | 39 / 19 ms |
| 2000 kinematic | 26 ms (250) | 83.0 ms, 0.7x (83.5) | 32.7 ms, 1.8x (35.6, 1.7x) | 36.4 / 0.64 ms (36.4 / 0.35) | 122 / 73 ms |

- **Summary publishing takes 800 kinematic vehicles well past the demos' 3.6x** on the stepping
  thread (9.5 ms against 16.2), and 2000 keep 1.8x. It also makes each tick faster beyond the
  publish itself, since the state tree stays small, and the physics stats with it (below).
- **Loading a fleet is linear now, and faster than at FL1a** (fixed 2026-11-21).
  - Placing each kinematic vehicle recomputed its fleet's per-vehicle kinematics over every
    entity, which is quadratic (since #1235). FL1b made each of those lookups build the fleet's
    key string, which doubled the load to 88 ms at 800 and 500 at 2000. Removing vehicles did the
    same, so a reseed took about twice the load.
  - Now the kinematics are made once, before the fleet's navigator next steps (only its step reads
    them), and the fleets are searched without building strings.
  - Alternating with the code before the fix, on a busier day, a load took 105 to 117 ms at 800
    and 640 to 755 at 2000 before it, 20 and 40 after; a reseed with summary keys 228 ms and
    1.6 s before, 28 and 118 after.
- **A tick is faster than FL1a's again, the seventh step included** (fixed 2026-11-22). At 2000
  vehicles with summary keys it had measured 43.9 ms against FL1a's 35.6, 23 %, more than the
  seventh step's physics accounts for.
  - Each phase timed, with FL1a's code (six steps a tick) and this one run alternately: 35.5 and
    40.5 ms, so 14 %. The rest was the busier day.
  - A step is more than its physics: it also counts the step's contacts and moves the kinematic
    boxes, at 2000 vehicles about half the physics again. At FL1a's costs a step, the seventh is
    2.3 ms of the 5.0.
  - Counting a step's contacts looked up every vehicle (a map of their chassis) before it read the
    contacts, and the lookups cost more since FL1b: 0.52 ms a step at FL1a, 0.69 after. A
    kinematic fleet's boxes meet nothing, so there were none to count. The navigator's tick took
    0.9 ms more (the same lookups in its loops), and FL1d's pose snapshot 0.25.
  - Now a step with no contacts that count looks nothing up, and `physics.stats.vehicles` gives a
    summary fleet's quiet vehicles one line, as `entities.summary` does, not a line each, built
    every tick (3.3 ms at 2000).
  - Alternating with the code before: 31.8 ms at 2000 (40.5 before) and 9.5 at 800 (12.4).
    FL1a's were 35.5 and 10.9.
- **A placed vehicle keeps its fleet and its index in that fleet's navigator** (2026-11-22). A
  tick at 2000 vehicles with summary keys looked a vehicle's fleet up 28,000 times, 14 a vehicle,
  each a search of the fleets by the key's parts (about twice FL1a's plain find), and searched the
  navigator's ids for its index about as often. The fleet is now set and cleared with the
  vehicle's navigator id, and the index is kept until an agent comes or goes. Timed in one process,
  on a machine busy enough that a whole tick's A/B was lost in its noise: a search took 124 to
  141 ns and the kept fleet 3 to 6 ns; an index 102 to 122 ns, and kept 5 to 8 ns. Debug builds
  check both against a search.

**Order.** FL0, FL1, FL2, then FL3, which completes #1358's rework. NL1 and NL2 can run beside
FL1 and FL2. NL3 and NL4 come after FL2, and NL5 any time after NL1. FL4 goes with WD3's next
part.

## 4. Open decisions

- **D1. #1358.** Hold it (draft) and land FL1 to FL3 as its rework, or merge it now and replace
  `nav_swarm` in FL3. Either way, `sim_thread::post` and `tint: satellite` can land on their own
  first.
- **D2. Fleet identity on the wire.** A fleet section with per-entity overrides, against an
  identity entry per entity.
- **D3. Decided by FL0 (§3.1):** a drawn host steps its scene world (physics and navigators) on a
  worker, with the frame reading poses lock-free; headless hosts, the gym and the relay stay
  synchronous. **With ARIADNE_WORLDS §18 (one world, the holon is the world; OW1-OW7, 2026-11-19)**
  the worker is the local server-role holon's: a drawn host runs its world in a holon of its own
  (§18.2, "Local is the same"), and the frame reads that holon's poses. So D3 is built with OW7's
  local holon, not as a second stepping thread, and `poses(fleet)` feeds the holon's entity
  playout (OW5). Fleets need nothing else from §18: they live in `WorldVehicles`, which OW2 puts in
  the holon's world at 120 Hz (OW1's 7-quanta tick is `steps_per_tick` here), OW4's movers reach
  each fleet's navigator as foreign agents, and once OW3 lands a vehicle a participant drives is
  to count as keyed in summary publishing. FleetBench's numbers were re-measured at 120 Hz
  after OW1 (§3.1). **Built, first part (2026-11-22; Joe chose "as OW7's first part"):** a holon
  has no thread of its own (it steps on whichever thread calls `advance()`), so the worker is
  `world_worker`'s: it owns the local holon, attaches the scene's world, and advances the holon's
  lockstep clock one quantum at a time behind the host's. The world is deferred: its steps write
  no key, and the frame publishes them (`SceneWorld::publish_due`) under the world's lock, which
  it holds from its start to its end, so every frame-side reader (vehicle markers, wheels,
  water, boats, a restart) needs no change. The frame draws from the pose tracker the worker
  captures into; `poses(fleet)` is not read by a drawn host yet. arigl `--world-thread` runs it.
  ARIADNE_WORLDS §18.2 has the rest and what is not done.
- **D4. A fleet's per-entity keys by default:** `summary` or `all`.
- **D5. Where Austin's lamps come from:** the bundle (does it carry street lights?), generated along
  roads, or OSM later.
- **D6. Time of day:** a scene key a client may override, or the server's world section only.
  Partly settled (Joe, 2026-11-24): a client connected to a server uses the server's time; a
  document may set its cycle against the system clock. Still open: whether a connected client
  may override it locally (a preview, say).
- **D7. The shadow budget's default N:** desktop against WebGL2.
- **D8. Settled (Joe, 2026-11-18).** Without the trained weights the fleet falls back to the
  built-in net, visibly. `trained` downloads `cvcpkg://cvc/grl-snam-weights` by default, and a
  fleet can name another cvcpkg package or a URL instead.
- **D9. Settled (Joe, 2026-11-18).** The navigator's metric follows the policy: the trainer's
  vehicle with trained weights, each plant's own with the built-in net; `metric:` overrides.

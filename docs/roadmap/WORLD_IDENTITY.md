# World identity: one hash, the same world everywhere (WI1–WI7)

Status: design, revision 1 (2026-12-04). **WI1 approved by the owner 2026-12-05 and in progress; the F1 fix
(`theme` in the relay's `world_on`) started as its own small PR.** §10's questions are still open; WI1 uses the
defaults proposed there. Nothing else here is built. It extends
[`GENERATED-WORLD-ROADMAP.md`](GENERATED-WORLD-ROADMAP.md) G5 (the replicated world descriptor: "clients generate
locally; only the descriptor crosses the wire") and [`ARIADNE_WORLDS.md`](ARIADNE_WORLDS.md) §18.8 (GB1's bundle
content hash; GB5's still-open "the dataset's hash and revision in `world_on`, so a client checks the world it made
against the relay's"). WI3 is GB5 part 2, done through this identity.

## 0. What is asked

The owner, 2026-12-04, asking for world families and a hash that identifies each world for a training suite on
generated worlds: the hash must be "an intrinsic part of the terrain lab component", not of any one application's
demos, so that "if terrain of a given hash is loaded into a server one world holon, or a local one world holon, or
just in the basic terrain lab, … it resolves to the exact same terrain wherever it is loaded. Any client using that
hash should produce the same world." It is a general change, applied to GRL-SNAM as well.

So:
1. **A world's identity**: a canonical spec (the generator, its version, every parameter, the seed, the inputs it
   reads) and a hash of it. Any client given the hash, native or wasm, on any platform, in the terrain lab, a local
   one-world holon or a relay's, produces the same world.
2. **Resolve** a hash back to its spec, and **verify** what was built: a content digest of the generated world that
   every client can compute and compare.
3. **Families**: declared parameter ranges and a seed range that expand to world hashes, with split lists and a
   sealed test set (opened once per campaign).
4. **Trainers that take many worlds**, recording the world hashes in every history and checkpoint.
5. **Applied** in GRL-SNAM (its trainers, demos and scrub pages record and load worlds by hash), and available to
   any downstream application through the same library calls.

Items 1–3 are general libcvc: nothing in them knows about navigation or any one application.

## 1. What exists

| Piece | Where | What it gives | What it lacks for an identity |
|---|---|---|---|
| The generator | `cvc::world::generate_world(app, params, library)`, `inc/cvc/world/generated_world.h` | "A pure function of the params and the library" (the header), checked in one binary by `WorldGenerated.DeterministicAndTerrainIsTheRelief` | no spec, no id; output across compilers, libms and wasm not checked (§4) |
| The params | `generated_world_params` (seed, `half_m`, trees, rocks, buildings, `tree_gen`, `amp_m`, `water_level_m`, preset, ontology, `cell_m`, `max_terrain_n`, `raster_n`, `waterline_sliver_m`, terrain, city, `terrain_file`, edge, theme) | everything the generator reads, besides the library | presets rewrite some fields (`apply_world_preset`); the Ariadne node applies them first, `generate_world` callers may not, so the same struct can mean two worlds |
| The node's signature | `generated_world_signature` (`src/cvc/ariadne/scene_generated_world.cpp`) | a string the node and `follow_generated` compare to skip a no-op rebuild | leaves out `cell_m`, `max_terrain_n`, `raster_n` and `waterline_sliver_m`; prints doubles with `std::to_string` (six decimals, and the C locale's decimal point) |
| The descriptor on the wire | `room_world_on.generated` = `{node, params}` (`room_scene.h`); GB5 part 1's `GeneratedWorldRelay` and `server.regenerate` (#1527) | a joined lab and every replica make the relay's world from its params | no id or digest, so no client knows whether its world is the relay's (GB5 part 2) |
| The bundle | city bundle version 2 (GB1, #1385): `world.json`, `terrain.f32`, `terrain_surfaces.u16`, a glb per item, `props.json`, `streets.json`, `ground.png`; `city_bundle_hash` (SHA-256 over every file's SHA-256, by name, `world.json` left out); `generator: {name, version, seed, params}` | a content address for a written world; "written, read back and written again gives the same bytes and hash" (one platform) | the hash leaves out the generator and its params, and covers Assimp's glb and the PNG encoder's bytes, so it moves with those libraries; `generator.version` is libcvc's version string; writing it takes 1.6 s and 30 MB for a 1.2 km world, too heavy as a per-client check |
| A grid check | GRL-SNAM#209's `grid_fingerprint` and `world_check`, field by field | found that wasm and native libcvc rasterize the same generated world differently in 365 of 251,001 cells (0.15%) | lives in one application; covers only the nav grid |
| The gym | `WorldGym` `regenerate` (`inc/cvc/ariadne/world_gym.h`) | a generated world per reset seed | no id in the observation or the log |
| Hashing | `cvc::sha256_hex` (`inc/cvc/state/state_blob_store.h`) | SHA-256, hex | no streaming form; the world bundle's `sha256_of` and `jstr`/`jnum` helpers and `net_engine.cpp`'s base32 are file-local |

**Found while designing: places where one set of params already makes two worlds.** Each is fixed by WI1 or WI3.

| # | Where | What happens |
|---|---|---|
| F1 | `room_world_on` (`room_scene.cpp` write, read and `same_params`) | **`theme` is not carried.** A client following `terrain_lab.ari` (`theme: coastal_town`) rebuilds the relay's world without its theme; themed buildings and props collide, so the client's physics differs from the relay's |
| F2 | `world.seed` key; WorldGym's `regenerate_world(double(seed))`; pycvc's dict | the seed travels as a double: seeds above 2⁵³ change (the relay's own form keeps an exact u64 string) |
| F3 | `resolve_generated_world_file` | `terrain_file` becomes the host's absolute path before generating, so the params, and a bundle's `generator.params`, differ by host |
| F4 | `generated_world_library` (node), `terrain_lab.cpp`, `cars.py` | three different search orders for the building library; when none loads, the city is procedural massing, silently; the library is not in the params |
| F5 | presets | the node applies the preset then the document's overrides; `terrain_lab.cpp` and pycvc do not apply it at start, so the same struct gives amp 36 in one host and 90 in another |
| F6 | Randomize | the node draws the next seed `% 100000`; `terrain_lab.cpp` uses the full 64-bit step and an `int` seed field |
| F7 | `generated_world_signature` | the rebuild check leaves out four fields and prints doubles to six decimals |
| F8 | themes | a theme's catalog asset that is not installed is dropped, so a host without it builds a different world |

## 2. Three things: the spec, the id and the digest

| | What it is | Computed from | Answers |
|---|---|---|---|
| **spec** | what to build: the generator, its output version, every effective parameter, the seed, and the inputs it reads, by content | the caller | "what world is this?" |
| **id** | SHA-256 of the spec's canonical bytes | the spec alone, no generation | "is it the same world?" before building it |
| **digest** | SHA-256 over the built world's layers, in a fixed binary order | the generated world | "did I build it right?" after building it |

The id names a world; the digest proves a client made it. Two clients with the same id must get the same digest;
that is the guarantee this plan builds (§4) and every CI lane checks (WI2).

### 2.1 The spec

```json
{"format": "cvc.world_spec/1",
 "generator": {"name": "generated_world", "version": 1},
 "seed": 7,
 "params": {"amp_m": 25, "buildings": 160, "cell_m": 5, "city": "districts", "edge": "wall", "half_m": 500,
            "max_terrain_n": 2049, "ontology": "merged_default", "preset": "standard", "raster_n": 385,
            "rocks": 40, "terrain": "fbm", "theme": "", "tree_gen": 5, "trees": 200, "water_level_m": -4,
            "waterline_sliver_m": 0.5},
 "inputs": {"building_library": {"sha256": "…", "uri": "…/buildings.glb"},
            "terrain_file": null,
            "theme_assets": []}}
```

- **Effective parameters, all of them.** The spec holds the values the generator used, after a preset and a
  document's overrides; generating from a spec never applies a preset again. A field at its default is still
  written, so a later change of default cannot change what an old id means.
- **The generator's output version** is an integer, not libcvc's version: it changes exactly when some spec's world
  changes (§5).
- **Enums by name** (`preset`, `ontology`, `edge`), so a reordered enum cannot change an id; `half_m` after its
  clamp to 50 m; the seed as an exact unsigned 64-bit integer (never through a double; F2).
- **Inputs by content.** Anything read from outside the params (the building library, a DEM's `.npy`, a theme's
  catalog assets) is named by its SHA-256, with a URI as a hint for where to find it. A path is not part of the
  identity (F3). A missing or different
  input fails the build by name; it never falls back to another world (today a missing library gives procedural
  buildings, a different world under the same params: F4, F8).
- **Other generators** (a registered terrain or city generator, a data world such as the Austin bundle) use the
  same envelope: their own name, version, params and inputs. A data world's spec is its bundle's content hash.

### 2.2 Canonical bytes

The id is computed over bytes, so the bytes have one form:
- UTF-8 JSON, no whitespace, object keys sorted by code point, no duplicate keys;
- integers as integers; **every real parameter as a decimal with at most six fractional digits**, held as an integer
  count of millionths and written by integer arithmetic (no trailing zeros, no exponent, `-0` as `0`); NaN and
  infinities refused. The generator receives `millionths / 1e6`, a correctly rounded division, so every platform
  starts from the same double. This is on purpose: libcvc's float printing differs by platform today (floating
  `std::to_chars` is missing in libc++ on Emscripten and older macOS, and `format_double` and
  `input_trace_json.cpp`'s `number` fall back to `%.15g`–`%.17g`), and a spec's bytes must not;
- unknown fields refused at the version that does not know them; missing fields filled from the version's defaults
  before hashing (a spec is always complete);
- no locale anywhere in reading or writing.

**The id** is the lowercase hex SHA-256 of those bytes (64 characters, the form `city_bundle_hash` already uses).
A display form is its first 12 characters. A reader takes either, and the short form is checked against the
registry for ambiguity.

### 2.3 The digest

`world_digest(world)` hashes each layer's bytes in a fixed little-endian form, then the layers' names and digests
(as WI1 builds it, `inc/cvc/world/world_spec.h`):

| Layer | Bytes |
|---|---|
| terrain | the height field's rows, cols, origin and spacing, its samples (float32) and its cell surfaces (uint16) |
| raster | the material raster's rows, cols and extent; class, risk, hard, occupancy, height and layer owner |
| streets | the street network: each node (x, y as float64, degree) and segment (ends, width, arterial, class) |
| buildings | the buildings' mesh (points as float64, triangles), how many, archetypes or massing |
| roads | the roads' surface mesh |
| props | the trees' and rocks' meshes at full detail: props, foliage, needles |
| models | a theme's assets by name and each placed copy (asset, position, yaw, scale) |
| water | the water level, the edge, the waterline slivers |

An application may add its own layers on top (a navigation grid at a stated cell size, as GRL-SNAM#209
fingerprints it); they are reported beside the world's digest, never folded into it, so the identity stays the
terrain lab's and not any one consumer's.

- The per-layer digests are kept, so a mismatch says which layer differs (as #209's check did, field by field).
- Colours, the props' and the terrain's render LOD, and the painted ground are not hashed: they are what a renderer
  draws, and a renderer's change is not a world change. The full-detail meshes are hashed, because physics and
  navigation read them (`geometry()`).
- `world_digest` runs on the generated world in memory, in milliseconds; it does not write a bundle. A written
  bundle records the spec, the id and the digest in `world.json` beside its own content hash, so a bundle and a
  regenerated world can be compared without re-reading the bundle's meshes.

## 3. Resolving an id

An id cannot be inverted; it is resolved through something that holds the spec, and always checked:

1. **An embedded spec.** Whatever carries an id can carry its spec (the relay's `world_on`, a bundle's
   `world.json`, a history header, a split manifest). `resolve` re-hashes it and refuses one that does not match.
2. **A registry.** `world_registry` maps ids to specs: an in-memory store owned by the app (no process statics),
   filled from JSON-lines files (`worlds.jsonl`, one canonical spec a line), from the state tree
   (`worlds.<id>.spec`), and from every spec the app has resolved or generated.
3. **A family and an index.** A family's member is computed, not stored (§7).

`resolve` then fetches the inputs by their SHA-256 (a local content store, the URI hint, or cvcpkg). A world that
cannot be resolved, or whose input is missing, is an error with its reason, not a different world.

## 4. The same bits on every platform (WI2)

### 4.1 What is guaranteed

| Level | Claim | How it is held |
|---|---|---|
| **Spec** | the same spec gives the same id, everywhere | canonical bytes are integer and string work only (§2.2); a golden list of ids in WI1's test |
| **Build** | one binary given one spec makes the same digest every time, at any thread count | today's same-process tests, extended to the digest |
| **Platform** | every supported platform makes the same digest from the same spec | WI2's changes, held by the cross-platform golden test on every CI lane |

A generator version is **portable** once its goldens pass on every lane (§10, Q3 lists them). Until WI2 lands, the
relay check (§6) reports a digest that differs from the relay's as `differs`, with its layers, and does not treat
it as an error.

### 4.2 Why the output differs across platforms today

Read at `fa6498ce4`. The world's own comment in `src/cvc/CMakeLists.txt` already says that cross-platform byte
goldens are "intentionally NOT asserted"; GRL-SNAM#209 measured the result: 0.15% of the generated city's cells differ
between wasm and native. Three separate causes, each enough on its own:

1. **Ties in the road queue, by standard library.** `generate_roads` grows the street network from a
   `std::priority_queue<Cand>` ordered by `t` alone (`roads.cpp` `CandCmp`). Ties happen on every run: each district
   centre pushes four arms at `t = 0`, and a node's two perpendicular branches push the same `t`. libstdc++ and MSVC
   take the right child on a tie, libc++ (macOS, Emscripten) the left. Every later draw comes from a sequential
   counter, so the whole network diverges. Perfect math would not fix this.
2. **libm.** About 80 calls on the output path use functions that are not correctly rounded (`sin`, `cos`, `atan`,
   `atan2`, `exp`, `log`, `pow`, `hypot`), and they differ in the last bit between glibc, Apple's libm, MSVC's and
   Emscripten's (glibc also picks FMA variants by CPU at run time). They are in the district layout
   (`generated_world.cpp`: urbanity, site choice, lot yaws, massing, the build order's Gumbel keys, prop yaws, the
   shore), the trees (`lsys/forest.cpp`, `lsys/interp.cpp`), the scatter, the roads (`roads.cpp`'s grid angle and
   slope steering), the lots (`sites.cpp`), the road mesh, the grade, the archetype stamp, and the slope classes
   (`terrain_source.cpp`'s `atan`, compared with 18°, 30° and 42°). The fbm terrain heights themselves use none.
3. **FMA contraction on ARM.** Half the files on the path are not in the no-contraction list
   (`generated_world.cpp`, `road_grade.cpp`, `water_bodies.cpp`, `terrain_lod.cpp`, `surface.cpp`,
   `building_archetypes.cpp`, `world_theme.cpp`, `world_geometry.cpp`, `world_bundle.cpp`, `lsys/forest.cpp`,
   `lsys/emit.cpp`, `lsys/parse.cpp`, `algo/distance_transform.cpp`, `geometry/height_field.cpp`), and inline header
   math (`rng.h`'s `uni`, `grid.h`'s `world_x`) compiles into the caller. x86-64, wasm and MSVC do not contract;
   Apple clang and GCC on aarch64 do.

Smaller ones: lsys recipes and bundle params are parsed with `strtod`/`stod` under the C locale's `LC_NUMERIC`;
`gnoise2` hashes with signed overflow (undefined); a `long` index is 32 bits on Windows and wasm; non-finite
float-to-int conversions differ by CPU.

Not a cause: the hashed RNG is integer-only and exact; OpenMP loops write disjoint rows with no reduction, so the
thread count does not matter; no `<random>`, no `long double`, no fast-math.

### 4.3 The changes

| # | Change | Size |
|---|---|---|
| D1 | **A total order in the road queue**: `Cand` gains a push sequence number, compared after `t` | ~10 lines; changes every network once |
| D2 | **No libm on the output path.** Use `cvc::algo::det` (`inc/cvc/algo/det_math.h`: libm-free `sin`, `cos`, `sincos`, `atan`, `atan2`, `exp`, `log`, `pow`, `hypot`, …, built without contraction, already used by physics and the ocean), and remove calls where cheaper: `sqrt(x² + y²)` for `hypot`, slope classes against precomputed `tan²` thresholds instead of `atan`, a lot's unit vector carried instead of `atan2` then `cos`/`sin`, constant tables for ring and pad angles; `nrand` and the lsys expression functions through `algo::det` | M |
| D3 | **No contraction anywhere on the path**: the explicit file list becomes `world/*.cpp`, `lsys/*.cpp`, `algo/*.cpp` and `geometry/height_field.cpp`; a configure-time guard, like today's `<random>` guard, refuses `std::sin`/`cos`/`exp`/`log`/`pow`/`atan*`/`hypot`/`tanh` in `world/` and `lsys/` | ~20 lines of CMake |
| D4 | **Locale-free parsing** (`std::from_chars` where it exists, a classic-locale stream elsewhere) in lsys and the bundle | small |
| D5 | **Hygiene**: unsigned hashing in `gnoise2`, `int64_t` for the index, `static_assert(std::numeric_limits<double>::is_iec559)` and `FLT_EVAL_METHOD == 0`, non-finite values checked before conversion | small |
| D6 | **The cross-platform golden test** (below) | one CI job, and a lane decision |

D1–D3 change the output of every spec once, which is what the generator version (§5) is for: they land together as
`generated_world` version 2, with the goldens recorded then.

### 4.4 The golden test

- `world_identity_golden_test` holds a list of small specs (160–300 m, each generator path: fbm and a DEM, districts
  and none, every preset, every edge, a theme, with and without a small committed building library) and, for each,
  its id and its per-layer digests, in `src/cvc/tests/data/world_identity_golden.json`.
- It runs in every lane that runs ctest: Linux x86-64 (gcc), Windows x64 (MSVC), macOS arm64 (clang), and under node
  in a wasm job built like today's `physics-wasm` (which already replays a native trace in wasm and checks a state
  hash after every step). macOS runs on push only today; world PRs need the `macos` label or a pull-request lane
  for this test (§10, Q3). There is no Linux arm64 lane.
- A digest that moves without a version bump fails. Re-recording the goldens is a single command, and the PR that
  does it says why in §5's changelog.
- What the test cannot cover: a platform without a lane. A client on one still checks its digest against the relay's
  (§6), so a difference is seen where it happens.

## 5. The generator's version, and what an old id means

- **One integer per generator**, `generated_world` starting at 1, declared beside the generator and written into
  every spec it makes.
- **It changes exactly when output changes.** The golden test (WI2) holds, for a fixed list of specs, each one's id
  and digest. A change that moves any digest fails CI until the version is bumped and the goldens re-recorded in
  the same PR, with a line in this document's changelog saying what changed. A change that moves no digest (a
  refactor, a speed-up) keeps the version.
- **A build makes one version per generator.** An id of another version still resolves to its spec, and the build
  says it cannot make that world ("generated_world version 1; this build makes version 2"). Such a world is still
  reachable by its bytes: a bundle written by a build that could make it, fetched by content address (GB5's other
  half). Keeping old generators alive inside new builds is not planned (§10, Q2).
- Renderer-only changes (materials, LOD, the ground texture's look) are not output in this sense: they do not move
  a layer in §2.3.

## 6. Where it lives, and every context that uses it

**The library** (WI1), GL-free so it builds for wasm:
- `inc/cvc/world/world_spec.h`, `src/cvc/world/world_spec.cpp`: `world_spec`, `canonical_bytes`, `world_id`,
  `spec_of(params, inputs)` (effective params in, spec out), `params_of(spec)`, `world_registry` (owned by the app,
  in an app slot as the building libraries are; no process statics), `resolve`.
- `world_digest(const generated_world &)` returning the digest and the per-layer digests, beside
  `generated_world_bundle`.
- `generate_world(app, const world_spec &, registry)`: fetches the inputs by content, never applies a preset, and
  stamps the world with its spec, id and digest.
- `kGeneratedWorldVersion` beside `generated_world_params`.
- The JSON writing helpers and base32 move out of their files' anonymous namespaces so the spec, the bundle and the
  net engine share them; `sha256_hex` gains a streaming form for the digest.

**Every context** reads and writes the same three keys, `world.spec`, `world.id` and `world.digest`:

| Context | Today | With this plan |
|---|---|---|
| The terrain lab (`terrain_lab.ari`, cvcGL's `generated_world` node; the headless runtime) | params keys; Regenerate, Randomize | the node publishes `world.spec`, `world.id` (short form in the panel, with copy) and `world.digest` when a world is taken; **writing `world.id`** (the panel's "load world" field, or a document's `world: { id: … }`) resolves the spec and regenerates. The rebuild check compares ids, not `generated_world_signature` (F7) |
| A local one-world holon (`SceneWorld`) | `generated_params`, `follow_generated` | `SceneWorld::world_spec(node)` / `world_id(node)` / `world_digest(node)`; `scene.world.id` and `.digest` from `publish_worlds`, so a document, the gym and the nav lab read them the same way |
| A server one-world holon and its clients | `world_on.generated = {node, params}`; clients regenerate from params | `room_generated_world` carries the spec (theme included, F1), the id and the relay's digest; `world_replica::pump` and `GeneratedWorldRelay::follow` regenerate from the spec, compare digests, and publish `world.verify` = `same` / `differs: <layers>` / `pending`; `server.regenerate` answers with the new id. This is GB5 part 2 |
| `WorldGym` | `regenerate_world(double(seed))` | `reset(seed)` makes the spec from the gym's params and the seed (an exact u64, F2), and the observation and the episode log carry the id |
| The bundle | `generator {name, version: libcvc's, seed, params}` | `world.json` gains `spec`, `id` and `digest`; `generator.version` becomes the output version; the content hash is unchanged |
| `cvc-cli` | — | `cvc terrain hash SPEC.json` (prints the id), `cvc terrain resolve ID [--registry worlds.jsonl]` (prints the spec), `cvc terrain verify ID [--digest D]` (or a spec file) (generates, prints the digest and per-layer digests, exits 1 on a mismatch), modelled on `cvc trace verify`; WI4 adds `family`, `split`, `seal` and `open`. The logic is in `world_spec.h` |
| pycvc | `generate_world(dict)` with its own parser, no presets, the seed through a double | `pycvc.world_spec(dict)`, `world_id`, `resolve_world`, `generate_world(spec)`, `generated_world.digest()`; the dict goes through the C++ canonicalizer; `cars.py` and `WorldGym.reset` carry the id |

Randomize draws the next seed the same way everywhere (F6): one function in the library, the full 64-bit step.

## 7. Families, splits and sealed sets (WI4)

**A family** is a generator, a base spec, declared ranges and a seed range:

```json
{"format": "cvc.world_family/1",
 "generator": {"name": "generated_world", "version": 1},
 "base": {"half_m": 500, "preset": 0, "city": "districts", "...": "every parameter not ranged"},
 "ranges": {"amp_m": {"step": [10, 60, 5]},
            "buildings": {"int": [30, 300]},
            "preset": {"choice": [0, 3]}},
 "seeds": [1, 99999],
 "inputs": {"building_library": {"sha256": "...", "uri": "cvcpkg://scene-austin-south/buildings.glb"}}}
```

- **Its id** is the SHA-256 of its canonical bytes, as for a world.
- **Member `i`** (an index in the seed range) is a world spec: each ranged parameter is drawn from the hashed RNG
  keyed on (family id, i, parameter name), with integer arithmetic only (`step: [lo, hi, s]` gives
  `lo + s·k` for an integer `k`, computed once in double from exact decimal steps), and the seed is `i`. So a family
  and an index resolve to a world id with no registry, on any platform.
- **Expansion** is `world_family::member(i) → world_spec`; `cvc terrain family F.json --range A..B` lists ids.

**A split** names which members play which role:

```json
{"format": "cvc.world_split/1", "family": "<family id>",
 "roles": {"train": [[1, 99999]], "validation": [[100000, 109999]], "test": "sealed:<sha256>"}}
```

- Train and validation are index ranges (or explicit world ids, for worlds outside a family such as a data world).
- **A sealed test set** is a manifest (a list of world ids, and for each the pairs or episodes it holds) whose
  SHA-256 is committed in the split and in the campaign's preregistration, and whose content lives outside the
  repository that trains on it.
- `cvc terrain seal MANIFEST --store DIR` writes it into a sealed store and prints the digest;
  `cvc terrain open DIGEST --store DIR --campaign NAME` returns it and appends a line (campaign, time, user, host) to
  the store's open log. A second open for the same campaign is refused unless `--again` is given, and the log says so.
  Custody of a campaign's sealed store stays with whoever runs the campaign; libcvc gives the tool, not the store.
- Held out by world and by family, never by episode: a split can hold a whole family out (its `test` lists members
  of a family not named in `train`).

**libcvc's own families** ([NAV_RUN_COLLECTIONS.md §6.1](NAV_RUN_COLLECTIONS.md#61-wf1-the-families-in-libcvc-by-name),
WF1) are the files in `src/cvc/world/families/`, compiled into the library and found by name, never on disk (F4):
`world_family_named("town")`, and `cvc:town` wherever a family is taken (`cvc terrain family cvc:town`, a split's
`family`, pycvc's family functions). `cvc terrain families` lists them. `world_family_test` pins each name to its id,
its file's bytes and some members' ids (`src/cvc/tests/world_family_golden.h`), so a name never changes family; a
changed family is a new name.

libcvc ships families, not splits: a split is a campaign's choice, and its sealed manifest lives with the campaign.
A new split takes one convention: **train 1–99,999, validation 100,000–199,999, test from 200,000 up**, the test
role sealed by the campaign. (Families made before it, such as `open` … `shore` with seeds 1–99,999, keep the splits
their programs made.)

## 8. Trainers that take many worlds (WI5, WI6)

- **libcvc `coef_trainer`** (WI5). `train_config` gains a world list: world ids, or a split and a role. Each batch
  draws its world from the list by the run's seed; scenes are built once per world and cached by id. The history
  header (`cvc.nav.coef_train_history/v1`) records the family id, the split id, the role and the ids it trained on;
  every checkpoint records the training split's id; held-out evaluations record the ids they ran. pycvc exposes the
  history and checkpoint fields `nav_train_coef_mlp` hides today.
- **GRL-SNAM** (WI6, public). `grl-snam train --worlds SPLIT.json --role train`; the SDF of each world cached by its
  id; `arms-eval` and `learn-report` record the ids of every pair they score; the scrub pages show a world's short id
  and check it with `verify` (the world check of GRL-SNAM#209 becomes a digest comparison).
- **Any other application** uses the same three calls: `resolve` an id, `generate_world(spec)`, `world_digest`.

## 9. Phases

| # | What | Where | Size | Needs |
|---|---|---|---|---|
| WI1 | **The identity:** `world_spec` (canonical JSON, effective params, enums by name, an exact seed, inputs by content), `world_id`, `world_registry`, `world_digest` with per-layer digests, `generate_world(spec)`, one Randomize rule (`next_world_seed`); `cvc terrain hash`, `resolve` and `verify` (logic in the library); pycvc `world_spec`, `world_id`, `generate_world_from_spec`, `digest()`. Fixes F2–F5 at the spec (the hosts follow in WI3). Tests: canonical bytes and ids are golden (identical on every platform by construction); same-binary digest stability; a spec round-trips; a missing or different input fails by name | libcvc | M | this design |
| WI2 | **Cross-platform determinism** (§4.3, D1–D6): the road queue's total order, `cvc::algo::det` for libm, no contraction on the whole path, locale-free parsing, hygiene; `generated_world` version 2; the golden digest test on Linux, Windows, macOS and wasm | libcvc | L | WI1 |
| WI3 | **Wiring** (GB5 part 2; F1, `theme` on the wire, went first on its own: #1717): the hosts make worlds from specs (F2–F7 in the node, the gym, `terrain_lab.cpp` and pycvc's dict), the bundle manifest records the spec, id and digest, a theme's catalog assets become inputs (F8); `world.id` / `world.digest` / `world.spec` on the node, setting `world.id` resolves and regenerates; `world_on` carries the id and digest; a client compares its digest with the relay's and says so; WorldGym logs the id per episode; the lab's panel shows and accepts an id. **Built** (2026-12-07) in three PRs: the hosts, #1722; the relay and `world.verify`, #1723; the bundle manifest and theme assets as inputs, #1725. A theme asset is checked strictly: a host whose catalog has one the spec does not name is refused, because the builder takes the app's whole catalog for a theme | libcvc | M | WI1 |
| WI4 | **Families, splits, sealed sets:** `world_family`, `world_split`, the sealed store and its open log; `cvc terrain family\|split\|seal\|open`. **Built in #1721** (`inc/cvc/world/world_family.h`, which documents the bytes and the draw): member `i`'s ranged parameters are drawn by integer work only (SHA-256 of the family id, `i` and the parameter's name seeds splitmix64; an unbiased draw); every value is read by the spec's own reader, so ranges and choices are written as a spec writes them (enums by name, not §7's example's indices); a sealed role holds a `cvc.world_manifest/1` (world ids, optional embedded specs, opaque payloads), and the store's `open.log` records each open and refusal; pycvc `world_family_*`, `world_split_*`, `sealed_store_*`. Tests: member ids golden (computed outside libcvc), a member round-trips, ranges are kept, roles never share a world, a second open is refused and logged | libcvc | M | WI1 |
| WI5 | `coef_trainer` on a world list, ids in histories and checkpoints. **Built** (`train_config::worlds`, `coef_trainer::train(app)`; `inc/cvc/nav/coef_train_worlds.h`; [NAV_TRAINING.md](../NAV_TRAINING.md), "Training on many worlds"): world ids through the app's registry, or a split, its family and a role; each fresh batch draws its world by the run's seed, a permutation of the list each pass (`world_draw`, integer work only); a world's scene is its generated geometry's grid at its real size (`grid_scene`, metres at a scale), built once and kept by id; the history's header names the family, the split, the role and the worlds drawn, each step its world, each checkpoint the split and a held-out pass (the training loss on the split's `validation` role, or `heldout_ids`), which can select the checkpoint; pycvc's `nav_train_coef_mlp` and `nav_train_coef_mlp_jolt` take the list, the history, the checkpoints and the fitness as keywords. `cvc-cli` has no coef-training command, so no `--worlds` there. Tests: two worlds of a family train and the history names both, the same seed draws the same order, a held-out pass runs on the validation role, a missing world fails by name, and pycvc's | libcvc | M | WI1, WI4 |
| WI6 | GRL-SNAM by id: `--worlds`, arms, learn-report, scrub pages | GRL-SNAM | M | a release with WI1 (WI4 for splits) |
| WI7 | Downstream applications by id | their repositories | M | a release with WI1 |

WI1 first. Then WI2, WI3 and WI4 can run side by side, each in its own worktree (WI3 reports `differs` without
error until WI2 lands); WI5 follows WI4; WI6 and WI7 follow a release that has WI1 (and WI4 for splits). No session
owns GB5 today (2026-12-04), so WI3 takes GB5 part 2; `room_scene` and `holon_sync` are shared with the One World
work, so WI3 tells that work's owner before it changes `room_world_on`.

## 10. Questions for the owner

| # | Question | Proposed | Why it matters |
|---|---|---|---|
| Q1 | The id's form | full SHA-256 hex (64), shown as its first 12 characters | matches `city_bundle_hash`; short forms need a registry to disambiguate |
| Q2 | Old generator versions | one version per build; older worlds by their bytes (a bundle) | keeping every old generator compiled in grows without end |
| Q3 | Platforms the golden test covers | Linux x86_64 (gcc), macOS arm64 (clang), Windows x64 (MSVC), wasm and wasm-mt (node); Linux arm64 if a runner exists | each one added is a lane the generator must agree on |
| Q4 | A missing building library | an error naming the input, no fallback to procedural buildings | today's fallback makes a different world under the same params |
| Q5 | A client whose digest differs from the relay's | it says so in the lab's status line and keeps running; with GB5's byte fetch, it fetches the relay's bundle instead | blocking would leave a client with no world on a platform that is not yet exact |
| Q6 | Where the sealed store lives | outside any repository that trains on it, a path the campaign names | libcvc ships the tool, not the store |

## 11. Changelog of generator output versions

| Generator | Version | Since | What changed |
|---|---|---|---|
| `generated_world` | 1 | WI1 | the output of libcvc at the commit WI1 lands on, named |
| `generated_world` | 2 | WI2 | the road queue's total order, `algo::det` for libm, no contraction: every world changes once, and is the same on every platform from here |

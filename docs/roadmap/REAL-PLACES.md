# Real places: city geometry for any US city, from public data (RP1–RP7)

Status: RP1 to RP3 are built: the design, the terrain, and OpenStreetMap's buildings, streets,
surfaces and water (§12 says how RP3 came out). Written 2026-12-26 against master 1c86cb78c.

## 0. What is asked

The owner, 2026-12-25: pull city geometry for generic libcvc demos and apps, not only for one
project's Austin scene. If a world format can be extended with backward compatibility, extend it.
If it can't, keep our own format and map other formats onto it, so nobody else's setup breaks.

The answer is to extend our own format. libcvc already has a world bundle that it owns and that
can grow without breaking readers (§1). What libcvc lacks is a way to make a real place. This plan
adds that as a world generator, `real_place`, built from public sources only.

## 1. What exists

- **libcvc's bundle.** `cvc.city_bundle` version 2 (ARIADNE_WORLDS §18.8, GB1–GB5) is the one world
  representation: a `world.json` manifest, `terrain.json` with `terrain.f32`,
  `terrain_surfaces.u16`, a glb per item, `streets.json`, `ground.png` and a content hash. A
  version 1 bundle (`terrain.json`, `buildings.glb`, optional `buildings_flat.glb` and
  `satellite.png`) still loads. That is the shape of the Austin scene the demos use.
- **The slot a world source plugs into.** `register_data_generator` and `data-generate NAME
  GENERATOR [PARAMS]` (GB2): a generator makes the files and `city_bundle` decodes them. A world
  is named by its spec, id and digest (WORLD_IDENTITY.md). A spec's inputs are named by content.
- **Nothing makes a real place.** libcvc has no OSM, elevation or imagery fetch, no geographic
  projection and no TIFF reader. It does have an HTTP client: `net/http_client_curl.cpp` natively
  and `http_client_fetch.cpp` in the browser.
- **The Austin scene's producer is private and unlicensed,** so none of its code can come here.
  This plan works only from the public data sources and their documented services.
- **LAZ decoding for lidar:** cvcpkg recipe `laz-perf` 3.4.0 (cy-pca/cvcpkg#716, open 2026-12-26).
  It decodes LAZ files and single COPC chunks from memory.

## 2. Two stages: fetch, then build

A real place is made in two separate steps.

1. **Fetch** (network, not deterministic). Turn a box into input files: an OSM extract, an
   elevation raster, an imagery raster and, later, lidar tiles. Each input is stored in a content
   cache under its SHA-256, with a small record of where it came from: the request URL or query
   without credentials, the service's version or snapshot date, and the time.
2. **Build** (deterministic). Turn the inputs into a version 2 bundle. The spec (WORLD_IDENTITY
   §2.1) is

   ```json
   {"format": "cvc.world_spec/1",
    "generator": {"name": "real_place", "version": 1},
    "seed": 0,
    "params": {"bbox": {"south": 30.250000, "west": -97.760000, "north": 30.270000, "east": -97.740000},
               "cell_m": 1, "imagery_m": 0.5, "layers": ["terrain", "buildings", "streets", "surfaces", "imagery"],
               "height_rules": "osm_v1", "ontology": "merged_default"},
    "inputs": {"osm": {"sha256": "…", "uri": "overpass:[date:\"2026-12-01T00:00:00Z\"]…"},
               "dem": {"sha256": "…", "uri": "https://elevation.nationalmap.gov/…/exportImage?…"},
               "imagery": {"sha256": "…", "uri": "https://imagery.nationalmap.gov/…/exportImage?…"}}}
   ```

   With the same inputs, every platform builds the same world, with the same digest (WI2's rules).

Why split them:
- **Rebuilding.** The services change: OSM is edited daily and 3DEP gains new surveys. Pinning
  the inputs by content keeps a world rebuildable.
- **The browser.** It never fetches from these services. It loads a bundle's bytes (GB5's content
  address, a cvcpkg package or a `uri:`), which avoids CORS, rate limits and slow clients. A client
  that has the inputs may rebuild instead and compare digests, as for generated worlds.

## 3. Sources (checked 2026-12-26)

| Layer | Service | What was checked | Licence |
|---|---|---|---|
| Elevation | USGS 3DEP Bare Earth DEM, `elevation.nationalmap.gov/arcgis/rest/services/3DEPElevation/ImageServer` | Metadata: `pixelType F32`, 1 m pixels, at most 8000 x 8000 per request, native SR 3857. `exportImage?bbox=…&bboxSR=32614&imageSR=32614&size=100,100&format=bsq&pixelType=F32&f=image` over south Austin returned 41,250 bytes: 100 x 100 little-endian float32 rows (134.7–141.0 m) followed by a 1-bit-per-pixel validity mask (1,250 bytes, all valid). `format=tiff` and `lerc` also answer. The first `bsq` request was reset by the server and the retry succeeded. | Public domain. Credit as the service's `copyrightText` gives it ("USGS National Map 3D Elevation Program (3DEP)") |
| Imagery | USGS NAIP, `imagery.nationalmap.gov/arcgis/rest/services/USGSNAIPImagery/ImageServer` | `exportImage … imageSR=32614 … format=png` returned a 200 x 200 PNG over the same 100 m box (rooftops and trees visible). The service's `?f=json` metadata returned 502 once. | Public domain (USDA NAIP). Credit USDA/USGS |
| OSM | Overpass API, `[out:json]` | Queried 2027-01-02. `[date:"…"]` pins a snapshot: the same box had 43 building and highway ways for 2012-01-01 and 798 for 2026-12-01. The reply's header has the time of the answer whatever the date, so the input is kept in a canonical form without it (§12). | ODbL 1.0 (§9) |
| Lidar (RP6) | USGS 3DEP lidar point clouds, as COPC or Entwine (EPT) tiles of LAZ chunks | Not checked. Where the public, unauthenticated copies live (an AWS open-data bucket, Planetary Computer with a free token) is an RP6 task. laz-perf decodes both chunk forms. | Public domain |

What follows from this:
- **No GDAL, PROJ or TIFF decoder.** Both raster services reproject on the server into the
  world's UTM zone and return either raw float32 (`bsq`) or a PNG. libcvc already decodes PNG
  through stb.
- **Requests are tiled.** At 1 m, 8000 x 8000 is the per-request limit, so anything up to 8 km
  across fits in one elevation request. Imagery at 0.5 m is tiled in 4000 m squares and stitched.
- **Fetching retries with backoff** (the reset above) and sends a plain `libcvc-real-place/<version>`
  User-Agent with no personal details. It keeps within Overpass's usage policy: one query at a
  time, and a `timeout:` and `maxsize:` on every query.

## 4. The frame

- **Projection:** UTM on WGS 84, in the zone of the box's centre (EPSG:326zz north). The forward and
  inverse transverse Mercator go in `inc/cvc/world/geo.h` (Krüger series to order 6, sub-millimetre
  inside a zone). No projection library is used.
- **World coordinates:** metres, x east, y north, z up, origin at the box's centre in UTM (rounded to
  a whole metre). `terrain.json`'s bounds are then about ±half the box, as with a generated world.
  `terrain.f32` rows are north first, as GB1 writes them.
- **A box across a zone boundary** stays in its centre's zone. At the ≤ 10 km sizes this plan
  targets, the extra scale error is well under 0.1 %.

## 5. What a real place adds to the bundle, still version 2

The version 2 reader (`load_city_bundle_v2`, `world_bundle.cpp`) checks only `format` and
`version` in `world.json`. It reads every other key with a default, does not recompute the content
hash, and reads extra files only by name. The writer (`city_bundle_bytes`) already takes extra files
through `info.extra`: plain names, listed in the manifest's `extra`, and included in the content
hash. So every addition below loads in today's readers, which simply ignore it.

| Addition | Where | What |
|---|---|---|
| `geo` | a key in `world.json` | The geographic frame: `crs` (`EPSG:32614`), `utm_zone`, `origin` (easting and northing, and its lat and lon), the box in WGS 84, and each input's snapshot date. |
| `attribution.json` | extra file | Every source: name, licence, credit line, URL and date. A renderer or an About box shows these lines (§9). |
| `roads.json` | extra file | What a real road has that `streets.json` cannot carry, one row per `streets.json` segment: OSM way id, `highway` value, name, `oneway`, `mode` (vehicle, foot, both), `bridge`, `tunnel`, `layer`, `lanes`, and where the width came from. Kept separate because `streets.json` rows have a fixed length (nodes `[x, y, degree]`, segments `[a, b, width, class, arterial]`) and the reader throws on any other length. |
| `buildings.json` | extra file | One row per building in `buildings.glb`'s order: OSM id, height, its source (`height` tag, `building:levels`, lidar, or the type's default), levels, footprint area and ground height. |
| `terrain_surfaces.u16` | existing file | OSM land cover drawn into the existing surface table: roads and car parks `asphalt`; pavements and plazas `concrete_ext`; water `water_shallow` within 1 m of the shore, else `water_deep`; parks and lawns `grass`; scrub `bush_cover`; woods `grass` with trees as props; bare ground `dirt`; beaches `sand`. |
| `satellite.png` | existing file (as version 1) | The NAIP imagery, north up, over the terrain's bounds. |

**Water.** The manifest has one `water.level`, which is right for a generated world's sea, but a
real place has rivers and lakes at different heights. RP3 draws water as surfaces only and leaves
`water.level` unset, so nothing floods the terrain. It also writes `water_bodies.json` (extra): each
OSM water polygon with a level, taken as the lowest terrain height along its shore. Giving the
renderer and the fluid field more than one level is a later change, and it needs the owner's choice
(§11, question 3).

**Streets as straight segments.** `streets.json` and `cvc::world::road_network` hold straight
segments, so each OSM way's polyline becomes a run of segments through degree-2 nodes. The full
shape stays recoverable from `roads.json`. Classes map from `highway`:
- `motorway`, `trunk`, `primary` → arterial
- `secondary`, `tertiary` → collector
- everything else → local

## 6. Buildings and roads

- **Footprints:** OSM `building=*` ways and multipolygon relations, clipped to the box (a building
  cut by the edge keeps only its inside part, with walls closed along the cut).
- **Height**, in this order:
  1. `height`;
  2. `building:levels` x 3.2 m, plus 1 m for a roof;
  3. a default by `building` value (house 7 m, garage 3 m, apartments 15 m, commercial 10 m, and
     so on; a table in the code, recorded in the spec as `height_rules`).

  `min_height` and `building:min_level` lift a part off the ground. Roofs are flat in v1.
- **Seating:** each building stands on the lowest terrain sample under its footprint, with its walls
  run down to the ground all round, so nothing floats or hangs over a slope.
- **Roads:** `highway=*` ways except construction, proposed, abandoned, platforms and areas. Ways
  are split where two kept ways share an OSM node, and at their ends. Width
  comes from `width`, else `lanes` x 3.5 m, else a per-class table, and `roads.json` records which.
  The road meshes are draped on the terrain as a generated world's are (`road_mesh`), except bridges
  and tunnels (RP7).

## 7. Code

| Piece | Where | Notes |
|---|---|---|
| Geographic frame | `inc/cvc/world/geo.h`, `src/cvc/world/geo.cpp` | lat/lon ↔ UTM, zone choice, box ↔ bounds. Tested against published reference points to under 1 mm. |
| Fetch | `src/cvc/world/real_place_fetch.cpp` | Builds the three requests, retries with backoff, writes inputs to the content cache (the app's cache dir) with their provenance. Native only: the browser build leaves it out. |
| Build | `src/cvc/world/real_place.cpp` | Inputs → `world_geometry` + bundle files: terrain from `bsq`, surfaces and buildings and streets from OSM, `satellite.png`, the extras. Pure: no network, no clock. |
| Generator | `register_data_generator("real_place", …)` | `(data-generate austin real_place {bbox: …})` in a document. Fetches what is missing, then builds. In the browser, only a cached or shipped bundle loads. |
| CLI | `cvc world fetch` / `cvc world build` | Fetch a box to a cache, build a bundle directory or zip from it. This is how demo bundles get made and packaged. |
| Bindings | pycvc | `fetch_real_place`, `build_real_place`, as thin wrappers. |

OSM JSON is parsed with the JSON reader libcvc already uses. The lidar step (RP6) links laz-perf
through its CMake package (`find_package(LAZPERF)`, target `LAZPERF::lazperf`).

## 8. Phases

| Phase | What | Done when |
|---|---|---|
| RP1 | This design | Merged, and the owner has answered §11 |
| RP2 | Frame and terrain: `geo.h`, the elevation fetch and cache, `terrain.json` + `terrain.f32`, `geo`, `attribution.json` | A 2 km box anywhere in the US builds a bundle that `load_city_bundle` reads. Two builds from the same inputs give the same bytes. UTM round trips stay under 1 mm on the reference points. |
| RP3 | OSM: buildings (+ `buildings.json`), streets + `roads.json`, surfaces, `water_bodies.json` | South Austin's box has buildings seated on the terrain (no wall more than 0.5 m above the ground under it), connected streets, and water as surfaces. Tests on small fixed OSM extracts checked into the tests' data. |
| RP4 | Imagery: NAIP tiles stitched into `satellite.png` | The terrain lab and nav_city draw the place with its imagery |
| RP5 | Demos and packages: a fetched city in terrain_lab and nav_city documents; `cvc world` CLI; cvcpkg packages of a few fetched cities (with `attribution.json` and the ODbL terms for the OSM-derived files) | A demo opens a packaged real city natively and in the browser |
| RP6 | Lidar building heights: find the public COPC/EPT copies, read the chunks over the box with laz-perf, set each building's height from the median of its first returns minus the ground | Heights come from lidar where it covers a building, and `buildings.json` says so per building |
| RP7 | Bridges and tunnels: bridge decks as meshes at their ends' heights instead of draped on the valley floor; the navigator lets a bridge cross water cells; tunnels left out of the draped roads | A vehicle drives over a bridge on a creek without dropping into it |

RP2 to RP4 are each one PR. RP5 to RP7 may take more than one.

## 9. Licences

- **OSM data is ODbL 1.0.** A bundle's OSM-derived files (buildings, streets, roads, surfaces, water)
  are a derivative database, so:
  - every bundle carries the credit "© OpenStreetMap contributors, ODbL" in `attribution.json`;
  - a bundle that is published (a public cvcpkg package, say) states that those files are offered
    under ODbL.

  Rendered images and videos are produced works and need only the credit. This is how the plan
  reads ODbL's terms, not legal advice; the owner decides how packages are licensed (§11).
- **USGS 3DEP and NAIP are public domain.** They are credited as the providers ask.
- **libcvc's code stays its own.** Nothing is copied from the private producer or from GPL tools.

## 10. Mapping other formats

Another project's world format stays that project's. A mapper that turns its worlds into a version 2
bundle with these extras belongs with that project, not in libcvc, and reads its format without
changing it. libcvc keeps reading version 1 bundles as it does now.

## 11. Questions for the owner

1. Is the two-stage design right, with real places as data in the browser (bytes, not live
   fetches)?
2. Is `cvc world fetch` and `cvc world build` the right CLI shape, or should fetching live only in
   documents (`data-generate`) and pycvc?
3. Water: surfaces only and no `water.level` for real places in RP3, with several water levels as a
   later renderer and fluid change. Is that acceptable?
4. Packages of fetched cities: may they be published publicly on cvcpkg, with the OSM-derived files
   under ODbL, or should they stay in a private org?
5. Which cities first for RP5? Austin's box, for comparison with the existing scene, plus one more?

## 12. RP3 as built

- **The input.** One Overpass query takes every layer's ways and multipolygons over the terrain's
  rectangle. What is cached and hashed is the extract alone, in one canonical text
  (`cvc/world/osm.h`), not the reply, whose header changes with each answer. `osm_date` pins the
  day; without it a place keeps the day it was first fetched. A box over 30 km a side takes terrain
  only.
- **Exact geometry.** Every OSM position is a whole centimetre of the world's frame from the start,
  and `cvc/world/int_polygon.h` clips, joins and triangulates on integers. `cvc::planar` does more,
  but it is optional in a build, and a world must not depend on how libcvc was built.
- **Buildings** (§6), with these choices: the walls reach 0.3 m below the lowest ground around them;
  the roof is at least 2 m above the highest ground under it; `building:part` is not read, so a
  building has one height; a footprint that crosses itself is left out and counted in
  `buildings.json`'s `skipped`; buildings underground, planned, in ruins or under 1 m² are left out.
- **Streets.** A way becomes straight segments between all its nodes, and an OSM node two ways share
  is one node of the network. `roads.json` has one row a way and, for each segment, the index of its
  way. Bridges and tunnels are in the network, marked, and not drawn or painted until RP7.
- **Surfaces** are painted by cell centre, in this order: land use, then natural areas and parks
  (the larger first), streams, water, car parks and plazas, then streets at their own width.
- **Water** has no level in the manifest. `water_bodies.json` has each area's outline and the lowest
  ground along its shore.
- **Not done:** trees as props, the sea (OSM draws coastlines, not areas), and an area whose outline
  passes wholly outside the box, such as a lake the whole box lies in, which the query does not find.

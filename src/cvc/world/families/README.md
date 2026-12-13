# libcvc's world families

Each `<name>.family.json` here is a `cvc.world_family/1` file
([`inc/cvc/world/world_family.h`](../../../../inc/cvc/world/world_family.h),
[`docs/roadmap/WORLD_IDENTITY.md` §7](../../../../docs/roadmap/WORLD_IDENTITY.md#7-families-splits-and-sealed-sets-wi4)),
compiled into the library byte for byte (`CMake/CvcEmbedFamilies.cmake`) and found by name: `world_family_named(name)`,
or `cvc:<name>` wherever a family is taken. Nothing reads this directory at run time. Design:
[`docs/roadmap/NAV_RUN_COLLECTIONS.md` §6](../../../../docs/roadmap/NAV_RUN_COLLECTIONS.md#6-shared-world-families-wf1wf3).

**A name never changes family.** `src/cvc/tests/world_family_golden.h` pins each name to its family id, its file's
SHA-256 and three members' world ids; `world_family_test` checks them natively and `world_identity_golden_test` in
wasm too. To change a family, add one under a new name (and its golden entry) and leave the old one. Reformatting a
file keeps its id but changes its bytes, so it is a change too: the files are kept as they were made.

**No splits here.** Which members a campaign trains on, validates on and seals is the campaign's. A new split takes
the convention train 1–99,999, validation 100,000–199,999, test from 200,000 up.

| Name | World | Seeds | Ranged | Base (what is not a default) | Id |
|---|---|---|---|---|---|
| `open` | 600 m | 1–99,999 | `amp_m` 30–70 by 10 | no city, no buildings, 300 trees, 120 rocks | `982f53fa0f99…` |
| `lakes` | 600 m | 1–99,999 | `water_level_m` 1–4 by 1 | no city, no buildings, 300 trees, 120 rocks, `amp_m` 25 | `67f5a9bb3c55…` |
| `town` | 600 m | 1–99,999 | `amp_m` 15–35 by 5, `buildings` 80–160 | 300 trees, 60 rocks | `49b137652a68…` |
| `city` | 600 m | 1–99,999 | `amp_m` 4–8 by 1, `buildings` 300–500 | `preset` urban, 200 trees, 30 rocks, water −3 | `6a839d32dde1…` |
| `shore` | 600 m | 1–99,999 | `amp_m` 15–35 by 5, `buildings` 40–100 | `edge` shore, 400 trees, 100 rocks | `915595cdd548…` |
| `town800` | 800 m | 1–199,999 | `amp_m` 10–40 by 5, `buildings` 60–180, `trees` 100–400, `rocks` 20–60 | water −4 | `c1a8289ff6db…` |
| `dense800` | 800 m | 1–199,999 | `amp_m` 5–20 by 5, `buildings` 250–450, `trees` 50–150, `rocks` 10–30 | water −4 | `b85f6be198ec…` |
| `relief` | 600 m | 1–999,999 | `amp_m` 10–120 by 10 | 120 buildings, 300 trees, 60 rocks | `439b9860925c…` |
| `scale` | 300 m–1.2 km | 1–999,999 | `half_m` 150–600 by 75 | `amp_m` 25, 120 buildings, 300 trees, 60 rocks | `1b38051e2cb3…` |
| `sprawl` | 600 m | 1–999,999 | `buildings` 20–120 | `amp_m` 6, water −4, 300 trees, 60 rocks | `51cdb23f3a77…` |
| `water` | 600 m | 1–999,999 | `water_level_m` −4–4 by 1 | `amp_m` 25, 120 buildings, 300 trees, 60 rocks | `75dbbdfb8706…` |
| `ground` | 600 m | 1–999,999 | `ontology` merged_default or soft_vegetation | `amp_m` 25, 120 buildings, 300 trees, 60 rocks | `de36ae095ec5…` |
| `mixed` | 300 m–1.2 km | 1–999,999 | `amp_m` 10–60 by 5, `half_m` 150–600 by 75, `buildings` 20–160, `water_level_m` −4–2 by 1, `ontology` | 300 trees, 60 rocks | `e4ce7b5fbf36…` |

`cvc terrain families` prints the full ids and every base parameter that is not the spec's default.

Where they came from (byte for byte, so every id and member id is the one already recorded):

- `open`, `lakes`, `town`, `city`, `shore`: GRL-SNAM's `experiments/families/` (B0 and B2 were trained and scored on
  them).
- `town800`, `dense800`: the 800 m families another program's harness keeps as `town` and `dense`. The names are
  proposed (NAV_RUN_COLLECTIONS.md Q3): `town` was taken, and both programs name worlds by id, which stays.
- `relief`, `scale`, `sprawl`, `water`, `ground`, `mixed` (WF2, NAV_RUN_COLLECTIONS.md §6.2): made here. Each axis
  family varies one thing from one base (a 600 m districts town: `amp_m` 25, water 0, 120 buildings, 300 trees, 60
  rocks); `mixed` varies them all, to train on beside the axis families to test by. Seeds run to 999,999 so splits can
  take the convention above.

## What the WF2 families' worlds measure (32 members each)

Members 1–32 of each, generated, on a 2 m nav grid (`nav_world_grid`); min / median / max over the members, and the
rank correlation of the ranged parameter with the column it is meant to move:

| Family | Blocked | Water | Buildings built | Road km | Relief m | ρ |
|---|---|---|---|---|---|---|
| `relief` | 9.0 / 17.8 / 38.2% | 7.4 / 15.6 / 22.4% | 4 / 33 / 82 | 0.55 / 2.39 / 4.29 | 6.6 / 39.3 / 85.3 | `amp_m`, relief: +0.99 |
| `scale` | 8.8 / 15.6 / 21.8% | 8.4 / 16.1 / 22.7% | 3 / 76 / 120 | 0.58 / 4.23 / 21.46 | 15.3 / 17.1 / 19.2 | `half_m`, road: +0.97 |
| `sprawl` | 2.4 / 4.3 / 5.7% | 0% | 22 / 69 / 115 | 4.19 / 5.18 / 6.11 | 3.6 / 4.0 / 4.5 | `buildings`, built: +1.00 |
| `water` | 3.8 / 29.9 / 62.6% | 0.2 / 33.3 / 67.3% | 1 / 25 / 120 | 0.42 / 1.67 / 5.38 | 14.9 / 16.8 / 18.6 | `water_level_m`, water: +0.96 |
| `ground` | 9.0 / 15.7 / 20.2% | 8.5 / 16.0 / 22.4% | 19 / 43 / 95 | 0.96 / 2.68 / 4.88 | 14.9 / 16.8 / 18.6 | see below |
| `mixed` | 1.2 / 10.4 / 60.5% | 0 / 7.9 / 75.2% | 0 / 37 / 159 | 0 / 4.97 / 25.35 | 6.8 / 23.2 / 42.8 | `water_level_m`, water: +0.89; `amp_m`, relief: +0.99 |

- **`ground` moves the material raster's risk, nothing else.** With everything else held (the same spec, its
  ontology changed), `soft_vegetation` changes the risk of 62–79% of the raster's cells (mean |Δ| 0.06–0.08) and
  `strict_water_mud` 1.9–5.3% (≤ 0.004); class, hardness and occupancy are the same cell for cell, so a navigator that
  reads only the occupancy grid sees no axis here. `strict_water_mud` is left out: on this base it is the default
  within 5% of cells.
- **The buildings a world asks for are a cap, not a count.** The districts city builds on the lots its street network
  lays out, about one district per 600 m of side, so a flat 600 m world has room for 104–188 buildings (median about
  135). `sprawl` ranges 20–120, where every member builds what it asks (32 of 32); asked 100–500, the same base built
  100–188 (ρ +0.19). A 1.2 km world (two districts) builds 100–500 exactly, but takes about five times as long to generate.
- **Members share a seed by index across families.** Member *i*'s seed is *i* in every family, so `water` and
  `ground` member *i* stand on the same relief: a contrast between two families at the same indices is paired on
  terrain.

Proposed and not shipped:

- **`island`** (`preset` island, `edge` shore, water level ranged): every member is 83–90% water, whatever the level
  (−2–4: 82.6–84.9% water; 0–24: 83.2–90.2%), so the axis barely moves and the land is a sliver. `water` is the water
  axis instead.
- **`forest`** (trees 200–1,500, rocks 20–200): the trees and foliage are drawn, not met. Their meshes are render-only
  (`role_render`), so with everything else held 200, 800 or 1,500 trees change no nav grid cell, no raster cell and no
  collision body (only the `props` digest layer); rocks change about 0.1% of the grid's cells.
- A **`preset`** range (`mixed` as first proposed): in a spec, a preset is a label except `island` (its relief). The
  counts it would set are their own parameters, so a range of presets would give worlds new ids without new worlds.

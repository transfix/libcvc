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

`cvc terrain families` prints the full ids and every base parameter that is not the spec's default.

Where they came from (byte for byte, so every id and member id is the one already recorded):

- `open`, `lakes`, `town`, `city`, `shore`: GRL-SNAM's `experiments/families/` (B0 and B2 were trained and scored on
  them).
- `town800`, `dense800`: the 800 m families another program's harness keeps as `town` and `dense`. The names are
  proposed (NAV_RUN_COLLECTIONS.md Q3): `town` was taken, and both programs name worlds by id, which stays.

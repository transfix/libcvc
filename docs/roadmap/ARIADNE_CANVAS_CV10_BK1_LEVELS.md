# BK1 digest: levels and the generator (`bricks_levels@1`)

*About this file.* This is one of the three implementation digests that BK1, Tierwall's arena kernel
(`inc/cvc/ariadne/arena.h`), was built from; the others are `ARIADNE_CANVAS_CV10_BK1_RULES.md` (the
step's rules) and `ARIADNE_CANVAS_CV10_BK1_INFRA.md` (the codec, the gate, the bench, the fuzzers
and the wiring). It was written from `ARIADNE_CANVAS_CV10.md` as it stood at 6926def2d (#2120),
called `design.md` below: `d:N` and `design.md:N` are that file's line N at that commit (read it
with `git show 6926def2d:docs/roadmap/ARIADNE_CANVAS_CV10.md`). The design wins where a digest
differs from it. Every PROPOSED reading of the three digests was taken, and the rules digest's A9 is
decided as the aimed bot (`detail::bot_drive` in `arena.h`; the design's section 15, BK1's as-built
note). BK1's code review changed some things since: `build_rules` refuses more than the rules
digest's 2.2 lists (`brick_w` or `brick_h` under `2 * ball_r`, a held ball past the walls,
`level_cap_share` over 1); a control event's pid must pass `make_pid` (at most 63 bytes), and an
event whose pid does not is neither applied nor logged; the rules digest's A39 contract is asserted
in debug builds; and the gate takes the infra digest's A8 alternative, each rate's chain of step
hashes every 120 ticks, as Joe chose (2026-12-27). Its "Not BK1" item, 9.4's registration of
`bricks_levels` with `register_data_generator` (section 10, item 15), is BK3b's in the design's
section 15. `levels_ref.py`, the Python transcription that gave section 9's reference values, was a
working file and is not in the repository; `arena_levels_test` pins the values the C++ produces,
which equal them. Code comments cite this file's sections as "spec_levels N".

For the implementers of BK1 (`inc/cvc/ariadne/arena.h`, `src/cvc/ariadne/arena_levels.cpp`, the
level parts of `arena_step.cpp` and `arena_codec.cpp`, `arena_levels_test.cpp`, `fuzz_arena_level`).
Every rule carries its source line. Q1 to Q15 are settled as (a) (Q14 (a): a C++ generator inside
the kernel's gate, levels 1 and 2 pinned, endless after; design.md:1648-1649).

**Three kinds of statement are used below, and each one is labelled:**

- **DESIGN.** The design says it. Cited as `design.md:N`.
- **READING.** The design is ambiguous, and the most consistent reading is chosen and explained.
- **PROPOSED.** The design says nothing and BK1 must still decide. A concrete choice is given and
  labelled. Once the digests of levels 1 and 2 are pinned, these choices are frozen
  (`bricks_levels@1`), and any later change needs `@2` (see 10, item 17).

## 0. Sources and line maps

- `design.md` is `docs/roadmap/ARIADNE_CANVAS_CV10.md` at 6926def2d. The repo copy,
  `docs/roadmap/ARIADNE_CANVAS_CV10.md` on branch `docs/tierwall-bk0-settled` (cf4aa2025, merged as
  a3d3996cd, #2145), has 4 more lines in front of design.md:28..1592 and 22 more in front of
  design.md:1690 and later. So design.md 1307-1370 (section 9) is repo 1311-1374, and design.md
  1724-1729 (tests 15 and 16) is repo 1746-1751. The text is identical apart from the BK0 "settled"
  notes.
- Code citations are at master 65ebc389e. The design cited 62bfc9350, and where the line
  numbers drifted the current ones are given.
- `levels_ref.py` was a Python transcription of this digest's PROPOSED generator: `hash4`,
  `cell_id`, the three families, the checks, the fallbacks and the digest. It produced the
  reference values in section 9. It ran with any CPython 3 (`python -I levels_ref.py 7301`)
  and is not in the repository.

## 1. What BK1 owes for levels

| Item | Source |
|---|---|
| `generate_level(const rules &, std::uint32_t index)`, which returns a `level`: "the brick grid, cols x rows cells, and its SHA-256 digest" | design.md:1130, 1152 |
| The generator is part of the kernel (N1): C++, integer-only, and a pure function of (rules, level index), inside the native and wasm gate | design.md:1318-1319, 145 |
| `stream::bricks` appended to `lsys::stream` | design.md:1321-1323, 1693 |
| `cvc::ariadne` includes `cvc/lsys/rng.h` | design.md:1325-1326 |
| `arena_levels.cpp` on the exact-math list (with `arena_step.cpp` and `arena_codec.cpp`) | design.md:1692-1693 |
| `arena_levels_test.cpp`, tests 15 and 16 | design.md:1724-1729 |
| `fuzz_arena_level` through `cvc_add_fuzzer`, with its smoke ctest | design.md:1738-1739, 1367-1369 |
| The gate plays two levels, so the generator runs in `arena_gate_test`, natively and as wasm | design.md:1098-1101, 1733-1736 |

**Not BK1.** None of these is named in BK1's file list (design.md:1691-1739):

- registering `bricks_levels` per app with `register_data_generator` (design.md:1359-1362; see 10,
  item 15);
- writing `arena.levels.<n>.rows` or `arena.status.digest` into state, which is the host's job
  (design.md:1312, 2061; BK3b);
- comparing digests between clients (design.md:1346-1348; BK6);
- the level banner and the speed-up, which belong to the step (design.md:265-268, 1085-1086).

## 2. The level format

**DESIGN.**

- **The grid.** A level is 12 columns x 8 rows, one character a cell (design.md:1311; 199;
  1004). Each cell is one of:

  | Char | Kind | Hits | Notes |
  |---|---|---|---|
  | `.` | empty | | |
  | `1`, `2`, `3` | plain | 1, 2 or 3 | |
  | `#` | steel | never breaks | not needed to clear the level |
  | `*` | split | 1 | breaking it spawns two balls |

  Sources: design.md:1311, 235-241.
- **Row order.** In state the level is held as a list of row strings, top row first, at
  `arena.levels.<n>.rows` (design.md:1311-1312). It is JSON-shaped, so the existing `json`
  decoder reads hand-made levels unchanged (design.md:1313).
- **Geometry.** The grid spans y = 22 to 28, each cell `brick_w` x `brick_h` = 2.0 x 0.75, inside
  a field 24 wide and 32 high with y up (design.md:1002-1004). Below the grid is open space and
  the lane band; above it is open space up to the ceiling at y = 32 (design.md:196-205). The
  grid's 12 x 2.0 covers the full width from wall to wall.
- **Indexing.** READING: row r = 0..7 counts from the top, so row r spans
  y in [28 - 0.75(r+1), 28 - 0.75 r]. Column c = 0..11 counts from the left, so column c spans
  x in [2c, 2c+2]. Cell index i = 12 r + c. The mirror of column c is 11 - c.
- **What the step needs from a cell** (DESIGN):
  - its kind;
  - its *starting* hits, since a plain brick scores 10 x its starting hits x the pass bonus
    (design.md:247);
  - its *hits left*, since cracked frames show lost hits (design.md:1219, 237).

  The snapshot carries "each cell a nibble" (design.md:855). The live cell states are: empty;
  plain (start s, left l) with 1 <= l <= s <= 3, which is 6 states; steel; split. That is 9 states,
  so a nibble holds them all. The nibble's mapping is the codec's to fix (design.md:862-864). It
  is not part of the level digest.
- **Tones** (DESIGN). Each brick's tone is the low bit of its cell's hash, so shading is uneven
  within a row (design.md:1341-1342, 1237-1238, 321-322). There are two tones a strength
  (design.md:237). The sheet has frames 0-1, 2-3 and 4-5 for 1, 2 and 3 hits left (one per tone)
  and 6-7 for cracked bricks (design.md:1219). How a damaged brick's frame is chosen is the
  host's, not BK1's. Tones are **not** in the digest, because the digest covers only the rows. For
  which hash a tone uses, see 5.6.

## 3. The RNG: `inc/cvc/lsys/rng.h`

Found by grepping for `hash4` and `enum class stream`: `inc/cvc/lsys/rng.h` is the only header with
either. It is in the library's header list at `src/cvc/CMakeLists.txt:301`; the design said 300.

**The contract** (rng.h:32-38). Every random value is `hash4(master, stream, element, draw)`, a
pure function of four integers with no stream state and no order dependency. `element` must be a
STABLE identity ("a Morton-packed cell coordinate, or a derivation path_id"), NEVER a loop counter.
`stream` is a named enum, so perturbing one stream cannot move another's draws (rng.h:39-42).

**The enum** (rng.h:59-80), quoted exactly:

```cpp
enum class stream : std::uint32_t {
  placement = 0,
  species,
  ...
  rock,
  road, // street-network generation (cvc::world::roads) — appended so existing salts never shift
  weather, // the weather model's storm schedule (cvc::world::weather), appended likewise
  theme,   // a world theme's archetype draws (cvc::world::world_theme), appended likewise
  _count
};
```

The values are: placement 0, species 1, maturity 2, size 3, phase 4, sway 5, rule_choice 6,
param_jitter 7, surface 8, terrain 9, hydrology 10, building 11, floorplan 12, props 13, cloud 14,
rock 15, road 16, weather 17, theme 18.

**What BK1 appends.** It adds `bricks` between `theme` and `_count`, so **`stream::bricks` = 19**
and `_count` becomes 20. For example:

```cpp
  theme,   // a world theme's archetype draws (cvc::world::world_theme), appended likewise
  bricks,  // the arena's level generator (cvc::ariadne::arena, bricks_levels@1), appended likewise
  _count
```

Nothing in the tree reads `stream::_count`, and no test enumerates the streams (checked with grep),
so appending moves no existing salt. Constraints on the edit:

- **Configure-time guards scan `inc/cvc/lsys/*.h`.** One guard (`src/cvc/CMakeLists.txt:840-859`)
  refuses the text `#include <random>` and `std::rand(`. The libm guard (904-918) refuses
  `std::(sin|cos|tan|exp|exp2|expm1|log|log2|log10|log1p|pow|atan|atan2|asin|acos|hypot|sinh|cosh|tanh|cbrt)f?(`
  on any line that does not *start* with `//`. A trailing comment on the `bricks,` line counts as
  such a line, so keep those words out of it.
- **Format only the changed lines** with `git-clang-format`, not `clang-format -i`. Trailing
  comments here are aligned.

**`hash4`** (rng.h:97-104), quoted exactly:

```cpp
constexpr std::uint64_t hash4(std::uint64_t master, std::uint32_t strm, std::uint64_t element,
                              std::uint32_t draw) noexcept {
  std::uint64_t h = detail::splitmix(master ^ 0xA24BAED4963EE407ull);
  h = detail::splitmix(h ^ (std::uint64_t(strm) * 0x9E3779B97F4A7C15ull));
  h = detail::splitmix(h ^ element);
  h = detail::splitmix(h ^ (std::uint64_t(draw) * 0xD1B54A32D192ED03ull));
  return h;
}
```

`detail::splitmix` (rng.h:85-90) is the splitmix64 finalizer:

```cpp
z += 0x9E3779B97F4A7C15ull;
z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
return z ^ (z >> 31);
```

The stream argument is a plain `uint32_t`. Pass `static_cast<std::uint32_t>(lsys::stream::bricks)`,
as `uni` does at rng.h:108.

**The other helpers.**

- `uni` (rng.h:107-116) and `nrand` (121-129) return doubles. **Do not use them**: the generator is
  integer-only (design.md:1318).
- `irand(master, stream s, el, d, lo, hi)` (rng.h:132-139) is `lo + h % (hi-lo+1)` over the full
  64-bit hash. It is integer-only, but it consumes the low bit, which is the tone. The PROPOSED
  scheme in 5.3 reads 16-bit fields of `hash4` directly instead.
- `cell_id(int32 gx, int32 gy)` (rng.h:163-169) zig-zags each coordinate and Morton-interleaves
  the low 16 bits:

  ```cpp
  zx = (uint32(gx) << 1) ^ uint32(gx >> 31);
  zy = (uint32(gy) << 1) ^ uint32(gy >> 31);
  return morton2(zx, zy);
  ```

  Ids are distinct for coordinates in [-32767, 32767] (rng.h:157-162). A negative column gives an
  odd `zx`, so `cell_id(-1, k)` never equals any grid cell's id.

**How the design uses it** (DESIGN, design.md:1321-1326):

- **The level master:** `M(n) = hash4(seed, stream::bricks, level_index, 0)`.
- **A cell's draw:** `hash4(M(n), stream::bricks, cell, draw)`. The cell is a stable identity
  (rng.h:36-38), and `draw` is the attempt index of the bounded draws (design.md:1338).

READING: `cell` = `lsys::cell_id(c, r)`, with c the column (0 = left) and r the row (0 = top).
This is the header's own "Morton-packed cell coordinate".

`rng.h` includes `<cmath>`, `<cstdint>` and `<cvc/algo/det_math.h>` (rng.h:50-52), all of which
are core. No `cvc::ariadne` source includes `cvc/lsys` today (design.md:175, confirmed), and no
configure rule forbids it.

## 4. SHA-256 in libcvc core

These are usable from `arena_levels.cpp`:

- **Header:** `inc/cvc/state/state_blob_store.h`, namespace `cvc`.
- **Signatures** (lines 80-82):

  ```cpp
  // Compute the SHA-256 hex digest (lowercase) of `bytes`.
  std::string sha256_hex(const std::vector<unsigned char> &bytes);
  std::string sha256_hex(const unsigned char *data, std::size_t len);
  ```

- **Streaming form** (lines 84-101): `class sha256_hasher { sha256_hasher(); void update(const
  void *data, std::size_t len); void update(const std::string &bytes); std::string hex(); }`.
  `hex()` spends the hasher: a later `update()` or `hex()` throws `std::logic_error`.
- **Implementation:** `src/cvc/state/state_blob_store.cpp:24-131` is a self-contained FIPS 180-4
  SHA-256 in portable C++, with no OpenSSL. It gives the same bytes on every platform, wasm
  included.
- **Precedent in `cvc::ariadne`:** `aria.cpp:23,106`, `data.cpp:43,126`, `doc_link.cpp:26,59`,
  `world_trace.cpp:26,332` and `world_pack.cpp:20,57` all call it as
  `cvc::sha256_hex(reinterpret_cast<const unsigned char *>(s.data()), s.size())`, with
  `#include <cvc/state/state_blob_store.h> // sha256_hex`.
- **In the wasm gate:** `cvc_setup_physics_replay` links the whole `cvc` target
  (`src/cvc/CMakeLists.txt:3804-3806`). The physics-wasm configure (`ci.yml:408-416`) turns off
  only optional backends, so the state sources are present in the wasm gate build.

`arena.h` stays "standard library only" (design.md:1123). Include `rng.h` and
`state_blob_store.h` only in the `.cpp`.

## 5. The generator, exactly

### 5.1 The normative rules (DESIGN, design.md:1316-1348 unless noted)

1. **Pure.** The generator is a pure function of (rules, level index). It is integer-only C++
   and always returns (1318-1319, 1340).
2. **Seed.** The master is `M(n) = hash4(seed, stream::bricks, n, 0)`. A cell draws
   `hash4(M(n), stream::bricks, cell, draw)` (1322-1325).
3. **Families by level index** (1327-1332, 1352-1353). Level 1 is Terraces and level 2 is Keep.
   Later levels follow the cycle Terraces, Keep, Lattice.
   - **Terraces:** stepped tiers, each narrower than the one below, whose strength rises tier by
     tier; two split bricks; no steel.
   - **Keep:** a wall with steel crenellations along the top row, a tough central block, split
     bricks at its gate, and open courts beside it.
   - **Lattice:** a diagonal lattice of plain bricks with tough nodes.
4. **Fill targets** (1333): Terraces 45-70% of cells, Keep 55-75%, Lattice 35-55%.
5. **The checks** (1334-1337). Every level is checked:
   - it is mirror-symmetric left to right;
   - its fill is within its family's target;
   - steel is at most 10%;
   - no row is filled wall to wall with one kind;
   - every Terraces row has at least two gaps;
   - every breakable brick is reachable by a flood fill from the open space below, through
     non-steel cells.
6. **Bounded draws** (1338-1340). A draw that fails takes the next draw index, up to 64. After
   that comes the family's fixed fallback: a layout built without random draws that passes every
   check by construction.
7. **Tones** (1341-1342): the low bit of the cell's hash.
8. **Difficulty** (1343-1345):
   - Level 1 has at most 2 hits a brick.
   - Level 2 (Keep) has 3-hit bricks only in its central block, and at most 2 hits elsewhere.
   - From level 3, the share of 3-hit bricks rises by level up to a cap. No numbers are given.
   - From level 3 the ball speed also rises, but that is the step's job, and it is in tension with
     3.7 (see 10, item 13).
9. **Identity** (1346-1348). The relay publishes the generator, its version and the seed in the
   rules section. Each client regenerates and compares digests, and a mismatch refuses
   prediction.
10. **Original** (314-316). The generator refuses layouts made of full-width bands. BK4 reviews the
    images of levels 1 and 2.
11. **The example seed** is 7301 (`levels: {generator: bricks_levels@1, seed: 7301}`, 2112). The
    pinned levels 1 and 2 come "from the example's seed" (1352).
12. **The rules block** is `levels: {generator: bricks_levels@1, seed: N}`, or `{rows: KEY}` for
    hand-made levels (2045-2046). The rules carry "the generator spec and seed" (1128).

### 5.2 The top level (READING plus PROPOSED names)

```text
constants: COLS = 12, ROWS = 8, CELLS = 96, DRAWS = 64, S = uint32(lsys::stream::bricks) = 19
family_of(n) = (uint64(n) + 2) % 3        // 0 Terraces, 1 Keep, 2 Lattice
                                          //   n = 1 -> 0, n = 2 -> 1, n = 3 -> 2, n = 4 -> 0 ...
level generate_level(const rules &R, uint32 n):
    M = hash4(R.seed, S, n, 0)            // DESIGN 1323
    f = family_of(n)
    for d in 0 .. 63:                     // DESIGN 1338: 64 draws, first index 0 (READING)
        g = build[f](M, d, n)             // 96 cells: the left half drawn, the right mirrored
        if passes_all_checks(g, f):       // section 6
            return finish(g, f, M, d)
    return finish(FALLBACK[f], f, M, 64)  // DESIGN 1339-1340
finish(g, f, M, d):
    rows[r]  = the 12 chars of row r, r = 0 (top) .. 7
    digest   = cvc::sha256_hex(rows[0] + "\n" + rows[1] + ... + "\n" + rows[7])   // section 7
    tone[i]  = hash4(M, S, cell_id(c, r), d) & 1 for every cell i = 12r + c    // 5.6
    draw     = d (0..63, or 64 for the fallback); family = f
```

`n = 0` is not a level (levels count from 1). The function still returns, as Lattice. Do not
special-case it.

### 5.3 Reading values out of a hash (PROPOSED)

The design names only per-cell draws. Level-wide choices, such as the number of tiers, need an
element too. PROPOSED: each level-wide parameter k uses the stable element `cell_id(-1, k)`, a
"column" outside the grid. Then every value is still `hash4(M, S, element, d)`.

```text
field(h, i)        = (h >> (16*i)) & 0xFFFF                            // i = 1, 2, 3 only
cellhash(M,c,r,d)  = hash4(M, S, lsys::cell_id(c, r), d)               // c 0..11, r 0..7
param(M,d,k,m)     = field(hash4(M, S, lsys::cell_id(-1, k), d), 1) % m // level-wide param k
plain(M,c,r,d)     = field(cellhash(M,c,r,d), 1) % 2 == 0 ? '1' : '2'
q3(n)              = n <= 2 ? 0 : min(50, 5*(n-2))    // percent; compute in uint64 (n up to 2^32)
```

- Bit 0 of a hash is reserved for the tone (5.6). Field 1 decides strengths, field 2 decides
  promotions to 3 hits, and field 3 picks the Terraces split pair. Bits 1-15 are unused.
- Draws are made only for the **left half**, c = 0..5. The right half copies its mirror:
  `cell[r][11-c] = cell[r][c]`. So symmetry holds by construction. It is still checked.
- Write k = 5 - c for the distance from the centre line: k = 0 is columns 5 and 6, and k = 5 is
  columns 0 and 11. "Half-width w" means k < w, which is columns 6-w .. 5+w.

### 5.4 The families' constructions (PROPOSED: the design gives only 5.1's one-line descriptions)

`L[r][c]` is the left half (c = 0..5), initially all `.`, and `tough[r][c]` starts false.
`apply_strengths` and `mirror` close every family.

**Terraces** (f = 0):

```text
T     = 3 + param(M,d,0,2)                         // 3 or 4 tiers
skip  = param(M,d,1,3)                             // T == 3: the tier with 2 rows instead of 3
rows_of[i] = (T == 4) ? 2 : (i == skip ? 2 : 3)    // i = 0 is the bottom tier; sums to 8
hw[0] = 5 - param(M,d,2,2)                         // 5 or 4: columns 0 and 11 always empty
for i in 1 .. T-1:
    extra = (hw[i-1] - 2 >= T - i) ? param(M,d,2+i,2) : 0    // keeps hw[T-1] >= 1
    hw[i] = hw[i-1] - 1 - extra                    // strictly narrower than the tier below
r = 7
for i in 0 .. T-1:                                 // tiers from the bottom up
    s = (i < T/2) ? '1' : '2'                      // integer division: T=3 -> 1,2,tough;
                                                   //                   T=4 -> 1,1,2,tough
    repeat rows_of[i] times:
        for k in 0 .. hw[i]-1:  L[r][5-k] = s;  tough[r][5-k] = (i == T-1)
        r -= 1
// the two split bricks: one mirrored pair, on the filled left-half cell whose key is smallest
(rs, cs) = argmin over L[r][c] != '.' of ( field(cellhash(M,c,r,d),3), r*6 + c )
L[rs][cs] = '*';  tough[rs][cs] = false
```

This construction gives:

- All 8 rows are non-empty, and each has at least one empty cell at each wall. So every row has
  two gaps under both readings of "gap" (see 10, item 5).
- There is no steel, so reachability is trivial.
- Fill can still miss the 45% floor: for example T = 4 with widths (4,3,2,1) is 40 cells. Such a
  draw is retried.

**Keep** (f = 1):

```text
ww = 5                                    // wall half-width: columns 0 and 11 stay empty
p  = param(M,d,0,2)                       // merlon phase
wb = 1 + param(M,d,1,3)                   // the wall body is rows 1 .. wb (1 to 3 rows)
kw = 2 + param(M,d,2,2)                   // the keep's half-width, 2 or 3
L[0][5-(ww-1-p)] = '#';  L[0][5-(ww-3-p)] = '#'      // crenellations: 2 steel merlons a half
for r in 1 .. wb:  for k in 0 .. ww-1:  L[r][5-k] = plain(M,5-k,r,d)          // the wall
for r in wb+1 .. 7:
    for k in 0 .. kw-1:
        L[r][5-k] = plain(M,5-k,r,d)                                          // the keep
        tough[r][5-k] = (r < 7 and k < kw-1)                // the tough central block
    L[r][1] = plain(M,1,r,d)              // the curtain wall at k = ww-1; between keep and
                                          // curtain (columns 2 .. 5-kw) the courts stay empty
L[7][5] = '*'                             // the gate: the centre pair of the bottom row, 2 splits
```

This construction gives:

- Steel is always exactly 4 cells (two merlons a half, at c = 1 and 3 or c = 2 and 4), all in
  row 0.
- With steel only in the top row, every breakable brick is reachable from below.
- No row is full.
- Only (wb = 1, kw = 2) misses the 55% fill floor (50 cells), and it is retried.

**Lattice** (f = 2):

```text
P = 3 + 2*param(M,d,0,2)                  // period 3 or 5; odd, so the two diagonals meet IN cells
o = param(M,d,1,P)                        // phase
for r in 0 .. 7, c in 0 .. 5:
    a = (c + r + o) % P == 0              // one diagonal family
    b = (11 - c + r + o) % P == 0         // its mirror image: the lattice is symmetric for any o
    if a or b:  L[r][c] = plain(M,c,r,d);  tough[r][c] = (a and b)   // nodes are tough
```

This construction gives:

- With P = 5, the nodes are at columns 3 and 8. With P = 3, they are at columns 1, 4, 7 and 10.
- Fill is 52 or 56 cells for P = 3 (o = 0 gives 56, which fails the 52-cell ceiling and is
  retried), and 32 to 38 for P = 5 (o = 1 gives 32, which fails the 34-cell floor and is retried).
- There is no steel and no full row.
- An even period would put no node in any cell, because 2c = 11 (mod P) has no solution for even
  P.

**`apply_strengths`** (difficulty, design.md:1343-1345; the numbers are PROPOSED):

```text
for r in 0..7, c in 0..5:
    if tough[r][c]:            L[r][c] = (n == 1) ? '2' : '3'      // level 1: at most 2 hits
    else if L[r][c] == '2' and q3(n) > 0 and field(cellhash(M,c,r,d),2) % 100 < q3(n):
                               L[r][c] = '3'                       // from level 3, rising
mirror: cell[r][c] = L[r][c];  cell[r][11-c] = L[r][c]   for c in 0..5
```

This gives:

- **Level 1** (Terraces) has at most 2 hits.
- **Level 2** (Keep) has 3-hit bricks only in its tough central block, since q3(2) = 0.
- **From level 3,** a rising share of 2-hit bricks becomes 3-hit: 5% at level 3, then 10, 15 and
  so on, up to a 50% cap at level 12. Tough cells are 3 hits from level 2.

### 5.5 The fixed fallbacks (PROPOSED; checked in `levels_ref.py`, every check passes)

The fallbacks are built without draws (design.md:1339-1340). Each is the family's construction
with fixed parameters and fixed strengths. Their difficulty is fixed, so the Terraces fallback
meets level 1's limit and the Keep fallback meets level 2's.

| Family | Rows, top first | Filled | Steel | SHA-256 of the rows |
|---|---|---|---|---|
| Terraces (T=4, hw 5,4,3,2) | `....2222....` `....2222....` `...222222...` `...222222...` `..11111111..` `..1*1111*1..` `.1111111111.` `.1111111111.` | 56 (58.3%) | 0 | `633c6863289affc9073208d2d61cf4f6e0c1950786d9a08023ca396311307196` |
| Keep (p=0, wb=2, kw=3) | `.#.#....#.#.` `.2222222222.` `.1111111111.` `.1.133331.1.` `.1.133331.1.` `.1.133331.1.` `.1.133331.1.` `.1.11**11.1.` | 64 (66.7%) | 4 | `3744f0a2ddf11dac66a07d28df49cc47ad792afb991c9833b952a1d8adf58525` |
| Lattice (P=5, o=3) | `..2.2..2.2..` `22...22...22` `22...22...22` `..2.2..2.2..` `...3....3...` `..1.1..1.1..` `11...11...11` `11...11...11` | 38 (39.6%) | 0 | `abdbedd5e1ea80118addf75816d466338c68a01e0b42c3ad491b181e421eaf63` |

Keep them as `constexpr` tables. They are read-only data, so they are not singletons (the
allowlist ratchet, `ci.yml:225-238`).

### 5.6 Tones (READING plus PROPOSED)

`tone[i] = hash4(M, S, cell_id(c, r), d_acc) & 1`, computed for every cell (both halves, each with
its own `cell_id`, so tones are not mirrored and shading is uneven within a row).

- `d_acc` is the accepted draw.
- PROPOSED: 64 for a fallback. The fallback layout uses no draws, but a tone is cosmetic, and 64
  is "the next draw index" after the bounded ones.

Tones are not in the digest. They are not needed in the kernel state either, since any host can
call `generate_level(rules, state.level)` again. Return them in `level`, for example as a 96-bit
mask. Steel and split use one frame each, so their tone bit is unused.

## 6. The checks: exact criteria (integer-only)

The input is the 96-cell grid (rows top first) and the family f. A level passes when all of these
hold:

1. **Symmetry.** For all r, c: `cell[r][c] == cell[r][11-c]`, comparing the whole character, kind
   and hits.
2. **Fill.** `filled` = the number of cells != `.`; steel counts (READING: the target is "% of
   cells"). Pass iff `100*filled >= lo*96 && 100*filled <= hi*96`, with (lo, hi) = (45, 70)
   Terraces, (55, 75) Keep, (35, 55) Lattice, inclusive. In cells that is Terraces 44..67,
   Keep 53..72, Lattice 34..52. Symmetric grids have even counts.
3. **Steel.** `steel` = the number of `#`. Pass iff `100*steel <= 10*96`, that is steel <= 9.
   READING: 10% of the 96 cells, the same denominator as the fill. The alternative, 10% of the
   filled cells, is satisfied too by every PROPOSED Keep (4 steel, at least 53 filled).
4. **No full row of one kind.** For each row with no `.`: fail iff all 12 cells have the same
   kind, where kind(`1`|`2`|`3`) = plain, kind(`#`) = steel and kind(`*`) = split. READING:
   "kind" is 3.5's Kind column (design.md:235-239), so a full row mixing `1`, `2` and `3` also
   fails. That is stricter than comparing characters, and it implies it. No PROPOSED construction
   makes a full row at all.
5. **Two gaps a Terraces row** (only when f = Terraces). For every row r = 0..7:
   `count(row, '.') >= 2`. READING: a gap is an empty cell. The stricter alternative, two
   separate runs of `.`, also holds for every PROPOSED Terraces level and for its fallback,
   because every row is non-empty with empty wall columns.
6. **Reachability.** A 4-neighbour flood fill over the grid only:
   - Seed it with every non-steel cell of the bottom row, r = 7, which borders the open space
     below.
   - Expand to the up, down, left and right neighbours inside the grid that are not `#`. Empty,
     plain and split cells are all passable.
   - Pass iff every breakable cell (`1`, `2`, `3`, `*`) is visited.

   READING: the space above the grid (y 28 to 32) is not part of the flood. Counting it as an
   open row would change the result only when steel seals a breakable region from below while it
   stays open from above. That cannot happen for any PROPOSED layout, whose only steel is in
   row 0.

Expose the checks for the test, for example as
`bool check_level(const level &, std::string *why)` naming the first failed check, or as a struct
of six booleans. The family comes from `level.family`.

## 7. The digest bytes (DESIGN, design.md:1314)

"The digest is the SHA-256 of the rows joined by newlines."

- **The bytes:** the 8 rows, top first. Each is exactly 12 ASCII bytes from `. 1 2 3 # *`. They
  are joined by `\n` (0x0A) with **no trailing newline**: 8 x 12 + 7 = **103 bytes**.
- **The output:** `cvc::sha256_hex` over those bytes, which is 64 lowercase hex digits. READING:
  hex, as every other libcvc digest and the `arena.status.digest` leaf (design.md:2061), and
  lowercase, as `sha256_hex` gives.
- **What it covers:** only the rows. It does not cover tones, the draw index, the family, the
  seed or the generator name. The relay publishes the generator, version and seed separately
  (design.md:1346).
- **Hand-made levels** (9.5) use the same formula on their rows.

## 8. Hand-made rows and `fuzz_arena_level` (design.md:1364-1369)

**DESIGN.**

- A level file is JSON beside the document, loaded with `data:` and the `json` decoder. Its rows
  go into the rules section itself, so clients need no file.
- Turning rows into a grid is a parser that untrusted bytes can reach, so it gets the fuzz
  harness `fuzz_arena_level`.
- No file format and no decoder are added.

**PROPOSED API:**

```cpp
bool parse_level_rows(const std::vector<std::string_view> &rows, level &out, std::string *why);
```

It accepts exactly 8 rows of exactly 12 bytes from `.123#*`. It fills `out`'s cells and digest
(the same 103-byte formula), sets `family = hand-made` and `draw = 0`. Anything else is refused
with `why`: a count, a length, or a byte (give its row, column and value).

READING: the generator's six checks are its own acceptance tests and are not imposed on hand-made
rows, which may be asymmetric. One extra refusal is still worth having: **no breakable brick at
all**. With none, the level would end at its serve, and a list of such levels would cycle every
banner.

**The harness**, as `fuzz_canvas_list.cpp` and `src/cvc/tests/fuzz/fuzz_harness.h` do it: an
`extern "C" int LLVMFuzzerTestOneInput(const uint8_t*, size_t)` plus
`std::vector<std::string> cvc_fuzz_seeds()`.

- **The input** is split at `\n` into rows and passed to the parser.
- **Invariants beyond not crashing:**
  - A refusal has a non-empty `why`.
  - An acceptance re-serializes to exactly the input bytes. The input then had exactly 7 `\n`.
  - The accepted level's digest equals `cvc::sha256_hex` of the input.
- **Seeds:** the rows of generated levels 1 to 3 for seed 7301, the three fallbacks, and a few
  invalid inputs.
- **Wiring:** `cvc_add_fuzzer(fuzz_arena_level)` in `src/cvc/tests/fuzz/CMakeLists.txt`. The
  helper is at lines 23-38, which also add the smoke test `fuzz_arena_level_smoke` with label
  `fuzz`.

## 9. Tests 15 and 16, and reference values

**Test 15** (`arena_levels_test.cpp`, design.md:1726-1728) requires:

- **(a)** The digests of levels 1 and 2 pinned, with seed 7301 (design.md:1352, 2112), and the
  families checked: Terraces for level 1, Keep for level 2.
- **(b)** For levels 1 to 1000: each resolves within the 64 draws (`draw` 0..63) or by its
  fallback (`draw == 64`).
- **(c)** Each of those levels passes all six checks of section 6. Two gaps a row applies only to
  Terraces.

Also worth asserting (not in the design's list, but each comes straight from 5.1):

- The three fallbacks pass every check directly. In the Python model, 6,000 levels (seeds 7301,
  0, 1, 42, 2^64-1 and 123456789, levels 1 to 1000 each) never needed one. The worst draw index
  was 8 for seed 7301 and 6 for the other seeds. So the fallback path is reachable only through
  an exposed `fallback_level(family)` or a test seam.
- Level 1 has no `3`.
- Level 2's `3` cells are only in its central block.
- `digest == sha256_hex(rows joined by "\n")`.
- Generating twice gives the same `level`.
- Pin the rows of levels 1 and 2 as well as the digests, so a failure is readable.

**Test 16** (design.md:1729): "Two apps on two threads generate the same digests". Follow the
house two-app pattern (as in `ariadne_canvas_geometry_test.cpp:748-780`): `for (int order = 0;
order < 2; ++order)`, two `cvc::app`s and two `std::thread`s, started in both orders. Each thread
generates levels 1..N with seed 7301, and the two lists must be equal to each other, to a
single-threaded run and to the pinned digests. This proves the generator keeps no static mutable
state, such as a cache.

`generate_level` takes no app. If the 9.4 registration is brought into BK1, test 16 can generate
through each app's `bricks_levels` instead (see 10, item 15).

**Reference values from `levels_ref.py`.** They are valid only if the code follows 5.2-5.6
exactly. Use them to cross-check, then pin what the C++ produces.

| Value | Result |
|---|---|
| `cell_id(-1,k)`, k = 0..5 | 0x1, 0x9, 0x21, 0x29, 0x81, 0x89 |
| `cell_id(0,0)` | 0x0 |
| `cell_id(5,3)` | 0x6c |
| `cell_id(11,7)` | 0x1bc |
| `M(1) = hash4(7301,19,1,0)` | 0x6a6c836624fa06a0 |
| `M(2) = hash4(7301,19,2,0)` | 0x0eb983755ef8b3e1 |
| `M(3) = hash4(7301,19,3,0)` | 0x26ed89e5d1df3d41 |

Levels for seed 7301:

**Level 1**, Terraces, draw 0 (T=4, hw 5,4,2,1). The tone bits of row 7 are `011000110011`.

```text
.....22.....
.....22.....
....2222....
....2222....
..11111111..
..*111111*..
.1111111111.
.1111111111.
```

`sha256 6eba073629c378b2d14bbe79e03a996a869ced28081738c517a63f0df7f3b5a7`

**Level 2**, Keep, draw 0 (p=1, wb=3, kw=3). Its 3-hit cells are rows 4-6, columns 4-7.

```text
..#.#..#.#..
.1212222121.
.1212112121.
.1121221211.
.1.133331.1.
.1.133331.1.
.2.233332.2.
.2.11**11.2.
```

`sha256 0286dc9883a25ffe38aac7a149598aa3b8c9967ea507572ef6518972eb5266a9`

**Level 3**, Lattice, draw 1 (draw 0 failed the fill check).

```text
.3..3..3..3.
1.22.22.22.1
1.12.22.21.1
.3..3..3..3.
1.21.11.12.1
1.11.22.11.1
.3..3..3..3.
2.22.11.22.2
```

`sha256 7b1f35d1b2bdbedc60ee69e7b41b53a160e2f0f663d9c4e80d62de4b0c70c024`

**The gate.** `arena_gate_test` plays two levels (design.md:1733-1734), so its pinned per-step
hashes depend on the level grids. Freeze the generator before recording the gate trace.

**Build wiring for the level code:**

- Add `arena_levels.cpp` (with `arena_step.cpp` and `arena_codec.cpp`) to
  `_cvc_exact_math_sources`, now at `src/cvc/CMakeLists.txt:788-798`; the design cited 780-796.
- Add the new sources to the library's source lists.
- Add `arena_levels_test.cpp` in `src/cvc/tests/CMakeLists.txt`.

## 10. Ambiguities, and the readings chosen

1. **The draw index range.** "Up to 64" is read as indices 0..63, which is 64 draws, as test 15's
   "within the 64 draws" says. The first draw is 0, as in rng.h's own uses.
2. **The level index base.** n is the 1-based level number (levels 1 and 2, "for levels 1 to
   1000", `arena.levels.<n>`). The family is `(n+2) % 3` in uint64. n = 0 is not a level but
   still returns.
3. **Level-wide draws.** The design names only per-cell draws. PROPOSED: the element
   `cell_id(-1, k)` for parameter k (5.3).
4. **Fill counts steel.** The fill target is "% of cells", so any non-`.` cell counts.
5. **"Gap" is an empty cell.** The stricter reading, two separate runs, is also met by every
   PROPOSED Terraces row. With 12 columns and symmetry, "at least 2 empty cells" is the same as
   "not full".
6. **The steel share's denominator** is read as 96 cells (at most 9). The PROPOSED Keep's 4 steel
   also meets 10% of the bricks.
7. **"One kind"** is 3.5's Kind: plain, steel or split. A full row of mixed `1`/`2`/`3` therefore
   fails.
8. **The reachability flood** covers the grid only. It is seeded from row 7, uses 4 neighbours and
   does not pass through the space above the grid.
9. **"Strength rises tier by tier"** is read as non-decreasing upward, with the top tier tough.
   Strictly rising is impossible: 4 tiers cannot each be stronger with strengths 1 to 3, and
   level 1 caps strength at 2.
10. **The rising 3-hit share and its cap have no numbers** in the design. PROPOSED: 5% a level
    from level 3, capped at 50%, applied to non-tough 2-hit cells.
11. **Which hash gives a tone.** READING: the cell's own hash at the accepted draw. PROPOSED: draw
    64 for a fallback. For hand-made levels the design is silent; one choice is `M(n)` from the
    rules' seed (0 if none) at draw 64.
12. **The fallback is fixed and does not follow the rising difficulty.** It is never reached in
    practice, as 9 shows.
13. **When the speed rises.** 9.2 says "from level 3 ... the ball speed rises"
    (design.md:1344-1345), but 3.7 and 7.7 say each level starts 5% faster than the one before,
    capped at 80% of the maximum (design.md:266-267, 1085-1086), which makes level 2 already faster.
    This is the step's, not the generator's. The most consistent reading is 3.7/7.7: level n starts
    at min(11 x 1.05^(n-1), 16), computed by repeated multiplication in doubles.
14. **Hand-made levels.** Which rules field holds them, how n indexes them, and what follows the
    last one are all unspecified (9.5 is "later"). BK1 needs only the parser and the fuzzer.
15. **`register_data_generator` as `bricks_levels`** (9.4) is in no phase's list. It is core
    (`inc/cvc/ariadne/data.h:198-199`: `void register_data_generator(cvc::app &app, const
    std::string &name, DataGenerator generator);`) but needs an app and the data store. Most
    consistent: BK3b, which first puts an arena on an app. BK1 keeps `generate_level` pure so the
    registration can wrap it.
16. **Rule overrides of `brick_w` and `brick_h`** (appendix A, design.md:2048) do not touch the
    generator, since the grid is always 12 x 8. Where the grid sits when they change is the
    step's question; the design gives y 22 to 28 only for the defaults.
17. **The version.** Any change to a draw, a constant, a check, a fallback or the digest bytes
    changes the pinned digests. Since identity is (generator, version, seed) plus the digest
    (design.md:1346-1347), such a change must ship as `bricks_levels@2`, with `@1` kept.

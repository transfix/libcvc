# BK1 digest: the snapshot codec, the gate, the bench, the fuzzers, and the wiring into libcvc

*About this file.* This is one of the three implementation digests that BK1, Tierwall's arena kernel
(`inc/cvc/ariadne/arena.h`), was built from; the others are `ARIADNE_CANVAS_CV10_BK1_RULES.md` (the
step's rules) and `ARIADNE_CANVAS_CV10_BK1_LEVELS.md` (levels and the generator). It was written
from `ARIADNE_CANVAS_CV10.md` as it stood at 6926def2d (#2120), called `design.md` below: `d:N` and
`design.md:N` are that file's line N at that commit (read it with `git show
6926def2d:docs/roadmap/ARIADNE_CANVAS_CV10.md`). The design wins where a digest differs from it.
Every PROPOSED reading of the three digests was taken, and the rules digest's A9 is decided as the
aimed bot (`detail::bot_drive` in `arena.h`; the design's section 15, BK1's as-built note). BK1's
code review changed some things since: `build_rules` refuses more than the rules digest's 2.2 lists
(`brick_w` or `brick_h` under `2 * ball_r`, a held ball past the walls, `level_cap_share` over 1); a
control event's pid must pass `make_pid` (at most 63 bytes), and an event whose pid does not is
neither applied nor logged; the rules digest's A39 contract is asserted in debug builds; and the
gate takes the infra digest's A8 alternative, each rate's chain of step hashes every 120 ticks,
as Joe chose (2026-12-27). "The step digest" is the rules digest. Where this file's open readings
(Part 4) differ from the rules digest's, the rules digest's were built: a control event carries its
pid as text (rules A1, not A5 here), and the event log is a ring of the last 16, never cleared
(rules A34, not A11 here). A8's alternative trace is about 20 KB, against 2.1 MB for every step's
hash. Code comments cite this file's readings as "spec_infra AN".

Scope: what BK1's implementers need, besides the code, for `arena_codec.cpp`, test item 14 of
`arena_test.cpp`, `arena_gate_test.cpp` (item 17), `fuzz_arena_snapshot`, `fuzz_arena_level`,
`arena_bench`, and every CMake/CI/house-style rule the six new files must meet. Kinematics, levels
and seat rules are covered only where the codec, the hash or the gate depend on them.

**Citations.** `design.md:N` is line N of `docs/roadmap/ARIADNE_CANVAS_CV10.md` at 6926def2d, read
with every Q1-Q15 answered (a). The same text is in the checkout as
`docs/roadmap/ARIADNE_CANVAS_CV10.md`, with lines shifted: design 28-1592 is repo +4, design
1593-1683 is repo +8 (+9 from 1684), and design 1690 onward is repo +22 (design 1691, "BK1, the
kernel", is repo 1713). Code citations are `path:N` in a checkout at cf4aa2025 (merged as a3d3996cd,
#2145; master 65ebc389e plus the CV10 docs edit). The design's own code line numbers were taken at
62bfc9350; where they moved, both are given.

---

# Part 1: what the design says

## 1. The snapshot (6.6, design.md:847-876)

### 1.1 The leaves, and who writes them

The relay writes `conf.rooms.<room>.arena.snap` **every snapshot tick, all leaves in one batch**
(design.md:849):

| Leaf | Holds | Source |
|---|---|---|
| `tick` | the tick T the snapshot is of | design.md:853 |
| `dyn` | the encoded dynamic state at T: paddles, balls (with touch masks and colours), score, lives, level, phase, timers, seats, holds and lanes, each seat's input in force, each seat's last applied intent stamp, and the control events applied since the last snapshot | design.md:854 |
| `bricks` | each cell a nibble, with T | design.md:855 |
| `rev` | a change counter, written last; writes reach clients in order, so a client watches `rev` | design.md:856 |

- **Period:** `round(hz / 30)` ticks, i.e. 30 Hz at every allowed rate (design.md:858): 2 ticks at
  60 Hz, 4 at 120, 8 at 240. The allowed rates are 60, 120 (default) and 240 only
  (design.md:880-884, 2039-2040).
- **Bricks** are written only on snapshot ticks, in the same batch as `dyn` and before `rev`
  (design.md:859-860). **A client restores a snapshot only when the ticks in `dyn` and `bricks`
  are equal**, so it never pairs states the relay never had (design.md:860-861). So both `dyn`
  and `bricks` carry T inside their own encoding.
- **The codec** (`arena_codec.cpp`, N1) works in memory; **doubles travel as the 16 hex digits of
  their bits, fixed width and exact** (design.md:862-863). Its decoder has a fuzz harness, "since
  bytes from the relay reach it" (design.md:863-864).
- **Size target:** about 1 KB of `dyn` with 8 balls and 4 paddles, about 30 KB a second a client
  (estimated) (design.md:865-866).
- Fallbacks if the tree cannot carry 30 Hz (15 Hz snapshots, then a fast-lane kind) are BK6's
  (design.md:867-872); nothing in BK1.

**Who owns what (BK1 vs later).** BK1 writes the codec, the state it encodes and `hash`
(design.md:1150-1154, 1692). The leaves themselves, the batch, `rev` and "snapshot ticks only"
are `arena_world`'s server role in BK3a (design.md:799-803; BK3a test 4, design.md:1776). `rev`
is not kernel state and is not encoded by BK1. The `tick` leaf duplicates T, which is also inside
`dyn` and `bricks`. Prediction and reconcile (design.md:894-918) are BK6's; BK1 only has to make
them possible (round trip bit for bit, hash, acknowledged stamps, event log).

### 1.2 What prediction needs from the snapshot (6.8, design.md:894-918), so the codec carries it

- The client keeps its predicted hash at each tick in a ring and compares it with the
  snapshot's at T (design.md:903-904). The snapshot need not carry a hash: `hash(decode(...))`
  gives it (design is silent on a hash leaf; do not add one).
- On a mismatch it restores the snapshot and replays T+1..N "with the seats' inputs in force at T
  and the snapshot's control events applied"; its own proposals newer than **the stamp the relay
  acknowledged for its seat** are re-applied at max(stamp, T+1) (design.md:904-908). Hence `dyn`
  holds each seat's input in force and each seat's last applied intent stamp (design.md:854), and
  test 14 round-trips "control events and acknowledged stamps included" (design.md:1721-1722).
- A replay is about (round trip / quantum) + 4 steps (design.md:909); the bench's "16-step
  replay" (design.md:1172, 1432) is that.
- Agreement: with steps that agree bit for bit (7.8), a correct prediction reconciles for free
  (design.md:916-918).

### 1.3 What the state must hold (everything `dyn` + `bricks` must round-trip)

The interface's own list (design.md:1146-1148): "plain data: tick, phase, level, cells, balls
(ids, touch masks), paddles, the player table, seats, holds (absolute ticks), lanes, score, lives,
charges, game timers (remaining ticks), counters, last stamps; no pointers". Expanded from the
rules that need each field (semantics belong to the step digest; the codec must carry all of it):

| Field | Why it exists | Lines |
|---|---|---|
| `tick` (u64) | the state's tick; `inputs.tick` | 853, 1142, 1146 |
| phase | serve/play, level cleared, game over, attract; the design never enumerates phases (see Ambiguity A6) | 854, 1146, 263-269, 285-289, 296-299 |
| paused flag, who paused, resume countdown (remaining ticks, 1 s) | pause banner names who; resume counts down 1 s | 273-279, 1163-1164 |
| banner kind + remaining ticks | "Level n cleared" 2 s; "Game over" 3 s; title in attract | 265-266, 287, 296 |
| level index (u32) | `generate_level(rules, index)`; speed +5% a level | 854, 1152, 1085-1086 |
| cells (96, 12 x 8) | `bricks` leaf; kind, starting hits and hits left (see 1.4) | 855, 1004, 1311 |
| balls: fixed array of up to 8 | cap 8, spawns beyond dropped | 227, 1074 |
| per ball: id | from a counter, never reused within a game; step in id order | 228-229, 1074 |
| per ball: position x, y; velocity vx, vy (doubles; z = 0) | the sweep | 1031-1055, 1092 |
| per ball: touch mask (4 bits) | pass bonus: seats whose paddles touched since it last broke a brick | 252-255 |
| per ball: colour (seat of last toucher; server's at serve; breaker's for a split ball) | drawing, stats credit | 230-231, 256-257 |
| per ball: held-on-paddle (which seat) | serve: each seated paddle holds `serve_balls` balls on its top face | 209-216 |
| per ball: bricks hit since serve | +2% speed per 10 bricks, reset at the serve | 1085 |
| per ball: anti-loop clock (remaining ticks, `unstick_s`) | 3.11 | 307-310, 1163 |
| per ball: "passed an occupied upper lane" | a goalie save | 399-400 |
| next ball id counter | ids never reused | 228 |
| paddles: x per seat | paddles keep x across re-layout | 367, 1024-1027 |
| seats s1-s4: mode {empty, player, bot, held}, player, hold deadline (absolute tick) | `held: a bot until a tick`; `held:<pid>:<tick>` | 819, 1131, 1147, 1162 |
| player table: small integer to pid | `player_input.player`, "join and watch carry a pid the state then maps" | 1133, 1139, 1147 |
| watchers, in roster (pid) order | a full room's watcher takes a seat when one frees | 410-411, 825-826 |
| lanes: the seat in each lane slot, bottom first | `arena.lanes` "4,3" | 820, 339-341 |
| pending re-layout and its deadline (at most 2 s after the change) | safe point | 365-368, 385-387 |
| score, lives, next extra-life threshold | lives 3, +1 every 1000 points up to 5 | 245-261 |
| rescue charge (0 or 1), team bricks-broken counter (mod 20), rescue active (remaining ticks, 2 s) | the goalie's charge | 401-404, 1163 |
| autolaunch timer per seat holding a ball (remaining ticks, `autolaunch_s` 4; 0 turns it off) | | 215-216, 1163 |
| per-seat statistics: bricks broken, returns, saves | lane tags, game over | 256-257, 400 |
| attract-mode flag | | 296-299 |
| each seat's input in force (axis64, launch) | `dyn` | 854 |
| each seat's last applied intent stamp | `dyn`; acknowledged stamp for the replay | 854, 906-908, 1148 |
| control events applied since the last snapshot (each with its tick) | `dyn` | 854, 905-906 |
| counters: the K-hit counter | asserted 0 in normal play | 1052-1054, 1148 |

### 1.4 The `bricks` nibble

"each cell a nibble, with T" (design.md:855). The design does not give the mapping (Ambiguity
A3). Score needs a brick's **starting** hits ("10 times its starting hits", design.md:247) and the
drawing shows lost hits as cracks (design.md:237), so a cell must carry kind, starting hits and
hits left. That fits in one nibble (9 values). Most consistent reading, so a snapshot is
self-contained and needs no level lookup:

| Nibble | Cell |
|---|---|
| `0` | empty (`.`) |
| `1` | plain 1, 1 left |
| `2` | plain 2, 2 left |
| `3` | plain 2, 1 left |
| `4` | plain 3, 3 left |
| `5` | plain 3, 2 left |
| `6` | plain 3, 1 left |
| `7` | steel (`#`, never breaks) |
| `8` | split (`*`, 1 hit) |
| `9`-`f` | refused by decode |

Kinds from 3.5 (design.md:235-241). A brick's tone is the low bit of its cell's hash
(design.md:1341), so it is not state. The grid is 12 x 8 fixed in `bricks@1` (design.md:1004, 1311),
so the leaf is T plus exactly 96 nibbles (cell order: say it, e.g. top row first as the level's rows
are, design.md:1312); decode refuses any other count.

## 2. Format, versioning and refusal (what the design fixes, and the readings it leaves)

**Fixed by the design:**
- In memory; doubles as 16 hex digits of their IEEE bits, fixed width, exact (design.md:862-863).
  This makes it a text format (the leaves are strings in the state tree).
- `std::string encode(const state &)` and `bool decode(std::string_view, state &, std::string
  *why)`, "fuzzed" (design.md:1153-1154).
- Round trip bit for bit, control events and acknowledged stamps included; a hostile string is
  refused with a reason (test 14, design.md:1721-1722).
- `dyn` and `bricks` each carry T; a pair with unequal ticks is not restored (design.md:860-861).

**Silent; most consistent readings (say so in the code's comments):**
1. **Canonical text.** One encoding per state: a fixed field order, lowercase hex, no optional
   whitespace, no leading zeros on decimal integers (or all integers as fixed-width hex). Decode
   refuses anything else. Then `encode(decode(x)) == x` for every accepted `x`, which the fuzzer
   asserts, and the relay's `dyn` can be compared byte for byte. Hex digits as in
   `plant_gate.cpp:108-112` (`%016llx`, lowercase); format doubles from `std::memcpy` of the bits,
   never `%a`, `%g` or iostreams.
2. **A format tag** at the start of `dyn` and of `bricks` (e.g. the kernel's name, `bricks@1`, or a
   short tag), refused with "unknown snapshot format" when it differs. The design names the kernel
   `bricks@1` (design.md:718, 754-758) and the plant gate's trace carries
   `kFormat = "cvc.plant.gate/1"` (`plant_gate.cpp:62`), but says nothing about a snapshot version.
3. **Strings** (pids in the player table and in join/watch log entries) are the only free text.
   Encode them so no byte can break the framing: hex of the bytes, or a length prefix. Cap the
   length (design silent; a pid is "one identifier, no '.', and does not begin with '_'",
   `inc/cvc/ariadne/conference/room_write_gate.h:34-35`, on paths of at most 512 bytes, `:45`).
   Refuse empty pids, control bytes and '.'.
4. **Two leaves from one codec.** The sketch's single `encode` returns one string, but 6.6 writes
   `dyn` and `bricks` as two leaves (design.md:851-861) and BK3a writes them separately
   (design.md:1776). The sketch is "a sketch" (design.md:1123). Most consistent: `arena_codec`
   produces the two leaf strings (each self-contained, each with T) and decodes a pair, refusing
   unequal ticks; the sketch's `encode`/`decode` of one string is the pair joined by a separator
   neither leaf can contain (e.g. `'\n'`), which the gate's mid-run copy and test 14 use. See
   Ambiguity A1.
5. **Refusal leaves `state` untouched** (decode into a temporary, assign on success), as
   `parse_canvas_color` documents ("False, `out` untouched", `inc/cvc/ariadne/canvas.h:65-67`).
   `why` gets one short reason naming the field ("ball 3: non-finite vx", "bricks: 95 cells, want
   96", "tick 1200 in dyn, 1196 in bricks", "unknown snapshot format", "trailing bytes").
6. **What decode refuses** (structural, no rules needed): wrong tag; truncation; trailing bytes;
   bad hex or uppercase; non-finite doubles (NaN, +-Inf bits); more than 8 balls; duplicate or
   unordered ball ids; a ball id at or above the next-id counter; a seat index outside 1..4; a seat
   mode outside the enum; a player number not in the table; a table larger than its cap
   (`std::uint8_t`, design.md:1133); an axis outside -64..64 (design.md:1134); a touch mask above
   15; a colour above 4; lanes that are not the occupied seats by rank, bottom first
   (design.md:339-341); lives outside 0..5 (design.md:258); a rescue charge above 1
   (design.md:401-402); a control-event kind outside the six (design.md:1138); an event log longer
   than its cap; a cell nibble 9-f; a bricks count other than 96; unequal ticks. Accept `-0.0` and
   subnormals (the step can produce them).
7. **Geometry bounds need the rules** (field size, `ball_max`, paddle width), and the sketch's
   `decode` takes no rules. A finite but huge position or speed decodes, and the next step can
   overflow to Inf or walk a huge DDA. Most consistent: decode (or a validate step the caller must
   call before stepping a decoded state) also refuses positions outside the field grown by a
   margin, speeds above `ball_max`, paddles outside `[hw, 24 - hw]` and timers above what the
   rules can produce, which needs `const rules &`. See Ambiguity A2.
8. **Caps** against hostile sizes: refuse a `dyn` longer than a fixed cap (the design's ~1 KB
   estimate, design.md:865, suggests e.g. 16 KB) before parsing.

## 3. The hash

`std::uint64_t hash(const state &)` (design.md:1151). The design fixes no algorithm. Most
consistent: plant_gate's FNV-1a 64 over the IEEE bits (`plant_gate.cpp:95-106`: offset basis
1469598103934665603, prime 1099511628211, each double's 8 bytes low byte first), walking **every
field the codec encodes** in the codec's order (integers at fixed width, bools as one byte,
strings length-prefixed). Everything in the state is hashed, the event log and stamps included:
any event changes the state anyway, so a client whose prediction lacks one mismatches and
restores, which is the intended behaviour (design.md:903-908, 919). Test: `hash(decode(encode(s)))
== hash(s)` for every state the tests and the gate produce. Interpolation is not in the hash
(design.md:1304-1305).

## 4. Determinism rules (7.8, 7.5, 7.1, 6.7)

- **Arithmetic.** Doubles; only `+ - * /` and `sqrt`; no FMA contraction; the kernel's sources on
  the exact-math list (design.md:1090-1091; code in Part 2 a). `std::sin`/`std::cos` differ by an
  ULP between libms; angles are rules numbers (design.md:1067-1070). If degrees ever arrive, convert
  with `cvc::algo::det::sincos` when the rules are built, never in the step (design.md:1069-1070).
  Also exact and allowed: `std::floor`, `std::fabs`, `std::copysign`, `std::fmin`/`fmax`,
  `std::round`, integer conversions. Not allowed: `std::hypot`, `pow`, `exp`, any libm
  transcendental (`det_math.h:13-27`).
- **Vectors.** `physics::vec3` with z = 0 (design.md:1092-1093); its operators round each product
  themselves (`inc/cvc/physics/types.h:38-92`). Any inline helper in `arena.h` that multiplies
  and adds compiles in the caller's TU with the caller's flags (`src/cvc/CMakeLists.txt:880-881`;
  `inc/cvc/algo/rounded.h:20-24`): keep floating-point code out of the header, or wrap each
  product in `cvc::physics::detail::rounded` / `cvc::algo::rounded`.
- **Randomness.** None in the step; the generator uses `lsys::hash4` (design.md:1094-1095).
- **Inputs** are integers: 64ths of the axis, booleans, control events; bots are pure functions of
  the state (design.md:1096-1097, 1165-1167). `axis64` is positive to the right
  (design.md:1134); the intent's `steer` is positive to the left and "the kernel negates it"
  (design.md:650, 660-662), but that conversion is BK3a's, not the kernel's.
- **A fixed step:** whole quanta of the holon's clock, never a variable `dt`; pacing decides when
  steps run, never which (design.md:989-993). `dt = 1.0 / hz` is the same bits as the holon's
  quantum (`sim_quantum`, `inc/cvc/core/sim_tick.h:88`: `kSimQuantum = 1.0 / 120.0` at `:50`).
- **Every timing is in seconds** in the rules (`autolaunch_s` 4, `hold_s` 20, `stall_s` 2,
  `unstick_s` 10, the 1 s countdown, banners 2 s and 3 s, the 2 s rescue, the 2 s re-layout
  limit) and is turned into whole ticks **once, when the rules are built** (design.md:890-892,
  1017, 1128-1129). The rounding rule is silent: `round(s * hz)` is exact for the defaults at
  60/120/240; do it in a kernel `.cpp` (exact list), not inline in the header.
- **Total orders.** Ties by t, then kind (wall, steel, brick, paddle), then id
  (design.md:1045-1046); balls in id order (design.md:1074); two requests in one pump in roster
  (pid) order (design.md:825-826). Consequences the design does not spell out but the gate enforces:
  never iterate an `unordered_*` container in the step, the codec or the hash; never `std::sort`
  with ties (libstdc++, libc++ and MSVC's STL order ties differently): give every comparison a total
  order or use `std::stable_sort`.
- **No clock** in the kernel; the bench alone reads `steady_clock`.
- **Not copied:** the avatar drive's `std::cos`/`std::sin` (design.md:1115-1116); the document
  language's `math.sin`/`math.cos`/`math.random` (design.md:1117-1119).
- **Why exact and not a tolerance:** one ULP can turn a hit into a miss (design.md:1112-1114).

## 5. The interface sketch (7.9, design.md:1121-1172), verbatim, and what it leaves open

```cpp
namespace cvc::ariadne::arena {
struct rules;        // field, sizes, speeds, angle_k, min_vy_share, split and unstick constants,
                     // lives, serve_balls, bots, the generator spec and seed (7.2, 9); timings
                     // in seconds turned into ticks once, here, at the rate
struct level;        // the brick grid, cols x rows cells, and its SHA-256 digest
enum class seat_mode : std::uint8_t { empty, player, bot, held };  // held: a bot until a tick
struct player_input {    // what a participant's intent becomes
  std::uint8_t player;   // the small integer the state maps to the pid
  std::int8_t axis64;    // -64..64, positive to the right (5.3)
  bool launch;           // held
};
struct control_event {   // stamped at a tick by server_pump, or by the local holon
  enum class kind : std::uint8_t { join, watch, leave, stall, pause, resume } k;
  std::uint8_t player;   // join and watch carry a pid the state then maps
};
struct inputs {
  std::uint64_t tick;
  std::vector<player_input> players;   // in force at this tick, by player
  std::vector<control_event> events;   // applied before the step, in order
};
struct state;        // plain data: tick, phase, level, cells, balls (ids, touch masks), paddles,
                     // the player table, seats, holds (absolute ticks), lanes, score, lives,
                     // charges, game timers (remaining ticks), counters, last stamps; no pointers
struct events;       // bricks hit and broken, balls lost, saves, rescues, phase changes
void step(const rules &, state &, const inputs &, events &);  // bots computed inside
std::uint64_t hash(const state &);
level generate_level(const rules &, std::uint32_t index);
std::string encode(const state &);                              // the snapshot (6.6)
bool decode(std::string_view, state &, std::string *why);       // fuzzed
}
```

- Ownership: the kernel alone owns seats, holds, lanes, re-layout, pause and the bots; a restart
  is the kernel's own (design.md:1158-1161).
- Timers: hold deadlines are absolute ticks and run on while paused; autolaunch, banners, the
  rescue, the resume countdown, the speed-up and the anti-loop clock are remaining ticks that do
  not decrease while paused (design.md:1162-1164).
- `arena.h` is core, GL-free, "standard library only" (design.md:1123). `physics::vec3` lives in a
  std-only header (Part 2 j), so including `<cvc/physics/types.h>` keeps that promise in spirit.
- Gaps the codec and the gate hit: Ambiguities A1, A2, A4, A5 below.

## 6. The gate (7.8 and BK1 item 17)

What the design requires (design.md:1098-1111, 1733-1736):
- `arena_gate_test` follows `plant_gate_test` (WORLDS 1630-1650; in this checkout
  `docs/roadmap/ARIADNE_WORLDS.md:1634-1652`).
- **Four bots plus a recorded input script for one seat**, with **joins, a leave, a stall and a
  pause** in it; **two levels**; **36,000 ticks**; **hashed every step against pinned hashes never
  re-baselined for a platform**; at **60, 120 and 240 Hz**.
- **A copy decoded from a snapshot mid-run must step to the same hashes.**
- A plain `main()`, as `plant_gate_test` is, "since googletest has no wasm build"
  (design.md:1101-1103; that physics-wasm build has `-DCVC_BUILD_TESTS=OFF`, so no gtest there,
  though other wasm lanes now build gtest: `src/cvc/CMakeLists.txt:3870-3881`).
- **Natively** (ctest on every lane) **and as wasm in `physics-wasm`** with 7.8's wiring:
  `add_executable` + `cvc_setup_physics_replay` in the non-test block of `src/cvc/CMakeLists.txt`
  and beside `plant_gate_test` in `src/cvc/tests/CMakeLists.txt`; its target in the job's
  `--target` list; a `node build-wasm/bin/arena_gate_test.js` step after the plant gate's; the
  kernel's paths in the job's filter; `ci.yml` stays CRLF (design.md:1104-1111). Exact edits in
  Part 2 c.

How to build it, from `plant_gate.cpp` (read in full, Part 2 c), filled in where the design is
silent:
- **Program shape.** `main(argc, argv)`: `arena_gate_test <trace.json>` replays,
  `arena_gate_test --record <trace.json>` records (`plant_gate.cpp:481-493`). Record runs each rate
  twice and refuses to write when the two runs differ or the restored copy diverges
  (`plant_gate.cpp:340-350`). A format constant like `"cvc.arena.gate/1"` (`plant_gate.cpp:62`),
  a `recorded_on` platform string (`plant_gate.cpp:71-93`, copy `platform()`).
- **Per rate** (the plant gate's "kernels" become rates; Ambiguity A9 on the tick count): run
  36,000 ticks, hash after every step,
  compare to the trace; report the first differing tick with both hashes; print one machine line
  per rate, e.g. `[arena-gate] {"hz":120,"platform":"...","recorded_on":"...","exact":true,
  "first_diff":0,"steps":36000,"restore":true,"levels":N,"k_hits":0}` (pattern of
  `plant_gate.cpp:442-446`), then `ok` / `FAIL` lines; exit 0 when every rate holds, 1 on any
  failure or a bad trace. There is no dependency to skip on, so no 77 (plant_gate uses 77 only
  when no kernel can run, `plant_gate.cpp:467-470`).
- **The gate is `exact` only.** No `bounded` mode (design.md:1112-1114).
- **The mid-run copy.** At the midpoint (plant_gate restores at step 540 of 1080,
  `plant_gate.cpp:65-67, 231-249`), `encode` the state, `decode` it into a fresh state, step the
  copy to the end with the same script, and require its hashes to equal the run's own from there
  (`restore_ok`). Better coverage: pick a tick where the event log is non-empty, a seat is held
  and the game is paused or counting down, so the codec's stamps, holds and log are exercised.
- **The script** is code, a pure function of the tick, as plant_gate's `driver(step)` is
  (`plant_gate.cpp:126-161`): a table of times and actions for the scripted seat's `axis64` and
  `launch`, and of control events. So that the same script runs at every rate, write its times in
  whole milliseconds and convert with integers (`tick = ms * hz / 1000`), never with doubles
  (design.md:890-892's "every timing in seconds"; the method is a reading).
- **Rules for the gate** (design silent beyond "four bots"; see Ambiguity A7): `bots: [1, 2, 3]`
  as document bots, the scripted participant's seat 4 by the fill rule (design.md:349-351),
  attract mode until the first join (design.md:296-299, 391-392) so all four lanes start as bots,
  `serve_balls: 2` so eight balls are in play and the ball cap is exercised (design.md:300-302), the
  example's seed 7301 (design.md:2112) so levels 1 and 2 are the pinned Terraces and Keep
  (design.md:1352-1353). A script that touches every event kind: join (restart from attract), pause
  and resume (the 1 s countdown), a leave (bot holds for `hold_s` = 20 s), a rejoin within the hold,
  a stall (the same as a leave, design.md:1714), a rejoin by proposal (design.md:844-845), and
  optionally a second pid joining a full room to watch. Assert in the gate that level 2 is reached
  at each rate and that the K-hit counter stays 0 (design.md:1052-1054); otherwise the gate does
  not cover what it claims.
- **Trace.** `src/cvc/tests/data/arena_gate_trace.json`, recorded once and checked in, path in a
  CMake variable beside `CVC_PLANT_GATE_TRACE` (`src/cvc/CMakeLists.txt:3803`) and passed by
  ctest and by the CI node step. Literal reading: every step's hash at every rate, 108,000 hex
  strings, about 2.1 MB in plant_gate's layout (six a line, `plant_gate.cpp:353-355`); see
  Ambiguity A8 for the smaller alternative.
- Reading JSON: plant_gate uses Boost.PropertyTree (`plant_gate.cpp:41-42, 380-421`); boost is in
  the physics-wasm deps (`ci.yml:394`). For 108,000 entries a hand-rolled reader of the fixed
  layout is faster; either is deterministic.
- **Speed.** 3 x 36,000 steps plus the copies at a few microseconds a step is well under a
  second natively; the CI node step's `timeout-minutes: 10` (`ci.yml:437`) is ample.

## 7. Test item 14 (`arena_test.cpp`, design.md:1721-1722)

"Encode and decode round-trip bit for bit, control events and acknowledged stamps included; a
hostile string is refused with a reason." Readings:
- Build states that set every field (a bot run stopped mid-play, with a pause, a held seat, a
  watcher, a non-empty event log, nonzero stamps, `-0.0` somewhere), and require
  `encode(decode(encode(s))) == encode(s)`, `hash` equal, and each double equal by bits
  (`memcmp`, not `==`: `-0.0 == 0.0` and NaN never equals itself).
- Hostile strings: each refusal of section 2 item 6 once, `decode` returning false, `why`
  non-empty, and the target state unchanged (its encoding before and after equal).
- Also the pair rule: `dyn` and `bricks` from different ticks are refused (design.md:860-861).

## 8. The fuzzers (design.md:863-864, 1367-1368, 1738-1739)

Both through `cvc_add_fuzzer`, each with its smoke ctest (code in Part 2 d).

**`fuzz_arena_snapshot`** (the decoder, "since bytes from the relay reach it", design.md:863-864):
- Input: the snapshot bytes (the dyn/bricks pair joined as the codec joins them).
- Holds, beyond not crashing (house pattern: `fuzz_rich_text.cpp:17-25`, `require()` that aborts,
  `:41-44`): a refusal leaves the state untouched and gives a reason; an accepted input re-encodes
  to the same bytes (canonical) and hashes the same after a second decode; an accepted state
  survives stepping, e.g. 16 ticks (a replay, design.md:909) under the default rules at 120 Hz,
  with at most 8 balls and finite doubles after (this is what makes the decoder's or a validator's
  bounds necessary, Ambiguity A2).
- Seeds: `cvc_fuzz_seeds()` builds valid encodings in code (no binary files,
  `fuzz_harness.h:11-13, 22-24`): the serve, mid-play with 8 balls, paused, a held seat, game
  over, attract.

**`fuzz_arena_level`** ("Turning rows into a grid is a parser untrusted bytes can reach",
design.md:1367-1368):
- The parser's API is not in the 7.9 sketch (Ambiguity A10). The format: 12 x 8 cells, one character
  each, `.` empty, `1`-`3` plain, `#` steel, `*` split, a list of row strings, top row first; the
  digest is the SHA-256 of the rows joined by newlines (design.md:1311-1314). Hand-made levels
  arrive as JSON rows in the rules section (design.md:1366-1367; `levels: {rows: KEY}`,
  design.md:2045-2046).
- Input: bytes split at `'\n'` into rows. Holds: accepted only with exactly 8 rows of exactly 12
  characters from `.123#*`; an accepted grid's rows joined again equal the input and its digest is
  the SHA-256 of that text; a refusal names the row and column. Optionally the first bytes as
  (seed, index) into `generate_level`, which must always return a level passing its checks
  (design.md:1334-1340); the design does not ask for that, so it is optional.
- Seeds: generated levels 1 and 2's rows, and a few hand-written grids.

## 9. The bench (10.4 item 1, design.md:1431-1432; 1171-1172; 1739)

- `arena_bench`, BK1: **microseconds a step with 8 balls, 96 bricks and 4 paddles, and a 16-step
  replay. Recorded** (design.md:1431-1432), i.e. printed and put in the PR, never asserted in CI
  (as canvas_bench, `src/cvc/tests/canvas_bench.cpp:11-14`).
- The estimate it checks: a step a few microseconds, a 16-step replay well under 0.1 ms
  (design.md:1171-1172; also 11.4's "a few for the kernel", design.md:1517-1518).
- The fixed scene: four bots, eight balls, `bots: [1, 2, 3, 4]`, `serve_balls: 2`
  (design.md:1380-1381, 300-302).
- **96 bricks** is a full 12 x 8 grid, which no generated level has (fill targets top out at 75%,
  design.md:1333): the bench builds its own full grid (e.g. all `3`, so bricks last) and reports
  the brick count over the timed window, since bricks break as it runs (Ambiguity A10).
- **The replay**: restore (decode a snapshot) and step 16 ticks, as a client's reconcile does
  (design.md:904-909); print the decode and the steps apart.
- Pattern (Part 2 e): `--smoke` runs each case briefly and fails when the scene is not what it
  claims (8 balls in play, 4 paddles, 96 bricks at the start, the K-hit counter 0), so the bench
  cannot rot; ctest runs `arena_bench --smoke`. Times as canvas_bench prints them: first apart,
  then least, median, mean (`canvas_bench.cpp:56-70`).
- Before any Jolt plant, `arena_bench` gains a Jolt case (design.md:1519, 1930): not BK1.

## 10. Clocks and tests (10.5, design.md:1451-1457)

The frame clock is wall time; goldens and `ari test` are BK4/BK5's. For BK1: "The C++ gate proves
exact play" (design.md:1456-1457). The kernel never reads a clock.

## 11. Rules every phase meets (design.md:1679-1683, 84-102)

- Every phase that adds state proves it with two `cvc::app`s, in both orders and on threads
  (canvas 693-699); BK1's kernel holds no app state, and test 16 runs two apps on two threads
  generating the same digests (design.md:1729).
- Passes the allowlist ratchet (`ci.yml:225-238`; Part 2 h).
- No `.ari` in BK1, so `ariadne_fmt_test` is untouched. No spec or schema entries in BK1 (the
  `arena:` block moves in with BK3b, design.md:2021-2023).

---

# Part 2: the code (checkout cf4aa2025)

## (a) The exact-math list: `src/cvc/CMakeLists.txt:782-798` (the design's 780-796)

```cmake
# cvc::algo's det_math and cvc::ocean give the same bits on every platform: physics folds the
# sea into its state_hash (OCEAN-AND-WEATHER-ROADMAP.md B5), which a native run and a wasm run
# must agree on. They call det_math, never libm's transcendentals, and are built without FMA
# contraction, as for cvc::physics below.
# So do the models a client predicts its vehicle with (vehicle_kinematics, vehicle_dynamics;
# ARIADNE_WORLDS.md section 18.7's plant_gate_test holds their kernels to the bit).
set(_cvc_exact_math_sources algo/det_math.cpp algo/wind_field.cpp ocean/spectrum.cpp ocean/h0.cpp ocean/shore.cpp
                            ocean/fft.cpp ocean/sea_surface.cpp ocean/ewave.cpp
                            ocean/fetch.cpp ocean/sea_lag.cpp ocean/current.cpp
                            ariadne/vehicle_kinematics.cpp ariadne/vehicle_dynamics.cpp)
if(NOT MSVC)
  set_source_files_properties(${_cvc_exact_math_sources}
                              PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(${_cvc_exact_math_sources}
                              PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()
```

**How a source is added:** append its path, relative to `src/cvc`, to the `set(...)` at
`:788-791` (here `ariadne/arena_step.cpp ariadne/arena_levels.cpp ariadne/arena_codec.cpp`, the
four BK1 names minus the header, design.md:1691-1693), and extend the comment above with one line
for the arena kernel and its gate. The list **only sets a property**; it does not compile the file
into `cvc`. The file must also be in `SOURCE_FILES` (part g). `COMPILE_OPTIONS` set this way is
replaced, not appended, by a later `set_source_files_properties` on the same file, so the arena
files must be in no other such list.

Context worth knowing:
- MSVC: `cvc` carries `/fp:strict` PUBLIC (`src/cvc/CMakeLists.txt:3145-3148`), which never
  contracts; the list's `/fp:precise` per source does not contract either.
- The lane that catches a missing file is macOS or Linux arm64 (GCC contracts by default, Clang on
  aarch64); x86-64, wasm and MSVC do not contract (`src/cvc/CMakeLists.txt:879-883`).
- The libm and `<random>` configure guards cover only `world/`, `lsys/`, `inc/cvc/world`,
  `inc/cvc/lsys` (`src/cvc/CMakeLists.txt:840-859, 904-918`), not `ariadne/`: no guard catches a
  `std::sin` in an arena file, so review must.
- A test TU that computes doubles itself (beyond literals) needs the same flag; precedent in
  `src/cvc/tests/CMakeLists.txt:336-344` (`ph_train_test.cpp`) and `:556-580` (`ocean_*_test`):
  ```cmake
  if(NOT MSVC)
    set_source_files_properties(ocean_wind_test.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
  else()
    set_source_files_properties(ocean_wind_test.cpp PROPERTIES COMPILE_OPTIONS "/fp:precise")
  endif()
  ```
  Pin expected doubles as literals or hex bits instead, and none is needed.

## (b) `det_math.h`, `rounded.h`, `rng.h`, `types.h`

`inc/cvc/algo/det_math.h` (the design's `det_math.h:11-27, 47` are unchanged): header comment
`:11-29` (correctly rounded `+ - * / sqrt`; libm's are not; these use only correctly rounded ops
and exact scaling, from `det_math.cpp`, built without contraction; "A caller's own source needs no
contraction either"). API, `namespace cvc::algo::det` (`:34-59`):

```cpp
double exp(double x);
double expm1(double x); // e^x - 1, accurate near 0
double log(double x);
double pow(double x, double y); // libm's special cases; y = 1, 2, -1 and 0.5 correctly rounded
double sinh(double x);
double cosh(double x);
double tanh(double x);
double sin(double x); // sin, cos and tan: accurate for |x| < 1e6
double cos(double x);
void sincos(double x, double &s, double &c); // sin(x) and cos(x), the same bits, one reduction
double tan(double x);
double atan(double x);
double atan2(double y, double x);
double asin(double x);
double acos(double x);
double hypot(double x, double y); // sqrt(x^2 + y^2) without overflow or underflow
double cbrt(double x);
double pow_two_thirds(double x); // x^(2/3), the cube root of x squared
```

BK1 needs none of them in the step (rules carry `angle_k`, `min_vy_share`, the split and unstick
cos/sin as numbers, design.md:1010-1013). `inc/cvc/algo/rounded.h:62-69`:
`inline double cvc::algo::rounded(double x) noexcept`, the FMA barrier for inline header math.

`inc/cvc/lsys/rng.h` (levels, BK1): `enum class stream : std::uint32_t` at `:59-80`, ending
```cpp
  road, // street-network generation (cvc::world::roads) — appended so existing salts never shift
  weather, // the weather model's storm schedule (cvc::world::weather), appended likewise
  theme,   // a world theme's archetype draws (cvc::world::world_theme), appended likewise
  _count
```
`bricks` goes after `theme`, before `_count` (design.md:1321-1322, 1693). `hash4` at `:97-104`:
`constexpr std::uint64_t hash4(std::uint64_t master, std::uint32_t strm, std::uint64_t element,
std::uint32_t draw) noexcept`. The header includes `<cmath>`, `<cstdint>` and
`<cvc/algo/det_math.h>` (`:50-52`) and is already listed in the library
(`src/cvc/CMakeLists.txt:301`). Level digests: `cvc::sha256_hex(const unsigned char *data,
std::size_t len)` and `cvc::sha256_hasher` in `<cvc/state/state_blob_store.h>` (`:80-90`),
self-contained (`src/cvc/state/state_blob_store.cpp` includes only std headers), already used from
ariadne (`src/cvc/ariadne/aria.cpp:23, 106`).

`inc/cvc/physics/types.h` (the design's `:38-92` are unchanged), `namespace cvc::physics`:

```cpp
// A point, direction or vector quantity in world space.
struct vec3 {
  double x = 0.0, y = 0.0, z = 0.0;
};
...
namespace detail {
inline double rounded(double x) {
#if (defined(__GNUC__) || defined(__clang__)) && defined(__aarch64__)
  __asm__("" : "+w"(x));
#elif (defined(__GNUC__) || defined(__clang__)) && defined(__x86_64__)
  __asm__("" : "+x"(x));
#endif
  return x;
}
} // namespace detail

#if defined(_MSC_VER) && !defined(__clang__)
#pragma float_control(push)
#pragma fp_contract(off)
#endif

inline vec3 operator+(const vec3 &a, const vec3 &b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline vec3 operator-(const vec3 &a, const vec3 &b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline vec3 operator*(const vec3 &a, double s) {
  return {detail::rounded(a.x * s), detail::rounded(a.y * s), detail::rounded(a.z * s)};
}
inline vec3 operator*(double s, const vec3 &a) { return a * s; }
inline double dot(const vec3 &a, const vec3 &b) {
  return detail::rounded(a.x * b.x) + detail::rounded(a.y * b.y) + detail::rounded(a.z * b.z);
}

#if defined(_MSC_VER) && !defined(__clang__)
#pragma float_control(pop)
#endif
```

That is the whole vec3 API: no unary minus, no division, no length, normalize or cross. The kernel
writes its own (`std::sqrt(dot(v, v))`, a negation as `vec3{-v.x, -v.y, 0.0}`), in a `.cpp` on the
exact list. Pick one normalisation form (`v * (1.0 / len)` or per-component `/ len`) and keep it:
both are deterministic, but they differ in bits.

## (c) plant_gate_test: source, CMake, CI

**Source** `src/cvc/tests/plant_gate.cpp` (493 lines):
- `:1-9` short LGPL header; `:11-38` a header comment saying what it gates, the trace, the
  `[plant-gate]` line and the exit codes (0 / 1 / 77).
- `:62-69` constants: `kFormat = "cvc.plant.gate/1"`, `kDt = 1.0 / 120.0`, `kSteps = 1080`,
  `kSampleEvery = 12`, `kCorrectAt = 540`, bounds 1e-6.
- `:71-93` `platform()` by compiler macros (`"wasm32 (emscripten)"`, `"x86_64 (msvc)"`, ...).
- `:95-106` `hasher`: FNV-1a 64 over each double's 8 bytes (basis 1469598103934665603, prime
  1099511628211). `:108-112` `hex()` = `%016llx`.
- `:118-124` `kernel_run {ran, why, hashes, samples, restore_ok}`.
- `:126-161` `driver(step)`: the scripted inputs, a pure function of the step, dyadic values.
- `:197-252` `run_kinematic()`: step, hash after every step, at `kCorrectAt` rebuild the state
  ("the reconcile path") and keep a copy, then step the copy to the end and compare its hashes
  with the run's (`restore_ok`, `:245-249`).
- `:314-328` the kernels table (`name`, `gate` exact/bounded, `run`).
- `:330-369` `record(path)`: runs each kernel twice, refuses non-determinism, writes JSON by
  `fprintf` (hashes six a line, samples `%.17g`), prints a `recorded ...` line.
- `:380-477` `replay(path)`: Boost.PropertyTree reads the trace, checks `format`, for each kernel
  compares hashes (first differing step, 1-based), prints the `[plant-gate] {...}` JSON line
  (`:442-446`), then `ok ...` or `FAIL ...` with the step and both hashes (`:447-465`); 77 when no
  kernel ran, 1 on failures, 0 otherwise.
- `:481-493` `main`: `--record <trace>` or `<trace>`; any exception prints and returns 1.

**CMake, the gtest-free build** (`CVC_BUILD_TESTS=OFF`), `src/cvc/CMakeLists.txt:3794-3820` and
`:3890-3896` (the design's 3792-3824 and 3889-3894):

```cmake
option(CVC_BUILD_PHYSICS_REPLAY "Build physics_replay_test even with CVC_BUILD_TESTS off (the wasm replay gate)" OFF)
set(CVC_PHYSICS_REPLAY_TRACE "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/physics_replay_trace.json")
# plant_gate_test, the determinism gate per vehicle plant as a client runs it (ARIADNE_WORLDS.md
# sections 5 and 18.7), built and run beside it: its trace, recorded once.
set(CVC_PLANT_GATE_TRACE "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/plant_gate_trace.json")
function(cvc_setup_physics_replay target)
  target_link_libraries(${target} PRIVATE cvc)
  target_compile_features(${target} PRIVATE cxx_std_17)
  if(EMSCRIPTEN)
    # node reads the trace from the host's file system, and the process exits with main's
    # status.
    target_link_options(${target} PRIVATE -sNODERAWFS=1 -sEXIT_RUNTIME=1
      -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=4mb)
    ...
    if(CVC_WASM_PTHREADS OR "${CMAKE_CXX_FLAGS}" MATCHES "(^| )-pthread($| )")
      target_link_options(${target} PRIVATE -sPROXY_TO_PTHREAD=1)
    endif()
  endif()
endfunction()
...
if(CVC_BUILD_TESTS)
  ...
  add_subdirectory(tests)
else()
  if(CVC_BUILD_PHYSICS_REPLAY)
    add_executable(physics_replay_test tests/physics_replay.cpp)
    cvc_setup_physics_replay(physics_replay_test)
    add_executable(plant_gate_test tests/plant_gate.cpp)
    cvc_setup_physics_replay(plant_gate_test)
  endif()
```

BK1 adds, after `:3895`: `add_executable(arena_gate_test tests/arena_gate_test.cpp)` and
`cvc_setup_physics_replay(arena_gate_test)`; and after `:3803` a
`set(CVC_ARENA_GATE_TRACE "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/arena_gate_trace.json")` with a
comment. (The option's description names only physics_replay_test; it already builds the plant
gate too.) The global standard is C++20 (`CMakeLists.txt:91-98`); `cxx_std_17` is a floor.

**CMake, the test tree**, `src/cvc/tests/CMakeLists.txt` (the design's 359-360 and 4512-4517):

```cmake
add_executable(physics_replay_test physics_replay.cpp) # plain main(); see ../CMakeLists.txt   # :360
cvc_setup_physics_replay(physics_replay_test)                                                   # :361
add_executable(plant_gate_test plant_gate.cpp) # plain main(), as physics_replay_test            # :362
cvc_setup_physics_replay(plant_gate_test)                                                       # :363
```
```cmake
  physics_replay_test     # :756, in set(TEST_TARGETS ...) which starts at :586
  plant_gate_test         # :757
```
```cmake
# plant_gate_test (plain main()): each vehicle plant as a client runs it against the checked-in   # :4549
# trace: an `exact` kernel step for step, a `bounded` one within its bounds; every kernel prints
# its drift ([plant-gate] lines). 77 is its skip when no kernel can run.
add_test(NAME plant_gate_test COMMAND plant_gate_test ${CVC_PLANT_GATE_TRACE})                  # :4552
set_tests_properties(plant_gate_test PROPERTIES SKIP_RETURN_CODE 77)                            # :4553
set_property(DIRECTORY APPEND PROPERTY CVC_REGISTERED_TESTS plant_gate_test)                    # :4554
```

BK1 adds `arena_gate_test arena_gate_test.cpp` + `cvc_setup_physics_replay` after `:363`,
`arena_gate_test` after `:757` in `TEST_TARGETS` (same order as the `add_executable` calls,
`:583-585`), and after `:4554`:
`add_test(NAME arena_gate_test COMMAND arena_gate_test ${CVC_ARENA_GATE_TRACE})` plus the
`CVC_REGISTERED_TESTS` append (no `SKIP_RETURN_CODE`: it never skips). The drift guards
(`:4642-4704`) fail configure when an executable in this directory is missing from
`TEST_TARGETS`, a `TEST_TARGETS` name is not a target, or a `TEST_TARGETS` entry is never
registered.

**CI, `.github/workflows/ci.yml` (CRLF: `git ls-files --eol` reads `i/crlf w/crlf`)**, job
`physics-wasm` at `:318-440`:
- The paths filter, `:348-372` (unchanged from the design's citation):
  ```bash
            if ! git diff --name-only "$base" HEAD -- src/cvc/physics inc/cvc/physics \
                   src/cvc/tests/physics_replay.cpp src/cvc/tests/data/physics_replay_trace.json \
                   src/cvc/tests/plant_gate.cpp src/cvc/tests/data/plant_gate_trace.json \
                   src/cvc/ariadne/vehicle_kinematics.cpp src/cvc/ariadne/vehicle_dynamics.cpp \
                   inc/cvc/ariadne/vehicle_kinematics.h inc/cvc/ariadne/vehicle_dynamics.h \
                   inc/cvc/ariadne/vehicle_drive.h inc/cvc/nav/detail src/cvc/algo inc/cvc/algo \
                   src/cvc/geometry/height_field.cpp inc/cvc/geometry/height_field.h \
                   src/cvc/volume inc/cvc/volume CMakeLists.txt src/cvc/CMakeLists.txt CMake \
                   cvcpkg/recipes/libcvc .github/workflows/ci.yml | grep -q .; then
              run=false
  ```
  Add `inc/cvc/ariadne/arena.h src/cvc/ariadne/arena_step.cpp src/cvc/ariadne/arena_levels.cpp
  src/cvc/ariadne/arena_codec.cpp src/cvc/tests/arena_gate_test.cpp
  src/cvc/tests/data/arena_gate_trace.json inc/cvc/lsys/rng.h` (the generator's hash; the gate
  regenerates levels). `inc/cvc/physics` (vec3) and `src/cvc/algo`, `inc/cvc/algo` are already
  there. Add the SHA-256 files too only if the gate's hash covers a digest.
- Configure, `:408-417`: `-DCVC_BUILD_TESTS=OFF -DCVC_BUILD_PHYSICS_REPLAY=ON`, CVC_BUILD_CVCGL
  off, Jolt required (`:418-419`). Unchanged by BK1.
- Build, `:420`:
  `cmake --build build-wasm --target physics_replay_test plant_gate_test -j"$(nproc)"` → add
  `arena_gate_test` to the list.
- Run steps, `:422-440`:
  ```yaml
        - name: Each vehicle plant against its gate under node
          if: steps.paths.outputs.run == 'true'
          # ARIADNE_WORLDS.md sections 5 and 18.7: the plants a client predicts with, against the
          # native trace; the [plant-gate] lines record each kernel's drift on this platform.
          timeout-minutes: 10
          run: |
            node=$(ls "$CVC_EMSDK_DIR"/node/*/bin/node | head -1)
            "$node" build-wasm/bin/plant_gate_test.js src/cvc/tests/data/plant_gate_trace.json
  ```
  Add one step after `:440` in the same shape, running
  `"$node" build-wasm/bin/arena_gate_test.js src/cvc/tests/data/arena_gate_trace.json`.
- The job runs in two flavours, `wasm-mt` and `wasm` (`:330-333`); the kernel has no threads, so
  both just run it.
- Keep CRLF on every line added (the repo has `core.autocrlf` false and no `.gitattributes`; an
  LF edit rewrites the file's endings). Check with `git ls-files --eol` and count CR bytes with
  Python, not `grep $'\r'`.

## (d) `cvc_add_fuzzer` and an existing fuzzer

`src/cvc/tests/fuzz/CMakeLists.txt:16-39`:

```cmake
option(CVC_FUZZ_LIBFUZZER "Build the fuzz harnesses as libFuzzer targets (clang only)" OFF)
...
set(CVC_FUZZ_SMOKE_RUNS 200 CACHE STRING "Mutations each fuzz harness's ctest smoke pass runs")

set(CVC_FUZZERS "")
function(cvc_add_fuzzer name)
  cmake_parse_arguments(F "" "" "LIBS;INCLUDES" ${ARGN})
  add_executable(${name} ${name}.cpp)
  target_link_libraries(${name} PRIVATE cvc ${F_LIBS})
  if(F_INCLUDES)
    target_include_directories(${name} PRIVATE ${F_INCLUDES})
  endif()
  if(CVC_FUZZ_LIBFUZZER)
    target_compile_options(${name} PRIVATE -fsanitize=fuzzer,address)
    target_link_options(${name} PRIVATE -fsanitize=fuzzer,address)
  else()
    target_sources(${name} PRIVATE fuzz_driver.cpp)
    add_test(NAME ${name}_smoke COMMAND ${name} --runs ${CVC_FUZZ_SMOKE_RUNS})
    set_tests_properties(${name}_smoke PROPERTIES TIMEOUT 600 LABELS fuzz)
  endif()
  set(CVC_FUZZERS ${CVC_FUZZERS} ${name} PARENT_SCOPE)
endfunction()
```

- The source is `src/cvc/tests/fuzz/<name>.cpp`; the smoke ctest is `<name>_smoke`, label `fuzz`,
  200 mutations by default, 600 s timeout. The directory is added only when not Emscripten
  (`src/cvc/tests/CMakeLists.txt:4711-4715`), so no wasm fuzzers. Fuzzers are not in
  `TEST_TARGETS` (another directory; the drift guard does not see them).
- Each harness defines `extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data,
  std::size_t size)` and `std::vector<std::string> cvc_fuzz_seeds()` (`fuzz_harness.h:20-24`).
  The standalone driver (`fuzz_driver.cpp:1-10, 104-160`) runs the seeds, then N deterministic
  mutations (seeded `mt19937_64`, `--runs N --seed S --max-len BYTES --write-seeds DIR`); a crash
  is the failure. Invariants are checked with a local `require(bool)` that calls `std::abort()`
  (`fuzz_rich_text.cpp:41-44`).
- Where to add: after `cvc_add_fuzzer(fuzz_rich_text)` (`:115`), numbered on in the comment style
  (`:95-105, 111-115`), and name the two harnesses in the header comment (`:1-7`) as TH1 did. The
  fuzzers above `:107-109` get the 8 MB document-host stack
  (`cvc_document_host_stack(${CVC_FUZZERS})`); the arena parsers need none, so after it, as
  `fuzz_rich_text` is.
- TH1's addition (commit 4f0bcc2e3), the most recent example of a harness with a definition:
  ```cmake
  # 9. A UI theme document (docs/roadmap/ARIADNE_THEMES.md 10): the YAML parser and read_ui_theme's
  # caps, its bases among the built-ins, the look resolved, its contrast, its terminal colours.
  # Seeded with the built-in themes, read from the source tree.
  cvc_add_fuzzer(fuzz_ui_theme)
  target_compile_definitions(
    fuzz_ui_theme PRIVATE CVC_FUZZ_ARIADNE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../ariadne")
  ```
  The arena fuzzers need only `cvc_add_fuzzer(fuzz_arena_snapshot)` and
  `cvc_add_fuzzer(fuzz_arena_level)`.
- A whole small harness, `src/cvc/tests/fuzz/fuzz_archive.cpp`:
  ```cpp
  #include "fuzz_harness.h"

  #include <cvc/utility/archive.h>
  #include <string>
  #include <string_view>
  #include <vector>

  extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    const std::string_view bytes(reinterpret_cast<const char *>(data), size);
    cvc::archive::limits lim;
    lim.max_entries = 256;
    lim.max_bytes = 16u << 20; // the fuzzer's memory: a header may claim anything
    try {
      (void)cvc::archive::sniff(bytes);
      (void)cvc::archive::unpack(bytes, lim);
    } catch (const std::exception &) {
    }
    ...
    return 0;
  }

  std::vector<std::string> cvc_fuzz_seeds() { ... valid inputs built in code ... }
  ```
  Newer harnesses (`fuzz_canvas_list.cpp:1-21`, `fuzz_rich_text.cpp:1-25`) start with the short
  LGPL block and a comment saying what is fuzzed and "What it holds, beyond not crashing".

## (e) A bench executable: `canvas_bench`

- Source `src/cvc/tests/canvas_bench.cpp` (382 lines): LGPL block `:1-9`; header comment
  `:11-29` (what each case measures, "counts that do not vary with the machine, which the tests
  assert ... the time a frame ... printed here and recorded in the PRs, never asserted", usage
  `canvas_bench [--frames N] [--smoke]`, "--smoke runs each case for 2 frames at small sizes and
  fails when a build did not do what its case expects, so the bench cannot rot between real
  runs"); `using Clock = std::chrono::steady_clock` and `Times::print` (first, then least, median,
  mean) `:49-70`; `int fail(const char *what)` `:122`; `main` `:360-382` parses `--smoke` and
  `--frames`, runs each case, returns 0 or 1.
- Wiring in `src/cvc/tests/CMakeLists.txt`, four places:
  ```cmake
  # canvas_bench (plain main()): the canvas builder's work and time a frame (ARIADNE_CANVAS.md 13.4,  # :54
  # CV1b): times printed, never asserted.
  add_executable(canvas_bench canvas_bench.cpp)                                                     # :56
    canvas_bench                                                     # :612, in TEST_TARGETS
  target_link_libraries(canvas_bench PRIVATE cvc)                    # :1223
  # canvas_bench (plain main()): --smoke runs each case for 2 frames at a tenth of its size and fails  # :4581
  # on a build that did not do what its case expects (ARIADNE_CANVAS.md 13.4, CV1b).
  add_test(NAME canvas_bench_smoke COMMAND canvas_bench --smoke)                                    # :4583
  set_property(DIRECTORY APPEND PROPERTY CVC_REGISTERED_TESTS canvas_bench)                         # :4584
  ```
  `arena_bench` follows it exactly. Living in the tests directory, it **must** be in
  `TEST_TARGETS` and registered with ctest (the drift guards, `:4642-4704`), so it needs the
  `--smoke` mode. Other bench precedents: `state_exec_bench_smoke` (`:4575-4580`),
  `relay_world_bench_smoke` (`:4585-4591`).

## (f) Adding a gtest file: TH1 (`ariadne_ui_theme_test`, commit 4f0bcc2e3)

Four places in `src/cvc/tests/CMakeLists.txt`:

```cmake
# UI themes, the model (docs/roadmap/ARIADNE_THEMES.md, TH1).
add_executable(ariadne_ui_theme_test ariadne_ui_theme_test.cpp)
```
```cmake
set(TEST_TARGETS
  ...
  ariadne_schema_test
  ariadne_ui_theme_test
```
```cmake
target_link_libraries(ariadne_ui_theme_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
```
```cmake
cvc_discover_tests(ariadne_ui_theme_test)
```

`cvc_discover_tests` (`:3878-3881`) wraps `gtest_discover_tests` and appends the target to
`CVC_REGISTERED_TESTS`. For `arena_test` and `arena_levels_test`: `add_executable` near the holon
tests (`:276-277`) or the canvas tests (`:44-56`), the matching `TEST_TARGETS` position, a link
block like `holon_test`'s (`:2959-2964`), and `cvc_discover_tests` in the same relative order
(e.g. near `:4421-4422`). Add `PROPERTIES TIMEOUT 900` to the discover call only if test 7's
10-minute bot runs at three rates (design.md:1706-1707) take long in a Debug job (precedent
`:3910`).

## (g) Where ariadne sources are listed for `cvc`, and GL-free core files

- One long line, `src/cvc/CMakeLists.txt:1963`: `list(APPEND SOURCE_FILES ariadne/ariadne.cpp ...
  ariadne/holon.cpp ariadne/holon_sync.cpp ariadne/world_worker.cpp ...
  ariadne/vehicle_kinematics.cpp ariadne/vehicle_dynamics.cpp ...)`, then one commented block per
  feature, `:1964-2062`, e.g.
  ```cmake
  # A canvas's geometry layer (docs/roadmap/ARIADNE_CANVAS.md, CV1): the display list in state,
  # its shapes' geometry, hit testing and a coverage rasterizer. GL-free.
  list(APPEND SOURCE_FILES ariadne/canvas.cpp ariadne/canvas_path.cpp ariadne/canvas_raster.cpp)
  list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/canvas.h)
  ```
  (`:2006-2009`; TH1's block for `ui_theme` is `:1996-1999`). BK1 adds one such block: `list(APPEND
  SOURCE_FILES ariadne/arena_step.cpp ariadne/arena_levels.cpp ariadne/arena_codec.cpp)` and
  `list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/arena.h)`, with a comment naming
  ARIADNE_CANVAS_CV10.md and BK1. `add_library(cvc ${SOURCE_FILES} ${INCLUDE_FILES})` is at `:2276`;
  headers are installed by `install(DIRECTORY ${PROJECT_SOURCE_DIR}/inc/cvc/ ...)` (`:3600`), so
  `INCLUDE_FILES` is for IDEs.
- **GL-free core needs nothing special**: these blocks are unconditional, in `cvc`, which never
  touches GL/ImGui/VTK (`:1959-1962`). The physics-only wasm build compiles every `cvc` source,
  ariadne included (plant_gate includes `cvc/ariadne/holon.h`), so the arena files must build there
  with the standard library and libcvc headers only.
- **No export macros**: MSVC builds `cvc.dll`'s export table from its objects
  (`CMake/CvcMsvcExportDef.cmake:1-31`, `src/cvc/CMakeLists.txt:2732-2737`); other Windows builds
  use `WINDOWS_EXPORT_ALL_SYMBOLS`. Do not specialize a std template out of line in a `.cpp`
  (`CvcMsvcExportDef.cmake:17-20`).
- `cvc::ariadne` has no include-dependency guard (the guards are for `cvc::algo`, `cvc::ocean`,
  `cvc::world`, `cvc::nav`, `src/cvc/CMakeLists.txt:753-838`), so `arena_levels.cpp` may include
  `cvc/lsys/rng.h` (design.md:1325-1326; the first such include, design.md:175).

## (h) The singleton/static allowlist ratchet

`ci.yml:225-238` (in the clang-format job, needs only git):

```yaml
      # libcvc keeps no process-wide state: the writable-data allowlist only shrinks. A change may
      # delete its lines, never add one (tools/singleton_scan/ratchet.py). It runs here, not in the
      # scan's lane, because it needs only git, not a build.
      - name: The writable-data allowlist gains no line
        run: |
          set -euo pipefail
          base="${{ steps.base.outputs.base }}"
          f=tools/singleton_scan/allowlist.txt
          if ! git cat-file -e "$base:$f" 2>/dev/null; then
            echo "No allowlist at $base: nothing to compare."
            exit 0
          fi
          git show "$base:$f" > "$RUNNER_TEMP/allowlist.base"
          python3 tools/singleton_scan/ratchet.py "$RUNNER_TEMP/allowlist.base" "$f"
```

`tools/singleton_scan/ratchet.py` exits 1 when `allowlist.txt` has any line its base does not
("A change may delete lines, and may not add one, renamed or not", `:2-6`), printing "libcvc keeps
no process-wide state. Move each object onto the app, or into an object the caller owns".

The scan itself (`ci.yml:2799-2822`, the `libcvc-release-grpc` lane) runs `scan.py` over the
objects of `cvc, cvc_igl, cvc_physics_jolt, cvcGL, cvcMedia, cvc-cli, ari, arigl, arisrv,
arisrv_aoi_bench` and fails on any **writable data symbol** not on the 39-line allowlist:
`.data`, `.bss` (function-local statics included), `.tdata`/`.tbss` (`thread_local`), static
guard variables, C commons (`tools/singleton_scan/README.md`, table). Read-only data (`.rodata`,
`.data.rel.ro`) is not flagged. For the arena files, which are in `cvc`:
- no namespace-scope or function-local mutable statics, no `thread_local`, no caches;
- no dynamically initialised constants: `static const std::string`, `static const std::vector`,
  `static const std::map` (each is `.bss` plus a guard). Use `constexpr` arrays of scalars or
  `const char *`, `std::string_view`, `inline constexpr` values (as `canvas.h:39-51` does);
- test, gate, bench and fuzz executables are not scanned (plant_gate's
  `static const std::vector<kernel>` at `plant_gate.cpp:321` is fine there).

## (i) House style

- **Header:** newest ariadne headers have no license block and open with the guard and a long
  comment (`inc/cvc/ariadne/canvas.h:1-19`, `ui_theme.h:1-12`); others, and every test, fuzzer
  and bench `.cpp`, carry the short block:
  ```cpp
  /*
    Copyright 2026 The University of Texas at Austin

    This file is part of libcvc.

    libcvc is free software; you can redistribute it and/or
    modify it under the terms of the GNU Lesser General Public
    License version 2.1 as published by the Free Software Foundation.
  */
  ```
  (`plant_gate.cpp:1-9`; `controls.h` and `vehicle_kinematics.h` add the warranty paragraph). Use
  the short block on all six new files.
- **Guard:** `#ifndef CVC_ARIADNE_ARENA_H` / `#define CVC_ARIADNE_ARENA_H` / `#endif` (the form of
  `canvas.h:1-2`, `controls.h:16-17`, `ui_theme.h:1-2`). `#pragma once` also appears
  (`app_runtime.h`), and older files use `__CVC_..._H__`.
- **Namespaces:** both `namespace cvc { namespace ariadne {` (`canvas.h:31-34`) and C++17
  `namespace cvc::ariadne {` (`fmt.h:10`, `mount_write_gate.h:71`) are in use; the design's
  `namespace cvc::ariadne::arena {` (design.md:1126) fits. In `.cpp` files, helpers go in an
  anonymous namespace (`vehicle_kinematics.cpp:26`) and constants are `constexpr` with a `k`
  prefix (`plant_gate.cpp:62-69`). The library builds as C++20 (`CMakeLists.txt:91-98`).
- **Comments** say what and why, with the roadmap section and design lines cited; section rules
  like `// ── caps (section 4.4) ───...` (`canvas.h:36`) or `// ----------------`
  (`controls.h:28-30`).
- **clang-format** (`.clang-format`): LLVM base, `ColumnLimit: 100`, `IndentWidth: 2`, attached
  braces, no tabs, `SortIncludes: CaseSensitive`, `IncludeBlocks: Regroup` with quoted includes
  first, then angle includes in one sorted block (`<cvc/...>` sorted among `<cmath>`, `<cstring>`,
  etc., as `canvas.cpp:5-20` shows). CI checks only changed lines with `git-clang-format --diff
  <base>` (`ci.yml:240-258`); format with `git clang-format <base>`, never `clang-format -i` on a
  whole existing file. Aligned trailing comments on two adjacent new lines can pass the PR run
  and fail a push run (or the reverse); avoid them.
- **Line endings:** every file BK1 touches is LF except `.github/workflows/ci.yml` (CRLF); no
  `.gitattributes`, `core.autocrlf` false.

## (j) Is `physics::vec3` reachable without GL and without Jolt?

Yes. `inc/cvc/physics/types.h` includes only `<cstdint>` and `<string>` (`:27-28`; "The physics
headers include only the standard library", `:19-22`), is listed in `cvc`'s headers
(`src/cvc/CMakeLists.txt:92`), and the physics facade is compiled into `cvc` unconditionally
(`physics/world.cpp` in the base sources, `:526`). Jolt is a separate, optional target:
`option(CVC_WITH_JOLT ... ON)` (`:1037`), off with a status line when the package is missing
(`:2188-2194`, "cvc::physics has the null backend only"), built as `cvc_physics_jolt` only when on
(`:2937-2979`). Ariadne headers already include it (`inc/cvc/ariadne/avatar_sim.h:23`, "//
cvc::physics::vec3"). So `#include <cvc/physics/types.h>`, link `cvc`: works in a GL-free,
Jolt-free build and in wasm.

---

# Part 3: BK1's infrastructure edits, in one list

1. `src/cvc/CMakeLists.txt:788-791`: three arena sources on `_cvc_exact_math_sources`, comment
   at `:782-787` extended.
2. `src/cvc/CMakeLists.txt` near `:2006-2015`: a `SOURCE_FILES` block for the three sources and an
   `INCLUDE_FILES` line for `arena.h`.
3. `src/cvc/CMakeLists.txt:3803`: `CVC_ARENA_GATE_TRACE`; `:3895`: `add_executable(arena_gate_test
   tests/arena_gate_test.cpp)` + `cvc_setup_physics_replay(arena_gate_test)`.
4. `src/cvc/tests/CMakeLists.txt`: `arena_gate_test` beside plant_gate at `:362-363`, `:757`,
   `:4552-4554`; `arena_test` and `arena_levels_test` in the four gtest places (f); `arena_bench`
   in canvas_bench's four places (e).
5. `src/cvc/tests/fuzz/CMakeLists.txt`: `cvc_add_fuzzer(fuzz_arena_snapshot)` and
   `cvc_add_fuzzer(fuzz_arena_level)` after `:115`, header comment `:1-7` updated.
6. `src/cvc/tests/data/arena_gate_trace.json`: recorded once with `--record`, checked in.
7. `inc/cvc/lsys/rng.h:78`: `bricks` after `theme` (design.md:1693).
8. `.github/workflows/ci.yml` (CRLF): the filter `:359-367`, the `--target` list `:420`, one node
   step after `:440`.
9. `tools/singleton_scan/allowlist.txt`: untouched.

---

# Part 4: open ambiguities, with the most consistent reading

- **A1. One string or two leaves.** The sketch's `encode`/`decode` take one string
  (design.md:1153-1154); 6.6 writes `dyn` and `bricks` as two leaves each with T
  (design.md:851-861). Reading: the codec makes and reads both leaves, refuses unequal ticks, and
  the one-string form is the pair joined by a separator, for the gate and test 14.
- **A2. Decode without rules.** `decode(std::string_view, state &, std::string *why)` has no
  rules, but refusing hostile geometry (huge finite positions, speeds above `ball_max`) needs them,
  and a decoded state is stepped next. Reading: give decode a `const rules &` (or add a validate
  step every caller runs before stepping a decoded state); the fuzzer steps accepted states to
  prove the step never sees what it cannot handle.
- **A3. The nibble's meaning.** Silent. Reading: section 1.4's table (kind, starting hits, hits
  left in one nibble; 9-f refused).
- **A4. Stamps have no input.** The state keeps each seat's last applied intent stamp
  (design.md:854, 1148), but `player_input` has no stamp (design.md:1132-1136). Reading: add a
  `std::uint64_t stamp` to `player_input` (the stamp of the intent in force), which the kernel
  copies into the seat; or BK3a writes the field into the plain-data state itself. The first keeps
  the kernel the owner of its state.
- **A5. Pids in events.** "join and watch carry a pid the state then maps" (design.md:1139), yet
  `control_event.player` is a `std::uint8_t`. Reading: join/watch events carry the pid string, and
  the kernel assigns the small integer deterministically (the lowest free number) and records it in
  the player table, which the codec carries; who frees a number (a watcher leaving, a hold
  expiring) is silent: free on the seat or watch ending, and reuse lowest-first.
- **A6. Phases.** "phase" is in the state and in `arena.status.phase`, but never enumerated.
  Reading: attract, serve/play, level cleared (2 s banner), game over (3 s banner, then a launch
  restarts), with pause as a flag plus the 1 s countdown; the step digest should fix the list, and
  the codec refuses values outside it.
- **A7. "Four bots" with joins.** `bots: [1, 2, 3, 4]` (the bench's scene) gives a player no seat,
  so the gate cannot be that. Reading: `bots: [1, 2, 3]` plus the scripted participant in seat 4,
  starting in attract mode (four bot lanes), with holds putting a bot back in seat 4; the script
  joins, pauses, leaves, rejoins within the hold, stalls and rejoins.
- **A8. Where the hashes are pinned, and how many.** Literal: a JSON trace with all 108,000 step
  hashes (about 2.1 MB). Alternative that still hashes every step: fold each step's hash into a
  running chain and pin the chain every 120 ticks (900 values), reporting the first differing
  window. The design's "hashed every step against pinned hashes" reads as the literal form; the
  file size is the reason to ask Joe before choosing the alternative. *Settled: Joe chose the
  alternative, the chain every 120 ticks (2026-12-27).*
- **A9. 36,000 ticks at every rate, and two levels.** "two levels, 36,000 ticks ... at 60, 120 and
  240 Hz" (design.md:1733-1734): read as 36,000 ticks at each rate (600 s at 60 Hz, 300 s at 120,
  150 s at 240), with the script's events inside the first 150 s; the gate asserts level 2 is
  reached at each rate (tune `serve_balls` and the script if 150 s is not enough). The other
  reading, the same 300 s at each rate (18,000 / 36,000 / 72,000 ticks), keeps play time equal.
- **A10. The level parser's API and the bench's 96 bricks.** `fuzz_arena_level` needs a rows to
  grid parser that the 7.9 sketch does not list; name it (e.g. `parse_level_rows(rows, level &,
  std::string *why)`) and keep it to shape and alphabet (12 x 8, `.123#*`). Whether a grid with no
  breakable brick is refused is silent (a level that clears at once); refusing it with a reason is
  the safe reading. The bench's "96 bricks" is a full grid that the generator never makes (fill at
  most 75%); the bench builds it itself.
- **A11. The event log's life.** `dyn` holds "the control events applied since the last snapshot"
  (design.md:854), but the kernel does not know when a snapshot was written. Reading: the kernel
  keeps the log entries with their ticks and drops those at or before the previous snapshot tick,
  using the period `round(hz / 30)` from the rules (snapshot ticks are multiples of the period;
  the phase is silent), so the log is a pure function of the inputs and hashes alike on every
  side. Alternatively BK3a clears it after each write, which mutates hashed state outside the step.
- **A12. Rounding seconds to ticks.** Silent; `round(s * hz)` in a kernel `.cpp` at rules build is
  exact for every default at the three rates. A re-layout deadline ("at most 2 s after the
  change", design.md:365-366) is not in 7.9's list of paused-frozen timers or of absolute ticks
  (design.md:1162-1164); the step digest should settle whether it runs during a pause.
- **A13. Citations moved.** The design's code lines are at 62bfc9350; in this checkout:
  exact-math list `src/cvc/CMakeLists.txt:782-798` (was 780-796), the non-test gate block
  `:3891-3896` (was 3889-3894), the replay setup `:3794-3820` (was 3792-3824), tests
  `src/cvc/tests/CMakeLists.txt:360-363` (was 359-360) and `:4544-4554` (was 4512-4517), the
  plant gate's WORLDS text `ARIADNE_WORLDS.md:1634-1652` (was 1630-1650). `ci.yml`, `det_math.h`,
  `types.h`, `rng.h` and the fuzz CMake lines are unchanged.

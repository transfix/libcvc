# BK1 digest: the game rules `bricks@1`'s step implements

*About this file.* This is one of the three implementation digests that BK1, Tierwall's arena kernel
(`inc/cvc/ariadne/arena.h`), was built from; the others are `ARIADNE_CANVAS_CV10_BK1_LEVELS.md`
(levels and the generator) and `ARIADNE_CANVAS_CV10_BK1_INFRA.md` (the codec, the gate, the bench,
the fuzzers and the wiring). It was written from `ARIADNE_CANVAS_CV10.md` as it stood at 6926def2d
(#2120), called `design.md` below: `d:N` and `design.md:N` are that file's line N at that commit
(read it with `git show 6926def2d:docs/roadmap/ARIADNE_CANVAS_CV10.md`). The design wins where a
digest differs from it. Every PROPOSED reading of the three digests was taken, and the rules
digest's A9 is decided as the aimed bot (`detail::bot_drive` in `arena.h`; the design's section 15,
BK1's as-built note). BK1's code review changed some things since: `build_rules` refuses more than
the rules digest's 2.2 lists (`brick_w` or `brick_h` under `2 * ball_r`, a held ball past the walls,
`level_cap_share` over 1); a control event's pid must pass `make_pid` (at most 63 bytes), and an
event whose pid does not is neither applied nor logged; the rules digest's A39 contract is asserted
in debug builds; and the gate takes the infra digest's A8 alternative, each rate's chain of step
hashes every 120 ticks, as Joe chose (2026-12-27). Code comments cite this file's sections as
"rules N.M" and its readings as "AN".

The source is the Tierwall design, `design.md` (2150 lines), read with Q1 to Q15 settled at (a). A
citation `(d:N)` or `(d:N-M)` means design.md line N or lines N to M. Repository paths are at master
65ebc389e.

How rules are marked:

- **FIXED** means the design states the rule. Implement it exactly.
- **PROPOSED** means the design is silent or ambiguous. The reading given is the one most
  consistent with the rest of the design. Each PROPOSED item points to an entry `A<n>` in section
  22. The BK1 gate pins the chosen behaviour from then on (d:1098-1101).
- Nothing here goes beyond BK1, except where the kernel's state must support a later phase (8.2,
  8.7, 6.6 and 6.8). Those cases say so.

What BK1 builds (d:1691-1739):

- `inc/cvc/ariadne/arena.h`.
- `src/cvc/ariadne/arena_step.cpp`, `arena_levels.cpp` and `arena_codec.cpp`, all on the
  exact-math list (`src/cvc/CMakeLists.txt:780-796`: `-ffp-contract=off`, and MSVC `/fp:precise`).
- The tests `arena_test.cpp`, `arena_levels_test.cpp` and `arena_gate_test.cpp` (a plain `main()`).
- The fuzzers `fuzz_arena_snapshot` and `fuzz_arena_level`, and the bench `arena_bench`.

The kernel is core code, GL-free and standard library only (d:1123). It has no statics holding
state (no singletons, d:89-91).

---

## 1. Units, frame and geometry (all FIXED unless marked)

| Quantity | Value | Source |
|---|---|---|
| Field | 24 wide, 32 high; y points **up**; walls at x = 0 and x = 24; ceiling at y = 32 | d:196, d:1002 |
| Size | does not change with the number of players | d:205, d:358-361 |
| Order from the top down | open space above the bricks, then the brick grid, open space, the lane band and the floor | d:196-202 |
| Reflecting surfaces | the side walls and the ceiling | d:204 |
| Floor, loss | a ball whose **centre** is below y = -r is lost | d:204, d:1003 |
| Floor, rescue | while the goalie's rescue is active, the floor reflects | d:403, d:1055 |
| Brick grid | 12 columns by 8 rows; cell `brick_w` x `brick_h` = 2.0 x 0.75; y from 22 to 28 | d:199, d:1004, d:1311 |
| Lane lines (paddle top face) | top 7.5, second 5.5, third 3.5, bottom 1.5 (the goalie's) | d:332-337, d:1005 |
| Lane band | y below 8.5 | d:366 |
| Paddles | `paddle_w` 3.0 wide; the goalie `goalie_scale` 1.25 times that (3.75); 0.4 thick; top face on the lane line | d:398, d:1006 |
| Ball | radius `ball_r` 0.25 | d:1007 |
| Ball speed | starts at 11; minimum 9; maximum 20 units/s | d:1008 |
| Paddle speed | 16 units/s | d:478, d:1009 |

Geometry derived from the defaults (PROPOSED layout, A28):

- **Cell (col c, row r).** Row 0 is the **top** row, since level rows are held top row first
  (d:1311-1312). The cell is `x in [2c, 2c+2]`, `y in [28 - 0.75(r+1), 28 - 0.75r]`. Its centre is
  `(2c + 1, 28 - 0.75r - 0.375)`. Its cell id is `r*12 + c`, from 0 to 95.
- **Paddle box.** `[x - hw, x + hw] x [L - 0.4, L]`, where hw = 1.5 (upper lanes) or 1.875 (the
  goalie).
- **Paddle centre range.** It is clamped to `[hw, 24 - hw]`: `[1.5, 22.5]` upper, `[1.875, 22.125]`
  for the goalie (d:1024).
- **Held ball.** Its centre is at `y = L + r` on the paddle's top face (d:209-210).
- **Contact planes for the ball centre.** Left wall `x = r`. Right wall `x = 24 - r`. Ceiling
  `y = 32 - r`. Rescue floor `y = r` (PROPOSED, A18).

Travel in one step at each rate (FIXED: the sweep does not rely on any of them, d:1019-1020):

| Rate | dt | Ball at 20 | Ball at 11 | Paddle at 16 | One axis step (1/64 of 16/hz) |
|---|---|---|---|---|---|
| 60 | 1/60 | 0.3333 | 0.1833 | 0.2667 | 0.004167 |
| 120 | 1/120 (`kSimQuantum`, `inc/cvc/core/sim_tick.h:50`) | 0.1667 | 0.0917 | 0.1333 | 0.002083 |
| 240 | 1/240 | 0.0833 | 0.0458 | 0.0667 | 0.001042 |

**Arithmetic (FIXED, d:1067-1070, d:1090-1097):**

- Doubles only, with `+ - * /` and `sqrt` alone. No `sin`, `cos`, `pow`, `atan` or other libm
  transcendental in the step.
- Angles arrive as rules numbers (cos/sin pairs).
- Vectors are `cvc::physics::vec3` with z = 0 (`inc/cvc/physics/types.h:80-92`; each product is
  rounded before it is added).
- No randomness in the step.
- Inputs are integers and booleans.
- `std::fmod`, `std::floor` and `std::copysign` are exact and allowed (`inc/cvc/algo/det_math.h`
  header comment).
- Speed-ups such as 1.05^n are computed by repeated multiplication, never `pow` (A16).

---

## 2. `rules`: every field, its default, and whether a document may override it

The design gives two lists that differ:

- 7.2 says "the rules section can override any of" its table (d:997-998).
- Appendix A lists the names a document's `rules:` may set (d:2047-2050).

**PROPOSED (A29):** the `rules` struct carries every value below as a field, so the step hardcodes
nothing. Only appendix A's names are overridable from the document (BK3b reads the block). Values
are carried as numbers and never computed from wall time or trigonometry (d:997-998).

| Field | Default | Unit | Overridable (A) | Source |
|---|---|---|---|---|
| `hz` | 120; one of 60, 120, 240 | steps/s | `hz:` block key | d:880-884, d:2039-2040 |
| `dt` | `1.0 / hz` (bitwise equal to `cvc::sim_quantum(hz)`, `sim_tick.h:88`) | s | derived | d:1024 |
| `field_w`, `field_h` | 24, 32 | units | no (Q3 fixed field) | d:1002, d:205 |
| `cols`, `rows` | 12, 8 | cells | no | d:199, d:1311 |
| `brick_w`, `brick_h` | 2.0, 0.75 | units | **yes** | d:1004, d:2048 |
| `grid_top` | 28 (`grid_bottom` 22 = 28 - 8·0.75) | y | no | d:1004 |
| `lane_y[4]` | slot 0 (bottom) 1.5, slot 1 3.5, slot 2 5.5, slot 3 7.5 | y | no | d:332-337, d:1005 |
| `lane_band_top` | 8.5 | y | no | d:366 |
| `paddle_w` | 3.0 | units | **yes** | d:1006, d:2047 |
| `goalie_scale` | 1.25 | factor | **yes** | d:398, d:1006, d:2047 |
| `paddle_h` | 0.4 | units | no | d:1006 |
| `ball_r` | 0.25 | units | **yes** | d:1007, d:2048 |
| `ball_speed` (start of level 1) | 11 | units/s | **yes** | d:1008, d:2048 |
| `ball_min`, `ball_max` | 9, 20 | units/s | **yes** | d:1008, d:2048 |
| `paddle_speed` | 16 | units/s | **yes** | d:1009, d:2048 |
| `angle_k` | 1.7320508075688772 (tan 60°, the steepest bounce) | | **yes** | d:1010, d:2049 |
| `min_vy_share` | 0.25881904510252074 (sin 15°, the shallowest flight) | | **yes** | d:1011, d:2049 |
| `split_cos`, `split_sin` | 0.93969262078590843, 0.34202014332566871 (20°) | | **yes** | d:1012, d:2050 |
| `unstick_cos`, `unstick_sin` | 0.96592582628906831, 0.25881904510252074 (15°) | | **yes** | d:1013, d:2050 |
| `english` (e) | 0.25 | | no | d:1014 |
| `hits_per_step` (K) | 4 | hits per ball per step | no | d:1015 |
| `ball_gain`, `ball_gain_every` | 1.02 every 10 bricks hit | | no | d:1085 |
| `level_gain`, `level_cap_share` | 1.05 a level, capped at 0.8 × `ball_max` | | no | d:266-267, d:1086 |
| `serve_balls` | 1; 1 or 2 only | balls per seated paddle | **yes** | d:209-210, d:1016, d:2049 |
| `max_balls` | 8 | | no | d:227, d:1074 |
| `lives` | 3 | | **yes** | d:258, d:2047 |
| `lives_max` | 5 | | no | d:258 |
| `extra_life_every` | 1000 | points | no | d:258 |
| `points_per_hit` | 10 (plain brick: 10 × starting hits) | points | no | d:247 |
| `points_split` | 30 | points | no | d:248 |
| `points_level_per_player` | 100 × seats held by players | points | no | d:249 |
| `points_save` | 5 | points | no | d:250, d:400 |
| `charge_every` | 20 bricks broken; at most 1 held | | no | d:401-402 |
| `seats` | 4; 1 to 4 | | `seats:` block key | d:2041-2042 |
| `bots` | empty set of seat numbers | | `bots:` block key | d:300-303, d:2051 |
| `bot_gain` | **2.0 per unit, PROPOSED (A8): the design gives no value** | 1/units | no | d:1167 |
| `autolaunch_s` | 4; **0 turns it off** | s | **yes** | d:215-216, d:1017, d:2049 |
| `hold_s` | 20 | s | **yes** | d:376, d:1017, d:2050 |
| `stall_s` | 2; used by server_pump (BK3a), not by the step | s | **yes** | d:843, d:1017, d:2050 |
| `unstick_s` | 10 | s | **yes** | d:307, d:1017, d:2050 |
| `countdown_s` | 1 | s | no | d:274 |
| `level_banner_s` | 2 ("Level n cleared") | s | no | d:266 |
| `game_over_s` | 3 | s | no | d:287 |
| `rescue_s` | 2 (the floor bounces) | s | no | d:403 |
| `relayout_max_s` | 2 (latest re-layout after a seat change) | s | no | d:366 |
| levels | `{generator: bricks_levels@1, seed: N}` or hand-made rows (`{rows: KEY}`, copied into the rules) | | `levels:` block key | d:2045-2046, d:1366-1367 |

`start:` (`play` or `attract`), `plant:`, `kind:`, `controls:` and `draw:` are host matters. They
are not kernel rules; see A2 for how `start:` maps onto the kernel (d:2036-2059).

### 2.1 Seconds into ticks (FIXED: once, when the rules are built, d:890-892, d:1128-1129)

Every timing is given in seconds and converted to whole ticks once, at the rate.

**Rounding (PROPOSED, A30):** `ticks = std::llround(seconds * hz)`, the holon's own precedent
(`src/cvc/ariadne/holon.cpp:257`).

- `autolaunch_s == 0` stays 0 (off).
- Every other timing gives at least 1 tick.
- Negative or non-finite values are refused when the rules are built.
- Every default is a whole number of ticks at every allowed rate, so the rounding only matters for
  overrides.

| Timing | s | 60 Hz | 120 Hz | 240 Hz |
|---|---|---|---|---|
| autolaunch | 4 | 240 | 480 | 960 |
| hold | 20 | 1200 | 2400 | 4800 |
| stall (BK3a's) | 2 | 120 | 240 | 480 |
| unstick | 10 | 600 | 1200 | 2400 |
| resume countdown | 1 | 60 | 120 | 240 |
| level banner | 2 | 120 | 240 | 480 |
| game over | 3 | 180 | 360 | 720 |
| rescue | 2 | 120 | 240 | 480 |
| re-layout at the latest | 2 | 120 | 240 | 480 |
| gate run (test 17), 36,000 ticks | | 600 s | 300 s | 150 s |
| bot run (test 7), 10 min | 600 | 36,000 | 72,000 | 144,000 |

Host-only timings are not in the kernel: the 100 ms launch latch, the 0.5 s heartbeat, the 0.1 s
key ramp, the 0.05 s easing and the 20 Hz intent rate (d:663-674, d:462, d:911-912).

### 2.2 Rule validation when the rules are built (PROPOSED: the design lists none beyond hz and serve_balls)

The rules are refused, with a reason, when any of these fails:

- `hz` is in {60, 120, 240} (d:881-884).
- `serve_balls` is in {1, 2} (d:2049).
- `seats` is in 1..4, and `bots` is a subset of the enabled seats (A25).
- `0 < ball_min <= ball_speed <= ball_max`.
- `paddle_speed > 0`, `angle_k > 0`, and `0 < min_vy_share < 1`.
- Each cos/sin pair has `c > 0` and `s >= 0`. Their unit length is not checked exactly; at most
  within 1e-12.
- `ball_r > 0`, `12 * brick_w <= 24`, and the grid's bottom `28 - 8 * brick_h > lane_band_top +
  ball_r`.
- `paddle_w * goalie_scale < 24`.
- `lives >= 1`.
- Timings follow 2.1.

---

## 3. What reaches the kernel: `player_input` and `control_event`

### 3.1 From the intent to `player_input` (5.3 and 5.7 as they reach the kernel)

| Intent leaf | Kernel | Source |
|---|---|---|
| `intent.steer` | `axis64 = -64 * steer`, an integer from -64 to 64, **positive to the right**. steer is positive to the left (`avatar_intent`'s sign). The host quantizes steer to whole 64ths before it leaves the host, so the value is exact through `%.17g`. | d:479-482, d:650, d:660-662 |
| `intent.jump` | `launch`, **held** (not an edge) | d:211-214, d:651, d:663 |
| `intent.tick` | the stamp | d:652 |
| `move.*`, `yaw`, `throttle`, `brake` | ignored | d:653, d:657-658 |

- The paddle's velocity is `axis * paddle_speed`, where `axis = axis64 / 64` (d:477-478, d:1024).
- The kernel clamps `axis64` to [-64, 64] defensively, since `int8` holds -128..127.
- **Not the kernel's (BK3a's arena_world):** turning a steer that is NaN (none,
  `inc/cvc/ariadne/avatar_sim.h:61`) or not a whole 64th into `axis64`. PROPOSED: NaN → 0, else
  `llround(-64 * steer)` clamped.
- Pause and seat requests are not intents. They are participant request leaves, which
  server_pump turns into control events (d:683, d:784-788).
- The host's 100 ms latch keeps launch held for at least 6, 12 or 24 ticks after a tap (d:663-667).
  **The kernel must never assume launch is a one-tick edge** (A6).

### 3.2 The interface types (d:1125-1156; the sketch, with the PROPOSED fixes A1, A39, A40)

```cpp
struct player_input {      // what a seated participant's intent becomes
  std::uint8_t player;     // PROPOSED (A1): the seat number 1..4; the state maps seat -> pid
  std::int8_t  axis64;     // -64..64, + right (d:1134)
  bool         launch;     // held (d:1135)
  std::uint64_t stamp;     // PROPOSED (A1): the intent's tick stamp, kept as the seat's "last
                           // applied stamp" (d:854, d:1148, test 14 at d:1721)
};
struct control_event {     // stamped at a tick by server_pump, or by the local holon (d:1137)
  enum class kind : std::uint8_t { join, watch, leave, stall, pause, resume } k;  // d:1138
  pid_text pid;            // PROPOSED (A1): every kind carries the pid (the sketch's
                           // `uint8 player` cannot name an unseated pid)
};
struct inputs {
  std::uint64_t tick;                  // the tick being stepped (A39)
  std::vector<player_input>  players;  // in force at this tick, by seat (d:1143)
  std::vector<control_event> events;   // applied before the step, in order (d:1144)
};
```

- **What becomes a control event:** roster changes, request leaves and stalls, each stamped at
  the tick server_pump picks (d:784-788, d:1158-1160).
- **Requests in one pump** are stamped in roster order, which is pid order. The kernel applies
  `events` in vector order (d:825-826).
- **A departure** (arisrv's `room_leave`) becomes a `leave`. A stall (stamps not advancing for
  `stall_s`) becomes a `stall`. A rejoin within the hold, or a proposal after a stall from the same
  pid, becomes a `join` (d:382-384, d:827-829, d:842-845).
- **Request leaves:** `participants.<pid>.arena.seat` `"<seq>:play"` → `join`, and
  `"<seq>:watch"` → `watch`. `participants.<pid>.arena.pause` `"<seq>:on"` → `pause`, and
  `"<seq>:off"` → `resume` (d:817-818).
- **Alone,** the local holon stamps the same events. A pause takes effect at once (d:279,
  d:830-831).

---

## 4. State: the fields the kernel must hold, as a proposed C++ layout

The design's list: "tick, phase, level, cells, balls (ids, touch masks), paddles, the player table,
seats, holds (absolute ticks), lanes, score, lives, charges, game timers (remaining ticks),
counters, last stamps; no pointers" (d:1146-1148).

The snapshot's `dyn` adds these: ball colours, timers, each seat's input in force, each seat's last
applied intent stamp, and the control events applied since the last snapshot (d:854).

**Plain data:** fixed arrays everywhere, trivially copyable, so rollback copies are cheap (PROPOSED;
the design fixes only the ball array, d:1074).

```cpp
namespace cvc::ariadne::arena {
inline constexpr int kCols = 12, kRows = 8, kCells = 96;   // d:199, d:1311
inline constexpr int kSeats = 4, kLanes = 4;               // d:328-337
inline constexpr int kMaxBalls = 8;                        // d:227, d:1074
inline constexpr int kPidBytes = 63;                       // PROPOSED (A1)
inline constexpr int kMaxWaiting = 12;                     // PROPOSED (A26)
inline constexpr int kLogSize = 16;                        // PROPOSED (A34)

struct pid_text { std::uint8_t len; char bytes[kPidBytes]; };   // zero-filled past len

// One nibble a cell (snapshot `bricks`, d:855). PROPOSED codes (A28):
enum class cell : std::uint8_t {
  empty = 0,
  plain1 = 1,                                  // started 1, 1 left
  plain2 = 2, plain2_1 = 3,                    // started 2: 2 left, 1 left
  plain3 = 4, plain3_2 = 5, plain3_1 = 6,      // started 3: 3, 2, 1 left
  steel = 7,                                   // never breaks; not needed to clear (d:238)
  split = 8 };                                 // 1 hit; spawns two balls (d:239)

enum class seat_mode  : std::uint8_t { empty, player, bot, held };     // d:1131
enum class phase      : std::uint8_t { play, level_clear, game_over }; // PROPOSED (section 5)
enum class pause_mode : std::uint8_t { running, paused, countdown };   // PROPOSED (section 5)

struct ball {
  std::uint32_t id;            // from next_ball_id; never reused (d:228)
  std::uint8_t  held_by;       // 0: in flight; 1..4: held on that seat's paddle (d:209-210)
  std::uint8_t  held_index;    // 0 or 1 among its seat's held balls (A19)
  std::uint8_t  toucher;       // last seat whose paddle touched it, 1..4: its colour (d:230-231)
  std::uint8_t  mask;          // pass-bonus set, bit (s-1) per player seat (d:252-255)
  std::uint8_t  passed_upper;  // passed an occupied upper lane since its last paddle touch (d:399-400; A36)
  std::uint32_t brick_hits;    // bricks hit since its serve (d:1085; A11)
  std::uint32_t unstick_left;  // ticks; 0 = due: turn at the next wall/ceiling bounce (d:307-310)
  double x, y;                 // centre
  double vx, vy;               // velocity, units/s (0 while held)
  double speed;                // PROPOSED (A23): the authoritative |v|
};

struct seat {
  seat_mode     mode;
  pid_text      pid;              // mode player: who; mode held: whom it is held for
  std::uint64_t hold_until;       // absolute tick; runs on while paused (d:276, d:1162)
  bool          fresh;            // seated since the last re-layout; paddle goes to centre (A24)
  double        x;                // paddle centre; the seat keeps its x across lanes (d:367)
  std::int8_t   axis64;           // player's input in force (d:854); 0 when zeroed (leave, stall)
  bool          launch;
  std::uint64_t stamp;            // last applied intent stamp (d:854, d:906-908)
  bool          launch_used;      // PROPOSED (A6): this launch hold already launched or spent
  std::uint32_t autolaunch_left;  // ticks, while the seat holds balls (d:215-216)
  std::uint32_t bricks, returns, saves;   // statistics (d:256-257; A13)
};

struct log_entry {                // a control event applied (d:854; A34)
  std::uint64_t tick; control_event::kind k; pid_text pid;
  std::uint8_t  result;           // PROPOSED: 1..4 seated in s<n>; 0 watch/none; 0xFF full
};

struct state {
  std::uint64_t tick;             // the tick the state is of (stepped through)
  std::uint32_t level;            // 1-based (A35)
  phase         ph;
  bool          attract;          // d:296-299
  pause_mode    pause;
  std::uint8_t  paused_by;        // seat 1..4; 0 = the arena paused itself (nobody seated, A5)
  std::uint32_t phase_left;       // level_clear (2 s) or game_over (3 s) banner, ticks
  std::uint32_t countdown_left;   // resume countdown, ticks (d:274)
  std::uint32_t rescue_left;      // floor bounces while > 0 (d:403)
  bool          relayout_pending; // d:365-368
  std::uint32_t relayout_left;    // forced re-layout when it reaches 0 (A24)
  std::uint8_t  cells[kCells];    // `cell` codes, row 0 = top (d:1311-1312)
  double        level_speed;      // this level's serve speed (d:266-267, d:1086)
  std::uint32_t next_ball_id;     // d:228 (A41)
  std::uint8_t  ball_count;
  ball          balls[kMaxBalls]; // [0, ball_count), sorted by id (d:229, d:1074)
  seat          seats[kSeats];    // seats[s-1]
  std::uint8_t  lane_seat[kLanes];// APPLIED layout: slot (0 = bottom) -> seat 1..4, 0 = none
  std::uint64_t score;
  std::uint32_t lives;
  std::uint64_t next_life_at;     // next extra-life threshold (A14)
  std::uint8_t  charge;           // 0 or 1 (d:401-402)
  std::uint32_t charge_progress;  // bricks broken toward the next charge, 0..19 (A17)
  std::uint32_t k_limit_count;    // balls stopped by the K limit, ever (d:1052-1054)
  std::uint8_t  waiting_count;
  pid_text      waiting[kMaxWaiting];  // joined while full, in pid (roster) order (d:410-411; A26)
  std::uint32_t log_count;        // control events applied, ever
  log_entry     log[kLogSize];    // ring: the last kLogSize applied (A34)
};
}
```

**Derived, not stored:**

- The seat in the bottom lane (the goalie) is `lane_seat[0]` (d:339-341).
- A seat's lane is the slot whose `lane_seat` holds it.
- The paddle half-width is `paddle_w/2`, times `goalie_scale` in slot 0.
- Which cells still need breaking: any cell coded 1..6 or 8.
- The level digest (status `digest`) comes from the level generator and is not in the state.
- Brick tones are the low bit of each cell's hash (d:1341-1342), for drawing only.

**API additions the sketch lacks (PROPOSED):**

- `bool build_rules(rules &, std::string *why)`: validation and ticks.
- `state initial_state(const rules &, std::uint64_t tick)`: see A2.
- A pure `double level_start_speed(const rules &, std::uint32_t level)`.
- The rest is from the sketch:
  - `step`
  - `hash`
  - `generate_level`
  - `encode`
  - `decode` (d:1150-1154)

---

## 5. Phases and transitions

The design names these states:

- attract (d:296)
- the serve (d:209)
- play
- the end of a level (d:265)
- paused (d:271)
- the resume countdown (d:274)
- game over (d:287)

**The serve is not a global phase.** Each seat holds its own balls and launches on its own tick
(d:209-216), so a serve is per-seat state (`ball.held_by`, `seat.autolaunch_left`) inside `play`.

**PROPOSED representation:** three independent pieces:

- `ph`: play, level_clear or game_over.
- `attract`: a flag.
- `pause`: running, paused or countdown, with `paused_by`.

The host's status phase string (`arena.status.phase`, d:1202) derives from them: paused or
countdown if `pause` is not running, else attract, else `ph`.

| From | Trigger | To | Source |
|---|---|---|---|
| (initial) | `initial_state` | attract, level 1, all enabled non-`bots:` seats as attract bots, served | A2 |
| attract | a `join` | restart at level 1 with the joiner seated; attract bots leave | d:297-299, d:1161; A3 |
| any, not attract | no seat is `player` and no seat is `held` | attract (a restart at level 1) | d:298, d:391-392 |
| any, not attract | no seat is `player` and some seat is `held` | pause = paused, `paused_by` 0 (auto) | d:391 |
| auto-paused | a seat becomes `player` (join or rejoin) | pause = countdown | A5 |
| running | `pause` from a seated player | paused, `paused_by` = that seat | d:273-274 |
| countdown | `pause` from a seated player | paused (countdown cancelled) | A7 |
| paused | `resume` from a seated player | countdown, `countdown_left` = countdown ticks | d:273-274 |
| countdown | `countdown_left` reaches 0 | running | d:274 |
| play | no breakable cell remains | level_clear, `phase_left` = level banner ticks | d:265-266 |
| level_clear | `phase_left` reaches 0 | play: level + 1, the next level's cells and speed, then serve | d:266-268 |
| play | a life is lost and lives > 0 | play: serve | d:209, d:258-260 |
| play | a life is lost and lives = 0 | game_over, `phase_left` = game-over ticks; all balls removed | d:287 |
| game_over | `phase_left` is 0 and a **player** seat's launch is held | restart: level 1, score 0, `lives` lives, the same seats | d:287-289 |
| game_over | `phase_left` is 0 and no seat is `player` (attract or all bots) | restart at once | A4 |

The phases are mutually exclusive within `ph`. Pause is orthogonal: a pause in level_clear or
game_over freezes their timers too (d:277-278).

---

## 6. The step: canonical order of operations

**Constraints the design fixes:**

- Events are applied before the step, in order (d:1144).
- Bots are computed inside the step from the state (d:293, d:1165).
- Balls step in id order (d:228-229, d:1031, d:1074).
- Paddles are swept from their start-of-step to their end-of-step position (d:1034-1036).
- Hold deadlines are absolute and run on while paused (d:276, d:1162).
- Game timers do not decrease while paused (d:277-278, d:1162-1164).
- No variable dt (d:989-993).

**Everything else in the order below is PROPOSED.** It must be implemented exactly as written, or
changed deliberately before the gate's hashes are pinned.

**Timer convention (PROPOSED, A7):** a timer set to N during tick T fires on tick T+N. Each timer
is decremented once per tick it runs, at its own point below, and fires when it reaches 0.

```
step(R, S, in, ev):
 A  S.tick += 1                       // in.tick must equal it (A39)
 B  for e in in.events (in order): apply_control_event(e)      // section 7; logged (A34)
 C  for seat s = 1..4: if mode==held and S.tick >= hold_until: free_seat(s)   // d:385
    then assign waiting players to free seats (section 7.6)
 D  seat-state rules (section 7.7): enter attract | auto-pause | auto-resume
 E  record inputs: for each seat in mode player, the LAST entry of in.players with player == s
    sets (axis64 clamped, launch, stamp); with no entry the previous value is held (d:900-902).
    Seats not in mode player get axis64 = 0, launch = false.
    For every seat: if its driving launch is false, launch_used = false   (A6)
 F  if pause == paused: return        // the tick, seats and holds alone have changed (d:275-278)
 G  bot inputs: for each laid-out seat driven by a bot (section 16), compute
    (axis64, launch) from S as it stands now
 H  if pause == countdown:
       countdown_left -= 1; if 0: pause = running
       move paddles (J) and carry held balls; return    // balls and other timers frozen (A7)
 I  if ph == level_clear: move paddles (J); phase_left -= 1; re-layout check (P)
       if phase_left == 0: level += 1; cells = level(level); level_speed = next; ph = play;
                           serve(); return
       return
    if ph == game_over:  move paddles (J); if phase_left > 0: phase_left -= 1
       if phase_left == 0 and (a player seat's launch is held, or no seat is player):
            restart(); return                            // restart() serves
       re-layout check (P); return
 J  paddles: for each laid-out seat, with its driver's axis (player or bot):
       x0 = x; x1 = clamp(x0 + (axis64/64)*paddle_speed*dt, hw, 24 - hw); vp = (x1 - x0)/dt
       seat.x = x1; held balls move with it (A19)                  // d:1024-1027
 K  launches and rescue (section 9), seats in order 1..4
 L  sweep: for each ball in flight at the start of L, in id order:
       sweep(ball) (section 11)      // includes balls launched in K (A20); not split spawns
       unstick_left: if > 0, -= 1 (once per tick in flight)        // d:307
       if y < -r: lost (remove, event)                              // d:1003, d:1055
 M  if rescue_left > 0: rescue_left -= 1                            // active during L (A18)
 N  if no breakable cell remains: level clear (section 14.6); go to P
 P  re-layout check (section 8.3)
 O  life-loss check (section 14.7): may serve or go to game_over
```

Notes on the order:

- **N runs before O,** so a tick that breaks the last brick and also loses the last ball clears
  the level and costs no life (A15).
- **P runs before O,** so a re-layout that removes held balls is seen by the life-loss check (A24).
- **Phase changes apply on the next tick:** the tick that serves launches nothing (A43).
- **Extra lives** are checked wherever the score rises (section 14.5).

---

## 7. Control events, seats, holds and spectators

### 7.1 Seats (FIXED)

**What a seat is (d:328-329):**

- A seat is numbered 1 to 4.
- It has a colour: P1 amber, P2 teal, P3 violet, P4 vermilion (d:1231). That is drawing.
- It has 1 to 4 pips.
- A player keeps the seat's number, colour and pips while they hold it.

**Fill rule.** A newcomer takes the **highest free number**, so seats fill 4, 3, 2, 1. A lone
player is P4, the goalie (d:349-351).

**`bots:` seats** are driven by a bot for the whole game. A player is never given one; they get
serve balls, and count toward neither the level bonus nor the pass bonus (d:300-303, d:2051).

**Enabled seats (PROPOSED, A25):** with `seats: n`, seats 5-n..4 are enabled, so a lone player is
always P4.

**Free seat:** an enabled seat, not in `bots`, with mode `empty`.

### 7.2 `join(pid)` (FIXED where cited)

1. **Rejoin.** If a seat is `held` for this pid, it becomes `player` again: the hold is cleared and
   the seat is unchanged, keeping its lane and x. Result: s<n> (d:378-379, d:382-384, d:844-845).
2. **Already seated.** If the pid already holds a seat in mode `player`: no change; result s<n>.
3. **In attract mode** the join is a restart at level 1 with the joiner seated (d:297-299, d:1161):
   - Every attract-bot seat (any enabled non-`bots:` seat) becomes `empty`.
   - The joiner takes the highest free seat.
   - `attract = false`, then `restart()`. Result: s<n>.
   - PROPOSED (A3): all attract bots leave, not only the one in the joiner's seat.
4. **Otherwise, a free seat exists.** The pid takes the highest one (d:370-372):
   - mode `player`, the pid set, `fresh = true`.
   - The input is zeroed and the stamp set to 0.
   - The statistics are zeroed (A13).
   - The pid is removed from `waiting`.
   - The re-layout is marked pending (section 8.3).
   - Result: s<n>.
   - The new lane appears only at the next safe point, and its ball at the next serve, not at
     once (d:371-372).
5. **Otherwise (full).** The answer is full. The pid is inserted into `waiting` in pid order (byte
   order) unless already there; when `waiting` is full, it is not queued. Result: full (d:410-411,
   d:821; A26).

### 7.3 `watch(pid)` (PROPOSED, A26)

- If the pid is seated as `player`, or a seat is `held` for it, that seat becomes `empty` at once,
  with no hold since the player chose to watch, and the re-layout is marked pending.
- The pid is removed from `waiting`.
- Result: watch.
- Watchers who asked only to watch are not stored. They see the arena from snapshots and take a
  seat only by a later `join` (d:410-411, d:821).

### 7.4 `leave(pid)` and `stall(pid)` (FIXED: d:376-389, d:827-829, d:842-845)

**A seated player:**

- The seat becomes `held`, with `hold_until = S.tick + hold_ticks`.
- Its input is zeroed (axis64 0, launch false). "Their intent is zeroed" (d:388).
- A bot drives the lane meanwhile; the lane and x are unchanged (d:376-377).
- A stall does exactly what a leave does (d:388-389, d:843-844; test 10).

**Otherwise:**

- A pid in `waiting` is removed.
- A seat already `held`: the existing deadline is kept (PROPOSED).
- Anything else is ignored.

### 7.5 `pause(pid)` and `resume(pid)` (FIXED: d:273-279; details PROPOSED, A5 and A7)

Both count only from a pid seated in mode `player`. Watchers, holds and bots cannot pause.

**pause:**

- running → paused, with `paused_by` = that seat.
- countdown → paused.
- Already paused: no change.

**resume:**

- paused → countdown, `countdown_left = countdown_ticks`. This works whoever paused it, including
  an auto pause while a player is present.
- countdown or running: no change.

### 7.6 Hold expiry and the waiting list (FIXED: d:385-387, d:410-411)

**Hold expiry.** On the first tick with `S.tick >= hold_until`, processed after that tick's events
so that a rejoin stamped at the deadline still wins (A27):

- The seat becomes `empty` and its pid is cleared.
- The re-layout is marked pending.

**The waiting list.** After any seat frees (expiry or watch), while a free seat and a waiting pid
exist:

- The first waiting pid in pid order takes the highest free seat, as in join step 4.
- Its answer was already "full". Clients learn the seat from `arena.seats.*`, which the relay
  writes from the state (d:819).

### 7.7 Seat-state rules each tick (step D; FIXED d:391-392, d:298; details PROPOSED, A5)

1. **Attract.** If `!attract`, no seat is `player` and no seat is `held` (every hold expired, or
   the last player watched): enter attract.
   - Every enabled non-`bots:` seat becomes `bot` (attract bot, `fresh = true`).
   - `attract = true`, pause running.
   - `restart()` at level 1.
2. **Auto pause.** Else, if `!attract`, no seat is `player` and some seat is `held`: if pause is
   running, pause = paused with `paused_by = 0`. The arena pauses while nobody is seated.
3. **Auto resume.** If pause is paused with `paused_by == 0` and some seat is `player`: pause =
   countdown.
4. **Attract never auto-pauses.** An all-`bots:` game (`bots: [1, 2, 3, 4]`) has no players and no
   holds, so it is in attract from its initial state and runs (A2, A4).

### 7.8 What the relay derives from the state (not kernel code, but the state must support it)

| Leaf | Value | Source |
|---|---|---|
| `arena.seats.s<n>` | the pid, `bot`, `held:<pid>:<tick>` (PROPOSED: tick = `hold_until`) or empty | d:819 |
| `arena.lanes` | the applied `lane_seat`, bottom first, such as `"4,3"` | d:820 |
| `arena.answers.<pid>` | `"<seq>:s<n>"`, `"<seq>:watch"` or `"<seq>:full"`, from the state at the event's tick (the log entry's `result`) | d:821-824 |

---

## 8. Lanes, re-layout and the goalie

### 8.1 Lanes by rank (FIXED: d:339-341, d:2041-2042)

- The occupied seats are those whose mode is not `empty` (player, bot, held).
- Sorted by seat number descending, they fill lane slots from the bottom (slot 0 at y 1.5) upward.
- The highest-numbered occupied seat plays the bottom lane, and the occupied lanes are always the
  bottom ones, contiguous.
- The goalie is whoever plays slot 0. The goalie's part belongs to the lane, not the seat (d:341).

### 8.2 The applied layout differs from the target

`lane_seat` is the **applied** layout. It changes only at a re-layout (d:365-368: "Lanes never move
otherwise"). Between a seat change and the re-layout (PROPOSED, A24):

- **A freed seat that is still laid out** (a lame duck) keeps its paddle in its lane, driven by
  the bot. It gets no serve balls. It disappears at the re-layout.
- **A newly seated player** (`fresh`) has no paddle until the re-layout, if its seat is not laid
  out. If its seat number is still laid out as a lame duck, the bot keeps driving that paddle until
  the re-layout, which then places the newcomer's paddle at the lane's centre.

### 8.3 The safe point and the re-layout (FIXED: d:365-372; details PROPOSED, A24)

**When it is pending.** A seat change (join, watch, hold expiry, an attract change) sets
`relayout_pending`. When it was not already pending, it also sets
`relayout_left = relayout_max_ticks` (2 s). Later changes do not extend it.

**Check (step P),** on each tick that is not paused and not counting down (A24):

- Apply when **no ball in flight** has its centre y below `lane_band_top` (8.5). Held balls ride
  their paddles and do not count.
- Otherwise, if `relayout_left == 0`, apply (forced, at most 2 s after the change: d:366).
- Otherwise `relayout_left -= 1`.

**Apply:**

- Recompute `lane_seat` by rank (8.1).
- **Moved paddles keep their x** (d:367). x is clamped to the new lane's half-width when the width
  changes (upper ↔ goalie; A24).
- A `fresh` seat's paddle is placed at the lane's centre, x = 12 (d:371), and `fresh` is cleared.
- A paddle is **placed** on its new line, not swept, "so it catches nothing on the way" (d:367-368).
- Held balls move with their paddle. Held balls of a seat that loses its lane are removed, without
  counting as a loss (A24).
- `relayout_pending = false`.

**A serve always applies any pending re-layout first,** since no ball is in flight then.

**Test 11 (d:1715-1716):** the goalie leaves and its hold expires mid-level. The lane above
becomes the bottom lane while balls are in flight, within 2 s, its paddle keeping its x.

### 8.4 The goalie (FIXED: d:396-406; Q11 (a))

- **Width.** `paddle_w * goalie_scale`: 3.75 against 3.0 (d:398).
- **Save.** A ball the goalie returns, after it passed at least one **occupied upper lane**, counts
  as a save. It is worth 5 points and is credited to the goalie's seat (`saves`) (d:399-400). Alone
  there are no upper lanes, so there are no saves (d:406). See A36 for "passed".
- **Rescue charge.** The team earns one every 20 bricks broken, and the bottom lane holds at most
  one (d:401-402). The goalie spends it by holding launch while holding no ball; the floor then
  bounces balls for 2 s (d:402-403). "A press meant for a serve that finds no ball spends the
  charge" (d:404-405). See section 9.4 and A6.

### 8.5 Spectators and a full room (FIXED: d:410-413)

When all seats are taken, or for a participant who asks only to watch: they watch with no inputs.
Joiners who found the room full take a seat in roster (pid) order when one frees (A26).

---

## 9. Serve, launch, automatic launch and the rescue

### 9.1 `serve()` (FIXED: d:209-210, d:225, d:303, d:1085; details PROPOSED)

1. Apply any pending re-layout (8.3).
2. Remove every ball.
3. For each laid-out seat whose mode is not `empty`, in ascending seat number (PROPOSED order, A19),
   create `serve_balls` balls (1 or 2) held on its paddle. Bots get them too (d:225, d:303). Each
   ball gets:
   - `id = next_ball_id++`
   - `held_by = s` and `held_index` 0 or 1
   - `toucher = s` (a served ball starts in its server's colour, d:230-231)
   - `mask = bit(s)` if seat s is a `player`, else 0 (A12)
   - `passed_upper = 0`, `brick_hits = 0` (the per-ball gain resets at the serve, d:1085)
   - `speed = level_speed`, `v = 0`
   - position on the paddle (A19)
   - `unstick_left` = unstick ticks
4. Set each such seat's `autolaunch_left = autolaunch_ticks`.
5. The cap is 8 (d:227). Four seats × 2 = 8 exactly, so a serve never exceeds it.

**Held ball position (PROPOSED, A19):** `y = L + r`.

- With one ball: `x = paddle_x`.
- With two: `x = paddle_x - r` (index 0) and `paddle_x + r` (index 1).

They ride the paddle every tick (J) and on every re-layout.

### 9.2 Launch (FIXED: d:211-214, d:1066)

A seat that holds balls and whose driving **launch is held on this tick** launches them all at
once. Held, not an edge: "on any tick its launch input is held" (d:211-212).

**Direction (7.5's formula with `u = axis / 2`):**

- `axis = axis64 / 64` of this tick's driving input. PROPOSED (A20): the input axis, as 7.5
  writes, not the actual motion.
- `d = normalize((u * angle_k, 1))`.
- English: `d.x += e * vp / s`, where `vp` is this tick's paddle displacement over dt (zero
  against a wall) and `s = ball.speed`. Then normalize again.
- Speed rules (13): the clamp and the shallow limit. Then `v = s * d`.

**Two held balls** are released together, "turned by the split angle either way" (d:212-213):

- `d_ccw = (c·dx - s·dy, s·dx + c·dy)` goes to index 0 (the left ball).
- `d_cw = (c·dx + s·dy, -s·dx + c·dy)` goes to index 1.
- Here c, s are `split_cos`, `split_sin`. The speed rules are applied to each (A19).

**On launch:**

- `held_by = 0`; the ball is in flight and swept in this tick's L (A20).
- `unstick_left = unstick_ticks`.
- A launch by the seat's own input sets `seat.launch_used = true` (A6).

### 9.3 Automatic launch (FIXED: d:215-216, d:293-294; tick convention PROPOSED)

- If `autolaunch_ticks > 0` and the seat holds balls and did not launch by input this tick:
  `autolaunch_left -= 1`. At 0 the balls launch as in 9.2, aimed by the driver's current axis, and
  `launch_used` is left unchanged.
- With the default 4 s the balls launch 4 s after the serve. **0 turns it off** (d:216).
- **Bots launch only by automatic launch** (d:293-294). With automatic launch off, a bot never
  launches (A38).

### 9.4 The rescue (FIXED: d:401-405, d:1055; the edge is PROPOSED, A6)

**Spend condition.** After the launches, for the seat in slot 0 (the goalie), all of:

- its driving launch is held, and `launch_used` is false;
- it holds **no** ball;
- `charge == 1`;
- `rescue_left == 0`.

**Then:**

- `charge = 0`
- `rescue_left = rescue_ticks`
- `launch_used = true`
- emit a rescue event

While `rescue_left > 0` the floor reflects (section 11). The rescue is active from the sweep of the
spend tick for exactly `rescue_ticks` sweeps (step M).

**Why the `launch_used` edge.** The host holds launch at least 100 ms. Without the edge, every
goalie serve launch would spend the charge on the very next tick, contradicting d:404-405. See A6.

---

## 10. Paddles (FIXED: d:1024-1027)

- `x(t+1) = clamp(x(t) + axis * paddle_speed * dt, hw, 24 - hw)`, with `axis = axis64/64` and
  `hw` half the lane's width. The lane clamp is the kernel's.
- **The paddle's velocity for english** is its actual displacement over dt: `vp = (x1 - x0)/dt`,
  which is 0 against a wall.
- **No acceleration.** The host's key ramp gives the feel (d:467-468, d:1027).
- **Driver.** A seat in mode `player` uses its recorded input. `bot` and `held` seats, lame ducks,
  and fresh seats still on a lame duck's paddle use the bot (16).
- **No paddle** for a seat that is not laid out.

---

## 11. Swept collision, step by step (FIXED: d:1031-1055, plus tests 1-5 at d:1696-1704)

For each ball in flight, in id order, with the step's remaining time `τ = dt`, a hit counter
`h = 0`, and `p`, `v` the ball's centre and velocity:

### 11.1 Candidates (d:1033-1036)

- **The walls and the ceiling.** The left plane `x = r`, normal (+1, 0). The right plane
  `x = 24 - r`, normal (-1, 0). The ceiling plane `y = 32 - r`, normal (0, -1).
  - While `rescue_left > 0`, also the floor plane `y = r`, normal (0, +1) (A18).
  - Wall ids: left 0, right 1, ceiling 2, floor 3 (A32).
- **Brick cells the grown segment crosses** (non-empty cells: plain, split or steel). Cells are
  found by a grid walk (DDA) over the segment from p to p + vτ grown by r.
  - PROPOSED equivalent: every grid cell overlapping the AABB of that segment, grown by r. This is
    a superset of the DDA's cells, and exact TOIs filter it, so the result is identical.
  - Cells outside the grid are ignored.
- **Each laid-out paddle, swept in its own frame.**
  - Its box at the sub-step's start is `X = x0 + vp * σ`, where `σ = dt - τ` is the time already
    used in this step.
  - The ball moves relative to it at `v_rel = v - (vp, 0)`. That covers the paddle's path from its
    start-of-step position to its end-of-step position.

### 11.2 Time of impact (d:1037-1039)

`t ∈ [0, 1]` is the fraction of τ. Let `w = v_rel * τ`; for static objects `v_rel = v`.

**Box.** For a box `[x0, x1] x [y0, y1]` grown by r, the candidate's surface is four face slabs and
four corner circles:

- **Face slab.** The face is a plane `q = c` with outward normal n along axis a, and extent
  `[lo, hi]` on the other axis b (the box's own extent, not grown). For example:
  - the bottom face is `y = y0 - r`, n (0, -1), extent `[x0, x1]`;
  - the top face is `y = y1 + r`, n (0, +1);
  - the left face is `x = x0 - r`, n (-1, 0), extent `[y0, y1]`;
  - the right face is `x = x1 + r`, n (+1, 0).
- **Face slab valid** iff:
  - `w·n < 0` (approach, 11.4);
  - the start is on the outside or on the plane: `(p_a - c)·n_a >= 0`;
  - `t = (c - p_a) / w_a` is in [0, 1];
  - `p_b + w_b·t` is in `[lo, hi]` inclusive.
- **Corner circle** with centre k (a box corner) and radius r, only when **rounded** (11.3):
  - `f = p - k`, `A = w·w`, `B = f·w`, `C = f·f - r·r`, `disc = B·B - A·C`.
  - Valid iff `A > 0`, `C >= 0` (outside or touching), `B < 0` and `disc > 0`.
  - `t = (-B - sqrt(disc)) / A`, in [0, 1].
  - Normal `n = (p + w·t - k) / r` (d:1038-1039). With `disc > 0`, `v·n < 0` holds.
- **A ball already inside a grown box** at the sub-step's start (after a placed re-layout, or
  rounding) meets none of its faces it is inside of. It passes out (PROPOSED, A24).

**Walls** are face slabs with unlimited extent.

### 11.3 Seams (d:1040-1042; test 3, d:1700-1701)

- A brick corner is rounded **only where both edge-neighbouring cells sharing it are empty**. For
  the corner at the top-left of cell (c, r), those are the left neighbour (c-1, r) and the one
  above (c, r-1). The diagonal cell does not count.
- Steel counts as occupied. Cells off the grid count as empty. Occupancy is read live, so a brick
  broken earlier in this step no longer blocks rounding.
- With rounding removed at seams, a ball along a row's underside meets flat faces only. At an exact
  seam both faces tie in t, and the lower cell id wins (11.5), so it "reflects off one flat face".
- Paddle corners are always rounded, with no neighbours.

### 11.4 Approach only (d:1043-1044)

A candidate counts only when the ball moves into its surface, `v·n < 0` (relative velocity for
paddles). So a ball leaving a surface it just hit never meets it again in the same step.

### 11.5 Ties (d:1045-1046)

- The smaller t wins.
- At equal t: the kind decides, **wall < steel < brick < paddle** (split bricks are bricks).
- Then the id: walls 0-3 (A32); cells `r*12 + c`; paddles by seat number (A32).
- Within one object (PROPOSED, A32): faces before corners (test 2: "a hit where face and corner
  meet takes the face", d:1698-1699). Faces in the order -y, +y, -x, +x. Corners in the order
  (x0, y0), (x1, y0), (x0, y1), (x1, y1).
- The order is total.

### 11.6 Paddles accept only from above (d:217-220, d:1047-1048; test 5)

A paddle candidate counts only when both hold:

- its normal points up: the top face, n = (0, 1), or a top-corner arc with `n.y > 0` (PROPOSED,
  A31);
- the ball moves down relative to the paddle (`v.y < 0`, since paddles never move vertically).

Otherwise the ball passes. A ball rising from a lower lane passes the paddles above it. A ball the
top lane misses falls to the next lane (d:217-220).

### 11.7 Response (d:1049-1051)

First move the ball to t: `p += v * (τ·t)` (absolute velocity), and `h += 1`.

- **Wall or ceiling** (and the rescue floor): `v = v - 2(v·n)n`. Speed rules (13). If
  `unstick_left == 0` and the surface is a side wall or the ceiling (not the floor), apply the
  unstick turn and reset the clock (15).
- **Steel:** reflect. The brick is not damaged. It counts as a brick hit for `brick_hits` (A11),
  then speed rules apply.
- **Plain or split brick** (A brick takes one hit per contact, and a hit reflects the ball whether
  or not the brick breaks, d:241):
  1. Reflect.
  2. Decrement the cell's hits: 3→2→1→empty and 2→1→empty, each code to code (4).
  3. `brick_hits += 1`, then speed rules (13).
  4. `unstick_left = unstick_ticks`: a breakable brick touch (d:307).
  5. **If broken**, in order (14.1-14.4):
     - score: points × pass bonus, then the mask resets;
     - the statistics;
     - the charge progress;
     - the extra-life check;
     - for a split brick, spawn two balls.
- **Paddle** (its seat q, laid out):
  1. Set the direction by 7.5 (section 12), with the paddle's x at the hit,
     `X_hit = x0 + vp·(σ + τ·t)`. Speed rules (13). `unstick_left = unstick_ticks`.
  2. `toucher = q`. If q is a `player`, `mask |= bit(q)`. A bot's touch adds nothing (d:254-255).
  3. `seats[q].returns += 1` (d:256-257).
  4. If q is in slot 0 (the goalie) and `passed_upper`: a **save**, +5 points (extra-life check)
     and `seats[q].saves += 1` (d:399-400).
  5. `passed_upper = 0`.
- **Record an event** for every response (d:1051).
- Continue with `τ = τ·(1 - t)` and recompute the candidates (cells may have changed).

**Passing an upper lane (PROPOSED, A36):**

- On each sub-segment with `v.y < 0`: for every laid-out slot k ≥ 1, if `p_start.y >= lane_y[k]`
  and `p_end.y < lane_y[k]`, set `passed_upper = 1`.
- The sub-segment runs between hits, or to the end of the step.

### 11.8 The K limit (d:1052-1054; test 7)

- After K = 4 hits in one step, the ball stops for the rest of that step: it stays at its 4th hit
  point with its new velocity.
- `S.k_limit_count += 1`. It is a state counter, and the tests assert it stays 0 in normal play at
  each rate.
- The same on every side.

### 11.9 Loss and the rescue floor (d:204, d:1003, d:1055)

- After a ball's sweep, if its centre `y < -r`, it is **lost**: removed and recorded as an event,
  with its id and toucher.
- While the rescue is active, the floor plane `y = r` reflects instead (11.1). A ball already below
  `y = r` when the rescue starts is not reflected, by the start-side rule, and may be lost (A18).

### 11.10 Several balls (d:1074-1078; test 4)

- Balls are a fixed array of up to 8, stepped in id order.
- When two balls reach a brick in one step, the lower id hits first. If that breaks it, the second
  finds the cell empty and passes. Cells are read live.
- Balls never collide with each other (d:221).

---

## 12. Angle control and english (FIXED: d:1063-1070; test 6)

On a paddle hit:

- `u = clamp((ball_x - paddle_x) / (hw + r), -1, 1)`. With the defaults, hw + r is 1.75 upper and
  2.125 for the goalie.
- `d = normalize((u * angle_k, 1))`, where `normalize(a) = a / sqrt(a.x*a.x + a.y*a.y)`.
- English: `d.x += e * paddle_vx / s`, where `s` is the ball's speed (`ball.speed`) and
  `paddle_vx = vp`. Normalize again.
- The shallow limit applies (13). Then `v = s * d`, so english keeps the speed (test 6).
- At `u = ±1`: `d = (±0.8660, 0.5)`, 30° above the horizontal, the steepest.
- At `u = 0`, with no english: straight up.

**Launch** uses the same formula with `u = axis / 2` (d:1066; 9.2).

**No trigonometry in the step** (d:1067-1070). Rotations use the rules' cos/sin pairs.

---

## 13. Speed rules (FIXED: d:1082-1086; test 7)

"After every bounce". PROPOSED (A23): also after a launch, a split spawn and an unstick turn, so
that every ball in flight always satisfies the limits.

1. **The per-ball gain** (a brick hit only, steel included, A11):
   - `brick_hits += 1`;
   - if `brick_hits % 10 == 0`: `speed *= 1.02`.
   - That is 2% for every 10 bricks it hits, up to the maximum, reset at the serve (d:1085).
2. **The clamp:** `speed = clamp(speed, ball_min, ball_max)`.
3. **Rescale.** `v = v * (speed / |v|)` (PROPOSED, A23: speed is held as a scalar, so rounding
   never drifts |v|).
4. **The shallow limit.** If `|vy| < min_vy_share * s`:
   - `vy = sign(vy) * min_vy_share * s`
   - `vx = sign(vx) * sqrt(s*s - vy*vy)`
   - with `s = speed` and `sign(0) = +1` (A23).
   - Written exactly so, the test `|vy| >= min_vy_share * s` holds bit for bit afterwards.
   - Without it, a nearly level ball bounces between the walls for ever (d:1083-1084).

**The level's serve speed (d:266-267, d:1086):**

- `level_start_speed(1) = ball_speed`.
- `level_start_speed(n) = min(prev * 1.05, 0.8 * ball_max)`, by repeated multiplication, never
  `pow`. See A16 for an override above the cap.

| Level | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9+ |
|---|---|---|---|---|---|---|---|---|---|
| Speed | 11 | 11.55 | 12.1275 | 12.7339 | 13.3706 | 14.0391 | 14.7406 | 15.4776 | 16 (cap) |

Test 7 runs bots for 10 minutes at each rate and checks three things for every ball in flight
(held balls have v = 0 and are excluded):

- `ball_min <= |v| <= ball_max`;
- `|vy| >= min_vy_share * speed`;
- `k_limit_count == 0`.

---

## 14. Bricks, split balls, scoring, lives and the end of a level

### 14.1 Brick kinds (FIXED: d:235-241, d:1311)

| Cell char | Kind | Hits | Breaking scores | Needed to clear |
|---|---|---|---|---|
| `.` | empty | | | |
| `1` `2` `3` | plain | 1, 2 or 3 | `10 * starting hits * pass bonus` (d:247) | yes |
| `#` | steel | never breaks | nothing | **no** (d:238) |
| `*` | split | 1 | `30 * pass bonus` (d:248), and two balls | yes |

Cracks show lost hits, and the frames are drawing's: 6 and 7 are cracked with 1 or 2 hits lost
(d:1219). So the state keeps the starting hits as well as the hits left (the codes in section 4).

### 14.2 The pass bonus (FIXED: d:252-255; test 12; PROPOSED A12)

- Each ball keeps the set of **player** seats whose paddles touched it since it last broke a brick,
  a 4-bit mask (d:252-253).
- A broken brick's points are multiplied by the number of seats in the set, 1 to 4:
  `max(1, popcount(mask))`. An empty set, all bots, gives 1 (A12).
- After the break the set "starts again from the last toucher": `mask = bit(toucher)` if that seat
  is a `player`, else 0.
- A bot's touch adds nothing. Alone, the bonus is always 1 (d:254-255).
- Steel and unbroken hits change nothing.

### 14.3 Split bricks (FIXED: d:226, d:1076-1078; details PROPOSED, A21)

A broken split brick adds two balls at its **centre**:

- The directions are the breaking ball's direction turned by 20° either way, CCW first (lower id)
  and then CW (A21), using `split_cos` and `split_sin`. The breaking ball's direction is taken
  **after** its own response.
- They take the next ids.
- **Cap.** At most 8 balls (held and in flight) are in play. A spawn beyond the cap is dropped and
  takes no id (d:227).
- **Inherited:**
  - the breaker's colour (`toucher`, d:231)
  - its post-reset mask
  - its `speed`
- **Reset:**
  - `brick_hits = 0`
  - `unstick_left` = unstick ticks
  - `passed_upper = 0`
- Speed rules are applied to each.
- Spawned balls are **not** swept in the tick that spawns them (A20).

### 14.4 Statistics (FIXED: d:256-257; scope PROPOSED, A13)

- Bricks broken are credited to the breaking ball's `toucher`.
- Returns are credited to the paddle that bounced the ball.
- Saves are credited to the goalie seat.
- They are kept per seat, shown in each lane's tag and at game over. Nothing ranks players.

### 14.5 Score, lives and extra lives (FIXED: d:245-261; details PROPOSED, A14)

- **One team score.**
- **Lives.** A shared pool, starting at `lives` (3).
- **Extra lives.** Whenever the score rises: `while (score >= next_life_at) { next_life_at += 1000;
  if (lives < 5) ++lives; }`. An award at the cap is not banked. `next_life_at` starts at 1000.
- All these numbers are rules data (d:260-261).

### 14.6 The end of a level (FIXED: d:265-268, d:249; test 8)

When no cell coded 1-6 or 8 remains, at step N:

1. `score += 100 * (number of seats in mode player)`. Bots don't count; held seats are bot-driven
   and don't count either (d:249; A15).
2. Then the extra-life check.
3. Remove every ball, in flight and held ("balls in flight are removed"; the held ones are
   re-served).
4. `ph = level_clear`, `phase_left = level_banner_ticks` (2 s).
5. When it reaches 0: `level += 1`, the cells of the new level (A35), and
   `level_speed = level_start_speed(level)`. Then `serve()`.

After level 2 the generator keeps making levels, and the game goes on until the lives run out
(d:267-268). On a client, a level's end, a lost life, game over and a restart show only once a
snapshot confirms them (d:268-269, d:913-915). That is the host's; the kernel only emits events.

### 14.7 A lost life (FIXED: d:258-260; formalized PROPOSED, A15)

The design's rule: "a life is lost when the last ball in flight is lost and no seat holds a ball
that launches by itself; with automatic launch off, a held ball does not hold off the loss".

PROPOSED (step O, in `ph == play`): let `in_flight` and `held` count the balls; then

```
life_lost = in_flight == 0 && ( held == 0 || (autolaunch_ticks == 0 && lost_this_tick > 0) )
```

- A fresh serve has `held > 0` and nothing lost this tick, so it does not trigger the rule.
- An empty array always loses a life, which catches held balls removed by a re-layout.

**When a life is lost** (event):

- `lives -= 1`.
- If `lives == 0`: remove all balls, `ph = game_over`, `phase_left = game_over_ticks`.
- Else `serve()` at once, in the same tick (A42). The serve clears held balls and re-serves every
  seat.

### 14.8 Game over and restart (FIXED: d:287-289, d:1161; A4)

- **Game over.** The 3 s banner shows the team score and each seat's statistics. After it, a
  launch held on any **player** seat restarts.
- **`restart()`:**
  - level 1 and its cells, `level_speed = ball_speed`
  - `score = 0`, `lives = rules.lives`, `next_life_at = 1000`
  - `charge = 0`, `charge_progress = 0`, `rescue_left = 0`
  - statistics zeroed
  - `ph = play`, `phase_left = 0`
  - pause running, `paused_by = 0`, `countdown_left = 0`
  - **the same seats**, with holds and their deadlines kept, and `waiting` kept
  - `next_ball_id` keeps counting (A41)
  - then `serve()`
- **A restart is the kernel's own:** a launch after game over, or the first join in attract mode
  (d:1161).

### 14.9 The rescue charge (FIXED: d:401-402; A17)

On every brick broken (plain or split): `charge_progress += 1`. At 20: `charge_progress = 0` and
`charge = 1` (it saturates at 1: "the bottom lane holds at most one"). The charge and its progress
persist across lives and levels, and reset at a restart.

---

## 15. Balls that never come back: unstick (FIXED: d:307-310, d:1051; test 13)

**The clock.**

- A ball's `unstick_left` (10 s in ticks) is reset to full on launch, on a spawn, on a paddle
  touch and on a **breakable** brick hit. Steel and walls do not reset it.
- It decreases once per running tick while the ball is in flight. Paused and countdown ticks freeze
  it (d:277-278).

**The turn.** When `unstick_left == 0`, at its **next wall or ceiling bounce**, after the
reflection:

- turn the direction by the rules' `unstick_cos` and `unstick_sin`:
  `d' = (c·dx - s·dy, s·dx + c·dy)`, a counter-clockwise turn, the literal positive rotation (A22);
- reset the clock;
- then apply the speed rules (13), so the shallow limit holds after the turn (A22 reorders d:1051's
  listing for that reason).

This ends loops between the ceiling, the walls and steel that the shallow limit does not catch. A
BK1 test builds such a loop and expects it broken within `unstick_s` plus one bounce (d:309-310,
d:1719-1720).

---

## 16. Bots (FIXED: d:293-295, d:1165-1167; gain and details PROPOSED, A8)

**What a bot is:**

- Bots are pure functions of the state, computed inside the step (d:293), so they are exact on
  every side and cost no prediction (d:902, d:1564).
- A bot drives:
  - `bots:` seats (for the whole game, d:300);
  - attract seats (d:296);
  - held seats (a leaver's or a stalled player's lane, d:376-377, d:388-389);
  - lame-duck lanes (A24).

**The axis.** For a bot seat in lane slot k with line `L = lane_y[k]` and paddle x:

1. Candidates are balls **in flight** with `vy < 0` and centre `y > L + r`, "coming down to its
   lane".
2. Each one's time to the line is `t_b = (y - (L + r)) / (-vy)`. The soonest (smallest `t_b`) wins;
   ties go to the lower id.
3. `x_hit = x + vx * t_b`. Fold the side walls in by reflection, into `[r, 24 - r]`:
   - `W = 24 - 2r`, `m = fmod(x_hit - r, 2W)`
   - if `m < 0`, `m += 2W`; if `m > W`, `m = 2W - m`
   - `target = r + m`
4. `axis = clamp((target - x) * bot_gain, -1, 1)`, quantized to 64ths:
   `axis64 = (int)std::lround(axis * 64)`.
5. If no ball is coming down: `axis64 = 0` (PROPOSED, A8).

`bot_gain` defaults to 2.0 per unit (PROPOSED, A8): full speed beyond 0.5 units, and no overshoot at
any allowed rate, since `gain * 16 * dt <= 0.534 < 1`.

**Launch:**

- A bot never holds launch to serve. It launches only by automatic launch (d:293-294; 9.3).
- **Rescue:** a bot in slot 0 sets `launch = true` for one tick when all of these hold (d:294-295;
  PROPOSED reading of "passes the goalie's line out of its reach"):
  - `charge == 1` and `rescue_left == 0`;
  - it holds no ball;
  - some ball in flight has `vy < 0` and `y < lane_y[0]`. Below the face it can no longer be
    bounced, since paddles accept only from above.
- `launch_used` applies to bots too.

**Counting.** Bot seats count toward neither the level bonus nor the pass bonus (d:303). A bot
goalie's saves score (the design does not exclude them).

**The bench and tests** use `bots: [1, 2, 3, 4]` with `serve_balls: 2`, which puts 8 balls in play
at every serve (d:301-302, d:1381).

**A9, a risk to raise:** the bot as written centres the ball, giving `u ≈ 0` and a vertical return.
A vertical ball in a cleared column ping-pongs between a bot paddle and the ceiling or steel for
ever, and paddle touches reset the unstick clock. Bot-only runs may then never clear level 1, which
the gate's "two levels" needs (section 21).

---

## 17. Pause, exactly (FIXED: d:271-279, d:1162-1164; test 9 at d:1710-1711)

**While paused:**

- The tick advances.
- Control events apply: seats, holds, waiting, joins and leaves (d:275-276).
- Hold deadlines are absolute and run on, so holds expire while paused.
- Attract may start once every hold has expired (d:391-392). That is a restart, and it unpauses.
- Inputs in force and stamps are still recorded, as bookkeeping for the replay (A33).
- **Nothing else changes.** These are frozen:
  - balls and paddles;
  - the score and the phase;
  - the game timers: automatic launch, banners (`phase_left`), the rescue, the countdown, the
    per-ball unstick clocks and the re-layout timer (A24);
  - lanes: no re-layout while paused.

**Test 9 reading:** every field but the tick, the holds and the seats that holds change is unchanged
over 1000 paused ticks. The test must feed constant inputs, or compare everything except the
inputs in force and the stamps (A33).

**The resume countdown** (1 s):

- Balls stay frozen, and so do all game timers but the countdown.
- Launches and the rescue are ignored.
- **Paddles move** with their drivers' inputs, and held balls ride them (PROPOSED, A7: "Resuming
  counts down 1 s before the balls move again").
- Balls move first on tick T + countdown_ticks, where T is the resume event's tick.

**Who:**

- Any seated player pauses, and any seated player resumes (Q10 (a)).
- The banner names who paused: `paused_by` is a seat, and the host maps it to the pid's
  `profile.name`.
- Pause and resume are control events at a tick. Alone, the local holon stamps them at once
  (d:279).
- Focus loss, a hidden page and a mount losing the focus are host decisions that send a pause
  (d:280-283).

---

## 18. The events struct (output; FIXED list d:1149, d:1051; additions PROPOSED for 8.2)

The design's list: "bricks hit and broken, balls lost, saves, rescues, phase changes", plus "record
an event" for every collision response (d:1051).

PROPOSED contents, appended to by `step` and cleared by the caller, so a multi-tick advance
accumulates them (A40). The events are not part of the state and are not hashed:

```cpp
struct events {
  struct hit   { std::uint64_t tick; std::uint32_t ball; std::uint8_t kind;  // wall/steel/brick/paddle
                 std::uint8_t id; double x, y; };          // every response (d:1051)
  struct brick { std::uint64_t tick; std::uint32_t ball; std::uint8_t cell;
                 std::uint8_t before, after; std::uint32_t points; };      // hit and broken (d:1149)
  struct paddle{ std::uint64_t tick; std::uint32_t ball; std::uint8_t seat; bool save; }; // flash (d:1196), saves
  struct lost  { std::uint64_t tick; std::uint32_t ball; std::uint8_t toucher; };
  struct spawn { std::uint64_t tick; std::uint32_t ball; std::uint8_t cell; };  // split
  struct launch{ std::uint64_t tick; std::uint8_t seat; bool automatic; };
  std::vector<hit> hits; std::vector<brick> bricks; std::vector<paddle> paddles;
  std::vector<lost> lost; std::vector<spawn> spawns; std::vector<launch> launches;
  // phase changes and seat changes, each with its tick:
  // served, level_cleared(level), next_level(level), life_lost(lives), extra_life(lives),
  // game_over, restarted, attract_started, attract_ended, paused(seat), countdown, resumed,
  // rescue_spent(seat), rescue_ended, relaid(lane_seat), seats_changed, k_limit(ball)
  std::vector<std::pair<std::uint64_t, std::uint8_t /*kind*/>> phase; // plus a payload as needed
};
```

The host needs these for its writes (8.2, d:1191-1202):

- **Hit flash.** It comes from the paddle events; the flash timing is the host's (d:1196).
- **Rescue frames** come from the rescue events and `charge`.
- **The banner** comes from the phase events.
- **Phase changes waiting for confirmation** come from 6.8, step 6 (d:913-915).

---

## 19. What `hash(state)` covers, and state invariants

**`std::uint64_t hash(const state &)` (d:1151).**

- **Coverage.** It covers **every field of `state`, section 4**, in declaration order, including:
  - the tick and the phase, `attract`, the pause fields and every timer;
  - the cells, the level, `level_speed`, `next_ball_id`, and every ball field (held state, toucher,
    mask, `passed_upper`, `brick_hits`, `unstick_left`, position, velocity, speed);
  - every seat field: mode, pid, hold, `fresh`, x, input in force, stamp, `launch_used`,
    `autolaunch_left`, statistics;
  - `lane_seat` and `relayout_*`;
  - the score, lives, `next_life_at`, `charge` and `charge_progress`;
  - `k_limit_count`;
  - `waiting`;
  - the event log ring (A34).
- **Why everything.** The gate requires "a copy decoded from a snapshot mid-run must step to the
  same hashes" (d:1100-1101). The client compares its predicted hash at T with the restored
  snapshot's (d:903-904). Since encode carries all of it (test 14: "control events and acknowledged
  stamps included", d:1721-1722), hashing all of it is consistent.
- **Not hashed:**
  - interpolation (d:1304-1305)
  - the `events` output
  - the rules (they have their own identity, the revisioned section, d:760-761)
- **Method (PROPOSED):** 64-bit FNV-1a, the libcvc precedent (`src/cvc/physics/boat.cpp:62`,
  `field_step.cpp:342`).
  - Fold each field explicitly: integers as fixed-width little-endian, doubles as their 64-bit
    pattern (`memcpy`/`bit_cast`), each `pid_text` as `len` plus `len` bytes.
  - **Never hash raw struct memory** (padding).
  - Hash only `balls[0, ball_count)` and `waiting[0, waiting_count)`.
  - Hash the log in ring order from its oldest entry.

**Invariants `decode` must check** (hostile bytes, d:862-864, d:1722; the codec digest owns the
format, where doubles travel as 16 hex digits of their bits, d:863). `step` must also never loop
or crash on any state that decode accepts:

- **Balls.**
  - `ball_count <= 8`.
  - Ids are strictly increasing, nonzero and `< next_ball_id`.
  - `held_by` is in 0..4. A holding seat is laid out and not empty, and holds at most 2 balls.
  - `toucher` is in 1..4 and `mask <= 15`.
  - In flight: `speed > 0` and finite.
  - Every double is finite.
- **Cells and seats.**
  - Every cell code is `<= 8`.
  - The enums are in range, `pid_text.len <= 63`, and `axis64` is in [-64, 64].
  - `lane_seat` lists distinct seats from slot 0 contiguously, then zeros.
- **Counts.**
  - `waiting_count <= 12`, with the waiting list sorted and unique.
  - `paused_by` is in 0..4 and `level >= 1`.
  - `charge <= 1` and `charge_progress < 20`.

Rules-dependent bounds (`lives <= 5`, enabled seats) cannot be checked without the rules. `step`
must tolerate them.

---

## 20. Not the kernel's (to keep BK1 inside its line)

- **The host (BK3b)**, d:422-446, d:663-682, d:1184-1209:
  - key and pad reading, quantizing steer, the 100 ms latch, the heartbeat and the 20 Hz rate;
  - focus gating, and zeroing the intent on focus loss;
  - easing, banners' text and "Press launch" / "Click to play";
  - the speed band for `balls.frames` (the fast frames 8-15: **no threshold is given anywhere**, a
    BK3b gap);
  - sizes written from the rules and the alpha 0.6 for bot-held paddles;
  - tones and the level digest status.
- **arena_world and server_pump (BK3a, BK6):**
  - stall detection (`stall_s`) and pid ↔ event stamping;
  - answers, seats and lanes leaves;
  - the snapshot every `round(hz/30)` ticks (2, 4 or 8), with `bricks` only on snapshot ticks
    (d:849-866);
  - prediction, the replay, re-applying own proposals at `max(stamp, T+1)` (d:903-909), and
    confirmation of phase changes.
- **Interpolation** with `alpha` between the two newest states (d:1302-1305). The state is
  copyable, so the host keeps two.

---

## 21. BK1 tests, mapped to the rules (d:1694-1739)

| # | Test | Rules |
|---|---|---|
| 1 | A ball at maximum speed against a 0.75 brick at 64 angles: no tunnelling at 60, 120 and 240 Hz | 11.1-11.2 |
| 2 | A corner hit reflects about the corner's normal; a face-and-corner meeting takes the face | 11.2, 11.5 |
| 3 | Seams: a ball along a row's underside reflects flat | 11.3 |
| 4 | Two balls reach a 1-hit brick in one step: the lower id breaks it and the other passes | 11.10 |
| 5 | A rising ball passes an upper paddle; a falling one bounces; a moving paddle uses the relative velocity | 11.1, 11.6 |
| 6 | Offsets -1, 0 and 1 give the pinned directions; english keeps the speed | 12 |
| 7 | A 10-minute bot run at each rate: speed within its limits, `|vy|` at or above the shallow limit, the K counter 0 | 13, 11.8, 16 |
| 8 | Serve with `serve_balls` 1 and 2; launch held on any tick; automatic launch; losing the last ball, with automatic launch on and off; clearing a level; game over; restart | 9, 14.6-14.8 |
| 9 | A pause: only the tick, the holds and the seats change over 1000 ticks; holds expire; a resume counts down 1 s | 17 |
| 10 | Fill 4, 3, 2, 1; lanes by rank; a join's lane at the safe point and its ball at the serve; leave → bot for `hold_s`; rejoin; stall = leave | 7, 8 |
| 11 | The goalie leaves and the hold expires: the lane above becomes the bottom lane within 2 s, keeping its x | 8.3 |
| 12 | The pass bonus (1, 2, 4 seats; a bot's touch adds nothing); the level bonus counts no bot; saves; the rescue charge | 14.2, 14.6, 8.4, 9.4 |
| 13 | A constructed loop broken within `unstick_s` plus one bounce | 15 |
| 14 | Encode/decode round-trip bit for bit (events and stamps included); a hostile string is refused with a reason | 19 |
| 15-16 | Level digests, checks and two threads | the levels digest |
| 17 | The gate: four bots and one scripted seat (joins, a leave, a stall, a pause), two levels, 36,000 ticks, hashed every step and pinned at 60, 120 and 240 Hz; a decoded copy mid-run gives the same hashes; native and wasm | all |

**Test 17's configuration** is "four bots plus a recorded input script for one seat" (d:1098-1099).
The most consistent reading with A2 and A3:

- The rules have `bots: [1, 2, 3]`. The initial attract state has four bots: three `bots:` seats and
  the attract bot in seat 4.
- One scripted pid joins (a restart, seat 4), leaves, rejoins within the hold, stalls, rejoins, and
  pauses and resumes. Each leave or stall auto-pauses the arena, since no player is seated.
- To be sure of reaching level 2 within 36,000 ticks (150 s at 240 Hz) despite A9, the gate may use
  hand-made level rows in its rules (`levels: {rows: …}`, d:2045-2046).

**The golden (10.5, d:1453-1454)** needs level 1 at the serve, automatic launch off and bots off.
`autolaunch_s: 0` and `bots: []` must be supported, and a served state with the ball held on seat
4's paddle is stable.

---

## 22. Ambiguities and the readings taken

| # | Where | The gap | The reading taken |
|---|---|---|---|
| A1 | d:1133, d:1139, d:1148, d:854 | `control_event.player` is a `uint8` but join and watch "carry a pid the state then maps". `player_input` has no stamp, yet the state keeps "last stamps". | Every event carries a `pid_text` (63 bytes). `player_input.player` is the seat number, which the state maps to a pid (`seats[s].pid`). `player_input` gains `stamp`. Longer pids are BK3a's to refuse or map. |
| A2 | d:296-299, d:2043-2044 | The initial state is not stated. | The initial state is attract at level 1. `start: play` means the host stamps `join("you")` at once, so a restart at level 1 seats the user in seat 4 (BK3b test 1). A relay's room is in attract until someone joins. |
| A3 | d:298-299 | "the bot leaves the joiner's seat": do the other attract bots stay? | All attract bots leave. Otherwise a lone player would keep three bot teammates (contradicting R6 and d:358-359), and later joiners would find no free seat. `bots:` seats stay. |
| A4 | d:288 | Game over waits for "a launch from any player's seat", but attract and all-bot games have none. | With no `player` seat, a game over restarts as soon as `phase_left` reaches 0 (the game-over banner, 3 s). |
| A5 | d:391 | "When no seat is held by a player the arena pauses": how does it unpause? | An auto pause has `paused_by = 0`. A player being seated again (join or rejoin) starts the countdown. Attract never auto-pauses. |
| A6 | d:402-405 vs d:211-214, d:663-664 | Held launch plus the host's ≥100 ms latch: a goalie's serve launch would spend the charge the next tick. | `seat.launch_used`: set when the seat's own launch input launches balls or spends the charge, cleared when its launch input is false. The rescue needs launch held, not used, and no ball held. A press that finds no ball (it already auto-launched) still spends the charge, as d:404-405 says. |
| A7 | d:274, d:277-278 | What moves during the countdown; the timer tick convention. | During the countdown, paddles move, while balls, launches and the other timers are frozen. A pause during the countdown cancels it. A timer set to N on tick T fires on tick T+N. |
| A8 | d:1165-1167 | No `gain` value; the case of no ball; which line; how to quantize. | `bot_gain` = 2.0 a unit, as rules data (not a document key). With no ball coming down, `axis64 = 0`. The line is the contact height `L + r`. Quantize with `lround(axis*64)`. The rescue fires on a ball in flight falling below `lane_y[0]`. |
| A9 | 16 | **Risk:** the bots centre each catch, giving u ≈ 0 and vertical returns. A vertical ball in an empty column loops between the paddle and the ceiling for ever, and paddle touches reset the unstick clock. | **This needs a decision** (coordinator or Joe), for example a fixed bot aim offset. Until then, the gate may use hand-made levels (section 21). This affects tests 7 and 17 and attract mode. |
| A10 | d:277-278, d:1163 | A "speed-up" timer is listed among the game timers, but 7.7 has no timed speed-up. | No speed-up timer exists. The per-ball brick counter is the only speed-up state, and it changes only in running ticks. |
| A11 | d:1085 | "for every 10 bricks it hits": is steel counted? | Every brick contact counts, steel included (3.5 lists steel as a brick kind). |
| A12 | d:252-255 | Is the multiplier 0 when the set is empty? What mask does a serve give, and what do split balls inherit? | `max(1, popcount)`. A serve's mask is the server's bit if the server is a player. Split balls inherit the breaker's post-reset mask, toucher and speed. |
| A13 | d:256-257 | "Per-player statistics" | They are kept per seat, zeroed when a new pid takes the seat (join step 4) and at a restart, and kept across a hold and rejoin. |
| A14 | d:258 | "one more every 1000 points, up to 5" | Thresholds 1000, 2000 and so on. Each one crossed gives +1 if lives < 5, and is lost otherwise. |
| A15 | d:249, d:258-260 | "seats held by players"; a level clear and a lost life in one tick; the exact life-loss trigger. | Count seats in mode `player` only. A level clear wins over a lost life. The life-loss formula is the one in 14.7. |
| A16 | d:1086 | `ball_speed` overridden above `0.8 * ball_max` | Level 1 is `ball_speed`. Later levels are `max(prev, min(prev*1.05, cap))`, so they are never slower. |
| A17 | d:401-402 | Does the charge carry over, and does the count saturate? | Progress resets at 20 even when a charge is already held. The charge persists across lives and levels and resets at a restart. |
| A18 | d:1055 | Where the rescue floor is | The plane is y = 0, with the centre's contact at y = r, like the other walls. A ball already below y = r when the rescue starts is lost. The rescue covers `rescue_ticks` sweeps from the spend tick. |
| A19 | d:209-213, d:225 | The positions of two held balls; which turns which way; serve order | Held balls sit at `paddle_x ∓ r`. Index 0 (left) turns CCW and index 1 turns CW. Serves go by ascending seat number, and within a seat index 0 then 1. |
| A20 | d:212, d:1066, d:1077-1078 | Aim by the input axis or the motion? When are launched and spawned balls swept? | `u = axis/2` from the input axis, with english from the actual displacement. Balls launched in step K are swept in the same tick, from their position after the paddle moves. Split spawns wait for the next tick. |
| A21 | d:1077 | The breaker's direction before or after the bounce | After its response. The CCW ball gets the lower id. Spawns copy `speed`; `brick_hits = 0`. |
| A22 | d:308, d:1051 | The sign of the unstick turn; its order against the speed rules | The positive (CCW) rotation by `(unstick_cos, unstick_sin)`, applied after the reflection and **before** the speed rules, so the shallow limit holds. |
| A23 | d:1082-1084 | Speed as a scalar or as \|v\|; `sign(0)` | The state keeps `ball.speed`, and v is rescaled to it after every bounce. `sign(0) = +1`. The rules also apply after a launch, a spawn and a turn. |
| A24 | d:365-372 | Held balls in the band test; the 2 s timer while paused; the old paddle until the re-layout; the clamp; the held balls of a seat that loses its lane | Held balls do not count. The re-layout timer is a game timer (frozen while paused and counting down), and no re-layout happens while paused. A freed seat's paddle stays, bot-driven, until the re-layout. A fresh seat goes to x = 12 at the re-layout. x is clamped to the new width. Held balls of a lane removed at a re-layout are removed (not a loss). A serve applies any pending re-layout. A ball already inside a placed paddle passes out. |
| A25 | d:2041 | Which seats `seats: n` enables | Seats 5-n..4, so a lone player is always P4 (d:349-350). |
| A26 | d:410-411, d:821 | Does a watcher also take a freed seat? Is `watch` from a seated player a hold? The waiting-list bound. | Only joiners answered "full" wait, kept sorted by pid (roster order, d:825-826) and capped at 12. A `watch` frees a seated player's seat at once, with no hold. |
| A27 | d:378-379 | A rejoin on the deadline tick | Events are applied before holds expire, so a rejoin stamped at `hold_until` keeps the seat. The seat frees on the first tick with `tick >= hold_until`. |
| A28 | d:1004, d:2048, d:855 | The grid's position when `brick_w` or `brick_h` is overridden; the cell encoding | x0 = 12 - 6·`brick_w` (centred) and the top fixed at 28, validated as in 2.2. Cells use the 9 codes of section 4, one nibble each. |
| A29 | d:997 vs d:2047-2050 | "Override any of them" against appendix A's list | The struct holds them all; only appendix A's names are document-overridable. |
| A30 | d:890-892 | How seconds round to ticks | `llround(s * hz)`, at least 1 tick (0 kept only for `autolaunch_s`). |
| A31 | d:1047 | "a normal pointing up" | The top face, and the top corner arcs where `n.y > 0`. |
| A32 | d:1045-1046 | The ids of walls and paddles; ties within one object | Walls are left 0, right 1, ceiling 2, floor 3. Paddles go by seat number. Within one object, faces come before corners, in the face and corner orders of 11.5. |
| A33 | d:854, d:1710-1711 | Inputs in force while paused against test 9's "unchanged" | They are recorded every tick (the replay needs them). Test 9 holds its inputs constant. |
| A34 | d:854, d:1721 | "control events applied since the last snapshot" | The state keeps a ring of the last 16 applied events (tick, kind, pid, result) and a total count. It is never cleared by others, so it is in the hash. arena_world sends the entries newer than the previous snapshot. |
| A35 | d:1316-1349, d:2045-2046 | The level index base; hand-made levels after the last | Levels are 1-based (`generate_level(rules, 1)` is level 1). Hand-made rows cycle from the first, and the speed keeps rising. |
| A36 | d:399-400 | What "passed an occupied upper lane" means | A sub-segment moving down crosses below `lane_y[k]` for a laid-out slot k ≥ 1. Any paddle touch clears it. |
| A37 | d:1844-1846 | BK4 test 1: "seat 4 is you" alongside `bots: [4]` | Not BK1. These must be two configurations, since a `bots:` seat is never a player's. |
| A38 | d:293-294, d:215-216 | Bots with automatic launch off | They never launch, as written, so a bots-only game with `autolaunch_s: 0` holds its balls still (the golden relies on bots being off). |
| A39 | d:1142 | `inputs.tick` against `state.tick` | `state.tick` is the tick stepped through. `step` sets `tick += 1`, and `inputs.tick` must equal it (a contract, asserted in debug). `initial_state` takes the holon's current tick. |
| A40 | d:1150 | Does `step` clear `events` or append? | It appends; the caller clears. |
| A41 | d:228 | "never reused within a game": is the counter reset at a restart? | It is never reset, so ids stay unique for the state's life and no host easing confuses two games' balls. |
| A42 | d:209 | A serve after a lost life: when? | The same tick, with no banner. |
| A43 | 6 | The tick a phase changes on | The tick that serves or restarts launches nothing. Play proceeds from the next tick. |
| A44 | d:1143 | Duplicate inputs for a seat; inputs for seats not held by a player | The last entry wins; the others are ignored. |

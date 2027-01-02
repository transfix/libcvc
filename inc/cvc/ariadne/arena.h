#ifndef CVC_ARIADNE_ARENA_H
#define CVC_ARIADNE_ARENA_H
// Tierwall's arena kernel, `bricks@1` (docs/roadmap/ARIADNE_CANVAS_CV10.md 7.9, BK1): the rules,
// the state as plain data, one fixed step, the bots, the level generator `bricks_levels@1`, the
// hash and the snapshot codec. A co-operative brick-breaker for up to four seats in four lanes on
// a fixed field, 24 wide and 32 high, y up.
//
// Core, GL-free and standard library only: no app, no state tree, no clock, no randomness in the
// step and nothing held between calls (no statics). Every function is a pure function of its
// arguments, so two apps on two threads, a relay and its clients all step the same bits.
//
// Determinism (7.8): doubles with + - * / and sqrt alone, in the kernel's sources, which are on
// the library's exact-math list (no FMA contraction). Nothing in this header computes with
// doubles: an inline helper here would compile with the caller's flags, so every floating-point
// function is declared here and defined in src/cvc/ariadne/arena_*.cpp. Angles arrive as rules
// numbers (cosine and sine pairs); inputs are integers and booleans; the bots are computed inside
// the step from the state; balls step in id order; every tie has a total order.
//
// The readings A1-A44 of the BK1 rules digest (docs/roadmap/ARIADNE_CANVAS_CV10_BK1_RULES.md) are
// taken as written, with A9 decided (the bots aim their returns, detail::bot_drive below).
// Section numbers in comments are the design's (7.x is its kinematics) unless they say "rules"
// (the rules digest's), "spec_levels" (the levels digest, ARIADNE_CANVAS_CV10_BK1_LEVELS.md) or
// "spec_infra" (the codec, gate and wiring digest, ARIADNE_CANVAS_CV10_BK1_INFRA.md, whose own
// readings are "spec_infra AN"). The three are beside the design, in docs/roadmap.
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace cvc::ariadne::arena {

// ── sizes ───────────────────────────────────────────────────────────────────────────────────────
inline constexpr int kCols = 12;                        // brick grid columns (design 3.2, 9.1)
inline constexpr int kRows = 8;                         // brick grid rows; row 0 is the top
inline constexpr int kCells = kCols * kRows;            // cell index r * kCols + c
inline constexpr int kSeats = 4;                        // seats 1..4, held as seats[s - 1]
inline constexpr int kLanes = 4;                        // lane slots; slot 0 is the bottom
inline constexpr int kMaxBalls = 8;                     // balls in play, held and in flight
inline constexpr int kPidBytes = 63;                    // a participant id's bytes (A1)
inline constexpr int kMaxWaiting = 12;                  // joiners answered "full" (A26)
inline constexpr int kLogSize = 16;                     // control events applied, a ring (A34)
inline constexpr int kDraws = 64;                       // the generator's draws; 64: the fallback
inline constexpr std::size_t kMaxSnapshotBytes = 16384; // decode refuses a longer input first

inline constexpr std::string_view kKernelName = "bricks@1";
inline constexpr std::string_view kGeneratorName = "bricks_levels@1";
inline constexpr std::uint64_t kExampleSeed = 7301; // the example's seed: levels 1 and 2 pinned

// A control event's answer, kept in the event log (design 6.4); 1..4 is the seat it took.
inline constexpr std::uint8_t kResultNone = 0;    // watch, or an event that seats nobody
inline constexpr std::uint8_t kResultFull = 0xFF; // a join that found no free seat

// ── cells ───────────────────────────────────────────────────────────────────────────────────────
// One nibble a cell (the snapshot's `bricks`, A28). A plain brick keeps its starting hits as well
// as the hits left: breaking scores 10 x the starting hits, and the drawing cracks lost hits.
enum class cell : std::uint8_t {
  empty = 0,
  plain1 = 1,   // started 1, 1 left
  plain2 = 2,   // started 2, 2 left
  plain2_1 = 3, // started 2, 1 left
  plain3 = 4,   // started 3, 3 left
  plain3_2 = 5, // started 3, 2 left
  plain3_1 = 6, // started 3, 1 left
  steel = 7,    // never breaks; not needed to clear a level
  split = 8     // 1 hit; breaking it spawns two balls
};
inline constexpr std::uint8_t kCellCodes = 9; // codes 9..15 are refused

// Needed to clear a level: plain and split (codes 1..6 and 8).
constexpr bool cell_breakable(std::uint8_t code) noexcept {
  return (code >= 1 && code <= 6) || code == 8;
}
// The hits a brick started with: 1..3 for plain, 1 for split, 0 for empty and steel.
constexpr int cell_start_hits(std::uint8_t code) noexcept {
  if (code == 1 || code == 8)
    return 1;
  if (code == 2 || code == 3)
    return 2;
  if (code >= 4 && code <= 6)
    return 3;
  return 0;
}
// The hits left: 0 for empty and steel.
constexpr int cell_hits_left(std::uint8_t code) noexcept {
  if (code == 1 || code == 3 || code == 6 || code == 8)
    return 1;
  if (code == 2 || code == 5)
    return 2;
  if (code == 4)
    return 3;
  return 0;
}
// One hit: 3 -> 2 -> 1 -> empty and 2 -> 1 -> empty, code to code; steel stays steel.
constexpr std::uint8_t cell_after_hit(std::uint8_t code) noexcept {
  if (code == 2)
    return 3;
  if (code == 4)
    return 5;
  if (code == 5)
    return 6;
  if (code == 7)
    return 7;
  return 0;
}
// A level row's character for a code: '.', '1'-'3' by starting hits, '#', '*'; '?' past 8.
constexpr char cell_char(std::uint8_t code) noexcept {
  if (code == 0)
    return '.';
  if (code == 7)
    return '#';
  if (code == 8)
    return '*';
  if (code <= 6)
    return static_cast<char>('0' + cell_start_hits(code));
  return '?';
}
// A level row's character as an unhit cell's code; false for any other byte.
constexpr bool cell_from_char(char ch, std::uint8_t &code) noexcept {
  switch (ch) {
  case '.':
    code = 0;
    return true;
  case '1':
    code = 1;
    return true;
  case '2':
    code = 2;
    return true;
  case '3':
    code = 4;
    return true;
  case '#':
    code = 7;
    return true;
  case '*':
    code = 8;
    return true;
  default:
    return false;
  }
}

// ── participant ids ─────────────────────────────────────────────────────────────────────────────
// A pid as fixed text (A1), so the state holds no pointer: `len` bytes, zero-filled past them.
struct pid_text {
  std::uint8_t len = 0;
  char bytes[kPidBytes] = {};
};
// Fills `out` from a pid: false (out untouched) when it is empty, longer than kPidBytes, or holds
// a control byte (below 0x20, or 0x7F) or '.', which no pid on a relay holds.
bool make_pid(std::string_view text, pid_text &out);
inline std::string_view pid_view(const pid_text &p) noexcept {
  return std::string_view(p.bytes, p.len <= kPidBytes ? p.len : kPidBytes);
}
inline bool pid_equal(const pid_text &a, const pid_text &b) noexcept {
  return pid_view(a) == pid_view(b);
}
// Byte order (roster order, design 6.4): the waiting list is kept sorted by it.
inline bool pid_less(const pid_text &a, const pid_text &b) noexcept {
  return pid_view(a) < pid_view(b);
}

// ── enums ───────────────────────────────────────────────────────────────────────────────────────
enum class seat_mode : std::uint8_t { empty, player, bot, held }; // held: a bot until a tick
enum class phase : std::uint8_t { play, level_clear, game_over }; // rules 5
enum class pause_mode : std::uint8_t { running, paused, countdown };
// The generator's families, by level index: Terraces, Keep, Lattice, again (spec_levels 5.2).
enum class family : std::uint8_t { terraces, keep, lattice, hand_made };
// The collision kinds, in their tie order at equal t (design 7.4): wall < steel < brick < paddle.
enum class hit_kind : std::uint8_t { wall, steel, brick, paddle };

// ── levels ──────────────────────────────────────────────────────────────────────────────────────
// A level: the 12 x 8 grid, row 0 the top, as unhit cell codes, and its identity (design 9.1).
struct level {
  std::uint8_t cells[kCells] = {}; // cell codes, index r * kCols + c; plain bricks unhit
  std::uint8_t tones[kCells] = {}; // 0 or 1: the low bit of each cell's hash; drawing only
  family fam = family::hand_made;
  std::uint32_t draw = 0; // the accepted draw, 0..63; kDraws for the fallback; 0 hand-made
  std::string digest;     // SHA-256 of the rows joined by '\n': 64 lowercase hex digits
};

// ── rules ───────────────────────────────────────────────────────────────────────────────────────
// Every value the step uses, so it hardcodes none (A29). Only appendix A's names are a document's
// to override (marked "doc"); the others are the kernel's. Timings are seconds, turned into whole
// ticks once, by build_rules at `hz` (A30): llround(seconds * hz), at least 1, and 0 only for
// autolaunch_s (off). The fields after `built` are build_rules' output; the step reads only built
// rules.
struct rules {
  int hz = 120; // doc (`hz:`): 60, 120 or 240

  double field_w = 24.0;                        // walls at x = 0 and x = field_w
  double field_h = 32.0;                        // the ceiling
  int cols = kCols;                             // must be kCols
  int rows = kRows;                             // must be kRows
  double brick_w = 2.0;                         // doc
  double brick_h = 0.75;                        // doc
  double grid_top = 28.0;                       // the grid's top edge; centred in x (A28)
  double lane_y[kLanes] = {1.5, 3.5, 5.5, 7.5}; // paddles' top faces, slot 0 (bottom) up
  double lane_band_top = 8.5;                   // the safe point: no ball in flight below it
  double paddle_w = 3.0;                        // doc
  double goalie_scale = 1.25;                   // doc: slot 0 is paddle_w * goalie_scale wide
  double paddle_h = 0.4;
  double ball_r = 0.25;                      // doc
  double ball_speed = 11.0;                  // doc: level 1's serve speed, units/s
  double ball_min = 9.0;                     // doc
  double ball_max = 20.0;                    // doc
  double paddle_speed = 16.0;                // doc: units/s at a full axis
  double angle_k = 1.7320508075688772;       // doc: tan 60 degrees, the steepest bounce
  double min_vy_share = 0.25881904510252074; // doc: sin 15 degrees, the shallowest flight
  double split_cos = 0.93969262078590843;    // doc: 20 degrees, a split's turn
  double split_sin = 0.34202014332566871;    // doc
  double unstick_cos = 0.96592582628906831;  // doc: 15 degrees, the unstick turn
  double unstick_sin = 0.25881904510252074;  // doc
  double english = 0.25;                     // e: the paddle's velocity added to a bounce
  std::uint32_t hits_per_step = 4;           // K: the hits a ball takes in one step at most
  double ball_gain = 1.02;                   // a ball's speed times this ...
  std::uint32_t ball_gain_every = 10;        // ... every this many brick hits since its serve
  double level_gain = 1.05;                  // each level's serve speed over the last ...
  double level_cap_share = 0.8;              // ... up to this share of ball_max (A16)
  std::uint32_t serve_balls = 1;             // doc: 1 or 2 a laid-out seat at each serve
  std::uint32_t max_balls = kMaxBalls;       // at most kMaxBalls
  std::uint32_t lives = 3;                   // doc
  std::uint32_t lives_max = 5;
  std::uint64_t extra_life_every = 1000;       // points
  std::uint32_t points_per_hit = 10;           // a plain brick broken: this x its starting hits
  std::uint32_t points_split = 30;             // a split brick broken
  std::uint32_t points_level_per_player = 100; // a level cleared: this x the player seats
  std::uint32_t points_save = 5;
  std::uint32_t charge_every = 20; // bricks broken for a rescue charge (at most 1 held)
  std::uint32_t seats = 4;         // doc (`seats:`): seats 5 - seats .. 4 are enabled (A25)
  std::uint8_t bots = 0;           // doc (`bots:`): bit (s - 1) set makes seat s a bots: seat
  double bot_gain = 2.0;           // a bot's axis per unit off its aim (A8)
  double bot_aim_min = 0.15;       // a bot's aimed offset |u_aim|, at least this ... (A9)
  double bot_aim_max = 0.75;       // ... and at most this

  double autolaunch_s = 4.0;   // doc: 0 turns automatic launch off
  double hold_s = 20.0;        // doc: a leaver's or a stalled player's seat is held this long
  double stall_s = 2.0;        // doc: server_pump's (BK3a), not the step's
  double unstick_s = 10.0;     // doc: a ball that touches nothing breakable this long turns
  double countdown_s = 1.0;    // the resume countdown
  double level_banner_s = 2.0; // "Level n cleared"
  double game_over_s = 3.0;
  double rescue_s = 2.0;       // the floor bounces this long
  double relayout_max_s = 2.0; // a pending re-layout applies this long after, at the latest

  // The levels (`levels:`): the generator from `seed`, or hand-made levels, which cycle from the
  // first (A35) when there are any. Whoever reads the document's block parses hand-made rows
  // (parse_level_rows) and copies them in here.
  std::uint64_t seed = kExampleSeed;
  std::vector<level> hand_levels;

  // ── build_rules' output ──
  bool built = false;
  double dt = 0.0;          // 1.0 / hz, the same bits as cvc::sim_quantum(hz)
  double grid_x0 = 0.0;     // the grid's left edge: field_w / 2 - cols * brick_w / 2 (A28)
  double grid_bottom = 0.0; // grid_top - rows * brick_h
  std::uint32_t autolaunch_ticks = 0;
  std::uint32_t hold_ticks = 0;
  std::uint32_t stall_ticks = 0;
  std::uint32_t unstick_ticks = 0;
  std::uint32_t countdown_ticks = 0;
  std::uint32_t level_banner_ticks = 0;
  std::uint32_t game_over_ticks = 0;
  std::uint32_t rescue_ticks = 0;
  std::uint32_t relayout_max_ticks = 0;
};

// Validates `r` (rules 2.2) and fills its tick fields and derived geometry at r.hz. On a refusal
// returns false with one reason in `why` (when given), and r.built stays false.
bool build_rules(rules &r, std::string *why);

// Seat s (1..4) is enabled by `seats:`; is a `bots:` seat.
constexpr bool seat_enabled(const rules &r, int s) noexcept {
  return s >= 1 && s <= kSeats && s >= kSeats + 1 - static_cast<int>(r.seats);
}
constexpr bool seat_is_bots(const rules &r, int s) noexcept {
  return s >= 1 && s <= kSeats && ((r.bots >> (s - 1)) & 1) != 0;
}

// The family of level `index` (1-based): (index + 2) % 3, so 1 Terraces, 2 Keep, 3 Lattice.
constexpr family family_of(std::uint32_t index) noexcept {
  return static_cast<family>((static_cast<std::uint64_t>(index) + 2) % 3);
}
// bricks_levels@1: level `index` (1-based, A35) from r.seed alone, never r.hand_levels. Always
// returns: the first of the 64 draws that passes check_level, else the family's fixed fallback.
level generate_level(const rules &r, std::uint32_t index);
// The fixed fallback of family_of(index), finished as generate_level finishes it (draw kDraws,
// tones at draw 64). A test seam: no seed has been seen to need it.
level fallback_level(const rules &r, std::uint32_t index);
// The level the step plays as level `index`: r.hand_levels[(index - 1) % size] when there are
// hand-made levels (tones from r.seed's level master at draw 64), else generate_level.
level level_for(const rules &r, std::uint32_t index);
// The generator's six checks (spec_levels 6) for its families: symmetry, the family's fill, steel
// at most 9 cells, no full row of one kind, two gaps a Terraces row, every breakable cell
// reachable from below. A hand-made level is checked only for holding a breakable brick. False
// names the first failed check in `why`.
bool check_level(const level &l, std::string *why);
// The rows text the digest covers: 8 rows of 12 characters joined by '\n', no trailing newline.
std::string level_rows_text(const level &l);
// Hand-made rows (design 9.5): exactly 8 rows of exactly 12 bytes from ".123#*", with at least
// one breakable brick. Fills `out` (cells, digest, fam hand_made, draw 0, tones 0). On a refusal
// returns false with the count, the length or the byte (its row, column and value) in `why`, and
// leaves `out` untouched.
bool parse_level_rows(const std::vector<std::string_view> &rows, level &out, std::string *why);

// ── inputs ──────────────────────────────────────────────────────────────────────────────────────
// What a seated participant's intent becomes (design 5.3, 5.7).
struct player_input {
  std::uint8_t player = 0; // the seat number 1..4 (A1); the state maps it to the pid
  std::int8_t axis64 = 0;  // -64..64, positive to the right; the step clamps it
  bool launch = false;     // held, not an edge (A6)
  std::uint64_t stamp = 0; // the intent's tick stamp: the seat's last applied stamp (A1)
};

// A roster change, a request or a stall, stamped at a tick by server_pump or the local holon.
struct control_event {
  enum class kind : std::uint8_t { join, watch, leave, stall, pause, resume };
  kind k = kind::join;
  pid_text pid;            // every kind carries the pid (A1)
  std::uint64_t stamp = 0; // the tick it was stamped for; that tick's inputs carry it
};

struct inputs {
  std::uint64_t tick = 0;            // the tick being stepped: the state's tick + 1 (A39)
  std::vector<player_input> players; // in force at this tick; a seat's last entry wins (A44)
  std::vector<control_event> events; // applied before the step, in order
};

// ── state ───────────────────────────────────────────────────────────────────────────────────────
// Plain data (rules 4): fixed arrays, no pointers, trivially copyable, so a rollback copy is a
// copy. Slots past a count (balls, waiting) and log slots never written hold value-initialised
// entries, and the step keeps them so when it removes one. Derived, not stored: the goalie is
// lane_seat[0]; a seat's lane is the slot holding it (lane_of); a paddle's half-width is
// detail::half_width; the level's digest and tones come from level_for(rules, level).
struct ball {
  std::uint32_t id = 0;           // from next_ball_id; never reused (A41)
  std::uint8_t held_by = 0;       // 0: in flight; 1..4: held on that seat's paddle
  std::uint8_t held_index = 0;    // 0 or 1 among its seat's held balls (A19)
  std::uint8_t toucher = 0;       // the last seat whose paddle touched it, 1..4: its colour
  std::uint8_t mask = 0;          // the pass bonus's player seats, bit (s - 1)
  std::uint8_t passed_upper = 0;  // passed an occupied upper lane since a paddle touched it
  std::uint32_t brick_hits = 0;   // bricks hit since its serve, steel included (A11)
  std::uint32_t unstick_left = 0; // ticks; 0: it turns at its next wall or ceiling bounce
  double x = 0.0;                 // the centre
  double y = 0.0;
  double vx = 0.0; // units/s; 0 while held
  double vy = 0.0;
  double speed = 0.0; // the authoritative |v| (A23)
};

struct seat {
  seat_mode mode = seat_mode::empty;
  pid_text pid;                      // player: who; held: whom it is held for
  std::uint64_t hold_until = 0;      // an absolute tick; runs on while paused
  bool fresh = false;                // seated since the last re-layout: goes to the centre (A24)
  double x = 0.0;                    // the paddle's centre, kept across lanes
  std::int8_t axis64 = 0;            // the player's input in force; 0 when zeroed
  bool launch = false;               // ditto
  std::uint64_t stamp = 0;           // the last applied intent stamp
  bool launch_used = false;          // this launch hold already launched or spent (A6)
  std::uint32_t autolaunch_left = 0; // ticks, while the seat holds balls
  std::uint32_t bricks = 0;          // statistics (A13): bricks broken, ...
  std::uint32_t returns = 0;         // ... balls returned, ...
  std::uint32_t saves = 0;           // ... and saves
};

// A control event applied (A34): `result` is its answer (1..4, kResultNone, kResultFull).
struct log_entry {
  std::uint64_t tick = 0;
  control_event::kind k = control_event::kind::join;
  pid_text pid;
  std::uint8_t result = kResultNone;
};

struct state {
  std::uint64_t tick = 0;  // the tick stepped through
  std::uint32_t level = 1; // 1-based (A35)
  phase ph = phase::play;
  bool attract = false;
  pause_mode pause = pause_mode::running;
  std::uint8_t paused_by = 0;       // the seat that paused; 0: the arena itself (A5)
  std::uint32_t phase_left = 0;     // the level_clear or game_over banner, ticks
  std::uint32_t countdown_left = 0; // the resume countdown, ticks
  std::uint32_t rescue_left = 0;    // the floor bounces while > 0
  bool relayout_pending = false;
  std::uint32_t relayout_left = 0;     // a forced re-layout when it reaches 0 (A24)
  std::uint8_t cells[kCells] = {};     // cell codes, row 0 the top
  double level_speed = 0.0;            // this level's serve speed
  std::uint32_t next_ball_id = 1;      // ids start at 1
  std::uint8_t ball_count = 0;         // balls[0, ball_count), sorted by id
  ball balls[kMaxBalls] = {};          // held and in flight
  seat seats[kSeats] = {};             // seat s is seats[s - 1]
  std::uint8_t lane_seat[kLanes] = {}; // the applied layout: slot (0 bottom) -> seat; 0 none
  std::uint64_t score = 0;
  std::uint32_t lives = 0;
  std::uint64_t next_life_at = 0;     // the next extra-life threshold (A14)
  std::uint8_t charge = 0;            // the rescue charge, 0 or 1
  std::uint32_t charge_progress = 0;  // bricks broken toward the next charge (A17)
  std::uint32_t k_limit_count = 0;    // balls stopped by the K limit, ever
  std::uint8_t waiting_count = 0;     // waiting[0, waiting_count)
  pid_text waiting[kMaxWaiting] = {}; // joined while full, sorted by pid_less (A26)
  std::uint32_t log_count = 0;        // control events applied, ever
  log_entry log[kLogSize] = {};       // entry j (from 0) is log[j % kLogSize] (A34)
};

// The lane slot that seat s (1..4) is laid out in, or -1.
constexpr int lane_of(const state &s, int seat_number) noexcept {
  for (int k = 0; k < kLanes; ++k)
    if (seat_number >= 1 && s.lane_seat[k] == seat_number)
      return k;
  return -1;
}
// The host's `arena.status.phase` (rules 5): paused or countdown, else attract, else the phase.
constexpr const char *status_phase(const state &s) noexcept {
  if (s.pause == pause_mode::paused)
    return "paused";
  if (s.pause == pause_mode::countdown)
    return "countdown";
  if (s.attract)
    return "attract";
  if (s.ph == phase::level_clear)
    return "level_clear";
  if (s.ph == phase::game_over)
    return "game_over";
  return "play";
}

// The number of values of each enum the state holds: a decoder refuses a byte at or past it.
constexpr std::uint8_t enum_count(seat_mode) noexcept { return 4; }
constexpr std::uint8_t enum_count(phase) noexcept { return 3; }
constexpr std::uint8_t enum_count(pause_mode) noexcept { return 3; }
constexpr std::uint8_t enum_count(control_event::kind) noexcept { return 6; }

// ── events (output) ─────────────────────────────────────────────────────────────────────────────
// What a step did, for the host's writes (rules 18): appended by step and cleared by the caller,
// so a multi-tick advance accumulates them (A40). Not state, and not hashed.
struct hit_event { // every collision response (design 7.4)
  std::uint64_t tick = 0;
  std::uint32_t ball = 0;
  hit_kind kind = hit_kind::wall;
  std::uint8_t id = 0; // a wall (0 left, 1 right, 2 ceiling, 3 the rescue floor), a cell, a seat
  double x = 0.0;      // the ball's centre at the hit
  double y = 0.0;
};
struct brick_event { // a brick hit; broken when `after` is empty
  std::uint64_t tick = 0;
  std::uint32_t ball = 0;
  std::uint8_t cell = 0;    // r * kCols + c
  std::uint8_t before = 0;  // the cell code before the hit
  std::uint8_t after = 0;   // and after it
  std::uint32_t points = 0; // the break's points, the pass bonus applied; 0 when not broken
};
struct paddle_event { // a return: the hit flash, and a save
  std::uint64_t tick = 0;
  std::uint32_t ball = 0;
  std::uint8_t seat = 0;
  bool save = false;
};
struct lost_event {
  std::uint64_t tick = 0;
  std::uint32_t ball = 0;
  std::uint8_t toucher = 0;
};
struct spawn_event { // a split brick's ball
  std::uint64_t tick = 0;
  std::uint32_t ball = 0;   // the new ball's id
  std::uint32_t parent = 0; // the breaker's id
  std::uint8_t cell = 0;
};
struct launch_event {
  std::uint64_t tick = 0;
  std::uint8_t seat = 0;
  bool automatic = false;
  std::uint8_t balls = 0; // released together: 1 or 2
};
// Phase and seat changes. `value` by kind: served, the balls served; level_cleared, the level;
// next_level, the new level; life_lost and extra_life, the lives after; paused, the seat (0 the
// arena); countdown, the seat that resumed (0 the arena); rescue_spent, the seat; relaid, the
// layout, slot k's seat in bits 4k..4k+3; seats_changed, the seat; k_limit, the ball; others 0.
enum class change : std::uint8_t {
  served,
  level_cleared,
  next_level,
  life_lost,
  extra_life,
  game_over,
  restarted,
  attract_started,
  attract_ended,
  paused,
  countdown,
  resumed,
  rescue_spent,
  rescue_ended,
  relaid,
  seats_changed,
  k_limit
};
struct change_event {
  std::uint64_t tick = 0;
  change kind = change::served;
  std::uint32_t value = 0;
};
struct events {
  std::vector<hit_event> hits;
  std::vector<brick_event> bricks;
  std::vector<paddle_event> paddles;
  std::vector<lost_event> losses;
  std::vector<spawn_event> spawns;
  std::vector<launch_event> launches;
  std::vector<change_event> changes;
  void clear() {
    hits.clear();
    bricks.clear();
    paddles.clear();
    losses.clear();
    spawns.clear();
    launches.clear();
    changes.clear();
  }
};

// ── the kernel ──────────────────────────────────────────────────────────────────────────────────
// The initial state at `tick` (A2, A39): attract at level 1, with its cells, level_speed, lives
// and the first extra-life threshold; every enabled seat driven by a bot (bots: seats and attract
// bots), laid out by rank, and served. `start: play` is the host stamping a join at once.
state initial_state(const rules &r, std::uint64_t tick);
// The same game on another clock (design 6.3, BK3a): `s`, stepped under `from`, goes on under `to`
// from tick `tick`. A holon built again carries on at a later tick, at another rate after
// server.sim-hz, and a clock its host restarts goes back. The two rules differ in hz alone. Every
// tick count left is the same time at the new rate: rounded to a tick, at least one while it runs,
// at most its rule's. A hold keeps the time it has left, and no tick in the state is later than
// `tick`. Positions, speeds (units/s), the score and the cells stay. Integers only. Does nothing
// unless both rules are built.
void retime_state(const rules &from, const rules &to, state &s, std::uint64_t tick);
// Level n's serve speed: ball_speed at 1, then max(prev, min(prev * level_gain,
// level_cap_share * ball_max)), by repeated multiplication (A16).
double level_start_speed(const rules &r, std::uint32_t level_index);
// One tick (rules 6). in.tick must be s.tick + 1 (A39). The events in `in` apply first, in order;
// the bots are computed inside. Appends what happened to `out`. `r` must be built. It never loops
// or crashes on a state that decode and validate_state accept.
void step(const rules &r, state &s, const inputs &in, events &out);
// 64-bit FNV-1a over every field, walked by visit_state: integers little-endian at their width,
// bools and enums one byte, doubles their IEEE bits, a pid its length then its bytes, lists to
// their counts, the log from its oldest entry. Never raw struct memory.
std::uint64_t hash(const state &s);

// ── the snapshot (design 6.6) ───────────────────────────────────────────────────────────────────
// Two leaves, each with the tick: `dyn`, every field but the cells, and `bricks`, 96 nibbles, top
// row first. Canonical text, one encoding a state (doubles as the 16 lowercase hex digits of their
// bits), so encode(decode(x)) == x for every accepted x. A client restores only a pair whose ticks
// agree.
std::string encode_dyn(const state &s);
std::string encode_bricks(const state &s);
// Decodes a pair. A refusal returns false with one short reason naming the field in `why` and
// leaves `out` untouched. Structural checks alone (rules 19); validate_state adds the rules'.
bool decode_leaves(std::string_view dyn, std::string_view bricks, state &out, std::string *why);
// The sketch's one-string form: encode_dyn + '\n' + encode_bricks (neither leaf holds a '\n').
std::string encode(const state &s);
bool decode(std::string_view text, state &out, std::string *why);
// The bounds that need the rules (spec_infra A2): positions inside the field grown by a margin,
// speeds within ball_max, paddles within their lanes, timers no longer than the rules set, seats
// enabled, lives within lives_max. A caller steps a decoded state only once this accepts it.
bool validate_state(const rules &r, const state &s, std::string *why);

// ── the field visitor ───────────────────────────────────────────────────────────────────────────
// Every field of `state`, each exactly once, in declaration order. The codec and the hash walk the
// state through it alone, so a field added later is added here and nowhere else. V provides:
//
//   template <class T> void field(const char *name, T &value);
//       T (const on the const walk): bool, std::int8_t, std::uint8_t, std::uint32_t,
//       std::uint64_t, double, or a one-byte enum (phase, pause_mode, seat_mode,
//       control_event::kind: see enum_count)
//   template <class P> void pid(const char *name, P &value);   // P: pid_text
//   template <class C> void cells(const char *name, C &cells); // C: std::uint8_t[kCells]
//   void enter(const char *name, int index);                   // an element of a list ...
//   void leave();                                              // ... and its end
//
// A list's count is visited before the list, and the list is walked to that count: balls
// [0, ball_count), waiting [0, waiting_count), and the log's min(log_count, kLogSize) newest
// entries from the oldest. A count past its array is walked only to the array's end, so a decoder
// that refuses the count as it reads it never writes out of bounds. Seats and lanes are whole.
namespace detail {
template <class V, class B> void visit_ball(V &v, B &b) {
  v.field("id", b.id);
  v.field("held_by", b.held_by);
  v.field("held_index", b.held_index);
  v.field("toucher", b.toucher);
  v.field("mask", b.mask);
  v.field("passed_upper", b.passed_upper);
  v.field("brick_hits", b.brick_hits);
  v.field("unstick_left", b.unstick_left);
  v.field("x", b.x);
  v.field("y", b.y);
  v.field("vx", b.vx);
  v.field("vy", b.vy);
  v.field("speed", b.speed);
}
template <class V, class T> void visit_seat(V &v, T &t) {
  v.field("mode", t.mode);
  v.pid("pid", t.pid);
  v.field("hold_until", t.hold_until);
  v.field("fresh", t.fresh);
  v.field("x", t.x);
  v.field("axis64", t.axis64);
  v.field("launch", t.launch);
  v.field("stamp", t.stamp);
  v.field("launch_used", t.launch_used);
  v.field("autolaunch_left", t.autolaunch_left);
  v.field("bricks", t.bricks);
  v.field("returns", t.returns);
  v.field("saves", t.saves);
}
template <class V, class E> void visit_log_entry(V &v, E &e) {
  v.field("tick", e.tick);
  v.field("k", e.k);
  v.pid("pid", e.pid);
  v.field("result", e.result);
}
template <class V, class S> void visit_state_fields(V &v, S &s) {
  static_assert(std::is_same_v<std::remove_const_t<S>, state>, "visit_state walks a state");
  v.field("tick", s.tick);
  v.field("level", s.level);
  v.field("ph", s.ph);
  v.field("attract", s.attract);
  v.field("pause", s.pause);
  v.field("paused_by", s.paused_by);
  v.field("phase_left", s.phase_left);
  v.field("countdown_left", s.countdown_left);
  v.field("rescue_left", s.rescue_left);
  v.field("relayout_pending", s.relayout_pending);
  v.field("relayout_left", s.relayout_left);
  v.cells("cells", s.cells);
  v.field("level_speed", s.level_speed);
  v.field("next_ball_id", s.next_ball_id);
  v.field("ball_count", s.ball_count);
  for (int i = 0; i < kMaxBalls && i < static_cast<int>(s.ball_count); ++i) {
    v.enter("ball", i);
    visit_ball(v, s.balls[i]);
    v.leave();
  }
  for (int i = 0; i < kSeats; ++i) {
    v.enter("seat", i + 1);
    visit_seat(v, s.seats[i]);
    v.leave();
  }
  for (int k = 0; k < kLanes; ++k) {
    v.enter("lane", k);
    v.field("seat", s.lane_seat[k]);
    v.leave();
  }
  v.field("score", s.score);
  v.field("lives", s.lives);
  v.field("next_life_at", s.next_life_at);
  v.field("charge", s.charge);
  v.field("charge_progress", s.charge_progress);
  v.field("k_limit_count", s.k_limit_count);
  v.field("waiting_count", s.waiting_count);
  for (int i = 0; i < kMaxWaiting && i < static_cast<int>(s.waiting_count); ++i) {
    v.enter("waiting", i);
    v.pid("pid", s.waiting[i]);
    v.leave();
  }
  v.field("log_count", s.log_count);
  const std::uint32_t size = kLogSize;
  const std::uint32_t n = s.log_count < size ? s.log_count : size;
  const std::uint32_t oldest = s.log_count < size ? 0 : s.log_count % size;
  for (std::uint32_t j = 0; j < n; ++j) {
    v.enter("log", static_cast<int>(j));
    visit_log_entry(v, s.log[(oldest + j) % size]);
    v.leave();
  }
}
} // namespace detail

template <class V> void visit_state(V &v, state &s) { detail::visit_state_fields(v, s); }
template <class V> void visit_state(V &v, const state &s) { detail::visit_state_fields(v, s); }

// ── pieces of the step, exposed for the tests (rules 21) ────────────────────────────────────────
// Pure functions the step is built from, so arena_test can pin them directly.
namespace detail {

// Seconds into ticks at hz (A30): llround(seconds * hz), at least 1; 0 kept only when zero_ok.
// False for a negative or non-finite value, or one past 32 bits.
bool seconds_to_ticks(double seconds, int hz, bool zero_ok, std::uint32_t &ticks);

// An axis-aligned box, x0 <= x1 and y0 <= y1.
struct box {
  double x0 = 0.0;
  double y0 = 0.0;
  double x1 = 0.0;
  double y1 = 0.0;
};
// A box's features in their tie order within one object (A32): the faces -y, +y, -x, +x, then
// the corners (x0, y0), (x1, y0), (x0, y1), (x1, y1).
enum feature : std::uint8_t {
  face_bottom = 0,
  face_top = 1,
  face_left = 2,
  face_right = 3,
  corner_x0y0 = 4,
  corner_x1y0 = 5,
  corner_x0y1 = 6,
  corner_x1y1 = 7
};
// sweep_box's `rounded`: bit i rounds the corner feature 4 + i.
inline constexpr std::uint8_t kAllCorners = 0x0F;
struct contact {
  bool hit = false;
  double t = 0.0;  // the fraction of the sub-step's motion, in [0, 1]
  double nx = 0.0; // the unit normal at the hit, out of the box
  double ny = 0.0;
  std::uint8_t feature = 0;
};
// When a ball of radius r at (px, py), moving by (wx, wy) over the sub-step, first meets box b
// grown by r (rules 11.2): its face slabs, and the corner circles whose bits are set in `rounded`.
// Approach only (w . n < 0); a face counts only from on or outside its plane; ties at equal t by
// feature order. For a moving paddle, w is the motion relative to it.
contact sweep_box(double px, double py, double wx, double wy, const box &b, double r,
                  std::uint8_t rounded);
// Cell i's box (A28), and the paddle's box at centre x in lane slot k (rules 1).
box cell_box(const rules &r, int cell_index);
box paddle_box(const rules &r, int slot, double x);
// A paddle's half-width in slot k: paddle_w / 2, times goalie_scale in slot 0.
double half_width(const rules &r, int slot);
// Which of cell i's corners are rounded (rules 11.3), as sweep_box's bits: a corner is rounded
// only where both edge neighbours sharing it are empty (steel occupied, off the grid empty), read
// from s.cells as they stand.
std::uint8_t rounded_corners(const state &s, int cell_index);

// The speed rules after a bounce, a launch, a spawn or a turn (rules 13): a brick hit first counts
// toward the per-ball gain; then the clamp, (vx, vy) rescaled to b.speed, and the shallow limit
// with sign(0) = +1.
void apply_speed_rules(const rules &r, ball &b, bool brick_hit);
// A paddle bounce or a launch (design 7.5): d = normalize(u * angle_k, 1), then english
// d.x += english * paddle_vx / speed and normalize again; v = speed * d after the shallow limit.
// u is the clamped offset (ball_x - paddle_x) / (hw + r) for a bounce, axis / 2 for a launch.
void bounce_velocity(const rules &r, double u, double paddle_vx, double speed, double &vx,
                     double &vy);

// A bot's drive (rules 16 with A8, and A9 as decided), for the seat laid out in slot k with line
// L = lane_y[k], half-width hw and paddle centre x:
//   1. the soonest ball in flight coming down (vy < 0 and y > L + r), t = (y - (L + r)) / -vy,
//      ties to the lower id; with none, axis64 = 0;
//   2. target: its x at t, the side walls folded in by reflection into [r, field_w - r];
//   3. the aim (A9): the column c in 0..11 with the most breakable cells (ties: the centre
//      nearest target, then the lower c). With none left u_aim = 0; else, with (cx, gy) that
//      column's centre x and the bottom y of its lowest breakable cell, dx = cx - target,
//      dy = gy - (L + r), u_aim = dx / (dy * angle_k), clamped so bot_aim_min (0.15) <= |u_aim|
//      <= bot_aim_max (0.75), its sign the sign of dx (sign(0) = +1);
//   4. px = clamp(target - u_aim * (hw + r), hw, field_w - hw);
//      axis64 = lround(clamp((px - x) * bot_gain, -1, 1) * 64).
// `launch` is the goalie's rescue press: slot 0, the charge held, no rescue running, no ball held
// by the seat, and a ball in flight falling below lane_y[0]. A seat not laid out: {0, false}.
struct bot_input {
  std::int8_t axis64 = 0;
  bool launch = false;
};
bot_input bot_drive(const rules &r, const state &s, int seat_number);
// Steps 1 and 2 alone: false when no ball comes down to slot k's line.
bool bot_intercept(const rules &r, const state &s, int slot, double &target);
// Step 3 alone: u_aim for slot k's line and a target.
double bot_aim(const rules &r, const state &s, int slot, double target);

} // namespace detail

} // namespace cvc::ariadne::arena

#endif // CVC_ARIADNE_ARENA_H

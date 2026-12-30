/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The arena's snapshot codec and hash (docs/roadmap/ARIADNE_CANVAS_CV10.md 6.6, 7.9, BK1): the
// `dyn` and `bricks` leaves as canonical text, doubles as the 16 hex digits of their bits; a
// decoder that refuses hostile bytes with a reason and leaves its target untouched; the rules'
// bounds a decoded state must meet before it is stepped; and the FNV-1a hash. All three walk the
// state through visit_state, so every field is in each, once.
//
// The text. The design fixes the leaves, the tick in each and the doubles' form; the rest is the
// codec's reading (the BK1 infrastructure digest, section 2):
//
//   dyn    = "bricks@1 dyn", then " " and the value of every field visit_state walks but the
//            cells, in its order. An integer is decimal without leading zeros ('-' only before a
//            nonzero int8), a bool or an enum its decimal value, a double the 16 lowercase hex
//            digits of its IEEE bits, a pid the lowercase hex of its bytes ("-" when empty). A
//            list follows its count, so no element needs a name or a length.
//   bricks = "bricks@1 bricks " tick " ", then 96 lowercase hex nibbles, cell 0 (top left) first.
//
// One encoding a state: the decoder refuses any other spelling (a leading zero, uppercase hex, a
// second space, trailing bytes), so encode(decode(x)) == x for every x it accepts, and two
// snapshots compare byte for byte. Neither leaf holds a '\n', which joins them in encode().
//
// Nothing here computes with doubles: they travel and hash as bits, and validate_state only
// compares them.
#include "arena_internal.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cvc/ariadne/arena.h>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace cvc::ariadne::arena {

namespace {

constexpr std::string_view kDynTag = "dyn";
constexpr std::string_view kBricksTag = "bricks";
constexpr char kHexDigits[] = "0123456789abcdef";
// How far outside the field validate_state lets a ball's centre be (spec_infra A2): more than a
// tick's motion at any rules' ball_max, and nothing a later step could grow without bound.
constexpr double kFieldMargin = 4.0;
// The highest next_ball_id validate_state accepts: room for the ids any run of steps from it
// takes, so the counter never wraps to 0.
constexpr std::uint32_t kMaxBallId = 0xFFFF0000u;

bool refuse(std::string *why, std::string reason) {
  if (why)
    *why = std::move(reason);
  return false;
}

std::uint64_t bits_of(double d) {
  std::uint64_t bits = 0;
  std::memcpy(&bits, &d, sizeof bits);
  return bits;
}

// Finite by its bits: an exponent of all ones is an infinity or a NaN.
bool finite(double d) { return ((bits_of(d) >> 52) & 0x7FF) != 0x7FF; }

// ── writing ─────────────────────────────────────────────────────────────────────────────────────
void put_u64(std::string &out, std::uint64_t v) {
  char digits[20];
  int n = 0;
  do {
    digits[n++] = static_cast<char>('0' + v % 10);
    v /= 10;
  } while (v != 0);
  while (n > 0)
    out += digits[--n];
}

void put_hex64(std::string &out, std::uint64_t bits) {
  for (int i = 15; i >= 0; --i)
    out += kHexDigits[(bits >> (4 * i)) & 0xF];
}

std::string header(std::string_view tag) {
  std::string out(kKernelName);
  out += ' ';
  out += tag;
  return out;
}

// ── reading ─────────────────────────────────────────────────────────────────────────────────────
int hex_value(char ch) {
  if (ch >= '0' && ch <= '9')
    return ch - '0';
  if (ch >= 'a' && ch <= 'f')
    return ch - 'a' + 10;
  return -1;
}

// A canonical unsigned decimal at most `max`: "0", or digits with no leading zero.
bool parse_u64(std::string_view t, std::uint64_t max, std::uint64_t &v) {
  if (t.empty() || t.size() > 20 || (t.size() > 1 && t[0] == '0'))
    return false;
  std::uint64_t acc = 0;
  for (const char ch : t) {
    if (ch < '0' || ch > '9')
      return false;
    const auto d = static_cast<std::uint64_t>(ch - '0');
    if (d > max || acc > (max - d) / 10)
      return false;
    acc = acc * 10 + d;
  }
  v = acc;
  return true;
}

// A canonical signed decimal in [lo, hi], lo < 0 <= hi: no "-0", no '+'.
bool parse_i64(std::string_view t, std::int64_t lo, std::int64_t hi, std::int64_t &v) {
  if (!t.empty() && t[0] == '-') {
    const auto magnitude = static_cast<std::uint64_t>(-(lo + 1)) + 1; // |lo|, no overflow
    std::uint64_t m = 0;
    if (!parse_u64(t.substr(1), magnitude, m) || m == 0)
      return false;
    v = m == magnitude ? lo : -static_cast<std::int64_t>(m);
    return true;
  }
  std::uint64_t p = 0;
  if (!parse_u64(t, static_cast<std::uint64_t>(hi), p))
    return false;
  v = static_cast<std::int64_t>(p);
  return true;
}

bool parse_hex64(std::string_view t, std::uint64_t &bits) {
  if (t.size() != 16)
    return false;
  std::uint64_t acc = 0;
  for (const char ch : t) {
    const int h = hex_value(ch);
    if (h < 0)
      return false;
    acc = (acc << 4) | static_cast<std::uint64_t>(h);
  }
  bits = acc;
  return true;
}

// A pid the state may hold: empty, or what make_pid accepts.
bool pid_ok(const pid_text &p) {
  if (p.len > kPidBytes)
    return false;
  pid_text scratch;
  return p.len == 0 || make_pid(pid_view(p), scratch);
}

// "bricks@1 <tag>" off the front of a leaf, followed by a space or the end.
bool strip_header(std::string_view &leaf, std::string_view tag) {
  const std::size_t n = kKernelName.size() + 1 + tag.size();
  if (leaf.size() < n || leaf.substr(0, kKernelName.size()) != kKernelName ||
      leaf[kKernelName.size()] != ' ' || leaf.substr(kKernelName.size() + 1, tag.size()) != tag)
    return false;
  if (leaf.size() > n && leaf[n] != ' ')
    return false;
  leaf.remove_prefix(n);
  return true;
}

// ── the visitors ────────────────────────────────────────────────────────────────────────────────
// The hash's fold of each field (arena.h, hash).
struct hash_visitor {
  internal::fnv1a f;
  template <class T> void field(const char * /*name*/, T &value) {
    using U = std::remove_const_t<T>;
    if constexpr (std::is_same_v<U, double>)
      f.f64(value);
    else if constexpr (std::is_same_v<U, bool>)
      f.byte(value ? 1 : 0);
    else if constexpr (std::is_enum_v<U>)
      f.le(static_cast<std::uint64_t>(value), sizeof(U));
    else if constexpr (std::is_signed_v<U>)
      f.le(static_cast<std::uint64_t>(static_cast<std::make_unsigned_t<U>>(value)), sizeof(U));
    else
      f.le(static_cast<std::uint64_t>(value), sizeof(U));
  }
  template <class P> void pid(const char * /*name*/, P &value) {
    const std::string_view v = pid_view(value);
    f.byte(static_cast<std::uint8_t>(v.size()));
    f.bytes(v.data(), v.size());
  }
  template <class C> void cells(const char * /*name*/, C &grid) { f.bytes(grid, sizeof(grid)); }
  void enter(const char * /*name*/, int /*index*/) {}
  void leave() {}
};

// The `dyn` leaf's writer: every field but the cells, each after one space.
struct encode_visitor {
  std::string out;
  template <class T> void field(const char * /*name*/, T &value) {
    using U = std::remove_const_t<T>;
    out += ' ';
    if constexpr (std::is_same_v<U, double>) {
      put_hex64(out, bits_of(value));
    } else if constexpr (std::is_same_v<U, bool>) {
      out += value ? '1' : '0';
    } else if constexpr (std::is_enum_v<U>) {
      put_u64(out, static_cast<std::uint64_t>(value));
    } else if constexpr (std::is_signed_v<U>) {
      const auto w = static_cast<std::int64_t>(value);
      if (w < 0) {
        out += '-';
        put_u64(out, static_cast<std::uint64_t>(-w));
      } else {
        put_u64(out, static_cast<std::uint64_t>(w));
      }
    } else {
      put_u64(out, static_cast<std::uint64_t>(value));
    }
  }
  template <class P> void pid(const char * /*name*/, P &value) {
    out += ' ';
    const std::string_view v = pid_view(value);
    if (v.empty()) {
      out += '-';
      return;
    }
    for (const char ch : v) {
      const auto b = static_cast<unsigned char>(ch);
      out += kHexDigits[b >> 4];
      out += kHexDigits[b & 0xF];
    }
  }
  template <class C> void cells(const char * /*name*/, C & /*grid*/) {} // the bricks leaf's
  void enter(const char * /*name*/, int /*index*/) {}
  void leave() {}
};

// The `dyn` leaf's reader, into a value-initialised state. The first refusal names the field
// (and its list element) and turns every later call into a no-op, so a count refused as it is
// read is never walked.
struct decode_visitor {
  std::string_view text;
  std::size_t pos = 0;
  bool ok = true;
  std::string why;
  std::string where; // the list element being read: "ball 3", "seat 2", ...

  void fail(const char *name, std::string_view problem) {
    if (!ok)
      return;
    ok = false;
    why = where.empty() ? std::string(name) : where + ": " + name;
    why += ": ";
    why += problem;
  }

  // The next value: one space, then the bytes up to the next space or the end.
  bool next(const char *name, std::string_view &token) {
    if (!ok)
      return false;
    if (pos >= text.size()) {
      fail(name, "missing (truncated)");
      return false;
    }
    if (text[pos] != ' ') {
      fail(name, "not one space before it");
      return false;
    }
    ++pos;
    const std::size_t space = text.find(' ', pos);
    const std::size_t end = space == std::string_view::npos ? text.size() : space;
    token = text.substr(pos, end - pos);
    pos = end;
    if (token.empty()) {
      fail(name, "empty");
      return false;
    }
    return true;
  }

  template <class T> void field(const char *name, T &value) {
    static_assert(!std::is_const_v<T>, "the decoder walks a mutable state");
    std::string_view t;
    if (!next(name, t))
      return;
    if constexpr (std::is_same_v<T, double>) {
      std::uint64_t bits = 0;
      if (!parse_hex64(t, bits)) {
        fail(name, "not 16 lowercase hex digits");
        return;
      }
      std::memcpy(&value, &bits, sizeof value);
      if (!finite(value))
        fail(name, "not finite");
    } else if constexpr (std::is_same_v<T, bool>) {
      std::uint64_t v = 0;
      if (!parse_u64(t, 1, v)) {
        fail(name, "not 0 or 1");
        return;
      }
      value = v != 0;
    } else if constexpr (std::is_enum_v<T>) {
      std::uint64_t v = 0;
      if (!parse_u64(t, 255, v) || v >= enum_count(T{})) {
        fail(name, "not one of its values");
        return;
      }
      value = static_cast<T>(v);
    } else if constexpr (std::is_signed_v<T>) {
      std::int64_t v = 0;
      if (!parse_i64(t, std::numeric_limits<T>::min(), std::numeric_limits<T>::max(), v)) {
        fail(name, "not a canonical decimal in range");
        return;
      }
      value = static_cast<T>(v);
    } else {
      std::uint64_t v = 0;
      if (!parse_u64(t, std::numeric_limits<T>::max(), v)) {
        fail(name, "not a canonical decimal in range");
        return;
      }
      value = static_cast<T>(v);
      // The counts, refused as they are read (arena.h, the field visitor).
      if (where.empty()) {
        const std::string_view n(name);
        if (n == "ball_count" && v > static_cast<std::uint64_t>(kMaxBalls))
          fail(name, "more than 8 balls");
        else if (n == "waiting_count" && v > static_cast<std::uint64_t>(kMaxWaiting))
          fail(name, "more than 12 waiting");
      }
    }
  }

  template <class P> void pid(const char *name, P &value) {
    std::string_view t;
    if (!next(name, t))
      return;
    if (t == "-") {
      value = pid_text{};
      return;
    }
    if (t.size() % 2 != 0 || t.size() > static_cast<std::size_t>(2 * kPidBytes)) {
      fail(name, "not the hex of 1 to 63 bytes");
      return;
    }
    char bytes[kPidBytes] = {};
    const std::size_t n = t.size() / 2;
    for (std::size_t i = 0; i < n; ++i) {
      const int hi = hex_value(t[2 * i]);
      const int lo = hex_value(t[2 * i + 1]);
      if (hi < 0 || lo < 0) {
        fail(name, "not lowercase hex");
        return;
      }
      bytes[i] = static_cast<char>((hi << 4) | lo);
    }
    pid_text p;
    if (!make_pid(std::string_view(bytes, n), p)) {
      fail(name, "a byte no participant id holds");
      return;
    }
    value = p;
  }

  template <class C> void cells(const char * /*name*/, C & /*grid*/) {} // the bricks leaf's

  void enter(const char *name, int index) {
    where = name;
    where += ' ';
    where += std::to_string(index);
  }
  void leave() { where.clear(); }
};

// ── the structural invariants (rules 19), which need no rules ───────────────────────────────────
// What decode_leaves checks after the walk and validate_state checks first, so a state built in
// memory meets the same bar as a decoded one.
bool check_structure(const state &s, std::string *why) {
  if (s.level < 1)
    return refuse(why, "level: 0 (levels count from 1)");
  if (static_cast<std::uint8_t>(s.ph) >= enum_count(phase{}))
    return refuse(why, "ph: not one of its values");
  if (static_cast<std::uint8_t>(s.pause) >= enum_count(pause_mode{}))
    return refuse(why, "pause: not one of its values");
  if (s.paused_by > kSeats)
    return refuse(why, "paused_by: not a seat");
  if (!finite(s.level_speed))
    return refuse(why, "level_speed: not finite");
  if (s.next_ball_id < 1)
    return refuse(why, "next_ball_id: 0 (ids start at 1)");
  if (s.charge > 1)
    return refuse(why, "charge: more than 1");
  for (int i = 0; i < kCells; ++i)
    if (s.cells[i] >= kCellCodes)
      return refuse(why, "bricks: cell " + std::to_string(i) + ": code " +
                             std::to_string(s.cells[i]) + " is no cell");

  // Lanes: distinct seats from slot 0 up, then empty slots.
  std::uint8_t laid = 0;
  bool gap = false;
  for (int k = 0; k < kLanes; ++k) {
    const int v = s.lane_seat[k];
    const std::string at = "lane " + std::to_string(k) + ": ";
    if (v == 0) {
      gap = true;
      continue;
    }
    if (v > kSeats)
      return refuse(why, at + "not a seat");
    if (gap)
      return refuse(why, at + "a seat above an empty slot");
    if (laid & internal::seat_bit(v))
      return refuse(why, at + "seat " + std::to_string(v) + " laid out twice");
    laid = static_cast<std::uint8_t>(laid | internal::seat_bit(v));
  }

  for (int n = 1; n <= kSeats; ++n) {
    const seat &t = s.seats[n - 1];
    const std::string at = "seat " + std::to_string(n) + ": ";
    if (static_cast<std::uint8_t>(t.mode) >= enum_count(seat_mode{}))
      return refuse(why, at + "mode: not one of its values");
    if (!pid_ok(t.pid))
      return refuse(why, at + "pid: not a participant id");
    if (t.axis64 < -64 || t.axis64 > 64)
      return refuse(why, at + "axis64: outside -64..64");
    if (!finite(t.x))
      return refuse(why, at + "x: not finite");
  }

  if (s.ball_count > kMaxBalls)
    return refuse(why, "ball_count: more than 8 balls");
  std::uint8_t held[kSeats] = {}; // each seat's held indices taken, a bit each
  for (int i = 0; i < s.ball_count; ++i) {
    const ball &b = s.balls[i];
    const std::string at = "ball " + std::to_string(i) + ": ";
    if (b.id == 0)
      return refuse(why, at + "id: 0");
    if (i > 0 && b.id <= s.balls[i - 1].id)
      return refuse(why, at + "id: not above the ball before it");
    if (b.id >= s.next_ball_id)
      return refuse(why, at + "id: not below next_ball_id");
    if (b.toucher < 1 || b.toucher > kSeats)
      return refuse(why, at + "toucher: not a seat");
    if (b.mask > 15)
      return refuse(why, at + "mask: more than 4 seats");
    if (!finite(b.x) || !finite(b.y) || !finite(b.vx) || !finite(b.vy) || !finite(b.speed))
      return refuse(why, at + "a double not finite");
    if (b.held_by > kSeats)
      return refuse(why, at + "held_by: not a seat");
    if (b.held_by != 0) {
      if (b.held_index > 1)
        return refuse(why, at + "held_index: more than 1");
      if (lane_of(s, b.held_by) < 0)
        return refuse(why, at + "held by seat " + std::to_string(b.held_by) + ", not laid out");
      const auto bit = static_cast<std::uint8_t>(1u << b.held_index);
      if (held[b.held_by - 1] & bit)
        return refuse(why, at + "held_index: taken by another ball of its seat");
      held[b.held_by - 1] = static_cast<std::uint8_t>(held[b.held_by - 1] | bit);
    } else {
      if (!(b.speed > 0.0))
        return refuse(why, at + "speed: not above 0 in flight");
      if (b.vx == 0.0 && b.vy == 0.0)
        return refuse(why, at + "no velocity in flight");
    }
  }

  if (s.waiting_count > kMaxWaiting)
    return refuse(why, "waiting_count: more than 12 waiting");
  for (int i = 0; i < s.waiting_count; ++i) {
    const std::string at = "waiting " + std::to_string(i) + ": ";
    if (s.waiting[i].len == 0 || !pid_ok(s.waiting[i]))
      return refuse(why, at + "pid: not a participant id");
    if (i > 0 && !pid_less(s.waiting[i - 1], s.waiting[i]))
      return refuse(why, at + "pid: not after the one before it (sorted, unique)");
  }

  // The log slots written so far: [0, log_count) until the ring is full, then all of them.
  const std::uint32_t logged = s.log_count < kLogSize ? s.log_count : kLogSize;
  for (std::uint32_t j = 0; j < logged; ++j) {
    const log_entry &e = s.log[j];
    const std::string at = "log slot " + std::to_string(j) + ": ";
    if (static_cast<std::uint8_t>(e.k) >= enum_count(control_event::kind{}))
      return refuse(why, at + "k: not one of its values");
    if (!pid_ok(e.pid))
      return refuse(why, at + "pid: not a participant id");
    if (e.result > kSeats && e.result != kResultFull)
      return refuse(why, at + "result: not a seat, none or full");
  }
  return true;
}

} // namespace

bool make_pid(std::string_view text, pid_text &out) {
  if (text.empty() || text.size() > static_cast<std::size_t>(kPidBytes))
    return false;
  for (const char ch : text) {
    const auto b = static_cast<unsigned char>(ch);
    if (b < 0x20 || b == 0x7F || ch == '.')
      return false;
  }
  pid_text p;
  p.len = static_cast<std::uint8_t>(text.size());
  for (std::size_t i = 0; i < text.size(); ++i)
    p.bytes[i] = text[i];
  out = p;
  return true;
}

std::uint64_t hash(const state &s) {
  hash_visitor v;
  visit_state(v, s);
  return v.f.h;
}

std::string encode_dyn(const state &s) {
  encode_visitor v;
  v.out = header(kDynTag);
  v.out.reserve(2048);
  visit_state(v, s);
  return std::move(v.out);
}

std::string encode_bricks(const state &s) {
  std::string out = header(kBricksTag);
  out.reserve(out.size() + 24 + kCells);
  out += ' ';
  put_u64(out, s.tick);
  out += ' ';
  for (int i = 0; i < kCells; ++i)
    out += kHexDigits[s.cells[i] & 0xF];
  return out;
}

bool decode_leaves(std::string_view dyn, std::string_view bricks, state &out, std::string *why) {
  if (dyn.size() > kMaxSnapshotBytes || bricks.size() > kMaxSnapshotBytes)
    return refuse(why, "leaf longer than " + std::to_string(kMaxSnapshotBytes) + " bytes");
  if (!strip_header(dyn, kDynTag))
    return refuse(why, "dyn: unknown snapshot format");
  if (!strip_header(bricks, kBricksTag))
    return refuse(why, "bricks: unknown snapshot format");

  state tmp; // value-initialised: every slot past a count stays so
  decode_visitor v;
  v.text = dyn;
  visit_state(v, tmp);
  if (!v.ok)
    return refuse(why, std::move(v.why));
  if (v.pos != dyn.size())
    return refuse(why, "dyn: trailing bytes");

  // bricks: " " tick " " and 96 nibbles.
  if (bricks.empty() || bricks[0] != ' ')
    return refuse(why, "bricks: no tick");
  bricks.remove_prefix(1);
  const std::size_t space = bricks.find(' ');
  if (space == std::string_view::npos)
    return refuse(why, "bricks: no cells");
  std::uint64_t tick = 0;
  if (!parse_u64(bricks.substr(0, space), std::numeric_limits<std::uint64_t>::max(), tick))
    return refuse(why, "bricks: tick: not a canonical decimal");
  const std::string_view nibbles = bricks.substr(space + 1);
  if (nibbles.size() != static_cast<std::size_t>(kCells))
    return refuse(why, "bricks: " + std::to_string(nibbles.size()) + " cells, want 96");
  for (int i = 0; i < kCells; ++i) {
    const int code = hex_value(nibbles[static_cast<std::size_t>(i)]);
    if (code < 0)
      return refuse(why, "bricks: cell " + std::to_string(i) + ": not a lowercase hex digit");
    if (code >= kCellCodes)
      return refuse(why, "bricks: cell " + std::to_string(i) + ": code " + std::to_string(code) +
                             " is no cell");
    tmp.cells[i] = static_cast<std::uint8_t>(code);
  }
  if (tick != tmp.tick)
    return refuse(why, "tick " + std::to_string(tmp.tick) + " in dyn, " + std::to_string(tick) +
                           " in bricks");

  if (!check_structure(tmp, why))
    return false;
  out = tmp;
  return true;
}

std::string encode(const state &s) { return encode_dyn(s) + '\n' + encode_bricks(s); }

bool decode(std::string_view text, state &out, std::string *why) {
  if (text.size() > kMaxSnapshotBytes)
    return refuse(why, "snapshot longer than " + std::to_string(kMaxSnapshotBytes) + " bytes");
  const std::size_t nl = text.find('\n');
  if (nl == std::string_view::npos)
    return refuse(why, "no bricks leaf");
  return decode_leaves(text.substr(0, nl), text.substr(nl + 1), out, why);
}

bool validate_state(const rules &r, const state &s, std::string *why) {
  if (!r.built)
    return refuse(why, "rules not built");
  if (!check_structure(s, why))
    return false;

  if (!(s.level_speed > 0.0 && s.level_speed <= r.ball_max))
    return refuse(why, "level_speed: outside (0, ball_max]");
  if (s.ball_count > r.max_balls)
    return refuse(why, "ball_count: more than the rules' max_balls");
  if (s.next_ball_id > kMaxBallId)
    return refuse(why, "next_ball_id: no ids left");
  const double m = kFieldMargin;
  const double vmax = 2.0 * r.ball_max; // |v| is speed up to rounding: a component no more
  for (int i = 0; i < s.ball_count; ++i) {
    const ball &b = s.balls[i];
    const std::string at = "ball " + std::to_string(i) + ": ";
    if (b.x < -m || b.x > r.field_w + m || b.y < -m || b.y > r.field_h + m)
      return refuse(why, at + "outside the field");
    if (b.speed < 0.0 || b.speed > r.ball_max)
      return refuse(why, at + "speed: outside [0, ball_max]");
    if (b.vx < -vmax || b.vx > vmax || b.vy < -vmax || b.vy > vmax)
      return refuse(why, at + "velocity: past ball_max");
    if (b.unstick_left > r.unstick_ticks)
      return refuse(why, at + "unstick_left: longer than unstick_s");
  }

  for (int n = 1; n <= kSeats; ++n) {
    const seat &t = s.seats[n - 1];
    const std::string at = "seat " + std::to_string(n) + ": ";
    const bool enabled = seat_enabled(r, n);
    if (t.mode != seat_mode::empty && !enabled)
      return refuse(why, at + "taken, but not enabled by seats:");
    if (enabled && seat_is_bots(r, n) && t.mode != seat_mode::bot)
      return refuse(why, at + "a bots: seat that is not a bot");
    if (t.x < 0.0 || t.x > r.field_w)
      return refuse(why, at + "x: outside the field");
    const int slot = lane_of(s, n);
    if (slot >= 0) {
      if (!enabled)
        return refuse(why, at + "laid out, but not enabled by seats:");
      const double hw = detail::half_width(r, slot);
      if (t.x < hw || t.x > r.field_w - hw)
        return refuse(why, at + "x: the paddle outside the field");
    }
    const bool held = t.mode == seat_mode::held && t.hold_until > s.tick;
    if (held && t.hold_until - s.tick > r.hold_ticks)
      return refuse(why, at + "hold_until: further off than hold_s");
    if (t.autolaunch_left > r.autolaunch_ticks)
      return refuse(why, at + "autolaunch_left: longer than autolaunch_s");
  }
  if (s.paused_by != 0 && !seat_enabled(r, s.paused_by))
    return refuse(why, "paused_by: a seat not enabled");

  const std::uint32_t banner =
      r.level_banner_ticks > r.game_over_ticks ? r.level_banner_ticks : r.game_over_ticks;
  if (s.phase_left > banner)
    return refuse(why, "phase_left: longer than its banner");
  if (s.countdown_left > r.countdown_ticks)
    return refuse(why, "countdown_left: longer than countdown_s");
  if (s.rescue_left > r.rescue_ticks)
    return refuse(why, "rescue_left: longer than rescue_s");
  if (s.relayout_left > r.relayout_max_ticks)
    return refuse(why, "relayout_left: longer than relayout_max_s");
  if (s.lives > r.lives_max)
    return refuse(why, "lives: more than lives_max");
  if (r.charge_every > 0 && s.charge_progress >= r.charge_every)
    return refuse(why, "charge_progress: not below charge_every");
  return true;
}

} // namespace cvc::ariadne::arena

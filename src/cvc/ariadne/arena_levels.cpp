/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The arena's levels (docs/roadmap/ARIADNE_CANVAS_CV10.md 9, BK1): the generator bricks_levels@1,
// integer-only and a pure function of (rules, level index) through lsys::hash4 on
// stream::bricks; its six checks; its fixed fallbacks; the rows' digest; hand-made rows. The
// fallbacks are constexpr tables (read-only data, no statics). On the exact-math list with the
// kernel's other sources, though it computes no doubles.
//
// Every draw, constant and check below is part of bricks_levels@1: the digests of levels 1 and 2
// at the example's seed are pinned, so a change to any of them ships as bricks_levels@2.
#include "arena_internal.h"

#include <cstddef>
#include <cstdint>
#include <cvc/ariadne/arena.h>
#include <cvc/lsys/rng.h>
#include <cvc/state/state_blob_store.h> // sha256_hex
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cvc::ariadne::arena {

namespace {

constexpr std::uint32_t kStream = static_cast<std::uint32_t>(lsys::stream::bricks);
constexpr int kHalf = kCols / 2;                // the drawn left half: columns 0..5
constexpr std::uint32_t kFallbackDraw = kDraws; // the tones' draw for a fallback and hand-made

// A level under construction, as rows of characters from ".123#*" (row 0 the top).
struct char_grid {
  char cell[kRows][kCols] = {};
};
// The left half the families draw, and which of its cells are tough.
struct half_grid {
  char cell[kRows][kHalf] = {};
  bool tough[kRows][kHalf] = {};
  half_grid() {
    for (int r = 0; r < kRows; ++r)
      for (int c = 0; c < kHalf; ++c)
        cell[r][c] = '.';
  }
};

// The level master M(n) = hash4(seed, bricks, n, 0) (spec_levels 5.1).
std::uint64_t level_master(std::uint64_t seed, std::uint32_t index) {
  return lsys::hash4(seed, kStream, static_cast<std::uint64_t>(index), 0u);
}
// Bits 16 i .. 16 i + 15 of a hash; bit 0 is the tone's (spec_levels 5.3).
std::uint32_t hash_field(std::uint64_t h, int i) {
  return static_cast<std::uint32_t>((h >> (16 * i)) & 0xFFFFu);
}
std::uint64_t cell_hash(std::uint64_t m, int c, int r, std::uint32_t d) {
  return lsys::hash4(m, kStream, lsys::cell_id(c, r), d);
}
// Level-wide parameter k, in 0 .. n - 1: field 1 of the element cell_id(-1, k), off the grid.
std::uint32_t param(std::uint64_t m, std::uint32_t d, int k, std::uint32_t n) {
  return hash_field(lsys::hash4(m, kStream, lsys::cell_id(-1, k), d), 1) % n;
}
// A plain brick's starting hits, 1 or 2, by field 1 of the cell's hash.
char plain_char(std::uint64_t m, int c, int r, std::uint32_t d) {
  return hash_field(cell_hash(m, c, r, d), 1) % 2u == 0u ? '1' : '2';
}
// The percent of non-tough 2-hit cells promoted to 3 hits: 0 to level 2, then 5 a level to 50.
std::uint64_t three_hit_share(std::uint32_t n) {
  if (n <= 2)
    return 0;
  const std::uint64_t share = 5u * (static_cast<std::uint64_t>(n) - 2u);
  return share < 50u ? share : 50u;
}

// Difficulty (spec_levels 5.4, apply_strengths): tough cells take 2 hits at level 1 and 3 after;
// from level 3 a rising share of the other 2-hit cells takes 3, by field 2 of each cell's hash.
void apply_strengths(half_grid &g, std::uint64_t m, std::uint32_t d, std::uint32_t n) {
  const std::uint64_t q = three_hit_share(n);
  for (int r = 0; r < kRows; ++r)
    for (int c = 0; c < kHalf; ++c) {
      if (g.tough[r][c])
        g.cell[r][c] = n == 1 ? '2' : '3';
      else if (g.cell[r][c] == '2' && q > 0 && hash_field(cell_hash(m, c, r, d), 2) % 100u < q)
        g.cell[r][c] = '3';
    }
}

// The right half mirrors the left: column 11 - c copies column c.
char_grid mirror(const half_grid &g) {
  char_grid out;
  for (int r = 0; r < kRows; ++r)
    for (int c = 0; c < kHalf; ++c) {
      out.cell[r][c] = g.cell[r][c];
      out.cell[r][kCols - 1 - c] = g.cell[r][c];
    }
  return out;
}

// Terraces: 3 or 4 tiers from the bottom up, each narrower than the one below, strength rising
// to a tough top tier, and one mirrored pair of split bricks.
char_grid build_terraces(std::uint64_t m, std::uint32_t d, std::uint32_t n) {
  const int tiers = 3 + static_cast<int>(param(m, d, 0, 2));
  const int skip = static_cast<int>(param(m, d, 1, 3)); // 3 tiers: the one with 2 rows, not 3
  int rows_of[4] = {};
  int width[4] = {};
  for (int i = 0; i < tiers; ++i)
    rows_of[i] = tiers == 4 ? 2 : (i == skip ? 2 : 3);
  width[0] = 5 - static_cast<int>(param(m, d, 2, 2));
  for (int i = 1; i < tiers; ++i) {
    const int extra = width[i - 1] - 2 >= tiers - i ? static_cast<int>(param(m, d, 2 + i, 2)) : 0;
    width[i] = width[i - 1] - 1 - extra;
  }
  half_grid g;
  int r = kRows - 1;
  for (int i = 0; i < tiers; ++i) {
    const char s = i < tiers / 2 ? '1' : '2';
    for (int j = 0; j < rows_of[i]; ++j) {
      for (int k = 0; k < width[i]; ++k) {
        g.cell[r][kHalf - 1 - k] = s;
        g.tough[r][kHalf - 1 - k] = i == tiers - 1;
      }
      r -= 1;
    }
  }
  // The split pair: the filled left-half cell with the smallest field 3, ties to the first in row
  // order (the walk is in row order, so only a strictly smaller field replaces the best).
  int best_r = -1;
  int best_c = -1;
  std::uint32_t best_key = 0;
  for (int rr = 0; rr < kRows; ++rr)
    for (int c = 0; c < kHalf; ++c) {
      if (g.cell[rr][c] == '.')
        continue;
      const std::uint32_t key = hash_field(cell_hash(m, c, rr, d), 3);
      if (best_r < 0 || key < best_key) {
        best_r = rr;
        best_c = c;
        best_key = key;
      }
    }
  if (best_r >= 0) {
    g.cell[best_r][best_c] = '*';
    g.tough[best_r][best_c] = false;
  }
  apply_strengths(g, m, d, n);
  return mirror(g);
}

// Keep: steel merlons along the top row, a wall body under them, a tough central keep with the
// split gate at its foot, a curtain wall at column 1 and open courts between.
char_grid build_keep(std::uint64_t m, std::uint32_t d, std::uint32_t n) {
  const int ww = 5; // the wall's half-width: columns 0 and 11 stay empty
  const int p = static_cast<int>(param(m, d, 0, 2));      // the merlons' phase
  const int wb = 1 + static_cast<int>(param(m, d, 1, 3)); // the wall body: rows 1 .. wb
  const int kw = 2 + static_cast<int>(param(m, d, 2, 2)); // the keep's half-width
  half_grid g;
  g.cell[0][kHalf - 1 - (ww - 1 - p)] = '#';
  g.cell[0][kHalf - 1 - (ww - 3 - p)] = '#';
  for (int r = 1; r <= wb; ++r)
    for (int k = 0; k < ww; ++k) {
      const int c = kHalf - 1 - k;
      g.cell[r][c] = plain_char(m, c, r, d);
    }
  for (int r = wb + 1; r < kRows; ++r) {
    for (int k = 0; k < kw; ++k) {
      const int c = kHalf - 1 - k;
      g.cell[r][c] = plain_char(m, c, r, d);
      if (r < kRows - 1 && k < kw - 1)
        g.tough[r][c] = true;
    }
    const int c = kHalf - 1 - (ww - 1);
    g.cell[r][c] = plain_char(m, c, r, d);
  }
  g.cell[kRows - 1][kHalf - 1] = '*'; // the gate: the bottom row's centre pair
  apply_strengths(g, m, d, n);
  return mirror(g);
}

// Lattice: two mirrored diagonal families of period 3 or 5, tough where they cross.
char_grid build_lattice(std::uint64_t m, std::uint32_t d, std::uint32_t n) {
  const int period = 3 + 2 * static_cast<int>(param(m, d, 0, 2));
  const int o = static_cast<int>(param(m, d, 1, static_cast<std::uint32_t>(period)));
  half_grid g;
  for (int r = 0; r < kRows; ++r)
    for (int c = 0; c < kHalf; ++c) {
      const bool a = (c + r + o) % period == 0;
      const bool b = (kCols - 1 - c + r + o) % period == 0;
      if (a || b) {
        g.cell[r][c] = plain_char(m, c, r, d);
        g.tough[r][c] = a && b;
      }
    }
  apply_strengths(g, m, d, n);
  return mirror(g);
}

char_grid build_family(family f, std::uint64_t m, std::uint32_t d, std::uint32_t n) {
  if (f == family::terraces)
    return build_terraces(m, d, n);
  if (f == family::keep)
    return build_keep(m, d, n);
  return build_lattice(m, d, n);
}

// The fixed fallbacks (spec_levels 5.5): each family's construction at fixed parameters, which
// passes every check by construction. Plain characters, so read-only data with no relocations.
constexpr char kFallbackRows[3][kRows][kCols + 1] = {
    {
        // Terraces: 4 tiers of half-widths 5, 4, 3, 2
        "....2222....",
        "....2222....",
        "...222222...",
        "...222222...",
        "..11111111..",
        "..1*1111*1..",
        ".1111111111.",
        ".1111111111.",
    },
    {
        // Keep: merlon phase 0, a 2-row wall body, a keep 3 wide a half
        ".#.#....#.#.",
        ".2222222222.",
        ".1111111111.",
        ".1.133331.1.",
        ".1.133331.1.",
        ".1.133331.1.",
        ".1.133331.1.",
        ".1.11**11.1.",
    },
    {
        // Lattice: period 5, phase 3
        "..2.2..2.2..",
        "22...22...22",
        "22...22...22",
        "..2.2..2.2..",
        "...3....3...",
        "..1.1..1.1..",
        "11...11...11",
        "11...11...11",
    },
};

// A grid's cells as unhit codes. Every character the families and fallbacks write is one of
// ".123#*", so cell_from_char accepts each.
void grid_to_cells(const char_grid &g, std::uint8_t (&cells)[kCells]) {
  for (int r = 0; r < kRows; ++r)
    for (int c = 0; c < kCols; ++c) {
      std::uint8_t code = 0;
      cell_from_char(g.cell[r][c], code);
      cells[r * kCols + c] = code;
    }
}

// The kinds the full-row check compares (spec_levels 6.4): plain, steel or split.
int cell_kind(std::uint8_t code) {
  if (code >= 1 && code <= 6)
    return 1;
  if (code == 7)
    return 2;
  return 3; // split; empty never reaches the comparison
}

// The first failed check's name, or nullptr when every check passes (spec_levels 6). The order:
// cells, family, then the generator's six in order (symmetry, fill, steel, full_row, gaps,
// reach); a hand-made level only needs a breakable brick.
const char *first_failed_check(const std::uint8_t (&cells)[kCells], family f) {
  for (int i = 0; i < kCells; ++i)
    if (cells[i] >= kCellCodes)
      return "cells";
  if (f == family::hand_made) {
    for (int i = 0; i < kCells; ++i)
      if (cell_breakable(cells[i]))
        return nullptr;
    return "breakable";
  }
  int lo = 0;
  int hi = 0;
  if (f == family::terraces) {
    lo = 45;
    hi = 70;
  } else if (f == family::keep) {
    lo = 55;
    hi = 75;
  } else if (f == family::lattice) {
    lo = 35;
    hi = 55;
  } else {
    return "family";
  }

  for (int r = 0; r < kRows; ++r)
    for (int c = 0; c < kCols; ++c)
      if (cells[r * kCols + c] != cells[r * kCols + kCols - 1 - c])
        return "symmetry";

  int filled = 0;
  int steel = 0;
  for (int i = 0; i < kCells; ++i) {
    if (cells[i] != 0)
      ++filled;
    if (cells[i] == 7)
      ++steel;
  }
  if (!(100 * filled >= lo * kCells && 100 * filled <= hi * kCells))
    return "fill";
  if (!(100 * steel <= 10 * kCells))
    return "steel";

  for (int r = 0; r < kRows; ++r) {
    bool full = true;
    bool one_kind = true;
    const int first = cell_kind(cells[r * kCols]);
    for (int c = 0; c < kCols; ++c) {
      const std::uint8_t code = cells[r * kCols + c];
      if (code == 0)
        full = false;
      else if (cell_kind(code) != first)
        one_kind = false;
    }
    if (full && one_kind)
      return "full_row";
  }

  if (f == family::terraces)
    for (int r = 0; r < kRows; ++r) {
      int gaps = 0;
      for (int c = 0; c < kCols; ++c)
        if (cells[r * kCols + c] == 0)
          ++gaps;
      if (gaps < 2)
        return "gaps";
    }

  // Reachability: a 4-neighbour flood over the grid through non-steel cells, seeded with the
  // bottom row's non-steel cells, must visit every breakable cell. Each cell is pushed once.
  bool seen[kCells] = {};
  int stack[kCells] = {};
  int top = 0;
  for (int c = 0; c < kCols; ++c) {
    const int i = (kRows - 1) * kCols + c;
    if (cells[i] != 7) {
      seen[i] = true;
      stack[top++] = i;
    }
  }
  while (top > 0) {
    const int i = stack[--top];
    const int r = i / kCols;
    const int c = i % kCols;
    const int dc[4] = {1, -1, 0, 0};
    const int dr[4] = {0, 0, 1, -1};
    for (int k = 0; k < 4; ++k) {
      const int cc = c + dc[k];
      const int rr = r + dr[k];
      if (cc < 0 || cc >= kCols || rr < 0 || rr >= kRows)
        continue;
      const int j = rr * kCols + cc;
      if (!seen[j] && cells[j] != 7) {
        seen[j] = true;
        stack[top++] = j;
      }
    }
  }
  for (int i = 0; i < kCells; ++i)
    if (cell_breakable(cells[i]) && !seen[i])
      return "reach";
  return nullptr;
}

// The rows text the digest covers, from cell codes (spec_levels 7): 103 bytes.
std::string rows_text(const std::uint8_t (&cells)[kCells]) {
  std::string out;
  out.reserve(static_cast<std::size_t>(kRows * (kCols + 1) - 1));
  for (int r = 0; r < kRows; ++r) {
    if (r > 0)
      out.push_back('\n');
    for (int c = 0; c < kCols; ++c)
      out.push_back(cell_char(cells[r * kCols + c]));
  }
  return out;
}

std::string rows_digest(const std::uint8_t (&cells)[kCells]) {
  const std::string text = rows_text(cells);
  return cvc::sha256_hex(reinterpret_cast<const unsigned char *>(text.data()), text.size());
}

// Tone i: the low bit of the cell's own hash at draw d, both halves (spec_levels 5.6).
void fill_tones(level &l, std::uint64_t m, std::uint32_t d) {
  for (int r = 0; r < kRows; ++r)
    for (int c = 0; c < kCols; ++c)
      l.tones[r * kCols + c] = static_cast<std::uint8_t>(cell_hash(m, c, r, d) & 1u);
}

// spec_levels 5.2's finish: the cells, the digest, the tones, the draw and the family.
level finish(const char_grid &g, family f, std::uint64_t m, std::uint32_t d) {
  level l;
  grid_to_cells(g, l.cells);
  fill_tones(l, m, d);
  l.fam = f;
  l.draw = d;
  l.digest = rows_digest(l.cells);
  return l;
}

std::string hex_byte(unsigned char b) {
  const char *digits = "0123456789abcdef";
  std::string out = "0x";
  out.push_back(digits[b >> 4]);
  out.push_back(digits[b & 0x0F]);
  return out;
}

} // namespace

level generate_level(const rules &r, std::uint32_t index) {
  const std::uint64_t m = level_master(r.seed, index);
  const family f = family_of(index);
  for (std::uint32_t d = 0; d < kDraws; ++d) {
    const char_grid g = build_family(f, m, d, index);
    std::uint8_t cells[kCells] = {};
    grid_to_cells(g, cells);
    if (first_failed_check(cells, f) == nullptr)
      return finish(g, f, m, d);
  }
  return fallback_level(r, index);
}

level fallback_level(const rules &r, std::uint32_t index) {
  const family f = family_of(index);
  const auto &rows = kFallbackRows[static_cast<int>(f)];
  char_grid g;
  for (int row = 0; row < kRows; ++row)
    for (int c = 0; c < kCols; ++c)
      g.cell[row][c] = rows[row][c];
  return finish(g, f, level_master(r.seed, index), kFallbackDraw);
}

level level_for(const rules &r, std::uint32_t index) {
  if (r.hand_levels.empty())
    return generate_level(r, index);
  // Hand-made levels cycle from the first (A35); level 0, not a level, plays the first.
  const std::size_t size = r.hand_levels.size();
  const std::size_t slot = static_cast<std::size_t>(index == 0 ? 0 : index - 1) % size;
  level l = r.hand_levels[slot];
  l.fam = family::hand_made;
  l.draw = 0;
  fill_tones(l, level_master(r.seed, index), kFallbackDraw);
  l.digest = rows_digest(l.cells);
  return l;
}

bool check_level(const level &l, std::string *why) {
  const char *failed = first_failed_check(l.cells, l.fam);
  if (failed == nullptr)
    return true;
  if (why)
    *why = std::string("check_level: ") + failed;
  return false;
}

std::string level_rows_text(const level &l) { return rows_text(l.cells); }

bool parse_level_rows(const std::vector<std::string_view> &rows, level &out, std::string *why) {
  if (rows.size() != static_cast<std::size_t>(kRows)) {
    if (why)
      *why = "level rows: " + std::to_string(rows.size()) + " rows, want " + std::to_string(kRows);
    return false;
  }
  level l;
  for (int r = 0; r < kRows; ++r) {
    const std::string_view row = rows[static_cast<std::size_t>(r)];
    if (row.size() != static_cast<std::size_t>(kCols)) {
      if (why)
        *why = "level rows: row " + std::to_string(r) + " is " + std::to_string(row.size()) +
               " bytes, want " + std::to_string(kCols);
      return false;
    }
    for (int c = 0; c < kCols; ++c) {
      std::uint8_t code = 0;
      if (!cell_from_char(row[static_cast<std::size_t>(c)], code)) {
        if (why)
          *why = "level rows: row " + std::to_string(r) + " column " + std::to_string(c) +
                 ": byte " +
                 hex_byte(static_cast<unsigned char>(row[static_cast<std::size_t>(c)])) +
                 " is not one of .123#*";
        return false;
      }
      l.cells[r * kCols + c] = code;
    }
  }
  bool breakable = false;
  for (int i = 0; i < kCells; ++i)
    if (cell_breakable(l.cells[i]))
      breakable = true;
  if (!breakable) {
    if (why)
      *why = "level rows: no breakable brick";
    return false;
  }
  l.fam = family::hand_made;
  l.draw = 0;
  l.digest = rows_digest(l.cells);
  out = std::move(l);
  return true;
}

} // namespace cvc::ariadne::arena

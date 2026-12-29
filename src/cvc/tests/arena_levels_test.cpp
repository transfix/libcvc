/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// arena_levels_test: the level generator bricks_levels@1 (docs/roadmap/ARIADNE_CANVAS_CV10.md 9,
// BK1 tests 15 and 16): levels 1 and 2 pinned for the example's seed, levels 1 to 1000 resolved
// within the 64 draws (or by the fallback) and passing every check, the fallbacks, hand-made rows,
// and two apps on two threads generating the same digests.
//
// The pinned rows, digests and tones are the reference model's (the BK1 levels digest's Python
// transcription of its sections 5.2-5.6), so a mismatch is the C++ leaving the spec; a deliberate
// change to a draw, a constant, a check or a fallback ships as bricks_levels@2 instead. The six
// checks are done again here from the cells, apart from check_level, so a check that lets too
// much through is caught as well as one that refuses too much.
#include <cstdint>
#include <cstring>
#include <cvc/ariadne/arena.h>
#include <cvc/core/app.h>
#include <cvc/lsys/rng.h>
#include <cvc/state/state.h>
#include <cvc/state/state_blob_store.h>
#include <functional>
#include <gtest/gtest.h>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace arena = cvc::ariadne::arena;

namespace {

constexpr std::uint32_t kBricks = static_cast<std::uint32_t>(cvc::lsys::stream::bricks);
static_assert(kBricks == 19, "bricks_levels@1 draws on stream 19");

// ── the reference values (seed 7301) ────────────────────────────────────────────────────────────

constexpr const char *kLevel1Rows[arena::kRows] = {
    ".....22.....", ".....22.....", "....2222....", "....2222....",
    "..11111111..", "..*111111*..", ".1111111111.", ".1111111111.",
};
constexpr const char *kLevel1Digest =
    "6eba073629c378b2d14bbe79e03a996a869ced28081738c517a63f0df7f3b5a7";
constexpr const char *kLevel1Tones[arena::kRows] = {
    "011101010000", "011011101010", "000000111000", "101001101100",
    "110000010110", "101010110101", "101101100010", "011000110011",
};

constexpr const char *kLevel2Rows[arena::kRows] = {
    "..#.#..#.#..", ".1212222121.", ".1212112121.", ".1121221211.",
    ".1.133331.1.", ".1.133331.1.", ".2.233332.2.", ".2.11**11.2.",
};
constexpr const char *kLevel2Digest =
    "0286dc9883a25ffe38aac7a149598aa3b8c9967ea507572ef6518972eb5266a9";
constexpr const char *kLevel2Tones[arena::kRows] = {
    "011001101011", "111101000101", "100111110111", "000101111101",
    "110011011000", "111011011010", "110111100011", "010001111111",
};

// Level 3, Lattice, accepted at draw 1 (draw 0 fails the fill).
constexpr const char *kLevel3Digest =
    "7b1f35d1b2bdbedc60ee69e7b41b53a160e2f0f663d9c4e80d62de4b0c70c024";

// The SHA-256 of levels 1..1000's digests joined by '\n', and the sum of their accepted draws
// (the most is 8, at level 109).
constexpr const char *kThousandDigest =
    "3724402678ec592d1bc78c7a98f42e5238e5da3d7190f448ef31a09e05acb812";
constexpr std::uint64_t kThousandDrawSum = 444;

// The fixed fallbacks, by family (spec 5.5).
constexpr const char *kFallbackRows[3][arena::kRows] = {
    {"....2222....", "....2222....", "...222222...", "...222222...", "..11111111..", "..1*1111*1..",
     ".1111111111.", ".1111111111."},
    {".#.#....#.#.", ".2222222222.", ".1111111111.", ".1.133331.1.", ".1.133331.1.", ".1.133331.1.",
     ".1.133331.1.", ".1.11**11.1."},
    {"..2.2..2.2..", "22...22...22", "22...22...22", "..2.2..2.2..", "...3....3...", "..1.1..1.1..",
     "11...11...11", "11...11...11"},
};
constexpr const char *kFallbackDigests[3] = {
    "633c6863289affc9073208d2d61cf4f6e0c1950786d9a08023ca396311307196",
    "3744f0a2ddf11dac66a07d28df49cc47ad792afb991c9833b952a1d8adf58525",
    "abdbedd5e1ea80118addf75816d466338c68a01e0b42c3ad491b181e421eaf63",
};
// Level 1's master at draw 64, row 7: the fallback's tones, and a hand-made level 1's.
constexpr const char *kDraw64Row7Tones = "001101001101";

// ── helpers ─────────────────────────────────────────────────────────────────────────────────────

arena::rules seeded(std::uint64_t seed) {
  arena::rules r;
  r.seed = seed;
  return r;
}

std::string sha256_of(std::string_view text) {
  return cvc::sha256_hex(reinterpret_cast<const unsigned char *>(text.data()), text.size());
}

std::vector<std::string> rows_of(const arena::level &l) {
  std::vector<std::string> rows;
  for (int r = 0; r < arena::kRows; ++r) {
    std::string row;
    for (int c = 0; c < arena::kCols; ++c)
      row += arena::cell_char(l.cells[r * arena::kCols + c]);
    rows.push_back(row);
  }
  return rows;
}

std::string joined(const std::vector<std::string> &rows) {
  std::string out;
  for (std::size_t i = 0; i < rows.size(); ++i)
    out += (i ? "\n" : "") + rows[i];
  return out;
}

std::vector<std::string> rows_from(const char *const (&rows)[arena::kRows]) {
  return std::vector<std::string>(rows, rows + arena::kRows);
}

std::vector<std::string_view> views_of(const std::vector<std::string> &rows) {
  return std::vector<std::string_view>(rows.begin(), rows.end());
}

std::vector<std::string> tones_of(const arena::level &l) {
  std::vector<std::string> rows;
  for (int r = 0; r < arena::kRows; ++r) {
    std::string row;
    for (int c = 0; c < arena::kCols; ++c)
      row += static_cast<char>('0' + l.tones[r * arena::kCols + c]);
    rows.push_back(row);
  }
  return rows;
}

// Level n's master (spec 5.2) and a cell's tone at draw d (spec 5.6).
std::uint64_t master(std::uint64_t seed, std::uint32_t n) {
  return cvc::lsys::hash4(seed, kBricks, n, 0);
}
int tone(std::uint64_t m, int c, int r, std::uint32_t d) {
  return static_cast<int>(cvc::lsys::hash4(m, kBricks, cvc::lsys::cell_id(c, r), d) & 1u);
}

// A level from rows of ".123#*": cells as unhit codes, the family given, nothing else filled.
arena::level grid(const std::vector<std::string> &rows, arena::family fam) {
  arena::level l;
  l.fam = fam;
  for (int r = 0; r < arena::kRows; ++r)
    for (int c = 0; c < arena::kCols; ++c) {
      std::uint8_t code = 0;
      EXPECT_TRUE(arena::cell_from_char(rows[r][c], code)) << rows[r];
      l.cells[r * arena::kCols + c] = code;
    }
  return l;
}

// The design's 3.5 kind: 0 empty, 1 plain (1 to 3 hits), 2 steel, 3 split.
int kind(std::uint8_t code) {
  if (code == 0)
    return 0;
  if (code == 7)
    return 2;
  if (code == 8)
    return 3;
  return 1;
}

// spec_levels 6, done again from the cells: the first check a level fails, or "" when it passes
// them all. A hand-made level is checked only for holding a breakable brick.
std::string first_failed(const arena::level &l) {
  using arena::kCols;
  using arena::kRows;
  const auto at = [&](int r, int c) { return l.cells[r * kCols + c]; };
  if (l.fam == arena::family::hand_made) {
    for (int i = 0; i < arena::kCells; ++i)
      if (arena::cell_breakable(l.cells[i]))
        return "";
    return "breakable";
  }
  for (int r = 0; r < kRows; ++r)
    for (int c = 0; c < kCols; ++c)
      if (at(r, c) != at(r, kCols - 1 - c))
        return "symmetry";
  int filled = 0, steel = 0;
  for (int i = 0; i < arena::kCells; ++i) {
    filled += l.cells[i] != 0;
    steel += l.cells[i] == 7;
  }
  int lo = 45, hi = 70; // Terraces
  if (l.fam == arena::family::keep) {
    lo = 55;
    hi = 75;
  } else if (l.fam == arena::family::lattice) {
    lo = 35;
    hi = 55;
  }
  if (!(100 * filled >= lo * arena::kCells && 100 * filled <= hi * arena::kCells))
    return "fill";
  if (!(100 * steel <= 10 * arena::kCells))
    return "steel";
  for (int r = 0; r < kRows; ++r) {
    bool full = true, one_kind = true;
    for (int c = 0; c < kCols; ++c) {
      full = full && at(r, c) != 0;
      one_kind = one_kind && kind(at(r, c)) == kind(at(r, 0));
    }
    if (full && one_kind)
      return "full_row";
  }
  if (l.fam == arena::family::terraces)
    for (int r = 0; r < kRows; ++r) {
      int gaps = 0;
      for (int c = 0; c < kCols; ++c)
        gaps += at(r, c) == 0;
      if (gaps < 2)
        return "gaps";
    }
  // Reachability: a 4-neighbour flood from the bottom row's non-steel cells through non-steel
  // cells, inside the grid alone.
  bool seen[arena::kCells] = {};
  std::vector<int> stack;
  for (int c = 0; c < kCols; ++c)
    if (at(kRows - 1, c) != 7) {
      seen[(kRows - 1) * kCols + c] = true;
      stack.push_back((kRows - 1) * kCols + c);
    }
  while (!stack.empty()) {
    const int i = stack.back();
    stack.pop_back();
    const int r = i / kCols, c = i % kCols;
    const int dr[4] = {0, 0, 1, -1}, dc[4] = {1, -1, 0, 0};
    for (int k = 0; k < 4; ++k) {
      const int rr = r + dr[k], cc = c + dc[k];
      if (rr < 0 || rr >= kRows || cc < 0 || cc >= kCols)
        continue;
      const int j = rr * kCols + cc;
      if (!seen[j] && l.cells[j] != 7) {
        seen[j] = true;
        stack.push_back(j);
      }
    }
  }
  for (int i = 0; i < arena::kCells; ++i)
    if (arena::cell_breakable(l.cells[i]) && !seen[i])
      return "reach";
  return "";
}

// What every finished level holds, generated or fallback: its rows text and digest, unhit codes,
// tones of one bit, and both the checks done here and check_level's.
void expect_finished(const arena::level &l, std::uint32_t n) {
  SCOPED_TRACE(n);
  const std::string text = arena::level_rows_text(l);
  EXPECT_EQ(text.size(), 103u);
  EXPECT_EQ(text, joined(rows_of(l)));
  EXPECT_EQ(l.digest, sha256_of(text));
  for (int i = 0; i < arena::kCells; ++i) {
    const std::uint8_t code = l.cells[i];
    EXPECT_TRUE(code == 0 || code == 1 || code == 2 || code == 4 || code == 7 || code == 8)
        << "cell " << i << " holds code " << int(code) << ", not an unhit brick";
    EXPECT_LE(l.tones[i], 1u) << "cell " << i;
  }
  EXPECT_EQ(first_failed(l), "") << text;
  std::string why;
  EXPECT_TRUE(arena::check_level(l, &why)) << why << "\n" << text;
}

bool same_level(const arena::level &a, const arena::level &b) {
  return std::memcmp(a.cells, b.cells, sizeof a.cells) == 0 &&
         std::memcmp(a.tones, b.tones, sizeof a.tones) == 0 && a.fam == b.fam && a.draw == b.draw &&
         a.digest == b.digest;
}

} // namespace

// ── test 15 (a): levels 1 and 2 pinned ──────────────────────────────────────────────────────────

TEST(ArenaLevels, LevelOneIsThePinnedTerraces) {
  const arena::level l = arena::generate_level(seeded(arena::kExampleSeed), 1);
  EXPECT_EQ(l.fam, arena::family::terraces);
  EXPECT_EQ(l.draw, 0u);
  EXPECT_EQ(rows_of(l), rows_from(kLevel1Rows));
  EXPECT_EQ(l.digest, kLevel1Digest);
  EXPECT_EQ(tones_of(l), rows_from(kLevel1Tones));
  expect_finished(l, 1);
  for (int i = 0; i < arena::kCells; ++i) // level 1 caps a brick's strength at 2
    EXPECT_LE(arena::cell_start_hits(l.cells[i]), 2) << "cell " << i;
}

TEST(ArenaLevels, LevelTwoIsThePinnedKeep) {
  const arena::level l = arena::generate_level(seeded(arena::kExampleSeed), 2);
  EXPECT_EQ(l.fam, arena::family::keep);
  EXPECT_EQ(l.draw, 0u);
  EXPECT_EQ(rows_of(l), rows_from(kLevel2Rows));
  EXPECT_EQ(l.digest, kLevel2Digest);
  EXPECT_EQ(tones_of(l), rows_from(kLevel2Tones));
  expect_finished(l, 2);
  // Its 3-hit cells are the keep's body alone: rows 4-6, columns 4-7.
  for (int r = 0; r < arena::kRows; ++r)
    for (int c = 0; c < arena::kCols; ++c)
      if (arena::cell_start_hits(l.cells[r * arena::kCols + c]) == 3)
        EXPECT_TRUE(r >= 4 && r <= 6 && c >= 4 && c <= 7) << "row " << r << ", column " << c;
}

TEST(ArenaLevels, LevelThreeIsLatticeAtItsSecondDraw) {
  const arena::level l = arena::generate_level(seeded(arena::kExampleSeed), 3);
  EXPECT_EQ(l.fam, arena::family::lattice);
  EXPECT_EQ(l.draw, 1u);
  EXPECT_EQ(l.digest, kLevel3Digest);
  expect_finished(l, 3);
}

TEST(ArenaLevels, FamiliesCycleByIndex) {
  EXPECT_EQ(arena::family_of(1), arena::family::terraces);
  EXPECT_EQ(arena::family_of(2), arena::family::keep);
  EXPECT_EQ(arena::family_of(3), arena::family::lattice);
  EXPECT_EQ(arena::family_of(4), arena::family::terraces);
  // (2^32 - 1 + 2) % 3 in 64 bits is 2, Lattice; a 32-bit sum would wrap to 1, Keep.
  EXPECT_EQ(arena::family_of(0xFFFFFFFFu), arena::family::lattice);
  const arena::rules r = seeded(arena::kExampleSeed);
  expect_finished(arena::generate_level(r, 0xFFFFFFFFu), 0xFFFFFFFFu);
  // Index 0 is not a level, but still returns, as Lattice, whole and passing.
  const arena::level zero = arena::generate_level(r, 0);
  EXPECT_EQ(zero.fam, arena::family::lattice);
  expect_finished(zero, 0);
}

TEST(ArenaLevels, GeneratingTwiceGivesTheSameLevel) {
  const arena::rules r = seeded(arena::kExampleSeed);
  for (std::uint32_t n : {1u, 2u, 3u, 109u, 1000u})
    EXPECT_TRUE(same_level(arena::generate_level(r, n), arena::generate_level(r, n))) << n;
}

// ── test 15 (b, c): levels 1 to 1000 ────────────────────────────────────────────────────────────

TEST(ArenaLevels, AThousandLevelsResolveAndPassEveryCheck) {
  const arena::rules r = seeded(arena::kExampleSeed);
  const std::uint32_t fallback = arena::kDraws;
  std::string digests;
  std::uint64_t draw_sum = 0;
  for (std::uint32_t n = 1; n <= 1000; ++n) {
    const arena::level l = arena::generate_level(r, n);
    ASSERT_EQ(l.fam, arena::family_of(n)) << n;
    ASSERT_LE(l.draw, fallback) << n; // a draw 0..63, or the fallback
    if (l.draw == fallback)
      EXPECT_EQ(l.digest, kFallbackDigests[static_cast<int>(l.fam)]) << n;
    expect_finished(l, n);
    const std::uint64_t m = master(r.seed, n);
    for (int row = 0; row < arena::kRows; ++row)
      for (int c = 0; c < arena::kCols; ++c)
        ASSERT_EQ(l.tones[row * arena::kCols + c], tone(m, c, row, l.draw)) << n;
    digests += (n > 1 ? "\n" : "") + l.digest;
    draw_sum += l.draw;
  }
  EXPECT_EQ(sha256_of(digests), kThousandDigest);
  EXPECT_EQ(draw_sum, kThousandDrawSum);
}

TEST(ArenaLevels, OtherSeedsResolveAndPassEveryCheck) {
  for (std::uint64_t seed : {std::uint64_t{0}, std::uint64_t{1}, std::uint64_t{42},
                             std::uint64_t{123456789}, ~std::uint64_t{0}}) {
    SCOPED_TRACE(seed);
    const arena::rules r = seeded(seed);
    for (std::uint32_t n = 1; n <= 200; ++n) {
      const arena::level l = arena::generate_level(r, n);
      EXPECT_EQ(l.fam, arena::family_of(n));
      EXPECT_LE(l.draw, static_cast<std::uint32_t>(arena::kDraws));
      expect_finished(l, n);
    }
  }
}

// ── the fallbacks (spec 5.5) ────────────────────────────────────────────────────────────────────

TEST(ArenaLevels, TheFallbacksAreFixedAndPass) {
  const arena::rules r = seeded(arena::kExampleSeed);
  const std::uint32_t fallback = arena::kDraws;
  for (std::uint32_t n = 1; n <= 3; ++n) {
    SCOPED_TRACE(n);
    const int f = static_cast<int>(arena::family_of(n));
    const arena::level l = arena::fallback_level(r, n);
    EXPECT_EQ(l.fam, arena::family_of(n));
    EXPECT_EQ(l.draw, fallback);
    EXPECT_EQ(rows_of(l), rows_from(kFallbackRows[f]));
    EXPECT_EQ(l.digest, kFallbackDigests[f]);
    expect_finished(l, n);
    const std::uint64_t m = master(r.seed, n);
    for (int row = 0; row < arena::kRows; ++row) // tones at draw 64 (spec 5.6)
      for (int c = 0; c < arena::kCols; ++c)
        EXPECT_EQ(l.tones[row * arena::kCols + c], tone(m, c, row, fallback));
  }
  EXPECT_EQ(tones_of(arena::fallback_level(r, 1))[7], kDraw64Row7Tones);
  // Level 4 is Terraces again: the same rows.
  EXPECT_EQ(arena::fallback_level(r, 4).digest, kFallbackDigests[0]);
}

// ── the checks refuse what they should ──────────────────────────────────────────────────────────

TEST(ArenaLevels, EachCheckRefusesItsCase) {
  const std::vector<std::string> one = rows_from(kLevel1Rows), two = rows_from(kLevel2Rows);
  struct broken {
    const char *check;
    arena::family fam;
    std::vector<std::string> rows;
  };
  std::vector<broken> cases;
  {
    std::vector<std::string> g = one; // one cell without its mirror
    g[0][0] = '1';
    cases.push_back({"symmetry", arena::family::terraces, g});
  }
  {
    std::vector<std::string> g = one; // 28 cells filled; Terraces wants 44 to 67
    g[6] = g[7] = "............";
    cases.push_back({"fill", arena::family::terraces, g});
  }
  {
    std::vector<std::string> g = two; // 10 steel, at most 9
    g[0] = "###.####.###";
    cases.push_back({"steel", arena::family::keep, g});
  }
  {
    std::vector<std::string> g = two; // a full row of plain bricks, 1s and 2s mixed
    g[1] = "112122221211";
    cases.push_back({"full_row", arena::family::keep, g});
  }
  {
    std::vector<std::string> g = one; // a Terraces row with no gap; plain and split, not one kind
    g[7] = "*1111111111*";
    cases.push_back({"gaps", arena::family::terraces, g});
  }
  {
    std::vector<std::string> g = one; // the top pair walled in by steel below and beside it
    g[0] = "....#22#....";
    g[1] = "....####....";
    cases.push_back({"reach", arena::family::terraces, g});
  }
  {
    std::vector<std::string> g(arena::kRows, "............"); // hand-made, nothing to break
    g[0] = "#..........#";
    cases.push_back({"breakable", arena::family::hand_made, g});
  }
  // The unbroken grids pass, so each case fails by its one change.
  EXPECT_EQ(first_failed(grid(one, arena::family::terraces)), "");
  EXPECT_EQ(first_failed(grid(two, arena::family::keep)), "");
  for (const broken &b : cases) {
    SCOPED_TRACE(b.check);
    const arena::level l = grid(b.rows, b.fam);
    ASSERT_EQ(first_failed(l), b.check); // the case is what it says
    std::string why;
    EXPECT_FALSE(arena::check_level(l, &why));
    EXPECT_FALSE(why.empty());
    EXPECT_FALSE(arena::check_level(l, nullptr));
  }
  // A hand-made level is held only to holding a breakable brick: asymmetry is fine.
  std::vector<std::string> lopsided(arena::kRows, "............");
  lopsided[3] = "3#..........";
  std::string why;
  EXPECT_TRUE(arena::check_level(grid(lopsided, arena::family::hand_made), &why)) << why;
}

// ── hand-made rows (design 9.5, spec 8) ─────────────────────────────────────────────────────────

TEST(ArenaLevels, HandMadeRowsParse) {
  const std::vector<std::string> rows = {"3#..........", "............", "....2222....",
                                         "..1*....*1..", "............", "############",
                                         "............", "111........."};
  arena::level l;
  std::string why;
  ASSERT_TRUE(arena::parse_level_rows(views_of(rows), l, &why)) << why;
  EXPECT_EQ(l.fam, arena::family::hand_made);
  EXPECT_EQ(l.draw, 0u);
  EXPECT_EQ(rows_of(l), rows);
  EXPECT_EQ(arena::level_rows_text(l), joined(rows));
  EXPECT_EQ(l.digest, sha256_of(joined(rows)));
  EXPECT_EQ(l.cells[0], 4); // '3' is an unhit 3-hit brick
  EXPECT_EQ(l.cells[1], 7);
  for (int i = 0; i < arena::kCells; ++i)
    EXPECT_EQ(l.tones[i], 0u);
  EXPECT_TRUE(arena::check_level(l, &why)) << why;
}

TEST(ArenaLevels, HandMadeRowsAreRefusedWithAReason) {
  const std::vector<std::string> good(arena::kRows, ".....11.....");
  struct bad {
    const char *what;
    std::vector<std::string> rows;
  };
  std::vector<bad> cases;
  cases.push_back({"seven rows", std::vector<std::string>(good.begin(), good.end() - 1)});
  {
    std::vector<std::string> g = good;
    g.push_back(good[0]);
    cases.push_back({"nine rows", g});
  }
  cases.push_back({"no rows", std::vector<std::string>()});
  {
    std::vector<std::string> g = good;
    g[2] = "....11.....";
    cases.push_back({"a short row", g});
  }
  {
    std::vector<std::string> g = good;
    g[2] = ".....11......";
    cases.push_back({"a long row", g});
  }
  {
    std::vector<std::string> g = good;
    g[2][3] = 'x';
    cases.push_back({"a byte outside .123#*", g});
  }
  {
    std::vector<std::string> g = good;
    g[7] = ".....11....\r"; // a CRLF file split at '\n'
    cases.push_back({"a carriage return", g});
  }
  {
    std::vector<std::string> g = good;
    g[4][5] = '\0';
    cases.push_back({"a NUL byte", g});
  }
  {
    std::vector<std::string> g = good;
    g[0][0] = '4';
    cases.push_back({"a 4-hit brick", g});
  }
  {
    std::vector<std::string> g(arena::kRows, "............");
    g[3] = "##........##";
    cases.push_back({"nothing to break", g});
  }
  arena::level sentinel;
  sentinel.cells[5] = 8;
  sentinel.tones[7] = 1;
  sentinel.fam = arena::family::keep;
  sentinel.draw = 9;
  sentinel.digest = "untouched";
  for (const bad &b : cases) {
    SCOPED_TRACE(b.what);
    arena::level out = sentinel;
    std::string why;
    EXPECT_FALSE(arena::parse_level_rows(views_of(b.rows), out, &why));
    EXPECT_FALSE(why.empty());
    EXPECT_TRUE(same_level(out, sentinel)) << "a refusal changed `out`";
    EXPECT_FALSE(arena::parse_level_rows(views_of(b.rows), out, nullptr));
  }
}

TEST(ArenaLevels, HandMadeLevelsCycleAndTheGeneratorIgnoresThem) {
  arena::rules r = seeded(arena::kExampleSeed);
  EXPECT_TRUE(same_level(arena::level_for(r, 1), arena::generate_level(r, 1)));
  EXPECT_TRUE(same_level(arena::level_for(r, 2), arena::generate_level(r, 2)));

  const std::vector<std::string> a = {"3#..........", "............", "............",
                                      "............", "............", "............",
                                      "............", "*..........."};
  const std::vector<std::string> b(arena::kRows, "1.1.1.1.1.1.");
  arena::level la, lb;
  std::string why;
  ASSERT_TRUE(arena::parse_level_rows(views_of(a), la, &why)) << why;
  ASSERT_TRUE(arena::parse_level_rows(views_of(b), lb, &why)) << why;
  r.hand_levels = {la, lb};
  for (std::uint32_t n = 1; n <= 5; ++n) {
    SCOPED_TRACE(n);
    const arena::level l = arena::level_for(r, n);
    const arena::level &want = (n % 2 == 1) ? la : lb; // hand_levels[(n - 1) % 2] (A35)
    EXPECT_EQ(std::memcmp(l.cells, want.cells, sizeof l.cells), 0);
    EXPECT_EQ(l.digest, want.digest);
    EXPECT_EQ(l.fam, arena::family::hand_made);
    const std::uint64_t m = master(r.seed, n);
    for (int row = 0; row < arena::kRows; ++row) // tones from the seed's level master, draw 64
      for (int c = 0; c < arena::kCols; ++c)
        EXPECT_EQ(l.tones[row * arena::kCols + c], tone(m, c, row, arena::kDraws));
  }
  EXPECT_EQ(tones_of(arena::level_for(r, 1))[7], kDraw64Row7Tones);
  // generate_level reads r.seed alone, never r.hand_levels.
  EXPECT_EQ(arena::generate_level(r, 1).digest, kLevel1Digest);
  EXPECT_EQ(arena::generate_level(r, 2).digest, kLevel2Digest);
}

// ── test 16: two apps on two threads ────────────────────────────────────────────────────────────

// Each thread generates levels 1..N for the example's seed through its own app's state (each
// digest written under arena.levels.<n> and read back), one thread forwards and one backwards,
// started in both orders. The lists must equal each other, a single-threaded run and the pinned
// digests: the generator keeps nothing between calls (no cache, no statics).
TEST(ArenaLevelsTwoApps, EachGeneratesTheSameDigestsOnItsOwnThread) {
  constexpr std::uint32_t kN = 120;
  std::vector<std::string> want;
  {
    const arena::rules r = seeded(arena::kExampleSeed);
    for (std::uint32_t n = 1; n <= kN; ++n)
      want.push_back(arena::generate_level(r, n).digest);
  }
  ASSERT_EQ(want[0], kLevel1Digest);
  ASSERT_EQ(want[1], kLevel2Digest);
  ASSERT_EQ(want[2], kLevel3Digest);
  for (int order = 0; order < 2; ++order) {
    SCOPED_TRACE(order);
    cvc::app a, b;
    std::vector<std::string> got_a(kN), got_b(kN);
    const auto generator = [](cvc::app &app, bool backwards, std::vector<std::string> &got) {
      const arena::rules r = seeded(arena::kExampleSeed);
      cvc::state &st = cvc::state::instance(app);
      for (std::uint32_t k = 0; k < kN; ++k) {
        const std::uint32_t n = backwards ? kN - k : k + 1;
        st("arena.levels." + std::to_string(n)).value(arena::generate_level(r, n).digest);
      }
      for (std::uint32_t n = 1; n <= kN; ++n)
        got[n - 1] = st("arena.levels." + std::to_string(n)).value();
    };
    std::thread first, second;
    if (order == 0) {
      first = std::thread(generator, std::ref(a), false, std::ref(got_a));
      second = std::thread(generator, std::ref(b), true, std::ref(got_b));
    } else {
      first = std::thread(generator, std::ref(b), true, std::ref(got_b));
      second = std::thread(generator, std::ref(a), false, std::ref(got_a));
    }
    first.join();
    second.join();
    EXPECT_EQ(got_a, got_b);
    EXPECT_EQ(got_a, want);
  }
}

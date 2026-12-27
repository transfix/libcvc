/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// fuzz_arena_level: a hand-made level's rows (docs/roadmap/ARIADNE_CANVAS_CV10.md 9.5, BK1;
// inc/cvc/ariadne/arena.h, parse_level_rows), which a stranger's document reaches, and the level
// generator `bricks_levels@1` at any seed and index. The input is split at '\n' into rows; its
// first 12 bytes, when it has them, are also a seed (8 bytes) and a level index (4), low first.
//
// What it holds, beyond not crashing:
//   - a refusal gives a reason and leaves the level untouched;
//   - an accepted input had exactly 8 rows of 12 bytes from ".123#*" with a breakable brick, its
//     cells are those bytes' codes, its rows joined again are the input, its digest is the
//     input's SHA-256, it passes check_level, and level_for plays it as it is;
//   - the generated level, and its family's fallback, pass check_level; the generated one is of
//     its index's family, from a draw in 0..64, with 0-or-1 tones and the digest of its rows, the
//     same when generated again, and its rows parse back to its cells and digest.
#include "fuzz_harness.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cvc/ariadne/arena.h>
#include <cvc/state/state_blob_store.h> // sha256_hex
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace ar = cvc::ariadne::arena;

void require(bool ok) {
  if (!ok)
    std::abort();
}

std::vector<std::string_view> split_rows(std::string_view text) {
  std::vector<std::string_view> rows;
  std::size_t start = 0;
  for (;;) {
    const std::size_t nl = text.find('\n', start);
    if (nl == std::string_view::npos) {
      rows.push_back(text.substr(start));
      return rows;
    }
    rows.push_back(text.substr(start, nl - start));
    start = nl + 1;
  }
}

std::string sha256(std::string_view text) {
  return cvc::sha256_hex(reinterpret_cast<const unsigned char *>(text.data()), text.size());
}

bool same_level(const ar::level &a, const ar::level &b) {
  return std::memcmp(a.cells, b.cells, sizeof a.cells) == 0 &&
         std::memcmp(a.tones, b.tones, sizeof a.tones) == 0 && a.fam == b.fam && a.draw == b.draw &&
         a.digest == b.digest;
}

bool tones_are_bits(const ar::level &l) {
  for (const std::uint8_t t : l.tones)
    if (t > 1)
      return false;
  return true;
}

// What a refusal must leave as it was: nothing a parse would write.
ar::level sentinel() {
  ar::level l;
  std::memset(l.cells, 7, sizeof l.cells);
  std::memset(l.tones, 1, sizeof l.tones);
  l.fam = ar::family::keep;
  l.draw = 9;
  l.digest = "untouched";
  return l;
}

void check_rows(std::string_view bytes) {
  const std::vector<std::string_view> rows = split_rows(bytes);
  ar::level out = sentinel();
  std::string why;
  if (!ar::parse_level_rows(rows, out, &why)) {
    require(!why.empty());
    require(same_level(out, sentinel()));
    return;
  }
  require(rows.size() == static_cast<std::size_t>(ar::kRows));
  int breakable = 0;
  for (int r = 0; r < ar::kRows; ++r) {
    require(rows[r].size() == static_cast<std::size_t>(ar::kCols));
    for (int c = 0; c < ar::kCols; ++c) {
      std::uint8_t code = 0;
      require(ar::cell_from_char(rows[r][c], code));
      require(out.cells[r * ar::kCols + c] == code);
      breakable += ar::cell_breakable(code) ? 1 : 0;
    }
  }
  require(breakable > 0);
  require(ar::level_rows_text(out) == bytes);
  require(out.digest == sha256(bytes));
  require(out.fam == ar::family::hand_made && out.draw == 0);
  for (const std::uint8_t t : out.tones)
    require(t == 0);
  require(ar::check_level(out, &why));

  // Played as the only hand-made level, it is every level, with its tones drawn from the seed.
  ar::rules rules;
  rules.hand_levels.push_back(out);
  const ar::level played = ar::level_for(rules, 2);
  require(std::memcmp(played.cells, out.cells, sizeof out.cells) == 0);
  require(played.digest == out.digest && tones_are_bits(played));
}

std::uint64_t little_endian(const std::uint8_t *p, int width) {
  std::uint64_t v = 0;
  for (int i = width - 1; i >= 0; --i)
    v = (v << 8) | p[i];
  return v;
}

void check_generator(std::uint64_t seed, std::uint32_t index) {
  ar::rules rules;
  rules.seed = seed;
  std::string why;
  const ar::level g = ar::generate_level(rules, index);
  require(ar::check_level(g, &why));
  require(g.fam == ar::family_of(index));
  require(g.draw <= static_cast<std::uint32_t>(ar::kDraws));
  require(tones_are_bits(g));
  const std::string text = ar::level_rows_text(g);
  require(g.digest == sha256(text));
  require(same_level(g, ar::generate_level(rules, index)));

  ar::level parsed;
  require(ar::parse_level_rows(split_rows(text), parsed, &why));
  require(std::memcmp(parsed.cells, g.cells, sizeof g.cells) == 0 && parsed.digest == g.digest);

  const ar::level fallback = ar::fallback_level(rules, index);
  require(ar::check_level(fallback, &why));
  require(fallback.fam == ar::family_of(index));
  require(fallback.draw == static_cast<std::uint32_t>(ar::kDraws));
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  const std::string_view bytes(reinterpret_cast<const char *>(data), size);
  check_rows(bytes);
  if (size >= 12)
    check_generator(little_endian(data, 8), static_cast<std::uint32_t>(little_endian(data + 8, 4)));
  return 0;
}

std::vector<std::string> cvc_fuzz_seeds() {
  std::vector<std::string> seeds;
  ar::rules rules; // seed 7301, the example's
  for (std::uint32_t index = 1; index <= 3; ++index) {
    seeds.push_back(ar::level_rows_text(ar::generate_level(rules, index)));
    seeds.push_back(ar::level_rows_text(ar::fallback_level(rules, index)));
  }
  const std::string row = "..12.3#*.21.";
  std::string eight;
  for (int r = 0; r < ar::kRows; ++r)
    eight += (r == 0 ? "" : "\n") + row;
  // Asymmetric, but a hand-made level; then refusals: 7 rows, a ninth (empty) row, a row of 13, a
  // byte outside ".123#*", no breakable brick, nothing.
  seeds.push_back(eight);
  seeds.push_back(eight.substr(0, eight.size() - 13));
  seeds.push_back(eight + "\n");
  seeds.push_back(eight.substr(0, 12) + "." + eight.substr(12));
  std::string bad = eight;
  bad[40] = 'x';
  seeds.push_back(bad);
  std::string empty;
  for (int r = 0; r < ar::kRows; ++r)
    empty += (r == 0 ? "" : "\n") + std::string(12, '.');
  seeds.push_back(empty);
  seeds.push_back(std::string());
  return seeds;
}

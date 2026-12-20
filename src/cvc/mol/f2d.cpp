/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol F2D (f2d.h): TexMol's F2DGenerator (src/Blurmaps/F2dGenerator.cpp, transfix/TexMol
// ed20eae, UT LGPL-2.1), its records in memory; f2d_io.cpp writes them as it printed them. DPG's
// point grid becomes a hash of the interior points by 0.001 Å cells; it only ever answered which
// points lie near an atom.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cvc/mol/f2d.h>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace cvc {
namespace mol {

namespace {

constexpr double kClose = 0.001; // F2DGenerator's "close": an I point within it on every axis

struct cell_key {
  std::int64_t x, y, z;
  bool operator==(const cell_key &o) const { return x == o.x && y == o.y && z == o.z; }
};
struct cell_hash {
  std::size_t operator()(const cell_key &k) const {
    std::uint64_t h = static_cast<std::uint64_t>(k.x) * 0x9E3779B97F4A7C15ull;
    h ^= static_cast<std::uint64_t>(k.y) * 0xC2B2AE3D27D4EB4Full + (h << 6) + (h >> 2);
    h ^= static_cast<std::uint64_t>(k.z) * 0x165667B19E3779F9ull + (h << 6) + (h >> 2);
    return static_cast<std::size_t>(h);
  }
};
cell_key cell_of(double x, double y, double z) {
  return {static_cast<std::int64_t>(std::floor(x / kClose)),
          static_cast<std::int64_t>(std::floor(y / kClose)),
          static_cast<std::int64_t>(std::floor(z / kClose))};
}

} // namespace

std::size_t f2d_molecule::count(f2d_kind k) const {
  return static_cast<std::size_t>(std::count(kinds.begin(), kinds.end(), k));
}

f2d_molecule make_f2d(const molecule &m, const f2d_points &pts, const f2d_params &params) {
  const std::vector<std::string> bad = params_validate(params);
  if (!bad.empty()) {
    std::string why;
    for (const std::string &b : bad)
      why += (why.empty() ? "" : "; ") + b;
    throw std::invalid_argument("make_f2d: " + why);
  }
  if (m.atoms.empty())
    throw std::invalid_argument("make_f2d: the molecule has no atoms");
  const bool receptor = params.role == f2d_role::receptor;
  const std::vector<f2d_point> &points = pts.points;

  // The interior points, by cell; the skin's, in order (a receptor's only).
  std::unordered_map<cell_key, std::vector<std::size_t>, cell_hash> interior;
  std::vector<const f2d_point *> skin;
  for (std::size_t i = 0; i < points.size(); ++i) {
    const f2d_point &p = points[i];
    if (p.interior)
      interior[cell_of(p.x, p.y, p.z)].push_back(i);
    else if (receptor)
      skin.push_back(&p);
  }

  // Each atom's chain: the molecule's, or as TexMol's PQR reader numbered them.
  std::vector<std::string> chains(m.atoms.size());
  {
    char next = 'A';
    int last_seq = 0;
    bool first = true;
    for (std::size_t i = 0; i < m.atoms.size(); ++i) {
      const atom &a = m.atoms[i];
      if (!first && a.residue_seq < last_seq)
        ++next;
      first = false;
      last_seq = a.residue_seq;
      chains[i] = !a.chain.empty() ? a.chain : std::string(1, next);
    }
  }

  f2d_molecule out;
  out.atoms.id = m.id;
  out.atoms.title = m.title;
  const auto add = [&](std::size_t i, f2d_kind kind) {
    atom a = m.atoms[i];
    a.serial = static_cast<int>(i) + 1;
    a.chain = chains[i];
    out.atoms.atoms.push_back(std::move(a));
    out.kinds.push_back(kind);
  };

  std::vector<std::size_t> unmarked;
  for (std::size_t i = 0; i < m.atoms.size(); ++i) {
    const atom &a = m.atoms[i];
    // The atom as TexMol held it, in floats.
    const double ax = static_cast<float>(a.x), ay = static_cast<float>(a.y),
                 az = static_cast<float>(a.z);
    const cell_key c = cell_of(ax, ay, az);
    bool marked = false;
    for (std::int64_t dx = -1; dx <= 1; ++dx)
      for (std::int64_t dy = -1; dy <= 1; ++dy)
        for (std::int64_t dz = -1; dz <= 1; ++dz) {
          const auto it = interior.find({c.x + dx, c.y + dy, c.z + dz});
          if (it == interior.end())
            continue;
          for (std::size_t k : it->second) {
            const f2d_point &p = points[k];
            if (std::fabs(ax - p.x) < kClose && std::fabs(ay - p.y) < kClose &&
                std::fabs(az - p.z) < kClose) {
              marked = true;
              add(i, f2d_kind::interior); // once for each point, as TexMol printed it
            }
          }
        }
    if (!marked)
      unmarked.push_back(i);
  }
  if (!receptor)
    for (std::size_t i : unmarked)
      add(i, f2d_kind::exterior);
  if (receptor) {
    const int residue = m.atoms.back().residue_seq + 1;
    for (std::size_t s = 0; s < skin.size(); ++s) {
      atom a;
      a.serial = static_cast<int>(m.atoms.size() + s) + 1;
      a.name = "O";
      a.residue = "HOH";
      a.chain = "9";
      a.residue_seq = residue;
      a.x = skin[s]->x;
      a.y = skin[s]->y;
      a.z = skin[s]->z;
      a.element = "O";
      a.hetero = true;
      a.radius = params.skin_radius;
      a.charge = 0.0;
      out.atoms.atoms.push_back(std::move(a));
      out.kinds.push_back(f2d_kind::skin);
    }
  }
  return out;
}

} // namespace mol
} // namespace cvc

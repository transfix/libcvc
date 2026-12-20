/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol docking inputs and results (dock.h): the presets, a pose applied, and the lookups.
// The presets are TexMol's F2DockClient (inc/F2DockClient/dockingParams.h,
// src/F2DockClient/dockingParams.cpp, transfix/TexMol ed20eae, UT LGPL-2.1); the transform is
// applied as F2Dock's GB-Rerank applies it (src/GB-rerank/GB-rerank.cpp, UT LGPL-2.1).

#include <cctype>
#include <cmath>
#include <cstddef>
#include <cvc/mol/dock.h>
#include <stdexcept>
#include <string>
#include <vector>

namespace cvc {
namespace mol {

namespace {

std::string lower(std::string s) {
  for (char &c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

} // namespace

void apply_complex_preset(dock_params &p, complex_type c) {
  p.complex = c;
  switch (c) {
  case complex_type::antibody:
    p.peaks_per_rotation = 3;
    p.skin_skin_weight = 0.73;
    p.skin_core_weight = -0.31;
    p.core_core_weight = 31.0;
    p.elec_weight = 0.72;
    p.hydrophobicity_weight = 8.5;
    p.simple_charge_weight = 0.1;
    break;
  case complex_type::enzyme:
    p.peaks_per_rotation = 2;
    p.skin_skin_weight = 0.78;
    p.skin_core_weight = -0.08;
    p.core_core_weight = 5.0;
    p.elec_weight = 0.15;
    p.hydrophobicity_weight = 9.0;
    p.simple_charge_weight = 5.5;
    break;
  case complex_type::generic:
    p.peaks_per_rotation = 5;
    p.skin_skin_weight = 0.57;
    p.skin_core_weight = -0.23;
    p.core_core_weight = 5.0;
    p.elec_weight = 0.72;
    p.hydrophobicity_weight = 8.5;
    p.simple_charge_weight = 2.0;
    break;
  case complex_type::unknown:
    p.peaks_per_rotation = 1;
    p.skin_skin_weight = 0.7;
    p.skin_core_weight = -0.2;
    p.core_core_weight = 17.0;
    p.elec_weight = 0.86;
    p.hydrophobicity_weight = 8.5;
    p.simple_charge_weight = 2.0;
    break;
  }
}

std::string dock_statistics::parameter(const std::string &key) const {
  const std::string want = lower(key);
  for (const auto &kv : parameters)
    if (lower(kv.first) == want)
      return kv.second;
  return std::string();
}

const dock_pose *dock_results::pose_of_rank(int rank) const {
  for (const dock_pose &p : poses)
    if (p.rank == rank)
      return &p;
  return nullptr;
}

molecule apply_pose(const molecule &m, const dock_pose &pose) {
  molecule out = m;
  const std::array<double, 12> &t = pose.transform;
  for (atom &a : out.atoms) {
    const double x = a.x, y = a.y, z = a.z;
    a.x = t[0] * x + t[1] * y + t[2] * z + t[3];
    a.y = t[4] * x + t[5] * y + t[6] * z + t[7];
    a.z = t[8] * x + t[9] * y + t[10] * z + t[11];
  }
  return out;
}

void apply_pose_to_points(std::vector<double> &xyz, const dock_pose &pose) {
  if (xyz.size() % 3 != 0)
    throw std::invalid_argument("apply_pose_to_points: " + std::to_string(xyz.size()) +
                                " values are not whole points (x, y, z)");
  const std::array<double, 12> &t = pose.transform;
  for (std::size_t i = 0; i < xyz.size(); i += 3) {
    const double x = xyz[i], y = xyz[i + 1], z = xyz[i + 2];
    xyz[i] = t[0] * x + t[1] * y + t[2] * z + t[3];
    xyz[i + 1] = t[4] * x + t[5] * y + t[6] * z + t[7];
    xyz[i + 2] = t[8] * x + t[9] * y + t[10] * z + t[11];
  }
}

double pose_rmsd(const molecule &m, const molecule &other) {
  if (m.atoms.size() != other.atoms.size())
    throw std::invalid_argument("pose_rmsd: " + std::to_string(m.atoms.size()) + " atoms against " +
                                std::to_string(other.atoms.size()));
  if (m.atoms.empty())
    return 0.0;
  double sum = 0.0;
  for (std::size_t i = 0; i < m.atoms.size(); ++i) {
    const atom &a = m.atoms[i];
    const atom &b = other.atoms[i];
    const double dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    sum += dx * dx + dy * dy + dz * dz;
  }
  return std::sqrt(sum / static_cast<double>(m.atoms.size()));
}

} // namespace mol
} // namespace cvc

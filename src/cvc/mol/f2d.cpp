/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol F2D (f2d.h): TexMol's F2DGenerator (src/Blurmaps/F2dGenerator.cpp, transfix/TexMol
// ed20eae, UT LGPL-2.1), its lines as it printed them. DPG's point grid becomes a hash of the
// interior points by 0.001 Å cells; it only ever answered which points lie near an atom.

#include <array>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cvc/mol/f2d.h>
#include <istream>
#include <ostream>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace cvc {
namespace mol {

namespace {

constexpr double kClose = 0.001; // F2DGenerator's "close": an I point within it on every axis

// TexMol's residue table's amino acids (ResidueInformation.h), its nucleotides being "  A" .. " U".
constexpr std::array<const char *, 20> kAmino = {"ALA", "ARG", "ASN", "ASP", "CYS", "GLN", "GLU",
                                                 "GLY", "HIS", "ILE", "LEU", "LYS", "MET", "PHE",
                                                 "PRO", "SER", "THR", "TRP", "TYR", "VAL"};

// A name as TexMol's PQR reader kept it: four columns, PDB style.
std::string pdb_name(const std::string &name) {
  if (name.size() >= 4)
    return name.substr(0, 4);
  std::string out = " " + name;
  out.resize(4, ' ');
  return out;
}

// A residue name as TexMol's residue table gave it back (Residues::mapResidue): the twenty amino
// acids and five nucleotides, matched without case; anything else its default, XXX.
std::string texmol_residue(const std::string &residue) {
  std::string up;
  for (char c : residue)
    if (c != ' ')
      up += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  for (const char *a : kAmino)
    if (up == a)
      return up;
  if (up.size() == 1 && std::string("ACGTU").find(up[0]) != std::string::npos)
    return "  " + up;
  return "XXX";
}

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

std::string format(const char *fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  const int n = std::vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  return std::string(buf, n < 0 ? 0 : static_cast<std::size_t>(n));
}

} // namespace

std::vector<f2d_point> read_f2d_points(std::istream &in, const std::string &name) {
  long long count = 0;
  if (!(in >> count) || count < 0)
    throw molecule_file_error(name + ": no point count at its start");
  std::vector<f2d_point> out;
  out.reserve(static_cast<std::size_t>(count));
  for (long long i = 0; i < count; ++i) {
    std::string kind;
    double x = 0, y = 0, z = 0, q = 0;
    if (!(in >> kind >> x >> y >> z >> q))
      throw molecule_file_error(name + ": point " + std::to_string(i + 1) + " of " +
                                std::to_string(count) + " can't be read");
    if (kind == "I" || kind == "E")
      out.push_back({kind == "I", x, y, z});
  }
  return out;
}

void write_f2d_points(std::ostream &out, const std::vector<f2d_point> &points) {
  out << points.size() << "\n";
  for (const f2d_point &p : points)
    out << format("%c %.3f %.3f %.3f 0.0\n", p.interior ? 'I' : 'E', p.x, p.y, p.z);
}

f2d_files make_f2d(const molecule &m, const std::vector<f2d_point> &points,
                   const f2d_params &params) {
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

  // Each atom's chain in the PQR beside it: the file's, or as TexMol's PQR reader numbered them.
  std::vector<char> chains(m.atoms.size(), 'A');
  {
    char next = 'A';
    int last_seq = 0;
    bool first = true;
    for (std::size_t i = 0; i < m.atoms.size(); ++i) {
      const atom &a = m.atoms[i];
      if (!first && a.residue_seq != last_seq && a.residue_seq < last_seq)
        ++next;
      first = false;
      last_seq = a.residue_seq;
      chains[i] = a.chain != ' ' ? a.chain : next;
    }
  }

  f2d_files out;
  const auto print_atom = [&](std::size_t i, bool is_interior) {
    const atom &a = m.atoms[i];
    const int serial = static_cast<int>(i % 100000) + 1;
    const std::string name = pdb_name(a.name), residue = texmol_residue(a.residue);
    const float x = static_cast<float>(a.x), y = static_cast<float>(a.y),
                z = static_cast<float>(a.z);
    const float q = static_cast<float>(a.charge), r = static_cast<float>(a.radius);
    out.f2d +=
        format("ATOM   %5d %s %3s  %4d    %8.3f%8.3f%8.3f % 6.4f%7.4f %c\n", serial, name.c_str(),
               residue.c_str(), a.residue_seq, x, y, z, q, r, is_interior ? 'I' : 'E');
    out.pqr += format("ATOM  %5d %s %3s %c%4d    %8.3f%8.3f%8.3f % 6.4f%7.4f\n", serial,
                      name.c_str(), residue.c_str(), chains[i], a.residue_seq, x, y, z, q, r);
  };

  std::vector<std::size_t> unmarked;
  for (std::size_t i = 0; i < m.atoms.size(); ++i) {
    const atom &a = m.atoms[i];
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
              print_atom(i, true); // once for each point, as TexMol printed it
            }
          }
        }
    if (!marked)
      unmarked.push_back(i);
  }
  if (!receptor)
    for (std::size_t i : unmarked)
      print_atom(i, false);
  if (receptor) {
    const int residue = m.atoms.back().residue_seq + 1;
    for (std::size_t s = 0; s < skin.size(); ++s) {
      const int serial = static_cast<int>((m.atoms.size() + s) % 100000) + 1;
      const f2d_point &p = *skin[s];
      out.f2d += format("HETATM %5d  O   HOH  %4d    %8.3f%8.3f%8.3f  0.0000 %5.4f E\n", serial,
                        residue, p.x, p.y, p.z, params.skin_radius);
      out.pqr += format("HETATM %5d  O   HOH 9%4d    %8.3f%8.3f%8.3f  0.0000 %5.4f E\n", serial,
                        residue, p.x, p.y, p.z, params.skin_radius);
    }
  }
  return out;
}

} // namespace mol
} // namespace cvc

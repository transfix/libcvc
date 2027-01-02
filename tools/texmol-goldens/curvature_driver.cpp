/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// curvature_legacy: TexMol's Curvatures (SumOfGaussiansCurvature, the implicit curvature of a sum
// of Gaussians) and its ColorSurfaceByFunction (ColorSurfaceByCharge, both modes) over one set of
// atoms and one set of points -- cvc::mol::surface_function's A/B (the roadmap's T6).
//
//   curvature_legacy <atoms.pqr> <points.rawn> <blobbiness> <divisions> <maxerr> <distance> <out>
//
// writes, beside <out>:
//   <out>.handk.f32    H and K at each point, in the points' order (2 floats each)
//   <out>.normals.f32  grad phi / |grad phi| (3 each)
//   <out>.k1.f32       the principal direction for k1 (3 each), and .k2.f32 for k2
//   <out>.q0.f32       ColorSurfaceByCharge's mode 0 at each point (the charge density)
//   <out>.q1.f32       its mode 1 (the mean charge within <distance>)
//   <out>.atoms.txt    the atoms its own loader read: x y z radius, one a line
//   <out>.counts.txt   "points N" and "atoms N"
//
// The charge values are read back out of the coloured surface the library writes, which is the only
// place it puts them: for a negative charge it keeps red at 1 and sets green and blue to
// 1 + 0.5 q, for a positive one it keeps blue and sets red and green to 1 - 0.5 q, each printed
// "%lf". So q comes back to six decimals, which is what make_goldens.py's tolerance allows for.
//
// Two things about that library are worth writing down, since this driver had to get them right:
// its header declares the last two arguments (blobbyness, distanceCutoff) in the opposite order
// from its definition (mode, dist, bl), and only the definition's order is what the code uses --
// its one caller, molsurf.cpp:1002, passes them that way. That caller also leaves blobbyness at 0
// unless an eighth argument is given, and exp(0) is 1, so TexMol's own molsurf ran mode 0 as a
// plain sum of the charges in range.

#include <ColorSurfaceByFunction/colorSurfaceByCharge.h>
#include <Curvatures/SumOfGaussiansCurvature.h>
#include <GOAFileTypes/GOALoader.h>
#include <PDBParser/GroupOfAtoms.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

bool write_f32(const std::string &path, const std::vector<double> &v, int per, int n) {
  std::vector<float> out(static_cast<std::size_t>(per) * static_cast<std::size_t>(n), 0.0f);
  for (std::size_t i = 0; i < out.size() && i < v.size(); ++i)
    out[i] = float(v[i]);
  FILE *f = std::fopen(path.c_str(), "wb");
  if (!f)
    return false;
  const bool ok = std::fwrite(out.data(), sizeof(float), out.size(), f) == out.size();
  std::fclose(f);
  return ok;
}

// A TexMol .rawn: "nverts ntris", then x y z nx ny nz a vertex, then the triangles. Only the
// positions are wanted here; ColorSurfaceByCharge reads the same file for itself.
bool read_points(const std::string &path, std::vector<float> &points) {
  FILE *f = std::fopen(path.c_str(), "rt");
  if (!f)
    return false;
  int nv = 0, nt = 0;
  if (std::fscanf(f, "%d %d", &nv, &nt) != 2 || nv < 1) {
    std::fclose(f);
    return false;
  }
  points.assign(std::size_t(nv) * 3, 0.0f);
  for (int i = 0; i < nv; ++i) {
    double x, y, z, nx, ny, nz;
    if (std::fscanf(f, "%lf %lf %lf %lf %lf %lf", &x, &y, &z, &nx, &ny, &nz) != 6) {
      std::fclose(f);
      return false;
    }
    points[std::size_t(i) * 3 + 0] = float(x);
    points[std::size_t(i) * 3 + 1] = float(y);
    points[std::size_t(i) * 3 + 2] = float(z);
  }
  std::fclose(f);
  return true;
}

// The charge ColorSurfaceByCharge put in a vertex's colour, undone: see the top.
double charge_of(double cr, double cg, double cb) {
  if (cr >= 1.0 && cg < 1.0)
    return 2.0 * (cg - 1.0); // negative: green and blue fell
  if (cb >= 1.0 && cr < 1.0)
    return 2.0 * (1.0 - cr); // positive: red and green fell
  return 0.0;                // white: exactly zero
}

bool read_charges(const std::string &path, int nv, std::vector<double> &out) {
  FILE *f = std::fopen(path.c_str(), "rt");
  if (!f)
    return false;
  int v = 0, t = 0;
  if (std::fscanf(f, "%d %d", &v, &t) != 2 || v != nv) {
    std::fclose(f);
    return false;
  }
  out.assign(std::size_t(nv), 0.0);
  for (int i = 0; i < nv; ++i) {
    double x, y, z, nx, ny, nz, cr, cg, cb;
    if (std::fscanf(f, "%lf %lf %lf %lf %lf %lf %lf %lf %lf", &x, &y, &z, &nx, &ny, &nz, &cr, &cg,
                    &cb) != 9) {
      std::fclose(f);
      return false;
    }
    out[std::size_t(i)] = charge_of(cr, cg, cb);
  }
  std::fclose(f);
  return true;
}

} // namespace

int main(int argc, char **argv) {
  if (argc != 8) {
    std::fprintf(stderr,
                 "usage: %s <atoms.pqr> <points.rawn> <blobbiness> <divisions> <maxerr> "
                 "<distance> <out prefix>\n",
                 argv[0]);
    return 2;
  }
  const std::string pqr = argv[1], rawn = argv[2], prefix = argv[7];
  const double blobbiness = std::atof(argv[3]);
  const int divisions = std::atoi(argv[4]);
  const double maxerr = std::atof(argv[5]);
  const double distance = std::atof(argv[6]);

  std::vector<float> points;
  if (!read_points(rawn, points)) {
    std::fprintf(stderr, "curvature_legacy: can't read %s\n", rawn.c_str());
    return 1;
  }
  const int n = int(points.size() / 3);

  // The atoms, as BlurMapsDataManager::getCurvatures read them: x, y, z, radius each.
  GOALoader loader;
  PDBParser::GroupOfAtoms *molecule = loader.loadFile(pqr.c_str());
  if (!molecule) {
    std::fprintf(stderr, "curvature_legacy: can't read %s\n", pqr.c_str());
    return 1;
  }
  int atoms = 0;
  molecule->getNumberOfAtomsRecursive(&atoms);
  if (atoms < 1) {
    std::fprintf(stderr, "curvature_legacy: no atoms in %s\n", pqr.c_str());
    return 1;
  }
  std::vector<double> pos_radius(std::size_t(atoms) * 4, 0.0);
  int at = 0;
  molecule->getAtomsRecursive(pos_radius.data(), atoms * 4, &at);
  delete molecule;

  std::vector<double> handk(std::size_t(n) * 2, 0.0), normals(std::size_t(n) * 3, 0.0),
      k1(std::size_t(n) * 3, 0.0), k2(std::size_t(n) * 3, 0.0);
  SumOfGaussiansCurvature curvature(atoms, pos_radius.data(), divisions, maxerr, blobbiness, n,
                                    points.data(), handk.data(), normals.data(), k1.data(),
                                    k2.data());
  if (!curvature.initialize() || !curvature.getCurvatures()) {
    std::fprintf(stderr, "curvature_legacy: the curvatures failed\n");
    return 1;
  }

  if (!write_f32(prefix + ".handk.f32", handk, 2, n) ||
      !write_f32(prefix + ".normals.f32", normals, 3, n) ||
      !write_f32(prefix + ".k1.f32", k1, 3, n) || !write_f32(prefix + ".k2.f32", k2, 3, n)) {
    std::fprintf(stderr, "curvature_legacy: can't write the curvatures\n");
    return 1;
  }

  // And the charges, both of ColorSurfaceByCharge's modes, read back out of the colours.
  for (int mode = 0; mode < 2; ++mode) {
    const std::string coloured = prefix + (mode ? ".q1.rawnc" : ".q0.rawnc");
    // (mode, distanceCutoff, blobbyness): the definition's order, which is the one that counts.
    ColorSurfaceByCharge csbc(pqr, rawn, coloured, mode, distance, blobbiness);
    if (!csbc.colorify()) {
      std::fprintf(stderr, "curvature_legacy: colorify mode %d failed\n", mode);
      return 1;
    }
    std::vector<double> q;
    if (!read_charges(coloured, n, q)) {
      std::fprintf(stderr, "curvature_legacy: can't read back %s\n", coloured.c_str());
      return 1;
    }
    if (!write_f32(prefix + (mode ? ".q1.f32" : ".q0.f32"), q, 1, n)) {
      std::fprintf(stderr, "curvature_legacy: can't write the charges\n");
      return 1;
    }
  }

  // The atoms as the legacy's own loader read them, so the port's side of the A/B can check it
  // parsed the same file the same way before it is held to the same numbers (blur's
  // 1grl.atoms.txt does this for GOABlur).
  FILE *a = std::fopen((prefix + ".atoms.txt").c_str(), "wb"); // LF on every platform
  if (!a)
    return 1;
  for (int i = 0; i < atoms; ++i)
    std::fprintf(a, "%.6f %.6f %.6f %.6f\n", pos_radius[std::size_t(i) * 4 + 0],
                 pos_radius[std::size_t(i) * 4 + 1], pos_radius[std::size_t(i) * 4 + 2],
                 pos_radius[std::size_t(i) * 4 + 3]);
  std::fclose(a);

  FILE *c = std::fopen((prefix + ".counts.txt").c_str(), "wb"); // LF on every platform
  if (!c)
    return 1;
  std::fprintf(c, "points %d\natoms %d\n", n, atoms);
  std::fclose(c);

  std::printf("%s: %d atoms, %d points, blobbiness %g, %d divisions, maxerr %g, distance %g\n",
              pqr.c_str(), atoms, n, blobbiness, divisions, maxerr, distance);
  return 0;
}

// f2d_legacy: TexMol's PQR reader (GOAFileTypes' GOALoader) and F2DGenerator (Blurmaps), as they
// are at the pinned sha: F2Dock's input file from a PQR file and a list of points, the interior
// atoms and the skin's (BlurMapsDataManager::generateF2d, molsurf's -generateF2D).
//
//   f2d_legacy <in.pqr> <points.xyz> <receptor|ligand> <skin atom radius> <out.f2d>
//
// writes <out.f2d>, and, as F2DGenerator does, <points minus its last four characters>_f2d.pqr
// beside the points file.

#include <Blurmaps/F2dGenerator.h>
#include <GOAFileTypes/GOALoader.h>
#include <PDBParser/GroupOfAtoms.h>
#include <cstdio>
#include <cstdlib>
#include <string>

int main(int argc, char **argv) {
  if (argc != 6) {
    std::fprintf(stderr, "usage: f2d_legacy <in.pqr> <points.xyz> <receptor|ligand> <skin atom "
                         "radius> <out.f2d>\n");
    return 2;
  }
  const std::string in = argv[1], points = argv[2], role = argv[3], out = argv[5];
  const double skin = std::atof(argv[4]);
  if (role != "receptor" && role != "ligand") {
    std::fprintf(stderr, "f2d_legacy: the role is receptor or ligand, not %s\n", role.c_str());
    return 2;
  }
  GOALoader loader;
  PDBParser::GroupOfAtoms *molecule = loader.loadFile(in);
  if (!molecule) {
    std::fprintf(stderr, "f2d_legacy: can't read %s\n", in.c_str());
    return 1;
  }
  F2DGenerator gen(molecule, points, out, role == "receptor", PDBParser::GroupOfAtoms::VDW_RADIUS,
                   skin);
  if (!gen.generate()) {
    std::fprintf(stderr, "f2d_legacy: generate failed\n");
    return 1;
  }
  std::printf("%s + %s (%s): %s\n", in.c_str(), points.c_str(), role.c_str(), out.c_str());
  return 0;
}

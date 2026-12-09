// skin_legacy: TexMol's PQR reader (GOAFileTypes' GOALoader) with Blurmaps' SkinGenerator and
// AtomPopulator, as they are at the pinned sha: the skin points cvc::mol::skin_points and
// cvc::mol::populate_skin port (cvc/mol/skin.h).
//
//   skin_legacy mesh <in.pqr> <surface.rawn> <probe> <band> <clash> <out.xyz>
//   skin_legacy grid <in.pqr> <nx> <ny> <nz> <probe> <seed> <out.txt>
//
// mesh: SkinGenerator::populate, which reads the surface's vertices and normals and writes the
// points file (<out.xyz>, and the .xyzr beside it), molsurf's -populateSASUsingMesh.
//
// grid: AtomPopulator::populateAtomList, its rand() the port's generator seeded with <seed>
// (skin_rand.h), with van der Waals radii (a PQR's own), as BlurMapsDataManager's -populateSAS
// made it. It writes what it found:
//   dims nx ny nz
//   box minx miny minz maxx maxy maxz              (%.9g, the floats TexMol held)
//   boundary N, then N lines: a boundary cell, x + y (nx-1) + z (nx-1)(ny-1), ascending
//   skin M, then M lines: cell x y z (%.9g), each skin point's cell and position, in the order
//                         AtomPopulator took them

#include <Blurmaps/AtomPopulator.h>
#include <Blurmaps/SkinGenerator.h>
#include <GOAFileTypes/GOALoader.h>
#include <PDBParser/GroupOfAtoms.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>

// The generator skin_rand.h gives AtomPopulator.cpp for rand(). A global, as rand()'s own state
// is: this is a legacy tool, never part of libcvc.
std::mt19937 &texmol_goldens_skin_generator() {
  static std::mt19937 gen;
  return gen;
}

namespace {

// AtomPopulator's protected parts: the run, the grid, its boundary cells and the skin.
struct populator : AtomPopulator {
  populator(PDBParser::GroupOfAtoms *m, int nx, int ny, int nz, double probe)
      : AtomPopulator(m, nx, ny, nz, probe, PDBParser::GroupOfAtoms::VDW_RADIUS) {}

  bool write(const char *path) {
    if (!populateAtomList())
      return false;
    FILE *f = std::fopen(path, "w");
    if (!f)
      return false;
    std::fprintf(f, "dims %u %u %u\n", m_Dim[0], m_Dim[1], m_Dim[2]);
    std::fprintf(f, "box %.9g %.9g %.9g %.9g %.9g %.9g\n", m_Min[0], m_Min[1], m_Min[2], m_Max[0],
                 m_Max[1], m_Max[2]);
    const unsigned cx = m_Dim[0] - 1, cy = m_Dim[1] - 1, cz = m_Dim[2] - 1;
    const unsigned ncells = cx * cy * cz;
    unsigned n = 0;
    for (unsigned c = 0; c < ncells; ++c)
      n += m_SasBoundaryCells[c] ? 1 : 0;
    std::fprintf(f, "boundary %u\n", n);
    for (unsigned c = 0; c < ncells; ++c)
      if (m_SasBoundaryCells[c])
        std::fprintf(f, "%u\n", c);
    std::fprintf(f, "skin %u\n", static_cast<unsigned>(m_SkinAtomList.size()));
    for (PDBParser::Atom *a : m_SkinAtomList) {
      // The cell is the one whose centre the atom was put at: (p - origin) / span - 0.5, rounded.
      unsigned ijk[3];
      for (int k = 0; k < 3; ++k)
        ijk[k] = static_cast<unsigned>((a->m_Position[k] - m_Orig[k]) / m_Span[k]);
      std::fprintf(f, "%u %.9g %.9g %.9g\n", ijk[0] + ijk[1] * cx + ijk[2] * cx * cy,
                   a->m_Position[0], a->m_Position[1], a->m_Position[2]);
    }
    std::fclose(f);
    return true;
  }
};

PDBParser::GroupOfAtoms *load(GOALoader &loader, const char *path) {
  PDBParser::GroupOfAtoms *m = loader.loadFile(path);
  if (!m)
    std::fprintf(stderr, "skin_legacy: can't read %s\n", path);
  return m;
}

} // namespace

int main(int argc, char **argv) {
  const std::string mode = argc > 1 ? argv[1] : "";
  GOALoader loader;
  if (mode == "mesh" && argc == 8) {
    PDBParser::GroupOfAtoms *m = load(loader, argv[2]);
    if (!m)
      return 1;
    SkinGenerator gen(m, argv[3], std::atof(argv[4]), std::atof(argv[5]), std::atof(argv[6]),
                      PDBParser::GroupOfAtoms::VDW_RADIUS);
    if (!gen.populate(std::string(argv[7]))) {
      std::fprintf(stderr, "skin_legacy: SkinGenerator::populate failed\n");
      return 1;
    }
    std::printf("%s + %s: %s\n", argv[2], argv[3], argv[7]);
    return 0;
  }
  if (mode == "grid" && argc == 9) {
    PDBParser::GroupOfAtoms *m = load(loader, argv[2]);
    if (!m)
      return 1;
    texmol_goldens_skin_generator().seed(static_cast<std::uint32_t>(std::atoi(argv[7])));
    populator pop(m, std::atoi(argv[3]), std::atoi(argv[4]), std::atoi(argv[5]),
                  std::atof(argv[6]));
    if (!pop.write(argv[8])) {
      std::fprintf(stderr, "skin_legacy: AtomPopulator found no skin, or can't write %s\n",
                   argv[8]);
      return 1;
    }
    std::printf("%s (%s x %s x %s, probe %s, seed %s): %s\n", argv[2], argv[3], argv[4], argv[5],
                argv[6], argv[7], argv[8]);
    return 0;
  }
  std::fprintf(stderr,
               "usage: skin_legacy mesh <in.pqr> <surface.rawn> <probe> <band> <clash> <out.xyz>\n"
               "       skin_legacy grid <in.pqr> <nx> <ny> <nz> <probe> <seed> <out.txt>\n");
  return 2;
}

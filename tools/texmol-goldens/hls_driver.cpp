// hls_legacy: TexMol's PDB parser and HLevelSet (src/HLevelSet/HLevelSet_SES.cpp), as they are at
// the pinned sha, on one PDB file: the higher-order level set surface TexMol computed for a
// molecule (getHigherOrderLevelSetSurface, as MainWindow.cpp:1969 calls it), for cvc::hls_surface's
// atoms A/B.
//
//   hls_legacy <in.pdb> <dim> <iterations> <weight> <out prefix>
//
// writes <prefix>.f32 (the level-set function, float32 little-endian, x fastest), <prefix>.grid.txt
// (dims, then the box's min and max, %.9g) and <prefix>.atoms.txt (the atoms the method read, in
// its order: x y z radius, %.9g). make_goldens.py runs it in a scratch directory and records any
// file it leaves there (this copy no longer calls the re-initialisation that wrote output.txt and
// outputzq.txt).

#include <HLevelSet/HLevelSet.h>
#include <PDBParser/Atom.h>
#include <PDBParser/parserPDBtoGOA.h>
#include <SimpleVolumeData/SimpleVolumeData.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

int main(int argc, char **argv) {
  if (argc != 6) {
    std::fprintf(stderr, "usage: hls_legacy <in.pdb> <dim> <iterations> <weight> <out prefix>\n");
    return 2;
  }
  const std::string in = argv[1], prefix = argv[5];
  const int dim = std::atoi(argv[2]), iterations = std::atoi(argv[3]);
  const double weight = std::atof(argv[4]);

  PDBParser::parserPDBtoGOA parser;
  PDBParser::GroupOfAtoms *molecule = parser.parsePDBModels(in.c_str());
  if (!molecule) {
    std::fprintf(stderr, "hls_legacy: can't parse %s\n", in.c_str());
    return 1;
  }

  // The atoms as getHigherOrderLevelSetSurface reads them (it calls this, then each atom's
  // getRadius()).
  HLevelSet hls;
  std::vector<PDBParser::Atom *> atoms;
  float lo[3], hi[3];
  if (!hls.getAtomListAndExtent(molecule, atoms, lo, hi)) {
    std::fprintf(stderr, "hls_legacy: no atoms in %s\n", in.c_str());
    return 1;
  }
  FILE *a = std::fopen((prefix + ".atoms.txt").c_str(), "wb"); // LF on every platform
  if (!a)
    return 1;
  for (PDBParser::Atom *atom : atoms)
    if (atom)
      std::fprintf(a, "%.9g %.9g %.9g %.9g\n", atom->m_Position[0], atom->m_Position[1],
                   atom->m_Position[2], atom->getRadius());
  std::fclose(a);

  unsigned int dims[3] = {unsigned(dim), unsigned(dim), unsigned(dim)};
  SimpleVolumeData *vol = hls.getHigherOrderLevelSetSurface(molecule, dims, iterations, weight);
  if (!vol) {
    std::fprintf(stderr, "hls_legacy: getHigherOrderLevelSetSurface failed\n");
    return 1;
  }
  const int nx = int(vol->getWidth()), ny = int(vol->getHeight()), nz = int(vol->getDepth());
  const std::size_t n = std::size_t(nx) * std::size_t(ny) * std::size_t(nz);
  const float *field = static_cast<const float *>(vol->getData(0));
  FILE *f = std::fopen((prefix + ".f32").c_str(), "wb");
  if (!f || std::fwrite(field, sizeof(float), n, f) != n)
    return 1;
  std::fclose(f);
  FILE *g = std::fopen((prefix + ".grid.txt").c_str(), "wb");
  if (!g)
    return 1;
  std::fprintf(g, "%d %d %d\n%.9g %.9g %.9g\n%.9g %.9g %.9g\n", nx, ny, nz, vol->getMinX(),
               vol->getMinY(), vol->getMinZ(), vol->getMaxX(), vol->getMaxY(), vol->getMaxZ());
  std::fclose(g);
  std::printf("%s: %zu atoms, %dx%dx%d, %d iterations, weight %g\n", in.c_str(), atoms.size(), nx,
              ny, nz, iterations, weight);
  return 0;
}

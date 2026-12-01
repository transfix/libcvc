// ses_legacy: TexMol's PDB parser and SkinRegion2 (with SphericalPatch), as they are at the pinned
// sha, on one PDB file: the solvent-excluded surface's distance field TexMol's "adaptive grid"
// molecular surface isocontoured (SurfaceDialog, MolecularSurface::getMolecularSurface), with van
// der Waals radii and no colour.
//
//   ses_legacy <in.pdb> <dim> <probe radius> <depth> <out prefix>
//
// writes <prefix>.f32 (the field, float32 little-endian, x fastest) and <prefix>.grid.txt (dims,
// then the box's min and max, %.9g). SkinRegion2 flattens the molecule itself (FlattenGOA), so its
// atoms are in TexMol's tree order.

#include <Blurmaps/SkinRegion2.h>
#include <PDBParser/parserPDBtoGOA.h>
#include <SimpleVolumeData/SimpleVolumeData.h>
#include <cstdio>
#include <cstdlib>
#include <string>

int main(int argc, char **argv) {
  if (argc != 6) {
    std::fprintf(stderr, "usage: ses_legacy <in.pdb> <dim> <probe radius> <depth> <out prefix>\n");
    return 2;
  }
  const std::string in = argv[1], prefix = argv[5];
  const int dim = std::atoi(argv[2]), depth = std::atoi(argv[4]);
  const double probe = std::atof(argv[3]);

  PDBParser::parserPDBtoGOA parser;
  PDBParser::GroupOfAtoms *molecule = parser.parsePDBModels(in.c_str());
  if (!molecule) {
    std::fprintf(stderr, "ses_legacy: can't parse %s\n", in.c_str());
    return 1;
  }
  SimpleVolumeData *vol = new SimpleVolumeData(dim, dim, dim);
  SkinRegion2 skin;
  if (!skin.getSkinRegion(molecule, dim, dim, dim, probe, PDBParser::GroupOfAtoms::VDW_RADIUS, vol,
                          depth)) {
    std::fprintf(stderr, "ses_legacy: getSkinRegion failed\n");
    return 1;
  }
  const std::size_t n = static_cast<std::size_t>(dim) * dim * dim;
  const float *field = static_cast<const float *>(vol->getData(0));
  FILE *f = std::fopen((prefix + ".f32").c_str(), "wb");
  if (!f || std::fwrite(field, sizeof(float), n, f) != n)
    return 1;
  std::fclose(f);
  FILE *g = std::fopen((prefix + ".grid.txt").c_str(), "w");
  if (!g)
    return 1;
  std::fprintf(g, "%d %d %d\n%.9g %.9g %.9g\n%.9g %.9g %.9g\n", dim, dim, dim, vol->getMinX(),
               vol->getMinY(), vol->getMinZ(), vol->getMaxX(), vol->getMaxY(), vol->getMaxZ());
  std::fclose(g);
  std::printf("%s: %dx%dx%d, probe %g, depth %d\n", in.c_str(), dim, dim, dim, probe, depth);
  return 0;
}

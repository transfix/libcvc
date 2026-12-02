// blur_legacy: TexMol's PDB parser and GOABlur, as they are at the pinned sha, on one molecule.
// It stands in for BlurMapsDataManager::getBlurredVolume (the resolution entry), which the real
// BlurMapsDataManager.cpp can't be built without the rest of TexMol: it parses the file
// (parserPDBtoGOA::parsePDBModels), flattens it (FlattenGOA), makes the grid's dims from the
// resolution as getBlurredVolume does (dim = (max - min) / resolution + 3, the box from
// getBoundingBox), and calls GOABlur::generateBlurmap with van der Waals radii.
//
//   blur_legacy <in.pdb|in.pqr> <resolution> <blobbiness> <out prefix> [function] [options]
//
//   function   electron (the default), atom_hydro, residue_hydro or charge: GOABlur's
//              ELECTRON_DENSITY, PER_ATOM_HYDROPHOBICITY, PER_RESIDUE_HYDROPHOBICITY and
//              ELECTROSTATIC_POTENTIAL
//   --box x0 y0 z0 x1 y1 z1
//              generateBlurmap's overload with bbmin and bbmax: the grid's box, its dims from the
//              resolution over it
//   --colors   (a PQR only) colour atom i, in file order, (67 i + 13, 131 i + 7, 29 i + 101) mod
//              256, alpha 255, and blur with colour; writes <prefix>.rgb
//
// A PQR file is read here, as TexMol's GOAFileTypes would hold it: each atom made with its radius
// and charge set (so off the residue-atom table: no hydrophobicity), in file order, and blurred by
// GOABlur::generateBlurmap2, which takes the atoms as they are.
//
// Writes <prefix>.f32 (the density, float32 little-endian, x fastest), <prefix>.atoms.txt (the
// atoms in the order blurred: x y z radius, %.9g), <prefix>.grid.txt (dims, then the box's min and
// max, %.9g) and, with --colors, <prefix>.rgb (red, green, blue a byte each per grid point, x
// fastest).

#include <Blurmaps/GOABlur.h>
#include <PDBParser/Atom.h>
#include <PDBParser/FlattenGOA.h>
#include <PDBParser/parserPDBtoGOA.h>
#include <SimpleVolumeData/SimpleVolumeData.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

bool ends_with(const std::string &s, const char *tail) {
  const std::size_t n = std::strlen(tail);
  return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

// PDB2PQR's ATOM and HETATM lines: fields by whitespace, x y z charge radius last.
std::vector<PDBParser::Atom *> read_pqr(const std::string &path) {
  std::vector<PDBParser::Atom *> atoms;
  std::ifstream in(path);
  std::string line;
  while (std::getline(in, line)) {
    if (line.compare(0, 4, "ATOM") != 0 && line.compare(0, 6, "HETATM") != 0)
      continue;
    std::istringstream ss(line);
    std::vector<std::string> t;
    std::string w;
    while (ss >> w)
      t.push_back(w);
    if (t.size() < 10)
      continue;
    const std::size_t k = t.size();
    PDBParser::Atom *a = new PDBParser::Atom();
    a->setAtomNum(std::atoi(t[1].c_str()));
    a->setPosition(static_cast<float>(std::atof(t[k - 5].c_str())),
                   static_cast<float>(std::atof(t[k - 4].c_str())),
                   static_cast<float>(std::atof(t[k - 3].c_str())));
    // GroupOfAtoms::addAtom's order for an atom off the table: the radius, then the charge.
    a->setRadius(static_cast<float>(std::atof(t[k - 1].c_str())));
    a->setCharge(static_cast<float>(std::atof(t[k - 2].c_str())));
    atoms.push_back(a);
  }
  return atoms;
}

bool write_all(const std::string &path, const void *data, std::size_t bytes) {
  FILE *f = std::fopen(path.c_str(), "wb");
  if (!f)
    return false;
  const bool ok = std::fwrite(data, 1, bytes, f) == bytes;
  return std::fclose(f) == 0 && ok;
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 5) {
    std::fprintf(stderr, "usage: blur_legacy <in.pdb|in.pqr> <resolution> <blobbiness> "
                         "<out prefix> [electron|atom_hydro|residue_hydro|charge] "
                         "[--box x0 y0 z0 x1 y1 z1] [--colors]\n");
    return 2;
  }
  const std::string in = argv[1], prefix = argv[4];
  const double resolution = std::atof(argv[2]), blob = std::atof(argv[3]);
  PDBParser::GroupOfAtoms::FUNCTIONS function = PDBParser::GroupOfAtoms::ELECTRON_DENSITY;
  bool has_box = false, colors = false;
  float bbmin[3] = {0, 0, 0}, bbmax[3] = {0, 0, 0};
  for (int i = 5; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "electron")
      function = PDBParser::GroupOfAtoms::ELECTRON_DENSITY;
    else if (a == "atom_hydro")
      function = PDBParser::GroupOfAtoms::PER_ATOM_HYDROPHOBICITY;
    else if (a == "residue_hydro")
      function = PDBParser::GroupOfAtoms::PER_RESIDUE_HYDROPHOBICITY;
    else if (a == "charge")
      function = PDBParser::GroupOfAtoms::ELECTROSTATIC_POTENTIAL;
    else if (a == "--colors")
      colors = true;
    else if (a == "--box" && i + 6 < argc) {
      for (int j = 0; j < 3; ++j)
        bbmin[j] = static_cast<float>(std::atof(argv[++i]));
      for (int j = 0; j < 3; ++j)
        bbmax[j] = static_cast<float>(std::atof(argv[++i]));
      has_box = true;
    } else {
      std::fprintf(stderr, "blur_legacy: what is '%s'?\n", a.c_str());
      return 2;
    }
  }
  const bool pqr = ends_with(in, ".pqr");
  if (colors && !pqr) {
    std::fprintf(stderr, "blur_legacy: --colors needs a PQR file (atoms in file order)\n");
    return 2;
  }

  const PDBParser::GroupOfAtoms::RADIUS_TYPE radiusType = PDBParser::GroupOfAtoms::VDW_RADIUS;
  PDBParser::GroupOfAtoms *molecule = 0;
  std::vector<PDBParser::Atom *> atomList;
  if (pqr) {
    atomList = read_pqr(in);
    if (atomList.empty()) {
      std::fprintf(stderr, "blur_legacy: no atoms in %s\n", in.c_str());
      return 1;
    }
    for (std::size_t i = 0; colors && i < atomList.size(); ++i) {
      const unsigned r = (67 * i + 13) & 255, g = (131 * i + 7) & 255, b = (29 * i + 101) & 255;
      atomList[i]->m_UserDefinedColor = (r << 24) | (g << 16) | (b << 8) | 0xffu;
    }
  } else {
    PDBParser::parserPDBtoGOA parser;
    molecule = parser.parsePDBModels(in.c_str());
    if (!molecule) {
      std::fprintf(stderr, "blur_legacy: can't parse %s\n", in.c_str());
      return 1;
    }
    // getBlurredVolume's grid (BlurMapsDataManager.cpp), with the radius type and the flattening
    // generateBlurmap uses below.
    PDBParser::CollectionData *collectionData = 0;
    if (molecule->type == PDBParser::COLLECTION_TYPE)
      collectionData = molecule->m_CollectionData;
    FlattenGOA(molecule, atomList, collectionData, 0, 0, 0, radiusType, 0, false);
  }
  float min[3] = {0, 0, 0}, max[3] = {0, 0, 0};
  if (has_box) {
    for (int j = 0; j < 3; ++j) {
      min[j] = bbmin[j];
      max[j] = bbmax[j];
    }
  } else {
    BlurMapsDataManager::getBoundingBox(atomList, min, max, radiusType, 0, blob);
  }
  const int dim1 = (max[0] - min[0]) / resolution + 3;
  const int dim2 = (max[1] - min[1]) / resolution + 3;
  const int dim3 = (max[2] - min[2]) / resolution + 3;

  SimpleVolumeData *vol = new SimpleVolumeData(dim1, dim2, dim3);
  GOABlur blur;
  blur.setBlobbyness(blob);
  bool ok = false;
  if (pqr)
    ok = blur.generateBlurmap2(atomList, vol, function, 0, colors, PDBParser::GroupOfAtoms::ATOM,
                               radiusType, 0);
  else if (has_box)
    ok = blur.generateBlurmap(molecule, vol, bbmin, bbmax, function, 0, false,
                              PDBParser::GroupOfAtoms::ATOM, radiusType, 0);
  else
    ok = blur.generateBlurmap(molecule, vol, function, 0, false, PDBParser::GroupOfAtoms::ATOM,
                              radiusType, 0);
  if (!ok) {
    std::fprintf(stderr, "blur_legacy: generateBlurmap failed\n");
    return 1;
  }

  // With colour the density is the fourth variable, after red, green and blue.
  const std::size_t n = static_cast<std::size_t>(dim1) * dim2 * dim3;
  const float *dens = static_cast<const float *>(vol->getData(colors ? 3 : 0));
  if (!write_all(prefix + ".f32", dens, n * sizeof(float)))
    return 1;
  if (colors) {
    std::vector<unsigned char> rgb(3 * n);
    for (int c = 0; c < 3; ++c) {
      const unsigned char *ch = static_cast<const unsigned char *>(vol->getData(c));
      for (std::size_t i = 0; i < n; ++i)
        rgb[3 * i + c] = ch[i];
    }
    if (!write_all(prefix + ".rgb", rgb.data(), rgb.size()))
      return 1;
  }

  FILE *a = std::fopen((prefix + ".atoms.txt").c_str(), "w");
  if (!a)
    return 1;
  for (PDBParser::Atom *at : atomList)
    std::fprintf(a, "%.9g %.9g %.9g %.9g\n", at->m_Position[0], at->m_Position[1],
                 at->m_Position[2], at->getRadius(radiusType));
  std::fclose(a);

  FILE *g = std::fopen((prefix + ".grid.txt").c_str(), "w");
  if (!g)
    return 1;
  std::fprintf(g, "%d %d %d\n%.9g %.9g %.9g\n%.9g %.9g %.9g\n", dim1, dim2, dim3, vol->getMinX(),
               vol->getMinY(), vol->getMinZ(), vol->getMaxX(), vol->getMaxY(), vol->getMaxZ());
  std::fclose(g);
  std::printf("%s: %zu atoms, %dx%dx%d\n", in.c_str(), atomList.size(), dim1, dim2, dim3);
  return 0;
}

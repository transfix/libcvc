// Stands in for TexMol's Blurmaps/MolecularSurface.h, which Pocket/Pocket.h includes: the real one
// opens AtomPopulator, SkinRegion2, BlurMapsDataManager and CollectionData, most of Blurmaps, for a
// surface `pocket_legacy` does not ask for. It gives Pocket the Geometry overload of
// constructPockets, whose surface comes from a file; the GroupOfAtoms overload, which calls
// getMolecularSurface, is compiled and never run (pocket_driver.cpp defines the two functions so it
// links, each of them stopping the program if it is ever reached).
#ifndef TEXMOL_GOLDENS_MOLECULAR_SURFACE_H
#define TEXMOL_GOLDENS_MOLECULAR_SURFACE_H

class Geometry;
namespace PDBParser {
class GroupOfAtoms;
}

class MolecularSurface {
public:
  static Geometry *getMolecularSurface(PDBParser::GroupOfAtoms *molecule, int size);
  static Geometry *getMolecularSurface(PDBParser::GroupOfAtoms *molecule, int size,
                                       double enlargedRadius);
};

#endif

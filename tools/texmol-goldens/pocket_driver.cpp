// pocket_legacy: TexMol's Pocket (src/Pocket/Pocket.cpp), as it is at the pinned sha, on one
// surface: the pockets TexMol found by morphological closing, for cvc::mol::pockets' A/B.
//
//   pocket_legacy <in.raw> <dim> <distance> <out prefix>
//
// `in.raw` is a triangle mesh in TexMol's own .raw text format (vertices and triangles), the
// surface to close -- what MainWindow.cpp:1770 got from the molecule's blurred density, here given
// to the Geometry overload of constructPockets so nothing of Blurmaps is in the way. `dim` is the
// grid points a side (TexMol's GUI used 129, its -pocket batch call takes it) and `distance` the
// closing's radius (the GUI's 40, `MainWindow.cpp:1772`).
//
// Pocket itself writes the files it works through, in the directory it runs in: <prefix>_ms.raw
// (the surface it was given), <prefix>_ms.rawiv (V1, the surface's distance field),
// <prefix>_shell.raw (V1's isosurface at `distance`: the dilation's edge), v2.rawiv (the shell's
// field on V1's grid), <prefix>_pks.rawiv (min(V1, V2 - distance), what it contours) and
// <prefix>_pks.raw (the pockets at 1.5 of that). This driver adds, in the shape the other goldens
// have: <prefix>.f32 (the pocket field, float32 little-endian, x fastest), <prefix>.v1.f32 (V1),
// <prefix>.grid.txt (dims, then the box's min and max, %.9g) and <prefix>.counts.txt (the shell's
// and the pockets' vertex and triangle counts). make_goldens.py runs it in a scratch directory and
// records what it leaves there.
//
// Nothing here draws: Contouring and Geometry are compiled against shim/Utility/glUtility.h, whose
// gl* functions do nothing, so the golden runner needs no OpenGL.

#include <Blurmaps/MolecularSurface.h>
#include <Geometry/Geometry.h>
#include <GeometryFileTypes/GeometryLoader.h>
#include <Pocket/Pocket.h>
#include <SimpleVolumeData/SimpleVolumeData.h>
#include <VolumeFileTypes/VolumeLoader.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

// A SimpleVolumeData's first variable as float32, in x-fastest order, beside its grid.
bool write_field(SimpleVolumeData *v, const std::string &f32, const std::string &grid) {
  if (!v || !v->getData(0))
    return false;
  const int nx = int(v->getWidth()), ny = int(v->getHeight()), nz = int(v->getDepth());
  const std::size_t n = std::size_t(nx) * std::size_t(ny) * std::size_t(nz);
  std::vector<float> out(n, 0.0f);
  for (std::size_t i = 0; i < n; ++i)
    out[i] = float(v->getValueAt(0, (unsigned int)i));
  FILE *f = std::fopen(f32.c_str(), "wb");
  if (!f || std::fwrite(out.data(), sizeof(float), n, f) != n)
    return false;
  std::fclose(f);
  if (grid.empty())
    return true;
  FILE *g = std::fopen(grid.c_str(), "wb"); // LF on every platform
  if (!g)
    return false;
  std::fprintf(g, "%d %d %d\n%.9g %.9g %.9g\n%.9g %.9g %.9g\n", nx, ny, nz, v->getMinX(),
               v->getMinY(), v->getMinZ(), v->getMaxX(), v->getMaxY(), v->getMaxZ());
  std::fclose(g);
  return true;
}

} // namespace

// Pocket.cpp's other constructPockets -- the one that takes a molecule and surfaces it itself --
// calls these, and is compiled whether or not it is called. The real ones are most of Blurmaps
// (shim-gl/Blurmaps/MolecularSurface.h says so); this driver closes a surface read from a file, so
// they are here to link and stop the program if that overload is ever reached.
Geometry *MolecularSurface::getMolecularSurface(PDBParser::GroupOfAtoms *, int) {
  std::fprintf(stderr, "pocket_legacy: MolecularSurface is not in this build\n");
  std::abort();
}

Geometry *MolecularSurface::getMolecularSurface(PDBParser::GroupOfAtoms *, int, double) {
  std::fprintf(stderr, "pocket_legacy: MolecularSurface is not in this build\n");
  std::abort();
}

int main(int argc, char **argv) {
  if (argc != 5) {
    std::fprintf(stderr, "usage: pocket_legacy <in.raw> <dim> <distance> <out prefix>\n");
    return 2;
  }
  const std::string in = argv[1], prefix = argv[4];
  const int dim = std::atoi(argv[2]);
  const float distance = float(std::atof(argv[3]));
  if (dim < 2) {
    std::fprintf(stderr, "pocket_legacy: dim %d makes no grid\n", dim);
    return 2;
  }

  Geometry *surface = GeometryLoader().loadFile(in);
  if (!surface) {
    std::fprintf(stderr, "pocket_legacy: can't read %s\n", in.c_str());
    return 1;
  }
  const int surf_verts = surface->m_NumTriVerts, surf_tris = surface->m_NumTris;

  // TexMol's chain, start to end. It takes the geometry over (it deletes it) and leaves its files
  // beside this prefix.
  Geometry *pockets = 0;
  Pocket().constructPockets(surface, prefix, distance, &pockets, dim);
  if (!pockets) {
    std::fprintf(stderr, "pocket_legacy: constructPockets gave no geometry\n");
    return 1;
  }

  SimpleVolumeData *field = VolumeLoader().loadFile(prefix + "_pks.rawiv");
  SimpleVolumeData *v1 = VolumeLoader().loadFile(prefix + "_ms.rawiv");
  if (!field || !v1) {
    std::fprintf(stderr, "pocket_legacy: Pocket left no fields to read back\n");
    return 1;
  }
  if (!write_field(field, prefix + ".f32", prefix + ".grid.txt")) {
    std::fprintf(stderr, "pocket_legacy: can't write the pocket field\n");
    return 1;
  }
  if (!write_field(v1, prefix + ".v1.f32", std::string())) {
    std::fprintf(stderr, "pocket_legacy: can't write V1\n");
    return 1;
  }

  Geometry *shell = GeometryLoader().loadFile(prefix + "_shell.raw");
  FILE *c = std::fopen((prefix + ".counts.txt").c_str(), "wb");
  if (!c)
    return 1;
  std::fprintf(c, "surface %d %d\nshell %d %d\npockets %d %d\n", surf_verts, surf_tris,
               shell ? shell->m_NumTriVerts : -1, shell ? shell->m_NumTris : -1,
               pockets->m_NumTriVerts, pockets->m_NumTris);
  std::fclose(c);

  std::printf("%s: %d triangles in, %dx%dx%d, distance %g -> shell %d, pockets %d triangles\n",
              in.c_str(), surf_tris, int(field->getWidth()), int(field->getHeight()),
              int(field->getDepth()), double(distance), shell ? shell->m_NumTris : -1,
              pockets->m_NumTris);
  return 0;
}

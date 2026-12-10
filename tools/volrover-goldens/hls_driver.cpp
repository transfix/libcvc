// hls_legacy: volrover's HLevelSet (src/HLevelSet/HLevelSet_Recon2.cpp), as it is at the pinned
// sha, on one point cloud: the points method VolumeRover2's Tools > HLS Surface ran
// (getHigherOrderLevelSetSurface_Xu_Li, CVCMainWindow.cpp:2041-2043), or MMHLS's
// (getHigherOrderLevelSetSurface_Xu_Li_N, on a given box and dims), for cvc::hls_surface's A/B.
//
//   hls_legacy <points.xyz> dialog <iterations> <edge length> <max dim> <out prefix>
//   hls_legacy <points.xyz> multi_domain <iterations> <edge length> <minx> <miny> <minz>
//              <maxx> <maxy> <maxz> <nx> <ny> <nz> <out prefix>
//
// points.xyz holds "x y z" a line. Writes <prefix>.f32 (the volume, float32 little-endian, x
// fastest) and <prefix>.grid.txt (dims, then the box's min and max, then for multi_domain the
// isovalue the method returned; %.9g).
//
// Every heap block is zero-filled and four times its size, for two legacy overruns:
//   - InitialData_Scatter keeps its list of shell voxels (three floats a voxel) in the output
//   array,
//     which it overruns when more than a third of the grid is on the shell (the thin torus case
//     crashed the unpadded legacy); the port keeps its own list. Three floats a voxel fit in four;
//   - where the grid's x and z sizes differ, the spline prefilter
//     (ConvertToInterpolationCoefficients_3D) reads up to five strides past its grid, which the
//     port (with volrover_quirks) counts as adding nothing. It reads dfang, which nothing writes
//     past, so that padding stays zero.

#include <HLevelSet/HLevelSet.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <new>
#include <string>
#include <vector>

void *operator new(std::size_t n) {
  if (void *p = std::calloc(4 * n + 64, 1))
    return p;
  throw std::bad_alloc();
}
void *operator new[](std::size_t n) { return operator new(n); }
void operator delete(void *p) noexcept { std::free(p); }
void operator delete[](void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
void operator delete[](void *p, std::size_t) noexcept { std::free(p); }

static int usage() {
  std::fprintf(stderr,
               "usage: hls_legacy <points.xyz> dialog <iterations> <edge length> <max dim> "
               "<out prefix>\n"
               "       hls_legacy <points.xyz> multi_domain <iterations> <edge length> <minx> "
               "<miny> <minz> <maxx> <maxy> <maxz> <nx> <ny> <nz> <out prefix>\n");
  return 2;
}

int main(int argc, char **argv) {
  if (argc < 3)
    return usage();
  const std::string scheme = argv[2];
  const bool multi = scheme == "multi_domain";
  if (!(scheme == "dialog" && argc == 7) && !(multi && argc == 15))
    return usage();
  const std::string prefix = argv[argc - 1];
  const int iterations = std::atoi(argv[3]);
  const float edge = float(std::atof(argv[4]));

  std::vector<float> points;
  {
    std::ifstream in(argv[1]);
    float v;
    while (in >> v)
      points.push_back(v);
  }
  if (points.empty() || points.size() % 3) {
    std::fprintf(stderr, "hls_legacy: %s is not x y z lines\n", argv[1]);
    return 1;
  }

  unsigned int dim[3] = {0, 0, 0};
  float isovalue = 0.0f;
  boost::tuple<bool, VolMagick::Volume> result;
  if (!multi) {
    const int max_dim = std::atoi(argv[5]);
    HLevelSetNS::HLevelSet hls;
    result = hls.getHigherOrderLevelSetSurface_Xu_Li(points, dim, edge, iterations, max_dim);
  } else {
    VolMagick::BoundingBox bb(std::atof(argv[5]), std::atof(argv[6]), std::atof(argv[7]),
                              std::atof(argv[8]), std::atof(argv[9]), std::atof(argv[10]));
    for (int a = 0; a < 3; ++a)
      dim[a] = unsigned(std::atoi(argv[11 + a]));
    // _N reads its edge length and iterations from the members this constructor sets.
    HLevelSetNS::HLevelSet hls(edge, iterations, 0);
    result = hls.getHigherOrderLevelSetSurface_Xu_Li_N(points, dim, bb, isovalue);
  }
  if (!boost::get<0>(result)) {
    std::fprintf(stderr, "hls_legacy: the method failed\n");
    return 1;
  }
  const VolMagick::Volume &vol = boost::get<1>(result);
  const VolMagick::Dimension &d = vol.dimension();
  const VolMagick::BoundingBox &b = vol.boundingBox();
  const std::vector<float> &field = vol.data();
  FILE *f = std::fopen((prefix + ".f32").c_str(), "wb");
  if (!f || std::fwrite(field.data(), sizeof(float), field.size(), f) != field.size())
    return 1;
  std::fclose(f);
  FILE *g = std::fopen((prefix + ".grid.txt").c_str(), "wb"); // LF on every platform
  if (!g)
    return 1;
  std::fprintf(g, "%d %d %d\n%.9g %.9g %.9g\n%.9g %.9g %.9g\n", int(d.xdim), int(d.ydim),
               int(d.zdim), b.minx, b.miny, b.minz, b.maxx, b.maxy, b.maxz);
  if (multi)
    std::fprintf(g, "%.9g\n", isovalue);
  std::fclose(g);
  std::printf("%s: %s, %d iterations, %dx%dx%d\n", argv[1], scheme.c_str(), iterations, int(d.xdim),
              int(d.ydim), int(d.zdim));
  return 0;
}

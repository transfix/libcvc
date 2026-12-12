// The piece of legacy VolMagick that legacy HLevelSet (src/HLevelSet/HLevelSet_Recon2.cpp) uses: a
// float Volume it fills a voxel at a time and returns, with its Dimension and BoundingBox. The real
// VolMagick (transfix/volrover src/VolMagick) needs volrover's whole CVC core library to build.
// Only hls_legacy includes this directory (CMakeLists.txt); shim/VolMagick/VolMagick.h is the other
// targets'. Part of tools/volrover-goldens: never built into libcvc.

#ifndef VOLROVER_GOLDENS_SHIM_HLS_VOLMAGICK_H
#define VOLROVER_GOLDENS_SHIM_HLS_VOLMAGICK_H

// <cmath>, as the real VolMagick includes it: HLevelSet's Misc.h includes it too, so the float
// overloads of sqrt, exp and pow are the ones the legacy calls either way.
#include <cmath>
#include <cstddef>
#include <cstdint>
// HLevelSet_Recon2.cpp calls memcpy without including <cstring>, relying on its headers to bring
// it in: MSVC's <string> does, libstdc++'s does not.
#include <cstring>
#include <string>
#include <vector>

namespace VolMagick {

typedef std::uint64_t uint64;

enum VoxelType { UChar, UShort, UInt, Float, Double, UInt64 };

struct Dimension {
  Dimension(uint64 x = 0, uint64 y = 0, uint64 z = 0) : xdim(x), ydim(y), zdim(z) {}
  uint64 xdim, ydim, zdim;
};

struct BoundingBox {
  BoundingBox(double x0 = 0, double y0 = 0, double z0 = 0, double x1 = 0, double y1 = 0,
              double z1 = 0)
      : minx(x0), miny(y0), minz(z0), maxx(x1), maxy(y1), maxz(z1) {}
  double minx, miny, minz, maxx, maxy, maxz;
};

// Float voxels only (HLevelSet sets Float before it writes one), x fastest.
class Volume {
public:
  void voxelType(VoxelType) {}
  void dimension(const Dimension &d) {
    _dim = d;
    _data.assign(std::size_t(d.xdim * d.ydim * d.zdim), 0.0f);
  }
  const Dimension &dimension() const { return _dim; }
  void boundingBox(const BoundingBox &b) { _box = b; }
  const BoundingBox &boundingBox() const { return _box; }
  void operator()(uint64 i, uint64 j, uint64 k, double v) {
    _data[std::size_t((k * _dim.ydim + j) * _dim.xdim + i)] = float(v);
  }
  void desc(const std::string &d) { _desc = d; }
  const std::vector<float> &data() const { return _data; }

private:
  Dimension _dim;
  BoundingBox _box;
  std::vector<float> _data;
  std::string _desc;
};

} // namespace VolMagick

#endif

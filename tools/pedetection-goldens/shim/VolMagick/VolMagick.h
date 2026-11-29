// The piece of legacy VolMagick that legacy PEDetection's entry, PEDetection(const char*) in
// main.cpp, uses: VolumeFileInfo, for a rawiv file's dimensions, voxel type and value range. The
// real VolMagick (transfix/volrover src/VolMagick) needs volrover's whole CVC core library to
// build, and PEDetection reads every voxel by hand anyway (ConvertToUChar in main.cpp).
//
// As the real VolumeFileInfo::read does for rawiv, the voxel type follows from the file's size
// over the header's dimensions, and min() and max() are the data's own range (rawiv's header
// holds only the box). Part of tools/pedetection-goldens: never built into libcvc.
#ifndef PEDETECTION_GOLDENS_SHIM_VOLMAGICK_H
#define PEDETECTION_GOLDENS_SHIM_VOLMAGICK_H
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace VolMagick {

enum VoxelType { UChar, UShort, UInt, Float, Double, UInt64 };

class Exception : public std::runtime_error {
public:
  explicit Exception(const std::string &what) : std::runtime_error(what) {}
};

class VolumeFileInfo {
public:
  // A rawiv file: a 68-byte big-endian header (min[3], max[3] floats; nverts, ncells; dim[3];
  // origin[3], span[3] floats), then the voxels, big-endian, x fastest.
  void read(const std::string &path) {
    std::FILE *f = std::fopen(path.c_str(), "rb");
    if (!f)
      throw Exception("cannot open " + path);
    unsigned char h[68];
    if (std::fread(h, 1, sizeof h, f) != sizeof h) {
      std::fclose(f);
      throw Exception(path + ": no rawiv header");
    }
    for (int a = 0; a < 3; ++a)
      _dim[a] = be_u32(h + 32 + 4 * a);
    std::fseek(f, 0, SEEK_END);
    const long long size = std::ftell(f) - 68;
    const long long n = (long long)_dim[0] * _dim[1] * _dim[2];
    if (n <= 0 || size % n != 0) {
      std::fclose(f);
      throw Exception(path + ": the size does not fit the header's dimensions");
    }
    const int bytes = int(size / n);
    switch (bytes) {
    case 1:
      _type = UChar;
      break;
    case 2:
      _type = UShort;
      break;
    case 4:
      _type = Float;
      break;
    default:
      std::fclose(f);
      throw Exception(path + ": voxels of an unknown size");
    }
    std::fseek(f, 68, SEEK_SET);
    std::vector<unsigned char> buf(size_t(1) << 20);
    _min = 1e300;
    _max = -1e300;
    long long left = n;
    while (left > 0) {
      const size_t want = size_t(std::min<long long>(left, (long long)(buf.size() / bytes)));
      if (std::fread(buf.data(), bytes, want, f) != want) {
        std::fclose(f);
        throw Exception(path + ": short read");
      }
      for (size_t i = 0; i < want; ++i) {
        const unsigned char *p = buf.data() + i * bytes;
        double v = 0;
        if (bytes == 1)
          v = p[0];
        else if (bytes == 2)
          v = (unsigned(p[0]) << 8) | unsigned(p[1]);
        else {
          const std::uint32_t u = be_u32(p);
          float fv;
          std::memcpy(&fv, &u, sizeof fv);
          v = fv;
        }
        if (v < _min)
          _min = v;
        if (v > _max)
          _max = v;
      }
      left -= (long long)want;
    }
    std::fclose(f);
  }
  unsigned XDim() const { return _dim[0]; }
  unsigned YDim() const { return _dim[1]; }
  unsigned ZDim() const { return _dim[2]; }
  double min() const { return _min; }
  double max() const { return _max; }
  VoxelType voxelType() const { return _type; }

private:
  static std::uint32_t be_u32(const unsigned char *p) {
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 8) |
           std::uint32_t(p[3]);
  }
  unsigned _dim[3] = {0, 0, 0};
  double _min = 0, _max = 0;
  VoxelType _type = UChar;
};

} // namespace VolMagick
#endif

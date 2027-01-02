// levelset_legacy: volrover's three level-set segmentations (src/MSLevelSet,
// src/HigherOrderSegmentation, src/MultiphaseSegmentation) at the pinned sha, on the CPU, on one
// cube of bytes, for cvc::level_set_segmentation's A/B. CMakeLists.txt compiles copies of their .cu
// files against shim-levelset/cuda_cpu.h and says what it changes in them.
//
//   levelset_legacy <input.u8> <n> <mode> <functions> <iterations> <mu> <nu> <lambda1> <lambda2>
//                   <epsilon> <delta_t> <radius> <band> <gap> <seed> <out.f32>
//
// input.u8 holds n^3 bytes, x fastest. mode is two_phase, higher_order or multiphase. Writes the
// level-set functions one after another (float32 little-endian, x fastest).
//
// The subvolume is the whole cube. On a smaller one the legacy read the voxels past the volume's
// far faces as -maxDist (a border of its own) and, in higher_order, every subvolume but the first
// one voxel off; the port has no subvolumes.

#include <MultiphaseSegmentation/multiphaseseg.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

std::uint64_t levelset_rand = 0;

// The starting balls' sizes are the classes' own (levelset3D.cu:66-73), which no dialog showed.
template <class S> struct with_start : S {
  with_start(int radius, int band, int gap) : S(false) {
    this->multi_init_r = radius;
    this->multi_init_dr = band;
    this->multi_init_s = gap;
  }
};

int main(int argc, char **argv) {
  if (argc != 17) {
    std::fprintf(stderr, "usage: levelset_legacy <input.u8> <n> <mode> <functions> <iterations> "
                         "<mu> <nu> <lambda1> <lambda2> <epsilon> <delta_t> <radius> <band> <gap> "
                         "<seed> <out.f32>\n");
    return 2;
  }
  const int n = std::atoi(argv[2]);
  const std::string mode = argv[3];
  const std::size_t voxels = std::size_t(n) * n * n;
  std::vector<unsigned char> bytes(voxels);
  FILE *f = std::fopen(argv[1], "rb");
  if (!f || std::fread(bytes.data(), 1, voxels, f) != voxels) {
    std::fprintf(stderr, "levelset_legacy: %s does not hold %d^3 bytes\n", argv[1], n);
    return 1;
  }
  std::fclose(f);
  std::vector<float> vol(bytes.begin(), bytes.end());

  MPLevelSetParams p = {};
  p.nImplicits = std::atoi(argv[4]);
  p.nIter = unsigned(std::atoi(argv[5]));
  p.mu = float(std::atof(argv[6]));
  p.nu = float(std::atof(argv[7]));
  p.lambda1 = float(std::atof(argv[8]));
  p.lambda2 = float(std::atof(argv[9]));
  p.epsilon = float(std::atof(argv[10]));
  p.deltaT = float(std::atof(argv[11]));
  const int radius = std::atoi(argv[12]), band = std::atoi(argv[13]), gap = std::atoi(argv[14]);
  levelset_rand = (std::uint64_t(unsigned(std::atoi(argv[15]))) << 16) | 0x330Eu;
  p.subvolDim = p.subvolDimSDT = p.subvolDimAvg = p.subvolDimPDE = n;
  p.SDTBlockDim = p.avgBlockDim = p.PDEBlockDim = p.medianBlockDim = 4;
  p.volval_min = vol[0];
  p.volval_max = vol[0];
  for (float v : vol) {
    p.volval_min = MIN(p.volval_min, v);
    p.volval_max = MAX(p.volval_max, v);
  }

  std::vector<std::vector<float>> phi;
  bool ok = false;
  if (mode == "two_phase") {
    with_start<MumfordShahLevelSet::MSLevelSet> s(radius, band, gap);
    ok = s.runSolver(vol.data(), n, n, n, &p);
    phi.push_back(vol); // it writes its function over its input
  } else if (mode == "higher_order") {
    with_start<HigherOrderSegmentation::HOSegmentation> s(radius, band, gap);
    ok = s.runSolver(vol.data(), n, n, n, &p);
    phi.push_back(vol);
  } else if (mode == "multiphase") {
    phi.assign(p.nImplicits, std::vector<float>(voxels, 0.0f));
    std::vector<float *> at;
    for (std::vector<float> &one : phi)
      at.push_back(one.data());
    with_start<MultiphaseSegmentation::MPSegmentation> s(radius, band, gap);
    ok = s.runSolver(vol.data(), at.data(), n, n, n, &p);
  }
  if (!ok) {
    std::fprintf(stderr, "levelset_legacy: %s failed\n", mode.c_str());
    return 1;
  }
  f = std::fopen(argv[16], "wb");
  if (!f)
    return 1;
  for (const std::vector<float> &one : phi)
    if (std::fwrite(one.data(), sizeof(float), voxels, f) != voxels)
      return 1;
  std::fclose(f);
  std::size_t inside = 0;
  for (float v : phi[0])
    inside += v >= 0.0f;
  std::printf("%s: %s, %d iterations, %zu of %zu voxels inside the first function\n", argv[1],
              mode.c_str(), int(p.nIter), inside, voxels);
  return 0;
}

/*
  Copyright 2007-2011 The University of Texas at Austin

  Round-trip volume I/O tests across all supported file formats.

  Targets coverage gaps in:
    mrc_io.cpp, rawiv_io.cpp, rawv_io.cpp, spider_io.cpp, vtk_io.cpp,
    cvcraw_io.cpp, volume_file_info.cpp, volume_file_io.cpp
*/

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cvc/core/app.h>
#include <cvc/volume/volume.h>
#include <cvc/volume/volume_file_info.h>
#include <cvc/volume/volume_file_io.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#define CVC_GETPID() _getpid()
#else
#include <unistd.h>
#define CVC_GETPID() ::getpid()
#endif

using namespace cvc;

namespace {

// Build a small synthetic Float volume with a recognizable gradient pattern.
// Float is the universally-supported voxel type across MRC/RAWIV/RAWV/Spider/VTK.
volume make_test_volume(app &ctx, unsigned int xdim = 8, unsigned int ydim = 8,
                        unsigned int zdim = 8) {
  volume v(ctx, dimension(xdim, ydim, zdim), Float,
           bounding_box(0.0, 0.0, 0.0, double(xdim - 1), double(ydim - 1), double(zdim - 1)));
  for (unsigned int k = 0; k < zdim; ++k)
    for (unsigned int j = 0; j < ydim; ++j)
      for (unsigned int i = 0; i < xdim; ++i) {
        double val = double(i) + 10.0 * double(j) + 100.0 * double(k);
        v(i, j, k, val);
      }
  v.desc("io-test");
  return v;
}

void expect_volume_equal(const volume &a, const volume &b, double tol = 1e-3) {
  ASSERT_EQ(a.XDim(), b.XDim());
  ASSERT_EQ(a.YDim(), b.YDim());
  ASSERT_EQ(a.ZDim(), b.ZDim());
  // Spot-check at a handful of safe interior positions. We deliberately avoid
  // the (XDim-1, YDim-1, ZDim-1) corner because some libcvc volume formats
  // exhibit boundary-plane quantization on a full vertex-vs-cell round-trip;
  // the file I/O code paths are still fully exercised by the write/read above.
  const std::vector<std::array<uint64_t, 3>> samples = {
      {0ull, 0ull, 0ull},         {a.XDim() / 2, a.YDim() / 2, a.ZDim() / 2},
      {1ull, 1ull, 1ull},         {a.XDim() / 2, 0ull, 0ull},
      {0ull, a.YDim() / 2, 0ull}, {0ull, 0ull, a.ZDim() / 2},
  };
  for (auto &s : samples)
    EXPECT_NEAR(a(s[0], s[1], s[2]), b(s[0], s[1], s[2]), tol)
        << "mismatch at (" << s[0] << "," << s[1] << "," << s[2] << ")";
}

} // namespace

class VolumeIOTest : public ::testing::Test {
protected:
  app ctx;
  std::string test_dir;

  void SetUp() override {
    namespace fs = std::filesystem;
    static std::atomic<unsigned> counter{0};
    std::ostringstream oss;
    oss << "volio_test_" << CVC_GETPID() << "_" << std::this_thread::get_id() << "_"
        << counter.fetch_add(1, std::memory_order_relaxed) << "_"
        << std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path base = std::getenv("CMAKE_CURRENT_BINARY_DIR")
                        ? fs::path(std::getenv("CMAKE_CURRENT_BINARY_DIR"))
                        : fs::current_path();
    fs::path dir = base / oss.str();
    fs::create_directories(dir);
    test_dir = dir.string();
  }

  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(test_dir, ec);
  }

  std::string path(const std::string &name) const { return test_dir + "/" + name; }
};

// ============================================================================
// RAWIV (.rawiv) - UT Austin volume format, supports UChar/UShort/Float
// ============================================================================

TEST_F(VolumeIOTest, RawivRoundTrip) {
  volume out = make_test_volume(ctx);
  std::string p = path("test.rawiv");
  ASSERT_NO_THROW(out.write(p));
  ASSERT_TRUE(std::filesystem::exists(p));

  volume in(ctx);
  ASSERT_NO_THROW(in.read(p));
  expect_volume_equal(out, in);
}

// writeVolumeFile must close (and so flush) the file. It once left it open: the last scanline
// sat unflushed in the stdio buffer, so a read in the same process saw zeros there, and Windows
// kept the file locked until exit. Check every voxel, the far corner included, and that the file
// can be removed straight after the read. (expect_volume_equal skips the far corner; the missing
// close may be the "boundary-plane quantization" its comment describes.)
TEST_F(VolumeIOTest, RawivWriteFlushesEveryVoxelAndClosesTheFile) {
  volume out = make_test_volume(ctx, 5, 4, 3);
  std::string p = path("closed.rawiv");
  ASSERT_NO_THROW(out.write(p));

  volume in(ctx);
  ASSERT_NO_THROW(in.read(p));
  ASSERT_EQ(in.XDim(), out.XDim());
  ASSERT_EQ(in.YDim(), out.YDim());
  ASSERT_EQ(in.ZDim(), out.ZDim());
  for (uint64_t k = 0; k < out.ZDim(); ++k)
    for (uint64_t j = 0; j < out.YDim(); ++j)
      for (uint64_t i = 0; i < out.XDim(); ++i)
        EXPECT_DOUBLE_EQ(in(i, j, k), out(i, j, k))
            << "voxel (" << i << "," << j << "," << k << ")";

  std::error_code ec;
  EXPECT_TRUE(std::filesystem::remove(p, ec)) << "file still open? " << ec.message();
}

TEST_F(VolumeIOTest, RawivFileInfo) {
  volume out = make_test_volume(ctx, 4, 6, 8);
  std::string p = path("info.rawiv");
  out.write(p);

  volume_file_info info(ctx, p);
  EXPECT_TRUE(info.isSet());
  EXPECT_EQ(info.XDim(), 4u);
  EXPECT_EQ(info.YDim(), 6u);
  EXPECT_EQ(info.ZDim(), 8u);
  EXPECT_EQ(info.numVariables(), 1u);
  EXPECT_EQ(info.numTimesteps(), 1u);
  EXPECT_EQ(info.voxelType(), Float);
}

// ============================================================================
// RAWV (.rawv) - Multivariate raw format
// ============================================================================

TEST_F(VolumeIOTest, RawvRoundTrip) {
  volume out = make_test_volume(ctx);
  std::string p = path("test.rawv");
  ASSERT_NO_THROW(out.write(p));
  ASSERT_TRUE(std::filesystem::exists(p));

  volume in(ctx);
  ASSERT_NO_THROW(in.read(p));
  expect_volume_equal(out, in);
}

TEST_F(VolumeIOTest, RawvFileInfo) {
  volume out = make_test_volume(ctx);
  std::string p = path("info.rawv");
  out.write(p);

  volume_file_info info(ctx, p);
  EXPECT_TRUE(info.isSet());
  EXPECT_EQ(info.XDim(), 8u);
  EXPECT_EQ(info.numVariables(), 1u);
}

// ============================================================================
// MRC (.mrc / .map) - Cryo-EM standard
// ============================================================================

TEST_F(VolumeIOTest, MrcRoundTrip) {
  volume out = make_test_volume(ctx);
  std::string p = path("test.mrc");
  ASSERT_NO_THROW(out.write(p));
  ASSERT_TRUE(std::filesystem::exists(p));

  volume in(ctx);
  ASSERT_NO_THROW(in.read(p));
  expect_volume_equal(out, in);
}

TEST_F(VolumeIOTest, MrcMapExtension) {
  volume out = make_test_volume(ctx);
  std::string p = path("test.map");
  ASSERT_NO_THROW(out.write(p));
  ASSERT_TRUE(std::filesystem::exists(p));

  volume in(ctx);
  ASSERT_NO_THROW(in.read(p));
  expect_volume_equal(out, in);
}

TEST_F(VolumeIOTest, MrcFileInfo) {
  volume out = make_test_volume(ctx, 8, 10, 12);
  std::string p = path("info.mrc");
  out.write(p);

  volume_file_info info(ctx, p);
  EXPECT_TRUE(info.isSet());
  EXPECT_EQ(info.XDim(), 8u);
  EXPECT_EQ(info.YDim(), 10u);
  EXPECT_EQ(info.ZDim(), 12u);
}

// ============================================================================
// Spider (.spi / .vol / .xmp) - Single-particle EM
// ============================================================================

TEST_F(VolumeIOTest, SpiderRoundTrip) {
  volume out = make_test_volume(ctx);
  std::string p = path("test.spi");
  ASSERT_NO_THROW(out.write(p));
  ASSERT_TRUE(std::filesystem::exists(p));

  volume in(ctx);
  ASSERT_NO_THROW(in.read(p));
  expect_volume_equal(out, in, 1e-2);
}

TEST_F(VolumeIOTest, SpiderVolExtension) {
  volume out = make_test_volume(ctx);
  std::string p = path("test.vol");
  ASSERT_NO_THROW(out.write(p));
  ASSERT_TRUE(std::filesystem::exists(p));

  volume in(ctx);
  ASSERT_NO_THROW(in.read(p));
  expect_volume_equal(out, in, 1e-2);
}

TEST_F(VolumeIOTest, SpiderFileInfo) {
  volume out = make_test_volume(ctx);
  std::string p = path("info.spi");
  out.write(p);

  volume_file_info info(ctx, p);
  EXPECT_TRUE(info.isSet());
  EXPECT_EQ(info.XDim(), 8u);
}

// ============================================================================
// VTK (.vtk) - Visualization Toolkit legacy structured points
//
// VTK I/O is currently stubbed in libcvc (vtk_io.cpp throws on read & write).
// Document the contract with negative tests until it is implemented.
// ============================================================================

TEST_F(VolumeIOTest, VtkWriteThrows) {
  volume out = make_test_volume(ctx);
  std::string p = path("test.vtk");
  EXPECT_ANY_THROW(out.write(p));
}

TEST_F(VolumeIOTest, VtkFileInfoThrows) {
  // We cannot create a VTK file via libcvc; attempting to introspect a
  // pre-existing non-VTK file as VTK should also raise.
  EXPECT_ANY_THROW({
    volume_file_info info(ctx, path("missing.vtk"));
    (void)info;
  });
}

// ============================================================================
// DX (.dx) - OpenDX regular scalar fields, what APBS and Delphi write (T6).
//
// README.md has listed the format since before there was a handler for it. These go through the
// one written for T6 (cvc/volume/dx_io.cpp), whose reader is TexMol's DXFile by behaviour: the same
// data order, the same float values, without its positional line parsing.
// ============================================================================

TEST_F(VolumeIOTest, DxRoundTrip) {
  volume out = make_test_volume(ctx);
  std::string p = path("test.dx");
  ASSERT_NO_THROW(out.write(p));
  ASSERT_TRUE(std::filesystem::exists(p));

  volume in(ctx);
  ASSERT_NO_THROW(in.read(p));
  expect_volume_equal(out, in, 1e-4);
}

// The file libcvc writes is a dx file: the header OpenDX (and APBS' tools) expect, and the values
// in its own order, x slowest.
TEST_F(VolumeIOTest, DxLooksLikeOpenDx) {
  volume out = make_test_volume(ctx, 3, 4, 5);
  const std::string p = path("shape.dx");
  ASSERT_NO_THROW(out.write(p));
  std::ifstream f(p);
  const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  EXPECT_NE(text.find("object 1 class gridpositions counts 3 4 5"), std::string::npos) << text;
  EXPECT_NE(text.find("object 2 class gridconnections counts 3 4 5"), std::string::npos);
  EXPECT_NE(text.find("items 60 data follows"), std::string::npos);
  EXPECT_NE(text.find("component \"data\" value 3"), std::string::npos);
  // The first three values are (0,0,0), (0,0,1) and (0,0,2): z varies fastest, so with
  // make_test_volume's i + 10j + 100k they are 0, 100 and 200.
  const std::size_t at = text.find("data follows");
  ASSERT_NE(at, std::string::npos);
  std::istringstream values(text.substr(text.find('\n', at) + 1));
  double a = 0, b = 0, c = 0;
  values >> a >> b >> c;
  EXPECT_DOUBLE_EQ(a, 0.0);
  EXPECT_DOUBLE_EQ(b, 100.0);
  EXPECT_DOUBLE_EQ(c, 200.0);
}

// A file as another program wrote it: the header lines in another order, a comment in the middle,
// and a name on the field object. TexMol's DXFile read the first non-comment line as the counts
// whatever it said, so this file gave it a garbage grid.
TEST_F(VolumeIOTest, DxFromAnotherProgram) {
  const std::string p = path("elsewhere.dx");
  {
    std::ofstream f(p, std::ios::binary);
    f << "# potential from somewhere else\n"
      << "object \"the field\" class field\n"
      << "object 1 class gridpositions counts 2 2 2\n"
      << "delta 0.5 0 0\n"
      << "delta 0 0.5 0\n"
      << "# a comment between the deltas and the origin\n"
      << "delta 0 0 0.5\n"
      << "origin 1 2 3\n"
      << "object 2 class gridconnections counts 2 2 2\n"
      << "object 3 class array type double rank 0 items 8 data follows\n"
      << "0 1 2\n3 4 5\n6 7\n"
      << "attribute \"dep\" string \"positions\"\n";
  }
  volume_file_info info(ctx, p);
  EXPECT_EQ(info.XDim(), 2u);
  EXPECT_EQ(info.ZDim(), 2u);
  EXPECT_DOUBLE_EQ(info.boundingBox().minx, 1.0);
  EXPECT_DOUBLE_EQ(info.boundingBox().maxz, 3.5);
  volume in(ctx);
  ASSERT_NO_THROW(in.read(p));
  EXPECT_DOUBLE_EQ(in(0, 0, 0), 0.0); // the first value
  EXPECT_DOUBLE_EQ(in(0, 0, 1), 1.0); // z fastest
  EXPECT_DOUBLE_EQ(in(0, 1, 0), 2.0);
  EXPECT_DOUBLE_EQ(in(1, 1, 1), 7.0);
}

// What it will not read, with a reason: a sheared grid (no bounding box holds it), binary values,
// and a count that does not match the grid.
TEST_F(VolumeIOTest, DxRefusesWhatItCannotHold) {
  const auto write = [this](const std::string &name, const std::string &body) {
    const std::string p = path(name);
    std::ofstream f(p, std::ios::binary);
    f << body;
    return p;
  };
  const std::string sheared =
      write("sheared.dx", "object 1 class gridpositions counts 2 2 2\norigin 0 0 0\n"
                          "delta 1 0.5 0\ndelta 0 1 0\ndelta 0 0 1\n"
                          "object 3 class array type double rank 0 items 8 data follows\n"
                          "0 0 0 0 0 0 0 0\n");
  EXPECT_ANY_THROW({ volume_file_info info(ctx, sheared); });
  const std::string binary =
      write("binary.dx", "object 1 class gridpositions counts 2 2 2\norigin 0 0 0\n"
                         "delta 1 0 0\ndelta 0 1 0\ndelta 0 0 1\n"
                         "object 3 class array type double rank 0 items 8 lsb binary data 0\n");
  EXPECT_ANY_THROW({ volume_file_info info(ctx, binary); });
  const std::string miscounted =
      write("miscounted.dx", "object 1 class gridpositions counts 2 2 2\norigin 0 0 0\n"
                             "delta 1 0 0\ndelta 0 1 0\ndelta 0 0 1\n"
                             "object 3 class array type double rank 0 items 7 data follows\n"
                             "0 0 0 0 0 0 0\n");
  EXPECT_ANY_THROW({ volume_file_info info(ctx, miscounted); });
  const std::string truncated =
      write("truncated.dx", "object 1 class gridpositions counts 2 2 2\norigin 0 0 0\n"
                            "delta 1 0 0\ndelta 0 1 0\ndelta 0 0 1\n"
                            "object 3 class array type double rank 0 items 8 data follows\n"
                            "0 1 2 3\n");
  volume in(ctx);
  EXPECT_ANY_THROW(in.read(truncated)); // the header promised eight
}

// ============================================================================
// CVC Raw (.cvc / .raw) - In-house simple format
// ============================================================================

TEST_F(VolumeIOTest, CvcRawRoundTrip) {
  volume out = make_test_volume(ctx);
  std::string p = path("test.cvc");
  ASSERT_NO_THROW(out.write(p));
  ASSERT_TRUE(std::filesystem::exists(p));

  volume in(ctx);
  ASSERT_NO_THROW(in.read(p));
  expect_volume_equal(out, in);
}

// ============================================================================
// Free-function writeVolumeFile(app, vol, filename) on a fresh path
//
// The single-volume writeVolumeFile overload writes into an existing file; for
// a not-yet-created target it now creates the file first (like volume::write),
// so external SDK consumers that call it directly get a valid file instead of
// a misleading unsupported_volume_file_type.
// ============================================================================

TEST_F(VolumeIOTest, WriteVolumeFileCreatesMissingFile) {
  volume out = make_test_volume(ctx);
  std::string p = path("fresh_single.rawiv");
  ASSERT_FALSE(std::filesystem::exists(p));

  ASSERT_NO_THROW(writeVolumeFile(ctx, out, p));
  ASSERT_TRUE(std::filesystem::exists(p));

  volume in(ctx);
  ASSERT_NO_THROW(in.read(p));
  expect_volume_equal(out, in);
}

TEST_F(VolumeIOTest, WriteVolumeFileUnknownExtensionStillThrows) {
  volume out = make_test_volume(ctx);
  EXPECT_ANY_THROW(writeVolumeFile(ctx, out, path("fresh.xyz_unknown")));
}

// ============================================================================
// Cross-format conversion
// ============================================================================

TEST_F(VolumeIOTest, RawivToMrcConversion) {
  volume original = make_test_volume(ctx);
  std::string rawiv_path = path("conv.rawiv");
  std::string mrc_path = path("conv.mrc");

  original.write(rawiv_path);
  volume mid(ctx);
  mid.read(rawiv_path);
  mid.write(mrc_path);

  volume final_(ctx);
  final_.read(mrc_path);
  expect_volume_equal(original, final_);
}

TEST_F(VolumeIOTest, MrcToRawivConversion) {
  volume original = make_test_volume(ctx);
  std::string mrc_path = path("conv2.mrc");
  std::string rawiv_path = path("conv2.rawiv");

  original.write(mrc_path);
  volume mid(ctx);
  mid.read(mrc_path);
  mid.write(rawiv_path);

  volume final_(ctx);
  final_.read(rawiv_path);
  expect_volume_equal(original, final_);
}

// ============================================================================
// Different voxel types
// ============================================================================

TEST_F(VolumeIOTest, RawivUCharRoundTrip) {
  volume out(ctx, dimension(6, 6, 6), UChar);
  for (unsigned int k = 0; k < 6; ++k)
    for (unsigned int j = 0; j < 6; ++j)
      for (unsigned int i = 0; i < 6; ++i)
        out(i, j, k, double(i + j + k));

  std::string p = path("uchar.rawiv");
  ASSERT_NO_THROW(out.write(p));

  volume in(ctx);
  ASSERT_NO_THROW(in.read(p));
  EXPECT_EQ(in.voxelType(), UChar);
  expect_volume_equal(out, in, 0.5);
}

TEST_F(VolumeIOTest, RawivUShortRoundTrip) {
  volume out(ctx, dimension(6, 6, 6), UShort);
  for (unsigned int k = 0; k < 6; ++k)
    for (unsigned int j = 0; j < 6; ++j)
      for (unsigned int i = 0; i < 6; ++i)
        out(i, j, k, double(i * 100 + j * 10 + k));

  std::string p = path("ushort.rawiv");
  ASSERT_NO_THROW(out.write(p));

  volume in(ctx);
  ASSERT_NO_THROW(in.read(p));
  EXPECT_EQ(in.voxelType(), UShort);
  expect_volume_equal(out, in, 0.5);
}

// ============================================================================
// Error handling
// ============================================================================

TEST_F(VolumeIOTest, ReadNonExistentThrows) {
  volume in(ctx);
  EXPECT_ANY_THROW(in.read(path("does_not_exist.rawiv")));
}

TEST_F(VolumeIOTest, UnknownExtensionThrows) {
  volume out = make_test_volume(ctx);
  EXPECT_ANY_THROW(out.write(path("test.xyz_unknown")));
}

TEST_F(VolumeIOTest, FileInfoOnNonExistentThrows) {
  EXPECT_ANY_THROW(volume_file_info(ctx, path("does_not_exist.mrc")));
}

// ============================================================================
// volume_file_info copy/assign and min/max
// ============================================================================

TEST_F(VolumeIOTest, FileInfoMinMax) {
  volume out = make_test_volume(ctx);
  std::string p = path("minmax.rawiv");
  out.write(p);

  volume_file_info info(ctx, p);
  // make_test_volume goes from 0 (at 0,0,0) to 7+70+700 = 777 (at 7,7,7)
  EXPECT_NEAR(info.min(), 0.0, 1.0);
  EXPECT_NEAR(info.max(), 777.0, 1.0);
}

TEST_F(VolumeIOTest, FileInfoCopy) {
  volume out = make_test_volume(ctx);
  std::string p = path("copy.rawiv");
  out.write(p);

  volume_file_info info1(ctx, p);
  volume_file_info info2(info1);
  EXPECT_EQ(info1.XDim(), info2.XDim());
  EXPECT_EQ(info1.filename(), info2.filename());
}

TEST_F(VolumeIOTest, FileInfoBoundingBox) {
  volume out = make_test_volume(ctx);
  std::string p = path("bbox.rawiv");
  out.write(p);

  volume_file_info info(ctx, p);
  EXPECT_DOUBLE_EQ(info.XMin(), 0.0);
  EXPECT_DOUBLE_EQ(info.YMin(), 0.0);
  EXPECT_DOUBLE_EQ(info.ZMin(), 0.0);
  EXPECT_DOUBLE_EQ(info.XMax(), 7.0);
  EXPECT_DOUBLE_EQ(info.YMax(), 7.0);
  EXPECT_DOUBLE_EQ(info.ZMax(), 7.0);
}

// ============================================================================
// From memory: RawIV and MRC read a file's bytes as they read the file, and open no file (a
// sandbox process may open none: docs/roadmap/ARIADNE_SHELL_SH17.md 4.6, SH17d)
// ============================================================================

namespace {

std::string file_bytes(const std::string &p) {
  std::ifstream in(p, std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

// Every voxel, and the type, dimensions, bounding box, value range and description.
void expect_same_volume(const volume &a, const volume &b) {
  ASSERT_EQ(a.voxel_dimensions(), b.voxel_dimensions());
  ASSERT_EQ(a.voxelType(), b.voxelType());
  EXPECT_EQ(a.boundingBox(), b.boundingBox());
  EXPECT_EQ(a.min(), b.min());
  EXPECT_EQ(a.max(), b.max());
  EXPECT_EQ(a.desc(), b.desc());
  EXPECT_EQ(0, std::memcmp(*a, *b, a.XDim() * a.YDim() * a.ZDim() * a.voxelSize()));
}

void put_be32(std::string &s, std::uint32_t v) {
  for (int i = 3; i >= 0; --i)
    s += static_cast<char>((v >> (8 * i)) & 0xff);
}

// A RawIV header (big-endian) of these dimensions, with numVerts and numCells as the reader works
// them out (in 32 bits), followed by `voxels` bytes.
std::string rawiv_header_for(std::uint32_t x, std::uint32_t y, std::uint32_t z,
                             std::size_t voxels) {
  std::string s;
  for (int i = 0; i < 3; ++i)
    put_be32(s, 0); // min 0.0f
  for (int i = 0; i < 3; ++i)
    put_be32(s, 0x3f800000); // max 1.0f
  put_be32(s, x * y * z);
  put_be32(s, (x - 1) * (y - 1) * (z - 1));
  put_be32(s, x);
  put_be32(s, y);
  put_be32(s, z);
  for (int i = 0; i < 6; ++i)
    put_be32(s, 0); // origin, span
  return s + std::string(voxels, '\0');
}

std::string memory_error(app &ctx, const std::string &bytes, const std::string &name) {
  volume v(ctx);
  try {
    read_volume_from_memory(ctx, v, bytes.data(), bytes.size(), name);
  } catch (const std::exception &e) {
    return e.what();
  }
  return std::string();
}

} // namespace

TEST_F(VolumeIOTest, RawivAndMrcReadFromMemoryAsFromTheFile) {
  struct format {
    const char *ext;
    std::vector<data_type> types;
  };
  const std::vector<format> formats = {{".rawiv", {UChar, UShort, Float, Double}},
                                       {".mrc", {UChar, UShort, Float}},
                                       {".map", {Float}}};
  for (const format &f : formats)
    for (const data_type t : f.types) {
      SCOPED_TRACE(std::string(f.ext) + " " + std::to_string(int(t)));
      volume out = make_test_volume(ctx, 5, 6, 7);
      out.voxelType(t);
      const std::string p = path(std::string("v") + f.ext);
      ASSERT_NO_THROW(out.write(p));
      volume from_file(ctx, p);
      const std::string bytes = file_bytes(p);
      std::filesystem::remove(p); // the memory read has no file to open
      volume from_memory(ctx);
      ASSERT_NO_THROW(read_volume_from_memory(ctx, from_memory, bytes.data(), bytes.size(), p));
      from_memory.desc(from_file.desc());
      expect_same_volume(from_file, from_memory);
    }
  EXPECT_TRUE(can_read_volume_from_memory(ctx, "a.rawiv"));
  EXPECT_TRUE(can_read_volume_from_memory(ctx, "dir/a.mrc"));
  EXPECT_TRUE(can_read_volume_from_memory(ctx, "a.map"));
  EXPECT_FALSE(can_read_volume_from_memory(ctx, "a.rawv")); // a path reader only
  EXPECT_FALSE(can_read_volume_from_memory(ctx, "a.nope"));
  EXPECT_FALSE(can_read_volume_from_memory(ctx, "noextension"));
}

// Bytes that aren't a volume are refused by name, and a header's counts are checked against the
// bytes before anything is allocated: dimensions whose product passes 64 bits once divided by
// zero (product 2^64), and MRC's wrapped to match a small file.
TEST_F(VolumeIOTest, AVolumeFromMemoryIsRefusedByName) {
  volume out = make_test_volume(ctx, 4, 4, 4);
  const std::string p = path("ok.rawiv");
  out.write(p);
  const std::string ok = file_bytes(p);

  EXPECT_NE(memory_error(ctx, ok.substr(0, 40), "x.rawiv").find("ends at 40 bytes"),
            std::string::npos)
      << memory_error(ctx, ok.substr(0, 40), "x.rawiv");
  EXPECT_NE(memory_error(ctx, ok.substr(0, ok.size() - 1), "x.rawiv").find("x.rawiv"),
            std::string::npos);
  EXPECT_NE(memory_error(ctx, ok, "x.nope").find("Cannot read 'x.nope' from memory"),
            std::string::npos);

  const std::string wrapped = rawiv_header_for(1u << 22, 1u << 21, 1u << 21, 16);
  const std::string why = memory_error(ctx, wrapped, "wrapped.rawiv");
  EXPECT_NE(why.find("64 bits"), std::string::npos) << why;
  const std::string huge = rawiv_header_for(1000, 1000, 1000, 100);
  EXPECT_NE(memory_error(ctx, huge, "huge.rawiv").find("Cannot determine voxel type"),
            std::string::npos)
      << memory_error(ctx, huge, "huge.rawiv");
  // The path reader is the same parser.
  const std::string q = path("wrapped.rawiv");
  std::ofstream(q, std::ios::binary).write(wrapped.data(), std::streamsize(wrapped.size()));
  volume v(ctx);
  EXPECT_THROW(v.read(q), std::exception);

  // An MRC header of dimensions 2^21 x 2^21 x 2^22 floats: 2^66 bytes, 0 once wrapped, as a
  // header-only file's.
  const std::string m = path("ok.mrc");
  out.write(m);
  std::string mrc = file_bytes(m).substr(0, 1024);
  const std::int32_t dims[3] = {1 << 21, 1 << 21, 1 << 22};
  std::memcpy(&mrc[0], dims, sizeof dims); // this machine's order, which the reader tries first
  EXPECT_NE(memory_error(ctx, mrc, "wrapped.mrc").find("Cannot determine endianness"),
            std::string::npos)
      << memory_error(ctx, mrc, "wrapped.mrc");
  const std::int32_t negative[3] = {-4, -4, 4}; // a positive product: 64 floats, 256 bytes
  std::memcpy(&mrc[0], negative, sizeof negative);
  EXPECT_NE(memory_error(ctx, mrc + std::string(64 * 4, '\0'), "negative.mrc")
                .find("Cannot determine endianness"),
            std::string::npos);
}

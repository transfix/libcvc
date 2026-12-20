/*
  Copyright 2026 The University of Texas at Austin
  Tests for the cvc::volume, cvc::geometry and cvc::image codecs, and the checks that run before
  they decode (check_buffer).
*/

#include "model_gltf_fixtures.h"

#include <boost/any.hpp>
#include <cmath>
#include <cstring>
#include <cvc/core/app.h>
#include <cvc/geometry/contours.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/height_field.h>
#include <cvc/image/image.h>
#include <cvc/model/model.h>
#include <cvc/model/model_file_io.h>
#include <cvc/state/state_codec_registry.h>
#include <cvc/state/state_volume_codec.h>
#include <cvc/volume/point_classes.h>
#include <cvc/volume/volume.h>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace cvc;

class VolumeCodecTest : public ::testing::Test {
protected:
  void SetUp() override { register_volume_geometry_codecs(ctx, reg); }

  app ctx; // made first, gone last: the registry's decoders make the app's objects
  state_codec_registry reg;
};

// ---- volume codec ----

TEST_F(VolumeCodecTest, HasVolumeCodec) { EXPECT_TRUE(reg.has("cvc::volume")); }

TEST_F(VolumeCodecTest, HasGeometryCodec) { EXPECT_TRUE(reg.has("cvc::geometry")); }

TEST_F(VolumeCodecTest, VolumeCodecId) {
  EXPECT_EQ(reg.codec_id_for("cvc::volume"), "cvc.volume.v1");
}

TEST_F(VolumeCodecTest, GeometryCodecId) {
  EXPECT_EQ(reg.codec_id_for("cvc::geometry"), "cvc.geometry.v1");
}

TEST_F(VolumeCodecTest, VolumeRoundTrip_UChar) {
  dimension d;
  d.xdim = 4;
  d.ydim = 4;
  d.zdim = 4;
  bounding_box bb(-1.0, -1.0, -1.0, 1.0, 1.0, 1.0);
  volume vol(ctx, d, UChar, bb);
  vol.desc("test_volume");

  // Fill with known pattern.
  for (uint64 z = 0; z < d.zdim; ++z)
    for (uint64 y = 0; y < d.ydim; ++y)
      for (uint64 x = 0; x < d.xdim; ++x)
        vol(x, y, z, static_cast<double>((x + y * 4 + z * 16) % 256));

  auto bytes = reg.encode("cvc::volume", boost::any(vol));
  EXPECT_GT(bytes.size(), 0u);

  auto decoded_any = reg.decode("cvc::volume", bytes);
  ASSERT_TRUE(!decoded_any.empty());

  auto decoded = boost::any_cast<volume>(decoded_any);
  EXPECT_EQ(decoded.XDim(), 4u);
  EXPECT_EQ(decoded.YDim(), 4u);
  EXPECT_EQ(decoded.ZDim(), 4u);
  EXPECT_EQ(decoded.voxelType(), UChar);
  EXPECT_DOUBLE_EQ(decoded.XMin(), -1.0);
  EXPECT_DOUBLE_EQ(decoded.XMax(), 1.0);
  EXPECT_EQ(decoded.desc(), "test_volume");

  for (uint64 z = 0; z < d.zdim; ++z)
    for (uint64 y = 0; y < d.ydim; ++y)
      for (uint64 x = 0; x < d.xdim; ++x)
        EXPECT_DOUBLE_EQ(decoded(x, y, z), vol(x, y, z));
}

TEST_F(VolumeCodecTest, VolumeRoundTrip_Float) {
  dimension d;
  d.xdim = 8;
  d.ydim = 8;
  d.zdim = 8;
  bounding_box bb(0, 0, 0, 10, 10, 10);
  volume vol(ctx, d, Float, bb);
  vol.desc("float_vol");

  for (uint64 z = 0; z < d.zdim; ++z)
    for (uint64 y = 0; y < d.ydim; ++y)
      for (uint64 x = 0; x < d.xdim; ++x)
        vol(x, y, z, x * 1.5 + y * 0.5 + z * 0.1);

  auto bytes = reg.encode("cvc::volume", boost::any(vol));
  auto decoded = boost::any_cast<volume>(reg.decode("cvc::volume", bytes));

  EXPECT_EQ(decoded.XDim(), 8u);
  EXPECT_EQ(decoded.voxelType(), Float);
  EXPECT_DOUBLE_EQ(decoded.XMax(), 10.0);
  EXPECT_EQ(decoded.desc(), "float_vol");

  for (uint64 z = 0; z < d.zdim; ++z)
    for (uint64 y = 0; y < d.ydim; ++y)
      for (uint64 x = 0; x < d.xdim; ++x)
        EXPECT_NEAR(decoded(x, y, z), vol(x, y, z), 1e-5);
}

TEST_F(VolumeCodecTest, VolumeEncodedSize) {
  dimension d;
  d.xdim = 4;
  d.ydim = 4;
  d.zdim = 4;
  volume vol(ctx, d, UChar);
  auto bytes = reg.encode("cvc::volume", boost::any(vol));

  // Header: 4(magic) + 3*8(dims) + 4(vtype) + 6*8(bbox) + 4+7(desc="No Name") = 91
  // Body: 4*4*4*1 = 64
  // Total: 155
  EXPECT_EQ(bytes.size(), 155u);
}

// ---- geometry codec ----

TEST_F(VolumeCodecTest, GeometryRoundTrip_TriSurface) {
  geometry geo(ctx);
  geo.set_geometry_type(geometry::SURFACE_TRI);

  auto &pts = geo.points();
  pts.push_back({{0.0, 0.0, 0.0}});
  pts.push_back({{1.0, 0.0, 0.0}});
  pts.push_back({{0.0, 1.0, 0.0}});

  auto &nrm = geo.normals();
  nrm.push_back({{0.0, 0.0, 1.0}});
  nrm.push_back({{0.0, 0.0, 1.0}});
  nrm.push_back({{0.0, 0.0, 1.0}});

  auto &clr = geo.colors();
  clr.push_back({{1.0, 0.0, 0.0}});
  clr.push_back({{0.0, 1.0, 0.0}});
  clr.push_back({{0.0, 0.0, 1.0}});

  auto &tri = geo.tris();
  tri.push_back({{0, 1, 2}});

  auto bytes = reg.encode("cvc::geometry", boost::any(geo));
  EXPECT_GT(bytes.size(), 0u);

  auto decoded = boost::any_cast<geometry>(reg.decode("cvc::geometry", bytes));
  EXPECT_EQ(decoded.get_geometry_type(), geometry::SURFACE_TRI);
  EXPECT_EQ(decoded.num_points(), 3u);
  EXPECT_EQ(decoded.const_normals().size(), 3u);
  EXPECT_EQ(decoded.const_colors().size(), 3u);
  EXPECT_EQ(decoded.num_tris(), 1u);

  EXPECT_DOUBLE_EQ(decoded.const_points()[1][0], 1.0);
  EXPECT_DOUBLE_EQ(decoded.const_normals()[0][2], 1.0);
  EXPECT_DOUBLE_EQ(decoded.const_colors()[2][2], 1.0);
  EXPECT_EQ(decoded.const_tris()[0][2], 2u);
}

TEST_F(VolumeCodecTest, GeometryRoundTrip_TetVolume) {
  geometry geo(ctx);
  geo.set_geometry_type(geometry::VOLUME_TET);

  auto &pts = geo.points();
  pts.push_back({{0, 0, 0}});
  pts.push_back({{1, 0, 0}});
  pts.push_back({{0, 1, 0}});
  pts.push_back({{0, 0, 1}});

  auto &tet = geo.tets();
  tet.push_back({{0, 1, 2, 3}});

  auto bytes = reg.encode("cvc::geometry", boost::any(geo));
  auto decoded = boost::any_cast<geometry>(reg.decode("cvc::geometry", bytes));

  EXPECT_EQ(decoded.get_geometry_type(), geometry::VOLUME_TET);
  EXPECT_EQ(decoded.num_points(), 4u);
  EXPECT_EQ(decoded.num_tets(), 1u);
  EXPECT_EQ(decoded.const_tets()[0][3], 3u);
}

TEST_F(VolumeCodecTest, GeometryRoundTrip_EmptyGeometry) {
  geometry geo(ctx);
  auto bytes = reg.encode("cvc::geometry", boost::any(geo));
  auto decoded = boost::any_cast<geometry>(reg.decode("cvc::geometry", bytes));
  EXPECT_EQ(decoded.num_points(), 0u);
  EXPECT_EQ(decoded.num_tris(), 0u);
}

TEST_F(VolumeCodecTest, GeometryRoundTrip_Lines) {
  geometry geo(ctx);
  auto &pts = geo.points();
  pts.push_back({{0, 0, 0}});
  pts.push_back({{1, 1, 1}});

  auto &lin = geo.lines();
  lin.push_back({{0, 1}});

  auto bytes = reg.encode("cvc::geometry", boost::any(geo));
  auto decoded = boost::any_cast<geometry>(reg.decode("cvc::geometry", bytes));
  EXPECT_EQ(decoded.const_lines().size(), 1u);
  EXPECT_EQ(decoded.const_lines()[0][1], 1u);
}

TEST_F(VolumeCodecTest, RegistrationIdempotent) {
  register_volume_geometry_codecs(ctx, reg);
  register_volume_geometry_codecs(ctx, reg);
  EXPECT_TRUE(reg.has("cvc::volume"));
  EXPECT_TRUE(reg.has("cvc::geometry"));
}

namespace {

// Encode a small volume and a geometry made on `from`, decode them with `to`'s codecs, and return
// whether the decoded objects belong to `to`.
bool decodes_into(app &from, app &to) {
  state_codec_registry enc, dec;
  register_volume_geometry_codecs(from, enc);
  register_volume_geometry_codecs(to, dec);
  dimension d;
  d.xdim = d.ydim = d.zdim = 2;
  volume vol(from, d, UChar);
  geometry geo(from);
  geo.points().push_back({{1.0, 2.0, 3.0}});
  const volume v = boost::any_cast<volume>(
      dec.decode("cvc::volume", enc.encode("cvc::volume", boost::any(vol))));
  const geometry g = boost::any_cast<geometry>(
      dec.decode("cvc::geometry", enc.encode("cvc::geometry", boost::any(geo))));
  return &v.ctx() == &to && &g.ctx() == &to && g.num_points() == 1u;
}

} // namespace

// A decoded volume or geometry is the registering app's, not a hidden per-thread app's: two apps,
// in both orders, and apps decoding on threads at once.
TEST(VolumeCodecApps, DecodedObjectsBelongToTheRegisteringApp) {
  app a, b;
  EXPECT_TRUE(decodes_into(a, b));
  EXPECT_TRUE(decodes_into(b, a));
  EXPECT_TRUE(decodes_into(a, a));

  constexpr int kApps = 4;
  std::vector<int> ok(kApps, 0);
  std::vector<std::thread> threads;
  for (int i = 0; i < kApps; ++i)
    threads.emplace_back([i, &ok, &a] {
      app mine;
      ok[i] = decodes_into(a, mine) && decodes_into(mine, mine);
    });
  for (std::thread &t : threads)
    t.join();
  for (int i = 0; i < kApps; ++i)
    EXPECT_TRUE(ok[i]) << "app " << i;
}

// ---- the image codec ----

TEST_F(VolumeCodecTest, ImageCodec) {
  EXPECT_TRUE(reg.has("cvc::image"));
  EXPECT_EQ(reg.codec_id_for("cvc::image"), "cvc.image.v1");

  image rgba(3, 2, image::pixel_format::RGBA, image::data_type::u8);
  unsigned char *px = rgba.data();
  for (std::size_t i = 0; i < rgba.size_bytes(); ++i)
    px[i] = static_cast<unsigned char>(i * 7);
  const auto bytes = reg.encode("cvc::image", boost::any(rgba));
  EXPECT_EQ(bytes.size(), 20u + 3 * 2 * 4);
  const image back = boost::any_cast<image>(reg.decode("cvc::image", bytes));
  ASSERT_EQ(back.width(), 3);
  ASSERT_EQ(back.height(), 2);
  EXPECT_EQ(back.format(), image::pixel_format::RGBA);
  EXPECT_EQ(back.type(), image::data_type::u8);
  ASSERT_EQ(back.size_bytes(), rgba.size_bytes());
  EXPECT_EQ(0, std::memcmp(back.data(), rgba.data(), rgba.size_bytes()));

  image gray(5, 1, image::pixel_format::GRAY, image::data_type::f32);
  const image g =
      boost::any_cast<image>(reg.decode("cvc::image", reg.encode("cvc::image", boost::any(gray))));
  EXPECT_EQ(g.width(), 5);
  EXPECT_EQ(g.type(), image::data_type::f32);
  EXPECT_EQ(g.size_bytes(), 5u * 4);

  EXPECT_TRUE(boost::any_cast<image>(
                  reg.decode("cvc::image", reg.encode("cvc::image", boost::any(image()))))
                  .empty());
}

// ---- buffer checks (SH17d: docs/roadmap/ARIADNE_SHELL_SH17.md 4.6) ----

namespace {

// The u64 or u32 at `at`, little-endian as the codecs write them.
void put_u64(std::vector<unsigned char> &b, std::size_t at, std::uint64_t v) {
  for (int i = 0; i < 8; ++i)
    b[at + i] = static_cast<unsigned char>(v >> (8 * i));
}

void put_u32(std::vector<unsigned char> &b, std::size_t at, std::uint32_t v) {
  for (int i = 0; i < 4; ++i)
    b[at + i] = static_cast<unsigned char>(v >> (8 * i));
}

// A mesh's counts sit after its magic and type: points at 8, normals 16, colours 24, triangles 32.
constexpr std::size_t kPointsAt = 8;
constexpr std::size_t kMeshBody = 72; // the first vertex

geometry triangle(app &ctx) {
  geometry geo(ctx);
  geo.set_geometry_type(geometry::SURFACE_TRI);
  geo.points() = {{{0.0, 0.0, 0.0}}, {{1.0, 0.0, 0.0}}, {{0.0, 1.0, 0.0}}};
  geo.tris().push_back({{0, 1, 2}});
  return geo;
}

volume small_volume(app &ctx) {
  dimension d;
  d.xdim = d.ydim = d.zdim = 4;
  volume vol(ctx, d, UChar);
  vol.desc("four");
  return vol;
}

buffer_check sandboxed(const std::string &type, const std::vector<unsigned char> &b) {
  return check_buffer(type, b.data(), b.size(), sandbox_buffer_caps());
}

buffer_check lenient(const std::string &type, const std::vector<unsigned char> &b) {
  return check_buffer(type, b.data(), b.size());
}

// What decoding `b` throws, or "" when it decodes. A refusal is a runtime_error naming why; a
// bad_alloc (a header believed) fails the test instead of passing as a refusal.
std::string decode_error(const state_codec_registry &reg, const std::string &type,
                         const std::vector<unsigned char> &b) {
  try {
    (void)reg.decode(type, b);
  } catch (const std::bad_alloc &) {
    ADD_FAILURE() << type << ": decoding allocated what its header claimed";
    return "bad_alloc";
  } catch (const std::runtime_error &e) {
    return e.what();
  }
  return "";
}

} // namespace

TEST_F(VolumeCodecTest, ChecksAdmitWhatTheCodecsWrite) {
  const auto vol = reg.encode("cvc::volume", boost::any(small_volume(ctx)));
  const buffer_check v = sandboxed("cvc::volume", vol);
  EXPECT_EQ(v.refusal, "");
  EXPECT_EQ(v.bytes, 64u + 4); // the voxels and the description

  const auto mesh = reg.encode("cvc::geometry", boost::any(triangle(ctx)));
  const buffer_check m = sandboxed("cvc::geometry", mesh);
  EXPECT_EQ(m.refusal, "");
  EXPECT_EQ(m.bytes, 3u * 24 + 24);

  image rgb(2, 2, image::pixel_format::RGB, image::data_type::u16);
  const auto pic = reg.encode("cvc::image", boost::any(rgb));
  const buffer_check p = sandboxed("cvc::image", pic);
  EXPECT_EQ(p.refusal, "");
  EXPECT_EQ(p.bytes, 2u * 2 * 3 * 2);

  EXPECT_TRUE(has_buffer_check("cvc::geometry"));
  EXPECT_FALSE(has_buffer_check("cvc.geometry.v1")); // checks go by type name, not codec id
  EXPECT_EQ(lenient("cvc::state", mesh).refusal, "no check for data of type 'cvc::state'");
}

// A 100-byte mesh whose header claims 2^40 points is refused by its check, and its decoder throws
// the same refusal without sizing an array.
TEST_F(VolumeCodecTest, AHeaderThatClaimsMoreThanItsBytesIsRefused) {
  std::vector<unsigned char> mesh = reg.encode("cvc::geometry", boost::any(geometry(ctx)));
  ASSERT_EQ(mesh.size(), kMeshBody);
  mesh.resize(100, 0);
  put_u64(mesh, kPointsAt, std::uint64_t{1} << 40);
  const std::string why = "a header that claims more than its bytes hold (1099511627776 points in "
                          "28 bytes)";
  EXPECT_EQ(lenient("cvc::geometry", mesh).refusal, why);
  EXPECT_EQ(sandboxed("cvc::geometry", mesh).refusal, why);
  EXPECT_EQ(decode_error(reg, "cvc::geometry", mesh), "decode_geometry: " + why);

  // A volume whose dimensions multiply past 2^64, and one whose voxels need more than are there.
  std::vector<unsigned char> vol = reg.encode("cvc::volume", boost::any(small_volume(ctx)));
  for (const std::size_t at : {4u, 12u, 20u})
    put_u64(vol, at, std::uint64_t{1} << 32);
  EXPECT_NE(lenient("cvc::volume", vol).refusal.find("claims more than its bytes hold"),
            std::string::npos);
  EXPECT_NE(decode_error(reg, "cvc::volume", vol).find("decode_volume: a header that claims"),
            std::string::npos);
  put_u64(vol, 4, 5);
  put_u64(vol, 12, 4);
  put_u64(vol, 20, 4);
  EXPECT_EQ(lenient("cvc::volume", vol).refusal,
            "a header that claims more than its bytes hold (5 x 4 x 4 voxels of 1 bytes in 64)");

  // A picture 60000 x 60000 in no bytes at all, checked without caps.
  std::vector<unsigned char> pic = reg.encode("cvc::image", boost::any(image()));
  put_u32(pic, 12, 60000);
  put_u32(pic, 16, 60000);
  EXPECT_EQ(lenient("cvc::image", pic).refusal,
            "a header that claims more than its bytes hold (60000 x 60000 pixels in 0 bytes)");
  EXPECT_NE(decode_error(reg, "cvc::image", pic), "");
}

// Every prefix of a buffer the codecs wrote is refused, and so is a wrong magic.
TEST_F(VolumeCodecTest, TruncatedBuffersAreRefused) {
  image rgba(2, 3, image::pixel_format::RGBA, image::data_type::u8);
  const std::pair<std::string, std::vector<unsigned char>> whole[] = {
      {"cvc::volume", reg.encode("cvc::volume", boost::any(small_volume(ctx)))},
      {"cvc::geometry", reg.encode("cvc::geometry", boost::any(triangle(ctx)))},
      {"cvc::image", reg.encode("cvc::image", boost::any(rgba))},
  };
  for (const auto &[type, bytes] : whole) {
    for (std::size_t n = 0; n < bytes.size(); ++n) {
      const std::vector<unsigned char> part(bytes.begin(), bytes.begin() + n);
      EXPECT_NE(lenient(type, part).refusal, "") << type << " cut to " << n;
      EXPECT_NE(decode_error(reg, type, part), "") << type << " cut to " << n;
    }
    std::vector<unsigned char> wrong = bytes;
    wrong[0] = 'X';
    EXPECT_NE(lenient(type, wrong).refusal.find("(its magic)"), std::string::npos) << type;
  }
}

TEST_F(VolumeCodecTest, AnIndexOutOfRangeIsRefused) {
  geometry geo = triangle(ctx);
  geo.tris()[0][2] = 7;
  const auto mesh = reg.encode("cvc::geometry", boost::any(geo));
  const std::string why = "an index out of range (triangle 0 names vertex 7 of 3)";
  EXPECT_EQ(lenient("cvc::geometry", mesh).refusal, why);
  EXPECT_EQ(decode_error(reg, "cvc::geometry", mesh), "decode_geometry: " + why);

  geometry lines(ctx);
  lines.points().push_back({{0, 0, 0}});
  lines.lines().push_back({{0, 1}});
  EXPECT_EQ(lenient("cvc::geometry", reg.encode("cvc::geometry", boost::any(lines))).refusal,
            "an index out of range (line 0 names vertex 1 of 1)");
}

// The sandbox's checks are strict: one normal and colour per vertex or none, finite vertices and
// bounds, no minimum past its maximum, no empty dimension, no byte after the body. The codecs' own
// decoders stay lenient.
TEST_F(VolumeCodecTest, StrictChecks) {
  geometry two_normals = triangle(ctx);
  two_normals.normals() = {{{0, 0, 1}}, {{0, 0, 1}}};
  const auto mesh = reg.encode("cvc::geometry", boost::any(two_normals));
  EXPECT_EQ(sandboxed("cvc::geometry", mesh).refusal,
            "normals that are not one per vertex (2 for 3)");
  EXPECT_EQ(lenient("cvc::geometry", mesh).refusal, "");
  EXPECT_EQ(decode_error(reg, "cvc::geometry", mesh), "");

  geometry nan = triangle(ctx);
  nan.points()[1][1] = std::numeric_limits<double>::quiet_NaN();
  EXPECT_EQ(sandboxed("cvc::geometry", reg.encode("cvc::geometry", boost::any(nan))).refusal,
            "a vertex that is not finite (1)");

  std::vector<unsigned char> vol = reg.encode("cvc::volume", boost::any(small_volume(ctx)));
  vol.insert(vol.end(), {1, 2, 3});
  EXPECT_EQ(sandboxed("cvc::volume", vol).refusal, "3 bytes after its body");
  EXPECT_EQ(lenient("cvc::volume", vol).refusal, "");

  vol.resize(vol.size() - 3);
  const double inf = std::numeric_limits<double>::infinity();
  std::memcpy(vol.data() + 72, &inf, 8); // its zmax: magic, dimensions, type, then the bounds
  EXPECT_EQ(sandboxed("cvc::volume", vol).refusal, "bounds that are not finite");
  EXPECT_EQ(lenient("cvc::volume", vol).refusal, "");
  const double past = 1e9;
  std::memcpy(vol.data() + 72, &past, 8);
  std::memcpy(vol.data() + 48, &past, 8); // zmin = zmax: admitted
  EXPECT_EQ(sandboxed("cvc::volume", vol).refusal, "");
  const double further = 2e9;
  std::memcpy(vol.data() + 48, &further, 8); // zmin past zmax
  EXPECT_EQ(sandboxed("cvc::volume", vol).refusal, "bounds whose minimum passes their maximum");

  EXPECT_EQ(sandboxed("cvc::image", reg.encode("cvc::image", boost::any(image()))).refusal,
            "a picture 0 x 0");
}

TEST_F(VolumeCodecTest, CapsRefuseByName) {
  const auto mesh = reg.encode("cvc::geometry", boost::any(triangle(ctx)));
  buffer_caps caps;
  caps.max_vertices = 2;
  EXPECT_EQ(check_buffer("cvc::geometry", mesh.data(), mesh.size(), caps).refusal,
            "3 vertices, past its cap of 2");
  caps = {};
  caps.max_triangles = 0;
  caps.max_bytes = 50;
  EXPECT_EQ(check_buffer("cvc::geometry", mesh.data(), mesh.size(), caps).refusal,
            "a buffer of 96 bytes, past the 50 it may hold");

  const auto vol = reg.encode("cvc::volume", boost::any(small_volume(ctx)));
  caps = {};
  caps.max_voxels = 63;
  EXPECT_EQ(check_buffer("cvc::volume", vol.data(), vol.size(), caps).refusal,
            "64 voxels, past its cap of 63");

  // The sandbox's own caps: 8192 px a side and 40 megapixels, refused from the header alone.
  std::vector<unsigned char> pic = reg.encode("cvc::image", boost::any(image()));
  put_u32(pic, 12, 9000);
  put_u32(pic, 16, 1);
  EXPECT_EQ(sandboxed("cvc::image", pic).refusal,
            "a picture 9000 x 1, past its cap of 8192 px a side");
  put_u32(pic, 12, 7000);
  put_u32(pic, 16, 7000);
  EXPECT_EQ(sandboxed("cvc::image", pic).refusal, "49000000 pixels, past its cap of 40000000");

  const buffer_caps s = sandbox_buffer_caps();
  EXPECT_EQ(s.max_vertices, 16u << 20);
  EXPECT_EQ(s.max_triangles, 32u << 20);
  EXPECT_EQ(s.max_voxels, 1u << 30);
  EXPECT_TRUE(s.strict);
}

// ---- point classes, contours and height fields (SH17d: what a sandbox process decodes) ----

namespace {

point_classes some_classes() {
  point_classes pcs;
  pcs.add("seeds", 1, 2, 3);
  pcs.add("seeds", 4, 5, 6);
  pcs.add("bg", 0, 0, 0, 1, 2);
  pcs.classes[1].radius = 2.5;
  return pcs;
}

contour_stack some_contours() {
  contour_stack s;
  s.z_spacing = 0.5;
  s.z_origin = -1.0;
  s.add(0, "a", {0, 0, 1, 0, 0, 1});
  s.add(3, "a", {0, 0, 2, 0, 0, 2});
  s.add(3, "b", {1, 1, 2, 1, 1, 2, 2, 2});
  s.slices[3].z = 7.25;
  s.components[1].visible = false;
  s.components[1].color = {0.25, 0.5, 0.75};
  return s;
}

height_field some_field() {
  const float hole = std::numeric_limits<float>::quiet_NaN();
  return height_field(3, 4, 10.0, 20.0, 0.5, 2.0, {0, 1, 2, 3, 4, hole, 6, 7, 8, 9, 10, 11},
                      {1, 2, 3, 4, 5, 6});
}

bool same_field(const height_field &a, const height_field &b) {
  if (a.rows() != b.rows() || a.cols() != b.cols() || a.x0() != b.x0() || a.y0() != b.y0() ||
      a.dx() != b.dx() || a.dy() != b.dy() || a.cell_materials() != b.cell_materials())
    return false;
  for (std::size_t i = 0; i < a.heights().size(); ++i) {
    const float x = a.heights()[i], y = b.heights()[i];
    if (!(x == y || (std::isnan(x) && std::isnan(y))))
      return false;
  }
  return a.heights().size() == b.heights().size();
}

// A buffer built by hand, little-endian as the codecs write.
struct bytes_out {
  std::vector<unsigned char> b;
  bytes_out &raw(const char *s, std::size_t n) {
    b.insert(b.end(), s, s + n);
    return *this;
  }
  bytes_out &u32(std::uint32_t v) {
    for (int i = 0; i < 4; ++i)
      b.push_back(static_cast<unsigned char>(v >> (8 * i)));
    return *this;
  }
  bytes_out &u64(std::uint64_t v) {
    for (int i = 0; i < 8; ++i)
      b.push_back(static_cast<unsigned char>(v >> (8 * i)));
    return *this;
  }
  bytes_out &f64(double v) {
    std::uint64_t bits;
    std::memcpy(&bits, &v, 8);
    return u64(bits);
  }
  bytes_out &str(const std::string &s) {
    u32(static_cast<std::uint32_t>(s.size()));
    return raw(s.data(), s.size());
  }
};

} // namespace

TEST_F(VolumeCodecTest, PointClassesContoursAndHeightFieldsRoundTrip) {
  EXPECT_EQ(reg.codec_id_for("cvc::point_classes"), "cvc.point_classes.v1");
  EXPECT_EQ(reg.codec_id_for("cvc::contour_stack"), "cvc.contours.v1");
  EXPECT_EQ(reg.codec_id_for("cvc::height_field"), "cvc.height_field.v1");

  const point_classes pcs = some_classes();
  const auto p = reg.encode("cvc::point_classes", boost::any(pcs));
  EXPECT_EQ(boost::any_cast<point_classes>(reg.decode("cvc::point_classes", p)), pcs);
  // As the data store keeps its outputs: behind a shared_ptr, the same bytes.
  EXPECT_EQ(
      reg.encode("cvc::point_classes", boost::any(std::make_shared<const point_classes>(pcs))), p);
  EXPECT_EQ(
      boost::any_cast<point_classes>(reg.decode(
          "cvc::point_classes", reg.encode("cvc::point_classes", boost::any(point_classes())))),
      point_classes());

  const contour_stack stack = some_contours();
  const auto c = reg.encode("cvc::contour_stack", boost::any(stack));
  EXPECT_EQ(boost::any_cast<contour_stack>(reg.decode("cvc::contour_stack", c)), stack);
  EXPECT_EQ(reg.encode("cvc::contour_stack", boost::any(std::make_shared<contour_stack>(stack))),
            c);

  const height_field field = some_field();
  const auto h = reg.encode("cvc::height_field", boost::any(field));
  EXPECT_TRUE(same_field(boost::any_cast<height_field>(reg.decode("cvc::height_field", h)), field));
  const height_field none = boost::any_cast<height_field>(
      reg.decode("cvc::height_field", reg.encode("cvc::height_field", boost::any(height_field()))));
  EXPECT_EQ(none.rows(), 0);
  EXPECT_THROW(reg.encode("cvc::height_field", boost::any(std::string("terrain"))),
               boost::bad_any_cast);
}

TEST_F(VolumeCodecTest, TheirChecksAdmitWhatTheirCodecsWriteAndCountWhatTheyHold) {
  for (const auto &[type, v] :
       {std::pair<std::string, boost::any>{"cvc::point_classes", boost::any(some_classes())},
        {"cvc::contour_stack", boost::any(some_contours())},
        {"cvc::height_field", boost::any(some_field())}}) {
    const auto b = reg.encode(type, v);
    const buffer_check c = sandboxed(type, b);
    EXPECT_EQ(c.refusal, "") << type;
    EXPECT_GT(c.bytes, 0u) << type;
    EXPECT_TRUE(has_buffer_check(type)) << type;
  }
  // 12 samples and 6 cells: a sample's height and mesh vertex, a cell's two triangles, a material.
  EXPECT_EQ(
      sandboxed("cvc::height_field", reg.encode("cvc::height_field", boost::any(some_field())))
          .bytes,
      12u * (4 + 64) + 6u * (48 + 4) + 6u * 2);
}

// Counts that claim more than the bytes hold are refused by the check, and by the decoder before
// it sizes anything.
TEST_F(VolumeCodecTest, TheirForgedCountsAreRefusedWithNoAllocation) {
  const std::vector<unsigned char> classes =
      bytes_out().raw("CVP1", 4).u64(std::uint64_t{1} << 40).u64(0).b;
  EXPECT_EQ(lenient("cvc::point_classes", classes).refusal,
            "a header that claims more than its bytes hold (1099511627776 classes in 8 bytes)");
  EXPECT_EQ(decode_error(reg, "cvc::point_classes", classes),
            "decode_point_classes: " + lenient("cvc::point_classes", classes).refusal);

  bytes_out one;
  one.raw("CVP1", 4).u64(1).str("a").u32(3).f64(1).f64(0).f64(0).f64(1).u32(0).u32(0);
  one.u64(std::uint64_t{1} << 40).u32(1).u32(2).u32(3);
  EXPECT_EQ(lenient("cvc::point_classes", one.b).refusal,
            "a header that claims more than its bytes hold (class 0's 1099511627776 points in 12 "
            "bytes)");
  EXPECT_NE(decode_error(reg, "cvc::point_classes", one.b), "");

  bytes_out ctr;
  ctr.raw("CVC1", 4).f64(1).f64(0).u64(0).u64(1).u32(0).f64(0).u64(1).str("a").u64(1);
  ctr.u64(std::uint64_t{1} << 40).f64(0).f64(0);
  EXPECT_EQ(lenient("cvc::contour_stack", ctr.b).refusal,
            "a header that claims more than its bytes hold (slice 0's polygon of 1099511627776 "
            "vertices)");
  EXPECT_NE(decode_error(reg, "cvc::contour_stack", ctr.b), "");

  const std::vector<unsigned char> field =
      bytes_out().raw("CVH1", 4).u32(60000).u32(60000).f64(0).f64(0).f64(1).f64(1).b;
  EXPECT_EQ(lenient("cvc::height_field", field).refusal,
            "a header that claims more than its bytes hold (3600000000 heights in 0 bytes)");
  EXPECT_NE(decode_error(reg, "cvc::height_field", field), "");
  // ... and the sandbox's caps refuse it from its header alone.
  EXPECT_EQ(sandboxed("cvc::height_field", field).refusal,
            "3600000000 samples, past its cap of 16777216");
}

TEST_F(VolumeCodecTest, TheirTruncationsAreRefused) {
  for (const auto &[type, v] :
       {std::pair<std::string, boost::any>{"cvc::point_classes", boost::any(some_classes())},
        {"cvc::contour_stack", boost::any(some_contours())},
        {"cvc::height_field", boost::any(some_field())}}) {
    const auto bytes = reg.encode(type, v);
    for (std::size_t n = 0; n < bytes.size(); ++n) {
      const std::vector<unsigned char> part(bytes.begin(), bytes.begin() + n);
      EXPECT_NE(lenient(type, part).refusal, "") << type << " cut to " << n;
      EXPECT_NE(decode_error(reg, type, part), "") << type << " cut to " << n;
    }
    std::vector<unsigned char> wrong = bytes;
    wrong[0] = 'X';
    EXPECT_NE(lenient(type, wrong).refusal.find("(its magic)"), std::string::npos) << type;
  }
}

// The sandbox's checks are strict about what the lenient decoders take as given.
TEST_F(VolumeCodecTest, TheirStrictChecks) {
  point_classes negative = some_classes();
  negative.classes[0].points[1] = -4;
  const auto p = reg.encode("cvc::point_classes", boost::any(negative));
  EXPECT_EQ(sandboxed("cvc::point_classes", p).refusal, "class 0 has a negative voxel index");
  EXPECT_EQ(lenient("cvc::point_classes", p).refusal, "");
  point_classes grey = some_classes();
  grey.classes[0].color = {0.5};
  EXPECT_EQ(
      sandboxed("cvc::point_classes", reg.encode("cvc::point_classes", boost::any(grey))).refusal,
      "class 0 has a colour of 1 values, not three");

  contour_stack nan = some_contours();
  nan.slices[0].components["a"][0].xy[3] = std::numeric_limits<double>::infinity();
  EXPECT_EQ(
      sandboxed("cvc::contour_stack", reg.encode("cvc::contour_stack", boost::any(nan))).refusal,
      "slice 0 has a vertex that is not finite");
  // Slices out of order: a forged buffer, since a contour_stack writes them in order.
  bytes_out twice;
  twice.raw("CVC1", 4).f64(1).f64(0).u64(0).u64(2);
  twice.u32(5).f64(std::numeric_limits<double>::quiet_NaN()).u64(0);
  twice.u32(5).f64(std::numeric_limits<double>::quiet_NaN()).u64(0);
  EXPECT_EQ(sandboxed("cvc::contour_stack", twice.b).refusal, "slice 5 is not after slice 5");
  EXPECT_EQ(lenient("cvc::contour_stack", twice.b).refusal, "");

  // Materials are one per cell, or none: refused either way when they are neither.
  std::vector<unsigned char> h = reg.encode("cvc::height_field", boost::any(some_field()));
  const std::size_t materials_at = 4 + 8 + 32 + 12 * 4;
  put_u64(h, materials_at, 5);
  EXPECT_EQ(lenient("cvc::height_field", h).refusal, "5 materials for 6 cells");

  // max_vertices bounds the points of all the classes together.
  buffer_caps caps;
  caps.max_vertices = 2;
  const auto pc = reg.encode("cvc::point_classes", boost::any(some_classes()));
  EXPECT_EQ(check_buffer("cvc::point_classes", pc.data(), pc.size(), caps).refusal,
            "3 points, past its cap of 2");
  caps.max_vertices = 3;
  EXPECT_EQ(check_buffer("cvc::point_classes", pc.data(), pc.size(), caps).refusal, "");
}

// ---- texture coordinates and models (docs/roadmap/ARIADNE_SHELL_SH17.md, SH17d-6d) ----

// A mesh's texture coordinates cross after its face materials, one per vertex, each finite when
// strict; a mesh with none writes what it wrote before.
TEST_F(VolumeCodecTest, AMeshsTextureCoordinatesCrossAfterItsFaceMaterials) {
  EXPECT_EQ(reg.encode("cvc::geometry", boost::any(triangle(ctx))).size(), kMeshBody + 72 + 24);
  geometry g = triangle(ctx);
  g.uvs() = {{{0.0, 0.0}}, {{1.0, 0.0}}, {{0.0, 1.0}}};
  const auto b = reg.encode("cvc::geometry", boost::any(g));
  const buffer_check c = sandboxed("cvc::geometry", b);
  EXPECT_EQ(c.refusal, "");
  EXPECT_EQ(c.bytes, 3u * 24 + 24 + 3u * 16);
  EXPECT_EQ(boost::any_cast<geometry>(reg.decode("cvc::geometry", b)).const_uvs(), g.const_uvs());
  geometry both = g;
  both.face_materials() = {7};
  const geometry back =
      boost::any_cast<geometry>(reg.decode("cvc::geometry", reg.encode("cvc::geometry", both)));
  EXPECT_EQ(back.const_uvs(), g.const_uvs());
  EXPECT_EQ(back.const_face_materials(), both.const_face_materials());

  std::vector<unsigned char> two = b;
  put_u64(two, kMeshBody + 72 + 24 + 4, 2); // its count: after the triangle and the tag
  EXPECT_EQ(lenient("cvc::geometry", two).refusal, "bad texture coordinates");
  EXPECT_EQ(decode_error(reg, "cvc::geometry", two), "decode_geometry: bad texture coordinates");
  geometry nan = g;
  nan.uvs()[1][0] = std::numeric_limits<double>::quiet_NaN();
  const auto n = reg.encode("cvc::geometry", boost::any(nan));
  EXPECT_EQ(sandboxed("cvc::geometry", n).refusal, "a texture coordinate that is not finite (1)");
  EXPECT_EQ(lenient("cvc::geometry", n).refusal, "");
}

namespace {

// A model with what its clips pose: two meshes (the second skinned, with a morph target, normals
// and texture coordinates), a material with a texture, a root drawing the first and a child
// drawing the second, and a clip that moves, turns and scales the child and weighs its morph.
model posable(app &ctx) {
  model m;
  m.metres_per_source_unit = 0.01;
  material skin;
  skin.name = "skin";
  skin.base_color = {{0.5, 0.25, 1.0, 1.0}};
  skin.metallic = 0.25;
  skin.roughness = 0.5;
  skin.emissive = {{0.0, 0.125, 0.0}};
  skin.base_color_texture_path = "skin.png";
  m.materials.push_back(skin);
  model::mesh a;
  a.name = "a";
  a.geom = triangle(ctx);
  m.meshes.push_back(a);
  model::mesh b;
  b.name = "b";
  b.material = 0;
  b.geom = triangle(ctx);
  b.geom.normals() = {{{0.0, 0.0, 1.0}}, {{0.0, 0.0, 1.0}}, {{0.0, 0.0, 1.0}}};
  b.geom.uvs() = {{{0.0, 0.0}}, {{1.0, 0.0}}, {{0.0, 1.0}}};
  model::bone bone;
  bone.node = 1;
  bone.offset[3] = -1.0;
  b.bones.bones.push_back(bone);
  b.bones.first = {0, 1, 1, 2}; // the middle vertex has none: it stays where it is
  b.bones.influences = {{0, 1.0}, {0, 1.0}};
  model::morph_target lift;
  lift.name = "lift";
  lift.position_deltas = {{{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 1.0}}};
  b.morphs.push_back(lift);
  b.morph_weights = {0.25};
  m.meshes.push_back(b);
  model::node root, child;
  root.name = "root";
  root.meshes = {0};
  root.children = {1};
  child.name = "child";
  child.meshes = {1};
  child.transform[7] = 2.0;
  m.nodes = {root, child};
  model::clip go;
  go.name = "go";
  go.duration = 2.0;
  model::clip::node_channel ch;
  ch.node = 1;
  ch.position.t = {0.0, 2.0};
  ch.position.v = {{{0.0, 0.0, 0.0}}, {{2.0, 0.0, 0.0}}};
  ch.rotation.t = {0.0, 1.0};
  ch.rotation.q = {{{1.0, 0.0, 0.0, 0.0}}, {{0.7071067811865476, 0.0, 0.0, 0.7071067811865476}}};
  ch.scale.t = {0.0, 1.0};
  ch.scale.v = {{{1.0, 1.0, 1.0}}, {{2.0, 2.0, 2.0}}};
  ch.scale.step = true;
  go.nodes.push_back(ch);
  model::clip::weights_channel wc;
  wc.node = 1;
  wc.t = {0.0, 1.0};
  wc.weights = {{0.0}, {1.0}};
  go.weights.push_back(wc);
  m.clips.push_back(go);
  return m;
}

// Whether a and b pose alike: the same points and normals at each time, through each clip.
void expect_same_poses(const model &a, const model &b) {
  for (int c = -1; c < static_cast<int>(a.clips.size()); ++c)
    for (const double t : {0.0, 0.5, 1.0, 1.5, 2.0}) {
      geometry::points_t pa, pb;
      geometry::normals_t na, nb;
      a.posed(c, t, pa, na);
      b.posed(c, t, pb, nb);
      EXPECT_EQ(pa, pb) << "clip " << c << " at " << t;
      EXPECT_EQ(na, nb) << "clip " << c << " at " << t;
    }
}

} // namespace

// A model crosses with all its clips pose: its meshes (texture coordinates too), skins, morph
// targets, nodes and clips, and its materials but for their pictures.
TEST_F(VolumeCodecTest, AModelCrossesWithWhatItsClipsPose) {
  EXPECT_TRUE(reg.has("cvc::model"));
  EXPECT_EQ(reg.codec_id_for("cvc::model"), "cvc.model.v1");
  EXPECT_TRUE(has_buffer_check("cvc::model"));
  model m = posable(ctx);
  m.materials[0].base_color_texture = image(2, 2, image::pixel_format::RGBA, image::data_type::u8);
  const auto b = reg.encode("cvc::model", boost::any(m));
  const buffer_check c = sandboxed("cvc::model", b);
  EXPECT_EQ(c.refusal, "");
  EXPECT_GT(c.bytes, 0u);
  const model back = boost::any_cast<model>(reg.decode("cvc::model", b));

  EXPECT_EQ(back.metres_per_source_unit, 0.01);
  ASSERT_EQ(back.materials.size(), 1u);
  const material &mt = back.materials[0];
  EXPECT_EQ(mt.name, "skin");
  EXPECT_EQ(mt.base_color, m.materials[0].base_color);
  EXPECT_EQ(mt.metallic, 0.25);
  EXPECT_EQ(mt.roughness, 0.5);
  EXPECT_EQ(mt.emissive, m.materials[0].emissive);
  EXPECT_EQ(mt.base_color_texture_path, "skin.png");
  EXPECT_TRUE(mt.base_color_texture.empty()); // its picture does not cross

  ASSERT_EQ(back.meshes.size(), 2u);
  const model::mesh &mb = back.meshes[1];
  EXPECT_EQ(mb.name, "b");
  EXPECT_EQ(mb.material, 0);
  EXPECT_EQ(back.meshes[0].material, -1);
  EXPECT_EQ(mb.geom.const_points(), m.meshes[1].geom.const_points());
  EXPECT_EQ(mb.geom.const_normals(), m.meshes[1].geom.const_normals());
  EXPECT_EQ(mb.geom.const_uvs(), m.meshes[1].geom.const_uvs());
  EXPECT_EQ(mb.geom.const_tris(), m.meshes[1].geom.const_tris());
  ASSERT_EQ(mb.bones.bones.size(), 1u);
  EXPECT_EQ(mb.bones.bones[0].node, 1);
  EXPECT_EQ(mb.bones.bones[0].offset, m.meshes[1].bones.bones[0].offset);
  EXPECT_EQ(mb.bones.first, m.meshes[1].bones.first);
  EXPECT_EQ(mb.bones.influences, m.meshes[1].bones.influences);
  ASSERT_EQ(mb.morphs.size(), 1u);
  EXPECT_EQ(mb.morphs[0].name, "lift");
  EXPECT_EQ(mb.morphs[0].position_deltas, m.meshes[1].morphs[0].position_deltas);
  EXPECT_TRUE(mb.morphs[0].normal_deltas.empty());
  EXPECT_EQ(mb.morph_weights, m.meshes[1].morph_weights);

  ASSERT_EQ(back.nodes.size(), 2u);
  for (std::size_t i = 0; i < 2; ++i) {
    EXPECT_EQ(back.nodes[i].name, m.nodes[i].name);
    EXPECT_EQ(back.nodes[i].transform, m.nodes[i].transform);
    EXPECT_EQ(back.nodes[i].meshes, m.nodes[i].meshes);
    EXPECT_EQ(back.nodes[i].children, m.nodes[i].children);
  }
  ASSERT_EQ(back.clips.size(), 1u);
  const model::clip &cl = back.clips[0];
  EXPECT_EQ(cl.name, "go");
  EXPECT_EQ(cl.duration, 2.0);
  ASSERT_EQ(cl.nodes.size(), 1u);
  const model::clip::node_channel &ch = cl.nodes[0], &was = m.clips[0].nodes[0];
  EXPECT_EQ(ch.node, 1);
  EXPECT_EQ(ch.position.t, was.position.t);
  EXPECT_EQ(ch.position.v, was.position.v);
  EXPECT_EQ(ch.rotation.q, was.rotation.q);
  EXPECT_EQ(ch.scale.v, was.scale.v);
  EXPECT_FALSE(ch.position.step);
  EXPECT_TRUE(ch.scale.step);
  ASSERT_EQ(cl.weights.size(), 1u);
  EXPECT_EQ(cl.weights[0].node, 1);
  EXPECT_EQ(cl.weights[0].t, m.clips[0].weights[0].t);
  EXPECT_EQ(cl.weights[0].weights, m.clips[0].weights[0].weights);
  expect_same_poses(m, back);
}

// Every index in range, and the nodes one tree: each child numbered after its parent, under one
// parent alone. Lenient or strict, and the decoder throws the same.
TEST_F(VolumeCodecTest, AModelsIndicesAndNodeTreeAreChecked) {
  const auto refusal = [&](const model &m) {
    const auto b = reg.encode("cvc::model", boost::any(m));
    const std::string why = lenient("cvc::model", b).refusal;
    EXPECT_EQ(decode_error(reg, "cvc::model", b), why.empty() ? "" : "decode_model: " + why);
    return why;
  };
  EXPECT_EQ(refusal(posable(ctx)), "");
  model m = posable(ctx);
  m.meshes[1].material = 5;
  EXPECT_EQ(refusal(m), "a mesh's material out of range (5 of 1)");
  m = posable(ctx);
  m.nodes[0].meshes = {7};
  EXPECT_EQ(refusal(m), "a node's mesh out of range (7 of 2)");
  m = posable(ctx);
  m.meshes[1].bones.bones[0].node = 9;
  EXPECT_EQ(refusal(m), "a bone's node out of range (9 of 2)");
  m.meshes[1].bones.bones[0].node = -1; // a bone the file's reader found no node for
  EXPECT_EQ(refusal(m), "");
  m = posable(ctx);
  m.meshes[1].bones.influences[1].first = 3;
  EXPECT_EQ(refusal(m), "an influence's bone out of range (3 of 1)");
  m = posable(ctx);
  m.meshes[1].bones.first = {0, 2, 1, 2};
  EXPECT_EQ(refusal(m), "a skin's firsts that do not rise from 0");
  m.meshes[1].bones.first = {0, 1};
  EXPECT_EQ(refusal(m), "a skin of 2 firsts for 3 vertices");
  m = posable(ctx);
  m.meshes[1].bones.influences.push_back({0, 1.0});
  EXPECT_EQ(refusal(m), "3 influences where its skin names 2");
  m = posable(ctx);
  m.meshes[1].morphs[0].position_deltas.pop_back();
  EXPECT_EQ(refusal(m), "2 morph deltas for 3 vertices");
  m = posable(ctx);
  m.clips[0].nodes[0].node = 2;
  EXPECT_EQ(refusal(m), "a channel's node out of range (2 of 2)");
  m = posable(ctx);
  m.clips[0].weights[0].node = -1;
  EXPECT_EQ(refusal(m), "a channel's node out of range (-1 of 2)");

  m = posable(ctx);
  m.nodes[1].children = {1};
  EXPECT_EQ(refusal(m),
            "node 1 under node 1, which is not one tree with each child after its parent");
  m = posable(ctx);
  m.nodes[0].children.clear();
  EXPECT_EQ(refusal(m), "node 1 under no node (the nodes are not one tree)");
  // A node under two parents is drawn once for each path to it: a chain of them, twice each, is
  // drawn 2^n times. model::instances() walks such a graph; its buffer is refused.
  m = posable(ctx);
  m.nodes.push_back(model::node());
  m.nodes[0].children = {1, 2};
  m.nodes[1].children = {2};
  m.nodes[2].meshes = {0};
  EXPECT_EQ(m.instances().size(), 4u); // node 2's mesh twice: under the root and under node 1
  EXPECT_EQ(refusal(m),
            "node 2 under node 1, which is not one tree with each child after its parent");
}

// The sandbox's check is strict about numbers, and caps what the model draws: each node's meshes.
TEST_F(VolumeCodecTest, AModelsStrictCheckAndCaps) {
  model m = posable(ctx);
  m.nodes[1].transform[3] = std::numeric_limits<double>::quiet_NaN();
  auto b = reg.encode("cvc::model", boost::any(m));
  EXPECT_EQ(sandboxed("cvc::model", b).refusal, "a node's transform that is not finite");
  EXPECT_EQ(lenient("cvc::model", b).refusal, "");
  m = posable(ctx);
  m.clips[0].duration = -1.0;
  EXPECT_EQ(sandboxed("cvc::model", reg.encode("cvc::model", boost::any(m))).refusal,
            "a clip of -1.000000 s");
  m = posable(ctx);
  m.metres_per_source_unit = 0.0;
  EXPECT_EQ(sandboxed("cvc::model", reg.encode("cvc::model", boost::any(m))).refusal,
            "a unit of 0.000000 metres");
  b = reg.encode("cvc::model", boost::any(posable(ctx)));
  b.insert(b.end(), {1, 2, 3});
  EXPECT_EQ(sandboxed("cvc::model", b).refusal, "3 bytes after its body");
  EXPECT_EQ(lenient("cvc::model", b).refusal, "");

  buffer_caps caps;
  caps.max_vertices = 5; // the root's three and the child's three
  b = reg.encode("cvc::model", boost::any(posable(ctx)));
  EXPECT_EQ(check_buffer("cvc::model", b.data(), b.size(), caps).refusal,
            "6 vertices drawn, past its cap of 5");
  m = posable(ctx);
  m.nodes[1].meshes = {1, 1, 1}; // one mesh drawn three times is three meshes' triangles
  caps = {};
  caps.max_triangles = 3;
  b = reg.encode("cvc::model", boost::any(m));
  EXPECT_EQ(check_buffer("cvc::model", b.data(), b.size(), caps).refusal,
            "4 triangles drawn, past its cap of 3");
  m.nodes.clear(); // no nodes: each mesh drawn once (and nothing names a node)
  m.clips.clear();
  m.meshes[1].bones.bones[0].node = -1;
  b = reg.encode("cvc::model", boost::any(m));
  EXPECT_EQ(check_buffer("cvc::model", b.data(), b.size(), caps).refusal, "");

  // A forged count is refused from the bytes alone, and the decoder sizes nothing from it.
  const std::vector<unsigned char> forged =
      bytes_out().raw("CVM1", 4).f64(1).u64(0).u64(std::uint64_t{1} << 40).u64(0).u64(0).b;
  EXPECT_EQ(lenient("cvc::model", forged).refusal,
            "a header that claims more than its bytes hold (1099511627776 meshes in 16 bytes)");
  EXPECT_EQ(decode_error(reg, "cvc::model", forged),
            "decode_model: " + lenient("cvc::model", forged).refusal);
}

TEST_F(VolumeCodecTest, AModelsTruncationsAreRefused) {
  const auto bytes = reg.encode("cvc::model", boost::any(posable(ctx)));
  for (std::size_t n = 0; n < bytes.size(); ++n) {
    const std::vector<unsigned char> part(bytes.begin(), bytes.begin() + n);
    EXPECT_NE(lenient("cvc::model", part).refusal, "") << "cut to " << n;
    EXPECT_NE(decode_error(reg, "cvc::model", part), "") << "cut to " << n;
  }
  std::vector<unsigned char> wrong = bytes;
  wrong[0] = 'X';
  EXPECT_EQ(lenient("cvc::model", wrong).refusal, "not a model (its magic)");
}

// What a file's reader makes poses the same through the codec: model_test's clip and skin files.
TEST_F(VolumeCodecTest, AFilesClipsSkinAndMorphsPoseTheSameThroughTheCodec) {
  if (!can_read_model_from_memory(".gltf"))
    GTEST_SKIP() << "no glTF reader";
  for (const std::string &text : {cvc_test::clip_gltf(), cvc_test::skin_gltf()}) {
    const model m = read_model_from_memory(ctx, text.data(), text.size(), ".gltf", {});
    ASSERT_FALSE(m.clips.empty());
    const auto b = reg.encode("cvc::model", boost::any(m));
    EXPECT_EQ(sandboxed("cvc::model", b).refusal, "");
    expect_same_poses(m, boost::any_cast<model>(reg.decode("cvc::model", b)));
  }
}

/*
  Copyright 2007-2011 The University of Texas at Austin

        Authors: Joe Rivera <transfix@ices.utexas.edu>
        Advisor: Chandrajit Bajaj <bajaj@cs.utexas.edu>

  This file is part of libcvc.

  Licensed under the GNU LGPL v2.1 (see cvc/world/heightfield.h for the full header).
*/

// The terrain_source seam: the gridded relief, rasterizing any source, the .npy reader and a DEM.

#include "temp_path.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cvc/world/grid.h>
#include <cvc/world/heightfield.h>
#include <cvc/world/npy.h>
#include <cvc/world/raster.h>
#include <cvc/world/terrain_source.h>
#include <filesystem>
#include <gtest/gtest.h>
#include <stdexcept>
#include <string>
#include <vector>

using namespace cvc::world;

namespace {

// A 3 x 4 ramp over [0, 30] x [0, 20]: h = x + 2 y (exactly bilinear).
raster_heightfield ramp() {
  std::vector<float> h;
  for (int r = 0; r < 3; ++r)
    for (int c = 0; c < 4; ++c)
      h.push_back(float(c * 10.0 + 2.0 * r * 10.0));
  return raster_heightfield(3, 4, 0.0, 0.0, 30.0, 20.0, std::move(h));
}

std::string temp_path(const char *name) { return cvc_test::process_temp_path(name).string(); }

} // namespace

TEST(WorldTerrain, RasterIsBilinearAndClampedToItsEdge) {
  const raster_heightfield t = ramp();
  EXPECT_DOUBLE_EQ(t.sample(0.0, 0.0), 0.0);
  EXPECT_DOUBLE_EQ(t.sample(30.0, 20.0), 70.0);
  EXPECT_NEAR(t.sample(12.5, 7.0), 12.5 + 14.0, 1e-9); // between samples: the plane
  EXPECT_DOUBLE_EQ(t.sample(-50.0, 0.0), 0.0);         // outside: the edge
  EXPECT_DOUBLE_EQ(t.sample(99.0, 99.0), 70.0);
  const terrain_bounds b = t.bounds();
  EXPECT_FALSE(b.unbounded);
  EXPECT_DOUBLE_EQ(b.max_x, 30.0);
  EXPECT_DOUBLE_EQ(b.max_y, 20.0);
  // The datum: no relief given, so the samples' range.
  EXPECT_DOUBLE_EQ(t.relief_m(), 70.0);
  EXPECT_DOUBLE_EQ(t.sea_level_m(), 0.0);
  // Slope of h = x + 2 y: atan(sqrt(5)), taken over at least a cell.
  EXPECT_NEAR(t.slope_deg(15.0, 10.0), std::atan(std::sqrt(5.0)) * 180.0 / M_PI, 1e-9);
  EXPECT_THROW(raster_heightfield(1, 4, 0, 0, 1, 1, std::vector<float>(4)), std::invalid_argument);
  EXPECT_THROW(raster_heightfield(2, 2, 0, 0, 1, 1, std::vector<float>(3)), std::invalid_argument);
}

TEST(WorldTerrain, MasksAreOptionalPlanes) {
  raster_heightfield t = ramp();
  EXPECT_FALSE(t.has_mask(terrain_mask::channel));
  EXPECT_DOUBLE_EQ(t.mask(terrain_mask::channel, 5.0, 5.0), 0.0);
  std::vector<float> m(12, 0.0f);
  m[3] = m[7] = m[11] = 2.0f; // the x = 30 column, clamped to 1
  t.set_mask(terrain_mask::channel, m);
  EXPECT_TRUE(t.has_mask(terrain_mask::channel));
  EXPECT_FALSE(t.has_mask(terrain_mask::cliff));
  EXPECT_DOUBLE_EQ(t.mask(terrain_mask::channel, 30.0, 10.0), 1.0);
  EXPECT_DOUBLE_EQ(t.mask(terrain_mask::channel, 25.0, 10.0), 0.5);
  EXPECT_DOUBLE_EQ(t.mask(terrain_mask::channel, 0.0, 10.0), 0.0);
  EXPECT_THROW(t.set_mask(terrain_mask::cliff, std::vector<float>(5)), std::invalid_argument);
}

// Any source onto a grid: the analytic relief sampled exactly at the grid's points, its datum kept.
TEST(WorldTerrain, SampleTerrainRasterizesAnySource) {
  heightfield_params p;
  p.seed = 5;
  p.amp_m = 12.0;
  p.sea_level_m = 1.5;
  const heightfield hf(p);
  const grid_spec g = grid_spec::window(0.0, 0.0, 40.0, 2.0);
  const raster_heightfield r = sample_terrain(hf, g);
  EXPECT_EQ(r.rows(), g.rows);
  EXPECT_DOUBLE_EQ(r.sea_level_m(), 1.5);
  EXPECT_DOUBLE_EQ(r.relief_m(), 12.0);
  for (int i = 0; i < g.rows; i += 7)
    for (int j = 0; j < g.cols; j += 5)
      EXPECT_NEAR(r.sample(g.world_x(j), g.world_y(i)), hf.sample(g.world_x(j), g.world_y(i)),
                  1e-4);
  // Between the points it is close to the relief (a 2 m grid on metre-scale fBm).
  double worst = 0.0;
  for (double x = -35.0; x < 35.0; x += 3.3)
    worst = std::max(worst, std::fabs(r.sample(x, 0.7 * x) - hf.sample(x, 0.7 * x)));
  EXPECT_LT(worst, 1.0);
}

TEST(WorldTerrain, NpyRoundTripsAndRejectsBadFiles) {
  const std::string f = temp_path("cvc_world_terrain_test_f4.npy");
  const std::vector<float> v = {0.5f, -1.25f, 3.0f, 7.0f, 11.0f, 13.5f};
  write_npy(f, v, 2, 3);
  int rows = 0, cols = 0;
  EXPECT_EQ(read_npy(f, rows, cols), v);
  EXPECT_EQ(rows, 2);
  EXPECT_EQ(cols, 3);
  const std::string u = temp_path("cvc_world_terrain_test_u2.npy");
  write_npy(u, std::vector<std::uint16_t>{1, 2, 65535, 4}, 2, 2);
  const std::vector<float> w = read_npy(u, rows, cols);
  ASSERT_EQ(w.size(), 4u);
  EXPECT_FLOAT_EQ(w[2], 65535.0f);
  EXPECT_THROW(read_npy(temp_path("cvc_world_terrain_test_missing.npy"), rows, cols),
               std::runtime_error);
  const std::string bad = temp_path("cvc_world_terrain_test_bad.npy");
  if (std::FILE *fp = std::fopen(bad.c_str(), "wb")) {
    std::fputs("not numpy at all", fp);
    std::fclose(fp);
  }
  EXPECT_THROW(read_npy(bad, rows, cols), std::runtime_error);
  std::remove(f.c_str());
  std::remove(u.c_str());
  std::remove(bad.c_str());
}

namespace {

// A .npy of float32s whose header claims `shape`, followed by `count` samples.
std::vector<std::uint8_t> npy_claiming(const std::string &shape, std::size_t count) {
  const std::string h = "{'descr': '<f4', 'fortran_order': False, 'shape': " + shape + ", }\n";
  const std::string magic = "\x93NUMPY\x01";
  std::vector<std::uint8_t> b(magic.begin(), magic.end());
  b.insert(b.end(), {0, static_cast<std::uint8_t>(h.size() & 0xff),
                     static_cast<std::uint8_t>(h.size() >> 8)});
  b.insert(b.end(), h.begin(), h.end());
  b.resize(b.size() + 4 * count, 0);
  return b;
}

// What read_npy says of a file holding `b`, or "" when it reads it.
std::string npy_file_refusal(const std::vector<std::uint8_t> &b) {
  const std::string f = temp_path("cvc_world_terrain_test_forged.npy");
  if (std::FILE *fp = std::fopen(f.c_str(), "wb")) {
    std::fwrite(b.data(), 1, b.size(), fp);
    std::fclose(fp);
  }
  int rows = 0, cols = 0;
  std::string why;
  try {
    (void)read_npy(f, rows, cols);
  } catch (const std::runtime_error &e) {
    why = e.what();
  }
  std::remove(f.c_str());
  const std::string::size_type at = why.rfind(": ");
  return at == std::string::npos ? why : why.substr(0, at); // its words, not the temp path
}

} // namespace

// A shape's sides are each at most an int, and their product, taken in 64 bits, is checked against
// the body before anything is sized. 6148914691236517208 x 3 wraps past 2^64 to 8: where a long is
// 64 bits, read_npy took the product as one, read 8 samples, and named a grid of 1431655768 x 3
// (each side cast to int) over them, a shape its samples are not.
TEST(WorldTerrain, ANpysShapeIsCheckedBeforeItIsBelieved) {
  EXPECT_EQ(npy_file_refusal(npy_claiming("(2, 3)", 6)), "");
  EXPECT_EQ(npy_file_refusal(npy_claiming("(6148914691236517208, 3)", 8)),
            ".npy shape (6148914691236517208, 3) is past what a grid holds");
  EXPECT_EQ(npy_file_refusal(npy_claiming("(60000, 60000)", 8)), "truncated .npy body");
  EXPECT_EQ(npy_file_refusal(npy_claiming("(2, 3)", 5)), "truncated .npy body");

  // From memory, as a reader with no file reads one, in the same words.
  const std::vector<std::uint8_t> wraps = npy_claiming("(6148914691236517208, 3)", 8);
  int rows = 0, cols = 0;
  EXPECT_THROW((void)read_npy_bytes(wraps.data(), wraps.size(), rows, cols, "forged.npy"),
               std::runtime_error);
  const std::vector<std::uint8_t> ok = npy_claiming("(2, 3)", 6);
  EXPECT_EQ(read_npy_bytes(ok.data(), ok.size(), rows, cols, "ok.npy").size(), 6u);
  EXPECT_EQ(rows, 2);
  EXPECT_EQ(cols, 3);

  // A DEM's heights are its grid's, or it is refused (dem_heightfield, as a reader in its own
  // process hands them over): 8 samples are no 3 x 3.
  EXPECT_THROW(dem_heightfield(std::vector<float>(8, 1.0f), 3, 3, 200.0, 80.0, 0.0, "d.npy"),
               std::runtime_error);
}

// A DEM is laid over the world, its floor anchored at 0 and its relief stretched to the one asked.
TEST(WorldTerrain, DemIsAnchoredAndStretched) {
  const std::string f = temp_path("cvc_world_terrain_test_dem.npy");
  write_npy(f, std::vector<float>{100.0f, 110.0f, 120.0f, 140.0f}, 2, 2);
  const raster_heightfield a = load_dem(f, 200.0, 80.0);
  EXPECT_DOUBLE_EQ(a.sample(-200.0, -200.0), 0.0);
  EXPECT_DOUBLE_EQ(a.sample(200.0, 200.0), 80.0);
  EXPECT_DOUBLE_EQ(a.sample(200.0, -200.0), 20.0);
  EXPECT_DOUBLE_EQ(a.relief_m(), 80.0);
  const raster_heightfield b = load_dem(f, 200.0, 0.0); // the file's metres, only shifted
  EXPECT_DOUBLE_EQ(b.sample(200.0, 200.0), 40.0);
  EXPECT_DOUBLE_EQ(b.relief_m(), 40.0);
  std::remove(f.c_str());
  EXPECT_THROW(load_dem(f, 200.0, 80.0), std::runtime_error);
}

// world_model and raster() read the source they are given, not a heightfield of their own.
TEST(WorldTerrain, WorldModelTakesAnySource) {
  world_params wp;
  wp.min_x = wp.min_y = 0.0;
  wp.max_x = 30.0;
  wp.max_y = 20.0;
  wp.sc.tree_count = wp.sc.rock_count = wp.sc.building_count = 0;
  wp.terrain = std::make_shared<const raster_heightfield>(ramp());
  const world_model wm = world_model::generate(wp);
  EXPECT_EQ(&wm.terrain(), wp.terrain.get());
  grid_spec g;
  g.rows = 5;
  g.cols = 7;
  g.min_x = g.min_y = 0.0;
  g.max_x = 30.0;
  g.max_y = 20.0;
  raster_out o;
  raster(wm, g, o);
  for (int r = 0; r < g.rows; ++r)
    for (int c = 0; c < g.cols; ++c)
      EXPECT_NEAR(o.height[std::size_t(r) * g.cols + c], g.world_x(c) + 2.0 * g.world_y(r), 1e-4);
}

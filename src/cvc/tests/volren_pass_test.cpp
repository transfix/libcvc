/*
  Copyright 2026 The University of Texas at Austin
  This file is part of libcvc.
  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/
// cvc::volren::render_pass: a frame raycast a few pixels at a time. Whatever the step budgets, the
// thread count or the preview, the finished pass is byte-identical to raycaster::render(); before
// that its frame holds what has run and nothing else; it stops when cancelled; and it runs as a
// sliced job on the app's scheduler, cooperatively and threaded.
#include <chrono>
#include <cmath>
#include <cstring>
#include <cvc/core/app.h>
#include <cvc/core/sliced_task.h>
#include <cvc/volren/raycaster.h>
#include <cvc/volume/volume.h>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using cvc::volren::camera;
using cvc::volren::frame;
using cvc::volren::isosurface;
using cvc::volren::light;
using cvc::volren::pass_options;
using cvc::volren::raycaster;
using cvc::volren::render_pass;
using cvc::volren::transfer_function;
using cvc::volren::transfer_point;
using cvc::volren::volume_settings;

namespace {

// Not a multiple of the 32-pixel tile on either axis, so the edge tiles are partial.
constexpr int kW = 61;
constexpr int kH = 47;

cvc::volume makeSphereVolume(cvc::app &ctx, unsigned n) {
  cvc::volume vol(ctx, cvc::dimension(n, n, n), cvc::Float,
                  cvc::bounding_box(-0.5, -0.5, -0.5, 0.5, 0.5, 0.5));
  for (unsigned k = 0; k < n; ++k)
    for (unsigned j = 0; j < n; ++j)
      for (unsigned i = 0; i < n; ++i) {
        const double x = -0.5 + double(i) * vol.XSpan();
        const double y = -0.5 + double(j) * vol.YSpan();
        const double z = -0.5 + double(k) * vol.ZSpan();
        vol(i, j, k, 1.0 - std::sqrt(x * x + y * y + z * z));
      }
  return vol;
}

// A shaded transfer function, an isosurface and a light: the gradient, isosurface and shading
// paths all run.
void setUp(cvc::app &ctx, raycaster &rc, int threads) {
  camera c;
  c.eye = {0.4, 0.3, 3.0};
  c.focal = {0.0, 0.0, 0.0};
  c.up = {0.0, 1.0, 0.0};
  c.projection = camera::projection_type::perspective;
  c.vfov_degrees = 30.0;
  c.width = kW;
  c.height = kH;
  rc.view() = c;
  rc.settings().steps = 96;
  rc.settings().threads = threads;
  rc.settings().two_sided_lighting = true;
  light l;
  l.direction = {0.0, 0.0, 1.0};
  rc.settings().lights.push_back(l);
  transfer_function tf;
  tf.add(transfer_point{0.0, 0.9f, 0.6f, 0.3f, 0.f});
  tf.add(transfer_point{1.0, 0.9f, 0.6f, 0.3f, 0.6f});
  volume_settings vs;
  vs.tf = tf;
  isosurface iso;
  iso.value = 0.6;
  iso.opacity = 0.5f;
  vs.isosurfaces.push_back(iso);
  rc.add_volume(makeSphereVolume(ctx, 24), vs);
}

bool sameBytes(const frame &a, const frame &b) {
  if (a.color.width() != b.color.width() || a.color.height() != b.color.height())
    return false;
  const std::size_t n = std::size_t(a.color.width()) * std::size_t(a.color.height());
  return std::memcmp(a.color.data(), b.color.data(), n * 4) == 0 &&
         std::memcmp(a.depth.data(), b.depth.data(), n * sizeof(float)) == 0;
}

const unsigned char *rgba(const frame &f, int x, int y) {
  return f.color.data() + (std::size_t(y) * std::size_t(f.color.width()) + std::size_t(x)) * 4;
}

float depthAt(const frame &f, int x, int y) {
  return reinterpret_cast<const float *>(
      f.depth.data())[std::size_t(y) * std::size_t(f.depth.width()) + std::size_t(x)];
}

bool clearAt(const frame &f, int x, int y) {
  const unsigned char *p = rgba(f, x, y);
  return p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 0 && std::isinf(depthAt(f, x, y));
}

class VolrenPassTest : public ::testing::Test {
protected:
  cvc::app ctx;
};

} // namespace

TEST_F(VolrenPassTest, AnyBudgetMatchesRender) {
  for (const int threads : {1, 0}) {
    raycaster rc(ctx);
    setUp(ctx, rc, threads);
    const frame want = rc.render();
    for (const std::size_t budget : {std::size_t(1), std::size_t(7), std::size_t(100),
                                     std::size_t(1024), std::size_t(5000), std::size_t(0)}) {
      std::unique_ptr<render_pass> pass = rc.begin_render();
      ASSERT_EQ(pass->width(), kW);
      ASSERT_EQ(pass->height(), kH);
      double last = 0.0;
      int steps = 0;
      while (!pass->step(budget)) {
        ++steps;
        ASSERT_GE(pass->progress(), last);
        last = pass->progress();
        ASSERT_LT(steps, kW * kH + 2);
      }
      EXPECT_TRUE(pass->done());
      EXPECT_FALSE(pass->cancelled());
      EXPECT_FALSE(pass->failed());
      EXPECT_EQ(pass->progress(), 1.0);
      EXPECT_EQ(std::string(pass->phase()), "done");
      EXPECT_EQ(pass->status(), "raycast 61x47");
      EXPECT_TRUE(sameBytes(pass->image(), want)) << "threads " << threads << " budget " << budget;
      const frame got = pass->take();
      EXPECT_TRUE(sameBytes(got, want));
    }
  }
}

TEST_F(VolrenPassTest, PreviewShowsFirstAndTheEndIsTheSame) {
  for (const int threads : {1, 0}) {
    raycaster rc(ctx);
    setUp(ctx, rc, threads);
    const frame want = rc.render();

    pass_options opt;
    opt.preview = 4;
    std::unique_ptr<render_pass> pass = rc.begin_render(opt);
    EXPECT_EQ(pass->preview_factor(), 4);
    EXPECT_FALSE(pass->preview_shown());
    EXPECT_EQ(std::string(pass->phase()), "preview");
    EXPECT_EQ(pass->revision(), 0u);
    // Nothing has run: the frame is clear everywhere.
    for (int y = 0; y < kH; ++y)
      for (int x = 0; x < kW; ++x)
        ASSERT_TRUE(clearAt(pass->image(), x, y)) << x << "," << y;

    // The preview is 15x12 = 180 pixels; a pixel at a time, it shows before the full raster runs.
    int steps = 0;
    while (!pass->preview_shown()) {
      ASSERT_FALSE(pass->step(1));
      ASSERT_LT(++steps, 1000);
    }
    EXPECT_EQ(std::string(pass->phase()), "raycast");
    EXPECT_GT(pass->revision(), 0u);
    EXPECT_GT(pass->progress(), 0.0);
    EXPECT_LT(pass->progress(), 0.1);
    // The stand-in covers the sphere: the centre is not clear, and has the finished picture's
    // colour to within the preview's coarseness; a corner, which misses the volume, stays clear of
    // colour.
    const unsigned char *c = rgba(pass->image(), kW / 2, kH / 2);
    const unsigned char *w = rgba(want, kW / 2, kH / 2);
    EXPECT_GT(int(c[3]), 0);
    for (int k = 0; k < 4; ++k)
      EXPECT_NEAR(int(c[k]), int(w[k]), 40) << "channel " << k;
    EXPECT_EQ(int(rgba(pass->image(), 0, 0)[3]), 0);
    EXPECT_FALSE(std::isinf(depthAt(pass->image(), kW / 2, kH / 2)));

    while (!pass->step(threads == 1 ? 50 : 2000)) {
    }
    EXPECT_TRUE(sameBytes(pass->image(), want)) << "threads " << threads;
  }
}

TEST_F(VolrenPassTest, UnmarchedPixelsAreClear) {
  raycaster rc(ctx);
  setUp(ctx, rc, 1);
  const frame want = rc.render();
  std::unique_ptr<render_pass> pass = rc.begin_render();
  ASSERT_FALSE(pass->step(100));
  // Tile 0 is x 0..31, y 0..31, marched row by row: rows 0-2 and four pixels of row 3 have run.
  const frame &f = pass->image();
  for (int y = 0; y < 3; ++y)
    for (int x = 0; x < 32; ++x) {
      ASSERT_EQ(std::memcmp(rgba(f, x, y), rgba(want, x, y), 4), 0) << x << "," << y;
      ASSERT_EQ(depthAt(f, x, y), depthAt(want, x, y));
    }
  for (int x = 0; x < 4; ++x)
    EXPECT_EQ(std::memcmp(rgba(f, x, 3), rgba(want, x, 3), 4), 0);
  EXPECT_TRUE(clearAt(f, 4, 3));
  EXPECT_TRUE(clearAt(f, kW / 2, kH / 2));
  EXPECT_TRUE(clearAt(f, 40, 0)); // tile 1
  EXPECT_NEAR(pass->progress(), 100.0 / double(kW * kH), 1e-12);
  EXPECT_EQ(pass->status(), "raycast 3%");
}

TEST_F(VolrenPassTest, CancelEndsThePass) {
  for (const int threads : {1, 0}) {
    raycaster rc(ctx);
    setUp(ctx, rc, threads);
    std::unique_ptr<render_pass> pass = rc.begin_render();
    ASSERT_FALSE(pass->step(64));
    const double before = pass->progress();
    std::thread([&] { pass->cancel(); }).join();
    EXPECT_TRUE(pass->step(64));
    EXPECT_TRUE(pass->done());
    EXPECT_TRUE(pass->cancelled());
    EXPECT_EQ(std::string(pass->phase()), "cancelled");
    EXPECT_EQ(pass->status(), "cancelled");
    EXPECT_GE(pass->progress(), before);
    EXPECT_TRUE(pass->step(0)); // stays done
    EXPECT_ANY_THROW(pass->take());
  }
}

// step_until() marches to a deadline rather than a pixel count: whatever the deadline, the frame
// is render()'s; a deadline already past still marches (at least one ray); one far off finishes.
TEST_F(VolrenPassTest, StepUntilKeepsADeadline) {
  using steady = std::chrono::steady_clock;
  for (const int threads : {1, 0}) {
    raycaster rc(ctx);
    setUp(ctx, rc, threads);
    const frame want = rc.render();
    for (const int preview : {1, 4}) {
      cvc::volren::pass_options opt;
      opt.preview = preview;
      std::unique_ptr<render_pass> pass = rc.begin_render(opt);
      const std::size_t before = pass->pixels_marched();
      // (With the pool, the least a call marches is a slab of tiles: here the whole raster.)
      bool fin = pass->step_until(steady::now() - std::chrono::seconds(1));
      EXPECT_GT(pass->pixels_marched(), before) << "a late call still marches";
      if (threads == 1) {
        EXPECT_FALSE(fin);
        EXPECT_LE(pass->pixels_marched(), before + 16) << "a late call marches a few rays";
      }
      int calls = 0;
      while (!fin) {
        fin = pass->step_until(steady::now() + std::chrono::microseconds(200));
        ASSERT_LT(++calls, kW * kH + 2);
      }
      EXPECT_EQ(std::string(pass->phase()), "done");
      EXPECT_TRUE(sameBytes(pass->image(), want))
          << "threads " << threads << " preview " << preview;
    }
    std::unique_ptr<render_pass> whole = rc.begin_render();
    EXPECT_TRUE(whole->step_until(steady::now() + std::chrono::hours(1)));
    EXPECT_TRUE(sameBytes(whole->image(), want)) << "threads " << threads;
  }
}

TEST_F(VolrenPassTest, BeginThrowsWhereRenderDoes) {
  raycaster rc(ctx);
  EXPECT_ANY_THROW(rc.begin_render()); // no volumes
  setUp(ctx, rc, 1);
  rc.settings().steps = 0;
  EXPECT_ANY_THROW(rc.begin_render());
}

TEST_F(VolrenPassTest, RunsAsASlicedJob) {
  for (const auto mode : {cvc::sliced_threading::cooperative, cvc::sliced_threading::threaded}) {
    raycaster rc(ctx);
    setUp(ctx, rc, 0);
    const frame want = rc.render();
    pass_options opt;
    opt.preview = 8;
    std::shared_ptr<render_pass> pass = rc.begin_render(opt);
    cvc::sliced_task_options o;
    o.kind = "volren";
    o.subject = "test";
    o.threading = mode;
    o.slice_ms = 1.0;
    int finished = 0;
    o.on_done = [&](cvc::sliced_job &) { ++finished; };
    std::string why;
    const int pid = cvc::schedule_sliced_job(ctx, pass, o, &why);
    ASSERT_GE(pid, 0) << why;
    ASSERT_TRUE(cvc::wait_sliced_job(ctx, pid, 120.0));
    EXPECT_EQ(finished, 1);
    EXPECT_TRUE(pass->done());
    EXPECT_TRUE(sameBytes(pass->image(), want));
  }
}

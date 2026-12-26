/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// canvas_bench: what a canvas's builder does a frame (docs/roadmap/ARIADNE_CANVAS.md 13.4, CV1b).
// For each case it prints the work (shapes and vertices built anew or placed: counts that do not
// vary with the machine, which the tests assert) and the time a frame (which does, so it is
// printed here and recorded in the PRs, never asserted).
//
//   still      4096 shapes (rounded rects, stroked circles, curved paths, texts), unchanged:
//              built once, then kept and placed each frame
//   moved      2000 shapes, each moved by its transform alone every frame
//   batch      one sprites batch of 10,000 instances, its `at` written once a frame and read
//              back through the state tree (the write, the read, the build, the map into px)
//   paragraph  a text of 1000 runs wrapped at 400 px, laid out anew each frame
//   raster     the coverage rasterizer as a terminal runs it when a canvas changed (CV3): the
//              still shapes, and a sprites batch of 10,000, mapped into a box and rasterized with
//              a terminal's budget at its sizes: 80 x 48 (half-blocks, 80 x 24 cells), 800 x 480
//              (Kitty, 10 x 20 px cells), 1448 x 724 (Kitty's million-pixel cap) and 1920 x 1080
//              (Sixel, which has no cap); at most 20 frames each
//
//   canvas_bench [--frames N] [--smoke]
//
// --smoke runs each case for 2 frames at small sizes and fails when a build did not do what its
// case expects, so the bench cannot rot between real runs.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/canvas.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <string>
#include <string_view>
#include <vector>

using namespace cvc::ariadne;

namespace {

using Clock = std::chrono::steady_clock;

double ms_since(Clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

// Frame times: the first (a full build) apart, then the least, the median and the mean.
struct Times {
  std::vector<double> ms;
  void print(const char *what) const {
    if (ms.empty())
      return;
    std::vector<double> rest(ms.begin() + 1, ms.end());
    if (rest.empty())
      rest = ms;
    std::sort(rest.begin(), rest.end());
    double sum = 0.0;
    for (double v : rest)
      sum += v;
    std::printf("  %-9s first %8.3f ms; then least %8.3f, median %8.3f, mean %8.3f ms\n", what,
                ms.front(), rest.front(), rest[rest.size() / 2], sum / rest.size());
  }
};

void print_work(const CanvasBuildStats &s) {
  std::printf("  work      shapes built %zu, placed %zu; vertices built %zu, placed %zu\n",
              s.shapes_built, s.shapes_placed, s.vertices_built, s.vertices_placed);
}

CanvasShape parsed(const std::string &name, const CanvasLeaves &leaves) {
  std::vector<std::string> warns;
  CanvasShape s = parse_canvas_shape(name, leaves, warns);
  if (!warns.empty())
    std::fprintf(stderr, "canvas_bench: %s\n", warns.front().c_str());
  return s;
}

std::string num(double v) {
  char b[32];
  std::snprintf(b, sizeof b, "%.3f", v);
  return b;
}

// Shape i of a mixed list on a grid 64 across, 10 units a cell.
CanvasShape mixed(int i) {
  const double x = (i % 64) * 10.0, y = (i / 64) * 10.0;
  char name[16];
  std::snprintf(name, sizeof name, "s%05d", i);
  switch (i % 4) {
  case 0:
    return parsed(name, {{"kind", "rect"},
                         {"x", num(x)},
                         {"y", num(y)},
                         {"w", "8"},
                         {"h", "6"},
                         {"r", "2"},
                         {"fill", "#2a78d6"}});
  case 1:
    return parsed(name, {{"kind", "circle"},
                         {"cx", num(x + 4)},
                         {"cy", num(y + 4)},
                         {"r", "3.5"},
                         {"stroke", "#eda100"},
                         {"width", "1"}});
  case 2:
    return parsed(name, {{"kind", "path"},
                         {"d", "M" + num(x) + " " + num(y) + " c2 6 6 6 8 0 z"},
                         {"fill", "linear-gradient(90deg, #e34948, #ffffff)"}});
  default:
    return parsed(name, {{"kind", "text"}, {"x", num(x)}, {"y", num(y)}, {"text", "label"}});
  }
}

int fail(const char *what) {
  std::fprintf(stderr, "canvas_bench: %s\n", what);
  return 1;
}

int still(int frames, int count) {
  std::vector<CanvasShape> shapes;
  for (int i = 0; i < count; ++i)
    shapes.push_back(mixed(i));
  CanvasBuilder builder;
  CanvasBuildOptions opt;
  opt.px_per_unit = 2.0;
  Times t;
  CanvasBuildStats last;
  std::size_t vertices = 0;
  for (int f = 0; f < frames; ++f) {
    std::vector<std::string> warns;
    const Clock::time_point t0 = Clock::now();
    const CanvasGeometry g = builder.build(shapes, opt, warns);
    t.ms.push_back(ms_since(t0));
    last = builder.stats();
    vertices = g.vertices;
    if (f > 0 && (last.shapes_built != 0 || last.shapes_placed != static_cast<std::size_t>(count)))
      return fail("still: an unchanged shape was built again");
  }
  std::printf("still: %d shapes, %zu vertices, %d frames\n", count, vertices, frames);
  print_work(last);
  t.print("time");
  return 0;
}

int moved(int frames, int count) {
  std::vector<CanvasShape> shapes;
  for (int i = 0; i < count; ++i)
    shapes.push_back(mixed((i / 2) * 4 + i % 2)); // rounded rects and stroked circles
  CanvasBuilder builder;
  CanvasBuildOptions opt;
  opt.px_per_unit = 2.0;
  Times t;
  CanvasBuildStats last;
  for (int f = 0; f < frames; ++f) {
    std::vector<CanvasShape> now = shapes; // as a frame's read hands them over
    for (std::size_t i = 0; i < now.size(); ++i) {
      const double a = 0.05 * f + 0.001 * static_cast<double>(i);
      now[i].transform =
          CanvasAffine{std::cos(a), std::sin(a), -std::sin(a), std::cos(a), 3.0 * f, 2.0 * f};
    }
    std::vector<std::string> warns;
    const Clock::time_point t0 = Clock::now();
    const CanvasGeometry g = builder.build(std::move(now), opt, warns);
    t.ms.push_back(ms_since(t0));
    last = builder.stats();
    if (f > 0 && last.shapes_built != 0)
      return fail("moved: a shape moved by its transform alone was built again");
    if (g.order.size() != static_cast<std::size_t>(count))
      return fail("moved: a shape was left out");
  }
  std::printf("moved: %d shapes, each moved a frame, %d frames\n", count, frames);
  print_work(last);
  t.print("time");
  return 0;
}

int batch(int frames, int count) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  root("game.shapes.s.kind").value("sprites");
  root("game.shapes.s.src").value("sheet");
  root("game.shapes.s.sheet").value("4,2");
  root("game.shapes.s.w").value("8");
  root("game.shapes.s.h").value("8");
  root("game.shapes.s.frames").value("0 1 2 3 4 5 6 7");
  root("game.shapes.s.angles").value("0 15 30");
  // Each frame's `at`, made before the clock starts: the program's own work.
  std::vector<std::string> at(2);
  for (int f = 0; f < 2; ++f) {
    at[f].reserve(static_cast<std::size_t>(count) * 14);
    for (int i = 0; i < count; ++i)
      at[f] += num((i % 100) * 6.0 + f) + "," + num((i / 100) * 6.0 + f) + " ";
  }
  CanvasBuilder builder;
  CanvasBuildOptions opt;
  const CanvasAffine map = canvas_view_map(1280, 720, {0, 0, 640, 360}, CanvasFit::Contain, false);
  opt.px_per_unit = map.max_scale();
  Times write, read, build, box;
  CanvasBuildStats last;
  for (int f = 0; f < frames; ++f) {
    Clock::time_point t0 = Clock::now();
    root("game.shapes.s.at").value(at[f % 2]);
    write.ms.push_back(ms_since(t0));
    std::vector<std::string> warns;
    t0 = Clock::now();
    std::vector<CanvasShape> shapes = read_canvas(app, "game", warns);
    read.ms.push_back(ms_since(t0));
    t0 = Clock::now();
    const CanvasGeometry g = builder.build(std::move(shapes), opt, warns);
    build.ms.push_back(ms_since(t0));
    t0 = Clock::now();
    const std::vector<CanvasPrim> px = canvas_prims_in_box(g.prims, map);
    box.ms.push_back(ms_since(t0));
    last = builder.stats();
    if (!warns.empty())
      return fail(warns.front().c_str());
    if (f > 0 &&
        (last.shapes_built != 1 || last.vertices_built != 4 * static_cast<std::size_t>(count)))
      return fail("batch: a write to at did more than make the batch's quads again");
    if (px.size() != 1 ||
        std::get<CanvasSprites>(px[0].what).quads.size() != 8 * static_cast<std::size_t>(count))
      return fail("batch: the batch's instances were not all drawn");
  }
  std::printf("batch: one sprites batch of %d instances, its at written a frame, %d frames\n",
              count, frames);
  print_work(last);
  write.print("write");
  read.print("read");
  build.print("build");
  box.print("into px");
  return 0;
}

int paragraph(int frames, int count) {
  CanvasLeaves leaves = {{"kind", "text"}, {"wrap", "400"}, {"size", "13"}};
  const char *const styles[] = {"", "bold", "italic", "code"};
  for (int i = 0; i < count; ++i) {
    const std::string at = "runs." + std::to_string(i);
    leaves.emplace_back(at + ".text", "word" + std::to_string(i) + (i % 7 == 0 ? " and " : " "));
    leaves.emplace_back(at + ".style", styles[i % 4]);
    if (i % 50 == 0)
      leaves.emplace_back(at + ".href", "https://example.org/" + std::to_string(i));
  }
  const std::vector<CanvasShape> shapes = {parsed("p", leaves)};
  if (shapes[0].runs.size() != static_cast<std::size_t>(count))
    return fail("paragraph: its runs were not all read");
  Times t;
  std::size_t pieces = 0;
  float height = 0.0f;
  for (int f = 0; f < frames; ++f) {
    std::vector<std::string> warns;
    const Clock::time_point t0 = Clock::now();
    const CanvasGeometry g = build_canvas(shapes, CanvasBuildOptions(), warns);
    t.ms.push_back(ms_since(t0));
    if (g.prims.size() != 1)
      return fail("paragraph: it was not laid out");
    const auto &text = std::get<CanvasText>(g.prims[0].what);
    pieces = text.pieces.size();
    height = text.box_h;
  }
  std::printf("paragraph: %d runs wrapped at 400 px: %zu pieces, %.0f px tall, %d frames\n", count,
              pieces, height, frames);
  t.print("layout");
  return 0;
}

int raster(int frames, int count, int sprites) {
  std::vector<CanvasShape> shapes;
  for (int i = 0; i < count; ++i)
    shapes.push_back(mixed(i));
  std::string at;
  for (int i = 0; i < sprites; ++i)
    at += num((i % 100) * 6.0) + "," + num((i / 100) * 6.0) + " ";
  const std::vector<CanvasShape> batch = {parsed("s", {{"kind", "sprites"},
                                                       {"src", "sheet"},
                                                       {"sheet", "4,2"},
                                                       {"w", "8"},
                                                       {"h", "8"},
                                                       {"frames", "0 1 2 3 4 5 6 7"},
                                                       {"at", at}})};
  // The sheet: 4 x 2 cells of 8 x 8 px, a checker of two colours.
  std::vector<std::uint8_t> sheet(32 * 16 * 4);
  for (int y = 0; y < 16; ++y)
    for (int x = 0; x < 32; ++x) {
      std::uint8_t *p = &sheet[static_cast<std::size_t>(y * 32 + x) * 4];
      const bool on = ((x / 4) + (y / 4)) % 2 == 0;
      p[0] = on ? 230 : 40;
      p[1] = 120;
      p[2] = on ? 40 : 230;
      p[3] = 255;
    }
  const CanvasImageLookup lookup = [&](const std::string &name, int &w, int &h,
                                       const std::uint8_t *&px) {
    if (name != "sheet")
      return false;
    w = 32;
    h = 16;
    px = sheet.data();
    return true;
  };
  struct Box {
    const char *what;
    int w, h;
  };
  const Box boxes[] = {{"half-blocks", 80, 48},
                       {"kitty", 800, 480},
                       {"kitty cap", 1448, 724},
                       {"sixel", 1920, 1080}};
  const std::size_t budget = std::size_t(1) << 24; // FtxuiBackend's: a frame's worth
  frames = std::min(frames, 20);
  for (const Box &b : boxes) {
    const CanvasAffine map = canvas_view_map(static_cast<float>(b.w), static_cast<float>(b.h),
                                             {0, 0, 640, 640}, CanvasFit::Contain, false);
    CanvasBuildOptions opt;
    opt.px_per_unit = map.max_scale();
    std::vector<std::string> warns;
    const CanvasGeometry still_g = build_canvas(shapes, opt, warns);
    const CanvasGeometry batch_g = build_canvas(batch, opt, warns);
    if (!warns.empty())
      return fail(warns.front().c_str());
    const struct {
      const char *what;
      const CanvasGeometry *g;
    } cases[] = {{"shapes", &still_g}, {"sprites", &batch_g}};
    for (const auto &c : cases) {
      Times into, ras;
      bool cut = false;
      for (int f = 0; f < frames; ++f) {
        Clock::time_point t0 = Clock::now();
        const std::vector<CanvasPrim> prims = canvas_prims_in_box(c.g->prims, map);
        into.ms.push_back(ms_since(t0));
        std::vector<std::string> w;
        t0 = Clock::now();
        const std::vector<std::uint8_t> px =
            rasterize_canvas(prims, b.w, b.h, CanvasColor{0, 0, 0, 0}, lookup, &w, budget);
        ras.ms.push_back(ms_since(t0));
        cut = cut || !w.empty();
        if (px.size() != static_cast<std::size_t>(b.w) * b.h * 4)
          return fail("raster: the picture is not the box's size");
      }
      std::printf("raster: %d %s at %d x %d (%s), %d frames%s\n", c.g == &still_g ? count : sprites,
                  c.what, b.w, b.h, b.what, frames, cut ? ", cut short at the budget" : "");
      into.print("into px");
      ras.print("raster");
    }
  }
  return 0;
}

} // namespace

int main(int argc, char **argv) {
  int frames = 100;
  bool smoke = false;
  for (int i = 1; i < argc; ++i) {
    const std::string_view a = argv[i];
    if (a == "--smoke")
      smoke = true;
    else if (a == "--frames" && i + 1 < argc)
      frames = std::max(2, std::atoi(argv[++i]));
    else
      return fail("usage: canvas_bench [--frames N] [--smoke]");
  }
  if (smoke)
    frames = 2;
  const int k = smoke ? 10 : 1;
  int bad = 0;
  bad += still(frames, 4096 / k);
  bad += moved(frames, 2000 / k);
  bad += batch(frames, 10000 / k);
  bad += paragraph(frames, 1000 / k);
  bad += raster(frames, 4096 / k, 10000 / k);
  return bad == 0 ? 0 : 1;
}

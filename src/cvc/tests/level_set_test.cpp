/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::level_set_segmentation (cvc/volume/level_set.h, docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md
// §2.4 V6): T1 the legacy libraries' own level-set functions (tools/volrover-goldens), T3 known
// shapes, T5 bad input, T6 independent calls and apps, T7 resumable, its labels while it runs, T8
// the parameter table.

#include "resumable_harness.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/volume/level_set.h>
#include <cvc/volume/level_set_params.h>
#include <cvc/volume/volume.h>
#include <fstream>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using cvc::level_set_mode;
using cvc::level_set_params;
using cvc::level_set_result;

const std::string kRepo = CVC_REPO_DIR;
const std::string kInputs = kRepo + "/tools/volrover-goldens/inputs/levelset/";
const std::string kGoldens = kRepo + "/src/cvc/tests/data/volrover-goldens/levelset/";

std::string read_bytes(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

cvc::volume bytes_volume(cvc::app &app, const std::string &bytes, int n) {
  return cvc::volume(app, reinterpret_cast<const unsigned char *>(bytes.data()),
                     cvc::dimension(n, n, n), cvc::UChar,
                     cvc::bounding_box(0.0, 0.0, 0.0, n - 1.0, n - 1.0, n - 1.0));
}

// An n^3 volume of `outside`, with a ball of radius r about its middle at `inside` and, when
// `core` is given, a smaller ball in it; +-`noise` on every voxel, from a fixed generator.
cvc::volume ball(cvc::app &app, int n, double r, double outside, double inside, double noise,
                 double core = -1.0, cvc::data_type type = cvc::Float) {
  cvc::volume v(app, cvc::dimension(n, n, n), type,
                cvc::bounding_box(-1.0, 0.0, 2.0, 1.0, 4.0, 3.0));
  unsigned s = 11;
  const double c = (n - 1) / 2.0;
  for (int z = 0; z < n; ++z)
    for (int y = 0; y < n; ++y)
      for (int x = 0; x < n; ++x) {
        s = 1664525u * s + 1013904223u;
        const double d = std::sqrt((x - c) * (x - c) + (y - c) * (y - c) + (z - c) * (z - c));
        const double at = d >= r ? outside : core >= 0.0 && d < r / 2 ? core : inside;
        v(x, y, z, at + noise * (2.0 * (double(s) / 4294967296.0) - 1.0));
      }
  return v;
}

// Starting balls that fit a small volume.
level_set_params small_start(level_set_mode mode, int iterations) {
  level_set_params p;
  p.mode = mode;
  p.iterations = iterations;
  p.functions = 2;
  p.init_radius = 4;
  p.init_band = 2;
  p.init_gap = 3;
  return p;
}

bool same_voxels(const cvc::volume &a, const cvc::volume &b) {
  return a.XDim() == b.XDim() && a.YDim() == b.YDim() && a.ZDim() == b.ZDim() &&
         a.voxelType() == b.voxelType() &&
         std::memcmp(*a, *b, std::size_t(a.XDim()) * a.YDim() * a.ZDim() * a.voxelSize()) == 0;
}

bool same_result(const level_set_result &a, const level_set_result &b) {
  if (!same_voxels(a.labels, b.labels) || a.fields.size() != b.fields.size() ||
      a.counts != b.counts || a.means != b.means || a.mode != b.mode ||
      a.iterations != b.iterations || a.changed != b.changed)
    return false;
  for (std::size_t f = 0; f < a.fields.size(); ++f)
    if (!same_voxels(a.fields[f], b.fields[f]))
      return false;
  return true;
}

std::string error_of(const std::function<void()> &f) {
  try {
    f();
  } catch (const cvc::level_set_error &e) {
    return e.what();
  }
  return "(nothing thrown)";
}

// ---- T1: the legacy libraries' level sets ------------------------------------------------------

struct legacy_case {
  const char *name;
  level_set_params params;
};

// tools/volrover-goldens/make_inputs.py's LEVELSET_CASES, on inputs/levelset/phantom.u8 (30^3).
std::vector<legacy_case> legacy_cases() {
  std::vector<legacy_case> out{
      {"two_phase", small_start(level_set_mode::two_phase, 12)},
      {"two_phase_pulls", small_start(level_set_mode::two_phase, 8)},
      {"higher_order", small_start(level_set_mode::higher_order, 12)},
      {"multiphase_2", small_start(level_set_mode::multiphase, 12)},
      {"multiphase_3", small_start(level_set_mode::multiphase, 4)},
  };
  level_set_params &pulls = out[1].params;
  pulls.mu = 100.0;
  pulls.nu = 40.0;
  pulls.lambda1 = 1.5;
  pulls.lambda2 = 0.75;
  pulls.epsilon = 1.5;
  pulls.delta_t = 0.02;
  out[3].params.seed = 7;
  out[4].params.functions = 3;
  for (legacy_case &c : out)
    c.params.volrover_quirks = true;
  return out;
}

// The port with the legacy's arithmetic gives its functions: bit for bit where the C library's atan
// is the one the goldens were made with. Another's last bit moves a mean, and so every voxel a
// little each step; near a ridge of the re-initialised distance a few may then move further
// (make_goldens.py's LEVELSET_TOLERANCE is the same rule).
TEST(LevelSetLegacy, TheFunctionsAreVolumeRovers) {
  cvc::app app;
  const std::string bytes = read_bytes(kInputs + "phantom.u8");
  constexpr int n = 30;
  ASSERT_EQ(bytes.size(), std::size_t(n * n * n)) << kInputs << "phantom.u8";
  const cvc::volume v = bytes_volume(app, bytes, n);
  for (const legacy_case &c : legacy_cases()) {
    SCOPED_TRACE(c.name);
    const std::string golden = read_bytes(kGoldens + c.name + ".f32");
    const level_set_result r = cvc::level_set_segmentation(app, v, c.params);
    const std::size_t voxels = bytes.size();
    ASSERT_EQ(golden.size(), r.fields.size() * voxels * sizeof(float));
    std::vector<float> want(r.fields.size() * voxels);
    std::memcpy(want.data(), golden.data(), golden.size());
    std::size_t exact = 0, apart = 0, sides = 0;
    double worst = 0.0;
    for (std::size_t i = 0; i < want.size(); ++i) {
      const double got = r.fields[i / voxels](i % voxels), d = std::abs(got - want[i]);
      exact += d == 0.0;
      apart += d > 1e-2;
      sides += (got >= 0.0) != (want[i] >= 0.0f) && std::abs(want[i]) > 1e-2;
      worst = std::max(worst, d);
    }
    EXPECT_EQ(sides, 0u) << "every voxel is on the legacy's side of every function";
    EXPECT_LE(apart, want.size() / 100);
    EXPECT_LE(worst, 1.0) << "voxels apart, at the worst";
    std::cout << "[ T1  ] " << c.name << ": " << exact << " of " << want.size()
              << " values exactly the legacy's, the worst " << worst << " apart\n";
  }
}

// ---- T3: known shapes --------------------------------------------------------------------------

TEST(LevelSet, ABallInNoise) {
  cvc::app app;
  constexpr int n = 32;
  const double r = 9.0;
  const cvc::volume v = ball(app, n, r, -40.0, 110.0, 30.0);
  for (level_set_mode mode : {level_set_mode::two_phase, level_set_mode::higher_order}) {
    SCOPED_TRACE(cvc::to_string(mode));
    const level_set_result s = cvc::level_set_segmentation(app, v, small_start(mode, 15));
    EXPECT_EQ(s.mode, mode);
    EXPECT_EQ(s.iterations, 15);
    ASSERT_EQ(s.fields.size(), 1u);
    ASSERT_EQ(s.counts.size(), 2u);
    ASSERT_EQ(s.means.size(), 2u);
    // The labels: bytes in the input's box. Which side is inside is the run's to choose.
    EXPECT_EQ(s.labels.voxelType(), cvc::UChar);
    EXPECT_EQ(s.labels.boundingBox(), v.boundingBox());
    EXPECT_EQ(s.fields[0].boundingBox(), v.boundingBox());
    EXPECT_EQ(s.fields[0].voxelType(), cvc::Float);
    const double c = (n - 1) / 2.0;
    const int middle = int(s.labels(n / 2, n / 2, n / 2));
    std::size_t wrong = 0, sums = 0;
    for (int z = 0; z < n; ++z)
      for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
          const double d = std::sqrt((x - c) * (x - c) + (y - c) * (y - c) + (z - c) * (z - c));
          wrong += (int(s.labels(x, y, z)) == middle) != (d < r);
          sums += int(s.labels(x, y, z)) != (s.fields[0](x, y, z) >= 0.0);
        }
    EXPECT_EQ(wrong, 0u) << "every voxel on its side of the ball";
    EXPECT_EQ(sums, 0u) << "a label is its function's sign";
    EXPECT_EQ(s.counts[0] + s.counts[1], std::size_t(n) * n * n);
    EXPECT_LT(s.changed, 50u) << "it has all but settled";
    // The means are in the volume's own units.
    EXPECT_NEAR(s.means[middle], 110.0, 2.0);
    EXPECT_NEAR(s.means[1 - middle], -40.0, 2.0);
    // Each function's 0, between voxels, is at the ball's surface: along x through its middle.
    const auto phi = [&](int x) { return s.fields[0](x, n / 2, n / 2); };
    for (int out : {1, -1}) {
      int x = n / 2;
      while (x > 0 && x < n - 1 && (phi(x) >= 0.0) == (phi(x + out) >= 0.0))
        x += out;
      const double at = x + out * phi(x) / (phi(x) - phi(x + out));
      EXPECT_NEAR(std::abs(at - c), r, 0.6);
    }
  }
}

TEST(LevelSet, PhasesOfThreeIntensities) {
  cvc::app app;
  constexpr int n = 32;
  const cvc::volume v = ball(app, n, 11.0, 20.0, 120.0, 8.0, 230.0);
  level_set_params p = small_start(level_set_mode::multiphase, 20);
  const level_set_result s = cvc::level_set_segmentation(app, v, p);
  ASSERT_EQ(s.fields.size(), 2u);
  ASSERT_EQ(s.counts.size(), 4u);
  std::size_t total = 0;
  for (std::size_t c : s.counts)
    total += c;
  EXPECT_EQ(total, std::size_t(n) * n * n);
  // A voxel's phase is the functions' signs as bits, function 0 the highest.
  std::size_t wrong = 0;
  for (std::size_t i = 0; i < total; ++i)
    wrong += int(s.labels(i)) != 2 * (s.fields[0](i) >= 0.0) + (s.fields[1](i) >= 0.0);
  EXPECT_EQ(wrong, 0u);
  // The background is told from what is in it, and every phase holds its own voxels' mean.
  EXPECT_NE(int(s.labels(1, 1, 1)), int(s.labels(n / 2, n / 2, n / 2)));
  std::vector<double> sum(4, 0.0);
  for (std::size_t i = 0; i < total; ++i)
    sum[int(s.labels(i))] += v(i);
  for (int k = 0; k < 4; ++k)
    EXPECT_NEAR(s.means[k], s.counts[k] ? sum[k] / s.counts[k] : 0.0, 1e-6);
  // Another jitter of the starting balls, another start.
  p.iterations = 0;
  const level_set_result a = cvc::level_set_segmentation(app, v, p);
  p.seed = 1;
  const level_set_result b = cvc::level_set_segmentation(app, v, p);
  EXPECT_FALSE(same_voxels(a.fields[0], b.fields[0]));
}

TEST(LevelSet, NoStepsKeepTheStartingBalls) {
  cvc::app app;
  const cvc::volume v = ball(app, 24, 6.0, 0.0, 1.0, 0.0);
  const level_set_result s =
      cvc::level_set_segmentation(app, v, small_start(level_set_mode::two_phase, 0));
  EXPECT_EQ(s.iterations, 0);
  EXPECT_EQ(s.changed, 0u);
  // phi is the radius less the distance to a centre, within a ball's band: at most the radius.
  double top = -1e9, low = 1e9;
  for (std::size_t i = 0; i < 24u * 24u * 24u; ++i) {
    top = std::max(top, s.fields[0](i));
    low = std::min(low, s.fields[0](i));
  }
  EXPECT_LE(top, 4.0);
  EXPECT_GE(top, 3.0);
  EXPECT_GE(low, -2.01);
  EXPECT_GT(s.counts[1], 200u); // about 4/3 pi 4^3 a ball
}

// The result does not depend on how the input's values are held, or scaled: bytes, and floats a
// thousandth of them.
TEST(LevelSet, TheInputsUnitsDoNotMatter) {
  cvc::app app;
  const cvc::volume a = ball(app, 24, 7.0, 30.0, 200.0, 20.0, -1.0, cvc::UChar);
  cvc::volume b(app, a.voxel_dimensions(), cvc::Double, a.boundingBox());
  for (std::size_t i = 0; i < 24u * 24u * 24u; ++i)
    b(i, a(i) / 1000.0 - 5.0);
  const level_set_params p = small_start(level_set_mode::two_phase, 6);
  const level_set_result x = cvc::level_set_segmentation(app, a, p);
  const level_set_result y = cvc::level_set_segmentation(app, b, p);
  EXPECT_TRUE(same_voxels(x.labels, y.labels));
  for (int k = 0; k < 2; ++k)
    if (x.counts[k])
      EXPECT_NEAR(y.means[k], x.means[k] / 1000.0 - 5.0, 1e-9);
  // Far from 0, where float has no room for the values' differences, and across its whole range.
  for (const auto &[scale, offset] : {std::pair(0.05, 1e9), std::pair(4e36, -4e38)}) {
    for (std::size_t i = 0; i < 24u * 24u * 24u; ++i)
      b(i, a(i) * scale + offset);
    EXPECT_TRUE(same_voxels(x.labels, cvc::level_set_segmentation(app, b, p).labels))
        << "times " << scale << " plus " << offset;
  }
}

// cancel() and live_labels() may be called while another thread takes the result.
TEST(LevelSet, CancelAndLiveLabelsWhileItIsTaken) {
  cvc::app app;
  const cvc::volume v = ball(app, 24, 7.0, 30.0, 200.0, 20.0);
  const level_set_params p = small_start(level_set_mode::two_phase, 1);
  const level_set_result want = cvc::level_set_segmentation(app, v, p);
  for (int round = 0; round < 20; ++round) {
    cvc::level_set_stepper s(app, v, p);
    ASSERT_TRUE(s.step(0));
    std::atomic<bool> reading{false}, taken{false};
    std::thread other([&] {
      while (!taken) {
        s.cancel();
        const auto l = s.live_labels();
        if (l)
          EXPECT_EQ(l->XDim(), 24u);
        reading = true;
      }
    });
    while (!reading)
      std::this_thread::yield();
    const level_set_result r = s.take();
    taken = true;
    other.join();
    EXPECT_TRUE(same_voxels(r.labels, want.labels));
    EXPECT_FALSE(s.live_labels()) << "let go of with the run";
  }
}

// ---- T5: bad input -----------------------------------------------------------------------------

TEST(LevelSet, BadInputThrowsWithAUsefulMessage) {
  cvc::app app;
  const cvc::volume v = ball(app, 24, 6.0, 0.0, 1.0, 0.1);
  const level_set_params p = small_start(level_set_mode::two_phase, 1);
  const auto run = [&](const cvc::volume &in, const level_set_params &q) {
    return error_of([&] { cvc::level_set_segmentation(app, in, q); });
  };
  cvc::volume nan = v;
  nan(3, 4, 5, std::numeric_limits<double>::quiet_NaN());
  EXPECT_NE(run(nan, p).find("finite"), std::string::npos) << run(nan, p);
  cvc::volume wide(app, v.voxel_dimensions(), cvc::Double, v.boundingBox());
  wide(0, 0, 0, -1.5e308);
  wide(1, 0, 0, 1.5e308);
  EXPECT_NE(run(wide, p).find("too far apart"), std::string::npos) << run(wide, p);
  const std::string flat = run(ball(app, 24, 6.0, 5.0, 5.0, 0.0), p);
  EXPECT_NE(flat.find("value"), std::string::npos) << flat;
  level_set_params big = p;
  big.init_radius = 20;
  EXPECT_NE(run(v, big).find("init_radius"), std::string::npos) << run(v, big);
  for (auto [bad, key] : {std::pair<std::function<void(level_set_params &)>, const char *>{
                              [](level_set_params &q) { q.iterations = -1; }, "iterations"},
                          {[](level_set_params &q) { q.functions = 7; }, "functions"},
                          {[](level_set_params &q) { q.epsilon = 0.0; }, "epsilon"},
                          {[](level_set_params &q) { q.delta_t = std::nan(""); }, "delta_t"}}) {
    level_set_params q = p;
    bad(q);
    EXPECT_NE(run(v, q).find(key), std::string::npos) << key << ": " << run(v, q);
  }
}

// ---- T6: independent calls and apps ------------------------------------------------------------

// Two apps on two threads, each with its own run and its own live labels: what each gives is what
// it gives alone.
TEST(LevelSet, CallsAndAppsAreIndependent) {
  cvc::app a, b;
  const cvc::volume va = ball(a, 26, 8.0, 10.0, 200.0, 20.0);
  const cvc::volume vb = ball(b, 24, 6.0, 220.0, 30.0, 20.0, 120.0);
  const level_set_params pa = small_start(level_set_mode::higher_order, 5);
  level_set_params pb = small_start(level_set_mode::multiphase, 5);
  pb.seed = 3;
  const level_set_result alone_a = cvc::level_set_segmentation(a, va, pa);
  const level_set_result alone_b = cvc::level_set_segmentation(b, vb, pb);
  level_set_result ra(a), rb(b);
  std::thread ta([&] { ra = cvc::level_set_segmentation(a, va, pa); });
  std::thread tb([&] { rb = cvc::level_set_segmentation(b, vb, pb); });
  ta.join();
  tb.join();
  EXPECT_TRUE(same_result(ra, alone_a));
  EXPECT_TRUE(same_result(rb, alone_b));
}

// ---- T7: resumable -----------------------------------------------------------------------------

class LevelSetResumable : public ::testing::TestWithParam<level_set_mode> {};

TEST_P(LevelSetResumable, InSlicesItIsTheSame) {
  cvc::app app;
  const cvc::volume v = ball(app, 22, 6.0, 10.0, 200.0, 20.0, 120.0);
  const level_set_params p = small_start(GetParam(), 2);
  cvc::test::t7_subject<cvc::level_set_stepper, level_set_result> s;
  s.name = std::string("level set 22^3, ") + cvc::to_string(GetParam());
  s.make = [&] { return std::make_unique<cvc::level_set_stepper>(app, v, p); };
  s.take = [](cvc::level_set_stepper &b) { return b.take(); };
  s.equal = same_result;
  s.blocking = [&] { return cvc::level_set_segmentation(app, v, p); };
  cvc::test::run_t7(s);
}

INSTANTIATE_TEST_SUITE_P(Modes, LevelSetResumable,
                         ::testing::Values(level_set_mode::two_phase, level_set_mode::higher_order,
                                           level_set_mode::multiphase),
                         [](const auto &info) { return std::string(cvc::to_string(info.param)); });

// The labels so far: none before the starting balls', then a volume after each step, the last of
// them the result's.
TEST(LevelSet, TheLabelsSoFar) {
  cvc::app app;
  const cvc::volume v = ball(app, 24, 7.0, 10.0, 200.0, 20.0);
  const level_set_params p = small_start(level_set_mode::two_phase, 4);
  cvc::level_set_stepper s(app, v, p);
  EXPECT_EQ(s.live_labels(), nullptr);
  std::vector<std::shared_ptr<const cvc::volume>> seen;
  std::set<std::string> phases;
  while (!s.step(50)) {
    phases.insert(s.phase());
    const std::shared_ptr<const cvc::volume> now = s.live_labels();
    if (now && (seen.empty() || seen.back() != now))
      seen.push_back(now);
  }
  ASSERT_EQ(seen.size(), 5u) << "the starting balls, then each of the 4 steps";
  const std::shared_ptr<const cvc::volume> last = s.live_labels();
  const level_set_result r = s.take();
  EXPECT_EQ(s.live_labels(), nullptr);
  EXPECT_FALSE(same_voxels(*seen.front(), *seen.back()));
  EXPECT_EQ(last, seen.back());
  for (const auto &l : seen) {
    EXPECT_EQ(l->voxelType(), cvc::UChar);
    EXPECT_EQ(l->boundingBox(), v.boundingBox());
  }
  for (const char *ph : {"normalising", "starting", "reinitialising", "averaging", "evolving",
                         "labelling", "output"})
    EXPECT_TRUE(phases.count(ph)) << ph;
  EXPECT_TRUE(r.labels.boundingBox() == v.boundingBox());
}

TEST(LevelSet, ACancelledJobGivesNothing) {
  cvc::app app;
  const cvc::volume v = ball(app, 24, 7.0, 10.0, 200.0, 20.0);
  auto job = cvc::level_set_job(app, v, small_start(level_set_mode::two_phase, 50));
  for (int i = 0; i < 20; ++i)
    ASSERT_FALSE(job->step(64));
  std::thread([&] { job->cancel(); }).join();
  EXPECT_TRUE(job->step(64));
  EXPECT_TRUE(job->done());
  EXPECT_FALSE(job->has_result());
  // A failure is rethrown, and ends the job too.
  auto flat = cvc::level_set_job(app, ball(app, 24, 7.0, 1.0, 1.0, 0.0),
                                 small_start(level_set_mode::two_phase, 1));
  while (!flat->step(4096)) {
  }
  EXPECT_TRUE(flat->failed());
  EXPECT_EQ(flat->status().rfind("failed: ", 0), 0u) << flat->status();
}

// ---- T8: the parameter table -------------------------------------------------------------------

TEST(LevelSet, ParameterTable) {
  cvc::app app;
  cvc::state &keys = app.root()("ls");
  const auto seeded = cvc::params_from_state<level_set_params>(keys);
  ASSERT_TRUE(seeded.ok()) << seeded.message();
  EXPECT_EQ(keys("mode").value(), "two_phase");
  EXPECT_EQ(keys("iterations").value(), "15");
  EXPECT_EQ(keys("mu").value(), "32.5125");
  EXPECT_EQ(keys("delta_t").value(), "0.01");
  EXPECT_EQ(keys("volrover_quirks").value(), "0");
  keys("mode").value(std::string("multiphase"));
  keys("functions").value(std::string("4"));
  const auto set = cvc::params_from_state<level_set_params>(keys);
  ASSERT_TRUE(set.ok()) << set.message();
  EXPECT_EQ(set.value.mode, level_set_mode::multiphase);
  EXPECT_EQ(set.value.functions, 4);
  keys("functions").value(std::string("9"));
  EXPECT_NE(cvc::params_from_state<level_set_params>(keys).message().find("functions"),
            std::string::npos);
  for (level_set_mode m :
       {level_set_mode::two_phase, level_set_mode::higher_order, level_set_mode::multiphase}) {
    keys("functions").value(std::string("1"));
    keys("mode").value(std::string(cvc::to_string(m)));
    EXPECT_EQ(cvc::params_from_state<level_set_params>(keys).value.mode, m);
  }
}

} // namespace

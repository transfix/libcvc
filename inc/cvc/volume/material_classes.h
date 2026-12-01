/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Material classification of a volume by expectation maximization: the volume's values as a
// mixture of Gaussians, one per material, fitted to its histogram, each material given a role from
// the data (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V11b). It is the classification
// step of Sangmin Park's PEDetection (2006, UT LGPL-2.1: EM.cpp and Initialization.cpp), without
// what made it fail on current scans (docs/MATERIAL_CLASSES.md): there, the
// clusters' roles were read by fixed index (lungs 1-2, muscle 4, vessels 5-6), so a scan that gave
// another number of clusters got the wrong materials. Here each class's role comes from its own
// mean, and the classifier works on any volume, CT, MR or otherwise.
//
//   cvc::material_params p;                       // number of classes from the data
//   auto job = cvc::material_job(vol, p);         // vol: std::shared_ptr<const cvc::volume>
//   while (!job->step(1 << 20)) {}                // or schedule_sliced_job
//   cvc::material_classes m = job->take_result();
//   m.classes[k].mean, .sigma, .role;  *m.labels  // a UChar volume: each voxel's class
//
// The steps, each resumable a slice at a time (phase() names the one running):
//   range       the values' minimum and maximum;
//   histogram   `bins` bins over that range;
//   seeds       (init seeds) the initial values. PEDetection took the values at its gradient
//               vector flow's seed points; here the seeds are the local minima of the gradient
//               magnitude (no voxel within two voxels has a smaller one), where that flow ends in
//               uniform regions, taken on a grid of `seed_stride`, lowest gradient first. Each seed
//               keeps its value and the range of its 3 x 3 x 3 neighbourhood;
//   initialise  PEDetection's merges: seeds with the same value or nested ranges become one, the
//               more frequent value kept (RangeHistogramMergeInitialValues), then the two nearest
//               values are merged, the one at the lower gradient kept, until `classes` remain
//               (DistanceHistogramMergeInitialValues). Its second pass, which grew a region around
//               each seed inside the flow's boundary, is not ported. With init peaks, or when the
//               seeds give fewer than two values, the initial values are the smoothed histogram's
//               highest peaks instead;
//   em          the mixture fitted to the histogram, every class starting at `initial_sigma`.
//               mixing per_value, the default, is PEDetection's spatially variant model (each
//               bin keeps its own mixing weights, updated from the last): it pushes every value
//               toward one class, which cuts the value axis into crisp materials (on CT: air,
//               lung, fat, soft tissue, contrast, bone), and sometimes one material's peak into
//               two halves, which the merges below rejoin. global is the textbook model (one
//               weight per class), which on CT tends to put a broad class under the narrow
//               ones. It stops when no mean moves by more than `tolerance` of the range and no
//               variance changes by more than `tolerance` of itself (PEDetection's test looked only
//               at the first class), or after `iterations`. With classes 0, the number comes
//               from the data: once it stops, the two neighbouring classes least apart are merged
//               if their means are closer than `separation` times the wider one's sigma, and the
//               EM goes on. Without CT roles, so is the closest pair with no dip at all between
//               their means in the histogram (it never falls below the lower of the two heights
//               there: one material's peak cut in two, or a tail with no peak of its own). With CT
//               roles only near-duplicates are merged: the roles group the classes, and CT's
//               tissues are often a shallow valley apart, so merging more loses materials;
//   labels      each voxel labelled with the class most likely at its value.
//
// Roles: with roles ct (or automatic, when the values reach both -900 HU or below and 0 HU or
// above, after hu_slope and hu_intercept; MR and other data do not), each class is named by its
// mean in HU: air (below -900), lung (-900 to -400), partial_volume (-400 to -150), fat (-150 to
// -20), soft_tissue (-20 to 100: muscle, organs, unenhanced blood, clot), contrast (100 to 450:
// enhanced vessels) and bone (450 up). A role's range (role_ranges) is the union of its classes',
// so it does not matter that a material may get more than one class: on PEDetection's five FUMPE
// scans the defaults give 12 classes, 6 or 7 roles, and role ranges near the ones set by hand
// (docs/MATERIAL_CLASSES.md). Without roles a class's role is empty and its index
// orders it by mean, darkest first.
//
// No statics, no globals: a stepper keeps everything in itself.

#ifndef CVC_VOLUME_MATERIAL_CLASSES_H
#define CVC_VOLUME_MATERIAL_CLASSES_H

#include <boost/describe/enum.hpp>
#include <cstddef>
#include <cstdint>
#include <cvc/core/param_table.h>
#include <cvc/core/result_job.h>
#include <limits>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace cvc {
class volume;

enum class material_init { seeds, peaks };
#ifndef SWIG
BOOST_DESCRIBE_ENUM(material_init, seeds, peaks)
#endif

enum class material_mixing { per_value, global };
#ifndef SWIG
BOOST_DESCRIBE_ENUM(material_mixing, per_value, global)
#endif

enum class material_roles { automatic, ct, none };
#ifndef SWIG
BOOST_DESCRIBE_ENUM(material_roles, automatic, ct, none)
#endif

struct material_params {
  std::int64_t classes = 0;      // 0: as many as the initialisation finds, at most max_classes
  std::int64_t max_classes = 12; // PEDetection's: it tried 12 down to 3 and kept the first
  material_init init = material_init::seeds;
  material_mixing mixing = material_mixing::per_value; // PEDetection's
  std::int64_t bins = 256;                             // PEDetection's: its volumes were 0..255
  double initial_sigma = 0; // data units; 0: 34.64 / 255 of the range (its variance 1200)
  std::int64_t iterations = 100;
  double tolerance = 1e-6;
  double membership = 0.1; // a class's member range: where its probability is at least this
  double separation = 0.5; // with classes 0: neighbours closer than this many sigmas become one
  std::int64_t seed_stride = 2; // voxels between seed candidates along each axis
  double seed_fraction = 0.05;  // the lowest-gradient share of the candidates tested as seeds
  material_roles roles = material_roles::automatic;
  double hu_slope = 1; // value -> Hounsfield units, for roles: HU = value * slope + intercept
  double hu_intercept = 0;
};

template <> struct param_table<material_params> : param_fields<material_params> {
  using P = material_params;
  static constexpr double none = std::numeric_limits<double>::quiet_NaN();
  static constexpr auto fields = std::tuple{
      field("classes", &P::classes, range(0.0, 255.0),
            doc("the number of materials; 0 finds it from the data, at most max_classes")),
      field("max_classes", &P::max_classes, range(2.0, 255.0),
            doc("with classes 0: at most this many materials")),
      field("init", &P::init,
            doc("the initial values: seeds (uniform regions' values, PEDetection's) or peaks (the "
                "histogram's)")),
      field("mixing", &P::mixing,
            doc("per_value (PEDetection's spatially variant mixture: crisp materials) or global "
                "(one weight per class)")),
      field("bins", &P::bins, range(16.0, 65536.0), doc("histogram bins over the values' range")),
      field("initial_sigma", &P::initial_sigma, unit("data"), range(0.0, none),
            doc("every class's starting width; 0: 34.64/255 of the range, PEDetection's")),
      field("iterations", &P::iterations, range(1.0, 100000.0), doc("at most this many EM steps")),
      field("tolerance", &P::tolerance, range(0.0, 1.0),
            doc("stop when no mean moves and no variance changes by more than this share")),
      field("membership", &P::membership, range(0.0, 1.0),
            doc("a class's member range: the values where its probability is at least this")),
      field("separation", &P::separation, range(0.0, 10.0),
            doc("with classes 0: neighbouring classes closer than this many sigmas, or with no "
                "dip in the histogram between them, become one; 0 keeps them all")),
      field("seed_stride", &P::seed_stride, unit("voxel"), range(1.0, 64.0),
            doc("init seeds: voxels between seed candidates along each axis")),
      field("seed_fraction", &P::seed_fraction, range(0.0, 1.0),
            doc("init seeds: the lowest-gradient share of the candidates tested")),
      field("roles", &P::roles,
            doc("automatic (CT roles when the values look like HU), ct, or none")),
      field("hu_slope", &P::hu_slope, doc("roles: HU = value x hu_slope + hu_intercept")),
      field("hu_intercept", &P::hu_intercept, doc("roles: HU = value x hu_slope + hu_intercept")),
  };
};

// One material.
struct material_class {
  double mean = 0, sigma = 0, weight = 0; // the fitted Gaussian (data units) and its share
  double lo = 0, hi = 0;                  // the run of values around its mean where it is likeliest
  double member_lo = 0, member_hi = 0;    // where its probability is at least `membership`
  std::uint64_t voxels = 0;               // voxels labelled with it
  std::string role;                       // "lung", "contrast", ..., or "" without roles
};

// The values a role covers: the union of its classes' lo..hi.
struct material_role_range {
  std::string role;
  double lo = 0, hi = 0;
};

struct material_classes {
  std::vector<material_class> classes;  // darkest first; label k is classes[k]
  std::shared_ptr<const volume> labels; // UChar, each voxel's class
  // With CT roles, UChar: each voxel's role index (material_role_name), the same in every scan, so
  // one transfer function colours any; null without roles.
  std::shared_ptr<const volume> role_labels;
  std::vector<material_role_range> role_ranges; // in order of their lowest value
  std::string roles;                            // "ct", or "" when none were given
  std::vector<double> initial_means;            // where the EM started
  std::string init;                             // "seeds" or "peaks": what gave them
  double min = 0, max = 0;                      // the histogram's range
  std::vector<double> histogram;                // counts per bin
  std::vector<float> membership;                // bins x classes: each class's probability per bin
  std::int64_t iterations = 0;
  bool converged = false;
  std::uint64_t seeds = 0; // seeds found (init seeds)

  double bin_width() const;
  // The class most likely at `value` (the nearest bin's), or -1 outside the range.
  int class_at(double value) const;
};

// The CT roles in order (role_labels' values): air 0, lung 1, partial_volume 2, fat 3,
// soft_tissue 4, contrast 5, bone 6. material_role_name gives "" past them; material_role_index
// gives -1 for a name that is not a role.
constexpr int material_role_count = 7;
const char *material_role_name(int index);
int material_role_index(const std::string &role);

// The classification, a slice at a time: step(budget) does about `budget` voxels' work (budget 0
// runs to the end). Throws std::invalid_argument for a null or empty input or parameters out of
// range; a constant volume gives one class.
class material_stepper {
public:
  material_stepper(std::shared_ptr<const volume> in, const material_params &p);
  ~material_stepper();
  material_stepper(material_stepper &&) noexcept;
  material_stepper &operator=(material_stepper &&) noexcept;

  bool step(std::size_t budget);
  bool done() const;
  double progress() const;
  const char *phase() const;
  std::string status() const;
  material_classes take();

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

// The classification as a job (cvc/core/result_job.h): for schedule_sliced_job, a node or the DSL.
std::unique_ptr<result_job<material_classes>> material_job(std::shared_ptr<const volume> in,
                                                           const material_params &p);

// The classification run to the end, here.
material_classes classify_materials(const volume &in, const material_params &p = {});

} // namespace cvc

#endif // CVC_VOLUME_MATERIAL_CLASSES_H

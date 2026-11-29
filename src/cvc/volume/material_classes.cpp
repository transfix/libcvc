/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Material classification by EM (material_classes.h). The EM and the initial values' merges are
// PEDetection's (Sangmin Park, 2006: EM.cpp, Initialization.cpp, Control.cpp's member ranges),
// ported to a stepper; where this differs from it, the comment says so.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cvc/volume/material_classes.h>
#include <cvc/volume/volume.h>
#include <limits>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace cvc {
namespace {

constexpr double pi = 3.14159265358979323846;

// A voxel's value from the raw buffer, for the volume's type (chosen once per volume).
using getter = double (*)(const unsigned char *, std::uint64_t);
template <class T> double get(const unsigned char *raw, std::uint64_t i) {
  T v;
  std::memcpy(&v, raw + i * sizeof(T), sizeof(T));
  return static_cast<double>(v);
}

getter getter_for(data_type t) {
  switch (t) {
  case UChar:
    return &get<std::uint8_t>;
  case UShort:
    return &get<std::uint16_t>;
  case UInt:
    return &get<std::uint32_t>;
  case Float:
    return &get<float>;
  case Double:
    return &get<double>;
  case UInt64:
    return &get<std::uint64_t>;
  case Char:
    return &get<std::int8_t>;
  case Int:
    return &get<std::int32_t>;
  case Int64:
    return &get<std::int64_t>;
  default:
    throw std::invalid_argument("material_classes: a volume of an unknown voxel type");
  }
}

bool integer_type(data_type t) { return t != Float && t != Double; }

double gaussian(double x, double mean, double var) {
  return std::exp(-(x - mean) * (x - mean) / (2.0 * var)) / std::sqrt(2.0 * pi * var);
}

// CT roles by a class's mean in Hounsfield units (material_classes.h).
const char *ct_role(double hu) {
  if (hu < -900)
    return "air";
  if (hu < -400)
    return "lung";
  if (hu < -150)
    return "partial_volume";
  if (hu < -20)
    return "fat";
  if (hu < 100)
    return "soft_tissue";
  if (hu < 450)
    return "contrast";
  return "bone";
}

// An initial value: a value (in bins), the range around it (in bins), and the gradient where it
// was found (PEDetection kept the seed's location and read its gradient when merging).
struct seed {
  double value = 0;
  double lo = 0, hi = 0;
  float grad = 0;
};

} // namespace

const char *material_role_name(int index) {
  switch (index) {
  case 0:
    return "air";
  case 1:
    return "lung";
  case 2:
    return "partial_volume";
  case 3:
    return "fat";
  case 4:
    return "soft_tissue";
  case 5:
    return "contrast";
  case 6:
    return "bone";
  default:
    return "";
  }
}

int material_role_index(const std::string &role) {
  for (int i = 0; i < material_role_count; ++i)
    if (role == material_role_name(i))
      return i;
  return -1;
}

double material_classes::bin_width() const {
  return histogram.empty() ? 0.0 : (max - min) / double(histogram.size());
}

int material_classes::class_at(double value) const {
  if (classes.empty() || histogram.empty() || value < min || value > max)
    return -1;
  const std::size_t nb = histogram.size(), k = classes.size();
  std::size_t b = max > min ? std::size_t((value - min) / (max - min) * double(nb)) : 0;
  b = std::min(b, nb - 1);
  int best = 0;
  float bp = -1;
  for (std::size_t j = 0; j < k; ++j)
    if (membership[b * k + j] > bp) {
      bp = membership[b * k + j];
      best = int(j);
    }
  return best;
}

struct material_stepper::impl {
  enum class stage { range, histogram, candidates, tests, initialise, em, labels, finished };

  std::shared_ptr<const volume> in;
  material_params p;
  const unsigned char *raw = nullptr;
  getter value_of = nullptr;
  std::uint64_t nx = 0, ny = 0, nz = 0, n = 0;
  stage st = stage::range;
  std::uint64_t cursor = 0;

  // The histogram: bin b covers [vmin + b w, vmin + (b+1) w); for an integer volume whose values
  // fit, one bin per value (offset 0: bin b is the value vmin + b), as PEDetection's 0..255 data.
  double vmin = 0, vmax = 0, w = 1, offset = 0;
  bool integer_bins = false;
  std::size_t bins = 0;
  std::vector<double> hist;
  std::vector<double> smooth; // smoothed(), for the merges' dip test

  // Seeds.
  std::vector<std::pair<float, std::uint64_t>> cand;
  std::size_t tests = 0;
  std::vector<seed> seeds;
  std::uint64_t seeds_found = 0;

  // The mixture.
  std::size_t k = 0;
  std::vector<double> mu, var, mix, wts; // wts: bins x k
  std::vector<double> initial;
  std::string init_used;
  std::int64_t iter = 0, iter_k = 0; // in all, and since the class count last changed
  bool converged = false;

  // Labels.
  std::vector<std::uint8_t> bin_label;
  std::shared_ptr<volume> labels, role_labels; // role_labels: with CT roles only
  std::vector<std::uint8_t> class_role;        // each class's role index
  std::vector<std::uint64_t> counts;

  material_classes result;

  std::size_t bin_of(double v) const {
    if (integer_bins)
      return std::size_t(std::llround(v - vmin));
    const double t = (v - vmin) / w;
    return t <= 0 ? 0 : std::min(bins - 1, std::size_t(t));
  }
  double center(double b) const { return vmin + b * w + offset; }
  double bin_lo(std::size_t b) const {
    return integer_bins ? vmin + double(b) : vmin + double(b) * w;
  }
  double bin_hi(std::size_t b) const {
    return integer_bins ? vmin + double(b) : vmin + double(b + 1) * w;
  }
  double value(std::uint64_t x, std::uint64_t y, std::uint64_t z) const {
    return value_of(raw, x + nx * (y + ny * z));
  }
  // Central differences, in data units per voxel (PEDetection's gradient magnitude, unfiltered).
  float gradient(std::uint64_t x, std::uint64_t y, std::uint64_t z) const {
    const double gx = (value(x + 1, y, z) - value(x - 1, y, z)) * 0.5;
    const double gy = (value(x, y + 1, z) - value(x, y - 1, z)) * 0.5;
    const double gz = nz > 1 ? (value(x, y, z + 1) - value(x, y, z - 1)) * 0.5 : 0.0;
    return static_cast<float>(std::sqrt(gx * gx + gy * gy + gz * gz));
  }
  // Whether the classes get CT roles: asked for, or automatic and the values reach air and water.
  bool ct_roles() const {
    return p.roles == material_roles::ct ||
           (p.roles == material_roles::automatic && vmin * p.hu_slope + p.hu_intercept <= -900 &&
            vmax * p.hu_slope + p.hu_intercept >= 0);
  }
  double hist_at(double value_bin) const {
    const long b = std::lround(value_bin);
    return b < 0 || std::size_t(b) >= bins ? 0.0 : hist[std::size_t(b)];
  }

  bool step_range(std::size_t budget);
  bool step_histogram(std::size_t budget);
  bool step_candidates(std::size_t budget);
  bool step_tests(std::size_t budget);
  void initialise();
  void merge_ranges();
  void merge_nearest(std::size_t target);
  std::vector<double> smoothed(double sigma) const;
  std::vector<seed> peaks(std::size_t target) const;
  bool step_em(std::size_t budget);
  bool merge_closest();
  void finish_mixture();
  bool step_labels(std::size_t budget);
  void finish();
};

material_stepper::material_stepper(std::shared_ptr<const volume> in, const material_params &p)
    : _impl(std::make_unique<impl>()) {
  if (!in || in->XDim() == 0 || in->YDim() == 0 || in->ZDim() == 0)
    throw std::invalid_argument("material_classes: a null or empty volume");
  const std::vector<std::string> problems = params_validate(p);
  if (!problems.empty()) {
    std::string all;
    for (const auto &s : problems)
      all += (all.empty() ? "" : "; ") + s;
    throw std::invalid_argument("material_classes: " + all);
  }
  impl &d = *_impl;
  d.in = std::move(in);
  d.p = p;
  d.raw = **d.in;
  d.value_of = getter_for(d.in->voxelType());
  d.nx = d.in->XDim();
  d.ny = d.in->YDim();
  d.nz = d.in->ZDim();
  d.n = d.nx * d.ny * d.nz;
}

material_stepper::~material_stepper() = default;
material_stepper::material_stepper(material_stepper &&) noexcept = default;
material_stepper &material_stepper::operator=(material_stepper &&) noexcept = default;

bool material_stepper::impl::step_range(std::size_t budget) {
  if (cursor == 0) {
    vmin = std::numeric_limits<double>::infinity();
    vmax = -vmin;
  }
  const std::uint64_t end = budget ? std::min(n, cursor + budget) : n;
  for (; cursor < end; ++cursor) {
    const double v = value_of(raw, cursor);
    if (v < vmin)
      vmin = v;
    if (v > vmax)
      vmax = v;
  }
  if (cursor < n)
    return false;
  const auto requested = std::size_t(p.bins);
  integer_bins = integer_type(in->voxelType()) && vmax - vmin + 1 <= double(requested);
  if (integer_bins) {
    bins = std::size_t(vmax - vmin + 1);
    w = 1;
    offset = 0;
  } else {
    bins = requested;
    w = vmax > vmin ? (vmax - vmin) / double(bins) : 1.0;
    offset = 0.5 * w;
  }
  hist.assign(bins, 0.0);
  cursor = 0;
  st = stage::histogram;
  return true;
}

bool material_stepper::impl::step_histogram(std::size_t budget) {
  const std::uint64_t end = budget ? std::min(n, cursor + budget) : n;
  for (; cursor < end; ++cursor)
    hist[bin_of(value_of(raw, cursor))] += 1.0;
  if (cursor < n)
    return false;
  cursor = 0;
  const bool can_seed =
      p.init == material_init::seeds && nx >= 5 && ny >= 5 && (nz == 1 || nz >= 5);
  st = vmax > vmin && can_seed ? stage::candidates : stage::initialise;
  return true;
}

// Seed candidates on the stride grid inside a 2-voxel border: their gradients. Then the lowest
// `seed_fraction` of them go on to the local-minimum test.
bool material_stepper::impl::step_candidates(std::size_t budget) {
  const std::uint64_t s = std::uint64_t(p.seed_stride);
  const std::uint64_t z0 = nz == 1 ? 0 : 2, z1 = nz == 1 ? 1 : nz - 2;
  const std::uint64_t cx = (nx - 4 + s - 1) / s, cy = (ny - 4 + s - 1) / s,
                      cz = (z1 - z0 + s - 1) / s, total = cx * cy * cz;
  const std::uint64_t end =
      budget ? std::min(total, cursor + std::max<std::uint64_t>(1, budget / 6)) : total;
  for (; cursor < end; ++cursor) {
    const std::uint64_t i = cursor % cx, j = (cursor / cx) % cy, kk = cursor / (cx * cy);
    const std::uint64_t x = 2 + i * s, y = 2 + j * s, z = z0 + kk * s;
    cand.emplace_back(gradient(x, y, z), x + nx * (y + ny * z));
  }
  if (cursor < total)
    return false;
  // The lowest `seed_fraction` of the candidates, and at least 2048 of them (all, in a small
  // volume).
  const std::size_t keep =
      std::max<std::size_t>(std::min<std::size_t>(cand.size(), 2048),
                            std::size_t(std::ceil(double(cand.size()) * p.seed_fraction)));
  if (keep < cand.size()) {
    std::nth_element(cand.begin(), cand.begin() + std::ptrdiff_t(keep), cand.end());
    cand.resize(keep);
  }
  std::sort(cand.begin(), cand.end()); // lowest gradient first, then by index: deterministic
  cursor = 0;
  st = stage::tests;
  return true;
}

// The local-minimum test (PEDetection's IsLocalMin: no voxel in the 5 x 5 x 5 window has a smaller
// gradient), and for a seed, its value and its 3 x 3 x 3 range (FindMinMaxNeighbor), kept once per
// value (AddInitialValue).
bool material_stepper::impl::step_tests(std::size_t budget) {
  const std::size_t end =
      budget ? std::min(cand.size(), tests + std::max<std::size_t>(1, budget / 750)) : cand.size();
  for (; tests < end; ++tests) {
    const float g = cand[tests].first;
    const std::uint64_t idx = cand[tests].second;
    const std::uint64_t x = idx % nx, y = (idx / nx) % ny, z = idx / (nx * ny);
    const long zr = nz == 1 ? 0 : 2;
    bool minimum = true;
    for (long c = -zr; c <= zr && minimum; ++c)
      for (long b = -2; b <= 2 && minimum; ++b)
        for (long a = -2; a <= 2; ++a) {
          if (!a && !b && !c)
            continue;
          const std::uint64_t xx = x + a, yy = y + b, zz = z + c;
          // The 5-window can reach the outermost voxels, where there is no central difference.
          if (xx == 0 || yy == 0 || xx + 1 >= nx || yy + 1 >= ny ||
              (nz > 1 && (zz == 0 || zz + 1 >= nz)))
            continue;
          if (gradient(xx, yy, zz) < g) {
            minimum = false;
            break;
          }
        }
    if (!minimum)
      continue;
    ++seeds_found;
    double lo = std::numeric_limits<double>::infinity(), hi = -lo;
    const long zr1 = nz == 1 ? 0 : 1;
    for (long c = -zr1; c <= zr1; ++c)
      for (long b = -1; b <= 1; ++b)
        for (long a = -1; a <= 1; ++a) {
          const double v = value(x + a, y + b, z + c);
          lo = std::min(lo, v);
          hi = std::max(hi, v);
        }
    const double vb = double(bin_of(value_of(raw, idx)));
    bool known = false;
    for (const seed &s : seeds)
      if (s.value == vb) {
        known = true;
        break;
      }
    if (!known)
      seeds.push_back({vb, double(bin_of(lo)), double(bin_of(hi)), g});
  }
  if (tests < cand.size())
    return false;
  cand.clear();
  cand.shrink_to_fit();
  st = stage::initialise;
  return true;
}

// RangeHistogramMergeInitialValues: until nothing changes, a value with the same value as a later
// one, or whose range nests with a later one's, absorbs it, keeping the more frequent value; a seed
// whose range is its value alone (uniform background) stays as it is.
void material_stepper::impl::merge_ranges() {
  std::sort(seeds.begin(), seeds.end(),
            [](const seed &a, const seed &b) { return a.value < b.value; });
  for (;;) {
    const std::size_t count = seeds.size();
    std::vector<seed> out;
    std::vector<bool> used(count, false);
    for (std::size_t i = 0; i < count; ++i) {
      if (used[i])
        continue;
      seed s = seeds[i];
      used[i] = true;
      if (s.value == s.lo && s.value == s.hi) {
        out.push_back(s);
        continue;
      }
      for (std::size_t j = i + 1; j < count; ++j) {
        if (used[j])
          continue;
        const seed &t = seeds[j];
        if (s.value == t.value) {
          s.lo = std::min(s.lo, t.lo);
          s.hi = std::max(s.hi, t.hi);
          used[j] = true;
          break;
        }
        if (s.lo >= t.lo && s.hi <= t.hi) { // s inside t: t's range
          s.lo = t.lo;
          s.hi = t.hi;
          if (hist_at(s.value) <= hist_at(t.value)) {
            s.value = t.value;
            s.grad = t.grad;
          }
          used[j] = true;
          break;
        }
        if (s.lo <= t.lo && s.hi >= t.hi) { // t inside s: s's range
          if (hist_at(s.value) < hist_at(t.value)) {
            s.value = t.value;
            s.grad = t.grad;
          }
          used[j] = true;
          break;
        }
      }
      out.push_back(s);
    }
    std::sort(out.begin(), out.end(),
              [](const seed &a, const seed &b) { return a.value < b.value; });
    seeds = std::move(out);
    if (seeds.size() == count)
      break;
  }
}

// DistanceHistogramMergeInitialValues: the two nearest values both become their mean, and the one
// at the higher gradient goes (at equal gradients, the less frequent one), until `target` remain.
void material_stepper::impl::merge_nearest(std::size_t target) {
  while (seeds.size() > target && seeds.size() > 1) {
    std::size_t at = 0;
    double best = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i + 1 < seeds.size(); ++i) {
      const double d = std::fabs(seeds[i].value - seeds[i + 1].value);
      if (d < best) {
        best = d;
        at = i;
      }
    }
    const double mean = 0.5 * (seeds[at].value + seeds[at + 1].value);
    const float g1 = seeds[at].grad, g2 = seeds[at + 1].grad;
    seeds[at].value = seeds[at + 1].value = mean;
    std::size_t gone = at;
    if (g1 == g2) {
      if (hist_at(seeds[at].value) > hist_at(seeds[at + 1].value))
        gone = at + 1;
    } else if (g1 < g2) {
      gone = at + 1;
    }
    seeds.erase(seeds.begin() + std::ptrdiff_t(gone));
  }
}

// The smoothed histogram's highest local maxima (a Gaussian of two bins), at most `target`, in
// order of value, as seeds of their own value and no gradient preference (they lose a merge to a
// real seed).
// The histogram smoothed by a Gaussian of `sigma` bins.
std::vector<double> material_stepper::impl::smoothed(double sigma) const {
  std::vector<double> sm(bins, 0.0);
  const int r = int(std::ceil(3 * sigma));
  for (std::size_t b = 0; b < bins; ++b) {
    double s = 0, ws = 0;
    for (int o = -r; o <= r; ++o) {
      const long c = long(b) + o;
      if (c < 0 || std::size_t(c) >= bins)
        continue;
      const double wgt = std::exp(-double(o * o) / (2 * sigma * sigma));
      s += wgt * hist[std::size_t(c)];
      ws += wgt;
    }
    sm[b] = s / ws;
  }
  return sm;
}

std::vector<seed> material_stepper::impl::peaks(std::size_t target) const {
  const std::vector<double> sm = smoothed(2.0);
  std::vector<std::pair<double, std::size_t>> found;
  for (std::size_t b = 0; b < bins; ++b) {
    const double l = b ? sm[b - 1] : -1.0, rr = b + 1 < bins ? sm[b + 1] : -1.0;
    if (sm[b] > 0 && sm[b] > l && sm[b] >= rr)
      found.emplace_back(sm[b], b);
  }
  std::sort(found.begin(), found.end(), std::greater<>());
  if (found.size() > target)
    found.resize(target);
  const float lose = std::numeric_limits<float>::infinity();
  std::vector<seed> out;
  for (const auto &f : found)
    out.push_back({double(f.second), double(f.second), double(f.second), lose});
  std::sort(out.begin(), out.end(), [](const seed &a, const seed &b) { return a.value < b.value; });
  // Fewer than two peaks (a nearly uniform or two-valued histogram): spread the values evenly.
  if (out.size() < std::min<std::size_t>(2, target)) {
    out.clear();
    const std::size_t m = std::max<std::size_t>(2, std::min<std::size_t>(target, bins));
    for (std::size_t i = 0; i < m; ++i) {
      const double v = (double(i) + 0.5) * double(bins) / double(m) - 0.5;
      out.push_back({v, v, v, lose});
    }
  }
  return out;
}

void material_stepper::impl::initialise() {
  const std::size_t cap = std::size_t(p.max_classes);
  const std::size_t want = p.classes > 0 ? std::size_t(p.classes) : cap;
  if (vmax <= vmin) { // a constant volume: one class
    k = 1;
    initial = {vmin};
    init_used = "constant";
  } else if (p.init == material_init::peaks || seeds.empty()) {
    seeds = peaks(want);
    init_used = "peaks";
  } else {
    // The seeds, merged as PEDetection merged them; then any histogram peak no seed is near
    // (within 3% of the bins) joins them, so a material too small or too noisy for a seed is
    // still there to start from. Extra values cost nothing: the EM's separation test merges them.
    merge_ranges();
    const double close_bins = std::max(1.0, 0.03 * double(bins));
    for (const seed &pk : peaks(cap)) {
      bool covered = false;
      for (const seed &s : seeds)
        covered = covered || std::fabs(s.value - pk.value) <= close_bins;
      if (!covered)
        seeds.push_back(pk);
    }
    std::sort(seeds.begin(), seeds.end(),
              [](const seed &a, const seed &b) { return a.value < b.value; });
    init_used = "seeds";
  }
  if (vmax > vmin) {
    merge_nearest(p.classes > 0 ? want : cap);
    // Forced classes but fewer values than that: spread the rest over the largest gaps.
    while (seeds.size() < want && p.classes > 0) {
      std::size_t at = 0;
      double gap = -1;
      std::vector<double> edges = {-0.5};
      for (const seed &s : seeds)
        edges.push_back(s.value);
      edges.push_back(double(bins) - 0.5);
      for (std::size_t i = 0; i + 1 < edges.size(); ++i)
        if (edges[i + 1] - edges[i] > gap) {
          gap = edges[i + 1] - edges[i];
          at = i;
        }
      const double v = 0.5 * (edges[at] + edges[at + 1]);
      seeds.insert(seeds.begin() + std::ptrdiff_t(at),
                   {v, v, v, std::numeric_limits<float>::infinity()});
    }
    k = std::max<std::size_t>(1, seeds.size());
    initial.clear();
    for (const seed &s : seeds)
      initial.push_back(center(s.value));
  }
  mu = initial;
  const double sigma0 =
      p.initial_sigma > 0 ? p.initial_sigma : std::max(w, (vmax - vmin) * 34.64 / 255.0);
  var.assign(k, sigma0 * sigma0);
  mix.assign(k, 1.0 / double(k));
  wts.assign(bins * k, 1.0 / double(k)); // InitializeEM: every bin's weights uniform
  iter = iter_k = 0;
  converged = vmax <= vmin;
  st = converged ? stage::labels : stage::em;
  if (converged)
    finish_mixture();
}

// One EM step (EM.cpp's iterate body: ComputeWij, ComputePIj, ComputeNextMeans and Variances), on
// the histogram's populated bins. A step runs iterations until about `budget` bin-class terms are
// done (at least one).
bool material_stepper::impl::step_em(std::size_t budget) {
  const double floor_var = w * w / 12.0; // the bin's own spread (PEDetection: 1e-6)
  const double total = double(n);
  std::size_t work = 0;
  do {
    for (std::size_t b = 0; b < bins; ++b) {
      if (hist[b] == 0)
        continue;
      const double x = center(double(b));
      double sum = 0;
      for (std::size_t j = 0; j < k; ++j) {
        const double prior = p.mixing == material_mixing::per_value ? wts[b * k + j] : mix[j];
        const double t = prior * gaussian(x, mu[j], var[j]);
        wts[b * k + j] = t;
        sum += t;
      }
      if (sum < 1e-100)
        sum = 1e-100;
      for (std::size_t j = 0; j < k; ++j)
        wts[b * k + j] = std::min(1.0, wts[b * k + j] / sum);
    }
    std::vector<double> prev_mu = mu, prev_var = var;
    for (std::size_t j = 0; j < k; ++j) {
      double sw = 0, sx = 0;
      for (std::size_t b = 0; b < bins; ++b) {
        if (hist[b] == 0)
          continue;
        const double wh = wts[b * k + j] * hist[b];
        sw += wh;
        sx += wh * center(double(b));
      }
      mix[j] = sw / total;
      if (sw <= 0) // a class no bin holds keeps its Gaussian
        continue;
      mu[j] = sx / sw;
      double sv = 0;
      for (std::size_t b = 0; b < bins; ++b) {
        if (hist[b] == 0)
          continue;
        const double dx = center(double(b)) - mu[j];
        sv += wts[b * k + j] * hist[b] * dx * dx;
      }
      var[j] = std::max(floor_var, sv / sw);
    }
    ++iter;
    ++iter_k;
    converged = true;
    for (std::size_t j = 0; j < k && converged; ++j)
      converged = std::fabs(mu[j] - prev_mu[j]) <= p.tolerance * (vmax - vmin) &&
                  std::fabs(var[j] - prev_var[j]) <= p.tolerance * var[j];
    work += bins * k * 3;
    // Stopped with this many classes: with classes 0, merge two that are not apart and go on.
    if ((converged || iter_k >= p.iterations) && p.classes == 0 && p.separation > 0 &&
        merge_closest()) {
      converged = false;
      iter_k = 0;
    }
  } while (!converged && iter_k < p.iterations && (budget == 0 || work < budget));
  if (!converged && iter_k < p.iterations)
    return false;
  finish_mixture();
  st = stage::labels;
  return true;
}

// The neighbouring pair (by mean) least apart in units of the wider one's sigma; if closer than
// `separation`, one class with their pooled weight, mean and variance takes their place, and every
// bin's mixing weights restart from the global ones.
bool material_stepper::impl::merge_closest() {
  if (k < 2)
    return false;
  std::vector<std::size_t> order(k);
  std::iota(order.begin(), order.end(), std::size_t(0));
  std::sort(order.begin(), order.end(),
            [&](std::size_t a, std::size_t b) { return mu[a] < mu[b]; });
  double best = std::numeric_limits<double>::infinity();
  std::size_t at = 0;
  for (std::size_t i = 0; i + 1 < k; ++i) {
    const std::size_t a = order[i], b = order[i + 1];
    const double apart = (mu[b] - mu[a]) / std::sqrt(std::max(var[a], var[b]));
    if (apart < best) {
      best = apart;
      at = i;
    }
  }
  // Not that close: then the closest pair with no dip at all between their means in the histogram
  // (smoothed over a bin, it never falls below the lower of the two heights there), which is one
  // material's peak cut in two (what PEDetection's per_value mixing does) rather than two
  // materials. CT's tissues are often only a shallow valley apart, so any valley keeps them.
  if (best >= p.separation) {
    // With CT roles the role table groups the classes (a role's range is its classes' union), so
    // only near-duplicates are merged: merging more would only lose materials.
    if (ct_roles())
      return false;
    if (smooth.empty())
      smooth = smoothed(1.0);
    bool found = false;
    double closest = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i + 1 < k; ++i) {
      const std::size_t a = order[i], b = order[i + 1];
      const std::size_t ba = bin_of(mu[a]), bb = bin_of(mu[b]);
      if (bb <= ba + 1)
        continue;
      double low = std::numeric_limits<double>::infinity();
      for (std::size_t x = ba + 1; x < bb; ++x)
        low = std::min(low, smooth[x]);
      const double top = std::min(smooth[ba], smooth[bb]);
      if (top > 0 && low >= top && mu[b] - mu[a] < closest) {
        closest = mu[b] - mu[a];
        at = i;
        found = true;
      }
    }
    if (!found)
      return false;
  }
  const std::size_t a = order[at], b = order[at + 1];
  double wa = mix[a], wb = mix[b];
  if (wa + wb <= 0)
    wa = wb = 1;
  const double m = (wa * mu[a] + wb * mu[b]) / (wa + wb);
  const double v =
      (wa * (var[a] + (mu[a] - m) * (mu[a] - m)) + wb * (var[b] + (mu[b] - m) * (mu[b] - m))) /
      (wa + wb);
  mu[a] = m;
  var[a] = v;
  mix[a] = mix[a] + mix[b];
  mu.erase(mu.begin() + std::ptrdiff_t(b));
  var.erase(var.begin() + std::ptrdiff_t(b));
  mix.erase(mix.begin() + std::ptrdiff_t(b));
  --k;
  double total = 0;
  for (double x : mix)
    total += x;
  wts.assign(bins * k, 0.0);
  for (std::size_t bb = 0; bb < bins; ++bb)
    for (std::size_t j = 0; j < k; ++j)
      wts[bb * k + j] = total > 0 ? mix[j] / total : 1.0 / double(k);
  return true;
}

// The classes in order of mean, each bin's likeliest class, and the labels volume to fill.
void material_stepper::impl::finish_mixture() {
  // Order by mean, darkest first: label k is the k-th darkest class.
  std::vector<std::size_t> order(k);
  std::iota(order.begin(), order.end(), std::size_t(0));
  std::stable_sort(order.begin(), order.end(),
                   [&](std::size_t a, std::size_t b) { return mu[a] < mu[b]; });
  std::vector<double> m2(k), v2(k), x2(k), w2(bins * k);
  for (std::size_t j = 0; j < k; ++j) {
    m2[j] = mu[order[j]];
    v2[j] = var[order[j]];
    x2[j] = mix[order[j]];
    for (std::size_t b = 0; b < bins; ++b)
      w2[b * k + j] = wts[b * k + order[j]];
  }
  mu = std::move(m2);
  var = std::move(v2);
  mix = std::move(x2);
  wts = std::move(w2);
  // The membership table: the EM's weights on populated bins (PEDetection's getProbability gives
  // empty bins 0); for empty bins, the posterior with the global weights, so labels and lookups
  // between populated values still have an answer.
  result.membership.assign(bins * k, 0.0f);
  bin_label.assign(bins, 0);
  for (std::size_t b = 0; b < bins; ++b) {
    double sum = 0;
    std::vector<double> post(k);
    for (std::size_t j = 0; j < k; ++j) {
      post[j] = hist[b] > 0 ? wts[b * k + j]
                            : mix[j] * gaussian(center(double(b)), mu[j], std::max(var[j], 1e-300));
      sum += post[j];
    }
    std::size_t best = 0;
    for (std::size_t j = 0; j < k; ++j) {
      result.membership[b * k + j] = static_cast<float>(hist[b] > 0 ? post[j] : 0.0);
      if (post[j] > post[best])
        best = j;
    }
    bin_label[b] = static_cast<std::uint8_t>(best);
  }
  labels = std::make_shared<volume>(in->ctx(), dimension(nx, ny, nz), UChar, in->boundingBox());
  if (ct_roles()) {
    class_role.assign(k, 0);
    for (std::size_t j = 0; j < k; ++j)
      class_role[j] = static_cast<std::uint8_t>(
          material_role_index(ct_role(mu[j] * p.hu_slope + p.hu_intercept)));
    role_labels =
        std::make_shared<volume>(in->ctx(), dimension(nx, ny, nz), UChar, in->boundingBox());
  }
  counts.assign(k, 0);
  cursor = 0;
}

bool material_stepper::impl::step_labels(std::size_t budget) {
  unsigned char *out = **labels;
  unsigned char *roles_out = role_labels ? **role_labels : nullptr;
  const std::uint64_t end = budget ? std::min(n, cursor + budget) : n;
  for (; cursor < end; ++cursor) {
    const std::uint8_t c = bin_label[bin_of(value_of(raw, cursor))];
    out[cursor] = c;
    if (roles_out)
      roles_out[cursor] = class_role[c];
    ++counts[c];
  }
  if (cursor < n)
    return false;
  finish();
  st = stage::finished;
  return true;
}

void material_stepper::impl::finish() {
  material_classes &r = result;
  r.min = vmin;
  r.max = integer_bins ? vmin + double(bins) : vmax; // so bin_width() is the bins' width
  r.histogram = hist;
  r.initial_means = initial;
  r.init = init_used;
  r.iterations = iter;
  r.converged = converged;
  r.seeds = seeds_found;
  const bool ct = ct_roles();
  r.roles = ct ? "ct" : "";
  r.classes.assign(k, {});
  for (std::size_t j = 0; j < k; ++j) {
    material_class &c = r.classes[j];
    c.mean = mu[j];
    c.sigma = std::sqrt(var[j]);
    c.weight = mix[j];
    c.voxels = counts[j];
    if (ct)
      c.role = ct_role(mu[j] * p.hu_slope + p.hu_intercept);
    // Where it is the likeliest class: the run of bins around its mean (from the bin it wins
    // nearest its mean) where no other class is likelier. Far bins it also wins (a tail no class
    // is centred on) still label voxels, but are not its range.
    const std::size_t mb = bin_of(mu[j]);
    std::size_t seed_bin = bins;
    for (std::size_t d = 0; d < bins && seed_bin == bins; ++d) {
      if (mb >= d && bin_label[mb - d] == j)
        seed_bin = mb - d;
      else if (mb + d < bins && bin_label[mb + d] == j)
        seed_bin = mb + d;
    }
    if (seed_bin == bins) {
      c.lo = c.hi = c.mean;
    } else {
      std::size_t lo_b = seed_bin, hi_b = seed_bin;
      while (lo_b > 0 && bin_label[lo_b - 1] == j)
        --lo_b;
      while (hi_b + 1 < bins && bin_label[hi_b + 1] == j)
        ++hi_b;
      c.lo = bin_lo(lo_b);
      c.hi = bin_hi(hi_b);
    }
    // Control.cpp's member range: the first bin where its probability reaches `membership`, to
    // the bin before it next falls below; the last class's runs to the end.
    std::size_t first = bins, last = bins;
    for (std::size_t b = 0; b < bins; ++b)
      if (r.membership[b * k + j] >= p.membership) {
        first = b;
        break;
      }
    if (first < bins) {
      last = bins - 1;
      for (std::size_t b = first; b < bins; ++b)
        if (r.membership[b * k + j] < p.membership) {
          last = b ? b - 1 : 0;
          break;
        }
      if (j + 1 == k)
        last = bins - 1;
      c.member_lo = bin_lo(first);
      c.member_hi = bin_hi(last);
    } else {
      c.member_lo = c.member_hi = c.mean;
    }
  }
  if (ct) {
    for (const material_class &c : r.classes) {
      auto it = std::find_if(r.role_ranges.begin(), r.role_ranges.end(),
                             [&](const material_role_range &rr) { return rr.role == c.role; });
      if (it == r.role_ranges.end())
        r.role_ranges.push_back({c.role, c.lo, c.hi});
      else {
        it->lo = std::min(it->lo, c.lo);
        it->hi = std::max(it->hi, c.hi);
      }
    }
    std::sort(
        r.role_ranges.begin(), r.role_ranges.end(),
        [](const material_role_range &a, const material_role_range &b) { return a.lo < b.lo; });
  }
  labels->unsetMinMax();
  labels->desc("material classes (" + std::to_string(k) + ")");
  r.labels = std::move(labels);
  if (role_labels) {
    role_labels->unsetMinMax();
    role_labels->desc("material roles: 0 air, 1 lung, 2 partial_volume, 3 fat, 4 soft_tissue, "
                      "5 contrast, 6 bone");
    r.role_labels = std::move(role_labels);
  }
}

bool material_stepper::step(std::size_t budget) {
  impl &d = *_impl;
  for (;;) {
    bool advanced = false;
    switch (d.st) {
    case impl::stage::range:
      advanced = d.step_range(budget);
      break;
    case impl::stage::histogram:
      advanced = d.step_histogram(budget);
      break;
    case impl::stage::candidates:
      advanced = d.step_candidates(budget);
      break;
    case impl::stage::tests:
      advanced = d.step_tests(budget);
      break;
    case impl::stage::initialise:
      d.initialise();
      advanced = true;
      break;
    case impl::stage::em:
      advanced = d.step_em(budget);
      break;
    case impl::stage::labels:
      advanced = d.step_labels(budget);
      break;
    case impl::stage::finished:
      return true;
    }
    // With a budget, a step ends when a stage does (or when the budget runs out inside one).
    if (!advanced || budget)
      return d.st == impl::stage::finished;
  }
}

bool material_stepper::done() const { return _impl->st == impl::stage::finished; }

double material_stepper::progress() const {
  const impl &d = *_impl;
  const double f = d.n ? double(d.cursor) / double(d.n) : 1.0;
  switch (d.st) {
  case impl::stage::range:
    return 0.10 * f;
  case impl::stage::histogram:
    return 0.10 + 0.10 * f;
  case impl::stage::candidates:
    return 0.20;
  case impl::stage::tests:
    return 0.20 + 0.25 * (d.cand.empty() ? 1.0 : double(d.tests) / double(d.cand.size()));
  case impl::stage::initialise:
    return 0.45;
  case impl::stage::em:
    return 0.45 +
           0.10 * std::min(1.0, double(d.iter) / double(std::max<std::int64_t>(1, d.p.iterations)));
  case impl::stage::labels:
    return 0.55 + 0.45 * f;
  case impl::stage::finished:
    return 1.0;
  }
  return 0.0;
}

const char *material_stepper::phase() const {
  switch (_impl->st) {
  case impl::stage::range:
    return "range";
  case impl::stage::histogram:
    return "histogram";
  case impl::stage::candidates:
  case impl::stage::tests:
    return "seeds";
  case impl::stage::initialise:
    return "initialise";
  case impl::stage::em:
    return "em";
  case impl::stage::labels:
    return "labels";
  case impl::stage::finished:
    return "done";
  }
  return "?";
}

std::string material_stepper::status() const {
  const impl &d = *_impl;
  std::ostringstream s;
  if (d.st == impl::stage::finished) {
    s << d.k << " materials (" << d.init_used << ", " << d.iter << " EM steps"
      << (d.converged ? "" : ", not converged") << ")";
    return s.str();
  }
  s << phase() << " " << int(100.0 * progress()) << "%";
  return s.str();
}

material_classes material_stepper::take() {
  if (!done())
    throw std::logic_error("material_classes: take() before the classification is done");
  return std::move(_impl->result);
}

std::unique_ptr<result_job<material_classes>> material_job(std::shared_ptr<const volume> in,
                                                           const material_params &p) {
  return make_result_job(material_stepper(std::move(in), p));
}

material_classes classify_materials(const volume &in, const material_params &p) {
  material_stepper s(std::make_shared<const volume>(in), p);
  s.step(0);
  return s.take();
}

} // namespace cvc

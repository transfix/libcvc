/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol::blur (blur.h): TexMol's GOABlur::blurAtoms, evalDensity and
// getMaxRadiusOfAtomPotential, and BlurMapsDataManager::getBoundingBox (transfix/TexMol ed20eae,
// src/Blurmaps), as a stepper. The arithmetic is GOABlur's type for type, so the sums come out the
// same: see blur.h.

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cvc/core/app.h>
#include <cvc/mol/blur.h>
#include <exception>
#include <limits>
#include <new>
#include <stdexcept>
#include <utility>

namespace cvc {
namespace mol {

namespace {

std::string join(const std::vector<std::string> &v, const char *sep) {
  std::string out;
  for (std::size_t i = 0; i < v.size(); ++i)
    out += (i ? sep : "") + v[i];
  return out;
}

// One atom as GOABlur held it: a float position and radius, and the weight its blob carries.
struct blob {
  float pos[3];
  float radius;
  double weight;
};

// An atom's splat: its centre (in world units, double), radius, and the grid points it reaches.
struct splat {
  double c[3];
  float radius;
  unsigned lo[3], hi[3]; // [lo, hi) along each axis
};

} // namespace

double blur_weight(const atom &a, blur_function f) {
  std::size_t rows = 0;
  const residue_atom_info *table = residue_atom_table(&rows);
  const bool in_table = a.table_row >= 0 && static_cast<std::size_t>(a.table_row) < rows;
  switch (f) {
  case blur_function::electron_density:
    return 1.0;
  case blur_function::atom_hydrophobicity: // Atom::getPerAtomHydrophobicity: a float
    return in_table ? static_cast<double>(static_cast<float>(table[a.table_row].hydrophobicity))
                    : 0.0;
  case blur_function::residue_hydrophobicity: // getPerResidueHydrophobicity: a float too
    return in_table
               ? static_cast<double>(static_cast<float>(table[a.table_row].residue_hydrophobicity))
               : 0.0;
  case blur_function::charge: // Atom::getCharge: a float
    return static_cast<double>(static_cast<float>(a.charge));
  }
  return 0.0;
}

struct blur_stepper::impl {
  enum class stage { checking, splatting, done, failed, cancelled };

  app &ctx;
  std::vector<blob> atoms;
  blur_params p;
  stage st = stage::checking;
  std::atomic<bool> cancel_requested{false};
  std::exception_ptr error;

  // The box, built a unit per atom in "checking".
  std::size_t scanned = 0;
  float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
  float max_radius = 0;

  // The grid.
  unsigned dim[3] = {0, 0, 0};
  float span[3] = {0, 0, 0};
  double log_cutoff = 0;
  std::vector<float> dens;
  // With colour: each atom's, and per grid point the most any one blob gave it and its colour.
  bool colored = false;
  std::vector<rgb8> atom_rgb;
  std::vector<float> max_dens;
  std::vector<std::uint8_t> red, green, blue;

  // "splatting": the atom being splatted and its next grid point.
  std::size_t next = 0; // the atom being splatted
  bool in_atom = false;
  splat s{};
  unsigned j = 0, k = 0, l = 0;
  std::size_t units_done = 0, units_total = 0;
  std::size_t atoms_total_units = 0; // for progress before the grid exists

  impl(app &c, const molecule &m, blur_params params, std::vector<rgb8> colors)
      : ctx(c), p(std::move(params)) {
    atoms.reserve(m.atoms.size());
    for (const atom &a : m.atoms)
      atoms.push_back({{static_cast<float>(a.x), static_cast<float>(a.y), static_cast<float>(a.z)},
                       static_cast<float>(a.radius),
                       blur_weight(a, p.function)});
    color_scheme scheme{};
    if (!colors.empty()) {
      colored = true;
      atom_rgb = std::move(colors);
    } else if (!p.color_by.empty() &&
               param_detail::enum_from_name(std::string_view(p.color_by), scheme)) {
      colored = true;
      atom_rgb = atom_colors(m, scheme);
    }
  }

  // Where an atom's blob reaches (GOABlur::getMaxRadiusOfAtomPotential): a charge's is the same
  // for every atom, 1 / (80 eps) (getElecPotCutoff), the rest R sqrt(1 + ln(eps) / B).
  double reach_of(const blob &b) const {
    if (p.function == blur_function::charge)
      return 1.0 / (80.0 * static_cast<double>(static_cast<float>(p.cutoff)));
    return static_cast<double>(b.radius) * std::sqrt(1.0 + log_cutoff / p.blobbiness);
  }

  // An atom whose blob adds nothing anywhere: radius 0 (GOABlur's evalDensity gives it 0) or
  // weight 0. It is one unit.
  static bool empty(const blob &b) { return b.radius < 0.0000001f || b.weight == 0.0; }

  // The grid points the atom reaches, and its centre (GOABlur::blurAtoms, its loop's head).
  splat splat_of(const blob &b) const {
    splat out{};
    out.radius = b.radius;
    const double reach = reach_of(b);
    for (int a = 0; a < 3; ++a) {
      double c = (b.pos[a] - lo[a]) / span[a]; // float arithmetic, as GOABlur's
      if (p.snap_centres)
        c = (c - std::floor(c)) >= 0.5 ? std::ceil(c) : std::floor(c);
      int amin = static_cast<int>(c - (reach / span[a]) - 1);
      amin = amin < 0 ? 0 : amin;
      int amax = static_cast<int>(c + (reach / span[a]) + 1);
      amax = amax > static_cast<int>(dim[a]) ? static_cast<int>(dim[a]) : amax;
      out.lo[a] = static_cast<unsigned>(amin);
      out.hi[a] = static_cast<unsigned>(amax < amin ? amin : amax);
      out.c[a] = p.snap_centres ? lo[a] + c * span[a] : static_cast<double>(b.pos[a]);
    }
    return out;
  }

  static std::size_t count(const splat &sp) {
    std::size_t n = 1;
    for (int a = 0; a < 3; ++a)
      n *= sp.hi[a] - sp.lo[a];
    return n;
  }

  // "checking": the parameters, then the box a unit per atom, then the grid.
  void check_step(std::size_t &budget) {
    if (scanned == 0) {
      const std::vector<std::string> bad = params_validate(p);
      if (!bad.empty())
        throw std::invalid_argument("blur: " + join(bad, "; "));
      if (atoms.empty())
        throw std::invalid_argument("blur: the molecule has no atoms");
      if (colored && atom_rgb.size() != atoms.size())
        throw std::invalid_argument("blur: " + std::to_string(atom_rgb.size()) + " colours for " +
                                    std::to_string(atoms.size()) + " atoms");
    }
    while (scanned < atoms.size() && budget > 0) {
      const blob &b = atoms[scanned];
      for (int a = 0; a < 3; ++a) {
        lo[a] = scanned == 0 ? b.pos[a] : (b.pos[a] < lo[a] ? b.pos[a] : lo[a]);
        hi[a] = scanned == 0 ? b.pos[a] : (b.pos[a] > hi[a] ? b.pos[a] : hi[a]);
      }
      max_radius = b.radius > max_radius ? b.radius : max_radius;
      ++scanned;
      --budget;
    }
    if (scanned < atoms.size())
      return;
    const float pad = static_cast<float>(p.padding) * max_radius;
    for (int a = 0; a < 3; ++a) {
      if (p.box.size() == 6) { // GOABlur's generateBlurmap with bbmin and bbmax: floats
        lo[a] = static_cast<float>(p.box[static_cast<std::size_t>(a)]);
        hi[a] = static_cast<float>(p.box[static_cast<std::size_t>(a) + 3]);
      } else {
        lo[a] -= pad;
        hi[a] += pad;
      }
      if (p.dims.empty()) {
        const double d = (hi[a] - lo[a]) / p.resolution + 3;
        if (!(d < 65536.0))
          throw std::invalid_argument("blur: the grid would have " + std::to_string(d) +
                                      " points along an axis; raise resolution");
        dim[a] = static_cast<unsigned>(d);
      } else {
        dim[a] = static_cast<unsigned>(p.dims[static_cast<std::size_t>(a)]);
      }
      span[a] = (hi[a] - lo[a]) / static_cast<float>(dim[a] - 1);
      if (!(span[a] > 0))
        throw std::invalid_argument("blur: the box is flat along an axis (a single atom with "
                                    "radius 0, or padding 0)");
    }
    // GOABlur's eps is a float, which getMaxRadiusOfAtomPotential takes as a double.
    log_cutoff = std::log(static_cast<double>(static_cast<float>(p.cutoff)));
    const std::size_t points = static_cast<std::size_t>(dim[0]) * dim[1] * dim[2];
    dens.assign(points, 0.0f);
    if (colored) {
      max_dens.assign(points, 0.0f);
      red.assign(points, 0);
      green.assign(points, 0);
      blue.assign(points, 0);
    }
    for (const blob &b : atoms)
      units_total += empty(b) ? 1 : count(splat_of(b));
    st = stage::splatting;
  }

  void splat_step(std::size_t &budget) {
    const std::size_t sx = dim[0], sxy = static_cast<std::size_t>(dim[0]) * dim[1];
    const double blobby = p.blobbiness;
    while (budget > 0 && next < atoms.size()) {
      if (!in_atom) {
        const blob &b = atoms[next];
        if (empty(b)) { // GOABlur adds such an atom's 0 (or nothing) everywhere
          ++next;
          ++units_done;
          --budget;
          continue;
        }
        s = splat_of(b);
        if (count(s) == 0) {
          ++next;
          continue;
        }
        l = s.lo[2];
        k = s.lo[1];
        j = s.lo[0];
        in_atom = true;
      }
      const double r0 = static_cast<double>(s.radius * s.radius); // float product, as GOABlur's
      const double w = atoms[next].weight;
      const bool weighted = p.function != blur_function::electron_density;
      while (budget > 0) {
        const float px = lo[0] + j * span[0], py = lo[1] + k * span[1], pz = lo[2] + l * span[2];
        const double dx = s.c[0] - px, dy = s.c[1] - py, dz = s.c[2] - pz;
        const double r = dx * dx + dy * dy + dz * dz;
        const double expval = blobby * r / r0 - blobby;
        // evalDensity: exp() alone for the electron density, else the weight times it.
        const float density = weighted ? static_cast<float>(w * std::exp(expval))
                                       : static_cast<float>(std::exp(expval));
        const std::size_t n = j + k * sx + l * sxy;
        dens[n] += density; // with colour GOABlur scaled it by the atom's alpha, which here is 1
        if (colored && density > max_dens[n]) {
          max_dens[n] = density;
          const rgb8 &c = atom_rgb[next];
          red[n] = c[0];
          green[n] = c[1];
          blue[n] = c[2];
        }
        ++units_done;
        --budget;
        if (++j < s.hi[0])
          continue;
        j = s.lo[0];
        if (++k < s.hi[1])
          continue;
        k = s.lo[1];
        if (++l < s.hi[2])
          continue;
        in_atom = false;
        ++next;
        break;
      }
    }
    if (next >= atoms.size())
      st = stage::done;
  }
};

blur_stepper::blur_stepper(app &ctx, const molecule &m, blur_params params,
                           std::vector<rgb8> colors)
    : _impl(std::make_unique<impl>(ctx, m, std::move(params), std::move(colors))) {}
blur_stepper::~blur_stepper() = default;
blur_stepper::blur_stepper(blur_stepper &&) noexcept = default;
blur_stepper &blur_stepper::operator=(blur_stepper &&) noexcept = default;

bool blur_stepper::step(std::size_t budget) {
  impl &d = *_impl;
  if (d.st == impl::stage::failed)
    std::rethrow_exception(d.error);
  if (d.st == impl::stage::done || d.st == impl::stage::cancelled)
    return true;
  if (d.cancel_requested.load(std::memory_order_acquire)) {
    d.st = impl::stage::cancelled;
    d.dens.clear();
    d.dens.shrink_to_fit();
    d.max_dens = {};
    d.red = d.green = d.blue = {};
    return true;
  }
  std::size_t left = budget == 0 ? std::numeric_limits<std::size_t>::max() : budget;
  try {
    while (left > 0 && d.st != impl::stage::done) {
      if (d.st == impl::stage::checking)
        d.check_step(left);
      else
        d.splat_step(left);
      if (d.st == impl::stage::checking && d.scanned < d.atoms.size())
        break; // out of budget mid-scan
    }
  } catch (...) {
    d.error = std::current_exception();
    d.st = impl::stage::failed;
    d.dens.clear();
    throw;
  }
  return d.st == impl::stage::done;
}

bool blur_stepper::done() const { return _impl->st == impl::stage::done; }

const char *blur_stepper::phase() const {
  switch (_impl->st) {
  case impl::stage::checking:
    return "checking";
  case impl::stage::splatting:
    return "splatting";
  case impl::stage::done:
    return "done";
  case impl::stage::failed:
    return "failed";
  case impl::stage::cancelled:
    return "cancelled";
  }
  return "failed";
}

double blur_stepper::progress() const {
  const impl &d = *_impl;
  if (d.st == impl::stage::done)
    return 1.0;
  // Checking is the first 1%; splatting the rest, by grid points visited.
  if (d.st == impl::stage::checking)
    return d.atoms.empty() ? 0.0 : 0.01 * static_cast<double>(d.scanned) / d.atoms.size();
  if (d.units_total == 0)
    return 0.01;
  return 0.01 + 0.99 * static_cast<double>(d.units_done) / static_cast<double>(d.units_total);
}

std::string blur_stepper::status() const {
  const impl &d = *_impl;
  if (d.st == impl::stage::splatting)
    return "splatting atom " + std::to_string(d.next + 1) + " of " + std::to_string(d.atoms.size());
  if (d.st == impl::stage::done)
    return std::to_string(d.dim[0]) + "x" + std::to_string(d.dim[1]) + "x" +
           std::to_string(d.dim[2]) + " grid, " + std::to_string(d.atoms.size()) + " atoms";
  return phase();
}

void blur_stepper::cancel() { _impl->cancel_requested.store(true, std::memory_order_release); }

volume blur_stepper::take() {
  impl &d = *_impl;
  if (d.st == impl::stage::failed)
    std::rethrow_exception(d.error);
  if (d.st != impl::stage::done)
    throw std::logic_error("blur_stepper::take: not done");
  volume v(d.ctx, reinterpret_cast<const unsigned char *>(d.dens.data()),
           dimension(d.dim[0], d.dim[1], d.dim[2]), Float,
           bounding_box(d.lo[0], d.lo[1], d.lo[2], d.hi[0], d.hi[1], d.hi[2]));
  d.dens.clear();
  d.dens.shrink_to_fit();
  d.max_dens = {};
  return v;
}

blur_colors blur_stepper::take_colors() {
  impl &d = *_impl;
  if (d.st == impl::stage::failed)
    std::rethrow_exception(d.error);
  if (d.st != impl::stage::done)
    throw std::logic_error("blur_stepper::take_colors: not done");
  if (!d.colored)
    throw std::logic_error("blur_stepper::take_colors: no color_by and no colours were given");
  if (d.red.empty())
    throw std::logic_error("blur_stepper::take_colors: already taken");
  const dimension dims(d.dim[0], d.dim[1], d.dim[2]);
  const bounding_box box(d.lo[0], d.lo[1], d.lo[2], d.hi[0], d.hi[1], d.hi[2]);
  blur_colors out{volume(d.ctx, d.red.data(), dims, UChar, box),
                  volume(d.ctx, d.green.data(), dims, UChar, box),
                  volume(d.ctx, d.blue.data(), dims, UChar, box)};
  d.red = d.green = d.blue = {};
  return out;
}

volume blur(app &ctx, const molecule &m, const blur_params &params) {
  blur_stepper s(ctx, m, params);
  s.step(0);
  return s.take();
}

std::unique_ptr<result_job<volume>> blur_job(app &ctx, const molecule &m,
                                             const blur_params &params) {
  return make_result_job(std::make_unique<blur_stepper>(ctx, m, params));
}

namespace {

// blur_stepper whose result is the density and its colours. Checks that it has colours before
// any step, so blur_with_colors fails at once without them.
struct colored_stepper {
  blur_stepper s;
  colored_stepper(app &ctx, const molecule &m, const blur_params &p,
                  const std::vector<rgb8> &colors)
      : s(ctx, m, p, colors) {
    if (p.color_by.empty() && colors.empty())
      throw std::invalid_argument("blur_with_colors: no color_by and no colours");
  }
  bool step(std::size_t budget) { return s.step(budget); }
  bool done() const { return s.done(); }
  const char *phase() const { return s.phase(); }
  double progress() const { return s.progress(); }
  std::string status() const { return s.status(); }
  void cancel() { s.cancel(); }
  colored_density take() {
    volume density = s.take();
    return colored_density{std::move(density), s.take_colors()};
  }
};

} // namespace

colored_density blur_with_colors(app &ctx, const molecule &m, const blur_params &params,
                                 const std::vector<rgb8> &colors) {
  colored_stepper s(ctx, m, params, colors);
  s.step(0);
  return s.take();
}

std::unique_ptr<result_job<colored_density>> blur_with_colors_job(app &ctx, const molecule &m,
                                                                  const blur_params &params,
                                                                  const std::vector<rgb8> &colors) {
  return make_result_job(std::make_unique<colored_stepper>(ctx, m, params, colors));
}

} // namespace mol
} // namespace cvc

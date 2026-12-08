/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// field_wake.cpp — a fluid's wake: the bodies' waves on a window of ewave cells, one state per body
// that makes waves, each body reading the others' (see field_wake.h).

#include "field_wake.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cvc/algo/det_math.h>
#include <cvc/core/exception.h>
#include <limits>
#include <stdexcept>
#include <string>

namespace cvc {
namespace physics {
namespace detail {

namespace {

namespace det = ::cvc::algo::det; // the same bits on every platform (det_math.h)

constexpr double kTwoPi = 6.283185307179586476925286766559;

void need(bool ok, const std::string &what) {
  if (!ok)
    throw cvc::physics_error("field: wake: " + what);
}

bool finite(double v) { return std::isfinite(v); }

const field_wake &checked(const field_wake &p) {
  need(p.cells >= 8 && p.cells <= 128 && (p.cells & (p.cells - 1)) == 0,
       "cells must be a power of two in 8 .. 128, got " + std::to_string(p.cells));
  need(finite(p.cell) && p.cell >= 0.05 && p.cell <= 100.0, "cell must be in 0.05 .. 100 m");
  need(finite(p.depth) && p.depth <= 1.0e4, "depth must be finite and at most 10 km (<= 0: deep)");
  need(finite(p.period) && p.period > 0.0 && p.period <= 10.0, "period must be in (0, 10] s");
  need(finite(p.damping_k2) && p.damping_k2 >= 0.0 && finite(p.damping) && p.damping >= 0.0,
       "damping_k2 and damping must be finite and >= 0");
  need(p.sponge_cells >= 0.0 && p.sponge_cells <= 0.5 * p.cells,
       "sponge_cells must be in [0, cells / 2]");
  need(finite(p.sponge_rate) && p.sponge_rate >= 0.0, "sponge_rate must be finite and >= 0");
  need(p.samples >= 1 && p.samples <= 8, "samples must be in 1 .. 8");
  need(p.sources >= 1 && p.sources <= 16, "sources must be in 1 .. 16");
  return p;
}

// The engine's parameters. Without a shore: open water, the exact step. With one: no-flux walls
// over every wall cell the image reaches, stepped in whole substeps of the wave step T (the most
// the walls' stability allows, fewest first), so the substeps carry nothing over between states.
ocean::ewave_params engine_params(const field_wake &p, double gravity, double T) {
  ocean::ewave_params e;
  e.n = p.cells;
  e.dx = p.cell;
  e.depth = p.depth > 0.0 ? p.depth : std::numeric_limits<double>::infinity();
  e.gravity = gravity > 0.0 ? gravity : 9.80665;
  e.damping_k2 = p.damping_k2;
  e.damping = p.damping;
  e.sponge_cells = p.sponge_cells;
  e.sponge_rate = p.sponge_rate;
  e.walls = ocean::ewave_walls::zero; // no mask: open water, the exact step
  e.ghost_cells = 0;
  if (p.shore) {
    e.walls = ocean::ewave_walls::no_flux;
    e.ghost_cells = ocean::ewave_params().ghost_cells;
    if (T > 0.0) {
      ocean::ewave_params probe = e;
      probe.substep = 1.0;
      const double most = ocean::ewave_substep(probe);
      const double count = std::max(1.0, std::ceil(T / most - 1e-9));
      e.substep = std::min(T / count, most);
    }
  }
  return e;
}

constexpr int kQ = 6;           // what a state gives a reader per cell: h, u, v, w, gx, gy
constexpr double kFaded = 1e-6; // m: waves below this everywhere in a state are let go (zeroed)
constexpr double kWakeHeight = 1e-3; // m: the others' waves wake a sleeping body this high
constexpr double kFar = 1e12;        // cells: a coordinate this far off is not placed
constexpr std::int64_t kFarCell = 2000000000000; // cells: a saved window placed farther is refused
constexpr double kBoatWeight = 4.0;    // where the window goes, a boat counts as this many bodies
constexpr std::size_t kProposals = 64; // where the window goes: at most this many places weighed

template <class T> void put(std::string &out, const T &v) {
  out.append(reinterpret_cast<const char *>(&v), sizeof(v));
}
void put_values(std::string &out, const std::vector<double> &v) {
  out.append(reinterpret_cast<const char *>(v.data()), v.size() * sizeof(double));
}
template <class T> void get(const std::string &in, std::size_t &pos, T &v) {
  need(pos <= in.size() && sizeof(v) <= in.size() - pos, "the saved wake is truncated");
  std::memcpy(&v, in.data() + pos, sizeof(v));
  pos += sizeof(v);
}
void get_values(const std::string &in, std::size_t &pos, std::vector<double> &v, std::size_t n) {
  need(pos <= in.size() && n * sizeof(double) <= in.size() - pos, "the saved wake is truncated");
  v.resize(n);
  std::memcpy(v.data(), in.data() + pos, n * sizeof(double));
  pos += n * sizeof(double);
}

bool quiet(const std::vector<double> &a, const std::vector<double> &b) {
  const double *pa = a.data(), *pb = b.data();
  for (std::size_t c = 0, n = a.size(); c < n; ++c)
    if (pa[c] != 0.0 || pb[c] != 0.0)
      return false;
  return true;
}

// Where (x, y) falls on a window of n cells of dx whose cell (0, 0) is at (x0, y0): its four
// cells and their bilinear weights, as sample() has always taken them. False outside.
struct corners {
  std::size_t c[4];
  double w[4];
};
bool corners_of(int n, double dx, double x0, double y0, double x, double y, corners &k) {
  const double fx = (x - x0) / dx, fy = (y - y0) / dx;
  if (!(fx >= 0.0) || !(fy >= 0.0) || !(fx <= n - 1.0) || !(fy <= n - 1.0))
    return false;
  const int i = std::min(int(fx), n - 2), j = std::min(int(fy), n - 2);
  const double tx = fx - i, ty = fy - j;
  const std::size_t un = std::size_t(n), c = std::size_t(j) * un + std::size_t(i);
  k.c[0] = c;
  k.c[1] = c + 1;
  k.c[2] = c + un;
  k.c[3] = c + un + 1;
  k.w[0] = (1.0 - tx) * (1.0 - ty);
  k.w[1] = tx * (1.0 - ty);
  k.w[2] = (1.0 - tx) * ty;
  k.w[3] = tx * ty;
  return true;
}

// Channel q of (total - own) at the corners, `stride` values a cell, weighted.
double bilinear(const corners &k, const double *t, const double *o, std::size_t stride, int q) {
  double s[4];
  for (int m = 0; m < 4; ++m) {
    s[m] = t[k.c[m] * stride + q];
    if (o)
      s[m] -= o[k.c[m] * stride + q];
  }
  return s[0] * k.w[0] + s[1] * k.w[1] + s[2] * k.w[2] + s[3] * k.w[3];
}

// Layer l's depth below the top on a window of cells dx wide over water D deep (<= 0: deep water):
// dx / 2 times 2^(l - 1), at most D.
double layer_depth_of(double dx, double D, int l) {
  const double d = 0.5 * dx * std::ldexp(1.0, l - 1);
  return D > 0.0 ? std::min(d, D) : d;
}

// The waves' motion at corners k, `depth` metres below the top, on a window of n cells of dx over
// water D deep: from the top's values (6 a cell, from channel 1) less `o` where given, and the L
// depths' (5 a cell a layer) less `od` where given. Between two depths it interpolates; past the
// deepest it decays as the window's longest wave would. A wake and its frames read it so.
void motion_at(const corners &k, int n, double dx, double D, int L, const double *top,
               const double *o, const double *deep, const double *od, double depth,
               wake_sample &out) {
  const std::size_t cells = std::size_t(n) * std::size_t(n);
  // Layer l's five (u, v, w, gx, gy) here: l 0 is the top's.
  const auto layer = [&](int l, double v[5]) {
    if (l == 0) {
      for (int q = 0; q < 5; ++q)
        v[q] = bilinear(k, top, o, kQ, q + 1);
      return;
    }
    const std::size_t at = std::size_t(l - 1) * cells * 5;
    for (int q = 0; q < 5; ++q)
      v[q] = bilinear(k, deep + at, od ? od + at : nullptr, 5, q);
  };
  double v[5];
  if (!(depth > 0.0)) { // at the top
    layer(0, v);
    out.u = v[0];
    out.v = v[1];
    out.w = v[2];
    out.gx = v[3];
    out.gy = v[4];
    return;
  }
  double d = depth;
  if (D > 0.0)
    d = std::min(d, D); // the bed's below it
  const double deepest = L > 0 ? layer_depth_of(dx, D, L) : 0.0;
  if (d >= deepest) {
    // At or past the deepest layer: it, decayed further as the window's longest wave would.
    layer(L, v);
    if (d > deepest) {
      const double f = det::exp(-(kTwoPi / (double(n) * dx)) * (d - deepest));
      for (double &q : v)
        q *= f;
    }
  } else {
    int l = 0;
    while (l + 1 < L && layer_depth_of(dx, D, l + 1) <= d)
      ++l;
    const double d0 = l == 0 ? 0.0 : layer_depth_of(dx, D, l), d1 = layer_depth_of(dx, D, l + 1);
    double a[5], b[5];
    layer(l, a);
    layer(l + 1, b);
    const double s = (d - d0) / (d1 - d0);
    for (int q = 0; q < 5; ++q)
      v[q] = a[q] + (b[q] - a[q]) * s;
  }
  out.u = v[0];
  out.v = v[1];
  out.w = v[2];
  out.gx = v[3];
  out.gy = v[4];
}

// What a body floats in, to cut its columns against: the sea held at the step's time, and on it the
// others' waves, tot - own on the window's cells (bilinear between them; 0 outside).
class wake_top final : public fluid_surface {
public:
  wake_top(const fluid_surface *sea, const std::vector<double> &tot, const std::vector<double> *own,
           int n, double x0, double y0, double dx)
      : _sea(sea), _tot(tot), _own(own), _n(n), _x0(x0), _y0(y0), _dx(dx) {}
  double level(double x, double y) const override { return _sea->level(x, y); }
  double height(double x, double y, double t) const override {
    surface_memo memo;
    return _sea->height_with(x, y, t, memo) + others(x, y);
  }
  vec3 velocity(const vec3 &p, double t) const override { return _sea->velocity(p, t); }
  std::uint64_t digest() const override { return _sea->digest(); }

private:
  double at(std::size_t c) const { return _own ? _tot[c] - (*_own)[c] : _tot[c]; }
  double others(double x, double y) const {
    const double fx = (x - _x0) / _dx, fy = (y - _y0) / _dx;
    if (!(fx >= 0.0) || !(fy >= 0.0) || !(fx <= _n - 1.0) || !(fy <= _n - 1.0))
      return 0.0;
    const int i = std::min(int(fx), _n - 2), j = std::min(int(fy), _n - 2);
    const double tx = fx - i, ty = fy - j;
    const std::size_t un = std::size_t(_n), c = std::size_t(j) * un + std::size_t(i);
    return (at(c) * (1.0 - tx) + at(c + 1) * tx) * (1.0 - ty) +
           (at(c + un) * (1.0 - tx) + at(c + un + 1) * tx) * ty;
  }
  const fluid_surface *_sea;
  const std::vector<double> &_tot;
  const std::vector<double> *_own;
  int _n;
  double _x0, _y0, _dx;
};

} // namespace

fluid_wake::fluid_wake(const field_wake &p, double gravity)
    : _p(checked(p)), _n(p.cells), _dx(p.cell), _gravity(gravity),
      _engine(std::make_unique<ocean::ewave>(engine_params(p, gravity, 0.0))), _fft(p.cells) {
  _total.assign(std::size_t(_n) * std::size_t(_n) * kQ, 0.0);
}

void fluid_wake::set_gravity(double gravity) {
  if (gravity == _gravity)
    return;
  _gravity = gravity;
  remake();
}

void fluid_wake::remake() {
  _engine = std::make_unique<ocean::ewave>(engine_params(_p, _gravity, _T));
  if (!_mask.empty())
    _engine->set_mask(_mask);
}

void fluid_wake::remask() {
  if (!_p.shore)
    return;
  if (!_placed) {
    if (!_mask.empty()) {
      _mask.clear();
      remake();
    }
    return;
  }
  // Each cell's world point from its world cell, so a cell keeps its value as the window moves
  // (and the states, moved with it, keep their walls at 0).
  const int n = _n;
  const std::size_t un = std::size_t(n);
  _mask.assign(un * un, 0.0);
  for (int j = 0; j < n; ++j)
    for (int i = 0; i < n; ++i) {
      const double m =
          _p.shore->mask(double(_ci + std::int64_t(i)) * _dx, double(_cj + std::int64_t(j)) * _dx);
      _mask[std::size_t(j) * un + std::size_t(i)] = finite(m) ? std::clamp(m, 0.0, 1.0) : 0.0;
    }
  _engine->set_mask(_mask);
}

double fluid_wake::layer_depth(int l) const { return layer_depth_of(_dx, _p.depth, l); }

const std::vector<double> &fluid_wake::decay(int l, bool up) const {
  std::vector<double> &out = _decay[up ? 1 : 0][l - 1];
  if (!out.empty())
    return out;
  const int n = _n;
  const std::size_t un = std::size_t(n);
  const double inv = 1.0 / (double(n) * double(n)); // the inverse FFT's (exact: a power of two)
  const double d = layer_depth(l), D = _p.depth;
  const double dk = kTwoPi / (double(n) * _dx);
  out.resize(un * un);
  for (int j = 0; j < n; ++j) {
    const double ky = dk * double(j < n / 2 ? j : j - n);
    for (int i = 0; i < n; ++i) {
      const double kx = dk * double(i < n / 2 ? i : i - n);
      const double k = std::sqrt(kx * kx + ky * ky);
      double c;
      if (!(D > 0.0) || k * D > 20.0) { // deep water: e^{-k d} for both
        c = det::exp(-k * d);
      } else if (!(k > 0.0)) { // the mean: no sideways motion to decay; dh/dt falls to 0 at the bed
        c = up ? 1.0 - d / D : 1.0;
      } else { // cosh(k (D - d)) / cosh(k D) sideways, sinh(k (D - d)) / sinh(k D) up
        const double a = det::exp(-k * d), b = det::exp(-k * (2.0 * D - d)),
                     e = det::exp(-2.0 * k * D);
        c = up ? (a - b) / (1.0 - e) : (a + b) / (1.0 + e);
      }
      out[std::size_t(j) * un + std::size_t(i)] = c * inv;
    }
  }
  return out;
}

int fluid_wake::own(std::uint32_t id) const {
  const auto it = std::lower_bound(_ids.begin(), _ids.end(), id);
  return it != _ids.end() && *it == id ? int(it - _ids.begin()) : -1;
}

bool fluid_wake::cell_of(double v, std::int64_t &out) const {
  const double f = v / _dx;
  if (!(std::fabs(f) < kFar))
    return false;
  out = std::llround(f);
  return true;
}

namespace {

// Central differences of a and b at cell c along `step` (1: x, n: y), into *da and *db. A wall
// neighbour (mask 0) is taken as the cell's own value, the no-flux wall's mirror image; a cell
// between two walls has none. Without a mask, the plain central difference.
void differences(const double *mask, const double *a, const double *b, std::size_t c,
                 std::size_t step, double inv, double *da, double *db) {
  if (!mask) {
    *da = (a[c + step] - a[c - step]) * inv;
    *db = (b[c + step] - b[c - step]) * inv;
    return;
  }
  const std::size_t lo = mask[c - step] > 0.0 ? c - step : c;
  const std::size_t hi = mask[c + step] > 0.0 ? c + step : c;
  *da = (a[hi] - a[lo]) * inv;
  *db = (b[hi] - b[lo]) * inv;
}

} // namespace

void fluid_wake::derive(state &s) const {
  const int n = _n;
  const std::size_t un = std::size_t(n);
  const double inv = 1.0 / (2.0 * _dx);
  s.f.assign(un * un * kQ, 0.0);
  // This pass and the others over every cell (deepen, sum, the wave step's dh/dt) index through
  // raw pointers: an unoptimized build calls std::vector's operator[] for each element, which cost
  // a Debug build more than their arithmetic. The operations and their order are the same.
  const double *mask = _mask.empty() ? nullptr : _mask.data();
  const double *h = s.h.data(), *phi = s.phi.data(), *w = s.w.data();
  double *out = s.f.data();
  for (int j = 0; j < n; ++j)
    for (int i = 0; i < n; ++i) {
      const std::size_t c = std::size_t(j) * un + std::size_t(i);
      if (mask && !(mask[c] > 0.0))
        continue; // land: no waves
      double *f = out + c * kQ;
      f[0] = h[c];
      f[3] = w[c];
      // Central differences inside; the border cells (deep in the sponge) give none.
      if (i > 0 && i < n - 1)
        differences(mask, phi, h, c, 1, inv, &f[1], &f[4]);
      if (j > 0 && j < n - 1)
        differences(mask, phi, h, c, un, inv, &f[2], &f[5]);
    }
}

void fluid_wake::deepen(const state &s) const {
  const int n = _n, L = _layers;
  const std::size_t un = std::size_t(n), cells = un * un;
  s.deep.assign(std::size_t(L) * cells * 5, 0.0);
  if (L == 0 || (quiet(s.h, s.phi) && quiet(s.w, s.w)))
    return;
  // phi + i h and dh/dt over the window, extended past the walls: water cells as they are, each
  // ghost the mirror image the ewave steps with (its weighted corners), other walls 0. So a
  // wall's image decays with the water it mirrors and the wall stays no-flux at every depth.
  _work[0].assign(cells * 2, 0.0);
  _work[1].assign(cells * 2, 0.0);
  double *a = _work[0].data(), *b = _work[1].data();
  {
    const double *phi = s.phi.data(), *h = s.h.data(), *w = s.w.data();
    for (std::size_t c = 0; c < cells; ++c) {
      a[c * 2] = phi[c];
      a[c * 2 + 1] = h[c];
      b[c * 2] = w[c];
    }
  }
  if (!_mask.empty())
    for (const ocean::ewave_ghost &g : _engine->ghosts()) {
      const std::size_t q[4] = {g.corner, g.corner + 1, g.corner + un, g.corner + un + 1};
      const std::size_t at = std::size_t(g.cell) * 2;
      a[at] =
          g.w[0] * s.phi[q[0]] + g.w[1] * s.phi[q[1]] + g.w[2] * s.phi[q[2]] + g.w[3] * s.phi[q[3]];
      a[at + 1] = g.w[0] * s.h[q[0]] + g.w[1] * s.h[q[1]] + g.w[2] * s.h[q[2]] + g.w[3] * s.h[q[3]];
      b[at] = g.w[0] * s.w[q[0]] + g.w[1] * s.w[q[1]] + g.w[2] * s.w[q[2]] + g.w[3] * s.w[q[3]];
    }
  _fft.run_2d(a, -1);
  _fft.run_2d(b, -1);
  // dh/dt at every depth first, two depths an inverse transform (each spectrum is a real field's).
  std::vector<double> zv(cells * 2), upv(std::size_t(L) * cells);
  double *z = zv.data(), *up = upv.data();
  for (int l = 1; l <= L; l += 2) {
    const double *c0 = decay(l, true).data();
    const double *c1 = l + 1 <= L ? decay(l + 1, true).data() : nullptr;
    for (std::size_t c = 0; c < cells; ++c) {
      const double br = b[c * 2], bi = b[c * 2 + 1];
      const double k1 = c1 ? c1[c] : 0.0;
      z[c * 2] = br * c0[c] - bi * k1;
      z[c * 2 + 1] = bi * c0[c] + br * k1;
    }
    _fft.run_2d(z, +1);
    for (std::size_t c = 0; c < cells; ++c) {
      up[std::size_t(l - 1) * cells + c] = z[c * 2];
      if (c1)
        up[std::size_t(l) * cells + c] = z[c * 2 + 1];
    }
  }
  // Then phi and h at each depth, and what a reader takes of them.
  const double inv = 1.0 / (2.0 * _dx);
  const double *mask = _mask.empty() ? nullptr : _mask.data();
  std::vector<double> phiv(cells), hv(cells);
  double *phi = phiv.data(), *h = hv.data();
  for (int l = 1; l <= L; ++l) {
    const double *side = decay(l, false).data();
    for (std::size_t c = 0; c < cells; ++c) {
      z[c * 2] = a[c * 2] * side[c];
      z[c * 2 + 1] = a[c * 2 + 1] * side[c];
    }
    _fft.run_2d(z, +1);
    for (std::size_t c = 0; c < cells; ++c) {
      phi[c] = z[c * 2];
      h[c] = z[c * 2 + 1];
    }
    double *out = s.deep.data() + std::size_t(l - 1) * cells * 5;
    const double *upl = up + std::size_t(l - 1) * cells;
    for (int j = 0; j < n; ++j)
      for (int i = 0; i < n; ++i) {
        const std::size_t c = std::size_t(j) * un + std::size_t(i);
        if (mask && !(mask[c] > 0.0))
          continue; // land
        double *f = out + c * 5;
        f[2] = upl[c];
        if (i > 0 && i < n - 1)
          differences(mask, phi, h, c, 1, inv, &f[0], &f[3]);
        if (j > 0 && j < n - 1)
          differences(mask, phi, h, c, un, inv, &f[1], &f[4]);
      }
  }
}

void fluid_wake::sum() {
  std::fill(_total.begin(), _total.end(), 0.0);
  _ids.clear();
  _byIndex.clear();
  double *t = _total.data();
  for (const auto &e : _states) { // id order
    _ids.push_back(e.first);
    _byIndex.push_back(&e.second);
    const double *f = e.second.f.data();
    for (std::size_t c = 0, m = _total.size(); c < m; ++c)
      t[c] += f[c];
  }
}

void fluid_wake::ready_depths() const {
  if (!_depthsDue)
    return;
  _depthsDue = false;
  _deepLayers = _layers;
  _deepTotal.assign(std::size_t(_layers) * std::size_t(_n) * std::size_t(_n) * 5, 0.0);
  double *t = _deepTotal.data();
  for (const auto &e : _states) { // id order
    deepen(e.second);
    const double *d = e.second.deep.data();
    for (std::size_t c = 0, m = _deepTotal.size(); c < m; ++c)
      t[c] += d[c];
  }
}

void fluid_wake::shift(int di, int dj) {
  // Cell (i, j) takes what was at (i + di, j + dj); what enters is flat (and no body's columns).
  const int n = _n;
  const std::size_t un = std::size_t(n);
  std::vector<double> tmp(un * un);
  const auto move = [&](std::vector<double> &a) {
    for (int j = 0; j < n; ++j)
      for (int i = 0; i < n; ++i) {
        const int si = i + di, sj = j + dj;
        tmp[std::size_t(j) * un + std::size_t(i)] = si >= 0 && si < n && sj >= 0 && sj < n
                                                        ? a[std::size_t(sj) * un + std::size_t(si)]
                                                        : 0.0;
      }
    a.swap(tmp);
  };
  for (auto &e : _states) {
    move(e.second.h);
    move(e.second.phi);
    move(e.second.w);
    move(e.second.zeta);
  }
  _ci += di;
  _cj += dj;
}

void fluid_wake::place(std::int64_t ti, std::int64_t tj, int &si0, int &si1, int &sj0, int &sj1) {
  const int n = _n;
  if (!_placed) {
    _placed = true;
    _ci = ti;
    _cj = tj;
    remask();
    return;
  }
  if (std::llabs(ti - _ci) >= n || std::llabs(tj - _cj) >= n) { // nothing carries over
    for (auto &e : _states) {
      std::fill(e.second.h.begin(), e.second.h.end(), 0.0);
      std::fill(e.second.phi.begin(), e.second.phi.end(), 0.0);
      std::fill(e.second.w.begin(), e.second.w.end(), 0.0);
      std::fill(e.second.zeta.begin(), e.second.zeta.end(), 0.0);
    }
    _ci = ti;
    _cj = tj;
    si1 = sj1 = 0;
  } else {
    const int di = int(ti - _ci), dj = int(tj - _cj);
    shift(di, dj);
    si0 = std::max(0, -di);
    si1 = std::min(n, n - di);
    sj0 = std::max(0, -dj);
    sj1 = std::min(n, n - dj);
  }
  remask(); // each cell keeps its world cell's value, so the waves that came keep their walls
}

void fluid_wake::pin(bool placed, std::int64_t ci, std::int64_t cj) {
  // A window placed so far off that moving it would overflow its cells' arithmetic is no wake's
  // (as parse refuses one).
  need(!placed || (ci >= -kFarCell && ci <= kFarCell && cj >= -kFarCell && cj <= kFarCell),
       "a pinned window's cell is out of range");
  _pin.on = true;
  _pin.placed = placed;
  _pin.ci = placed ? ci : 0;
  _pin.cj = placed ? cj : 0;
}

std::uint64_t fluid_wake::period_steps(double fixed_dt) const {
  // Whole steps nearest the period, at least one (the ratio bounded: the period is at most 10 s).
  const double ratio = std::min(std::max(_p.period / fixed_dt, 1.0), 1.0e6);
  return static_cast<std::uint64_t>(std::llround(ratio));
}

void fluid_wake::ready_step(double T) {
  if (_p.shore && T != _T) { // the no-flux engine's substep divides the wave step
    _T = T;
    remake();
  }
}

bool fluid_wake::begin_step(double fixed_dt, double &dt) {
  const std::uint64_t k = period_steps(fixed_dt);
  const bool due = _count % k == 0;
  ++_count;
  dt = static_cast<double>(k) * fixed_dt;
  ready_step(dt);
  return due;
}

void fluid_wake::place_by(const std::vector<wake_body> &bodies, int &si0, int &si1, int &sj0,
                          int &sj1) {
  const int n = _n;
  // The window's place: where it holds the most bodies in the water, a boat counting kBoatWeight.
  // A proposal is the bodies within the window's inner square (the window less its sponge) round
  // a body; the best proposal wins over what the window holds now only when it holds more, and the
  // window then centres on what it holds (moving by whole cells once that is cells / 8 off).
  const double inner = std::max(0.5 * n - _p.sponge_cells, 0.25 * n) * _dx;
  const auto weight = [](const wake_body &b) { return b.hull ? kBoatWeight : 1.0; };
  // The bodies in the water within `inner` of (cx, cy): their weight and their box's middle.
  const auto hold = [&](double cx, double cy, double &mx, double &my) {
    double w = 0.0, x0 = 0.0, x1 = 0.0, y0 = 0.0, y1 = 0.0;
    for (const wake_body &b : bodies) {
      if (!b.in_water || !b.outline || std::fabs(b.position.x - cx) > inner ||
          std::fabs(b.position.y - cy) > inner)
        continue;
      if (w == 0.0) {
        x0 = x1 = b.position.x;
        y0 = y1 = b.position.y;
      } else {
        x0 = std::min(x0, b.position.x);
        x1 = std::max(x1, b.position.x);
        y0 = std::min(y0, b.position.y);
        y1 = std::max(y1, b.position.y);
      }
      w += weight(b);
    }
    mx = 0.5 * (x0 + x1);
    my = 0.5 * (y0 + y1);
    return w;
  };
  // The bodies that propose: every boat, then the first body (by id) in each occupied square of a
  // grid `inner` wide (in the grid's order), at most kProposals in all, so placing the window costs
  // at most kProposals x the bodies a wave step however many bodies float.
  std::vector<const wake_body *> proposers;
  std::map<std::pair<std::int64_t, std::int64_t>, const wake_body *> firstIn;
  const auto square = [inner](double v) {
    return static_cast<std::int64_t>(std::clamp(std::floor(v / inner), -1e15, 1e15));
  };
  for (const wake_body &b : bodies) { // id order
    if (!b.in_water || !b.outline)
      continue;
    if (b.hull)
      proposers.push_back(&b);
    else
      firstIn.emplace(std::make_pair(square(b.position.x), square(b.position.y)), &b);
  }
  for (const auto &e : firstIn)
    proposers.push_back(e.second);
  if (proposers.size() > kProposals)
    proposers.resize(kProposals);
  double best = 0.0, bx = 0.0, by = 0.0;
  for (const wake_body *p : proposers) { // the first of equals wins
    const wake_body &b = *p;
    double mx, my;
    const double w = hold(b.position.x, b.position.y, mx, my);
    if (w > best) {
      best = w;
      bx = mx;
      by = my;
    }
  }
  if (best > 0.0) {
    double cx = bx, cy = by;
    if (_placed) {
      const double mid = 0.5 * double(n - 1);
      double hx, hy;
      const double now = hold((double(_ci) + mid) * _dx, (double(_cj) + mid) * _dx, hx, hy);
      if (now >= best) { // keep what it holds
        cx = hx;
        cy = hy;
      }
    }
    std::int64_t ti = 0, tj = 0;
    if (cell_of(cx, ti) && cell_of(cy, tj)) {
      ti -= n / 2;
      tj -= n / 2;
      if (!_placed || std::llabs(ti - _ci) > n / 8 || std::llabs(tj - _cj) > n / 8)
        place(ti, tj, si0, si1, sj0, sj1);
    }
  }
}

void fluid_wake::advance(std::vector<wake_body> &bodies, const vec3 &lo, const vec3 &hi,
                         const std::function<const fluid_surface *()> &sea, double t, double T,
                         std::vector<std::uint32_t> &wake_up) {
  const int n = _n;
  const std::size_t un = std::size_t(n), cells = un * un;

  // Nothing to do while every body sleeps and no wave is left: the surface is not read (as the
  // step without a wake reads none then). No body holds a slot meanwhile; a body awake in the
  // window again takes one with its columns then.
  bool awake = false;
  for (const wake_body &b : bodies)
    awake = awake || (b.active && b.over);
  bool still = true;
  for (const auto &e : _states)
    still = still && quiet(e.second.h, e.second.phi);
  if (!awake && still) {
    for (auto &e : _states)
      e.second.source = false;
    return;
  }

  // Which bodies are in the water: over the field's box, reaching below its top there (and how
  // far, for the depths the waves' motion is kept at).
  const fluid_surface *surface = sea();
  std::vector<double> below(bodies.size(), 0.0);
  for (std::size_t k = 0; k < bodies.size(); ++k) {
    wake_body &b = bodies[k];
    b.in_water = false;
    if (!b.over)
      continue;
    surface_memo memo;
    const double top = std::min(hi.z, surface->height_with(b.position.x, b.position.y, t, memo));
    b.in_water = b.lo[2] < top && b.hi[2] > lo.z;
    below[k] = top - b.lo[2];
  }

  // The states move on by T, one after another through the engine, and give dh/dt over it; one
  // whose waves are all below kFaded is let go (zeroed: it steps no more until a source). Between
  // walls the engine runs whole substeps of T: the time given it is their count times the substep,
  // so it carries no remainder from one state to the next.
  const double run =
      _engine->ghosts().empty() ? T : double(_engine->substeps(T)) * _engine->substep();
  for (auto &e : _states) {
    state &s = e.second;
    if (quiet(s.h, s.phi)) {
      std::fill(s.w.begin(), s.w.end(), 0.0);
      continue;
    }
    _engine->set_state(s.h, s.phi);
    _engine->step(run);
    const double *h2 = _engine->height().data(), *phi2 = _engine->phi().data(), *h = s.h.data();
    double *w = s.w.data();
    double largest = 0.0;
    for (std::size_t c = 0; c < cells; ++c) {
      w[c] = (h2[c] - h[c]) / T;
      largest = std::max(largest, std::max(std::fabs(h2[c]), std::fabs(phi2[c])));
    }
    s.h = _engine->height();
    s.phi = _engine->phi();
    if (largest < kFaded) {
      std::fill(s.h.begin(), s.h.end(), 0.0);
      std::fill(s.phi.begin(), s.phi.end(), 0.0);
      std::fill(s.w.begin(), s.w.end(), 0.0);
    }
  }

  int si0 = 0, si1 = n, sj0 = 0, sj1 = n; // the cells that were in the window before a move
  if (_pin.on) {
    // A mirror's window: where the pin says (wake_replica.h), never where the bodies are.
    if (_pin.placed) {
      if (!_placed || _pin.ci != _ci || _pin.cj != _cj)
        place(_pin.ci, _pin.cj, si0, si1, sj0, sj1);
    } else if (_placed) { // lifted: its waves go
      _placed = false;
      _states.clear();
      remask();
      sum();
      _outside = 0;
      _layers = 0;
      _depthsDue = true;
    }
  } else {
    place_by(bodies, si0, si1, sj0, sj1);
  }
  if (!_placed)
    return;

  // The sources.
  const double x0 = double(_ci) * _dx, y0 = double(_cj) * _dx, half = 0.5 * _dx;
  const double wx0 = x0 - half, wx1 = x0 + (double(n) - 0.5) * _dx;
  const double wy0 = y0 - half, wy1 = y0 + (double(n) - 0.5) * _dx;
  const auto inside = [&](const wake_body &b) {
    return b.hi[0] >= wx0 && b.lo[0] <= wx1 && b.hi[1] >= wy0 && b.lo[1] <= wy1;
  };
  _outside = 0;
  for (const wake_body &b : bodies)
    _outside += b.in_water && b.outline && !inside(b) ? 1 : 0;
  immersion_grid g;
  g.nx = g.ny = n;
  g.dx = _dx;
  g.origin_x = x0;
  g.origin_y = y0;
  g.samples = _p.samples;
  // The others' waves now (after the step and the move), for each body to float in: the sum of the
  // states' heights, less its own.
  std::vector<double> tot(cells, 0.0);
  for (const auto &e : _states)
    for (std::size_t c = 0; c < cells; ++c)
      tot[c] += e.second.h[c];
  std::vector<double> zeta(cells), dh(cells), tmp(cells);
  const auto columns = [&](const wake_body &b, const std::vector<double> *own) {
    std::fill(zeta.begin(), zeta.end(), 0.0);
    const wake_top top(surface, tot, own, n, x0, y0, _dx);
    immersion_water water;
    water.surface = &top;
    water.time = t;
    water.lo = lo;
    water.hi = hi;
    return add_immersion(*b.outline, b.position, b.rotation, water, g, zeta);
  };
  const auto find = [&](std::uint32_t id) -> const wake_body * {
    const auto it = std::lower_bound(bodies.begin(), bodies.end(), id,
                                     [](const wake_body &b, std::uint32_t v) { return b.id < v; });
    return it != bodies.end() && it->id == id ? &*it : nullptr;
  };
  int sourcing = 0;
  for (auto &e : _states) {
    state &s = e.second;
    if (!s.source)
      continue;
    const wake_body *b = find(e.first);
    // Gone from the world or the window, or asleep (at rest as the world sees it, so it makes no
    // waves): it gives its slot up, and its waves fade from here.
    if (!b || !b->outline || !inside(*b) || !b->active) {
      s.source = false;
      continue;
    }
    ++sourcing;
    columns(*b, &s.h);
    for (int j = 0; j < n; ++j)
      for (int i = 0; i < n; ++i) {
        const std::size_t c = std::size_t(j) * un + std::size_t(i);
        const bool kept = i >= si0 && i < si1 && j >= sj0 && j < sj1;
        dh[c] = kept ? -(zeta[c] - s.zeta[c]) : 0.0;
      }
    // [1 2 1] / 4 along x, then y: the volume kept, edges under two cells taken out. Times the
    // mask with a shore, as the ewave's sources: none on land, less on a beach.
    for (int j = 0; j < n; ++j)
      for (int i = 0; i < n; ++i) {
        const std::size_t c = std::size_t(j) * un + std::size_t(i);
        tmp[c] = 0.5 * dh[c] + 0.25 * ((i > 0 ? dh[c - 1] : 0.0) + (i < n - 1 ? dh[c + 1] : 0.0));
      }
    for (int j = 0; j < n; ++j)
      for (int i = 0; i < n; ++i) {
        const std::size_t c = std::size_t(j) * un + std::size_t(i);
        const double add =
            0.5 * tmp[c] + 0.25 * ((j > 0 ? tmp[c - un] : 0.0) + (j < n - 1 ? tmp[c + un] : 0.0));
        s.h[c] += _mask.empty() ? add : add * _mask[c];
      }
    s.zeta.swap(zeta);
    zeta.resize(cells);
  }

  // New sources, in the slots free: the awake bodies in the water and the window without one, the
  // boats first, then nearest the centre first.
  std::vector<const wake_body *> fresh;
  for (const wake_body &b : bodies) {
    if (!b.in_water || !b.outline || !b.active || !inside(b))
      continue;
    const auto it = _states.find(b.id);
    if (it == _states.end() || !it->second.source)
      fresh.push_back(&b);
  }
  const double mx = x0 + 0.5 * double(n - 1) * _dx, my = y0 + 0.5 * double(n - 1) * _dx;
  std::stable_sort(fresh.begin(), fresh.end(), [&](const wake_body *a, const wake_body *b) {
    if (a->hull != b->hull)
      return a->hull;
    const double da =
        (a->position.x - mx) * (a->position.x - mx) + (a->position.y - my) * (a->position.y - my);
    const double db =
        (b->position.x - mx) * (b->position.x - mx) + (b->position.y - my) * (b->position.y - my);
    return da < db; // ties keep the id order
  });
  const auto largest = [&](const state &s) {
    double m = 0.0;
    for (std::size_t c = 0; c < cells; ++c)
      m = std::max(m, std::fabs(s.h[c]));
    return m;
  };
  for (const wake_body *b : fresh) {
    if (sourcing >= _p.sources)
      break;
    auto it = _states.find(b->id);
    if (it == _states.end()) {
      if (_states.size() >= std::size_t(_p.sources + kMaxFading)) {
        // Room: the faintest fading state goes (the lowest id among equals).
        auto drop = _states.end();
        double least = 0.0;
        for (auto o = _states.begin(); o != _states.end(); ++o) {
          if (o->second.source)
            continue;
          const double m = largest(o->second);
          if (drop == _states.end() || m < least) {
            drop = o;
            least = m;
          }
        }
        if (drop == _states.end())
          break;
        _states.erase(drop);
      }
      state s;
      s.body = b->id;
      s.h.assign(cells, 0.0);
      s.phi.assign(cells, 0.0);
      s.w.assign(cells, 0.0);
      it = _states.emplace(b->id, std::move(s)).first;
    }
    // Its columns now are its last: it makes waves from the next step on.
    columns(*b, &it->second.h);
    it->second.zeta = zeta;
    it->second.source = true;
    ++sourcing;
  }

  // Faded states no body feeds go.
  for (auto it = _states.begin(); it != _states.end();) {
    if (!it->second.source && quiet(it->second.h, it->second.phi))
      it = _states.erase(it);
    else
      ++it;
  }

  // The depths the motion is kept at: down past the deepest point a body in the water and the
  // window reaches below the top, by half again (the bodies move between the waves' steps).
  double reach = 0.0;
  for (std::size_t k = 0; k < bodies.size(); ++k)
    if (bodies[k].in_water && inside(bodies[k]))
      reach = std::max(reach, below[k]);
  _layers = 0;
  if (reach > 0.0) {
    _layers = 1;
    while (_layers < kMaxLayers && layer_depth(_layers) < 1.5 * reach &&
           !(_p.depth > 0.0 && layer_depth(_layers) >= _p.depth))
      ++_layers;
  }

  for (auto &e : _states)
    derive(e.second);
  sum();
  _depthsDue = true; // ready_depths makes them for the first read below the top

  // The sleeping bodies in the water the others' waves reach.
  for (const wake_body &b : bodies) {
    if (b.active || !b.in_water || !inside(b))
      continue;
    wake_sample ws;
    sample(own(b.id), b.position.x, b.position.y, ws);
    if (std::fabs(ws.h) > kWakeHeight)
      wake_up.push_back(b.id);
  }
}

void fluid_wake::sample(int own, double x, double y, wake_sample &out) const {
  out = wake_sample{};
  if (!_placed)
    return;
  const int n = _n;
  const double fx = (x - double(_ci) * _dx) / _dx, fy = (y - double(_cj) * _dx) / _dx;
  if (!(fx >= 0.0) || !(fy >= 0.0) || !(fx <= n - 1.0) || !(fy <= n - 1.0))
    return;
  const int i = std::min(int(fx), n - 2), j = std::min(int(fy), n - 2);
  const double tx = fx - i, ty = fy - j;
  const std::size_t un = std::size_t(n), c = std::size_t(j) * un + std::size_t(i);
  const double w00 = (1.0 - tx) * (1.0 - ty), w10 = tx * (1.0 - ty), w01 = (1.0 - tx) * ty,
               w11 = tx * ty;
  const std::size_t a = c * kQ, b = (c + 1) * kQ, d = (c + un) * kQ, e = (c + un + 1) * kQ;
  const double *t = _total.data();
  const double *o =
      own >= 0 && std::size_t(own) < _byIndex.size() ? _byIndex[own]->f.data() : nullptr;
  double v[kQ];
  for (int q = 0; q < kQ; ++q) {
    double s00 = t[a + q], s10 = t[b + q], s01 = t[d + q], s11 = t[e + q];
    if (o) {
      s00 -= o[a + q];
      s10 -= o[b + q];
      s01 -= o[d + q];
      s11 -= o[e + q];
    }
    v[q] = s00 * w00 + s10 * w10 + s01 * w01 + s11 * w11;
  }
  out.h = v[0];
  out.u = v[1];
  out.v = v[2];
  out.w = v[3];
  out.gx = v[4];
  out.gy = v[5];
}

double fluid_wake::height(int own, double x, double y) const {
  corners k;
  if (!_placed || !corners_of(_n, _dx, double(_ci) * _dx, double(_cj) * _dx, x, y, k))
    return 0.0;
  const double *o =
      own >= 0 && std::size_t(own) < _byIndex.size() ? _byIndex[own]->f.data() : nullptr;
  return bilinear(k, _total.data(), o, kQ, 0);
}

void fluid_wake::motion(int own, double x, double y, double depth, wake_sample &out) const {
  out = wake_sample{};
  corners k;
  if (!_placed || !corners_of(_n, _dx, double(_ci) * _dx, double(_cj) * _dx, x, y, k))
    return;
  const bool mine = own >= 0 && std::size_t(own) < _byIndex.size();
  const double *o = mine ? _byIndex[own]->f.data() : nullptr;
  const std::vector<double> *od = mine ? &_byIndex[own]->deep : nullptr;
  motion_at(k, _n, _dx, _p.depth, _deepLayers, _total.data(), o, _deepTotal.data(),
            od && od->size() == _deepTotal.size() ? od->data() : nullptr, depth, out);
}

fluid_wake::ahead fluid_wake::others(std::uint32_t own) const {
  const std::size_t cells = std::size_t(_n) * std::size_t(_n);
  ahead a;
  a.own = own;
  a.h.assign(cells, 0.0);
  a.phi.assign(cells, 0.0);
  a.w.assign(cells, 0.0);
  double *h = a.h.data(), *phi = a.phi.data(), *w = a.w.data();
  for (const auto &e : _states) { // id order
    if (e.first == own)
      continue;
    const double *sh = e.second.h.data(), *sp = e.second.phi.data(), *sw = e.second.w.data();
    for (std::size_t c = 0; c < cells; ++c) {
      h[c] += sh[c];
      phi[c] += sp[c];
      w[c] += sw[c];
    }
  }
  return a;
}

void fluid_wake::step_ahead(ahead &a, int m, double T) const {
  if (m <= 0)
    return;
  a.steps += m;
  if (quiet(a.h, a.phi)) {
    std::fill(a.w.begin(), a.w.end(), 0.0);
    return;
  }
  // As advance steps a state: through the engine by T (whole substeps between walls), dh/dt over
  // the last step.
  const std::size_t cells = a.h.size();
  const double run =
      _engine->ghosts().empty() ? T : double(_engine->substeps(T)) * _engine->substep();
  for (int s = 0; s < m; ++s) {
    _engine->set_state(a.h, a.phi);
    _engine->step(run);
    const double *h2 = _engine->height().data(), *h = a.h.data();
    double *w = a.w.data();
    for (std::size_t c = 0; c < cells; ++c)
      w[c] = (h2[c] - h[c]) / T;
    a.h = _engine->height();
    a.phi = _engine->phi();
  }
}

std::shared_ptr<const wake_window_frame> fluid_wake::frame(const ahead &a) const {
  if (!_placed || _states.empty())
    return nullptr;
  auto f = std::make_shared<wake_window_frame>();
  f->n = _n;
  f->dx = _dx;
  f->water_depth = _p.depth;
  f->x0 = double(_ci) * _dx;
  f->y0 = double(_cj) * _dx;
  if (a.steps == 0) {
    // The states less own's as sample() and motion() take them: each value the sum less own's,
    // which is what they work out at each corner before weighing it.
    ready_depths();
    const int i = own(a.own);
    const state *o = i >= 0 ? _byIndex[std::size_t(i)] : nullptr;
    f->top = _total;
    if (o)
      for (std::size_t c = 0, m = _total.size(); c < m; ++c)
        f->top[c] = _total[c] - o->f[c];
    f->layers = _deepLayers;
    f->deep = _deepTotal;
    if (o && o->deep.size() == _deepTotal.size())
      for (std::size_t c = 0, m = _deepTotal.size(); c < m; ++c)
        f->deep[c] = _deepTotal[c] - o->deep[c];
    return f;
  }
  // Stepped on: its sum as one state, read as a state is (at the depths kept now).
  state s;
  s.body = a.own;
  s.source = false;
  s.h = a.h;
  s.phi = a.phi;
  s.w = a.w;
  derive(s);
  deepen(s);
  f->top = std::move(s.f);
  f->layers = _layers;
  f->deep = std::move(s.deep);
  return f;
}

std::shared_ptr<const wake_window_frame> fluid_wake::others_ahead(std::uint32_t own, int m,
                                                                  double T) const {
  if (!_placed || _states.empty())
    return nullptr;
  if (m <= 0) {
    ahead a;
    a.own = own;
    return frame(a);
  }
  ahead a = others(own);
  step_ahead(a, m, T);
  return frame(a);
}

wake_info fluid_wake::info(double fixed_dt) const {
  wake_info w;
  w.placed = _placed;
  w.x0 = double(_ci) * _dx;
  w.y0 = double(_cj) * _dx;
  w.ci = _ci;
  w.cj = _cj;
  w.cell = _dx;
  w.cells = _n;
  w.windows = int(_states.size());
  w.outside = _outside;
  for (const auto &e : _states)
    if (e.second.source) {
      body_id id;
      id.value = e.first;
      w.sources.push_back(id);
    }
  w.count = _count;
  w.period_steps = fixed_dt > 0.0 ? period_steps(fixed_dt) : 0;
  return w;
}

double wake_window_frame::height(double x, double y) const {
  corners k;
  if (!corners_of(n, dx, x0, y0, x, y, k))
    return 0.0;
  return bilinear(k, top.data(), nullptr, kQ, 0);
}

void wake_window_frame::sample(double x, double y, double depth, wake_sample &out) const {
  out = wake_sample{};
  corners k;
  if (!corners_of(n, dx, x0, y0, x, y, k))
    return;
  motion_at(k, n, dx, water_depth, layers, top.data(), nullptr, deep.data(), nullptr, depth, out);
}

void wake_window_frame::motion(double x, double y, double depth, wake_reading &out) const {
  wake_sample s;
  sample(x, y, depth, s);
  out.u = s.u;
  out.v = s.v;
  out.w = s.w;
  out.gx = s.gx;
  out.gy = s.gy;
}

void fluid_wake::save(std::string &out) const {
  put(out, std::uint8_t(_placed ? 1 : 0));
  put(out, _ci);
  put(out, _cj);
  put(out, _count);
  put(out, std::int32_t(_outside));
  put(out, std::int32_t(_layers));
  put(out, std::uint32_t(_states.size()));
  for (const auto &e : _states) {
    put(out, e.first);
    put(out, std::uint8_t(e.second.source ? 1 : 0));
    put_values(out, e.second.h);
    put_values(out, e.second.phi);
    put_values(out, e.second.w);
    put_values(out, e.second.zeta);
  }
}

std::shared_ptr<fluid_wake::saved> fluid_wake::parse(const std::string &in, std::size_t &pos,
                                                     int version) const {
  const std::size_t cells = std::size_t(_n) * std::size_t(_n);
  auto out = std::make_shared<saved>();
  std::uint8_t placed = 0;
  std::int32_t outside = 0, layers = 0;
  std::uint32_t count = 0;
  get(in, pos, placed);
  get(in, pos, out->ci);
  get(in, pos, out->cj);
  get(in, pos, out->count);
  get(in, pos, outside);
  if (version >= 2)
    get(in, pos, layers);
  get(in, pos, count);
  need(placed <= 1 && outside >= 0 && layers >= 0 && layers <= kMaxLayers,
       "the saved wake is not one");
  out->layers = layers;
  // A window placed so far off that moving it would overflow its cells' arithmetic is no wake's:
  // cell_of places none beyond kFar.
  need(out->ci >= -kFarCell && out->ci <= kFarCell && out->cj >= -kFarCell && out->cj <= kFarCell,
       "the saved wake's window is out of range");
  need(count <= std::uint32_t(_p.sources + kMaxFading),
       "the saved wake has more states than it allows");
  out->placed = placed != 0;
  out->outside = outside;
  int sources = 0;
  for (std::uint32_t k = 0; k < count; ++k) {
    state s;
    std::uint8_t flags = 0;
    get(in, pos, s.body);
    get(in, pos, flags);
    need(flags <= 1, "the saved wake is not one");
    s.source = flags != 0;
    sources += s.source ? 1 : 0;
    get_values(in, pos, s.h, cells);
    get_values(in, pos, s.phi, cells);
    get_values(in, pos, s.w, cells);
    get_values(in, pos, s.zeta, cells);
    const std::uint32_t id = s.body; // what it gives a reader is worked out in commit (the mask)
    need(out->states.emplace(id, std::move(s)).second, "the saved wake names a body twice");
  }
  need(sources <= _p.sources, "the saved wake has more sources than it allows");
  return out;
}

void fluid_wake::commit(saved &s) {
  _placed = s.placed;
  _ci = s.ci;
  _cj = s.cj;
  _count = s.count;
  _outside = s.outside; // as the last wave step counted them (it needs the bodies and the sea)
  _layers = s.layers;
  _states.swap(s.states);
  remask(); // the window's mask at its saved place, then what each state gives a reader
  for (auto &e : _states)
    derive(e.second);
  sum();
  _depthsDue = true; // ready_depths makes them for the first read below the top
}

} // namespace detail
} // namespace physics
} // namespace cvc

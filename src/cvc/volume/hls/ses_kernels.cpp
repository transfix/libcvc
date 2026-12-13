/*
  Copyright 2011, 2026 The University of Texas at Austin

        Authors: Dr. Xu Guo Liang <xuguo@ices.utexas.edu> (HLevelSet)
        Advisor: Chandrajit Bajaj <bajaj@cs.utexas.edu>

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

// The atoms method of cvc::hls_surface: TexMol's HLevelSet_SES.cpp (getHigherOrderLevelSetSurface,
// computeFunction and the routines they call) as passes of the stepper. The arithmetic is the
// legacy code's expression for expression, in its types: float variables, double literals, and
// the float overloads of sqrt, exp, log and fabs its calls resolve to, so a value is the legacy
// library's bit for bit. What differs is listed in cvc/volume/hls_surface.h. TexMol's grid
// indexes its x, y, z as the input's z, y, x: (i * n + j) * n + k is the input's (k, j, i), so
// the field comes out x fastest on its cube.

#include "hls_kernels.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>

namespace cvc {
namespace hls_detail {
namespace {

constexpr float CVC_DBL_EPSILON = 1.0e-9f;

// ConvertToInterpolationCoefficients_1D: the exact cubic B-spline interpolation coefficients of
// one line of samples, in place.
void convert_1d(float *s, int DataLength) {
  int i, n, ni, ni1, K;
  float sum, z1, w1, w2;
  const float EPSILON = CVC_DBL_EPSILON;
  n = DataLength + 1;
  z1 = std::sqrt(3.0) - 2.0;
  K = std::log(EPSILON) / std::log(std::fabs(z1));
  sum = 0.0;
  w2 = std::pow(z1, 2 * n);
  if (n < K) {
    for (i = 1; i < n; i++) {
      w1 = std::pow(z1, i);
      sum = sum + s[i - 1] * (w1 - w2 / w1);
    }
  } else {
    for (i = 1; i < n; i++)
      sum = (sum + s[n - i - 1]) * z1;
  }
  sum = -sum / (1.0 - w2);
  n = DataLength;
  s[0] = s[0] + z1 * sum;
  for (i = 1; i < n; i++)
    s[i] = s[i] + z1 * s[i - 1];
  s[n - 1] = -z1 * s[n - 1];
  for (i = 1; i < n; i++) {
    ni = n - i;
    ni1 = ni - 1;
    s[ni1] = z1 * (s[ni] - s[ni1]);
  }
  for (i = 0; i < n; i++)
    s[i] = 6.0 * s[i];
}

// EvaluateCubicSplineOrder2PartialsAtGridPoint: the spline's value, gradient and Hessian at a grid
// point from its 27 coefficients.
void spline_partials(const tensors &T, const float *c, float dx, float dy, float dz, int nx, int ny,
                     int nz, int u, int v, int w, float *partials) {
  float c27[27], indx, indy, indz;
  take_27(c, nx, ny, nz, u, v, w, c27);
  for (int i = 0; i < 10; i++)
    partials[i] = 0.0f;
  for (int i = 0; i < 27; i++) {
    partials[0] = partials[0] + c27[i] * T.F[i];
    partials[1] = partials[1] + c27[i] * T.Fx[i];
    partials[2] = partials[2] + c27[i] * T.Fy[i];
    partials[3] = partials[3] + c27[i] * T.Fz[i];
    partials[4] = partials[4] + c27[i] * T.Fxx[i];
    partials[5] = partials[5] + c27[i] * T.Fxy[i];
    partials[6] = partials[6] + c27[i] * T.Fxz[i];
    partials[7] = partials[7] + c27[i] * T.Fyy[i];
    partials[8] = partials[8] + c27[i] * T.Fyz[i];
    partials[9] = partials[9] + c27[i] * T.Fzz[i];
  }
  indx = 1.0 / dx;
  indy = 1.0 / dy;
  indz = 1.0 / dz;
  partials[1] = partials[1] * indx;
  partials[2] = partials[2] * indy;
  partials[3] = partials[3] * indz;
  partials[4] = partials[4] * indx * indx;
  partials[5] = partials[5] * indx * indy;
  partials[6] = partials[6] * indx * indz;
  partials[7] = partials[7] * indy * indy;
  partials[8] = partials[8] * indy * indz;
  partials[9] = partials[9] * indz * indz;
}

// TexMol's Quadr_Eno_Interpolation.
void quadr_eno(const float *f0, float *u_plus, float *u_minus, float dx) {
  float f1[6], f2[5];
  divided_differences_2(f0, f1, f2, dx);
  float temp = std::fabs(f2[2]);
  if (std::fabs(f2[1]) < temp)
    *u_minus = f1[1] + f2[1] * dx * 3;
  else
    *u_minus = f1[2] + f2[2] * dx;
  if (temp < std::fabs(f2[3]))
    *u_plus = f1[2] + f2[2] * dx;
  else
    *u_plus = f1[3] + f2[3] * (-dx);
}

// Fast_Evaluate_Gauss_Map_One_Atom: subtract an atom's Gaussian, exp(-C (r^2 - radius^2)), from
// every grid point where it exceeds `epsilon`.
void gauss_map_one_atom(const float *corner, const float *dxyz, const float *center, float radius,
                        const int *nxyz, float C, float *data, float epsilon) {
  float a, b, c, dx, dy, dz, cx, cy, cz, x, y, z;
  float rr2, rr, xmin, ymin, zmin, w;
  int nx, ny, nz;
  long long wx, wy, wz, ix, iy, iz;
  a = corner[0];
  b = corner[1];
  c = corner[2];
  dx = 1.0 / dxyz[0];
  dy = 1.0 / dxyz[1];
  dz = 1.0 / dxyz[2];
  cx = center[0];
  cy = center[1];
  cz = center[2];
  nx = nxyz[0];
  ny = nxyz[1];
  nz = nxyz[2];
  rr2 = radius * radius;
  rr = rr2 - std::log(epsilon) / C;
  rr = std::sqrt(rr);
  xmin = cx - rr;
  ymin = cy - rr;
  zmin = cz - rr;
  rr = rr + rr;
  // the legacy int conversions, kept in range (an atom is never more than the grid away)
  auto index = [](float v) -> long long {
    return v >= 1.0e9f ? 1000000000LL : (v <= -1.0e9f ? -1000000000LL : (long long)(int)v);
  };
  wx = index(rr * dx);
  wy = index(rr * dy);
  wz = index(rr * dz);
  ix = index((xmin - a) * dx + 1);
  iy = index((ymin - b) * dy + 1);
  iz = index((zmin - c) * dz + 1);
  const long long i0 = std::max(ix, 0LL), i1 = std::min(ix + wx, (long long)nx - 1);
  const long long j0 = std::max(iy, 0LL), j1 = std::min(iy + wy, (long long)ny - 1);
  const long long k0 = std::max(iz, 0LL), k1 = std::min(iz + wz, (long long)nz - 1);
  for (long long i = i0; i <= i1; i++) {
    x = a + int(i) * dxyz[0];
    for (long long j = j0; j <= j1; j++) {
      y = b + int(j) * dxyz[1];
      for (long long k = k0; k <= k1; k++) {
        z = c + int(k) * dxyz[2];
        w = std::exp(-C * ((x - cx) * (x - cx) + (y - cy) * (y - cy) + (z - cz) * (z - cz) - rr2));
        const std::size_t at =
            (std::size_t(i) * std::size_t(ny) + std::size_t(j)) * std::size_t(nz) + std::size_t(k);
        data[at] = data[at] - w;
      }
    }
  }
}

class atoms_run final : public run {
public:
  atoms_run(std::vector<hls_atom> atoms, const hls_surface_params &p)
      : _in(std::move(atoms)), _p(p) {
    end = p.iterations;
    weight = float(p.weight);
  }

  void start(machine &m) override {
    _m = &m;
    queue_checking();
  }
  run_output take() override { return std::move(_out); }
  int iteration() const override { return _t; }

  double expected_units() const override {
    const double N = double(_in.size());
    const double L = double(_p.dim) * double(_p.dim);
    return 2.0 * N + 45.0 * L + double(end) * 46.0 * L + L;
  }

private:
  std::size_t at(int i, int j, int k) const {
    return (std::size_t(i) * std::size_t(ny) + std::size_t(j)) * std::size_t(nz) + std::size_t(k);
  }
  std::size_t lines() const { return std::size_t(nx) * std::size_t(ny); }

  template <class F, class T> void queue_lines(const char *phase, F per_line, T then) {
    pass p;
    p.phase = phase;
    p.count = lines();
    p.run = [this, per_line](std::size_t u) {
      per_line(int(u / std::size_t(ny)), int(u % std::size_t(ny)));
    };
    p.then = std::move(then);
    _m->start(std::move(p));
  }

  [[noreturn]] void fail(const std::string &what) const {
    throw hls_surface_error("hls_surface: " + what);
  }

  // --- checking and the grid --------------------------------------------------------------------

  void queue_checking() {
    pass p;
    p.phase = "checking";
    p.count = _in.size();
    _xyz.resize(3 * _in.size());
    _radius.resize(_in.size());
    p.run = [this](std::size_t u) {
      const hls_atom &q = _in[u];
      const double v[4] = {q.x, q.y, q.z, q.radius};
      for (int a = 0; a < 4; a++) {
        const float f = float(v[a]);
        if (!std::isfinite(v[a]) || !std::isfinite(f)) {
          char buf[160];
          std::snprintf(buf, sizeof buf, "atom %zu's %s (%g) is not a finite float", u,
                        a == 3 ? "radius" : (a == 0 ? "x" : (a == 1 ? "y" : "z")), v[a]);
          fail(buf);
        }
      }
      if (q.radius < 0.0) {
        char buf[120];
        std::snprintf(buf, sizeof buf, "atom %zu's radius (%g) is negative", u, q.radius);
        fail(buf);
      }
      float center[3];
      center[0] = float(q.x);
      center[1] = float(q.y);
      center[2] = float(q.z);
      const float radius0 = float(q.radius);
      _xyz[3 * u] = center[0];
      _xyz[3 * u + 1] = center[1];
      _xyz[3 * u + 2] = center[2];
      _radius[u] = radius0;
      // computeFunction's box and radius range (it started them at +-10000 and +-10)
      if (u == 0 || minx > center[0])
        minx = center[0];
      if (u == 0 || miny > center[1])
        miny = center[1];
      if (u == 0 || minz > center[2])
        minz = center[2];
      if (u == 0 || maxx < center[0])
        maxx = center[0];
      if (u == 0 || maxy < center[1])
        maxy = center[1];
      if (u == 0 || maxz < center[2])
        maxz = center[2];
      if (u == 0 || radius0 > maxr)
        maxr = radius0;
      if (u == 0 || radius0 < minr)
        minr = radius0;
    };
    p.then = [this] { size_grid(); };
    _m->start(std::move(p));
  }

  void size_grid() {
    if (_in.empty())
      fail("no atoms");
    if (!(maxr > 0.0f))
      fail("every atom's radius is 0");
    float width, cx, cy, cz, rx, ry, rz;
    minx = minx - 5.0;
    miny = miny - 5.0;
    minz = minz - 5.0;
    maxx = maxx + 5.0;
    maxy = maxy + 5.0;
    maxz = maxz + 5.0;
    width = maxx - minx;
    if (width < maxy - miny)
      width = maxy - miny;
    if (width < maxz - minz)
      width = maxz - minz;
    cx = 0.5 * (minx + maxx);
    cy = 0.5 * (miny + maxy);
    cz = 0.5 * (minz + maxz);
    rx = width / (maxx - minx);
    ry = width / (maxy - miny);
    rz = width / (maxz - minz);
    minx = rx * (minx - cx) + cx;
    maxx = rx * (maxx - cx) + cx;
    miny = ry * (miny - cy) + cy;
    maxy = ry * (maxy - cy) + cy;
    minz = rz * (minz - cz) + cz;
    maxz = rz * (maxz - cz) + cz;
    minExtent[0] = minx;
    maxExtent[0] = maxx;
    minExtent[1] = miny;
    maxExtent[1] = maxy;
    minExtent[2] = minz;
    maxExtent[2] = maxz;
    C = (1.0 / 0.05) * std::log(3.0) / (1.4 + minr);
    // TexMol's x, y, z are the input's z, y, x.
    corner[2] = minExtent[0];
    corner[1] = minExtent[1];
    corner[0] = minExtent[2];
    const int dim = _p.dim;
    nx = ny = nz = dim;
    dz = (maxExtent[0] - minExtent[0]) / ((double)(dim - 1));
    dy = (maxExtent[1] - minExtent[1]) / ((double)(dim - 1));
    dx = (maxExtent[2] - minExtent[2]) / ((double)(dim - 1));
    dxyz[0] = dx;
    dxyz[1] = dy;
    dxyz[2] = dz;
    n = std::size_t(dim) * std::size_t(dim) * std::size_t(dim);
    func_h.assign(n, 1.0f);
    func_phi.assign(n, 0.0f);
    bak.assign(n, 0.0f);
    coeff.assign(n, 0.0f);
    queue_gaussians();
  }

  void queue_gaussians() {
    pass p;
    p.phase = "gaussians";
    p.count = _in.size();
    p.run = [this](std::size_t u) {
      float center[3], radius0;
      const float epsilon = 1.0e-5;
      center[0] = _xyz[3 * u + 2];
      center[1] = _xyz[3 * u + 1];
      center[2] = _xyz[3 * u + 0];
      radius0 = _radius[u];
      radius0 = radius0 + 1.4; // add water molecule radius
      const int nxyz[3] = {nx, ny, nz};
      gauss_map_one_atom(corner, dxyz, center, radius0, nxyz, C, func_h.data(), epsilon);
    };
    p.then = [this] {
      _xyz = std::vector<float>();
      _radius = std::vector<float>();
      queue_initial();
    };
    _m->start(std::move(p));
  }

  // The initial function: the Gaussians' sum scaled to about a distance, cut at +-2; func_h, the
  // flow's weight, cut at +-1.
  void queue_initial() {
    gscale = 2 * C * maxr; // the legacy grad
    gscale = 1.0 / gscale;
    Height = 3.0 + 1.4;
    Height0 = Height / 2.0;
    Height1 = 3.0;
    queue_lines(
        "initial",
        [this](int i, int j) {
          const std::size_t base = at(i, j, 0);
          for (int k = 0; k < nz; k++) {
            const std::size_t q = base + std::size_t(k);
            func_phi[q] = func_h[q] * gscale;
            if (func_phi[q] < -2.0)
              func_phi[q] = -2.0;
            if (func_phi[q] > 2.0)
              func_phi[q] = 2.0;
            if (func_h[q] > 1.0)
              func_h[q] = 1.0;
            if (func_h[q] < -1.0)
              func_h[q] = -1.0;
          }
        },
        [this] {
          // func_h's coefficients, then the first re-initialisation
          queue_convert(func_h, 0, [this] {
            TotalTime = 0.0;
            queue_godunov(0, [this] {
              dt = 0.01;
              dt = dx * dx;
              _t = 0;
              queue_iteration();
            });
          });
        });
  }

  // ConvertToInterpolationCoefficients_3D on `s`: its lines along TexMol's x (the slowest axis),
  // then along y, then along z (contiguous). Each pass reads only what the one before wrote.
  void queue_convert(std::vector<float> &s, int axis, std::function<void()> then) {
    if (axis == 3) {
      then();
      return;
    }
    std::vector<float> *sp = &s;
    pass p;
    p.phase = "coefficients";
    if (axis == 0)
      p.count = std::size_t(ny) * std::size_t(nz);
    else if (axis == 1)
      p.count = std::size_t(nx) * std::size_t(nz);
    else
      p.count = std::size_t(nx) * std::size_t(ny);
    p.run = [this, sp, axis](std::size_t u) {
      float *s = sp->data();
      if (axis == 2) {
        convert_1d(s + u * std::size_t(nz), nz);
        return;
      }
      std::size_t first, stride;
      int length;
      if (axis == 0) { // v = u / nz, w = u % nz; d[u'] = s[u' * ny * nz + v * nz + w]
        first = u;
        stride = std::size_t(ny) * std::size_t(nz);
        length = nx;
      } else { // plane uu = u / nz, l = u % nz; d[i] = s[uu * ny * nz + i * nz + l]
        const std::size_t uu = u / std::size_t(nz), l = u % std::size_t(nz);
        first = uu * std::size_t(ny) * std::size_t(nz) + l;
        stride = std::size_t(nz);
        length = ny;
      }
      line.resize(std::size_t(length));
      for (int q = 0; q < length; q++)
        line[std::size_t(q)] = s[first + std::size_t(q) * stride];
      convert_1d(line.data(), length);
      for (int q = 0; q < length; q++)
        s[first + std::size_t(q) * stride] = line[std::size_t(q)];
    };
    p.then = [this, sp, axis, then] { queue_convert(*sp, axis + 1, then); };
    _m->start(std::move(p));
  }

  void queue_iteration() {
    if (_t >= end) {
      queue_output();
      return;
    }
    // the coefficients the last re-initialisation ended on, for the flow's spline partials
    queue_lines(
        "coefficients",
        [this](int i, int j) {
          const std::size_t base = at(i, j, 0);
          std::copy(func_phi.begin() + std::ptrdiff_t(base),
                    func_phi.begin() + std::ptrdiff_t(base + nz),
                    coeff.begin() + std::ptrdiff_t(base));
        },
        [this] {
          queue_convert(coeff, 0, [this] {
            queue_constraint_flow([this] {
              queue_godunov(0, [this] {
                ++_t;
                queue_iteration();
              });
            });
          });
        });
  }

  // Constraint_MeanCurvatureFlow: the mean curvature weighted by the atoms' Gaussians, plus their
  // pull, all from the splines' partials.
  void queue_constraint_flow(std::function<void()> then) {
    maxf = -1000.0;
    queue_lines(
        "flow",
        [this](int i, int j) {
          float partials[10], partials_h[10], grad1, grad2, H, w, ww, fvalue;
          for (int k = 0; k < nz; k++) {
            const std::size_t index = at(i, j, k);
            fvalue = func_phi[index];
            bak[index] = 0.0;
            if (std::fabs(fvalue) < Height) {
              spline_partials(T, coeff.data(), dx, dy, dz, nx, ny, nz, i, j, k, partials);
              grad2 =
                  partials[1] * partials[1] + partials[2] * partials[2] + partials[3] * partials[3];
              if (grad2 < 0.0001)
                grad2 = 0.0001;
              grad1 = std::sqrt(grad2);
              H = -partials[1] * (partials[4] * partials[1] + partials[5] * partials[2] +
                                  partials[6] * partials[3]) -
                  partials[2] * (partials[5] * partials[1] + partials[7] * partials[2] +
                                 partials[8] * partials[3]) -
                  partials[3] * (partials[6] * partials[1] + partials[8] * partials[2] +
                                 partials[9] * partials[3]);
              H = H / grad2 + partials[4] + partials[7] + partials[9];
              spline_partials(T, func_h.data(), dx, dy, dz, nx, ny, nz, i, j, k, partials_h);
              w = (partials_h[0] * partials_h[0] + weight) * H * grad1 +
                  4 * partials_h[0] *
                      (partials_h[1] * partials[1] + partials_h[2] * partials[2] +
                       partials_h[3] * partials[3]);
              ww = std::fabs(w);
              if (std::fabs(fvalue) < Height0) {
                if (ww > maxf)
                  maxf = ww;
              }
              bak[index] = w;
            }
          }
        },
        [this, then] {
          maxt = dx / maxf;
          if (maxt > dt)
            maxt = dt;
          TotalTime = TotalTime + maxt;
          queue_update(then);
        });
  }

  // fun += maxt * bak; past +-Height it becomes +-Height1.
  void queue_update(std::function<void()> then) {
    queue_lines(
        "flow",
        [this](int i, int j) {
          const std::size_t base = at(i, j, 0);
          for (int k = 0; k < nz; k++) {
            float &f = func_phi[base + std::size_t(k)];
            f = f + maxt * bak[base + std::size_t(k)];
            if (f < -Height)
              f = -Height1;
            if (f > Height)
              f = Height1;
          }
        },
        std::move(then));
  }

  // ReInitilazation_Upwind_Eno_Godunov_Xu: 20 upwind ENO steps towards a distance function, each
  // at most `t` long (so the first moves nothing), the sign Zhao's smoothed one.
  void queue_godunov(int t, std::function<void()> then) {
    if (t == 20) {
      then();
      return;
    }
    maxf = -100000.0;
    queue_lines(
        "reinitialising",
        [this](int i, int j) {
          float fx[7], fy[7], fz[7];
          float a, b, c, d, e, f;
          float gdt = 0.5 * dx; // the legacy dt, a local
          for (int k = 0; k < nz; k++) {
            const std::size_t index = at(i, j, k);
            float fvalue = func_phi[index];
            bak[index] = 0.0;
            seven_xyz(func_phi.data(), nx, ny, nz, i, j, k, fx, fy, fz);
            if (std::fabs(fx[2]) < Height || std::fabs(fx[4]) < Height ||
                std::fabs(fy[2]) < Height || std::fabs(fy[4]) < Height ||
                std::fabs(fz[2]) < Height || std::fabs(fz[4]) < Height ||
                std::fabs(fvalue) < Height) {
              quadr_eno(fx, &b, &a, dx);
              quadr_eno(fy, &d, &c, dy);
              quadr_eno(fz, &f, &e, dz);
              float grad = 0.5 * (a * a + c * c + e * e + b * b + d * d + f * f);
              float sd = fvalue / std::sqrt(fvalue * fvalue + grad * dx * dx);
              float sdp = sd;
              if (sd < 0.0)
                sdp = 0.0;
              float sdm = sd;
              if (sd > 0.0)
                sdm = 0.0;
              if (sdp >= 0.0) {
                float ww = extreme_positive(a, b) + extreme_positive(c, d) + extreme_positive(e, f);
                bak[index] = -0.7 * gdt * sdp * (ww - 1.0); // Zhao's method
              }
              if (sdm < 0.0) {
                float ww = extreme_negative(a, b) + extreme_negative(c, d) + extreme_negative(e, f);
                bak[index] = -0.7 * gdt * sdm * (ww - 1.0); // Zhao's method
              }
              if (std::fabs(bak[index]) > maxf)
                maxf = std::fabs(bak[index]);
            }
          }
        },
        [this, t, then] {
          maxt = dx / maxf;
          if (maxt > t)
            maxt = t;
          queue_update_godunov([this, t, then] { queue_godunov(t + 1, then); });
        });
  }

  void queue_update_godunov(std::function<void()> then) {
    queue_lines(
        "reinitialising",
        [this](int i, int j) {
          const std::size_t base = at(i, j, 0);
          for (int k = 0; k < nz; k++) {
            float &f = func_phi[base + std::size_t(k)];
            f = f + maxt * bak[base + std::size_t(k)];
            if (f < -Height)
              f = -Height1;
            if (f > Height)
              f = Height1;
          }
        },
        std::move(then));
  }

  // --- the output: the function itself, the surface at -1.4 -----------------------------------

  void queue_output() {
    minf = 1000.0;
    maxf = -1000.0;
    queue_lines(
        "output",
        [this](int i, int j) {
          const float *row = &func_phi[at(i, j, 0)];
          for (int k = 0; k < nz; k++) {
            if (row[k] > maxf)
              maxf = row[k];
            if (row[k] < minf)
              minf = row[k];
          }
        },
        [this] {
          func_h = std::vector<float>();
          bak = std::vector<float>();
          coeff = std::vector<float>();
          _out.field = std::move(func_phi);
          _out.dims[0] = _out.dims[1] = _out.dims[2] = _p.dim;
          for (int a = 0; a < 3; a++) {
            _out.lo[a] = minExtent[a];
            _out.hi[a] = maxExtent[a];
          }
          _out.isovalue = -1.4; // TexMol's IsoValueofHLS (the probe's radius)
          _out.offset = 1.4;
          _out.min_value = minf;
          _out.max_value = maxf;
          _out.band = Height;
          _out.time = TotalTime;
        });
  }

  std::vector<hls_atom> _in;
  hls_surface_params _p;
  machine *_m = nullptr;
  int end = 0;
  float weight = 0.0f;
  const tensors T;

  std::vector<float> _xyz, _radius; // the atoms as the floats the legacy code read
  float minx = 0, maxx = 0, miny = 0, maxy = 0, minz = 0, maxz = 0, minr = 0, maxr = 0;
  float minExtent[3] = {0, 0, 0}, maxExtent[3] = {0, 0, 0};
  float corner[3] = {0, 0, 0}, dxyz[3] = {0, 0, 0};
  float C = 0.0f, gscale = 0.0f;
  int nx = 0, ny = 0, nz = 0;
  std::size_t n = 0;
  float dx = 0.0f, dy = 0.0f, dz = 0.0f, dt = 0.0f;

  // The legacy statics, and computeFunction's arrays: func_phi the level-set function, func_h the
  // atoms' Gaussians (then their coefficients), bak the change (funcvalue_bak), coeff func_phi's
  // coefficients (coefficent).
  float Height = 0.0f, Height0 = 0.0f, Height1 = 0.0f, TotalTime = 0.0f;
  float maxf = 0.0f, minf = 0.0f, maxt = 0.0f;
  std::vector<float> func_phi, func_h, bak, coeff;
  std::vector<float> line; // a line's samples during a conversion
  int _t = 0;
  run_output _out;
};

} // namespace

std::unique_ptr<run> make_atoms_run(std::vector<hls_atom> atoms, const hls_surface_params &params) {
  return std::make_unique<atoms_run>(std::move(atoms), params);
}

} // namespace hls_detail
} // namespace cvc

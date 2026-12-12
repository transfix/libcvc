/*
  Copyright 2006-2007, 2026 The University of Texas at Austin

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

// The points method of cvc::hls_surface: volrover's HLevelSet_Recon2.cpp
// (getHigherOrderLevelSetSurface_Xu_Li and _Xu_Li_N, computeFunction_Zhang and _Zhang_N, and the
// routines they call) as passes of the stepper. The arithmetic is the legacy code's expression for
// expression, in its types: float variables, double literals, and the float overloads of sqrt, pow
// and fabs its calls resolve to (its <cmath> puts them in the global namespace), so a value is the
// legacy library's bit for bit. What differs is listed in cvc/volume/hls_surface.h; the code
// skipped as dead (statistics nothing printed, the spline coefficients nothing read, the x, y, z, r
// each flow step computed for a test print) changes no value.

#include "hls_kernels.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>

namespace cvc {
namespace hls_detail {
namespace {

// A grid index or width as the legacy code's float-to-int conversions made it, kept in range so
// that a point far outside the grid (whose conversion the legacy code left undefined) clips.
long long to_index(double v) {
  constexpr double big = 1099511627776.0; // 2^40: far past any grid, exact as a long long
  if (!(v > -big))
    return -(1LL << 40);
  if (v >= big)
    return 1LL << 40;
  return static_cast<long long>(v); // truncation, as the legacy int conversion
}

// ComputeDistanceFunction: the squared distance from `p` to each grid point within `wid` points
// of its nearest along every axis, kept where smaller than the value there.
void stamp_squared_distance(float *distanceD, const float *init, long long wid, int nnx, int nny,
                            int nnz, float ddx, float ddy, float ddz, float xS, float yS,
                            float zS) {
  const float cx = init[0], cy = init[1], cz = init[2];
  const long long ii = to_index((cx - xS) / ddx + 0.5);
  const long long jj = to_index((cy - yS) / ddy + 0.5);
  const long long kk = to_index((cz - zS) / ddz + 0.5);
  const std::size_t nyz = std::size_t(nny) * std::size_t(nnz);
  long long k1 = kk - wid + 1;
  if (k1 < 0)
    k1 = 0;
  long long k2 = kk + wid;
  if (k2 > nnz)
    k2 = nnz;
  long long j1 = jj - wid + 1;
  if (j1 < 0)
    j1 = 0;
  long long j2 = jj + wid;
  if (j2 > nny)
    j2 = nny;
  long long i1 = ii - wid + 1;
  if (i1 < 0)
    i1 = 0;
  long long i2 = ii + wid;
  if (i2 > nnx)
    i2 = nnx;
  const float xx = xS - cx, yy = yS - cy, zz = zS - cz;
  for (int k = int(k1); k < k2; k++) {
    float z = zz + k * ddz;
    z = z * z;
    for (int j = int(j1); j < j2; j++) {
      float y = yy + j * ddy;
      y = y * y + z;
      const std::size_t m2 = std::size_t(j) * std::size_t(nnz) + std::size_t(k);
      for (int i = int(i1); i < i2; i++) {
        float x = xx + i * ddx;
        x = x * x;
        const std::size_t mm = m2 + std::size_t(i) * nyz;
        const float distTemp = x + y;
        if (distanceD[mm] > distTemp)
          distanceD[mm] = distTemp;
      }
    }
  }
}

// Divided_DifferenceOrder2PartialsAtGridPoint: the value, gradient and Hessian by central
// differences of the 27 values around (u, v, w) (0 past the grid).
void difference_partials(const float *c, float dx, float dy, float dz, int nx, int ny, int nz,
                         int u, int v, int w, float *partials) {
  float c27[27], indx, indy, indz;
  take_27(c, nx, ny, nz, u, v, w, c27);
  indx = 1.0 / dx;
  indy = 1.0 / dy;
  indz = 1.0 / dz;
  partials[0] = c27[13];
  partials[1] = (c27[22] - c27[4]) * indx * 0.5;
  partials[2] = (c27[16] - c27[10]) * indy * 0.5;
  partials[3] = (c27[14] - c27[12]) * indz * 0.5;
  partials[4] = (c27[22] + c27[4] - c27[13] - c27[13]) * indx * indx;
  partials[5] = (c27[25] + c27[1] - c27[19] - c27[7]) * indx * indy * 0.25;
  partials[6] = (c27[23] + c27[3] - c27[21] - c27[5]) * indx * indz * 0.25;
  partials[7] = (c27[16] + c27[10] - c27[13] - c27[13]) * indy * indy;
  partials[8] = (c27[17] + c27[9] - c27[15] - c27[11]) * indy * indz * 0.25;
  partials[9] = (c27[12] + c27[14] - c27[13] - c27[13]) * indz * indz;
}

// Recon2's Quadr_Eno_Interpolation (TexMol's folds 2 dx + dx into 3 dx differently).
void quadr_eno(const float *f0, float *u_plus, float *u_minus, float dx) {
  int k;
  float f1[6], f2[5];
  float x1, x2;
  divided_differences_2(f0, f1, f2, dx);
  k = 2;
  if (std::fabs(f2[k - 1]) < std::fabs(f2[k]))
    k = k - 1;
  x1 = (3 - k) * dx;
  x2 = (2 - k) * dx;
  *u_minus = f1[k] + f2[k] * (x1 + x2);
  k = 3;
  if (std::fabs(f2[k - 1]) < std::fabs(f2[k]))
    k = k - 1;
  x1 = (3 - k) * dx;
  x2 = (2 - k) * dx;
  *u_plus = f1[k] + f2[k] * (x1 + x2);
}

// Un_Treat_Boundary_Point: an interior voxel not yet on the shell, outside `offset` of the points,
// with a neighbour within it.
bool untreated_boundary(int i, int j, int k, const float *signs, const float *dis, float offset,
                        int nx, int ny, int nz) {
  if (i < 1 || i >= nx - 1)
    return false;
  if (j < 1 || j >= ny - 1)
    return false;
  if (k < 1 || k >= nz - 1)
    return false;
  const std::size_t sz = std::size_t(ny) * std::size_t(nz), sy = std::size_t(nz);
  const std::size_t index = std::size_t(i) * sz + std::size_t(j) * sy + std::size_t(k);
  if (signs[index] != 0.0) {
    if ((dis[index] > offset) && ((dis[index + sz] <= offset) || (dis[index - sz] <= offset) ||
                                  (dis[index + sy] <= offset) || (dis[index - sy] <= offset) ||
                                  (dis[index + 1] <= offset) || (dis[index - 1] <= offset)))
      return true;
  }
  return false;
}

// One_Step_Sweeping: the eikonal update of one voxel from its smallest neighbours.
void one_step_sweeping(float *dSquare, int nx, int ny, int nz, float dx, int i, int j, int k) {
  float ddx = 0.0f, ddy = 0.0f, ddz = 0.0f, a, b, c, abc, dijk, h2dx, h2;
  const std::size_t sz = std::size_t(ny) * std::size_t(nz), sy = std::size_t(nz);
  const std::size_t at = std::size_t(i) * sz + std::size_t(j) * sy + std::size_t(k);
  h2 = dx * dx;
  h2dx = h2 + h2;
  if (i > 0 && i < nx - 1) {
    ddx = min_of_two(dSquare[at + sz], dSquare[at - sz]);
  } else {
    if (i == 0)
      ddx = dSquare[at + sz];
    if (i == nx - 1)
      ddx = dSquare[at - sz];
  }
  if (j > 0 && j < ny - 1) {
    ddy = min_of_two(dSquare[at + sy], dSquare[at - sy]);
  } else {
    if (j == 0)
      ddy = dSquare[at + sy];
    if (j == ny - 1)
      ddy = dSquare[at - sy];
  }
  if (k > 0 && k < nz - 1) {
    ddz = min_of_two(dSquare[at + 1], dSquare[at - 1]);
  } else {
    if (k == 0)
      ddz = dSquare[at + 1];
    if (k == nz - 1)
      ddz = dSquare[at - 1];
  }
  a = min_of_three(ddx, ddy, ddz);
  c = max_of_three(ddx, ddy, ddz);
  abc = ddx + ddy + ddz;
  b = abc - a - c;
  if (b - a >= dx) {
    dijk = a + dx;
  } else {
    dijk = 0.5 * (a + b + std::sqrt(h2dx - (b - a) * (b - a)));
    if (dijk >= c) {
      dijk = 0.3333333333 * (abc + std::sqrt(3 * (h2 - a * a - b * b - c * c) + abc * abc));
    }
  }
  if (dSquare[at] > dijk)
    dSquare[at] = dijk;
}

// The truncated B-spline prefilter's taps (ConvertToInterpolationCoefficients_3D).
struct prefilter_taps {
  float lbda[7] = {0.0f};
  prefilter_taps() {
    lbda[1] = std::sqrt(3.0) - 2.0;
    lbda[2] = lbda[1] * lbda[1];
    lbda[3] = lbda[2] * lbda[1];
    lbda[4] = lbda[2] * lbda[2];
    lbda[5] = lbda[3] * lbda[2];
    lbda[6] = lbda[3] * lbda[3];
  }
};

const char *axis_name(int a) { return a == 0 ? "x" : (a == 1 ? "y" : "z"); }

class points_run final : public run {
public:
  points_run(std::vector<std::array<double, 3>> points, const hls_surface_params &p)
      : _in(std::move(points)), _p(p) {
    edgelength = float(p.edge_length);
    end = p.iterations;
    multi = p.scheme == hls_scheme::multi_domain;
  }

  void start(machine &m) override {
    _m = &m;
    queue_checking();
  }
  run_output take() override { return std::move(_out); }
  int iteration() const override { return _t; }

  double expected_units() const override {
    const double N = double(_in.size());
    if (!_sized)
      return 2.0 * N + 1.0e6; // the grid is not known yet
    const double L = double(nx) * double(ny);
    double total = 2.0 * N + 16.0 * L; // check, distance, sqrt, sweeps, clamp, signs, scans, seeds
    total += _grown ? double(_shell_units) : L;       // the shell's growth
    total += _grown ? double(shell.size()) : 4.0 * L; // its distance
    total += _filled ? double(_fill_units) : 0.5 * L; // the outside's fill
    total += 5.0 * L;                                 // finish, pow and the prefilter
    for (int t = 0; t < end; t++) {
      total += (t < 2 ? 2.0 * L : 0.0) + 2.0 * L;
      if (!multi || t % 3 == 0)
        total += 41.0 * L;
    }
    if (multi)
      total += 2.0 * L;
    return total + 2.0 * L;
  }

private:
  std::size_t at(int i, int j, int k) const {
    return (std::size_t(i) * std::size_t(ny) + std::size_t(j)) * std::size_t(nz) + std::size_t(k);
  }
  std::size_t lines() const { return std::size_t(nx) * std::size_t(ny); }

  // A pass over every (i, j) line of the grid, i slowest.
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

  // --- checking and the grid (Find_Box_Dim, or MMHLS's given box) ---------------------------

  void queue_checking() {
    pass p;
    p.phase = "checking";
    p.count = _in.size();
    _pts.resize(3 * _in.size());
    p.run = [this](std::size_t u) {
      const std::array<double, 3> &q = _in[u];
      for (int a = 0; a < 3; a++) {
        const float v = float(q[std::size_t(a)]);
        if (!std::isfinite(q[std::size_t(a)]) || !std::isfinite(v)) {
          char buf[160];
          std::snprintf(buf, sizeof buf, "point %zu's %s (%g) is not a finite float", u,
                        axis_name(a), q[std::size_t(a)]);
          fail(buf);
        }
        _pts[3 * u + std::size_t(a)] = v;
        if (u == 0 || _lo[a] > v)
          _lo[a] = v;
        if (u == 0 || _hi[a] < v)
          _hi[a] = v;
      }
    };
    p.then = [this] { size_grid(); };
    _m->start(std::move(p));
  }

  void find_box_dim() {
    float minExt[3] = {_lo[0], _lo[1], _lo[2]}, maxExt[3] = {_hi[0], _hi[1], _hi[2]};
    const int Max_dim = _p.max_dim;
    float dx, xyzInterval[3];
    int m;
    for (int i = 0; i < 3; i++)
      xyzInterval[i] = maxExt[i] - minExt[i];
    float gridInterval = max_of_three(xyzInterval[0], xyzInterval[1], xyzInterval[2]);
    if (!(gridInterval > 0.0f))
      fail("the points are all at one place");
    float xyzStart[3], dd[3], scale[3];
    dx = gridInterval / Max_dim;
    {
      // m = 2*edgelength/dx + 3, its conversion kept in range
      const float mf = 2 * edgelength / dx + 3;
      m = mf >= float(Max_dim / 4) ? Max_dim / 4 : int(mf);
    }
    if (m < 8)
      m = 8;
    if (m > Max_dim / 4)
      m = Max_dim / 4;
    for (int i = 0; i < 3; i++) {
      dd[i] = xyzInterval[i] / dx;
      if (!(dd[i] - 2.0 * m > 0.0)) {
        char buf[240];
        std::snprintf(buf, sizeof buf,
                      "the points span %g along %s, too little for the grid's padding (%d "
                      "voxels of %g each side); raise max_dim or lower edge_length",
                      double(xyzInterval[i]), axis_name(i), m, double(dx));
        fail(buf);
      }
      scale[i] = dd[i] / (dd[i] - 2.0 * m);
    }
    for (int i = 0; i < 3; i++)
      xyzStart[i] = (maxExt[i] + minExt[i]) / 2.0 - xyzInterval[i] * scale[i] / 2.0;
    for (int i = 0; i < 3; i++) {
      minExt[i] = xyzStart[i];
      xyzInterval[i] = xyzInterval[i] * scale[i];
      maxExt[i] = xyzStart[i] + xyzInterval[i];
    }
    gridInterval = max_of_three(xyzInterval[0], xyzInterval[1], xyzInterval[2]);
    dx = gridInterval / (Max_dim - 1.0);
    unsigned int dim[3];
    for (int i = 0; i < 3; i++) {
      const double d = (maxExt[i] - minExt[i]) / dx + 0.5 + 1.0;
      dim[i] = d < 1.0e6 ? static_cast<unsigned int>(d) : 1000000u;
      maxExt[i] = minExt[i] + dx * (dim[i] - 1);
    }
    for (int i = 0; i < 3; i++) {
      _lo[i] = minExt[i];
      _hi[i] = maxExt[i];
    }
    nx = int(dim[0]);
    ny = int(dim[1]);
    nz = int(dim[2]);
  }

  void size_grid() {
    if (_in.empty())
      fail("no points");
    if (!multi) {
      find_box_dim();
    } else {
      for (int a = 0; a < 3; a++) {
        _lo[a] = float(_p.box[std::size_t(a)]);
        _hi[a] = float(_p.box[std::size_t(a) + 3]);
      }
      nx = _p.dims[0];
      ny = _p.dims[1];
      nz = _p.dims[2];
    }
    const int d[3] = {nx, ny, nz};
    for (int a = 0; a < 3; a++)
      if (d[a] < 8 || d[a] > 4096) {
        char buf[160];
        std::snprintf(buf, sizeof buf, "the grid's %s size (%d) is outside 8 to 4096", axis_name(a),
                      d[a]);
        fail(buf);
      }
    n = std::size_t(nx) * std::size_t(ny) * std::size_t(nz);
    dx = (_hi[0] - _lo[0]) / (nx - 1.0);
    dy = (_hi[1] - _lo[1]) / (ny - 1.0);
    dz = (_hi[2] - _lo[2]) / (nz - 1.0);
    if (!(dx > 0.0f) || !(dy > 0.0f) || !(dz > 0.0f))
      fail("the grid's box is empty along an axis");
    int k;
    if (!multi) {
      const double kd = std::log(dx * dx * 0.005 / 1.732) / std::log(0.26795);
      k = kd > -1.0e6 ? int(kd) : -1000000;
      k = k + 2;
      if (k < 1) {
        char buf[200];
        std::snprintf(buf, sizeof buf,
                      "the grid's spacing (%g) is too coarse for the method's narrow band (it "
                      "must be under 69); scale the points down or raise max_dim",
                      double(dx));
        fail(buf);
      }
    } else {
      k = 8;
    }
    Height = k * dx;
    Height0 = Height / 2.0;
    dfang.assign(n, 100000000.0f);
    fun.assign(n, 0.0f);
    bak.assign(n, 0.0f);
    coeff.assign(n, 0.0f);
    _sized = true;
    queue_distance();
  }

  // --- the distance to the points (Fast_Distance_Function, Fast_Sweeping) ---------------------

  void queue_distance() {
    pass p;
    p.phase = "distance";
    p.count = _in.size();
    const float gamma = edgelength;
    const long long m = to_index(gamma / dx + 2);
    p.run = [this, m](std::size_t u) {
      stamp_squared_distance(dfang.data(), &_pts[3 * u], m, nx, ny, nz, dx, dy, dz, _lo[0], _lo[1],
                             _lo[2]);
    };
    p.then = [this] {
      _pts = std::vector<float>();
      queue_lines(
          "distance",
          [this](int i, int j) {
            float *row = &dfang[at(i, j, 0)];
            for (int k = 0; k < nz; k++)
              row[k] = std::sqrt(row[k]);
          },
          [this] { queue_sweep(0); });
    };
    _m->start(std::move(p));
  }

  void queue_sweep(int s) {
    if (s == 9) {
      queue_lines(
          "sweeping",
          [this](int i, int j) {
            float *row = &dfang[at(i, j, 0)];
            for (int k = 0; k < nz; k++)
              if (row[k] > Height)
                row[k] = Height;
          },
          [this] { queue_signs(); });
      return;
    }
    // Fast_Sweeping's nine orders: i, j and k forwards or backwards; the ninth repeats the first.
    const int o = s == 8 ? 0 : s;
    const bool i_up = (o & 4) == 0, j_up = (o & 2) == 0, k_up = (o & 1) == 0;
    pass p;
    p.phase = "sweeping";
    p.count = lines();
    p.run = [this, i_up, j_up, k_up](std::size_t u) {
      const int ii = int(u / std::size_t(ny)), jj = int(u % std::size_t(ny));
      const int i = i_up ? ii : nx - 1 - ii, j = j_up ? jj : ny - 1 - jj;
      if (k_up)
        for (int k = 0; k < nz; k++)
          one_step_sweeping(dfang.data(), nx, ny, nz, dx, i, j, k);
      else
        for (int k = nz - 1; k >= 0; k--)
          one_step_sweeping(dfang.data(), nx, ny, nz, dx, i, j, k);
    };
    p.then = [this, s] { queue_sweep(s + 1); };
    _m->start(std::move(p));
  }

  // --- the shell and the outside (InitialData_Scatter) ----------------------------------------

  bool untreated(int i, int j, int k) const {
    return untreated_boundary(i, j, k, coeff.data(), dfang.data(), offset, nx, ny, nz);
  }

  // One scan of a line from each end: points far from the cloud are outside until the first that
  // touches the shell's distance.
  template <class Index> void scan_line(int count, Index voxel) {
    float *signs = coeff.data();
    const float *dSquare = dfang.data();
    for (int s = 1; s < count - 1; s++) {
      int i, j, k;
      voxel(s, i, j, k);
      const std::size_t index = at(i, j, k);
      if (untreated(i, j, k) || signs[index] == 0.0) {
        signs[index] = 0.0;
        break;
      }
      if (dSquare[index] > offset)
        signs[index] = 1.0;
    }
    for (int s = count - 2; s > 0; s--) {
      int i, j, k;
      voxel(s, i, j, k);
      const std::size_t index = at(i, j, k);
      if (untreated(i, j, k) || signs[index] == 0.0) {
        signs[index] = 0.0;
        break;
      }
      if (dSquare[index] > offset)
        signs[index] = 1.0;
    }
  }

  void queue_signs() {
    offset = edgelength;
    offset = 0.9 * edgelength;
    if (offset < dx)
      offset = dx;
    queue_lines(
        "sign",
        [this](int i, int j) {
          float *signs = &coeff[at(i, j, 0)];
          for (int k = 0; k < nz; k++) {
            signs[k] = 1.0;
            if (i > 0 && i < nx - 1 && j > 0 && j < ny - 1 && k > 0 && k < nz - 1)
              signs[k] = -1.0;
          }
        },
        [this] { queue_scan_z(); });
  }

  void queue_scan_z() {
    pass p;
    p.phase = "sign";
    p.count = std::size_t(nx - 2) * std::size_t(ny - 2);
    p.run = [this](std::size_t u) {
      const int i = 1 + int(u / std::size_t(ny - 2)), j = 1 + int(u % std::size_t(ny - 2));
      scan_line(nz, [i, j](int s, int &a, int &b, int &c) {
        a = i;
        b = j;
        c = s;
      });
    };
    p.then = [this] { queue_scan_y(); };
    _m->start(std::move(p));
  }

  void queue_scan_y() {
    pass p;
    p.phase = "sign";
    p.count = std::size_t(nx - 2) * std::size_t(nz - 2);
    p.run = [this](std::size_t u) {
      const int i = 1 + int(u / std::size_t(nz - 2)), k = 1 + int(u % std::size_t(nz - 2));
      scan_line(ny, [i, k](int s, int &a, int &b, int &c) {
        a = i;
        b = s;
        c = k;
      });
    };
    p.then = [this] { queue_scan_x(); };
    _m->start(std::move(p));
  }

  void queue_scan_x() {
    pass p;
    p.phase = "sign";
    p.count = std::size_t(nz - 2) * std::size_t(ny - 2);
    p.run = [this](std::size_t u) {
      const int k = 1 + int(u / std::size_t(ny - 2)), j = 1 + int(u % std::size_t(ny - 2));
      scan_line(nx, [j, k](int s, int &a, int &b, int &c) {
        a = s;
        b = j;
        c = k;
      });
    };
    p.then = [this] { queue_collect(); };
    _m->start(std::move(p));
  }

  void queue_collect() {
    shell.clear();
    queue_lines(
        "sign",
        [this](int i, int j) {
          const std::size_t base = at(i, j, 0);
          for (int k = 0; k < nz; k++)
            if (coeff[base + std::size_t(k)] == 0.0)
              shell.push_back(base + std::size_t(k));
        },
        [this] {
          _head = 0;
          queue_growth();
        });
  }

  void decode(std::size_t v, int &i, int &j, int &k) const {
    k = int(v % std::size_t(nz));
    const std::size_t r = v / std::size_t(nz);
    j = int(r % std::size_t(ny));
    i = int(r / std::size_t(ny));
  }

  // The shell grows to every untreated boundary voxel next to it (the legacy rescanned its list
  // until it stopped growing: the same voxels, as whether a voxel joins depends on nothing the
  // growth changes but its own sign). A line's worth (nz) of the list a unit.
  void queue_growth() {
    if (_head >= shell.size()) {
      _grown = true;
      _shell_units = _shell_count;
      queue_seed();
      return;
    }
    pass p;
    p.phase = "sign";
    p.count = 1;
    p.run = [this](std::size_t) {
      ++_shell_count;
      float *signs = coeff.data();
      for (int s = 0; s < nz && _head < shell.size(); s++) {
        int i, j, k;
        decode(shell[_head++], i, j, k);
        const int nb[6][3] = {{i - 1, j, k}, {i + 1, j, k}, {i, j - 1, k},
                              {i, j + 1, k}, {i, j, k - 1}, {i, j, k + 1}};
        for (const auto &q : nb)
          if (untreated(q[0], q[1], q[2])) {
            const std::size_t v = at(q[0], q[1], q[2]);
            signs[v] = 0.0;
            shell.push_back(v);
          }
      }
    };
    p.then = [this] { queue_growth(); };
    _m->start(std::move(p));
  }

  // The outside spreads from every interior outside voxel to its neighbours beyond the shell's
  // distance still marked inside (the legacy swept the grid until nothing changed).
  void queue_seed() {
    outside.clear();
    pass p;
    p.phase = "sign";
    p.count = std::size_t(nx - 2) * std::size_t(ny - 2);
    p.run = [this](std::size_t u) {
      const int i = 1 + int(u / std::size_t(ny - 2)), j = 1 + int(u % std::size_t(ny - 2));
      const std::size_t base = at(i, j, 0);
      for (int k = 1; k < nz - 1; k++)
        if (coeff[base + std::size_t(k)] == 1.0)
          outside.push_back(base + std::size_t(k));
    };
    p.then = [this] {
      _head = 0;
      queue_fill();
    };
    _m->start(std::move(p));
  }

  void queue_fill() {
    if (_head >= outside.size()) {
      _filled = true;
      _fill_units = _fill_count;
      outside = std::vector<std::size_t>();
      queue_shell_distance();
      return;
    }
    pass p;
    p.phase = "sign";
    p.count = 1;
    p.run = [this](std::size_t) {
      ++_fill_count;
      float *signs = coeff.data();
      const float *dSquare = dfang.data();
      const std::size_t sz = std::size_t(ny) * std::size_t(nz), sy = std::size_t(nz);
      for (int s = 0; s < nz && _head < outside.size(); s++) {
        const std::size_t v = outside[_head++];
        const std::size_t nb[6] = {v - sz, v + sz, v - sy, v + sy, v - 1, v + 1};
        for (std::size_t index : nb)
          if (dSquare[index] > offset && signs[index] == -1.0) {
            signs[index] = 1.0;
            outside.push_back(index);
          }
      }
    };
    p.then = [this] { queue_fill(); };
    _m->start(std::move(p));
  }

  void queue_shell_distance() {
    float w;
    w = (Height + edgelength) * (Height + edgelength);
    std::fill(fun.begin(), fun.end(), w);
    const long long m = to_index((Height + 2.0 * edgelength) / dx + 1);
    pass p;
    p.phase = "shell distance";
    p.count = shell.size();
    p.run = [this, m](std::size_t u) {
      int i, j, k;
      decode(shell[u], i, j, k);
      float point[3];
      point[0] = _lo[0] + i * dx;
      point[1] = _lo[1] + j * dy;
      point[2] = _lo[2] + k * dz;
      stamp_squared_distance(fun.data(), point, m, nx, ny, nz, dx, dy, dz, _lo[0], _lo[1], _lo[2]);
    };
    p.then = [this] {
      shell = std::vector<std::size_t>();
      queue_lines(
          "shell distance",
          [this](int i, int j) {
            const std::size_t base = at(i, j, 0);
            float *v = &fun[base];
            const float *signs = &coeff[base];
            for (int k = 0; k < nz; k++) {
              v[k] = std::sqrt(v[k]);
              v[k] = v[k] * signs[k];
              if (v[k] > Height)
                v[k] = Height;
              if (v[k] < -Height)
                v[k] = -Height;
            }
          },
          [this] { queue_prefilter(); });
    };
    _m->start(std::move(p));
  }

  // --- the points' attraction as spline coefficients (dfang^2, prefiltered) -------------------

  void queue_prefilter() {
    queue_lines(
        "prefilter",
        [this](int i, int j) {
          float *row = &dfang[at(i, j, 0)];
          // The legacy's pow(dfang, p) with p = 2, as an optimizing GCC or Clang compiles it: the
          // float square, rounded once. A powf call (MSVC's, or GCC's at -O0) can round it a last
          // bit differently, so the square is written out: the same on every compiler and libm.
          for (int k = 0; k < nz; k++)
            row[k] = row[k] * row[k];
        },
        [this] { queue_prefilter_axis(0); });
  }

  // ConvertToInterpolationCoefficients_3D, truncated to five taps a side: along z from dfang into
  // bak, along y back into dfang, along x into bak, which becomes dfang. With volrover_quirks the
  // z taps stop at the grid's x size and the x taps at its z size, as in the legacy code; a tap
  // past the grid's last value adds nothing.
  void queue_prefilter_axis(int axis) {
    if (axis == 3) {
      std::swap(dfang, bak);
      queue_flow();
      return;
    }
    queue_lines(
        "prefilter",
        [this, axis](int i, int j) {
          const float *lbda = taps.lbda;
          const bool quirks = _p.volrover_quirks;
          const float *s = axis == 1 ? bak.data() : dfang.data();
          float *d = axis == 1 ? dfang.data() : bak.data();
          const std::size_t sz = std::size_t(ny) * std::size_t(nz), sy = std::size_t(nz);
          for (int k = 0; k < nz; k++) {
            const std::size_t c = at(i, j, k);
            float sum = 0.0;
            for (int ii = 1; ii < 6; ii++) {
              if (axis == 0) {
                const bool up = quirks ? (k + ii < nx && c + std::size_t(ii) < n) : k + ii < nz;
                if (up)
                  sum += s[c + std::size_t(ii)] * lbda[ii];
                if (k - ii >= 0)
                  sum += s[c - std::size_t(ii)] * lbda[ii];
              } else if (axis == 1) {
                if (j + ii < ny)
                  sum += s[c + std::size_t(ii) * sy] * lbda[ii];
                if (j - ii >= 0)
                  sum += s[c - std::size_t(ii) * sy] * lbda[ii];
              } else {
                const bool up = quirks ? (i + ii < nz && i + ii < nx) : i + ii < nx;
                if (up)
                  sum += s[c + std::size_t(ii) * sz] * lbda[ii];
                if (i - ii >= 0)
                  sum += s[c - std::size_t(ii) * sz] * lbda[ii];
              }
            }
            d[c] = std::sqrt(3.0) * (s[c] + sum);
          }
        },
        [this, axis] { queue_prefilter_axis(axis + 1); });
  }

  // --- the flow ---------------------------------------------------------------------------------

  void queue_flow() {
    TotalTime = 0.0;
    if (!multi) {
      weight = 4 * edgelength * edgelength;
      dt = dx * dx;
    } else {
      weight = 0.01 * edgelength * edgelength;
      dt = dx;
    }
    _t = 0;
    queue_iteration();
  }

  void queue_iteration() {
    if (_t >= end) {
      if (multi)
        queue_constraint_flow([this] { queue_output(); }); // _N's step after the loop
      else
        queue_output();
      return;
    }
    auto after_flow = [this] {
      if (!multi || _t % 3 == 0) {
        queue_reinitialise([this] {
          ++_t;
          queue_iteration();
        });
      } else {
        ++_t;
        queue_iteration();
      }
    };
    if (_t < 2)
      queue_mean_curvature_flow([this, after_flow] { queue_constraint_flow(after_flow); });
    else
      queue_constraint_flow(after_flow);
  }

  // fun += maxt * bak, cut at +-Height.
  void queue_update(const char *phase, std::function<void()> then) {
    queue_lines(
        phase,
        [this](int i, int j) {
          const std::size_t base = at(i, j, 0);
          for (int k = 0; k < nz; k++) {
            float &f = fun[base + std::size_t(k)];
            f = f + maxt * bak[base + std::size_t(k)];
            if (f < -Height)
              f = -Height;
            if (f > Height)
              f = Height;
          }
        },
        std::move(then));
  }

  // MeanCurvatureFlow: the first two time steps move by the mean curvature alone.
  void queue_mean_curvature_flow(std::function<void()> then) {
    maxf = -1000.0;
    queue_lines(
        "flow",
        [this](int i, int j) {
          float partials[10], grad2, H, w, ww, fvalue;
          for (int k = 0; k < nz; k++) {
            const std::size_t index = at(i, j, k);
            fvalue = fun[index];
            bak[index] = 0.0;
            if (std::fabs(fvalue) < Height) {
              difference_partials(fun.data(), dx, dy, dz, nx, ny, nz, i, j, k, partials);
              grad2 =
                  partials[1] * partials[1] + partials[2] * partials[2] + partials[3] * partials[3];
              if (grad2 < 0.0001)
                grad2 = 0.0001;
              H = -partials[1] * (partials[4] * partials[1] + partials[5] * partials[2] +
                                  partials[6] * partials[3]) -
                  partials[2] * (partials[5] * partials[1] + partials[7] * partials[2] +
                                 partials[8] * partials[3]) -
                  partials[3] * (partials[6] * partials[1] + partials[8] * partials[2] +
                                 partials[9] * partials[3]);
              H = H / grad2 + partials[4] + partials[7] + partials[9];
              w = H;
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
          queue_update("flow", then);
        });
  }

  // Constraint_MeanCurvatureFlow: the mean curvature weighted by the points' attraction, plus its
  // pull (upwind ENO partials) towards the points.
  void queue_constraint_flow(std::function<void()> then) {
    maxf = -1000.0;
    queue_lines(
        "flow",
        [this](int i, int j) {
          float partials[10], partials_h[10], grad2, H, w, ww, fvalue;
          float fx[7], fy[7], fz[7], Lphi, Hphi;
          float a, b, c, d, e, f;
          for (int k = 0; k < nz; k++) {
            const std::size_t index = at(i, j, k);
            fvalue = fun[index];
            bak[index] = 0.0;
            if (std::fabs(fvalue) < Height) {
              difference_partials(fun.data(), dx, dy, dz, nx, ny, nz, i, j, k, partials);
              grad2 =
                  partials[1] * partials[1] + partials[2] * partials[2] + partials[3] * partials[3];
              if (grad2 < 0.0001)
                grad2 = 0.0001;
              H = -partials[1] * (partials[4] * partials[1] + partials[5] * partials[2] +
                                  partials[6] * partials[3]) -
                  partials[2] * (partials[5] * partials[1] + partials[7] * partials[2] +
                                 partials[8] * partials[3]) -
                  partials[3] * (partials[6] * partials[1] + partials[8] * partials[2] +
                                 partials[9] * partials[3]);
              H = H / grad2 + partials[4] + partials[7] + partials[9];
              difference_partials(dfang.data(), dx, dy, dz, nx, ny, nz, i, j, k, partials_h);
              seven_xyz(fun.data(), nx, ny, nz, i, j, k, fx, fy, fz);
              quadr_eno(fx, &b, &a, dx);
              quadr_eno(fy, &d, &c, dy);
              quadr_eno(fz, &f, &e, dz);
              float zero = 0.0f;
              if (partials_h[1] > 0)
                partials[1] = max_of_two(a, zero) + min_of_two(b, zero);
              else
                partials[1] = min_of_two(a, zero) + max_of_two(b, zero);
              if (partials_h[2] > 0)
                partials[2] = max_of_two(c, zero) + min_of_two(d, zero);
              else
                partials[2] = min_of_two(c, zero) + max_of_two(d, zero);
              if (partials_h[3] > 0)
                partials[3] = max_of_two(e, zero) + min_of_two(f, zero);
              else
                partials[3] = min_of_two(e, zero) + max_of_two(f, zero);
              Lphi = (partials_h[0] + weight) * H;
              Hphi = 2 * (partials_h[1] * partials[1] + partials_h[2] * partials[2] +
                          partials_h[3] * partials[3]);
              w = Lphi + Hphi;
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
          if (maxt < 0.00001)
            maxt = 0.00001;
          TotalTime = TotalTime + maxt;
          queue_update("flow", then);
        });
  }

  // ReInitilazation_Upwind_Eno_Godunov: 20 upwind ENO steps towards a distance function, the sign
  // taken from the function before them (kept in coeff).
  void queue_reinitialise(std::function<void()> then) {
    queue_lines(
        "reinitialising",
        [this](int i, int j) {
          const std::size_t base = at(i, j, 0);
          std::copy(fun.begin() + std::ptrdiff_t(base), fun.begin() + std::ptrdiff_t(base + nz),
                    coeff.begin() + std::ptrdiff_t(base));
        },
        [this, then] {
          _g = 0;
          queue_godunov_step(then);
        });
  }

  void queue_godunov_step(std::function<void()> then) {
    if (_g == 20) {
      then();
      return;
    }
    maxf = -100000.0;
    queue_lines(
        "reinitialising",
        [this](int i, int j) {
          float fvalue, fvalue_old, ww;
          float fx[7], fy[7], fz[7];
          float gdt, sd, sdp, sdm; // the legacy dt, a local
          float a, b, c, d, e, f, width;
          gdt = 0.5 * dx;
          width = dx;
          for (int k = 0; k < nz; k++) {
            const std::size_t index = at(i, j, k);
            fvalue = fun[index];
            fvalue_old = coeff[index];
            bak[index] = 0.0;
            seven_xyz(fun.data(), nx, ny, nz, i, j, k, fx, fy, fz);
            if (std::fabs(fx[2]) < Height || std::fabs(fx[4]) < Height ||
                std::fabs(fy[2]) < Height || std::fabs(fy[4]) < Height ||
                std::fabs(fz[2]) < Height || std::fabs(fz[4]) < Height ||
                std::fabs(fvalue) < Height) {
              quadr_eno(fx, &b, &a, dx);
              quadr_eno(fy, &d, &c, dy);
              quadr_eno(fz, &f, &e, dz);
              sd = 1.0;
              fvalue = fvalue_old;
              if (fvalue < 0.0)
                sd = -1.0;
              if (std::fabs(fvalue) < width)
                sd = fvalue * (3 * width * width - fvalue * fvalue) / (2 * width * width * width);
              sdp = sd;
              if (sd < 0.0)
                sdp = 0.0;
              sdm = sd;
              if (sd > 0.0)
                sdm = 0.0;
              float fvalue_new = 0.0f;
              if (sdp >= 0.0) {
                ww = std::sqrt(extreme_positive(a, b) + extreme_positive(c, d) +
                               extreme_positive(e, f));
                fvalue_new = -gdt * sdp * (ww - 1.0);
              }
              if (sdm < 0.0) {
                ww = std::sqrt(extreme_negative(a, b) + extreme_negative(c, d) +
                               extreme_negative(e, f));
                fvalue_new = -gdt * sdm * (ww - 1.0);
              }
              bak[index] = fvalue_new;
              if (std::fabs(bak[index]) > maxf)
                maxf = std::fabs(bak[index]);
            }
          }
        },
        [this, then] {
          maxt = dx / maxf;
          queue_lines(
              "reinitialising",
              [this](int i, int j) {
                const std::size_t base = at(i, j, 0);
                for (int k = 0; k < nz; k++) {
                  float &v = fun[base + std::size_t(k)];
                  float x = v + maxt * bak[base + std::size_t(k)];
                  v = x;
                  if (v < -Height)
                    v = -Height;
                  if (v > Height)
                    v = Height;
                }
              },
              [this, then] {
                ++_g;
                queue_godunov_step(then);
              });
        });
  }

  // --- the output: normalised to [0, 1], x fastest -------------------------------------------

  void queue_output() {
    minf = 1000.0;
    maxf = -1000.0;
    queue_lines(
        "output",
        [this](int i, int j) {
          const float *row = &fun[at(i, j, 0)];
          for (int k = 0; k < nz; k++) {
            if (row[k] > maxf)
              maxf = row[k];
            if (row[k] < minf)
              minf = row[k];
          }
        },
        [this] {
          if (multi && std::fabs(minf) < std::fabs(maxf))
            offset *= 0.9;
          if (!(maxf > minf))
            fail("the level-set function came out constant; nothing to show");
          _out.isovalue = (-offset - minf) / (maxf - minf);
          _out.min_value = minf;
          _out.max_value = maxf;
          norm = 1.0 / (maxf - minf);
          bak = std::vector<float>();
          coeff = std::vector<float>();
          dfang = std::vector<float>();
          _out.field.assign(n, 0.0f);
          queue_lines(
              "output",
              [this](int i, int j) {
                const std::size_t base = at(i, j, 0);
                for (int k = 0; k < nz; k++) {
                  const float v = (fun[base + std::size_t(k)] - minf) * norm;
                  _out.field[(std::size_t(k) * std::size_t(ny) + std::size_t(j)) * std::size_t(nx) +
                             std::size_t(i)] = v;
                }
              },
              [this] { finish(); });
        });
  }

  void finish() {
    fun = std::vector<float>();
    _out.dims[0] = nx;
    _out.dims[1] = ny;
    _out.dims[2] = nz;
    for (int a = 0; a < 3; a++) {
      _out.lo[a] = _lo[a];
      _out.hi[a] = _hi[a];
    }
    _out.offset = offset;
    _out.band = Height;
    _out.time = TotalTime;
  }

  std::vector<std::array<double, 3>> _in;
  hls_surface_params _p;
  machine *_m = nullptr;
  float edgelength = 1.0f;
  int end = 0;
  bool multi = false;

  std::vector<float> _pts; // the points, x y z, as the floats the legacy code read
  float _lo[3] = {0.0f, 0.0f, 0.0f}, _hi[3] = {0.0f, 0.0f, 0.0f}; // their extent, then the box
  int nx = 0, ny = 0, nz = 0;
  std::size_t n = 0;
  float dx = 0.0f, dy = 0.0f, dz = 0.0f;
  bool _sized = false, _grown = false, _filled = false;
  std::size_t _shell_count = 0, _shell_units = 0, _fill_count = 0, _fill_units = 0;

  // The legacy statics, and computeFunction_Zhang's arrays: fun the level-set function
  // (funcvalue), bak its change (funcvalue_bak), coeff the signs and then the function before a
  // re-initialisation (coefficent), dfang the distance to the points.
  float Height = 0.0f, Height0 = 0.0f, offset = 0.0f, TotalTime = 0.0f;
  float weight = 0.0f, dt = 0.0f, maxf = 0.0f, minf = 0.0f, maxt = 0.0f, norm = 0.0f;
  prefilter_taps taps;
  std::vector<float> fun, bak, coeff, dfang;
  std::vector<std::size_t> shell, outside; // the shell's voxels; the outside's queue
  std::size_t _head = 0;
  int _t = 0; // the flow's time step
  int _g = 0; // the re-initialisation's step
  run_output _out;
};

} // namespace

std::unique_ptr<run> make_points_run(std::vector<std::array<double, 3>> points,
                                     const hls_surface_params &params) {
  return std::make_unique<points_run>(std::move(points), params);
}

} // namespace hls_detail
} // namespace cvc

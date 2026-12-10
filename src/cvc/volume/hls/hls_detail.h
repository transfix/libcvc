/*
  Copyright 2006-2007, 2011, 2026 The University of Texas at Austin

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

// The pieces of cvc::hls_surface (cvc/volume/hls_surface.h) that both legacy HLevelSet files
// (volrover's HLevelSet_Recon2.cpp, TexMol's HLevelSet_SES.cpp) have alike, and the pass machine
// the stepper runs. Internal to libcvc.
//
// A grid is the legacy code's: nx x ny x nz values, z fastest, value (i, j, k) at
// (i * ny + j) * nz + k. The kernels keep the legacy expressions and their float and double
// literals, so a value is the legacy library's bit for bit; the files are built without FMA
// contraction (src/cvc/CMakeLists.txt).

#ifndef CVC_VOLUME_HLS_DETAIL_H
#define CVC_VOLUME_HLS_DETAIL_H

#include <cmath>
#include <cstddef>
#include <functional>
#include <utility>

namespace cvc {
namespace hls_detail {

// One pass of the stepper: `count` units, unit u run by run(u); then() runs after its last unit
// (at once for an empty pass) and starts the next pass, or none to finish.
struct pass {
  const char *phase = "";
  std::size_t count = 0;
  std::function<void(std::size_t)> run;
  std::function<void()> then;
};

class machine {
public:
  void start(pass p) {
    _cur = std::move(p);
    _next = 0;
  }
  // One unit (and every empty pass before it); true once no pass is left.
  bool unit() {
    for (;;) {
      if (_finished)
        return true;
      if (_next < _cur.count) {
        _cur.run(_next++);
        if (_next == _cur.count)
          advance();
        return _finished;
      }
      advance();
    }
  }
  bool finished() const { return _finished; }
  const char *phase() const { return _cur.phase; }

private:
  void advance() {
    std::function<void()> then = std::move(_cur.then);
    _cur = pass{};
    _next = 0;
    if (then)
      then();
    if (_cur.count == 0 && !_cur.then)
      _finished = true;
  }
  pass _cur;
  std::size_t _next = 0;
  bool _finished = false;
};

// The legacy tensors of the 27 B-spline weights (ComputeTensorXYZ), once file-scope statics.
struct tensors {
  float F[27], Fx[27], Fy[27], Fz[27], Fxx[27], Fxy[27], Fxz[27], Fyy[27], Fyz[27], Fzz[27];
  tensors();
};

inline void tensor_333(const float *xx, const float *yy, const float *zz, float *result) {
  int l = 0;
  for (int i = 0; i < 3; i++)
    for (int j = 0; j < 3; j++)
      for (int k = 0; k < 3; k++) {
        result[l] = xx[i] * yy[j] * zz[k];
        l = l + 1;
      }
}

inline tensors::tensors() {
  float f[3], fx[3], fxx[3];
  f[0] = 1.0 / 6.0;
  f[1] = 2.0 / 3.0;
  f[2] = f[0];
  fx[0] = -0.5;
  fx[1] = 0.0;
  fx[2] = 0.5;
  fxx[0] = 1.0;
  fxx[1] = -2.0;
  fxx[2] = 1.0;
  tensor_333(f, f, f, F);
  tensor_333(fx, f, f, Fx);
  tensor_333(f, fx, f, Fy);
  tensor_333(f, f, fx, Fz);
  tensor_333(fxx, f, f, Fxx);
  tensor_333(fx, fx, f, Fxy);
  tensor_333(fx, f, fx, Fxz);
  tensor_333(f, fxx, f, Fyy);
  tensor_333(f, fx, fx, Fyz);
  tensor_333(f, f, fxx, Fzz);
}

// TakeACoefficient_Slow: 0 outside the grid.
inline float coefficient_or_zero(const float *c, int nx, int ny, int nz, int u, int v, int w) {
  if ((u >= 0 && u < nx) && (v >= 0 && v < ny) && (w >= 0 && w < nz))
    return c[(std::size_t(u) * ny + v) * nz + w];
  return 0.0f;
}

// Take_27_Coefficients: the 3x3x3 values around (u, v, w), u slowest; 0 outside the grid.
inline void take_27(const float *c, int nx, int ny, int nz, int u, int v, int w, float *c27) {
  if ((u > 0 && u < nx - 1) && (v > 0 && v < ny - 1) && (w > 0 && w < nz - 1)) {
    int l = 0;
    for (int a = -1; a <= 1; a++)
      for (int b = -1; b <= 1; b++) {
        const float *row = c + (std::size_t(u + a) * ny + (v + b)) * nz + w;
        c27[l++] = row[-1];
        c27[l++] = row[0];
        c27[l++] = row[1];
      }
    return;
  }
  int l = 0;
  for (int a = -1; a <= 1; a++)
    for (int b = -1; b <= 1; b++)
      for (int d = -1; d <= 1; d++)
        c27[l++] = coefficient_or_zero(c, nx, ny, nz, u + a, v + b, w + d);
}

// Get_Seven_Function_Values_X/Y/Z: the seven values along one axis around a point, those past the
// grid's edge extrapolated linearly. `at` is the point's coordinate on the axis, `n` the axis'
// size, `stride` the step between neighbours on it and `base` the point's index less at * stride.
// Both legacy copies test the same cases in the same order (volrover's as an if chain, TexMol's as
// two switches).
inline void seven_values(const float *f, int n, int at, std::size_t base, std::size_t stride,
                         float *fx) {
  auto value = [&](int l) { return f[base + std::size_t(l) * stride]; };
  if (at >= 3 && at <= n - 4) {
    for (int j = 0; j < 7; j++)
      fx[j] = value(at - 3 + j);
    return;
  }
  if (at == 2) {
    for (int j = 1; j < 7; j++)
      fx[j] = value(j - 1);
    fx[0] = 2 * fx[1] - fx[2];
    return;
  }
  if (at == 1) {
    for (int j = 2; j < 7; j++)
      fx[j] = value(j - 2);
    fx[1] = 2 * fx[2] - fx[3];
    fx[0] = 2 * fx[1] - fx[2];
    return;
  }
  if (at == 0) {
    for (int j = 3; j < 7; j++)
      fx[j] = value(j - 3);
    fx[2] = 2 * fx[3] - fx[4];
    fx[1] = 2 * fx[2] - fx[3];
    fx[0] = 2 * fx[1] - fx[2];
    return;
  }
  if (at == n - 3) {
    for (int j = 0; j < 6; j++)
      fx[j] = value(at - 3 + j);
    fx[6] = 2 * fx[5] - fx[4];
    return;
  }
  if (at == n - 2) {
    for (int j = 0; j < 5; j++)
      fx[j] = value(at - 3 + j);
    fx[5] = 2 * fx[4] - fx[3];
    fx[6] = 2 * fx[5] - fx[4];
    return;
  }
  if (at == n - 1) {
    for (int j = 0; j < 4; j++)
      fx[j] = value(at - 3 + j);
    fx[4] = 2 * fx[3] - fx[2];
    fx[5] = 2 * fx[4] - fx[3];
    fx[6] = 2 * fx[5] - fx[4];
    return;
  }
}

// The seven values along x, y and z around (i, j, k) of an nx x ny x nz grid.
inline void seven_xyz(const float *f, int nx, int ny, int nz, int i, int j, int k, float *fx,
                      float *fy, float *fz) {
  const std::size_t sy = std::size_t(nz), sx = std::size_t(ny) * nz;
  const std::size_t at = std::size_t(i) * sx + std::size_t(j) * sy + std::size_t(k);
  seven_values(f, nx, i, at - std::size_t(i) * sx, sx, fx);
  seven_values(f, ny, j, at - std::size_t(j) * sy, sy, fy);
  seven_values(f, nz, k, at - std::size_t(k), 1, fz);
}

// DiviededDifferencing_2j: the first and second divided differences ENO needs.
inline void divided_differences_2(const float *f0, float *f1, float *f2, float dx) {
  float indx1 = 1.0 / dx;
  for (int i = 1; i < 5; i++)
    f1[i] = (f0[i + 1] - f0[i]) * indx1;
  float indx2 = indx1 / 2.0;
  for (int i = 1; i < 4; i++)
    f2[i] = (f1[i + 1] - f1[i]) * indx2;
}

inline float extreme_positive(float a, float b) {
  float aa = a * a, bb = b * b;
  if (a <= b) {
    if (b < 0.0)
      return bb;
    if (a > 0.0)
      return aa;
    return 0.0;
  }
  if (aa > bb)
    return aa;
  return bb;
}

inline float extreme_negative(float a, float b) {
  float aa = a * a, bb = b * b;
  if (a <= b) {
    if (aa > bb)
      return aa;
    return bb;
  }
  if (a < 0.0)
    return aa;
  if (b > 0.0)
    return bb;
  return 0.0;
}

// Misc.h's Max_Of_Three and Min_Of_Three, as the legacy wrote them.
inline float max_of_three(float a, float b, float c) {
  if ((a <= b) && (c <= b))
    return b;
  if ((a <= c) && (b <= c))
    return c;
  if ((b <= a) && (c <= a))
    return a;
  return a; // a NaN: unreachable for checked input
}
inline float min_of_three(float a, float b, float c) {
  if ((a >= b) && (c >= b))
    return b;
  if ((a >= c) && (b >= c))
    return c;
  if ((b >= a) && (c >= a))
    return a;
  return a;
}
inline float max_of_two(float a, float b) { return a >= b ? a : b; }
inline float min_of_two(float a, float b) { return a <= b ? a : b; }

} // namespace hls_detail
} // namespace cvc

#endif // CVC_VOLUME_HLS_DETAIL_H

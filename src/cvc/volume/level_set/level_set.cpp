/*
  Copyright (c) The Technical University of Denmark (MSLevelSet, HigherOrderSegmentation and
  MultiphaseSegmentation; author: Ojaswa Sharma)
  Copyright 2011, 2027 The University of Texas at Austin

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

// cvc::level_set_segmentation (cvc/volume/level_set.h): the kernels, the passes of a run and the
// stepper over them.
//
// A grid is the legacy's: x fastest, value (x, y, z) at x + nx * (y + ny * z). The kernels keep the
// legacy's expressions and their float and double literals, so that with volrover_quirks a value is
// the legacy library's; the file is built without FMA contraction (src/cvc/CMakeLists.txt).

#include "../hls/hls_detail.h" // pass, machine

#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cvc/volume/level_set.h>
#include <cvc/volume/level_set_params.h>
#include <exception>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace cvc {

namespace {

using hls_detail::machine;
using hls_detail::pass;

// Units between two looks at cancel() inside one step.
constexpr std::size_t slice_units = 64;

constexpr double tiny = 0.0000001;  // levelset3D.h's TINY
constexpr float pi_f = 3.14159265f; // its PI
constexpr double pi_d = 3.14159265358979323846;

[[noreturn]] void fail(const std::string &what) { throw level_set_error("level_set: " + what); }

struct grid {
  int nx = 0, ny = 0, nz = 0;
  std::size_t lines() const { return std::size_t(ny) * nz; }
  std::size_t voxels() const { return lines() * nx; }
  std::size_t at(int x, int y, int z) const {
    return x + std::size_t(nx) * (y + std::size_t(ny) * z);
  }
};

// The generator drand48 is, kept by the run (srand48's start from a seed).
class jitter {
public:
  explicit jitter(int seed) : _x((std::uint64_t(std::uint32_t(seed)) << 16) | 0x330Eu) {}
  double next() { // in [0, 1)
    _x = (_x * 0x5DEECE66Dull + 0xBu) & ((1ull << 48) - 1);
    return double(_x) / double(1ull << 48);
  }

private:
  std::uint64_t _x;
};

// d_signed_distance_eikonal: one upwind sweep towards |grad phi| = 1 along the line (y, z), from
// `in` to `out`. A missing neighbour is the voxel itself. With `inner` (the legacy) only the
// voxels that have all six are written.
void sweep_line(const grid &g, const float *in, float *out, int y, int z, bool inner) {
  if (inner && (y < 1 || y > g.ny - 2 || z < 1 || z > g.nz - 2))
    return;
  const float *c = in + g.at(0, y, z);
  const float *ym = in + g.at(0, std::max(y - 1, 0), z);
  const float *yp = in + g.at(0, std::min(y + 1, g.ny - 1), z);
  const float *zm = in + g.at(0, y, std::max(z - 1, 0));
  const float *zp = in + g.at(0, y, std::min(z + 1, g.nz - 1));
  float *row = out + g.at(0, y, z);
  const int first = inner ? 1 : 0, last = inner ? g.nx - 2 : g.nx - 1;
  for (int x = first; x <= last; ++x) {
    const float phi = c[x];
    const float xm = c[x > 0 ? x - 1 : 0], xp = c[x < g.nx - 1 ? x + 1 : x];
    float a = (xp - xm) / 2.;
    float b = (yp[x] - ym[x]) / 2.;
    float d = (zp[x] - zm[x]) / 2.;
    float G = a * a + b * b + d * d;
    const float size = phi * phi + G;
    if (!(size > 0.0f)) { // phi 0, and flat: there is no side to move to
      row[x] = phi;
      continue;
    }
    const float sgn = phi / std::sqrt(size);
    const float mx = phi - xm, px = xp - phi, my = phi - ym[x], py = yp[x] - phi, mz = phi - zm[x],
                pz = zp[x] - phi;
    if (sgn != 0.0f) {
      const bool up = sgn > 0.0f;
      const auto worst = [up](float m, float p) {
        const float l = up ? std::fmax(m, 0.0f) : std::fmin(m, 0.0f);
        const float r = up ? std::fmin(p, 0.0f) : std::fmax(p, 0.0f);
        return std::fmax(l * l, r * r);
      };
      G = std::sqrt(worst(mx, px) + worst(my, py) + worst(mz, pz)) - 1.0;
    } else {
      G = 0.0f;
    }
    row[x] = phi - 0.1 * sgn * G; // 0.1: the sweep's time step
  }
}

// The differences either side of a voxel along one axis, over two voxels (one next to a face,
// none at it). `from` is the voxel, `at` its coordinate of `n`, `stride` the step along the axis.
inline void sides(const float *from, int at, int n, std::ptrdiff_t stride, float &left,
                  float &right) {
  const float phi = *from;
  left = at > 1 ? (phi - from[-2 * stride]) / 2.0 : at == 1 ? phi - from[-stride] : 0.0f;
  right = at < n - 2 ? (from[2 * stride] - phi) / 2.0 : at == n - 2 ? from[stride] - phi : 0.0f;
}

// div(grad phi / |grad phi|) at a voxel. `legacy_faces`: as MSLevelSet's pass over the voxels near
// the volume's faces, which left the right-hand difference along every other axis at 0.
inline float curvature(const grid &g, const float *phi, int x, int y, int z, bool legacy_faces) {
  const float *v = phi + g.at(x, y, z);
  float l[3], r[3];
  sides(v, x, g.nx, 1, l[0], r[0]);
  sides(v, y, g.ny, g.nx, l[1], r[1]);
  sides(v, z, g.nz, std::ptrdiff_t(g.nx) * g.ny, l[2], r[2]);
  if (legacy_faces) {
    const bool in[3] = {x > 1 && x < g.nx - 2, y > 1 && y < g.ny - 2, z > 1 && z < g.nz - 2};
    if (!(in[0] && in[1] && in[2]))
      for (int a = 0; a < 3; ++a)
        if (in[a])
          r[a] = 0.0f;
  }
  float norm = std::sqrt(l[0] * l[0] + l[1] * l[1] + l[2] * l[2] + tiny);
  for (float &e : l)
    e /= norm;
  norm = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2] + tiny);
  for (float &e : r)
    e /= norm;
  return (r[0] - l[0] + r[1] - l[1] + r[2] - l[2]) / 2.0;
}

// The tricubic B-spline's nine first and second derivatives (x, y, z, xx, yy, zz, xy, yz, zx) at
// the 27 grid points around one: what solverMain makes once.
struct spline_table {
  float d[27][9];
  spline_table() {
    const float c[3] = {float(1.0 / 6.0), float(4.0 / 6.0), float(1.0 / 6.0)};
    const float c1[3] = {0.5f, 0.0f, -0.5f};
    const float c2[3] = {1.0f, -2.0f, 1.0f};
    for (int k = 0; k < 3; ++k)
      for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i) {
          float *p = d[i + 3 * j + 9 * k];
          p[0] = c1[i] * c[j] * c[k];
          p[1] = c1[j] * c[k] * c[i];
          p[2] = c1[k] * c[i] * c[j];
          p[3] = c2[i] * c[j] * c[k];
          p[4] = c2[j] * c[k] * c[i];
          p[5] = c2[k] * c[i] * c[j];
          p[6] = c1[i] * c1[j] * c[k];
          p[7] = c1[j] * c1[k] * c[i];
          p[8] = c1[k] * c1[i] * c[j];
        }
  }
};

// cubicCoeff1D along one line of `n` values `stride` apart: `from` to `to` (which may be `from`).
// `work` holds n + 1. The recursion starts from the whole line, as the legacy's always did.
void spline_line(const float *from, float *to, int n, std::size_t stride,
                 std::vector<float> &work) {
  const float z1 = std::sqrt(3.0f) - 2.0;
  const float z1_2n = std::pow(z1, float(2.0 * (float(n) + 1.0)));
  work.resize(std::size_t(n) + 1);
  float *c = work.data();
  c[0] = 0.0f;
  for (int k = 1; k <= n; ++k)
    c[0] = (from[std::size_t(n - k) * stride] + c[0]) * z1;
  c[0] = -c[0] / (1.0 - z1_2n);
  for (int k = 1; k <= n; ++k)
    c[k] = from[std::size_t(k - 1) * stride] + z1 * c[k - 1];
  float back = 0.0f;
  for (int k = n; k >= 1; --k) {
    back = z1 * (back - c[k]);
    to[std::size_t(k - 1) * stride] = 6.0 * back;
  }
}

// divergenceOfNormalizedGradient_CubicSpline: the curvature from the spline's derivatives; the
// coefficients outside the grid are 0.
float spline_curvature(const grid &g, const float *coeff, const spline_table &t, int x, int y,
                       int z) {
  float s[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};
  const bool inside = x > 0 && x < g.nx - 1 && y > 0 && y < g.ny - 1 && z > 0 && z < g.nz - 1;
  for (int k = 0; k < 3; ++k)
    for (int j = 0; j < 3; ++j)
      for (int i = 0; i < 3; ++i) {
        const int u = x + i - 1, v = y + j - 1, w = z + k - 1;
        const float c = inside || (u >= 0 && u < g.nx && v >= 0 && v < g.ny && w >= 0 && w < g.nz)
                            ? coeff[g.at(u, v, w)]
                            : 0.0f;
        const float *d = t.d[i + 3 * j + 9 * k];
        for (int q = 0; q < 9; ++q)
          s[q] += c * d[q];
      }
  float size = s[0] * s[0] + s[1] * s[1] + s[2] * s[2] + tiny;
  size *= std::sqrt(size);
  float div = s[0] * s[0] * (s[4] + s[5]) + s[1] * s[1] * (s[3] + s[5]) +
              s[2] * s[2] * (s[3] + s[4]) -
              2.0 * (s[0] * s[1] * s[6] + s[1] * s[2] * s[7] + s[2] * s[0] * s[8]);
  return div / size;
}

// The smoothed step of phi: near 1 inside, 0 outside.
inline float heaviside(float phi, float epsilon) {
  return 0.5 * (1.0 + (2.0 / pi_f) * std::atan(phi / epsilon));
}

// How much a step moves a voxel whose function is `phi`.
inline float delta(float phi, float epsilon) {
  return (epsilon / pi_d) / (epsilon * epsilon + phi * phi);
}

} // namespace

const char *to_string(level_set_mode m) {
  switch (m) {
  case level_set_mode::higher_order:
    return "higher_order";
  case level_set_mode::multiphase:
    return "multiphase";
  default:
    return "two_phase";
  }
}

struct level_set_stepper::shared {
  std::atomic<bool> cancel{false};
  mutable std::mutex live_mutex;
  std::shared_ptr<const volume> live;
};

struct level_set_stepper::impl {
  app *ctx;
  volume input;
  level_set_params params;
  machine m;
  bool started = false;

  grid g;
  int functions = 1;
  std::vector<float> intensity;             // the input scaled to [0, 255]
  std::array<std::vector<float>, 6> phi[2]; // two buffers of each function: a sweep writes the
  int cur = 0;                              // other one; this one holds the functions
  std::vector<float> coeff, work;           // higher_order: the spline's coefficients
  spline_table table;
  double lo = 0.0, hi = 0.0;
  int iteration = 0; // the steps done
  int sweeps = 0;
  double expected = 1.0;

  // The sides' (or phases') means: summed in double, or as the legacy did in float.
  double sum_d[3] = {0, 0, 0};
  float sum_f[3] = {0, 0, 0};
  float c1 = 0, c2 = 0;
  std::vector<double> phase_sum;
  std::vector<float> phase_sum_f, c_avg;
  std::vector<std::size_t> phase_count;

  std::vector<unsigned char> labels;
  std::size_t changed = 0;

  std::shared_ptr<shared> shown = std::make_shared<shared>();
  bool failed = false;
  std::exception_ptr error;
  std::size_t units = 0;
  double prog = 0.0;
  std::optional<level_set_result> result;

  impl(app &c, const volume &v, level_set_params p) : ctx(&c), input(v), params(std::move(p)) {}

  bool quirks() const { return params.volrover_quirks; }
  bool multi() const { return params.mode == level_set_mode::multiphase; }
  int phases() const { return 1 << functions; }

  // ---- the passes ------------------------------------------------------------------------------

  void start() {
    const std::vector<std::string> problems = params_validate(params);
    if (!problems.empty()) {
      std::string msg;
      for (std::size_t q = 0; q < problems.size(); ++q)
        msg += (q ? "; " : "") + problems[q];
      fail(msg);
    }
    const int box = 2 * (params.init_radius + params.init_band) + params.init_gap;
    for (const std::uint64_t n : {input.XDim(), input.YDim(), input.ZDim()}) {
      if (n > std::uint64_t(INT_MAX))
        fail("the volume is too large");
      if (n < std::uint64_t(box))
        fail("a starting ball and its band need " + std::to_string(box) +
             " voxels along each side, and the volume is " + std::to_string(input.XDim()) + " x " +
             std::to_string(input.YDim()) + " x " + std::to_string(input.ZDim()) +
             ": give a smaller init_radius, init_band or init_gap");
    }
    g = {int(input.XDim()), int(input.YDim()), int(input.ZDim())};
    functions = multi() ? params.functions : 1;
    sweeps = params.reinit_iterations;
    if (quirks() && sweeps % 2 == 0)
      ++sweeps; // so that the legacy's last sweep wrote the buffer it read next
    const double L = double(g.lines()), steps = params.iterations;
    const double reinit = L * sweeps * functions;
    expected = L * 2 + L * functions + L + // checking, normalising, starting, its labels
               steps * (reinit + L * 3) + (steps > 0 || quirks() ? reinit : 0.0) + L + functions;
    if (params.mode == level_set_mode::higher_order)
      expected += steps * (double(g.nx) * g.ny + double(g.nx) * g.nz + L);
    started = true;
    intensity.resize(g.voxels());
    m.start(
        {"checking", g.lines(), [this](std::size_t u) { check_line(u); }, [this] { normalise(); }});
  }

  void check_line(std::size_t u) {
    const std::size_t at = u * g.nx;
    for (int x = 0; x < g.nx; ++x) {
      const double v = input(at + x);
      if (!std::isfinite(v))
        fail("the volume has a value that is not finite");
      if (at + x == 0)
        lo = hi = v;
      lo = std::min(lo, v);
      hi = std::max(hi, v);
      intensity[at + x] = v;
    }
  }

  // normalizeVolume: to [0, 255].
  void normalise() {
    if (!(hi > lo))
      fail("the volume has one value only: there is nothing to tell apart");
    if (quirks())
      return normalise_as_legacy();
    // In double, from the input: values far from 0 and close together (1e9 .. 1e9 + 20) are one
    // value in float.
    const double factor = 255.0 / (hi - lo);
    if (!(factor > 0.0) || !std::isfinite(factor))
      fail("the volume's values are too close together, or too far apart, to scale");
    m.start({"normalising", g.lines(),
             [this, factor](std::size_t u) {
               for (std::size_t at = u * g.nx, end = at + g.nx; at < end; ++at)
                 intensity[at] = float((input(at) - lo) * factor);
             },
             [this] { start_balls(); }});
  }

  void normalise_as_legacy() { // all in float
    const float low = lo, high = hi;
    const float factor = 255.0 / (high - low);
    if (!(factor > 0.0f) || !std::isfinite(factor))
      fail("the volume's values are too close together, or too far apart, to scale in float");
    m.start({"normalising", g.lines(),
             [this, low, factor](std::size_t u) {
               float *row = intensity.data() + u * g.nx;
               for (int x = 0; x < g.nx; ++x)
                 row[x] = (row[x] - low) * factor;
             },
             [this] { start_balls(); }});
  }

  // initInterfaceMulti: a lattice of balls, phi the distance inside each one's band and -init_band
  // everywhere else. multiphase moves each ball within the gap, by its own generator.
  void start_balls() {
    for (int f = 0; f < functions; ++f)
      for (auto &buffer : phi)
        buffer[f].assign(g.voxels(), 0.0f);
    const int box = 2 * (params.init_radius + params.init_band) + params.init_gap;
    const std::array<int, 3> n = {g.nx / box, g.ny / box, g.nz / box};
    std::vector<std::array<float, 3>> moved;
    if (multi()) {
      jitter rnd(params.seed);
      moved.resize(std::size_t(n[0]) * n[1] * n[2] * functions);
      const float most = float(params.init_gap - 1);
      for (std::array<float, 3> &p : moved)
        for (float &e : p)
          e = (rnd.next() * 2. - 1.) * most;
    }
    m.start({"starting", g.lines() * functions,
             [this, box, n, moved = std::move(moved)](std::size_t u) {
               const int f = int(u / g.lines());
               const std::size_t line = u % g.lines();
               ball_line(f, int(line % g.ny), int(line / g.ny), box, n, moved);
             },
             [this] { label([this] { begin(); }); }});
  }

  void ball_line(int f, int y, int z, int box, const std::array<int, 3> &n,
                 const std::vector<std::array<float, 3>> &moved) {
    const float boxf = float(box), outside = -float(params.init_band);
    const float reach = float(params.init_gap) / 2. + float(params.init_radius + params.init_band);
    const float ball_r = float(params.init_radius);
    const float band_r = float(params.init_radius + params.init_band);
    const float off[3] = {float(g.nx - n[0] * box), float(g.ny - n[1] * box),
                          float(g.nz - n[2] * box)};
    const float top[3] = {float(n[0] * box), float(n[1] * box), float(n[2] * box)};
    float *row = phi[0][f].data() + g.at(0, y, z);
    for (int x = 0; x < g.nx; ++x) {
      row[x] = outside;
      if (x < 1 || x > g.nx - 2 || y < 1 || y > g.ny - 2 || z < 1 || z > g.nz - 2) {
        // The volume's faces are outside. The legacy's multiphase set them for its first function
        // only and left the others' as their memory came, which the A/B's does as 0.
        if (quirks() && f > 0)
          row[x] = 0.0f;
        continue;
      }
      float p[3] = {float(x), float(y), float(z)}, c[3];
      bool in = true;
      for (int a = 0; a < 3; ++a)
        p[a] = p[a] - off[a] / 2.;
      if (multi()) {
        int at[3];
        for (int a = 0; a < 3; ++a) {
          p[a] = std::floor(p[a]);
          at[a] = int(p[a] / boxf);
          in = in && at[a] >= 0 && at[a] <= n[a] - 1;
        }
        if (!in)
          continue;
        const std::array<float, 3> &by =
            moved[std::size_t(f) * n[0] * n[1] * n[2] +
                  (at[0] + std::size_t(n[0]) * (at[1] + std::size_t(n[1]) * at[2]))];
        for (int a = 0; a < 3; ++a)
          c[a] = float(at[a]) * boxf + reach + by[a];
      } else {
        for (int a = 0; a < 3; ++a) {
          in = in && !(p[a] < 0. || p[a] > top[a]);
          c[a] = std::floor(p[a] / boxf) * boxf + reach;
        }
        if (!in)
          continue;
      }
      const float dist = std::sqrt((p[0] - c[0]) * (p[0] - c[0]) + (p[1] - c[1]) * (p[1] - c[1]) +
                                   (p[2] - c[2]) * (p[2] - c[2]));
      if (dist <= band_r)
        row[x] = ball_r - dist;
    }
  }

  // The first step; MSLevelSet re-initialised once more before it.
  void begin() {
    if (quirks() && params.mode == level_set_mode::two_phase)
      reinitialise([this] { next_step(); });
    else
      next_step();
  }

  void next_step() {
    if (iteration < params.iterations) {
      reinitialise([this] { average(); });
      return;
    }
    if (quirks() || params.iterations == 0)
      output();
    else
      reinitialise([this] { output(); });
  }

  // computeSDTEikonal: `sweeps` sweeps of each function.
  void reinitialise(std::function<void()> then) {
    m.start({"reinitialising", g.lines() * sweeps * functions,
             [this](std::size_t u) {
               const std::size_t line = u % g.lines(), pass = u / g.lines();
               const int f = int(pass / sweeps), from = (cur + int(pass % sweeps)) % 2;
               sweep_line(g, phi[from][f].data(), phi[1 - from][f].data(), int(line % g.ny),
                          int(line / g.ny), quirks());
             },
             [this, then = std::move(then)] {
               cur = (cur + sweeps) % 2;
               then();
             }});
  }

  // computeAverageIntensities: each side's mean, weighted by the smoothed step; multiphase, each
  // phase's plain mean.
  void average() {
    for (int q = 0; q < 3; ++q)
      sum_d[q] = sum_f[q] = 0;
    phase_sum.assign(phases(), 0.0);
    phase_sum_f.assign(phases(), 0.0f);
    phase_count.assign(phases(), 0);
    m.start({"averaging", g.lines(), [this](std::size_t u) { average_line(u); },
             [this] { averaged(); }});
  }

  int phase_of(std::size_t at) const { // function 0 is the highest bit
    int p = 0;
    for (int f = 0; f < functions; ++f)
      if (phi[cur][f][at] >= 0.0f)
        p |= 1 << (functions - 1 - f);
    return p;
  }

  void average_line(std::size_t u) {
    const float eps = params.epsilon;
    for (std::size_t at = u * g.nx, end = at + g.nx; at < end; ++at) {
      const float v = intensity[at];
      if (multi()) {
        const int p = phase_of(at);
        ++phase_count[p];
        phase_sum[p] += v;
        phase_sum_f[p] += v;
        continue;
      }
      const float h = heaviside(phi[cur][0][at], eps);
      if (quirks()) {
        sum_f[0] += h;
        sum_f[1] += h * v;
        sum_f[2] += (1.0 - h) * v;
      } else {
        sum_d[0] += h;
        sum_d[1] += double(h) * v;
        sum_d[2] += (1.0 - h) * v;
      }
    }
  }

  void averaged() {
    if (multi()) {
      c_avg.assign(phases(), 0.0f);
      for (int p = 0; p < phases(); ++p)
        if (phase_count[p])
          c_avg[p] = quirks() ? phase_sum_f[p] / float(phase_count[p])
                              : float(phase_sum[p] / double(phase_count[p]));
    } else if (quirks()) {
      const float out = float(g.voxels()) - sum_f[0];
      c1 = sum_f[0] == 0.0f ? 0.0f : sum_f[1] / sum_f[0];
      c2 = out == 0.0f ? 0.0f : sum_f[2] / out;
    } else {
      const double out = double(g.voxels()) - sum_d[0];
      c1 = sum_d[0] > 0.0 ? float(sum_d[1] / sum_d[0]) : 0.0f;
      c2 = out > 0.0 ? float(sum_d[2] / out) : 0.0f;
    }
    if (params.mode == level_set_mode::higher_order)
      spline();
    else
      evolve();
  }

  // computeCubicCoefficients: along z, then y, then x.
  void spline() {
    coeff.resize(g.voxels());
    const std::size_t nz_lines = std::size_t(g.nx) * g.ny, ny_lines = std::size_t(g.nx) * g.nz;
    m.start({"spline", nz_lines + ny_lines + g.lines(),
             [this, nz_lines, ny_lines](std::size_t u) {
               if (u < nz_lines) {
                 spline_line(phi[cur][0].data() + u, coeff.data() + u, g.nz,
                             std::size_t(g.nx) * g.ny, work);
                 return;
               }
               u -= nz_lines;
               if (u < ny_lines) {
                 float *c = coeff.data() + g.at(int(u % g.nx), 0, int(u / g.nx));
                 spline_line(c, c, g.ny, g.nx, work);
                 return;
               }
               float *c = coeff.data() + (u - ny_lines) * g.nx;
               spline_line(c, c, g.nx, 1, work);
             },
             [this] { evolve(); }});
  }

  // PDEUpdate. higher_order reads phi at the voxel only, so it moves in place.
  void evolve() {
    const bool in_place = params.mode == level_set_mode::higher_order;
    m.start({"evolving", g.lines(),
             [this](std::size_t u) {
               const int y = int(u % g.ny), z = int(u / g.ny);
               if (multi())
                 multiphase_line(y, z);
               else
                 two_phase_line(y, z);
             },
             [this, in_place] {
               if (!in_place)
                 cur = 1 - cur;
               ++iteration;
               label([this] { next_step(); });
             }});
  }

  void two_phase_line(int y, int z) {
    const bool spline = params.mode == level_set_mode::higher_order;
    const float mu = params.mu, nu = params.nu, lambda1 = params.lambda1, lambda2 = params.lambda2;
    const float eps = params.epsilon, dt = params.delta_t;
    const float *from = phi[cur][0].data();
    float *to = phi[spline ? cur : 1 - cur][0].data();
    std::size_t at = g.at(0, y, z);
    for (int x = 0; x < g.nx; ++x, ++at) {
      const float p = from[at], v = intensity[at];
      float energy = spline ? spline_curvature(g, coeff.data(), table, x, y, z)
                            : curvature(g, from, x, y, z, quirks());
      energy *= mu;
      const float pull = -nu - lambda1 * (v - c1) * (v - c1) + lambda2 * (v - c2) * (v - c2);
      to[at] = p + dt * delta(p, eps) * (energy + pull);
    }
  }

  // multiPhasePDEUpdate. Function f's pull sums, over the other functions' sides, how much better
  // the mean without f fits than the one with it, weighted by how far the voxel is on those sides.
  void multiphase_line(int y, int z) {
    const float mu = params.mu, eps = params.epsilon, dt = params.delta_t;
    const int n = functions, others = 1 << (n - 1);
    std::size_t at = g.at(0, y, z);
    std::array<float, 64> t;
    std::array<float, 6> p, h;
    for (int x = 0; x < g.nx; ++x, ++at) {
      const float v = intensity[at];
      for (int f = 0; f < n; ++f) {
        p[f] = phi[cur][f][at];
        h[f] = heaviside(p[f], eps);
      }
      for (int q = 0; q < phases(); ++q) {
        t[q] = v - c_avg[q];
        t[q] *= t[q];
      }
      for (int f = 0; f < n; ++f) {
        const int bit = n - 1 - f; // f's, in a phase's number
        double pull = 0.0;
        for (int k = others - 1; k >= 0; --k) { // the other functions' sides, all inside first
          const int off = ((k >> bit) << (bit + 1)) | (k & ((1 << bit) - 1));
          // The legacy's float products up to the first outside factor, and double from there.
          float head = t[off | (1 << bit)] - t[off];
          int j = 0;
          for (; j < n; ++j) {
            if (j == f)
              continue;
            if (!((off >> (n - 1 - j)) & 1))
              break;
            head *= h[j];
          }
          double term = head;
          for (; j < n; ++j)
            if (j != f)
              term *= ((off >> (n - 1 - j)) & 1) ? double(h[j]) : 1. - h[j];
          pull += term;
        }
        const float energy = mu * curvature(g, phi[cur][f].data(), x, y, z, false);
        const float by = dt * delta(p[f], eps) * (energy - float(pull));
        phi[1 - cur][f][at] = p[f] + by;
      }
    }
  }

  // The voxels' phases as they are, and the volume of them to draw meanwhile.
  void label(std::function<void()> then) {
    const bool first = labels.empty();
    if (first)
      labels.assign(g.voxels(), 0);
    changed = 0;
    m.start({"labelling", g.lines(),
             [this, first](std::size_t u) {
               for (std::size_t at = u * g.nx, end = at + g.nx; at < end; ++at) {
                 const auto p = static_cast<unsigned char>(phase_of(at));
                 if (p != labels[at]) {
                   changed += first ? 0 : 1;
                   labels[at] = p;
                 }
               }
             },
             [this, then = std::move(then)] {
               auto v = std::make_shared<const volume>(label_volume());
               {
                 std::lock_guard<std::mutex> lock(shown->live_mutex);
                 shown->live = std::move(v);
               }
               then();
             }});
  }

  volume label_volume() const {
    volume v(*ctx, labels.data(), dimension(input.XDim(), input.YDim(), input.ZDim()), UChar,
             input.boundingBox());
    v.desc("level set phases");
    return v;
  }

  // The labels of the last functions, each phase's voxels and mean in the input's units, and the
  // functions as volumes.
  void output() {
    phase_sum.assign(phases(), 0.0);
    phase_count.assign(phases(), 0);
    const std::size_t lines = g.lines();
    result.emplace(*ctx);
    m.start({"output", lines + functions,
             [this, lines](std::size_t u) {
               if (u >= lines) {
                 const int f = int(u - lines);
                 volume v(*ctx, reinterpret_cast<const unsigned char *>(phi[cur][f].data()),
                          dimension(input.XDim(), input.YDim(), input.ZDim()), Float,
                          input.boundingBox());
                 v.desc("level set function " + std::to_string(f));
                 result->fields.push_back(std::move(v));
                 return;
               }
               for (std::size_t at = u * g.nx, end = at + g.nx; at < end; ++at) {
                 const int p = phase_of(at);
                 labels[at] = static_cast<unsigned char>(p);
                 ++phase_count[p];
                 phase_sum[p] += input(at);
               }
             },
             [this] {
               result->labels = label_volume();
               result->counts = phase_count;
               result->means.assign(phases(), 0.0);
               for (int p = 0; p < phases(); ++p)
                 if (phase_count[p])
                   result->means[p] = phase_sum[p] / double(phase_count[p]);
               result->mode = params.mode;
               result->iterations = iteration;
               result->changed = changed;
             }});
  }

  // ---- the stepper's side ----------------------------------------------------------------------

  bool unit() {
    if (!started)
      start();
    return m.unit();
  }
  void let_go() { // what the run works in; the result has its own copies
    intensity = {};
    for (auto &buffer : phi)
      for (std::vector<float> &f : buffer)
        f = {};
    coeff = {};
    work = {};
    labels = {};
  }
  void finish() {
    let_go();
    ready = true;
    prog = 1.0;
  }
  bool ready = false;

  const char *phase() const {
    if (failed)
      return "failed";
    if (ready)
      return "done";
    return started ? m.phase() : "checking";
  }
};

level_set_stepper::level_set_stepper(app &ctx, const volume &v, level_set_params params)
    : _impl(std::make_unique<impl>(ctx, v, std::move(params))), _shared(_impl->shown) {}
level_set_stepper::~level_set_stepper() = default;
level_set_stepper::level_set_stepper(level_set_stepper &&) noexcept = default;
level_set_stepper &level_set_stepper::operator=(level_set_stepper &&) noexcept = default;

bool level_set_stepper::step(std::size_t budget) {
  if (!_impl)
    return true;
  impl &m = *_impl;
  if (m.failed) {
    if (m.shown->cancel.load(std::memory_order_acquire))
      return true;
    std::rethrow_exception(m.error);
  }
  if (m.ready)
    return true;
  try {
    std::size_t left = budget == 0 ? SIZE_MAX : budget;
    while (left > 0) {
      if (m.shown->cancel.load(std::memory_order_acquire)) {
        m.error = std::make_exception_ptr(level_set_error("level_set: cancelled"));
        m.failed = true;
        m.let_go();
        return true;
      }
      const std::size_t slice = std::min(left, slice_units);
      for (std::size_t s = 0; s < slice; ++s) {
        ++m.units;
        if (m.unit()) {
          m.finish();
          return true;
        }
      }
      if (left != SIZE_MAX)
        left -= slice;
      m.prog = std::max(m.prog, std::min(0.99, double(m.units) / m.expected));
    }
    return false;
  } catch (...) {
    m.error = std::current_exception();
    m.failed = true;
    m.let_go();
    throw;
  }
}

bool level_set_stepper::done() const { return !_impl || _impl->ready || _impl->failed; }
const char *level_set_stepper::phase() const { return _impl ? _impl->phase() : "done"; }
double level_set_stepper::progress() const { return _impl ? _impl->prog : 1.0; }
std::size_t level_set_stepper::units() const { return _impl ? _impl->units : 0; }

std::string level_set_stepper::status() const {
  if (!_impl)
    return "done";
  const impl &m = *_impl;
  if (m.failed) {
    try {
      std::rethrow_exception(m.error);
    } catch (const std::exception &e) {
      return std::string("failed: ") + e.what();
    } catch (...) {
      return "failed";
    }
  }
  char buf[200];
  if (m.ready) {
    const std::size_t used = std::count_if(m.result->counts.begin(), m.result->counts.end(),
                                           [](std::size_t n) { return n > 0; });
    std::snprintf(buf, sizeof buf,
                  "done: %s, %zu of %d phases, %d steps, %zu voxels moved in the last",
                  to_string(m.params.mode), used, m.phases(), m.iteration, m.result->changed);
    return buf;
  }
  const char *ph = m.phase();
  const bool stepping = m.started && std::strcmp(ph, "checking") != 0 &&
                        std::strcmp(ph, "normalising") != 0 && std::strcmp(ph, "starting") != 0 &&
                        std::strcmp(ph, "output") != 0 && m.params.iterations > 0;
  if (stepping)
    std::snprintf(buf, sizeof buf, "%s (step %d of %d) %d%%", ph,
                  std::min(m.iteration + 1, m.params.iterations), m.params.iterations,
                  int(m.prog * 100));
  else
    std::snprintf(buf, sizeof buf, "%s %d%%", ph, int(m.prog * 100));
  return buf;
}

void level_set_stepper::cancel() {
  if (_shared)
    _shared->cancel.store(true, std::memory_order_release);
}

std::shared_ptr<const volume> level_set_stepper::live_labels() const {
  if (!_shared)
    return nullptr;
  std::lock_guard<std::mutex> lock(_shared->live_mutex);
  return _shared->live;
}

level_set_result level_set_stepper::take() {
  if (_impl && _impl->failed)
    std::rethrow_exception(_impl->error);
  if (!_impl || !_impl->ready)
    throw level_set_error("level_set: take() before the stepper is done");
  level_set_result r = std::move(*_impl->result);
  {
    std::lock_guard<std::mutex> lock(_shared->live_mutex);
    _shared->live.reset();
  }
  _impl.reset();
  return r;
}

level_set_result level_set_segmentation(app &ctx, const volume &v, const level_set_params &params) {
  level_set_stepper s(ctx, v, params);
  s.step(0);
  return s.take();
}

std::unique_ptr<result_job<level_set_result>> level_set_job(app &ctx, const volume &v,
                                                            level_set_params params) {
  return make_result_job(std::make_unique<level_set_stepper>(ctx, v, std::move(params)));
}

} // namespace cvc

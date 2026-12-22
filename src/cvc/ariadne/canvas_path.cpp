// A canvas's paths (docs/roadmap/ARIADNE_CANVAS.md, CV1): numbers, SVG path data, flattening of
// curves and arcs, dashes, the stroker and the fill sweep. Each is bounded by what its caller lets
// it spend: a stranger's list is read on the shell's frame thread (section 7).
#include "canvas_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cvc/ariadne/canvas.h>
#include <string>
#include <utility>

namespace cvc {
namespace ariadne {
namespace canvas_detail {

namespace {

constexpr double kPi = 3.14159265358979323846;
// Exact powers of ten: a number reads to the same double everywhere.
constexpr double kPow10[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
                             1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
// Curves and arcs are cut into at most this many segments each.
constexpr int kMaxCurveSegments = 1024;
// Edges crossing inside one slab of the fill sweep: past this many the fill is too much work.
constexpr std::size_t kMaxCutsPerSlab = 65536;

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
bool is_digit(char c) { return c >= '0' && c <= '9'; }

void skip_spaces(std::string_view &s) {
  while (!s.empty() && is_space(s.front()))
    s.remove_prefix(1);
}

// The angle from (ux, uy) to (vx, vy), -pi..pi.
double angle_between(double ux, double uy, double vx, double vy) {
  return std::atan2(ux * vy - uy * vx, ux * vx + uy * vy);
}

// Segments for an arc of radius r through `sweep` radians within `tol`.
int arc_segments(double r, double sweep, double tol) {
  sweep = std::abs(sweep);
  if (!(r > 0.0) || !(sweep > 0.0))
    return 1;
  double step = kPi / 2.0;
  if (tol < r)
    step = std::min(step, 2.0 * std::acos(1.0 - tol / r));
  if (!(step > 1e-6))
    return kMaxCurveSegments;
  const double n = std::ceil(sweep / step);
  return static_cast<int>(std::clamp(n, 1.0, static_cast<double>(kMaxCurveSegments)));
}

double signed_area(const std::vector<double> &p) {
  double a = 0.0;
  const std::size_t n = p.size() / 2;
  for (std::size_t i = 0; i < n; ++i) {
    const std::size_t j = (i + 1) % n;
    a += p[2 * i] * p[2 * j + 1] - p[2 * j] * p[2 * i + 1];
  }
  return a * 0.5;
}

// Adds `poly` to `out`, turned to a positive area; a polygon of no area is dropped.
void add_oriented(std::vector<double> poly, std::vector<std::vector<double>> &out) {
  const double a = signed_area(poly);
  if (!(std::abs(a) > 0.0))
    return;
  if (a < 0.0) {
    const std::size_t n = poly.size() / 2;
    for (std::size_t i = 0; i < n / 2; ++i) {
      std::swap(poly[2 * i], poly[2 * (n - 1 - i)]);
      std::swap(poly[2 * i + 1], poly[2 * (n - 1 - i) + 1]);
    }
  }
  out.push_back(std::move(poly));
}

// A circle about (x, y) of radius r, as a polygon.
std::vector<double> circle_polygon(double x, double y, double r, double tol) {
  int n = arc_segments(r, 2.0 * kPi, tol);
  n = std::max(n, 8);
  std::vector<double> p;
  p.reserve(static_cast<std::size_t>(n) * 2);
  for (int i = 0; i < n; ++i) {
    const double t = 2.0 * kPi * i / n;
    p.push_back(x + r * std::cos(t));
    p.push_back(y + r * std::sin(t));
  }
  return p;
}

} // namespace

// ── numbers ─────────────────────────────────────────────────────────────────────────────────────

void skip_separators(std::string_view &s) {
  while (!s.empty() && (is_space(s.front()) || s.front() == ','))
    s.remove_prefix(1);
}

bool take_number(std::string_view &s, double &out) {
  std::string_view t = s;
  skip_separators(t);
  std::size_t i = 0;
  bool neg = false;
  if (i < t.size() && (t[i] == '+' || t[i] == '-')) {
    neg = t[i] == '-';
    ++i;
  }
  std::uint64_t mant = 0;
  long exp10 = 0;
  bool any = false;
  constexpr std::uint64_t kMantMax = 100000000000000000ULL; // 1e17: room for one more digit
  while (i < t.size() && is_digit(t[i])) {
    any = true;
    if (mant < kMantMax)
      mant = mant * 10 + static_cast<std::uint64_t>(t[i] - '0');
    else
      ++exp10;
    ++i;
  }
  if (i < t.size() && t[i] == '.') {
    std::size_t j = i + 1;
    bool frac = false;
    while (j < t.size() && is_digit(t[j])) {
      frac = true;
      if (mant < kMantMax) {
        mant = mant * 10 + static_cast<std::uint64_t>(t[j] - '0');
        --exp10;
      }
      ++j;
    }
    if (any || frac) {
      any = true;
      i = j;
    }
  }
  if (!any)
    return false;
  if (i < t.size() && (t[i] == 'e' || t[i] == 'E')) {
    std::size_t j = i + 1;
    bool eneg = false;
    if (j < t.size() && (t[j] == '+' || t[j] == '-')) {
      eneg = t[j] == '-';
      ++j;
    }
    if (j < t.size() && is_digit(t[j])) {
      long e = 0;
      while (j < t.size() && is_digit(t[j])) {
        if (e < 100000)
          e = e * 10 + (t[j] - '0');
        ++j;
      }
      exp10 += eneg ? -e : e;
      i = j;
    }
  }
  double v = static_cast<double>(mant);
  if (mant == 0) {
    v = 0.0;
  } else if (exp10 > 400) {
    v = HUGE_VAL;
  } else if (exp10 < -400) {
    v = 0.0;
  } else if (exp10 >= 0) {
    long e = exp10;
    while (e > 22) {
      v *= kPow10[22];
      e -= 22;
    }
    v *= kPow10[e];
  } else {
    long e = -exp10;
    while (e > 22) {
      v /= kPow10[22];
      e -= 22;
    }
    v /= kPow10[e];
  }
  out = neg ? -v : v;
  s = t.substr(i);
  return true;
}

bool take_flag(std::string_view &s, bool &out) {
  std::string_view t = s;
  skip_separators(t);
  if (t.empty() || (t.front() != '0' && t.front() != '1'))
    return false;
  out = t.front() == '1';
  t.remove_prefix(1);
  s = t;
  return true;
}

bool whole_number(std::string_view s, double &out) {
  skip_spaces(s);
  if (s.empty() || s.front() == ',')
    return false;
  double v = 0.0;
  if (!take_number(s, v))
    return false;
  skip_spaces(s);
  if (!s.empty())
    return false;
  out = v;
  return true;
}

bool number_list(std::string_view s, std::vector<double> &out, std::size_t max, bool *over) {
  out.clear();
  if (over)
    *over = false;
  skip_spaces(s);
  while (!s.empty() && is_space(s.back()))
    s.remove_suffix(1);
  if (s.size() >= 2 && s.front() == '[' && s.back() == ']')
    s = s.substr(1, s.size() - 2);
  for (;;) {
    skip_separators(s);
    if (s.empty())
      return true;
    double v = 0.0;
    if (!take_number(s, v))
      return false;
    if (out.size() >= max) {
      if (over)
        *over = true;
      return false;
    }
    out.push_back(v);
  }
}

} // namespace canvas_detail

// ── SVG path data ───────────────────────────────────────────────────────────────────────────────

bool parse_canvas_path(std::string_view d, std::vector<CanvasPathSeg> &out, std::string *why) {
  using namespace canvas_detail;
  out.clear();
  if (why)
    why->clear();
  std::string_view s = d;
  double cx = 0, cy = 0, sx = 0, sy = 0; // the current point, the subpath's start
  double qx = 0, qy = 0;                 // the last control point, for S and T
  char last = 0;                         // the last segment's op
  char cmd = 0;
  std::size_t points = 0;
  const auto at = [&]() { return std::to_string(d.size() - s.size()); };
  const auto malformed = [&](const std::string &msg) {
    if (why)
      *why = msg + " at byte " + at();
    return true; // the commands before it are kept
  };
  for (;;) {
    skip_separators(s);
    if (s.empty())
      return true;
    const char ch = s.front();
    const bool letter = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
    if (letter) {
      if (std::string_view("MmLlHhVvCcSsQqTtAaZz").find(ch) == std::string_view::npos)
        return malformed(std::string("unknown command '") + ch + "'");
      if (out.empty() && ch != 'M' && ch != 'm')
        return malformed("a path must start with M");
      cmd = ch;
      s.remove_prefix(1);
      if (cmd == 'Z' || cmd == 'z') {
        if (out.size() >= kCanvasMaxCommands) {
          if (why)
            *why = "more than " + std::to_string(kCanvasMaxCommands) + " commands";
          return false;
        }
        CanvasPathSeg z;
        z.op = 'Z';
        out.push_back(z);
        cx = sx;
        cy = sy;
        last = 'Z';
        continue;
      }
    } else if (cmd == 0 || cmd == 'Z' || cmd == 'z') {
      return malformed("a number with no command");
    }
    const bool rel = cmd >= 'a' && cmd <= 'z';
    const char up = rel ? static_cast<char>(cmd - 'a' + 'A') : cmd;
    const double ox = rel ? cx : 0.0, oy = rel ? cy : 0.0;
    double a[7] = {0, 0, 0, 0, 0, 0, 0};
    int need = 2;
    switch (up) {
    case 'H':
    case 'V':
      need = 1;
      break;
    case 'C':
      need = 6;
      break;
    case 'S':
    case 'Q':
      need = 4;
      break;
    case 'A':
      need = 7;
      break;
    default:
      need = 2;
    }
    bool ok = true;
    for (int i = 0; i < need && ok; ++i) {
      if (up == 'A' && (i == 3 || i == 4)) {
        bool f = false;
        ok = take_flag(s, f);
        a[i] = f ? 1.0 : 0.0;
      } else {
        ok = take_number(s, a[i]);
      }
    }
    if (!ok)
      return malformed(std::string("command '") + cmd + "' lacks its numbers");
    if (out.size() >= kCanvasMaxCommands) {
      if (why)
        *why = "more than " + std::to_string(kCanvasMaxCommands) + " commands";
      return false;
    }
    CanvasPathSeg seg;
    switch (up) {
    case 'M':
      seg.op = 'M';
      seg.v[0] = a[0] + ox;
      seg.v[1] = a[1] + oy;
      sx = seg.v[0];
      sy = seg.v[1];
      points += 1;
      cmd = rel ? 'l' : 'L'; // further pairs are lines
      break;
    case 'L':
      seg.op = 'L';
      seg.v[0] = a[0] + ox;
      seg.v[1] = a[1] + oy;
      points += 1;
      break;
    case 'H':
      seg.op = 'L';
      seg.v[0] = a[0] + ox;
      seg.v[1] = cy;
      points += 1;
      break;
    case 'V':
      seg.op = 'L';
      seg.v[0] = cx;
      seg.v[1] = a[0] + oy;
      points += 1;
      break;
    case 'C':
      seg.op = 'C';
      for (int i = 0; i < 6; i += 2) {
        seg.v[i] = a[i] + ox;
        seg.v[i + 1] = a[i + 1] + oy;
      }
      qx = seg.v[2];
      qy = seg.v[3];
      points += 3;
      break;
    case 'S':
      seg.op = 'C';
      seg.v[0] = last == 'C' ? 2.0 * cx - qx : cx;
      seg.v[1] = last == 'C' ? 2.0 * cy - qy : cy;
      seg.v[2] = a[0] + ox;
      seg.v[3] = a[1] + oy;
      seg.v[4] = a[2] + ox;
      seg.v[5] = a[3] + oy;
      qx = seg.v[2];
      qy = seg.v[3];
      points += 3;
      break;
    case 'Q':
      seg.op = 'Q';
      seg.v[0] = a[0] + ox;
      seg.v[1] = a[1] + oy;
      seg.v[2] = a[2] + ox;
      seg.v[3] = a[3] + oy;
      qx = seg.v[0];
      qy = seg.v[1];
      points += 2;
      break;
    case 'T':
      seg.op = 'Q';
      seg.v[0] = last == 'Q' ? 2.0 * cx - qx : cx;
      seg.v[1] = last == 'Q' ? 2.0 * cy - qy : cy;
      seg.v[2] = a[0] + ox;
      seg.v[3] = a[1] + oy;
      qx = seg.v[0];
      qy = seg.v[1];
      points += 2;
      break;
    case 'A':
      seg.op = 'A';
      seg.v[0] = std::abs(a[0]);
      seg.v[1] = std::abs(a[1]);
      seg.v[2] = a[2];
      seg.v[3] = a[3];
      seg.v[4] = a[4];
      seg.v[5] = a[5] + ox;
      seg.v[6] = a[6] + oy;
      points += 1;
      break;
    default:
      break;
    }
    if (points > kCanvasMaxPoints) {
      if (why)
        *why = "more than " + std::to_string(kCanvasMaxPoints) + " points";
      return false;
    }
    out.push_back(seg);
    last = seg.op;
    switch (seg.op) {
    case 'C':
      cx = seg.v[4];
      cy = seg.v[5];
      break;
    case 'Q':
      cx = seg.v[2];
      cy = seg.v[3];
      break;
    case 'A':
      cx = seg.v[5];
      cy = seg.v[6];
      break;
    default:
      cx = seg.v[0];
      cy = seg.v[1];
    }
  }
}

namespace canvas_detail {

// ── flattening ──────────────────────────────────────────────────────────────────────────────────

namespace {

// Builds contours point by point, spending the budget.
struct Builder {
  Budget &budget;
  std::vector<Contour> &out;
  Contour cur;
  bool drew = false; // a drawing command since the subpath began
  bool ok = true;

  bool point(double x, double y) {
    if (!ok)
      return false;
    if (!budget.take(1))
      return ok = false;
    cur.pts.push_back(x);
    cur.pts.push_back(y);
    return true;
  }
  void finish() {
    if (drew && !cur.pts.empty())
      out.push_back(std::move(cur));
    cur = Contour();
    drew = false;
  }
};

} // namespace

bool flatten_path(const std::vector<CanvasPathSeg> &segs, double tol, Budget &budget,
                  std::vector<Contour> &out) {
  if (!(tol > 0.0))
    tol = 0.25;
  Builder b{budget, out, Contour(), false, true};
  double cx = 0, cy = 0, sx = 0, sy = 0;
  const auto begin_if_needed = [&]() {
    if (b.cur.pts.empty())
      b.point(cx, cy);
  };
  for (const CanvasPathSeg &s : segs) {
    if (!b.ok)
      return false;
    switch (s.op) {
    case 'M':
      b.finish();
      cx = sx = s.v[0];
      cy = sy = s.v[1];
      b.point(cx, cy);
      break;
    case 'L':
      begin_if_needed();
      b.drew = true;
      b.point(s.v[0], s.v[1]);
      cx = s.v[0];
      cy = s.v[1];
      break;
    case 'Q': {
      begin_if_needed();
      b.drew = true;
      const double ddx = cx - 2.0 * s.v[0] + s.v[2], ddy = cy - 2.0 * s.v[1] + s.v[3];
      const double m = std::sqrt(ddx * ddx + ddy * ddy);
      const int n = static_cast<int>(
          std::clamp(std::ceil(std::sqrt(0.25 * m / tol)), 1.0, double(kMaxCurveSegments)));
      for (int i = 1; i <= n; ++i) {
        const double t = static_cast<double>(i) / n, u = 1.0 - t;
        if (i == n)
          b.point(s.v[2], s.v[3]);
        else
          b.point(u * u * cx + 2 * u * t * s.v[0] + t * t * s.v[2],
                  u * u * cy + 2 * u * t * s.v[1] + t * t * s.v[3]);
      }
      cx = s.v[2];
      cy = s.v[3];
      break;
    }
    case 'C': {
      begin_if_needed();
      b.drew = true;
      const double d1x = cx - 2.0 * s.v[0] + s.v[2], d1y = cy - 2.0 * s.v[1] + s.v[3];
      const double d2x = s.v[0] - 2.0 * s.v[2] + s.v[4], d2y = s.v[1] - 2.0 * s.v[3] + s.v[5];
      const double m = std::max(std::sqrt(d1x * d1x + d1y * d1y), std::sqrt(d2x * d2x + d2y * d2y));
      const int n = static_cast<int>(
          std::clamp(std::ceil(std::sqrt(0.75 * m / tol)), 1.0, double(kMaxCurveSegments)));
      for (int i = 1; i <= n; ++i) {
        const double t = static_cast<double>(i) / n, u = 1.0 - t;
        if (i == n) {
          b.point(s.v[4], s.v[5]);
        } else {
          const double b0 = u * u * u, b1 = 3 * u * u * t, b2 = 3 * u * t * t, b3 = t * t * t;
          b.point(b0 * cx + b1 * s.v[0] + b2 * s.v[2] + b3 * s.v[4],
                  b0 * cy + b1 * s.v[1] + b2 * s.v[3] + b3 * s.v[5]);
        }
      }
      cx = s.v[4];
      cy = s.v[5];
      break;
    }
    case 'A': {
      begin_if_needed();
      b.drew = true;
      const double x1 = cx, y1 = cy, x2 = s.v[5], y2 = s.v[6];
      double rx = s.v[0], ry = s.v[1];
      if (x1 == x2 && y1 == y2) // no arc at all
        break;
      if (!(rx > 0.0) || !(ry > 0.0)) { // a line
        b.point(x2, y2);
        cx = x2;
        cy = y2;
        break;
      }
      const double phi = s.v[2] * kPi / 180.0;
      const double cp = std::cos(phi), sp = std::sin(phi);
      const double dx2 = (x1 - x2) / 2.0, dy2 = (y1 - y2) / 2.0;
      const double x1p = cp * dx2 + sp * dy2, y1p = -sp * dx2 + cp * dy2;
      const double lambda = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
      if (lambda > 1.0) {
        const double k = std::sqrt(lambda);
        rx *= k;
        ry *= k;
      }
      const double num = rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p;
      const double den = rx * rx * y1p * y1p + ry * ry * x1p * x1p;
      double coef = den > 0.0 ? std::sqrt(std::max(0.0, num / den)) : 0.0;
      if ((s.v[3] != 0.0) == (s.v[4] != 0.0))
        coef = -coef;
      const double cxp = coef * rx * y1p / ry, cyp = -coef * ry * x1p / rx;
      const double ccx = cp * cxp - sp * cyp + (x1 + x2) / 2.0;
      const double ccy = sp * cxp + cp * cyp + (y1 + y2) / 2.0;
      const double ux = (x1p - cxp) / rx, uy = (y1p - cyp) / ry;
      const double vx = (-x1p - cxp) / rx, vy = (-y1p - cyp) / ry;
      const double th1 = std::atan2(uy, ux);
      double dth = angle_between(ux, uy, vx, vy);
      if (s.v[4] == 0.0 && dth > 0.0)
        dth -= 2.0 * kPi;
      else if (s.v[4] != 0.0 && dth < 0.0)
        dth += 2.0 * kPi;
      const int n = arc_segments(std::max(rx, ry), dth, tol);
      for (int i = 1; i <= n; ++i) {
        if (i == n) {
          b.point(x2, y2);
        } else {
          const double t = th1 + dth * i / n;
          const double ct = std::cos(t), st = std::sin(t);
          b.point(ccx + rx * ct * cp - ry * st * sp, ccy + rx * ct * sp + ry * st * cp);
        }
      }
      cx = x2;
      cy = y2;
      break;
    }
    case 'Z':
      begin_if_needed();
      b.drew = true;
      b.cur.closed = true;
      b.finish();
      cx = sx;
      cy = sy;
      break;
    default:
      break;
    }
  }
  if (!b.ok)
    return false;
  b.finish();
  return true;
}

bool flatten_ellipse(double cx, double cy, double rx, double ry, double tol, Budget &budget,
                     Contour &out) {
  out = Contour();
  out.closed = true;
  if (!(rx > 0.0) || !(ry > 0.0))
    return true;
  const int n = std::max(arc_segments(std::max(rx, ry), 2.0 * kPi, tol), 8);
  if (!budget.take(static_cast<std::size_t>(n)))
    return false;
  out.pts.reserve(static_cast<std::size_t>(n) * 2);
  for (int i = 0; i < n; ++i) {
    const double t = 2.0 * kPi * i / n;
    out.pts.push_back(cx + rx * std::cos(t));
    out.pts.push_back(cy + ry * std::sin(t));
  }
  return true;
}

bool flatten_rect(double x, double y, double w, double h, double r, double tol, Budget &budget,
                  Contour &out) {
  out = Contour();
  out.closed = true;
  if (!(w > 0.0) || !(h > 0.0))
    return true;
  r = std::clamp(r, 0.0, std::min(w, h) / 2.0);
  if (!(r > 0.0)) {
    if (!budget.take(4))
      return false;
    out.pts = {x, y, x + w, y, x + w, y + h, x, y + h};
    return true;
  }
  const int q = std::max(arc_segments(r, kPi / 2.0, tol), 2);
  if (!budget.take(static_cast<std::size_t>(4 * (q + 1))))
    return false;
  // Corners' centres, clockwise on screen from the top right; each quarter from its start angle.
  const double ccx[4] = {x + w - r, x + w - r, x + r, x + r};
  const double ccy[4] = {y + r, y + h - r, y + h - r, y + r};
  const double start[4] = {-kPi / 2.0, 0.0, kPi / 2.0, kPi};
  for (int c = 0; c < 4; ++c)
    for (int i = 0; i <= q; ++i) {
      const double t = start[c] + (kPi / 2.0) * i / q;
      out.pts.push_back(ccx[c] + r * std::cos(t));
      out.pts.push_back(ccy[c] + r * std::sin(t));
    }
  return true;
}

// ── dashes ──────────────────────────────────────────────────────────────────────────────────────

bool dash_contours(const std::vector<Contour> &in, const std::vector<double> &dash, Budget &budget,
                   std::vector<Contour> &out) {
  std::vector<double> pat = dash;
  if (pat.size() % 2 == 1)
    pat.insert(pat.end(), dash.begin(), dash.end());
  double period = 0.0;
  for (double v : pat)
    period += v;
  if (pat.empty() || !(period > 0.0)) {
    out = in;
    return true;
  }
  for (const Contour &c : in) {
    const std::size_t n = c.pts.size() / 2;
    if (n < 2)
      continue;
    std::size_t k = 0;    // the pattern's entry
    double left = pat[0]; // what is left of it
    bool on = true;
    Contour piece;
    const auto add = [&](double x, double y) {
      if (!budget.take(1))
        return false;
      piece.pts.push_back(x);
      piece.pts.push_back(y);
      return true;
    };
    if (!add(c.pts[0], c.pts[1]))
      return false;
    const std::size_t m = c.closed ? n : n - 1;
    for (std::size_t i = 0; i < m; ++i) {
      double px = c.pts[2 * i], py = c.pts[2 * i + 1];
      const std::size_t j = (i + 1) % n;
      const double qx = c.pts[2 * j], qy = c.pts[2 * j + 1];
      double seg = std::hypot(qx - px, qy - py);
      while (seg > left) {
        const double u = left / seg;
        px += (qx - px) * u;
        py += (qy - py) * u;
        seg -= left;
        if (on) {
          if (!add(px, py))
            return false;
          if (piece.pts.size() >= 4)
            out.push_back(std::move(piece));
          piece = Contour();
        } else if (!add(px, py)) {
          return false;
        }
        on = !on;
        k = (k + 1) % pat.size();
        left = pat[k];
      }
      left -= seg;
      if (on && !add(qx, qy))
        return false;
    }
    if (on && piece.pts.size() >= 4)
      out.push_back(std::move(piece));
  }
  return true;
}

// ── the stroker ─────────────────────────────────────────────────────────────────────────────────

bool stroke_contours(const std::vector<Contour> &in, double width, CanvasCap cap, CanvasJoin join,
                     double tol, Budget &budget, std::vector<std::vector<double>> &out) {
  const double hw = width / 2.0;
  if (!(hw > 0.0))
    return true;
  const auto spend = [&](const std::vector<double> &poly) { return budget.take(poly.size() / 2); };
  const auto add = [&](std::vector<double> poly) {
    if (!spend(poly))
      return false;
    add_oriented(std::move(poly), out);
    return true;
  };
  for (const Contour &c : in) {
    // Its points with repeats taken out (the closing point too, when closed).
    std::vector<double> p;
    p.reserve(c.pts.size());
    for (std::size_t i = 0; i + 1 < c.pts.size(); i += 2) {
      const std::size_t n = p.size();
      if (n >= 2 && p[n - 2] == c.pts[i] && p[n - 1] == c.pts[i + 1])
        continue;
      p.push_back(c.pts[i]);
      p.push_back(c.pts[i + 1]);
    }
    std::size_t n = p.size() / 2;
    if (c.closed && n >= 2 && p[0] == p[2 * n - 2] && p[1] == p[2 * n - 1]) {
      p.resize(p.size() - 2);
      --n;
    }
    if (n == 0)
      continue;
    if (n == 1) { // a dot: drawn by a round or square cap
      if (cap == CanvasCap::Round) {
        if (!add(circle_polygon(p[0], p[1], hw, tol)))
          return false;
      } else if (cap == CanvasCap::Square) {
        if (!add({p[0] - hw, p[1] - hw, p[0] + hw, p[1] - hw, p[0] + hw, p[1] + hw, p[0] - hw,
                  p[1] + hw}))
          return false;
      }
      continue;
    }
    const bool closed = c.closed && n >= 3;
    const std::size_t m = closed ? n : n - 1;
    // Each segment's direction.
    std::vector<double> ux(m), uy(m);
    for (std::size_t i = 0; i < m; ++i) {
      const std::size_t j = (i + 1) % n;
      const double dx = p[2 * j] - p[2 * i], dy = p[2 * j + 1] - p[2 * i + 1];
      const double len = std::hypot(dx, dy);
      ux[i] = len > 0.0 ? dx / len : 1.0;
      uy[i] = len > 0.0 ? dy / len : 0.0;
    }
    for (std::size_t i = 0; i < m; ++i) {
      const std::size_t j = (i + 1) % n;
      const double nx = -uy[i] * hw, ny = ux[i] * hw;
      if (!add({p[2 * i] + nx, p[2 * i + 1] + ny, p[2 * j] + nx, p[2 * j + 1] + ny, p[2 * j] - nx,
                p[2 * j + 1] - ny, p[2 * i] - nx, p[2 * i + 1] - ny}))
        return false;
    }
    // Joins: between segment a (into the vertex) and segment b (out of it).
    const std::size_t first = closed ? 0 : 1, last = closed ? n : n - 1;
    for (std::size_t v = first; v < last; ++v) {
      const std::size_t a = (v + m - 1) % m, b = v % m;
      const double vx = p[2 * v], vy = p[2 * v + 1];
      const double cross = ux[a] * uy[b] - uy[a] * ux[b];
      const double dot = ux[a] * ux[b] + uy[a] * uy[b];
      if (std::abs(cross) < 1e-12 && dot > 0.0)
        continue; // straight on
      if (join == CanvasJoin::Round) {
        if (!add(circle_polygon(vx, vy, hw, tol)))
          return false;
        continue;
      }
      const double sgn = cross > 0.0 ? -1.0 : 1.0; // the outer side
      const double n1x = -uy[a] * sgn, n1y = ux[a] * sgn;
      const double n2x = -uy[b] * sgn, n2y = ux[b] * sgn;
      const double mx = n1x + n2x, my = n1y + n2y;
      const double ml2 = mx * mx + my * my;
      if (join == CanvasJoin::Miter && ml2 > 0.0 && 2.0 / std::sqrt(ml2) <= 4.0) {
        const double k = 2.0 / ml2 * hw;
        if (!add({vx, vy, vx + n1x * hw, vy + n1y * hw, vx + mx * k, vy + my * k, vx + n2x * hw,
                  vy + n2y * hw}))
          return false;
      } else if (!add({vx, vy, vx + n1x * hw, vy + n1y * hw, vx + n2x * hw, vy + n2y * hw})) {
        return false;
      }
    }
    if (!closed && cap != CanvasCap::Butt) {
      for (int end = 0; end < 2; ++end) {
        const std::size_t v = end == 0 ? 0 : n - 1;
        const std::size_t sgi = end == 0 ? 0 : m - 1;
        const double dx = end == 0 ? -ux[sgi] : ux[sgi], dy = end == 0 ? -uy[sgi] : uy[sgi];
        const double vx = p[2 * v], vy = p[2 * v + 1];
        if (cap == CanvasCap::Round) {
          if (!add(circle_polygon(vx, vy, hw, tol)))
            return false;
        } else {
          const double nx = -dy * hw, ny = dx * hw, ex = dx * hw, ey = dy * hw;
          if (!add({vx + nx, vy + ny, vx + nx + ex, vy + ny + ey, vx - nx + ex, vy - ny + ey,
                    vx - nx, vy - ny}))
            return false;
        }
      }
    }
  }
  return true;
}

// ── the fill sweep ──────────────────────────────────────────────────────────────────────────────

namespace {

struct Edge {
  double x0, y0, x1, y1;
  int w; // +1 going down the screen, -1 going up
  double x_at(double y) const {
    if (y <= y0)
      return x0;
    if (y >= y1)
      return x1;
    return x0 + (y - y0) * (x1 - x0) / (y1 - y0);
  }
};

bool inside(int winding, CanvasRule rule) {
  return rule == CanvasRule::NonZero ? winding != 0 : (winding & 1) != 0;
}

// The trapezoids of one slab in which no two edges cross: in order of x across its middle.
void emit_slab(const std::vector<const Edge *> &act, double ya, double yb, CanvasRule rule,
               std::vector<const Edge *> &tmp, std::vector<Trapezoid> &out) {
  const double ym = 0.5 * (ya + yb);
  tmp = act;
  std::sort(tmp.begin(), tmp.end(), [&](const Edge *a, const Edge *b) {
    const double xa = a->x_at(ym), xb = b->x_at(ym);
    if (xa != xb)
      return xa < xb;
    return a < b;
  });
  int winding = 0;
  const Edge *left = nullptr;
  for (const Edge *e : tmp) {
    const bool was = inside(winding, rule);
    winding += e->w;
    const bool now = inside(winding, rule);
    if (!was && now) {
      left = e;
    } else if (was && !now && left) {
      Trapezoid t{left->x_at(ya), e->x_at(ya), ya, left->x_at(yb), e->x_at(yb), yb};
      if (t.x0r - t.x0l > 0.0 || t.x1r - t.x1l > 0.0)
        out.push_back(t);
      left = nullptr;
    }
  }
}

} // namespace

bool sweep_fill(const std::vector<std::vector<double>> &outlines, CanvasRule rule,
                std::size_t &work, std::vector<Trapezoid> &out) {
  std::vector<Edge> edges;
  for (const std::vector<double> &o : outlines) {
    const std::size_t n = o.size() / 2;
    for (std::size_t i = 0; i < n; ++i) {
      const std::size_t j = (i + 1) % n;
      const double ax = o[2 * i], ay = o[2 * i + 1], bx = o[2 * j], by = o[2 * j + 1];
      if (!std::isfinite(ax) || !std::isfinite(ay) || !std::isfinite(bx) || !std::isfinite(by))
        continue;
      if (ay == by)
        continue;
      if (ay < by)
        edges.push_back({ax, ay, bx, by, 1});
      else
        edges.push_back({bx, by, ax, ay, -1});
    }
  }
  if (edges.empty())
    return true;
  if (work < edges.size())
    return false;
  work -= edges.size();
  std::sort(edges.begin(), edges.end(),
            [](const Edge &a, const Edge &b) { return a.y0 != b.y0 ? a.y0 < b.y0 : a.x0 < b.x0; });
  std::vector<double> ys;
  ys.reserve(edges.size() * 2);
  for (const Edge &e : edges) {
    ys.push_back(e.y0);
    ys.push_back(e.y1);
  }
  std::sort(ys.begin(), ys.end());
  ys.erase(std::unique(ys.begin(), ys.end()), ys.end());

  std::vector<const Edge *> act, tmp;
  std::vector<double> cuts;
  std::size_t next = 0;
  for (std::size_t k = 0; k + 1 < ys.size(); ++k) {
    const double ya = ys[k], yb = ys[k + 1];
    act.erase(std::remove_if(act.begin(), act.end(), [&](const Edge *e) { return e->y1 <= ya; }),
              act.end());
    while (next < edges.size() && edges[next].y0 <= ya)
      act.push_back(&edges[next++]);
    if (act.empty())
      continue;
    const std::size_t k2 = act.size();
    if (work < k2)
      return false;
    work -= k2;
    // Where edges cross inside the slab: order them across its top, and every pair whose order
    // across its bottom is the other way crosses once.
    std::sort(act.begin(), act.end(), [&](const Edge *a, const Edge *b) {
      const double xa = a->x_at(ya), xb = b->x_at(ya);
      if (xa != xb)
        return xa < xb;
      return a->x_at(yb) < b->x_at(yb);
    });
    bool crossed = false;
    for (std::size_t i = 1; i < k2 && !crossed; ++i)
      crossed = act[i - 1]->x_at(yb) > act[i]->x_at(yb);
    if (!crossed) {
      emit_slab(act, ya, yb, rule, tmp, out);
      continue;
    }
    cuts.clear();
    const double span = yb - ya;
    for (std::size_t i = 0; i < k2; ++i) {
      if (work < k2)
        return false;
      work -= k2;
      const double ai = act[i]->x_at(ya), bi = act[i]->x_at(yb);
      for (std::size_t j = i + 1; j < k2; ++j) {
        const double aj = act[j]->x_at(ya), bj = act[j]->x_at(yb);
        if (!(bi > bj))
          continue;
        const double den = (bi - ai) - (bj - aj);
        if (!(den > 0.0))
          continue;
        const double t = (aj - ai) / den;
        if (t > 0.0 && t < 1.0) {
          if (cuts.size() >= kMaxCutsPerSlab)
            return false;
          cuts.push_back(ya + span * t);
        }
      }
    }
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
    double y = ya;
    for (std::size_t c = 0; c <= cuts.size(); ++c) {
      const double y2 = c < cuts.size() ? cuts[c] : yb;
      if (!(y2 > y))
        continue;
      if (work < k2)
        return false;
      work -= k2;
      emit_slab(act, y, y2, rule, tmp, out);
      y = y2;
    }
  }
  return true;
}

} // namespace canvas_detail
} // namespace ariadne
} // namespace cvc

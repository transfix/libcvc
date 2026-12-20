// A canvas's shape model (docs/roadmap/ARIADNE_CANVAS.md, CV1): colours and gradients, transforms
// and the view, a shape read from its leaves (from the state tree or anywhere), the list's order
// and groups, each shape's geometry, and hit testing. No widget and no state of its own: the
// caller (CV2's canvas_emit) keeps what build_canvas returns, per drawn canvas, on the Runtime.
#include "canvas_internal.h"

#include <algorithm>
#include <cmath>
#include <cvc/ariadne/canvas.h>
#include <cvc/ariadne/color_value.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <exception>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace cvc {
namespace ariadne {

using namespace canvas_detail;

namespace {

constexpr double kPi = 3.14159265358979323846;
// What the fill sweep of one canvas may spend (edges visited a slab, pairs compared).
constexpr std::size_t kSweepWork = std::size_t(1) << 25;

std::string_view trim(std::string_view s) {
  while (!s.empty() &&
         (s.front() == ' ' || s.front() == '\t' || s.front() == '\n' || s.front() == '\r'))
    s.remove_prefix(1);
  while (!s.empty() &&
         (s.back() == ' ' || s.back() == '\t' || s.back() == '\n' || s.back() == '\r'))
    s.remove_suffix(1);
  return s;
}

bool lower_eq(std::string_view a, std::string_view b) {
  if (a.size() != b.size())
    return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    char c = a[i];
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c - 'A' + 'a');
    if (c != b[i])
      return false;
  }
  return true;
}

// A value as a warning quotes it: at most 40 bytes.
std::string quote_value(std::string_view v) {
  if (v.size() <= 40)
    return "'" + std::string(v) + "'";
  return "'" + std::string(v.substr(0, 37)) + "...'";
}

bool in_range(double v) { return std::isfinite(v) && std::abs(v) <= kCanvasMaxNumber; }

int hex_digit(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

// Splits at commas that are not inside brackets or parentheses.
std::vector<std::string_view> split_top(std::string_view s) {
  std::vector<std::string_view> out;
  int depth = 0;
  std::size_t start = 0;
  for (std::size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (c == '(' || c == '[')
      ++depth;
    else if ((c == ')' || c == ']') && depth > 0)
      --depth;
    else if (c == ',' && depth == 0) {
      out.push_back(s.substr(start, i - start));
      start = i + 1;
    }
  }
  out.push_back(s.substr(start));
  return out;
}

// Whole-number names sort as numbers, before every other name; others by their bytes.
bool whole_number_name(const std::string &n) {
  if (n.empty())
    return false;
  for (char c : n)
    if (c < '0' || c > '9')
      return false;
  return true;
}
bool name_before(const std::string &a, const std::string &b) {
  const bool na = whole_number_name(a), nb = whole_number_name(b);
  if (na != nb)
    return na;
  if (na) {
    std::string_view x = a, y = b;
    while (x.size() > 1 && x.front() == '0')
      x.remove_prefix(1);
    while (y.size() > 1 && y.front() == '0')
      y.remove_prefix(1);
    if (x.size() != y.size())
      return x.size() < y.size();
    if (x != y)
      return x < y;
  }
  return a < b;
}

} // namespace

// ── colours ─────────────────────────────────────────────────────────────────────────────────────

std::uint32_t canvas_pack(const CanvasColor &c) {
  const auto ch = [](float v) {
    if (!(v > 0.0f))
      return 0u;
    if (v >= 1.0f)
      return 255u;
    return static_cast<unsigned>(v * 255.0f + 0.5f);
  };
  return ch(c.r) | (ch(c.g) << 8) | (ch(c.b) << 16) | (ch(c.a) << 24);
}

bool parse_canvas_color(std::string_view s, CanvasColor &out) {
  s = trim(s);
  if (s.size() == 9 && s.front() == '#') { // #rrggbbaa
    float ch[4];
    for (int i = 0; i < 4; ++i) {
      const int hi = hex_digit(s[1 + 2 * i]), lo = hex_digit(s[2 + 2 * i]);
      if (hi < 0 || lo < 0)
        return false;
      ch[i] = static_cast<float>(hi * 16 + lo) / 255.0f;
    }
    out = {ch[0], ch[1], ch[2], ch[3]};
    return true;
  }
  std::vector<double> v;
  if (!s.empty() && s.front() != '#' && (s.front() < 'a' || s.front() > 'z') &&
      number_list(s, v, 4) && v.size() == 4) { // r,g,b,a
    for (double x : v)
      if (!std::isfinite(x))
        return false;
    const auto c01 = [](double x) { return static_cast<float>(std::clamp(x, 0.0, 1.0)); };
    out = {c01(v[0]), c01(v[1]), c01(v[2]), c01(v[3])};
    return true;
  }
  float rgb[3];
  if (!parse_color_text(s, rgb))
    return false;
  out = {rgb[0], rgb[1], rgb[2], 1.0f};
  return true;
}

bool parse_canvas_gradient(std::string_view s, CanvasGradient &out, std::string *why) {
  const auto fail = [&](const std::string &m) {
    if (why)
      *why = m;
    return false;
  };
  s = trim(s);
  constexpr std::string_view kHead = "linear-gradient(";
  if (s.size() < kHead.size() + 1 || !lower_eq(s.substr(0, kHead.size()), kHead) || s.back() != ')')
    return fail("not linear-gradient(...)");
  std::string_view body = s.substr(kHead.size(), s.size() - kHead.size() - 1);
  std::vector<std::string_view> parts = split_top(body);
  CanvasGradient g;
  std::size_t first = 0;
  if (!parts.empty()) {
    std::string_view a = trim(parts[0]);
    if (a.size() > 3 && lower_eq(a.substr(a.size() - 3), "deg")) {
      double deg = 0.0;
      if (!whole_number(a.substr(0, a.size() - 3), deg) || !in_range(deg))
        return fail("its angle " + quote_value(a) + " is not a number of degrees");
      g.angle = static_cast<float>(deg);
      first = 1;
    }
  }
  if (parts.size() - first > kCanvasMaxStops)
    return fail("more than " + std::to_string(kCanvasMaxStops) + " colours");
  if (parts.size() - first < 2)
    return fail("fewer than two colours");
  std::vector<float> at;
  for (std::size_t i = first; i < parts.size(); ++i) {
    std::string_view p = trim(parts[i]);
    float place = -1.0f;
    const std::size_t sp = p.find_last_of(" \t");
    if (sp != std::string_view::npos && p.back() == '%') {
      double pct = 0.0;
      if (!whole_number(p.substr(sp + 1, p.size() - sp - 2), pct) || !in_range(pct))
        return fail("the place " + quote_value(p.substr(sp + 1)) + " is not a percentage");
      place = static_cast<float>(std::clamp(pct / 100.0, 0.0, 1.0));
      p = trim(p.substr(0, sp));
    }
    CanvasColor c;
    if (!parse_canvas_color(p, c))
      return fail(quote_value(p) + " is not a colour");
    g.colors.push_back(c);
    at.push_back(place);
  }
  // Places as CSS resolves them (main_window.cpp's gradient_stops).
  const std::size_t n = at.size();
  if (at.front() < 0.0f)
    at.front() = 0.0f;
  if (at.back() < 0.0f)
    at.back() = 1.0f;
  float hi = at.front();
  for (float &a : at)
    if (a >= 0.0f) {
      a = std::max(a, hi);
      hi = a;
    }
  for (std::size_t i = 1; i < n;) {
    if (at[i] >= 0.0f) {
      ++i;
      continue;
    }
    std::size_t j = i;
    while (at[j] < 0.0f)
      ++j;
    const float a = at[i - 1], b = at[j];
    for (std::size_t k = i; k < j; ++k)
      at[k] = a + (b - a) * static_cast<float>(k - i + 1) / static_cast<float>(j - i + 1);
    i = j + 1;
  }
  g.at = std::move(at);
  out = std::move(g);
  return true;
}

CanvasColor canvas_gradient_color(const CanvasGradient &g, float t) {
  if (g.colors.empty())
    return {};
  if (!(t > g.at.front()))
    return g.colors.front();
  if (t >= g.at.back())
    return g.colors.back();
  for (std::size_t i = 1; i < g.at.size(); ++i)
    if (t <= g.at[i]) {
      const float span = g.at[i] - g.at[i - 1];
      const float u = span > 0.0f ? (t - g.at[i - 1]) / span : 1.0f;
      const CanvasColor &a = g.colors[i - 1], &b = g.colors[i];
      return {a.r + (b.r - a.r) * u, a.g + (b.g - a.g) * u, a.b + (b.b - a.b) * u,
              a.a + (b.a - a.a) * u};
    }
  return g.colors.back();
}

// ── transforms and the view ─────────────────────────────────────────────────────────────────────

CanvasAffine CanvasAffine::then(const CanvasAffine &n) const {
  CanvasAffine r;
  r.a = n.a * a + n.c * b;
  r.b = n.b * a + n.d * b;
  r.c = n.a * c + n.c * d;
  r.d = n.b * c + n.d * d;
  r.e = n.a * e + n.c * f + n.e;
  r.f = n.b * e + n.d * f + n.f;
  return r;
}

bool CanvasAffine::invert(CanvasAffine &out) const {
  const double det = a * d - b * c;
  if (!std::isfinite(det) || std::abs(det) < 1e-300)
    return false;
  CanvasAffine r;
  r.a = d / det;
  r.b = -b / det;
  r.c = -c / det;
  r.d = a / det;
  r.e = (c * f - d * e) / det;
  r.f = (b * e - a * f) / det;
  if (!std::isfinite(r.a) || !std::isfinite(r.b) || !std::isfinite(r.c) || !std::isfinite(r.d) ||
      !std::isfinite(r.e) || !std::isfinite(r.f))
    return false;
  out = r;
  return true;
}

double CanvasAffine::max_scale() const {
  const double t = a * a + b * b + c * c + d * d;
  const double det = a * d - b * c;
  const double disc = std::max(0.0, t * t - 4.0 * det * det);
  return std::sqrt(std::max(0.0, (t + std::sqrt(disc)) / 2.0));
}

bool parse_canvas_fit(std::string_view s, CanvasFit &out) {
  s = trim(s);
  if (lower_eq(s, "contain"))
    out = CanvasFit::Contain;
  else if (lower_eq(s, "cover"))
    out = CanvasFit::Cover;
  else if (lower_eq(s, "fill"))
    out = CanvasFit::Fill;
  else
    return false;
  return true;
}

bool parse_canvas_view(std::string_view s, CanvasView &out) {
  std::vector<double> v;
  if (!number_list(s, v, 4) || v.size() != 4)
    return false;
  for (double x : v)
    if (!in_range(x))
      return false;
  if (!(v[2] > 0.0) || !(v[3] > 0.0))
    return false;
  out = {v[0], v[1], v[2], v[3]};
  return true;
}

CanvasAffine canvas_view_map(double box_w, double box_h, const CanvasView &view, CanvasFit fit,
                             bool y_up) {
  CanvasAffine m;
  if (!(view.w > 0.0) || !(view.h > 0.0) || !(box_w > 0.0) || !(box_h > 0.0))
    return m;
  double sx = box_w / view.w, sy = box_h / view.h;
  if (fit == CanvasFit::Contain)
    sx = sy = std::min(sx, sy);
  else if (fit == CanvasFit::Cover)
    sx = sy = std::max(sx, sy);
  const double ox = (box_w - view.w * sx) / 2.0, oy = (box_h - view.h * sy) / 2.0;
  m.a = sx;
  m.e = ox - view.x * sx;
  if (y_up) {
    m.d = -sy;
    m.f = oy + (view.y + view.h) * sy;
  } else {
    m.d = sy;
    m.f = oy - view.y * sy;
  }
  return m;
}

// ── a shape from its leaves ─────────────────────────────────────────────────────────────────────

namespace {

// The leaves a shape's reader knows; read_canvas_shape reads only these.
constexpr std::string_view kKnownLeaves[] = {
    "kind",      "x",        "y",      "w",       "h",      "r",      "cx",      "cy",    "rx",
    "ry",        "x1",       "y1",     "x2",      "y2",     "points", "d",       "text",  "size",
    "anchor",    "baseline", "src",    "fit",     "auth",   "fill",   "stroke",  "width", "dash",
    "cap",       "join",     "rule",   "opacity", "parent", "z",      "visible", "hit",   "tip",
    "translate", "rotate",   "origin", "scale",   "matrix"};

bool parse_kind(std::string_view s, CanvasKind &k) {
  static constexpr std::pair<std::string_view, CanvasKind> kKinds[] = {
      {"rect", CanvasKind::Rect},         {"circle", CanvasKind::Circle},
      {"ellipse", CanvasKind::Ellipse},   {"line", CanvasKind::Line},
      {"polyline", CanvasKind::Polyline}, {"polygon", CanvasKind::Polygon},
      {"path", CanvasKind::Path},         {"text", CanvasKind::Text},
      {"image", CanvasKind::Image},       {"group", CanvasKind::Group}};
  s = trim(s);
  for (const auto &[n, v] : kKinds)
    if (lower_eq(s, n)) {
      k = v;
      return true;
    }
  return false;
}

// Reads one shape's leaves.
class ShapeReader {
public:
  ShapeReader(const std::string &name, const CanvasLeaves &leaves, std::vector<std::string> &warns)
      : leaves_(leaves), warns_(warns) {
    s_.name = name;
  }

  CanvasShape run();

private:
  const std::string *leaf(std::string_view k) const {
    const std::string *v = nullptr;
    for (const auto &[n, t] : leaves_)
      if (n == k)
        v = &t; // the last one wins
    return v;
  }
  // The shape is left out.
  CanvasShape out(const std::string &why) {
    warns_.push_back("canvas: shape '" + s_.name + "' left out: " + why);
    s_.ok = false;
    return s_;
  }
  // A style leaf that does not parse keeps its default.
  void bad(std::string_view k, std::string_view v, const char *what) {
    warns_.push_back("canvas: shape '" + s_.name + "': " + std::string(k) + " " + quote_value(v) +
                     " is not " + what + "; taking the default");
  }
  // A geometry number: false (and the reason in why_) when present and not a number in range.
  bool geo(std::string_view k, double &v) {
    const std::string *t = leaf(k);
    if (!t || trim(*t).empty())
      return true;
    double x = 0.0;
    if (!whole_number(*t, x)) {
      why_ = std::string(k) + " " + quote_value(*t) + " is not a number";
      return false;
    }
    if (!in_range(x)) {
      why_ = std::string(k) + " " + quote_value(*t) + " is past 1e9";
      return false;
    }
    v = x;
    return true;
  }
  bool geo_nonneg(std::string_view k, double &v) {
    if (!geo(k, v))
      return false;
    if (v < 0.0) {
      why_ = std::string(k) + " is negative";
      return false;
    }
    return true;
  }
  // A transform leaf: n numbers (or between lo and hi of them).
  bool numbers(std::string_view k, std::vector<double> &v, std::size_t lo, std::size_t hi) {
    v.clear();
    const std::string *t = leaf(k);
    if (!t || trim(*t).empty())
      return true;
    if (!number_list(*t, v, hi) || v.size() < lo) {
      why_ = std::string(k) + " " + quote_value(*t) + " is not " + std::to_string(lo) +
             (lo == hi ? "" : " to " + std::to_string(hi)) + " numbers";
      v.clear();
      return false;
    }
    for (double x : v)
      if (!in_range(x)) {
        why_ = std::string(k) + " " + quote_value(*t) + " has a number past 1e9";
        v.clear();
        return false;
      }
    return true;
  }
  void style();
  bool transform();

  const CanvasLeaves &leaves_;
  std::vector<std::string> &warns_;
  CanvasShape s_;
  std::string why_;
};

void ShapeReader::style() {
  if (const std::string *t = leaf("fill")) {
    const std::string_view v = trim(*t);
    if (v.empty()) {
    } else if (lower_eq(v, "none")) {
      s_.fill_given = true;
      s_.fill.kind = CanvasPaint::Kind::None;
    } else if (v.size() > 16 && lower_eq(v.substr(0, 16), "linear-gradient(")) {
      std::string why;
      if (parse_canvas_gradient(v, s_.fill.gradient, &why)) {
        s_.fill_given = true;
        s_.fill.kind = CanvasPaint::Kind::Gradient;
      } else {
        warns_.push_back("canvas: shape '" + s_.name + "': fill " + quote_value(v) + ": " + why +
                         "; taking the default");
      }
    } else if (parse_canvas_color(v, s_.fill.color)) {
      s_.fill_given = true;
      s_.fill.kind = CanvasPaint::Kind::Color;
    } else {
      bad("fill", v, "a colour, none or a linear-gradient");
    }
  }
  if (const std::string *t = leaf("stroke")) {
    const std::string_view v = trim(*t);
    if (v.empty()) {
    } else if (lower_eq(v, "none")) {
      s_.stroke_given = true;
      s_.stroke.kind = CanvasPaint::Kind::None;
    } else if (parse_canvas_color(v, s_.stroke.color)) {
      s_.stroke_given = true;
      s_.stroke.kind = CanvasPaint::Kind::Color;
    } else {
      bad("stroke", v, "a colour or none");
    }
  }
  const auto number = [&](std::string_view k, double lo, double &v) {
    const std::string *t = leaf(k);
    if (!t || trim(*t).empty())
      return;
    double x = 0.0;
    if (whole_number(*t, x) && in_range(x) && x >= lo)
      v = x;
    else
      bad(k, *t, "a number in range");
  };
  number("width", 0.0, s_.width);
  number("z", -kCanvasMaxNumber, s_.z);
  {
    double o = s_.opacity;
    number("opacity", -kCanvasMaxNumber, o);
    s_.opacity = static_cast<float>(std::clamp(o, 0.0, 1.0));
  }
  if (const std::string *t = leaf("dash")) {
    const std::string_view v = trim(*t);
    std::vector<double> d;
    double sum = 0.0;
    bool ok = !v.empty() && !lower_eq(v, "none") && number_list(v, d, 64);
    for (double x : d) {
      ok = ok && in_range(x) && x >= 0.0;
      sum += x;
    }
    if (ok && sum > 0.0)
      s_.dash = std::move(d);
    else if (!v.empty() && !lower_eq(v, "none"))
      bad("dash", v, "lengths, none negative, not all 0");
  }
  const auto choice = [&](std::string_view k, auto &field, auto table) {
    const std::string *t = leaf(k);
    if (!t || trim(*t).empty())
      return;
    for (const auto &[n, val] : table)
      if (lower_eq(trim(*t), n)) {
        field = val;
        return;
      }
    bad(k, *t, "one of its names");
  };
  using P = std::string_view;
  choice("cap", s_.cap,
         std::initializer_list<std::pair<P, CanvasCap>>{{"butt", CanvasCap::Butt},
                                                        {"round", CanvasCap::Round},
                                                        {"square", CanvasCap::Square}});
  choice("join", s_.join,
         std::initializer_list<std::pair<P, CanvasJoin>>{{"miter", CanvasJoin::Miter},
                                                         {"round", CanvasJoin::Round},
                                                         {"bevel", CanvasJoin::Bevel}});
  choice("rule", s_.rule,
         std::initializer_list<std::pair<P, CanvasRule>>{{"nonzero", CanvasRule::NonZero},
                                                         {"evenodd", CanvasRule::EvenOdd}});
  choice("anchor", s_.anchor,
         std::initializer_list<std::pair<P, CanvasAnchor>>{{"start", CanvasAnchor::Start},
                                                           {"middle", CanvasAnchor::Middle},
                                                           {"end", CanvasAnchor::End}});
  choice("baseline", s_.baseline,
         std::initializer_list<std::pair<P, CanvasBaseline>>{{"top", CanvasBaseline::Top},
                                                             {"middle", CanvasBaseline::Middle},
                                                             {"bottom", CanvasBaseline::Bottom}});
  choice("fit", s_.fit,
         std::initializer_list<std::pair<P, CanvasFit>>{{"contain", CanvasFit::Contain},
                                                        {"cover", CanvasFit::Cover},
                                                        {"fill", CanvasFit::Fill}});
  if (s_.kind == CanvasKind::Group)
    choice("hit", s_.hit,
           std::initializer_list<std::pair<P, CanvasHitMode>>{{"auto", CanvasHitMode::Auto},
                                                              {"box", CanvasHitMode::Box},
                                                              {"none", CanvasHitMode::None},
                                                              {"whole", CanvasHitMode::Whole}});
  else
    choice("hit", s_.hit,
           std::initializer_list<std::pair<P, CanvasHitMode>>{{"auto", CanvasHitMode::Auto},
                                                              {"box", CanvasHitMode::Box},
                                                              {"none", CanvasHitMode::None}});
  if (const std::string *t = leaf("visible")) {
    const std::string_view v = trim(*t);
    if (v.empty() || v == "1" || lower_eq(v, "true") || lower_eq(v, "yes") || lower_eq(v, "on"))
      s_.visible = true;
    else if (v == "0" || lower_eq(v, "false") || lower_eq(v, "no") || lower_eq(v, "off"))
      s_.visible = false;
    else
      bad("visible", v, "a flag");
  }
  if (const std::string *t = leaf("size")) {
    double x = 0.0;
    if (!trim(*t).empty()) {
      if (whole_number(*t, x) && in_range(x) && x > 0.0)
        s_.size = static_cast<float>(x);
      else
        bad("size", *t, "a size in px");
    }
  }
  if (const std::string *t = leaf("parent"))
    s_.parent = std::string(trim(*t));
  if (const std::string *t = leaf("tip"))
    s_.tip = *t;
  if (const std::string *t = leaf("src"))
    s_.src = std::string(trim(*t));
  if (const std::string *t = leaf("auth"))
    s_.auth = std::string(trim(*t));
}

bool ShapeReader::transform() {
  std::vector<double> m, sc, rot, org, tr;
  if (!numbers("matrix", m, 6, 6) || !numbers("scale", sc, 1, 2) || !numbers("rotate", rot, 1, 1) ||
      !numbers("origin", org, 2, 2) || !numbers("translate", tr, 2, 2))
    return false;
  CanvasAffine t;
  if (!m.empty())
    t = {m[0], m[1], m[2], m[3], m[4], m[5]};
  const double ox = org.empty() ? 0.0 : org[0], oy = org.empty() ? 0.0 : org[1];
  if (!sc.empty() || !rot.empty()) {
    t = t.then({1, 0, 0, 1, -ox, -oy});
    if (!sc.empty())
      t = t.then({sc[0], 0, 0, sc.size() > 1 ? sc[1] : sc[0], 0, 0});
    if (!rot.empty()) {
      const double a = rot[0] * kPi / 180.0;
      const double c = std::cos(a), s = std::sin(a);
      t = t.then({c, s, -s, c, 0, 0});
    }
    t = t.then({1, 0, 0, 1, ox, oy});
  }
  if (!tr.empty())
    t = t.then({1, 0, 0, 1, tr[0], tr[1]});
  s_.transform = t;
  return true;
}

CanvasShape ShapeReader::run() {
  const std::string *kind = leaf("kind");
  if (!kind || trim(*kind).empty())
    return out("it has no kind");
  if (!parse_kind(*kind, s_.kind))
    return out("kind " + quote_value(*kind) + " is not a shape's kind");
  bool g = true;
  switch (s_.kind) {
  case CanvasKind::Rect:
    g = geo("x", s_.x) && geo("y", s_.y) && geo_nonneg("w", s_.w) && geo_nonneg("h", s_.h) &&
        geo_nonneg("r", s_.r);
    break;
  case CanvasKind::Circle:
    g = geo("cx", s_.cx) && geo("cy", s_.cy) && geo_nonneg("r", s_.r);
    break;
  case CanvasKind::Ellipse:
    g = geo("cx", s_.cx) && geo("cy", s_.cy) && geo_nonneg("rx", s_.rx) && geo_nonneg("ry", s_.ry);
    break;
  case CanvasKind::Line:
    g = geo("x1", s_.x1) && geo("y1", s_.y1) && geo("x2", s_.x2) && geo("y2", s_.y2);
    break;
  case CanvasKind::Polyline:
  case CanvasKind::Polygon: {
    const std::string *t = leaf("points");
    if (t && !trim(*t).empty()) {
      bool over = false;
      if (!number_list(*t, s_.points, 2 * kCanvasMaxPoints + 1, &over)) {
        if (over)
          return out("points has more than " + std::to_string(kCanvasMaxPoints) + " points");
        return out("points " + quote_value(*t) + " is not a list of numbers");
      }
      if (s_.points.size() > 2 * kCanvasMaxPoints)
        return out("points has more than " + std::to_string(kCanvasMaxPoints) + " points");
      if (s_.points.size() % 2 == 1)
        s_.points.pop_back(); // SVG ignores an odd one out
      for (double v : s_.points)
        if (!in_range(v))
          return out("points has a number past 1e9");
    }
    break;
  }
  case CanvasKind::Path: {
    const std::string *t = leaf("d");
    if (t && !trim(*t).empty()) {
      std::string why;
      if (!parse_canvas_path(*t, s_.path, &why))
        return out("d has " + why);
      if (!why.empty())
        warns_.push_back("canvas: shape '" + s_.name + "': d stops at its " + why);
      for (const CanvasPathSeg &sg : s_.path)
        for (double v : sg.v)
          if (!in_range(v))
            return out("d has a number past 1e9");
    }
    break;
  }
  case CanvasKind::Text: {
    g = geo("x", s_.x) && geo("y", s_.y);
    if (const std::string *t = leaf("text")) {
      if (t->size() > kCanvasMaxText)
        return out("its text is longer than " + std::to_string(kCanvasMaxText) + " bytes");
      s_.text = *t;
    }
    break;
  }
  case CanvasKind::Image:
    g = geo("x", s_.x) && geo("y", s_.y) && geo_nonneg("w", s_.w) && geo_nonneg("h", s_.h);
    break;
  case CanvasKind::Group:
    break;
  }
  if (!g)
    return out(why_);
  if (!transform())
    return out(why_);
  style();
  s_.ok = true;
  return s_;
}

} // namespace

CanvasShape parse_canvas_shape(const std::string &name, const CanvasLeaves &leaves,
                               std::vector<std::string> &warns) {
  return ShapeReader(name, leaves, warns).run();
}

// ── from the state tree ─────────────────────────────────────────────────────────────────────────

namespace {

// Finds `rel` under `from` through links, noting when a hop was a link.
state *find_through(state *from, const std::string &rel, bool *live,
                    std::vector<state::state_ptr> &pins) {
  if (!from)
    return nullptr;
  pins.clear();
  try {
    state::state_ptr n = from->findThroughLinksShared(rel, &pins);
    if (live)
      for (const state::state_ptr &p : pins)
        if (p && p->isLink()) {
          *live = true;
          break;
        }
    return n.get(); // the tree owns it; nothing is removed while it is read
  } catch (const std::exception &) {
    return nullptr;
  }
}

} // namespace

CanvasShape read_canvas_shape(state &shapes, const std::string &name,
                              std::vector<std::string> &warns, bool *live) {
  std::vector<state::state_ptr> pins, leaf_pins;
  state *node = find_through(&shapes, name, live, pins);
  CanvasLeaves leaves;
  if (node) {
    for (std::string_view k : kKnownLeaves) {
      state *n = find_through(node, std::string(k), live, leaf_pins);
      if (n) {
        try {
          leaves.emplace_back(std::string(k), n->value());
        } catch (const std::exception &) {
        }
      }
    }
  }
  return parse_canvas_shape(name, leaves, warns);
}

std::vector<CanvasShape> read_canvas(app &ctx, const std::string &bind,
                                     std::vector<std::string> &warns, bool *live) {
  std::vector<CanvasShape> out;
  std::vector<state::state_ptr> pins;
  const std::string path = bind.empty() ? std::string("shapes") : bind + ".shapes";
  state *shapes = find_through(&state::instance(ctx), path, live, pins);
  if (!shapes)
    return out;
  std::vector<std::string> names;
  try {
    names = shapes->childNames();
  } catch (const std::exception &) {
    return out;
  }
  if (names.size() > kCanvasMaxShapes) {
    warns.push_back("canvas: '" + bind + "' has " + std::to_string(names.size()) +
                    " shapes; past " + std::to_string(kCanvasMaxShapes) + " the rest are left out");
    names.resize(kCanvasMaxShapes);
  }
  out.reserve(names.size());
  for (const std::string &n : names)
    out.push_back(read_canvas_shape(*shapes, n, warns, live));
  return out;
}

// ── geometry ────────────────────────────────────────────────────────────────────────────────────

std::array<float, 2> canvas_measure_default(const std::string &text, float size_px) {
  std::size_t n = 0;
  for (unsigned char c : text)
    if ((c & 0xC0) != 0x80)
      ++n;
  return {0.6f * size_px * static_cast<float>(n), 1.2f * size_px};
}

CanvasImage canvas_image_placed(const CanvasImage &im, int img_w, int img_h) {
  CanvasImage r = im;
  if (im.fit == CanvasFit::Fill || img_w <= 0 || img_h <= 0)
    return r;
  const double ux = im.quad[2] - im.quad[0], uy = im.quad[3] - im.quad[1];
  const double vx = im.quad[6] - im.quad[0], vy = im.quad[7] - im.quad[1];
  const double bw = std::hypot(ux, uy), bh = std::hypot(vx, vy);
  if (!(bw > 0.0) || !(bh > 0.0))
    return r;
  const double sw = bw / img_w, sh = bh / img_h;
  if (im.fit == CanvasFit::Contain) {
    const double s = std::min(sw, sh);
    const double fw = img_w * s / bw, fh = img_h * s / bh; // shares of the box
    const double u0 = (1.0 - fw) / 2.0, v0 = (1.0 - fh) / 2.0;
    const double us[4] = {u0, u0 + fw, u0 + fw, u0}, vs[4] = {v0, v0, v0 + fh, v0 + fh};
    for (int i = 0; i < 4; ++i) {
      r.quad[2 * i] = static_cast<float>(im.quad[0] + ux * us[i] + vx * vs[i]);
      r.quad[2 * i + 1] = static_cast<float>(im.quad[1] + uy * us[i] + vy * vs[i]);
    }
  } else { // cover: the quad kept, the picture cropped to its middle
    const double s = std::max(sw, sh);
    const double fu = bw / (img_w * s), fv = bh / (img_h * s);
    const float u0 = static_cast<float>((1.0 - fu) / 2.0), u1 = static_cast<float>(1.0 - u0);
    const float v0 = static_cast<float>((1.0 - fv) / 2.0), v1 = static_cast<float>(1.0 - v0);
    const float uv[8] = {u0, v0, u1, v0, u1, v1, u0, v1};
    std::copy(uv, uv + 8, r.uv);
  }
  return r;
}

namespace {

bool closed_kind(const CanvasShape &s, const std::vector<Contour> &contours) {
  switch (s.kind) {
  case CanvasKind::Rect:
  case CanvasKind::Circle:
  case CanvasKind::Ellipse:
  case CanvasKind::Polygon:
    return true;
  case CanvasKind::Path:
    for (const Contour &c : contours)
      if (!c.closed)
        return false;
    return !contours.empty();
  default:
    return false;
  }
}

CanvasColor with_opacity(CanvasColor c, float o) {
  c.a *= o;
  return c;
}

void push_vertex(CanvasFill &f, double x, double y, std::uint32_t rgba) {
  f.xy.push_back(static_cast<float>(x));
  f.xy.push_back(static_cast<float>(y));
  f.rgba.push_back(rgba);
}

// A convex polygon (x y t ...) clipped to t >= lo (keep_above) or t <= lo.
std::vector<double> clip_t(const std::vector<double> &poly, double lo, bool keep_above) {
  std::vector<double> res;
  const std::size_t n = poly.size() / 3;
  for (std::size_t i = 0; i < n; ++i) {
    const double *a = &poly[3 * i];
    const double *b = &poly[3 * ((i + 1) % n)];
    const bool ia = keep_above ? a[2] >= lo : a[2] <= lo;
    const bool ib = keep_above ? b[2] >= lo : b[2] <= lo;
    if (ia)
      res.insert(res.end(), {a[0], a[1], a[2]});
    if (ia != ib && b[2] != a[2]) {
      const double u = (lo - a[2]) / (b[2] - a[2]);
      res.insert(res.end(), {a[0] + (b[0] - a[0]) * u, a[1] + (b[1] - a[1]) * u, lo});
    }
  }
  return res;
}

// The trapezoids as triangles: one colour, or the gradient's colour at each vertex, split at its
// stops so that blending the vertices' colours gives it exactly.
void triangles(CanvasFill &f, const std::vector<Trapezoid> &traps) {
  const std::uint32_t flat = canvas_pack(f.color);
  for (const Trapezoid &t : traps) {
    const double q[8] = {t.x0l, t.y0, t.x0r, t.y0, t.x1r, t.y1, t.x1l, t.y1};
    if (!f.gradient) {
      if (t.x0r > t.x0l) {
        push_vertex(f, q[0], q[1], flat);
        push_vertex(f, q[2], q[3], flat);
        push_vertex(f, q[4], q[5], flat);
      }
      if (t.x1r > t.x1l) {
        push_vertex(f, q[0], q[1], flat);
        push_vertex(f, q[4], q[5], flat);
        push_vertex(f, q[6], q[7], flat);
      }
      continue;
    }
    std::vector<double> poly;
    double tmin = 1e300, tmax = -1e300;
    for (int i = 0; i < 4; ++i) {
      const double tv = f.gt[0] * q[2 * i] + f.gt[1] * q[2 * i + 1] + f.gt[2];
      poly.insert(poly.end(), {q[2 * i], q[2 * i + 1], tv});
      tmin = std::min(tmin, tv);
      tmax = std::max(tmax, tv);
    }
    // Bands: below the first stop, between each pair, above the last.
    const std::vector<float> &at = f.grad.at;
    for (std::size_t b = 0; b <= at.size(); ++b) {
      const double lo = b == 0 ? -1e300 : at[b - 1];
      const double hi = b == at.size() ? 1e300 : at[b];
      if (hi < tmin || lo > tmax || (b > 0 && b < at.size() && !(hi > lo)))
        continue;
      std::vector<double> part = poly;
      if (b > 0)
        part = clip_t(part, lo, true);
      if (b < at.size())
        part = clip_t(part, hi, false);
      const std::size_t n = part.size() / 3;
      for (std::size_t i = 1; i + 1 < n; ++i) {
        const std::size_t idx[3] = {0, i, i + 1};
        for (std::size_t k : idx)
          push_vertex(
              f, part[3 * k], part[3 * k + 1],
              canvas_pack(canvas_gradient_color(f.grad, static_cast<float>(part[3 * k + 2]))));
      }
    }
  }
}

// Contours to canvas units.
std::vector<std::vector<double>> to_canvas(const std::vector<Contour> &cs, const CanvasAffine &w) {
  std::vector<std::vector<double>> out;
  out.reserve(cs.size());
  for (const Contour &c : cs) {
    std::vector<double> p(c.pts.size());
    for (std::size_t i = 0; i + 1 < c.pts.size(); i += 2)
      w.apply(c.pts[i], c.pts[i + 1], p[i], p[i + 1]);
    out.push_back(std::move(p));
  }
  return out;
}

std::vector<std::vector<float>> to_float(const std::vector<std::vector<double>> &cs) {
  std::vector<std::vector<float>> out;
  out.reserve(cs.size());
  for (const auto &c : cs) {
    std::vector<float> &o = out.emplace_back();
    o.reserve(c.size());
    for (double v : c)
      o.push_back(static_cast<float>(v));
  }
  return out;
}

class Builder {
public:
  Builder(CanvasGeometry &g, const CanvasBuildOptions &opt, std::vector<std::string> &warns)
      : g_(g), opt_(opt), warns_(warns) {
    budget_.left = kCanvasMaxVertices;
  }
  void run();

private:
  void resolve();
  void sort_and_walk();
  bool geometry(int i); // false: the canvas's budget is spent

  CanvasGeometry &g_;
  const CanvasBuildOptions &opt_;
  std::vector<std::string> &warns_;
  Budget budget_;
  std::size_t work_ = kSweepWork;
};

void Builder::resolve() {
  const int n = static_cast<int>(g_.shapes.size());
  g_.geo.assign(static_cast<std::size_t>(n), CanvasShapeGeometry());
  std::unordered_map<std::string, int> index;
  for (int i = 0; i < n; ++i)
    if (g_.shapes[i].ok && !index.emplace(g_.shapes[i].name, i).second)
      warns_.push_back("canvas: shape '" + g_.shapes[i].name +
                       "' is named twice; the second is left out");
  // Names of shapes their own leaves left out: a member of one is left out without a warning of
  // its own (the group's says why).
  std::unordered_set<std::string> failed;
  for (int i = 0; i < n; ++i) {
    if (!g_.shapes[i].ok)
      failed.insert(g_.shapes[i].name);
    else if (auto it = index.find(g_.shapes[i].name); it->second != i)
      g_.shapes[i].ok = false;
  }
  // Each shape's depth, once: -1 not yet known, -2 left out. A shape is resolved from its parent's
  // result, so a walk stops at the first shape already known; each shape is walked once.
  constexpr int kUnknown = -1, kOut = -2;
  std::vector<int> depth(static_cast<std::size_t>(n), kUnknown);
  std::vector<int> on_path(static_cast<std::size_t>(n), -1); // its place on the walk, or -1
  std::vector<int> path;
  const auto leave_out = [&](int k, const std::string &why) {
    depth[k] = kOut;
    g_.shapes[k].ok = false;
    if (!why.empty())
      warns_.push_back("canvas: shape '" + g_.shapes[k].name + "' left out: " + why);
  };
  for (int i = 0; i < n; ++i) {
    if (!g_.shapes[i].ok || depth[i] != kUnknown)
      continue;
    path.clear();
    int cur = i;
    for (;;) {
      on_path[cur] = static_cast<int>(path.size());
      path.push_back(cur);
      const std::string &pn = g_.shapes[cur].parent;
      if (pn.empty()) {
        depth[cur] = 0;
        break;
      }
      auto it = index.find(pn);
      if (it == index.end()) {
        leave_out(cur, failed.count(pn) ? std::string() : "its parent '" + pn + "' names no group");
        break;
      }
      const int p = it->second;
      if (g_.shapes[p].kind != CanvasKind::Group) {
        leave_out(cur, "its parent '" + pn + "' names no group");
        break;
      }
      if (on_path[p] >= 0) { // a loop: the shapes on it say so; those leading into it do not
        for (std::size_t k = static_cast<std::size_t>(on_path[p]); k < path.size(); ++k)
          leave_out(path[k], "its parents loop");
        break;
      }
      if (depth[p] != kUnknown || !g_.shapes[p].ok)
        break;
      cur = p;
    }
    // Down the walk: each shape from its parent.
    for (std::size_t k = path.size(); k-- > 0;) {
      const int s = path[k];
      on_path[s] = -1;
      if (depth[s] != kUnknown)
        continue;
      const int p = index.at(g_.shapes[s].parent);
      if (depth[p] == kOut)
        leave_out(s, std::string());
      else if (depth[p] + 1 > kCanvasMaxDepth)
        leave_out(s, "its groups nest deeper than " + std::to_string(kCanvasMaxDepth));
      else
        depth[s] = depth[p] + 1;
    }
  }
  for (int i = 0; i < n; ++i)
    if (g_.shapes[i].ok) {
      g_.geo[i].depth = depth[i];
      g_.geo[i].parent = g_.shapes[i].parent.empty() ? -1 : index.at(g_.shapes[i].parent);
    }
}

void Builder::sort_and_walk() {
  const int n = static_cast<int>(g_.shapes.size());
  std::vector<std::vector<int>> kids(static_cast<std::size_t>(n) + 1);
  for (int i = 0; i < n; ++i)
    if (g_.shapes[i].ok)
      kids[static_cast<std::size_t>(g_.geo[i].parent + 1)].push_back(i);
  for (auto &k : kids)
    std::sort(k.begin(), k.end(), [&](int a, int b) {
      const CanvasShape &x = g_.shapes[a], &y = g_.shapes[b];
      if (x.z != y.z)
        return x.z < y.z;
      return name_before(x.name, y.name);
    });
  // Depth-first, without recursion: each group's members right after it.
  std::vector<std::pair<int, std::size_t>> stack; // (parent + 1, next child)
  stack.emplace_back(0, 0);
  while (!stack.empty()) {
    auto &[p, k] = stack.back();
    if (k >= kids[p].size()) {
      stack.pop_back();
      continue;
    }
    const int i = kids[p][k++];
    CanvasShapeGeometry &geo = g_.geo[i];
    const CanvasShape &s = g_.shapes[i];
    geo.drawn = true;
    if (geo.parent >= 0) {
      const CanvasShapeGeometry &pg = g_.geo[geo.parent];
      geo.world = s.transform.then(pg.world);
      geo.opacity = s.opacity * pg.opacity;
      geo.shown = s.visible && pg.shown;
      geo.hittable = geo.shown && s.hit != CanvasHitMode::None && pg.hittable;
    } else {
      geo.world = s.transform;
      geo.opacity = s.opacity;
      geo.shown = s.visible;
      geo.hittable = geo.shown && s.hit != CanvasHitMode::None;
    }
    g_.order.push_back(i);
    if (s.kind == CanvasKind::Group)
      stack.emplace_back(i + 1, 0);
  }
}

bool Builder::geometry(int i) {
  const CanvasShape &s = g_.shapes[i];
  CanvasShapeGeometry &geo = g_.geo[i];
  const double scale = opt_.px_per_unit * geo.world.max_scale();
  double tol = scale > 0.0 && std::isfinite(scale) ? 0.25 / scale : 0.25;
  if (!(tol > 0.0) || !std::isfinite(tol))
    tol = 0.25;
  std::vector<Contour> cs;
  bool ok = true;
  switch (s.kind) {
  case CanvasKind::Rect: {
    Contour c;
    ok = flatten_rect(s.x, s.y, s.w, s.h, s.r, tol, budget_, c);
    if (!c.pts.empty())
      cs.push_back(std::move(c));
    break;
  }
  case CanvasKind::Circle:
  case CanvasKind::Ellipse: {
    Contour c;
    const bool circle = s.kind == CanvasKind::Circle;
    ok = flatten_ellipse(s.cx, s.cy, circle ? s.r : s.rx, circle ? s.r : s.ry, tol, budget_, c);
    if (!c.pts.empty())
      cs.push_back(std::move(c));
    break;
  }
  case CanvasKind::Line:
    ok = budget_.take(2);
    if (ok)
      cs.push_back({{s.x1, s.y1, s.x2, s.y2}, false});
    break;
  case CanvasKind::Polyline:
  case CanvasKind::Polygon:
    ok = budget_.take(s.points.size() / 2);
    if (ok && s.points.size() >= 2)
      cs.push_back({s.points, s.kind == CanvasKind::Polygon});
    break;
  case CanvasKind::Path:
    ok = flatten_path(s.path, tol, budget_, cs);
    break;
  case CanvasKind::Text: {
    if (!geo.shown || s.text.empty())
      return true;
    CanvasText t;
    double x = 0, y = 0;
    geo.world.apply(s.x, s.y, x, y);
    t.x = static_cast<float>(x);
    t.y = static_cast<float>(y);
    t.size_px = s.size > 0.0f ? s.size : opt_.text_size;
    CanvasColor c =
        s.fill_given && s.fill.kind == CanvasPaint::Kind::Color ? s.fill.color : opt_.text_color;
    t.rgba = canvas_pack(with_opacity(c, geo.opacity));
    t.anchor = s.anchor;
    t.baseline = s.baseline;
    t.text = s.text;
    g_.prims.push_back({i, std::move(t)});
    return true;
  }
  case CanvasKind::Image: {
    geo.bx0 = s.x;
    geo.by0 = s.y;
    geo.bx1 = s.x + s.w;
    geo.by1 = s.y + s.h;
    geo.has_box = true;
    if (!budget_.take(4))
      return false;
    const double lx[4] = {s.x, s.x + s.w, s.x + s.w, s.x};
    const double ly[4] = {s.y, s.y, s.y + s.h, s.y + s.h};
    CanvasImage im;
    std::vector<double> quad(8);
    for (int k = 0; k < 4; ++k) {
      geo.world.apply(lx[k], ly[k], quad[2 * k], quad[2 * k + 1]);
      im.quad[2 * k] = static_cast<float>(quad[2 * k]);
      im.quad[2 * k + 1] = static_cast<float>(quad[2 * k + 1]);
    }
    geo.fill.push_back(std::move(quad));
    if (!geo.shown || !(s.w > 0.0) || !(s.h > 0.0) || s.src.empty())
      return true;
    im.image = s.src;
    im.opacity = geo.opacity;
    im.fit = s.fit;
    g_.prims.push_back({i, std::move(im)});
    return true;
  }
  case CanvasKind::Group:
    return true;
  }
  if (!ok) {
    budget_.left = 0;
    return false;
  }
  // Its bounding box, in its own units.
  for (const Contour &c : cs)
    for (std::size_t k = 0; k + 1 < c.pts.size(); k += 2) {
      if (!geo.has_box) {
        geo.bx0 = geo.bx1 = c.pts[k];
        geo.by0 = geo.by1 = c.pts[k + 1];
        geo.has_box = true;
      }
      geo.bx0 = std::min(geo.bx0, c.pts[k]);
      geo.bx1 = std::max(geo.bx1, c.pts[k]);
      geo.by0 = std::min(geo.by0, c.pts[k + 1]);
      geo.by1 = std::max(geo.by1, c.pts[k + 1]);
    }
  const bool closed = closed_kind(s, cs);
  const bool has_fill =
      s.kind != CanvasKind::Line &&
      (s.fill_given ? s.fill.kind != CanvasPaint::Kind::None : closed && !s.stroke_given);
  const bool has_stroke = s.stroke_given ? s.stroke.kind == CanvasPaint::Kind::Color : !closed;
  // The fill.
  if (has_fill) {
    std::vector<Contour> fc = cs;
    for (Contour &c : fc)
      c.closed = true;
    geo.fill = to_canvas(fc, geo.world);
    if (geo.shown) {
      CanvasFill f;
      f.rule = s.rule;
      f.contours = to_float(geo.fill);
      if (s.fill_given && s.fill.kind == CanvasPaint::Kind::Gradient) {
        CanvasAffine inv;
        const double bw = geo.bx1 - geo.bx0, bh = geo.by1 - geo.by0;
        if (geo.world.invert(inv)) {
          f.gradient = true;
          f.grad = s.fill.gradient;
          for (CanvasColor &c : f.grad.colors)
            c.a *= geo.opacity;
          const double a = f.grad.angle * kPi / 180.0;
          const double dx = std::sin(a), dy = opt_.y_up ? std::cos(a) : -std::cos(a);
          const double len = std::abs(bw * dx) + std::abs(bh * dy);
          const double mx = geo.bx0 + bw / 2.0, my = geo.by0 + bh / 2.0;
          double t0 = 0, t1 = 0, t2 = 0.5;
          if (len > 0.0) {
            t0 = dx / len;
            t1 = dy / len;
            t2 = 0.5 - (mx * dx + my * dy) / len;
          }
          f.gt[0] = t0 * inv.a + t1 * inv.b;
          f.gt[1] = t0 * inv.c + t1 * inv.d;
          f.gt[2] = t0 * inv.e + t1 * inv.f + t2;
        } else {
          f.color = with_opacity(s.fill.gradient.colors.front(), geo.opacity);
        }
      } else {
        const CanvasColor c =
            s.fill_given ? s.fill.color : opt_.text_color; // the default: the text colour
        f.color = with_opacity(c, geo.opacity);
      }
      std::vector<Trapezoid> traps;
      if (!sweep_fill(geo.fill, s.rule, work_, traps)) {
        warns_.push_back("canvas: shape '" + s.name +
                         "' left out: its fill takes more work than a canvas may spend");
        geo.fill.clear();
        geo.shown = geo.hittable = false;
        return true;
      }
      triangles(f, traps);
      g_.prims.push_back({i, std::move(f)});
    }
  }
  // The stroke.
  if (has_stroke) {
    const CanvasColor sc = s.stroke_given ? s.stroke.color : opt_.text_color;
    for (const Contour &c : cs) {
      std::vector<double> p;
      p.reserve(c.pts.size());
      for (std::size_t k = 0; k + 1 < c.pts.size(); k += 2) {
        double x = 0, y = 0;
        geo.world.apply(c.pts[k], c.pts[k + 1], x, y);
        p.push_back(x);
        p.push_back(y);
      }
      geo.strokes.emplace_back(std::move(p), c.closed);
    }
    geo.stroke_width = s.width;
    if (geo.shown) {
      std::vector<Contour> lines = cs;
      if (closed)
        for (Contour &c : lines)
          c.closed = true;
      if (!s.dash.empty()) {
        std::vector<Contour> dashed;
        if (!dash_contours(lines, s.dash, budget_, dashed)) {
          budget_.left = 0;
          return false;
        }
        lines = std::move(dashed);
      }
      const std::uint32_t rgba = canvas_pack(with_opacity(sc, geo.opacity));
      if (s.width > 0.0) {
        std::vector<std::vector<double>> polys;
        if (!stroke_contours(lines, s.width, s.cap, s.join, tol, budget_, polys)) {
          budget_.left = 0;
          return false;
        }
        for (std::vector<double> &poly : polys)
          for (std::size_t k = 0; k + 1 < poly.size(); k += 2) {
            double x = 0, y = 0;
            geo.world.apply(poly[k], poly[k + 1], x, y);
            poly[k] = x;
            poly[k + 1] = y;
          }
        CanvasFill f;
        f.rule = CanvasRule::NonZero;
        f.color = with_opacity(sc, geo.opacity);
        std::vector<Trapezoid> traps;
        if (!sweep_fill(polys, CanvasRule::NonZero, work_, traps)) {
          warns_.push_back("canvas: shape '" + s.name +
                           "' left out: its stroke takes more work than a canvas may spend");
          geo.strokes.clear();
          geo.shown = geo.hittable = false;
          return true;
        }
        f.contours = to_float(polys);
        triangles(f, traps);
        g_.prims.push_back({i, std::move(f)});
      } else {
        for (const Contour &c : lines) {
          if (c.pts.size() < 4)
            continue;
          CanvasStroke st;
          st.closed = c.closed;
          st.rgba = rgba;
          st.xy.reserve(c.pts.size());
          for (std::size_t k = 0; k + 1 < c.pts.size(); k += 2) {
            double x = 0, y = 0;
            geo.world.apply(c.pts[k], c.pts[k + 1], x, y);
            st.xy.push_back(static_cast<float>(x));
            st.xy.push_back(static_cast<float>(y));
          }
          g_.prims.push_back({i, std::move(st)});
        }
      }
    }
  }
  return true;
}

void Builder::run() {
  resolve();
  sort_and_walk();
  std::size_t images = 0;
  bool spent = false, too_many_images = false;
  for (int i : g_.order) {
    CanvasShape &s = g_.shapes[i];
    CanvasShapeGeometry &geo = g_.geo[i];
    if (spent) {
      geo = CanvasShapeGeometry();
      continue;
    }
    if (s.kind == CanvasKind::Image && ++images > kCanvasMaxImages) {
      if (!too_many_images)
        warns_.push_back("canvas: more than " + std::to_string(kCanvasMaxImages) +
                         " pictures; the rest are left out");
      too_many_images = true;
      geo.drawn = geo.shown = geo.hittable = false;
      continue;
    }
    const std::size_t prims = g_.prims.size();
    if (!geometry(i)) {
      g_.prims.resize(prims);
      warns_.push_back("canvas: past " + std::to_string(kCanvasMaxVertices) + " vertices; shape '" +
                       s.name + "' and the rest are left out");
      spent = true;
      geo = CanvasShapeGeometry();
    }
  }
  if (spent || too_many_images) {
    std::vector<int> kept;
    for (int i : g_.order)
      if (g_.geo[i].drawn)
        kept.push_back(i);
    g_.order = std::move(kept);
  }
  g_.vertices = kCanvasMaxVertices - budget_.left;
}

} // namespace

CanvasGeometry build_canvas(std::vector<CanvasShape> shapes, const CanvasBuildOptions &opt,
                            std::vector<std::string> &warns) {
  CanvasGeometry g;
  g.shapes = std::move(shapes);
  Builder(g, opt, warns).run();
  return g;
}

std::vector<CanvasPrim> canvas_prims_in_box(const std::vector<CanvasPrim> &prims,
                                            const CanvasAffine &m) {
  std::vector<CanvasPrim> out = prims;
  const auto map = [&](std::vector<float> &xy) {
    for (std::size_t k = 0; k + 1 < xy.size(); k += 2) {
      double x = 0, y = 0;
      m.apply(xy[k], xy[k + 1], x, y);
      xy[k] = static_cast<float>(x);
      xy[k + 1] = static_cast<float>(y);
    }
  };
  CanvasAffine inv;
  const bool can_invert = m.invert(inv);
  for (CanvasPrim &p : out) {
    if (auto *f = std::get_if<CanvasFill>(&p.what)) {
      map(f->xy);
      for (std::vector<float> &c : f->contours)
        map(c);
      if (f->gradient && can_invert) {
        const double g0 = f->gt[0], g1 = f->gt[1], g2 = f->gt[2];
        f->gt[0] = g0 * inv.a + g1 * inv.b;
        f->gt[1] = g0 * inv.c + g1 * inv.d;
        f->gt[2] = g0 * inv.e + g1 * inv.f + g2;
      }
    } else if (auto *s = std::get_if<CanvasStroke>(&p.what)) {
      map(s->xy);
    } else if (auto *t = std::get_if<CanvasText>(&p.what)) {
      double x = 0, y = 0;
      m.apply(t->x, t->y, x, y);
      t->x = static_cast<float>(x);
      t->y = static_cast<float>(y);
    } else if (auto *im = std::get_if<CanvasImage>(&p.what)) {
      for (int k = 0; k < 4; ++k) {
        double x = 0, y = 0;
        m.apply(im->quad[2 * k], im->quad[2 * k + 1], x, y);
        im->quad[2 * k] = static_cast<float>(x);
        im->quad[2 * k + 1] = static_cast<float>(y);
      }
    }
  }
  return out;
}

// ── hit testing ─────────────────────────────────────────────────────────────────────────────────

bool canvas_inside(const std::vector<std::vector<double>> &outlines, CanvasRule rule, double x,
                   double y) {
  int wn = 0;
  for (const std::vector<double> &o : outlines) {
    const std::size_t n = o.size() / 2;
    for (std::size_t i = 0; i < n; ++i) {
      const std::size_t j = (i + 1) % n;
      const double ax = o[2 * i], ay = o[2 * i + 1], bx = o[2 * j], by = o[2 * j + 1];
      const double side = (bx - ax) * (y - ay) - (x - ax) * (by - ay);
      if (ay <= y) {
        if (by > y && side > 0.0)
          ++wn;
      } else if (by <= y && side < 0.0) {
        --wn;
      }
    }
  }
  return rule == CanvasRule::NonZero ? wn != 0 : (wn & 1) != 0;
}

namespace {

double segment_distance(double px, double py, double ax, double ay, double bx, double by) {
  const double dx = bx - ax, dy = by - ay;
  const double len2 = dx * dx + dy * dy;
  double t = len2 > 0.0 ? ((px - ax) * dx + (py - ay) * dy) / len2 : 0.0;
  t = std::clamp(t, 0.0, 1.0);
  return std::hypot(px - (ax + dx * t), py - (ay + dy * t));
}

} // namespace

CanvasHit canvas_hit(const CanvasGeometry &g, const CanvasAffine &view_map, double px, double py,
                     const CanvasBuildOptions &opt) {
  CanvasHit hit;
  CanvasAffine inv;
  if (!view_map.invert(inv))
    return hit;
  inv.apply(px, py, hit.cx, hit.cy);
  hit.lx = hit.cx;
  hit.ly = hit.cy;
  const double view_scale = view_map.max_scale();
  const auto test = [&](int i) {
    const CanvasShape &s = g.shapes[i];
    const CanvasShapeGeometry &geo = g.geo[i];
    if (s.kind == CanvasKind::Text) {
      if (s.text.empty())
        return false;
      double ax = 0, ay = 0, bx = 0, by = 0;
      geo.world.apply(s.x, s.y, ax, ay);
      view_map.apply(ax, ay, bx, by);
      const float size = s.size > 0.0f ? s.size : opt.text_size;
      const std::array<float, 2> wh =
          opt.measure ? opt.measure(s.text, size) : canvas_measure_default(s.text, size);
      double x0 = bx, y0 = by;
      if (s.anchor == CanvasAnchor::Middle)
        x0 -= wh[0] / 2.0;
      else if (s.anchor == CanvasAnchor::End)
        x0 -= wh[0];
      if (s.baseline == CanvasBaseline::Middle)
        y0 -= wh[1] / 2.0;
      else if (s.baseline == CanvasBaseline::Bottom)
        y0 -= wh[1];
      return px >= x0 && px <= x0 + wh[0] && py >= y0 && py <= y0 + wh[1];
    }
    if (s.hit == CanvasHitMode::Box && geo.has_box) {
      CanvasAffine wi;
      if (!geo.world.invert(wi))
        return false;
      double lx = 0, ly = 0;
      wi.apply(hit.cx, hit.cy, lx, ly);
      return lx >= geo.bx0 && lx <= geo.bx1 && ly >= geo.by0 && ly <= geo.by1;
    }
    if (!geo.fill.empty() &&
        canvas_inside(geo.fill, s.kind == CanvasKind::Image ? CanvasRule::NonZero : s.rule, hit.cx,
                      hit.cy))
      return true;
    if (!geo.strokes.empty()) {
      const double width_px = geo.stroke_width * geo.world.max_scale() * view_scale;
      const double tol = std::max(width_px / 2.0, 3.0);
      for (const auto &[pts, closed] : geo.strokes) {
        const std::size_t n = pts.size() / 2;
        if (n == 0)
          continue;
        double ax = 0, ay = 0;
        view_map.apply(pts[0], pts[1], ax, ay);
        if (n == 1 && std::hypot(px - ax, py - ay) <= tol)
          return true;
        const std::size_t m = closed ? n : n - 1;
        for (std::size_t k = 0; k < m; ++k) {
          const std::size_t j = (k + 1) % n;
          double sx = 0, sy = 0, ex = 0, ey = 0;
          view_map.apply(pts[2 * k], pts[2 * k + 1], sx, sy);
          view_map.apply(pts[2 * j], pts[2 * j + 1], ex, ey);
          if (segment_distance(px, py, sx, sy, ex, ey) <= tol)
            return true;
        }
      }
    }
    return false;
  };
  for (auto it = g.order.rbegin(); it != g.order.rend(); ++it) {
    const int i = *it;
    if (!g.geo[i].hittable || g.shapes[i].kind == CanvasKind::Group || !test(i))
      continue;
    // A member of a `hit: whole` group names the outermost such group.
    int named = i;
    for (int p = g.geo[i].parent; p >= 0; p = g.geo[p].parent)
      if (g.shapes[p].hit == CanvasHitMode::Whole)
        named = p;
    hit.shape = named;
    hit.name = g.shapes[named].name;
    CanvasAffine wi;
    if (g.geo[named].world.invert(wi))
      wi.apply(hit.cx, hit.cy, hit.lx, hit.ly);
    for (int p = g.geo[named].parent; p >= 0; p = g.geo[p].parent)
      hit.parents.push_back(g.shapes[p].name);
    return hit;
  }
  return hit;
}

} // namespace ariadne
} // namespace cvc

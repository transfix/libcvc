// A canvas's shape model (docs/roadmap/ARIADNE_CANVAS.md, CV1): colours and gradients, transforms
// and the view, a shape read from its leaves (from the state tree or anywhere), the list's order
// and groups, each shape's geometry, and hit testing. No widget and no state of its own: the
// caller (CV2's canvas_emit) keeps what build_canvas returns, per drawn canvas, on the Runtime.
#include "canvas_internal.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cvc/ariadne/canvas.h>
#include <cvc/ariadne/color_value.h>
#include <cvc/ariadne/rich_text.h> // CV1b: a text's paragraph, a run's style
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <exception>
#include <iterator>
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
// The leaves a shape's node is read for, each one value. The number lists (kListLeaves) and a
// text's runs are read as lists too: a value, or a state list's elements (state-set-tree's).
constexpr std::string_view kKnownLeaves[] = {
    "kind",    "x",         "y",        "w",           "h",      "r",       "cx",     "cy",
    "rx",      "ry",        "x1",       "y1",          "x2",     "y2",      "d",      "text",
    "size",    "anchor",    "baseline", "src",         "fit",    "auth",    "fill",   "stroke",
    "width",   "dash",      "cap",      "join",        "rule",   "opacity", "parent", "z",
    "visible", "hit",       "tip",      "translate",   "rotate", "origin",  "scale",  "matrix",
    "wrap",    "max_lines", "align",    "line_height", "clip",   "sheet",   "frame",  "sampling"};
// Number lists, and the most numbers each holds.
constexpr std::pair<std::string_view, std::size_t> kListLeaves[] = {
    {"points", 2 * kCanvasMaxPoints}, {"at", 2 * kCanvasMaxInstances},
    {"frames", kCanvasMaxInstances},  {"angles", kCanvasMaxInstances},
    {"scales", kCanvasMaxInstances},  {"alphas", kCanvasMaxInstances}};
// A run's fields, when it is a dict.
constexpr std::string_view kRunFields[] = {"text", "style", "href", "tooltip", "color", "size"};

bool parse_kind(std::string_view s, CanvasKind &k) {
  static constexpr std::pair<std::string_view, CanvasKind> kKinds[] = {
      {"rect", CanvasKind::Rect},         {"circle", CanvasKind::Circle},
      {"ellipse", CanvasKind::Ellipse},   {"line", CanvasKind::Line},
      {"polyline", CanvasKind::Polyline}, {"polygon", CanvasKind::Polygon},
      {"path", CanvasKind::Path},         {"text", CanvasKind::Text},
      {"image", CanvasKind::Image},       {"group", CanvasKind::Group},
      {"sprites", CanvasKind::Sprites}};
  s = trim(s);
  for (const auto &[n, v] : kKinds)
    if (lower_eq(s, n)) {
      k = v;
      return true;
    }
  return false;
}

// An element of a list among a shape's leaves (`<list>.<n>` or `<list>.<n>.<field>`): its own
// value, and, for a run that is a dict, its fields.
struct ListElement {
  const std::string *value = nullptr;
  bool dict = false; // it has fields (a run's text, style ...), known or not
  const std::string *fields[std::size(kRunFields)] = {};
};

// `<n>` at the front of `rest` as a list element's index: decimal, no leading zero, below 2^24.
// Its length, 0 when there is none.
std::size_t element_index(std::string_view rest, std::size_t &out) {
  std::size_t d = 0;
  out = 0;
  while (d < rest.size() && rest[d] >= '0' && rest[d] <= '9' && d < 8) {
    out = out * 10 + static_cast<std::size_t>(rest[d] - '0');
    ++d;
  }
  if (d == 0 || (d > 1 && rest[0] == '0') || out >= (std::size_t(1) << 24) ||
      (d < rest.size() && rest[d] != '.'))
    return 0;
  return d;
}

// Reads one shape's leaves.
class ShapeReader {
public:
  ShapeReader(const std::string &name, const CanvasLeaves &leaves, std::vector<std::string> &warns)
      : leaves_(leaves), warns_(warns) {
    s_.name = name;
    index_.reserve(leaves.size());
    for (const auto &[n, t] : leaves_) {
      index_[n] = &t; // the last one wins
      const std::size_t dot = n.find('.');
      if (dot == std::string::npos)
        continue;
      const std::string_view head = std::string_view(n).substr(0, dot);
      const std::string_view rest = std::string_view(n).substr(dot + 1);
      std::size_t i = 0;
      const std::size_t d = element_index(rest, i);
      if (d == 0)
        continue;
      const std::string_view field = d < rest.size() ? rest.substr(d + 1) : std::string_view();
      std::unordered_map<std::size_t, ListElement> *list = nullptr;
      if (head == "runs" && i <= kCanvasMaxRuns)
        list = &runs_;
      for (const auto &[k, max] : kListLeaves)
        if (head == k && i <= max)
          list = &lists_[k];
      if (!list)
        continue;
      ListElement &e = (*list)[i];
      if (field.empty() && d == rest.size()) {
        e.value = &t;
        continue;
      }
      e.dict = true;
      for (std::size_t f = 0; f < std::size(kRunFields); ++f)
        if (field == kRunFields[f])
          e.fields[f] = &t;
    }
  }

  CanvasShape run();

private:
  const std::string *leaf(std::string_view k) const {
    const auto it = index_.find(k);
    return it == index_.end() ? nullptr : it->second;
  }
  // A number list: its elements `<k>.0`, `<k>.1` ... (up to the first missing; none past the
  // list's cap is read) when it has any, else its value, as numbers. False (why_ set) past `max`
  // numbers, or for one that is not a number or is past 1e9.
  bool number_leaf(std::string_view k, std::vector<double> &out, std::size_t max) {
    out.clear();
    std::string joined;
    const std::string *t = leaf(k);
    if (const auto it = lists_.find(k); it != lists_.end() && !it->second.empty()) {
      for (std::size_t i = 0;; ++i) {
        const auto e = it->second.find(i);
        if (e == it->second.end())
          break;
        if (e->second.value) {
          joined += *e->second.value;
          joined += ' ';
        }
      }
      t = &joined;
    }
    if (!t || trim(*t).empty())
      return true;
    bool over = false;
    if (!number_list(*t, out, max, &over)) {
      why_ = over ? std::string(k) + " has more than " + std::to_string(max) + " numbers"
                  : std::string(k) + " " + quote_value(*t) + " is not a list of numbers";
      out.clear();
      return false;
    }
    for (double v : out)
      if (!in_range(v)) {
        why_ = std::string(k) + " has a number past 1e9";
        out.clear();
        return false;
      }
    return true;
  }
  bool runs();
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
  std::unordered_map<std::string_view, const std::string *> index_;
  std::unordered_map<std::size_t, ListElement> runs_;
  std::unordered_map<std::string_view, std::unordered_map<std::size_t, ListElement>> lists_;
};

// A text's runs (CV1b): the elements `runs.0`, `runs.1` ... up to the first missing, each a value
// (its text) or a dict of text, style, href, tooltip, color and size. False (why_ set) past
// kCanvasMaxRuns runs or kCanvasMaxRunsText bytes; a colour or size that does not parse warns.
bool ShapeReader::runs() {
  std::size_t n = 0;
  while (runs_.count(n))
    ++n;
  if (n > kCanvasMaxRuns) {
    why_ = "it has more than " + std::to_string(kCanvasMaxRuns) + " runs";
    return false;
  }
  std::size_t bytes = 0;
  s_.runs.reserve(n);
  for (std::size_t i = 0; i < n; ++i) {
    const ListElement &e = runs_.at(i);
    CanvasRun r;
    const auto field = [&](std::size_t f) { return e.fields[f]; };
    if (!e.dict) {
      if (e.value)
        r.text = *e.value;
    } else {
      if (field(0))
        r.text = *field(0);
      if (field(1))
        r.style = parse_text_style(*field(1));
      if (field(2))
        r.href = std::string(trim(*field(2)));
      if (field(3))
        r.tooltip = *field(3);
      if (const std::string *c = field(4); c && !trim(*c).empty()) {
        if (parse_canvas_color(trim(*c), r.color))
          r.color_given = true;
        else
          bad("runs." + std::to_string(i) + ".color", *c, "a colour");
      }
      if (const std::string *z = field(5); z && !trim(*z).empty()) {
        double x = 0.0;
        if (whole_number(*z, x) && in_range(x) && x > 0.0)
          r.size = static_cast<float>(x);
        else
          bad("runs." + std::to_string(i) + ".size", *z, "a size in px");
      }
    }
    if ((bytes += r.text.size()) > kCanvasMaxRunsText) {
      why_ = "its runs' text is longer than " + std::to_string(kCanvasMaxRunsText) + " bytes";
      return false;
    }
    s_.runs.push_back(std::move(r));
  }
  return true;
}

void ShapeReader::style() {
  if (const std::string *t = leaf("fill")) {
    const std::string_view v = trim(*t);
    if (v.empty()) {
    } else if (lower_eq(v, "none")) {
      s_.fill_given = true;
      s_.fill.kind = CanvasPaint::Kind::Off;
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
      s_.stroke.kind = CanvasPaint::Kind::Off;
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
                                                              {"none", CanvasHitMode::Off},
                                                              {"whole", CanvasHitMode::Whole}});
  else
    choice("hit", s_.hit,
           std::initializer_list<std::pair<P, CanvasHitMode>>{{"auto", CanvasHitMode::Auto},
                                                              {"box", CanvasHitMode::Box},
                                                              {"none", CanvasHitMode::Off}});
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
  // CV1b: a text's paragraph.
  {
    double v = s_.wrap;
    number("wrap", 0.0, v);
    s_.wrap = v;
  }
  if (const std::string *t = leaf("line_height"); t && !trim(*t).empty()) {
    double x = 0.0;
    if (whole_number(*t, x) && x > 0.0 && x <= 100.0)
      s_.line_height = static_cast<float>(x);
    else
      bad("line_height", *t, "a multiple of the size above 0");
  }
  if (const std::string *t = leaf("max_lines"); t && !trim(*t).empty()) {
    double x = 0.0;
    if (whole_number(*t, x) && x >= 0.0 && x <= 1e6 && x == std::floor(x))
      s_.max_lines = static_cast<int>(x);
    else
      bad("max_lines", *t, "a whole number of lines");
  }
  choice("align", s_.align,
         std::initializer_list<std::pair<P, CanvasAnchor>>{{"start", CanvasAnchor::Start},
                                                           {"middle", CanvasAnchor::Middle},
                                                           {"end", CanvasAnchor::End}});
  // CV1b: a picture's part, its sheet and frame, and its sampling.
  if (const std::string *t = leaf("clip"); t && !trim(*t).empty()) {
    std::vector<double> c;
    if (number_list(*t, c, 4) && c.size() == 4 && in_range(c[0]) && in_range(c[1]) &&
        in_range(c[2]) && in_range(c[3]) && c[0] >= 0.0 && c[1] >= 0.0 && c[2] > 0.0 &&
        c[3] > 0.0) {
      s_.clip_given = true;
      std::copy(c.begin(), c.end(), s_.clip);
    } else {
      bad("clip", *t, "x, y, w, h in the picture's px (w and h above 0)");
    }
  }
  if (const std::string *t = leaf("sheet"); t && !trim(*t).empty()) {
    std::vector<double> c;
    if (number_list(*t, c, 2) && c.size() == 2 && c[0] >= 1.0 && c[1] >= 1.0 &&
        c[0] <= kCanvasMaxSheet && c[1] <= kCanvasMaxSheet && c[0] == std::floor(c[0]) &&
        c[1] == std::floor(c[1])) {
      s_.cols = static_cast<int>(c[0]);
      s_.rows = static_cast<int>(c[1]);
    } else {
      bad("sheet", *t, "cols, rows (whole numbers, 1 to 1024)");
    }
  }
  if (const std::string *t = leaf("frame"); t && !trim(*t).empty()) {
    double x = 0.0;
    if (whole_number(*t, x) && std::abs(x) <= 1e6 && x == std::floor(x))
      s_.frame = static_cast<int>(x);
    else
      bad("frame", *t, "a whole number");
  }
  {
    bool nearest = s_.nearest;
    choice("sampling", nearest,
           std::initializer_list<std::pair<P, bool>>{{"linear", false}, {"nearest", true}});
    s_.nearest = nearest;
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
    if (!number_leaf("points", s_.points, 2 * kCanvasMaxPoints + 1))
      return out(why_.find("more than") != std::string::npos
                     ? "points has more than " + std::to_string(kCanvasMaxPoints) + " points"
                     : why_);
    if (s_.points.size() > 2 * kCanvasMaxPoints)
      return out("points has more than " + std::to_string(kCanvasMaxPoints) + " points");
    if (s_.points.size() % 2 == 1)
      s_.points.pop_back(); // SVG ignores an odd one out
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
    if (g && !runs())
      return out(why_);
    break;
  }
  case CanvasKind::Sprites: {
    g = geo_nonneg("w", s_.w) && geo_nonneg("h", s_.h);
    if (!g)
      break;
    // No `at` (or an empty one): no instances, drawn as nothing; a program empties a batch so.
    if (!number_leaf("at", s_.at, 2 * kCanvasMaxInstances + 1))
      return out(why_.find("more than") != std::string::npos
                     ? "at has more than " + std::to_string(kCanvasMaxInstances) + " instances"
                     : why_);
    if (s_.at.size() > 2 * kCanvasMaxInstances)
      return out("at has more than " + std::to_string(kCanvasMaxInstances) + " instances");
    if (s_.at.size() % 2 == 1)
      s_.at.pop_back();
    if (!number_leaf("frames", s_.frames, kCanvasMaxInstances) ||
        !number_leaf("angles", s_.angles, kCanvasMaxInstances) ||
        !number_leaf("scales", s_.scales, kCanvasMaxInstances) ||
        !number_leaf("alphas", s_.alphas, kCanvasMaxInstances))
      return out(why_);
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
  std::vector<state::state_ptr> pins, leaf_pins, el_pins;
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
    // A list (the number lists, a text's runs) as the dotted leaves parse_canvas_shape reads, so
    // either way reads the same: its value as `<k>`, each element `<k>.<n>` up to the list's cap,
    // and a run's fields `runs.<n>.<field>` (a run with any is a dict).
    const auto list = [&](std::string_view k, std::size_t max, bool fields) {
      state *n = find_through(node, std::string(k), live, leaf_pins);
      if (!n)
        return;
      try {
        leaves.emplace_back(std::string(k), n->value());
        for (const std::string &c : n->childNames()) {
          std::size_t i = 0;
          if (element_index(c, i) != c.size() || i > max)
            continue;
          state *e = find_through(n, c, live, el_pins);
          if (!e)
            continue;
          const std::string at = std::string(k) + "." + c;
          leaves.emplace_back(at, e->value());
          if (!fields)
            continue;
          std::vector<state::state_ptr> f_pins;
          for (const std::string &f : e->childNames())
            if (state *fv = find_through(e, f, live, f_pins))
              leaves.emplace_back(at + "." + f, fv->value());
        }
      } catch (const std::exception &) {
      }
    };
    for (const auto &[k, max] : kListLeaves)
      list(k, max, false);
    list("runs", kCanvasMaxRuns, true);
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

namespace {

// The part of a picture (iw x ih px) a clip and a sheet's frame pick: x0 y0 x1 y1 in picture px.
// The clip is held to the picture; a frame past the sheet's cells wraps. False when it is empty.
bool picture_part(bool clip_given, const float clip[4], int cols, int rows, long long frame, int iw,
                  int ih, double out[4]) {
  double x0 = 0.0, y0 = 0.0, x1 = iw, y1 = ih;
  if (clip_given) {
    const double w = iw, h = ih;
    x0 = std::clamp(static_cast<double>(clip[0]), 0.0, w);
    y0 = std::clamp(static_cast<double>(clip[1]), 0.0, h);
    x1 = std::clamp(static_cast<double>(clip[0]) + clip[2], 0.0, w);
    y1 = std::clamp(static_cast<double>(clip[1]) + clip[3], 0.0, h);
  }
  if (cols > 0 && rows > 0) {
    const long long n = static_cast<long long>(cols) * rows;
    long long f = frame % n;
    if (f < 0)
      f += n;
    const double cw = (x1 - x0) / cols, ch = (y1 - y0) / rows;
    x0 += cw * static_cast<double>(f % cols);
    y0 += ch * static_cast<double>(f / cols);
    x1 = x0 + cw;
    y1 = y0 + ch;
  }
  out[0] = x0;
  out[1] = y0;
  out[2] = x1;
  out[3] = y1;
  return x1 > x0 && y1 > y0;
}

void part_uv(const double part[4], int iw, int ih, float uv[8]) {
  const float u0 = static_cast<float>(part[0] / iw), v0 = static_cast<float>(part[1] / ih);
  const float u1 = static_cast<float>(part[2] / iw), v1 = static_cast<float>(part[3] / ih);
  const float r[8] = {u0, v0, u1, v0, u1, v1, u0, v1};
  std::copy(r, r + 8, uv);
}

} // namespace

CanvasImage canvas_image_placed(const CanvasImage &im, int img_w, int img_h) {
  CanvasImage r = im;
  if (img_w <= 0 || img_h <= 0)
    return r;
  double part[4];
  if (!picture_part(im.clip_given, im.clip, im.cols, im.rows, im.frame, img_w, img_h, part)) {
    for (int k = 2; k < 8; k += 2) { // nothing of the picture: nothing drawn
      r.quad[k] = r.quad[0];
      r.quad[k + 1] = r.quad[1];
    }
    return r;
  }
  part_uv(part, img_w, img_h, r.uv);
  if (im.fit == CanvasFit::Fill)
    return r;
  const double pw = part[2] - part[0], ph = part[3] - part[1];
  const double ux = im.quad[2] - im.quad[0], uy = im.quad[3] - im.quad[1];
  const double vx = im.quad[6] - im.quad[0], vy = im.quad[7] - im.quad[1];
  const double bw = std::hypot(ux, uy), bh = std::hypot(vx, vy);
  if (!(bw > 0.0) || !(bh > 0.0))
    return r;
  const double sw = bw / pw, sh = bh / ph;
  if (im.fit == CanvasFit::Contain) {
    const double s = std::min(sw, sh);
    const double fw = pw * s / bw, fh = ph * s / bh; // shares of the box
    const double u0 = (1.0 - fw) / 2.0, v0 = (1.0 - fh) / 2.0;
    const double us[4] = {u0, u0 + fw, u0 + fw, u0}, vs[4] = {v0, v0, v0 + fh, v0 + fh};
    for (int i = 0; i < 4; ++i) {
      r.quad[2 * i] = static_cast<float>(im.quad[0] + ux * us[i] + vx * vs[i]);
      r.quad[2 * i + 1] = static_cast<float>(im.quad[1] + uy * us[i] + vy * vs[i]);
    }
  } else { // cover: the quad kept, the part cropped to its middle
    const double s = std::max(sw, sh);
    const double fu = bw / (pw * s), fv = bh / (ph * s);
    const double pu0 = r.uv[0], pv0 = r.uv[1], du = r.uv[2] - r.uv[0], dv = r.uv[7] - r.uv[1];
    const float u0 = static_cast<float>(pu0 + du * (1.0 - fu) / 2.0);
    const float u1 = static_cast<float>(pu0 + du * (1.0 + fu) / 2.0);
    const float v0 = static_cast<float>(pv0 + dv * (1.0 - fv) / 2.0);
    const float v1 = static_cast<float>(pv0 + dv * (1.0 + fv) / 2.0);
    const float uv[8] = {u0, v0, u1, v0, u1, v1, u0, v1};
    std::copy(uv, uv + 8, r.uv);
  }
  return r;
}

bool canvas_sprite_uv(const CanvasSprites &s, std::size_t i, int img_w, int img_h, float uv[8]) {
  double part[4];
  const long long frame = i < s.frames.size() ? s.frames[i] : 0;
  if (img_w <= 0 || img_h <= 0 ||
      !picture_part(s.clip_given, s.clip, s.cols, s.rows, frame, img_w, img_h, part))
    return false;
  part_uv(part, img_w, img_h, uv);
  return true;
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

void push_vertex(std::vector<double> &xy, std::vector<std::uint32_t> &rgba, double x, double y,
                 std::uint32_t c) {
  xy.push_back(x);
  xy.push_back(y);
  rgba.push_back(c);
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

// The trapezoids as triangles (into xy, f's colours into f.rgba): one colour, or the gradient's
// colour at each vertex, split at its stops so that blending the vertices' colours gives it
// exactly. f.gt is in the same units as the trapezoids.
void triangles(CanvasFill &f, std::vector<double> &xy, const std::vector<Trapezoid> &traps) {
  const std::uint32_t flat = canvas_pack(f.color);
  for (const Trapezoid &t : traps) {
    const double q[8] = {t.x0l, t.y0, t.x0r, t.y0, t.x1r, t.y1, t.x1l, t.y1};
    if (!f.gradient) {
      if (t.x0r > t.x0l) {
        push_vertex(xy, f.rgba, q[0], q[1], flat);
        push_vertex(xy, f.rgba, q[2], q[3], flat);
        push_vertex(xy, f.rgba, q[4], q[5], flat);
      }
      if (t.x1r > t.x1l) {
        push_vertex(xy, f.rgba, q[0], q[1], flat);
        push_vertex(xy, f.rgba, q[4], q[5], flat);
        push_vertex(xy, f.rgba, q[6], q[7], flat);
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
              xy, f.rgba, part[3 * k], part[3 * k + 1],
              canvas_pack(canvas_gradient_color(f.grad, static_cast<float>(part[3 * k + 2]))));
      }
    }
  }
}

std::vector<std::vector<double>> outlines_of(const std::vector<Contour> &cs) {
  std::vector<std::vector<double>> out;
  out.reserve(cs.size());
  for (const Contour &c : cs)
    out.push_back(c.pts);
  return out;
}

// Points (x y x y ...) moved by `w`, in place.
void place_points(std::vector<double> &pts, const CanvasAffine &w) {
  for (std::size_t k = 0; k + 1 < pts.size(); k += 2) {
    double x = 0, y = 0;
    w.apply(pts[k], pts[k + 1], x, y);
    pts[k] = x;
    pts[k + 1] = y;
  }
}
// Points moved by `w`, as floats.
std::vector<float> placed_floats(const std::vector<double> &pts, const CanvasAffine &w) {
  std::vector<float> out(pts.size());
  for (std::size_t k = 0; k + 1 < pts.size(); k += 2) {
    double x = 0, y = 0;
    w.apply(pts[k], pts[k + 1], x, y);
    out[k] = static_cast<float>(x);
    out[k + 1] = static_cast<float>(y);
  }
  return out;
}

// The direction a map turns an angle's (radians) into, as an angle; `a` when it collapses it.
float turned(const CanvasAffine &m, double a) {
  const double dx = std::cos(a), dy = std::sin(a);
  const double vx = m.a * dx + m.c * dy, vy = m.b * dx + m.d * dy;
  if (vx == 0.0 && vy == 0.0)
    return static_cast<float>(a);
  return static_cast<float>(std::atan2(vy, vx));
}

bool same_paint(const CanvasPaint &a, const CanvasPaint &b) {
  return a.kind == b.kind && a.color == b.color && a.gradient.angle == b.gradient.angle &&
         a.gradient.colors == b.gradient.colors && a.gradient.at == b.gradient.at;
}

bool same_path(const std::vector<CanvasPathSeg> &a, const std::vector<CanvasPathSeg> &b) {
  if (a.size() != b.size())
    return false;
  for (std::size_t i = 0; i < a.size(); ++i)
    if (a[i].op != b[i].op || !std::equal(a[i].v, a[i].v + 7, b[i].v))
      return false;
  return true;
}

// Whether two shapes draw the same in their own units: every leaf but their place (name,
// transform, parent, z, hit, tip) and what their opacity and visibility resolve to, which the
// builder compares as the walk resolved them.
bool same_drawing(const CanvasShape &a, const CanvasShape &b) {
  return a.kind == b.kind && a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h && a.r == b.r &&
         a.cx == b.cx && a.cy == b.cy && a.rx == b.rx && a.ry == b.ry && a.x1 == b.x1 &&
         a.y1 == b.y1 && a.x2 == b.x2 && a.y2 == b.y2 && a.points == b.points &&
         same_path(a.path, b.path) && a.text == b.text && a.size == b.size &&
         a.anchor == b.anchor && a.baseline == b.baseline && a.src == b.src && a.auth == b.auth &&
         a.fit == b.fit && a.runs == b.runs && a.wrap == b.wrap && a.max_lines == b.max_lines &&
         a.align == b.align && a.line_height == b.line_height && a.clip_given == b.clip_given &&
         std::equal(a.clip, a.clip + 4, b.clip) && a.cols == b.cols && a.rows == b.rows &&
         a.frame == b.frame && a.nearest == b.nearest && a.at == b.at && a.frames == b.frames &&
         a.angles == b.angles && a.scales == b.scales && a.alphas == b.alphas &&
         same_paint(a.fill, b.fill) && same_paint(a.stroke, b.stroke) &&
         a.fill_given == b.fill_given && a.stroke_given == b.stroke_given && a.width == b.width &&
         a.dash == b.dash && a.cap == b.cap && a.join == b.join && a.rule == b.rule;
}

// A text's paragraph laid out (section 13.3): its runs (a plain text one run) by rich_text.h, at
// each run's size, its lines aligned in its box, its box placed by its anchor and baseline. In px
// from its anchor, upright; the builder places the anchor and the turn.
CanvasText lay_out_text(const CanvasShape &s, float opacity, const CanvasBuildOptions &opt) {
  CanvasText t;
  t.size_px = s.size > 0.0f ? s.size : opt.text_size;
  const CanvasColor base =
      s.fill_given && s.fill.kind == CanvasPaint::Kind::Color ? s.fill.color : opt.text_color;
  t.rgba = canvas_pack(with_opacity(base, opacity));
  t.anchor = s.anchor;
  t.baseline = s.baseline;
  std::vector<CanvasRun> one;
  const std::vector<CanvasRun> *rs = &s.runs;
  if (s.runs.empty()) {
    one.emplace_back();
    one.back().text = s.text;
    rs = &one;
  }
  // The runs with text, as rich_text.h takes them. Each one's style carries its place + 1 above
  // its 8 style bits, so the measure knows its size; 0 there is the ellipsis, in the text's own.
  std::vector<TextRun> runs;
  std::vector<std::size_t> run_of; // runs's index -> rs's
  for (std::size_t i = 0; i < rs->size(); ++i) {
    const CanvasRun &r = (*rs)[i];
    if (r.text.empty())
      continue;
    t.text += r.text;
    TextRun tr;
    tr.text = r.text;
    tr.style = (r.style & 0xFFu) | (static_cast<unsigned>(runs.size() + 1) << 8);
    if (!r.href.empty()) {
      tr.link = static_cast<int>(t.links.size());
      t.links.push_back(r.href);
      t.link_tips.push_back(r.tooltip.empty() ? r.href : r.tooltip);
    }
    runs.push_back(std::move(tr));
    run_of.push_back(i);
  }
  if (runs.empty())
    return t;
  const auto size_of = [&](std::size_t run) {
    if (run >= runs.size())
      return t.size_px;
    const float z = (*rs)[run_of[run]].size;
    return z > 0.0f ? z : t.size_px;
  };
  const RichMeasure measure = [&](const std::string &text, unsigned style) {
    const unsigned at = style >> 8;
    const float size = size_of(at == 0 ? RichPiece::kEllipsisRun : at - 1);
    const unsigned bits = style & 0xFFu;
    if (opt.measure_styled)
      return opt.measure_styled(text, size, bits)[0];
    if (opt.measure)
      return opt.measure(text, size)[0];
    return canvas_measure_default(text, size)[0];
  };
  const RichLayout lay =
      layout_rich_text(runs, static_cast<float>(s.wrap), s.max_lines, measure, RichImageWidth());
  // Lines line_height times their largest size apart; a line's pieces share a baseline, 0.8 of
  // its largest size below its half-leading.
  float top = 0.0f;
  for (const RichLine &l : lay.lines) {
    float big = 0.0f;
    for (const RichPiece &p : l.pieces)
      big = std::max(big, size_of(p.run));
    if (!(big > 0.0f))
      big = t.size_px;
    const float lh = big * s.line_height;
    const float baseline = top + (lh - big) / 2.0f + 0.8f * big;
    float dx = 0.0f;
    if (s.align == CanvasAnchor::Middle)
      dx = (lay.width - l.width) / 2.0f;
    else if (s.align == CanvasAnchor::End)
      dx = lay.width - l.width;
    for (const RichPiece &p : l.pieces) {
      CanvasTextPiece q;
      q.text = p.text;
      q.x = dx + p.x;
      q.w = p.w;
      q.size_px = size_of(p.run);
      q.y = baseline - 0.8f * q.size_px;
      q.line_y = top;
      q.line_h = lh;
      q.rgba = t.rgba;
      if (p.run < runs.size()) {
        const CanvasRun &r = (*rs)[run_of[p.run]];
        q.style = r.style;
        q.link = runs[p.run].link;
        if (r.color_given)
          q.rgba = canvas_pack(with_opacity(r.color, opacity));
      }
      t.pieces.push_back(std::move(q));
    }
    top += lh;
  }
  t.box_w = lay.width;
  t.box_h = top;
  if (s.anchor == CanvasAnchor::Middle)
    t.box_x = -t.box_w / 2.0f;
  else if (s.anchor == CanvasAnchor::End)
    t.box_x = -t.box_w;
  if (s.baseline == CanvasBaseline::Middle)
    t.box_y = -t.box_h / 2.0f;
  else if (s.baseline == CanvasBaseline::Bottom)
    t.box_y = -t.box_h;
  return t;
}

// A prim's points in its shape's own units, as doubles, so that placing them loses nothing: a
// fill's triangles and outlines, a hairline's points.
struct KeptPoints {
  std::vector<double> xy;
  std::vector<std::vector<double>> contours;
};

// A shape's drawing in its own units, as the builder made it (and a CanvasBuilder keeps it).
struct Kept {
  CanvasShape shape;    // as made: what the next build compares (kept ones only)
  double scale = 0.0;   // px a unit it was flattened at
  float opacity = 1.0f; // its opacity and visibility as resolved
  bool shown = false;
  std::size_t vertices = 0;       // what it took of the canvas's vertices
  std::size_t work = 0;           // and of its sweep's work
  bool hide = false;              // its fill or stroke took more work than a canvas may spend
  std::uint64_t used = 0;         // the last build that drew it
  CanvasShapeGeometry geo;        // its box and stroke width; fill, strokes and quads in its units
  std::vector<CanvasPrim> prims;  // in its own units (a text's anchor and turn are placed)
  std::vector<KeptPoints> points; // one a prim
};
using KeptMap = std::unordered_map<std::string, Kept>;

class Builder {
public:
  Builder(CanvasGeometry &g, const CanvasBuildOptions &opt, std::vector<std::string> &warns,
          KeptMap *kept, CanvasBuildStats &stats, std::uint64_t build = 0)
      : g_(g), opt_(opt), warns_(warns), kept_(kept), stats_(stats), build_(build) {
    budget_.left = kCanvasMaxVertices;
  }
  void run();

private:
  void resolve();
  void sort_and_walk();
  // Shape i's drawing in its own units, into k. False: the canvas's vertex budget is spent.
  bool make(int i, Kept &k);
  // Shape i's kept drawing placed by its transform, into the geometry (its prims moved out of k
  // when `take`).
  void place(int i, Kept &k, bool take);
  bool reusable(int i, const Kept &k) const;
  double scale_of(int i) const { return opt_.px_per_unit * g_.geo[i].world.max_scale(); }

  CanvasGeometry &g_;
  const CanvasBuildOptions &opt_;
  std::vector<std::string> &warns_;
  KeptMap *kept_; // null: nothing kept (build_canvas)
  CanvasBuildStats &stats_;
  std::uint64_t build_; // this build's number: what it draws is stamped with it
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
      geo.hittable = geo.shown && s.hit != CanvasHitMode::Off && pg.hittable;
    } else {
      geo.world = s.transform;
      geo.opacity = s.opacity;
      geo.shown = s.visible;
      geo.hittable = geo.shown && s.hit != CanvasHitMode::Off;
    }
    g_.order.push_back(i);
    if (s.kind == CanvasKind::Group)
      stack.emplace_back(i + 1, 0);
  }
}

bool Builder::make(int i, Kept &k) {
  const CanvasShape &s = g_.shapes[i];
  const CanvasShapeGeometry &walked = g_.geo[i];
  CanvasShapeGeometry &geo = k.geo;
  k.scale = scale_of(i);
  k.opacity = walked.opacity;
  k.shown = walked.shown;
  const bool shown = walked.shown;
  const float opacity = walked.opacity;
  const std::size_t budget0 = budget_.left, work0 = work_;
  const auto done = [&](bool ok) {
    k.vertices = budget0 - budget_.left;
    k.work = work0 - work_;
    return ok;
  };
  double tol = k.scale > 0.0 && std::isfinite(k.scale) ? 0.25 / k.scale : 0.25;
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
    if (!shown)
      return done(true);
    CanvasText t = lay_out_text(s, opacity, opt_);
    if (t.text.empty())
      return done(true);
    k.prims.push_back({i, std::move(t)});
    k.points.emplace_back();
    return done(true);
  }
  case CanvasKind::Image: {
    geo.bx0 = s.x;
    geo.by0 = s.y;
    geo.bx1 = s.x + s.w;
    geo.by1 = s.y + s.h;
    geo.has_box = true;
    if (!budget_.take(4))
      return done(false);
    geo.fill.push_back({s.x, s.y, s.x + s.w, s.y, s.x + s.w, s.y + s.h, s.x, s.y + s.h});
    if (!shown || !(s.w > 0.0) || !(s.h > 0.0) || s.src.empty())
      return done(true);
    CanvasImage im;
    im.image = s.src;
    im.opacity = opacity;
    im.fit = s.fit;
    im.clip_given = s.clip_given;
    for (int c = 0; c < 4; ++c)
      im.clip[c] = static_cast<float>(s.clip[c]);
    im.cols = s.cols;
    im.rows = s.rows;
    im.frame = s.frame;
    im.nearest = s.nearest;
    k.prims.push_back({i, std::move(im)});
    k.points.emplace_back();
    return done(true);
  }
  case CanvasKind::Sprites: {
    // Each instance w x h about its centre, scaled and turned there (as `rotate` turns).
    const std::size_t n = s.at.size() / 2;
    if (!budget_.take(4 * n))
      return done(false);
    const auto pick = [](const std::vector<double> &v, std::size_t j, double dflt) {
      return v.empty() ? dflt : v[std::min(j, v.size() - 1)];
    };
    geo.quads.resize(8 * n);
    for (std::size_t j = 0; j < n; ++j) {
      const double cx = s.at[2 * j], cy = s.at[2 * j + 1];
      const double sc = pick(s.scales, j, 1.0);
      const double a = pick(s.angles, j, 0.0) * kPi / 180.0;
      const double c = std::cos(a), sn = std::sin(a);
      const double hw = s.w * sc / 2.0, hh = s.h * sc / 2.0;
      const double lx[4] = {-hw, hw, hw, -hw}, ly[4] = {-hh, -hh, hh, hh};
      for (int q = 0; q < 4; ++q) {
        const double x = cx + c * lx[q] - sn * ly[q], y = cy + sn * lx[q] + c * ly[q];
        geo.quads[8 * j + 2 * q] = x;
        geo.quads[8 * j + 2 * q + 1] = y;
        if (!geo.has_box) {
          geo.bx0 = geo.bx1 = x;
          geo.by0 = geo.by1 = y;
          geo.has_box = true;
        }
        geo.bx0 = std::min(geo.bx0, x);
        geo.bx1 = std::max(geo.bx1, x);
        geo.by0 = std::min(geo.by0, y);
        geo.by1 = std::max(geo.by1, y);
      }
    }
    if (!shown || n == 0 || !(s.w > 0.0) || !(s.h > 0.0) || s.src.empty())
      return done(true);
    CanvasSprites sp;
    sp.image = s.src;
    sp.clip_given = s.clip_given;
    for (int c = 0; c < 4; ++c)
      sp.clip[c] = static_cast<float>(s.clip[c]);
    sp.cols = s.cols;
    sp.rows = s.rows;
    sp.nearest = s.nearest;
    sp.frames.resize(n);
    sp.alphas.resize(n);
    for (std::size_t j = 0; j < n; ++j) {
      sp.frames[j] = static_cast<std::int32_t>(std::floor(pick(s.frames, j, s.frame)));
      sp.alphas[j] = static_cast<float>(std::clamp(pick(s.alphas, j, 1.0), 0.0, 1.0)) * opacity;
    }
    k.prims.push_back({i, std::move(sp)});
    k.points.emplace_back();
    return done(true);
  }
  case CanvasKind::Group:
    return done(true);
  }
  if (!ok) {
    budget_.left = 0;
    return done(false);
  }
  // Its bounding box, in its own units.
  for (const Contour &c : cs)
    for (std::size_t q = 0; q + 1 < c.pts.size(); q += 2) {
      if (!geo.has_box) {
        geo.bx0 = geo.bx1 = c.pts[q];
        geo.by0 = geo.by1 = c.pts[q + 1];
        geo.has_box = true;
      }
      geo.bx0 = std::min(geo.bx0, c.pts[q]);
      geo.bx1 = std::max(geo.bx1, c.pts[q]);
      geo.by0 = std::min(geo.by0, c.pts[q + 1]);
      geo.by1 = std::max(geo.by1, c.pts[q + 1]);
    }
  const bool closed = closed_kind(s, cs);
  const bool has_fill =
      s.kind != CanvasKind::Line &&
      (s.fill_given ? s.fill.kind != CanvasPaint::Kind::Off : closed && !s.stroke_given);
  const bool has_stroke = s.stroke_given ? s.stroke.kind == CanvasPaint::Kind::Color : !closed;
  // The fill: triangulated in its own units (an affine map keeps triangles triangles).
  if (has_fill) {
    std::vector<Contour> fc = cs;
    for (Contour &c : fc)
      c.closed = true;
    geo.fill = outlines_of(fc);
    if (shown) {
      CanvasFill f;
      KeptPoints kp;
      f.rule = s.rule;
      if (s.fill_given && s.fill.kind == CanvasPaint::Kind::Gradient) {
        f.gradient = true;
        f.grad = s.fill.gradient;
        for (CanvasColor &c : f.grad.colors)
          c.a *= opacity;
        const double bw = geo.bx1 - geo.bx0, bh = geo.by1 - geo.by0;
        const double a = f.grad.angle * kPi / 180.0;
        const double dx = std::sin(a), dy = opt_.y_up ? std::cos(a) : -std::cos(a);
        const double len = std::abs(bw * dx) + std::abs(bh * dy);
        const double mx = geo.bx0 + bw / 2.0, my = geo.by0 + bh / 2.0;
        f.gt[0] = 0.0;
        f.gt[1] = 0.0;
        f.gt[2] = 0.5;
        if (len > 0.0) {
          f.gt[0] = dx / len;
          f.gt[1] = dy / len;
          f.gt[2] = 0.5 - (mx * dx + my * dy) / len;
        }
      } else {
        const CanvasColor c =
            s.fill_given ? s.fill.color : opt_.text_color; // the default: the text colour
        f.color = with_opacity(c, opacity);
      }
      std::vector<Trapezoid> traps;
      if (!sweep_fill(geo.fill, s.rule, work_, traps)) {
        warns_.push_back("canvas: shape '" + s.name +
                         "' left out: its fill takes more work than a canvas may spend");
        geo.fill.clear();
        k.hide = true;
        return done(true);
      }
      triangles(f, kp.xy, traps);
      kp.contours = geo.fill;
      k.prims.push_back({i, std::move(f)});
      k.points.push_back(std::move(kp));
    }
  }
  // The stroke: outlined in its own units, so a width scales with the shape.
  if (has_stroke) {
    const CanvasColor sc = s.stroke_given ? s.stroke.color : opt_.text_color;
    for (const Contour &c : cs)
      geo.strokes.emplace_back(c.pts, c.closed);
    geo.stroke_width = s.width;
    if (shown) {
      std::vector<Contour> lines = cs;
      if (closed)
        for (Contour &c : lines)
          c.closed = true;
      if (!s.dash.empty()) {
        std::vector<Contour> dashed;
        if (!dash_contours(lines, s.dash, budget_, dashed)) {
          budget_.left = 0;
          return done(false);
        }
        lines = std::move(dashed);
      }
      const std::uint32_t rgba = canvas_pack(with_opacity(sc, opacity));
      if (s.width > 0.0) {
        std::vector<std::vector<double>> polys;
        if (!stroke_contours(lines, s.width, s.cap, s.join, tol, budget_, polys)) {
          budget_.left = 0;
          return done(false);
        }
        CanvasFill f;
        KeptPoints kp;
        f.rule = CanvasRule::NonZero;
        f.color = with_opacity(sc, opacity);
        std::vector<Trapezoid> traps;
        if (!sweep_fill(polys, CanvasRule::NonZero, work_, traps)) {
          warns_.push_back("canvas: shape '" + s.name +
                           "' left out: its stroke takes more work than a canvas may spend");
          geo.strokes.clear();
          k.hide = true;
          return done(true);
        }
        triangles(f, kp.xy, traps);
        kp.contours = std::move(polys);
        k.prims.push_back({i, std::move(f)});
        k.points.push_back(std::move(kp));
      } else {
        for (const Contour &c : lines) {
          if (c.pts.size() < 4)
            continue;
          CanvasStroke st;
          KeptPoints kp;
          st.closed = c.closed;
          st.rgba = rgba;
          kp.xy = c.pts;
          k.prims.push_back({i, std::move(st)});
          k.points.push_back(std::move(kp));
        }
      }
    }
  }
  return done(true);
}

void Builder::place(int i, Kept &k, bool take) {
  const CanvasShape &s = g_.shapes[i];
  CanvasShapeGeometry &geo = g_.geo[i];
  const CanvasAffine &w = geo.world;
  geo.bx0 = k.geo.bx0;
  geo.by0 = k.geo.by0;
  geo.bx1 = k.geo.bx1;
  geo.by1 = k.geo.by1;
  geo.has_box = k.geo.has_box;
  geo.stroke_width = k.geo.stroke_width;
  geo.fill = k.geo.fill;
  for (std::vector<double> &o : geo.fill)
    place_points(o, w);
  geo.strokes = k.geo.strokes;
  for (auto &st : geo.strokes)
    place_points(st.first, w);
  geo.quads = k.geo.quads;
  place_points(geo.quads, w);
  if (k.hide)
    geo.shown = geo.hittable = false;
  CanvasAffine inv;
  const bool can_invert = w.invert(inv);
  for (std::size_t p = 0; p < k.prims.size(); ++p) {
    CanvasPrim prim = take ? std::move(k.prims[p]) : k.prims[p];
    const KeptPoints &kp = k.points[p];
    if (auto *f = std::get_if<CanvasFill>(&prim.what)) {
      f->xy = placed_floats(kp.xy, w);
      f->contours.clear();
      f->contours.reserve(kp.contours.size());
      for (const std::vector<double> &c : kp.contours)
        f->contours.push_back(placed_floats(c, w));
      if (f->gradient) {
        if (can_invert) {
          const double g0 = f->gt[0], g1 = f->gt[1], g2 = f->gt[2];
          f->gt[0] = g0 * inv.a + g1 * inv.b;
          f->gt[1] = g0 * inv.c + g1 * inv.d;
          f->gt[2] = g0 * inv.e + g1 * inv.f + g2;
        } else {
          f->gradient = false;
          f->color = f->grad.colors.front();
        }
      }
    } else if (auto *st = std::get_if<CanvasStroke>(&prim.what)) {
      st->xy = placed_floats(kp.xy, w);
    } else if (auto *t = std::get_if<CanvasText>(&prim.what)) {
      double x = 0, y = 0;
      w.apply(s.x, s.y, x, y);
      t->x = static_cast<float>(x);
      t->y = static_cast<float>(y);
      t->angle = turned(w, 0.0);
      geo.text = static_cast<int>(g_.prims.size());
    } else if (auto *im = std::get_if<CanvasImage>(&prim.what)) {
      if (!geo.fill.empty() && geo.fill[0].size() == 8)
        for (int q = 0; q < 8; ++q)
          im->quad[q] = static_cast<float>(geo.fill[0][q]);
    } else if (auto *sp = std::get_if<CanvasSprites>(&prim.what)) {
      sp->quads.resize(geo.quads.size());
      for (std::size_t q = 0; q < geo.quads.size(); ++q)
        sp->quads[q] = static_cast<float>(geo.quads[q]);
    }
    g_.prims.push_back(std::move(prim));
  }
}

bool Builder::reusable(int i, const Kept &k) const {
  const CanvasShape &s = g_.shapes[i];
  const CanvasShapeGeometry &geo = g_.geo[i];
  if (k.opacity != geo.opacity || k.shown != geo.shown || k.vertices > budget_.left ||
      k.work > work_ || !same_drawing(k.shape, s))
    return false;
  switch (s.kind) { // drawn without flattening: any scale
  case CanvasKind::Text:
  case CanvasKind::Image:
  case CanvasKind::Sprites:
  case CanvasKind::Group:
    return true;
  default:
    break;
  }
  const double now = scale_of(i);
  if (now == k.scale)
    return true;
  return std::isfinite(now) && std::isfinite(k.scale) && now > 0.0 && k.scale > 0.0 &&
         now <= 2.0 * k.scale && 2.0 * now >= k.scale;
}

void Builder::run() {
  resolve();
  sort_and_walk();
  std::unordered_set<std::string> pictures;
  bool spent = false, too_many_images = false;
  for (int i : g_.order) {
    CanvasShape &s = g_.shapes[i];
    CanvasShapeGeometry &geo = g_.geo[i];
    if (spent) {
      geo = CanvasShapeGeometry();
      continue;
    }
    // Pictures are counted by name: any number of shapes may draw one sheet.
    if ((s.kind == CanvasKind::Image || s.kind == CanvasKind::Sprites) && !s.src.empty() &&
        !pictures.count(s.src)) {
      if (pictures.size() >= kCanvasMaxImages) {
        if (!too_many_images)
          warns_.push_back("canvas: more than " + std::to_string(kCanvasMaxImages) +
                           " pictures; the shapes of the rest are left out");
        too_many_images = true;
        geo.drawn = geo.shown = geo.hittable = false;
        continue;
      }
      pictures.insert(s.src);
    }
    if (kept_) {
      const auto it = kept_->find(s.name);
      if (it != kept_->end() && reusable(i, it->second)) {
        Kept &k = it->second;
        budget_.left -= k.vertices;
        work_ -= k.work;
        place(i, k, false);
        ++stats_.shapes_placed;
        stats_.vertices_placed += k.vertices;
        k.used = build_;
        continue;
      }
    }
    Kept k;
    if (!make(i, k)) {
      warns_.push_back("canvas: past " + std::to_string(kCanvasMaxVertices) + " vertices; shape '" +
                       s.name + "' and the rest are left out");
      spent = true;
      geo = CanvasShapeGeometry();
      continue;
    }
    ++stats_.shapes_built;
    stats_.vertices_built += k.vertices;
    if (kept_ && !k.hide) {
      place(i, k, false);
      k.shape = s;
      k.used = build_;
      (*kept_)[s.name] = std::move(k);
    } else {
      place(i, k, true);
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
  // What this build did not draw is not kept.
  if (kept_)
    for (auto it = kept_->begin(); it != kept_->end();)
      it = it->second.used == build_ ? std::next(it) : kept_->erase(it);
}

} // namespace

CanvasGeometry build_canvas(std::vector<CanvasShape> shapes, const CanvasBuildOptions &opt,
                            std::vector<std::string> &warns) {
  CanvasGeometry g;
  g.shapes = std::move(shapes);
  CanvasBuildStats stats;
  Builder(g, opt, warns, nullptr, stats).run();
  return g;
}

struct CanvasBuilder::Impl {
  KeptMap kept;
  CanvasBuildStats stats;
  std::uint64_t builds = 0;
  // What every kept drawing was made with, beside the measure.
  bool made = false;
  float text_size = 0.0f;
  CanvasColor text_color;
  bool y_up = false;
};

CanvasBuilder::CanvasBuilder() : impl_(std::make_unique<Impl>()) {}
CanvasBuilder::~CanvasBuilder() = default;

CanvasGeometry CanvasBuilder::build(std::vector<CanvasShape> shapes, const CanvasBuildOptions &opt,
                                    std::vector<std::string> &warns) {
  Impl &m = *impl_;
  if (m.made &&
      (m.text_size != opt.text_size || !(m.text_color == opt.text_color) || m.y_up != opt.y_up))
    m.kept.clear();
  m.made = true;
  m.text_size = opt.text_size;
  m.text_color = opt.text_color;
  m.y_up = opt.y_up;
  m.stats = CanvasBuildStats();
  CanvasGeometry g;
  g.shapes = std::move(shapes);
  Builder(g, opt, warns, &m.kept, m.stats, ++m.builds).run();
  return g;
}

const CanvasBuildStats &CanvasBuilder::stats() const { return impl_->stats; }

void CanvasBuilder::clear() {
  impl_->kept.clear();
  impl_->made = false;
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
      t->angle = turned(m, t->angle);
    } else if (auto *im = std::get_if<CanvasImage>(&p.what)) {
      for (int k = 0; k < 4; ++k) {
        double x = 0, y = 0;
        m.apply(im->quad[2 * k], im->quad[2 * k + 1], x, y);
        im->quad[2 * k] = static_cast<float>(x);
        im->quad[2 * k + 1] = static_cast<float>(y);
      }
    } else if (auto *sp = std::get_if<CanvasSprites>(&p.what)) {
      map(sp->quads);
    }
  }
  return out;
}

namespace {

// FNV-1a over bytes, eight at a time where it can.
struct GeometryHash {
  std::uint64_t h = 0xcbf29ce484222325ull;
  void bytes(const void *p, std::size_t n) {
    const unsigned char *s = static_cast<const unsigned char *>(p);
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
      std::uint64_t v;
      std::memcpy(&v, s + i, 8);
      h = (h ^ v) * 0x100000001b3ull;
      h ^= h >> 29;
    }
    for (; i < n; ++i)
      h = (h ^ s[i]) * 0x100000001b3ull;
  }
  template <class T> void pod(const T &v) { bytes(&v, sizeof v); }
  template <class T> void list(const std::vector<T> &v) {
    pod(v.size());
    if (!v.empty())
      bytes(v.data(), v.size() * sizeof(T));
  }
  void str(const std::string &s) {
    pod(s.size());
    bytes(s.data(), s.size());
  }
  void color(const CanvasColor &c) { pod(c.r), pod(c.g), pod(c.b), pod(c.a); }
};

} // namespace

std::uint64_t canvas_geometry_hash(const std::vector<CanvasPrim> &prims) {
  GeometryHash g;
  g.pod(prims.size());
  for (const CanvasPrim &p : prims) {
    g.pod(p.what.index());
    g.pod(p.clip_to_box);
    if (const auto *f = std::get_if<CanvasFill>(&p.what)) {
      g.list(f->xy);
      g.list(f->rgba);
      g.pod(f->contours.size());
      for (const std::vector<float> &c : f->contours)
        g.list(c);
      g.pod(static_cast<int>(f->rule));
      g.color(f->color);
      g.pod(f->edge);
      g.pod(f->gradient);
      if (f->gradient) {
        g.pod(f->grad.angle);
        g.pod(f->grad.colors.size());
        for (const CanvasColor &c : f->grad.colors)
          g.color(c);
        g.list(f->grad.at);
        g.pod(f->gt[0]), g.pod(f->gt[1]), g.pod(f->gt[2]);
      }
    } else if (const auto *s = std::get_if<CanvasStroke>(&p.what)) {
      g.list(s->xy);
      g.pod(s->closed);
      g.pod(s->width_px);
      g.pod(s->rgba);
    } else if (const auto *t = std::get_if<CanvasText>(&p.what)) {
      g.pod(t->x), g.pod(t->y), g.pod(t->size_px), g.pod(t->rgba);
      g.pod(static_cast<int>(t->anchor)), g.pod(static_cast<int>(t->baseline));
      g.str(t->text);
      g.pod(t->angle);
      g.pod(t->box_x), g.pod(t->box_y), g.pod(t->box_w), g.pod(t->box_h);
      g.pod(t->pieces.size());
      for (const CanvasTextPiece &k : t->pieces) {
        g.str(k.text);
        g.pod(k.x), g.pod(k.y), g.pod(k.w), g.pod(k.size_px), g.pod(k.line_y), g.pod(k.line_h);
        g.pod(k.rgba), g.pod(k.style), g.pod(k.link);
      }
      g.pod(t->links.size());
      for (const std::string &l : t->links)
        g.str(l);
    } else if (const auto *im = std::get_if<CanvasImage>(&p.what)) {
      g.str(im->image);
      g.bytes(im->quad, sizeof im->quad);
      g.bytes(im->uv, sizeof im->uv);
      g.pod(im->opacity);
      g.pod(static_cast<int>(im->fit));
      g.pod(im->clip_given);
      g.bytes(im->clip, sizeof im->clip);
      g.pod(im->cols), g.pod(im->rows), g.pod(im->frame), g.pod(im->nearest);
    } else if (const auto *sp = std::get_if<CanvasSprites>(&p.what)) {
      g.str(sp->image);
      g.list(sp->quads);
      g.list(sp->frames);
      g.list(sp->alphas);
      g.pod(sp->clip_given);
      g.bytes(sp->clip, sizeof sp->clip);
      g.pod(sp->cols), g.pod(sp->rows), g.pod(sp->nearest);
    }
  }
  return g.h ? g.h : 1;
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

namespace {

// Whether (x, y) is in a quad (4 corners, x y each) by the non-zero rule.
bool in_quad(const double *q, double x, double y) {
  int wn = 0;
  for (int i = 0; i < 4; ++i) {
    const int j = (i + 1) % 4;
    const double ax = q[2 * i], ay = q[2 * i + 1], bx = q[2 * j], by = q[2 * j + 1];
    const double side = (bx - ax) * (y - ay) - (x - ax) * (by - ay);
    if (ay <= y) {
      if (by > y && side > 0.0)
        ++wn;
    } else if (by <= y && side < 0.0) {
      --wn;
    }
  }
  return wn != 0;
}

} // namespace

CanvasHit canvas_hit(const CanvasGeometry &g, const CanvasAffine &view_map, double px, double py,
                     const CanvasBuildOptions &opt) {
  static_cast<void>(opt); // a text is hit by the paragraph its build laid out
  CanvasHit hit;
  CanvasAffine inv;
  if (!view_map.invert(inv))
    return hit;
  inv.apply(px, py, hit.cx, hit.cy);
  hit.lx = hit.cx;
  hit.ly = hit.cy;
  const double view_scale = view_map.max_scale();
  int index = -1, link = -1;
  const auto test = [&](int i) {
    const CanvasShape &s = g.shapes[i];
    const CanvasShapeGeometry &geo = g.geo[i];
    index = link = -1;
    if (s.kind == CanvasKind::Text) {
      if (geo.text < 0 || static_cast<std::size_t>(geo.text) >= g.prims.size())
        return false;
      const auto *t = std::get_if<CanvasText>(&g.prims[geo.text].what);
      if (!t)
        return false;
      // The point in the paragraph's frame: from its anchor, turned back.
      double ax = 0, ay = 0;
      view_map.apply(t->x, t->y, ax, ay);
      const double a = turned(view_map, t->angle);
      const double c = std::cos(a), sn = std::sin(a);
      const double qx = px - ax, qy = py - ay;
      const double ux = c * qx + sn * qy - t->box_x, uy = -sn * qx + c * qy - t->box_y;
      if (!(ux >= 0.0 && ux <= t->box_w && uy >= 0.0 && uy <= t->box_h))
        return false;
      for (const CanvasTextPiece &p : t->pieces)
        if (p.link >= 0 && ux >= p.x && ux <= p.x + p.w && uy >= p.line_y &&
            uy <= p.line_y + p.line_h) {
          link = p.link;
          break;
        }
      return true;
    }
    if (s.kind == CanvasKind::Sprites) {
      // The last drawn first.
      for (std::size_t k = geo.quads.size() / 8; k-- > 0;)
        if (in_quad(&geo.quads[8 * k], hit.cx, hit.cy)) {
          index = static_cast<int>(k);
          break;
        }
    }
    if (s.hit == CanvasHitMode::Box && geo.has_box) {
      CanvasAffine wi;
      if (!geo.world.invert(wi))
        return false;
      double lx = 0, ly = 0;
      wi.apply(hit.cx, hit.cy, lx, ly);
      return lx >= geo.bx0 && lx <= geo.bx1 && ly >= geo.by0 && ly <= geo.by1;
    }
    if (s.kind == CanvasKind::Sprites)
      return index >= 0;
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
    hit.index = index;
    hit.link = link;
    if (link >= 0)
      if (const auto *t = std::get_if<CanvasText>(&g.prims[g.geo[i].text].what))
        hit.href = t->links[static_cast<std::size_t>(link)];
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

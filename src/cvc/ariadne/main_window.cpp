#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/bind.h>
#include <cvc/ariadne/color_value.h>
#include <cvc/ariadne/main_window.h>

namespace cvc {
namespace ariadne {

namespace {

// At most this many gradient colours are read (gradient.colors.0 .. 15).
constexpr int kMaxGradientColors = 16;
// A tiled picture is drawn with at most this many tiles; a smaller one is tiled at a whole
// multiple of its size.
constexpr int kMaxTiles = 16384;

std::string lower_trim(std::string_view s) {
  std::string t;
  for (char c : s)
    if (!std::isspace(static_cast<unsigned char>(c)))
      t += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return t;
}

// The shortest of %.6g .. %.9g that reads back as `v`.
std::string num_text(float v) {
  char buf[32];
  for (int p = 6; p <= 9; ++p) {
    std::snprintf(buf, sizeof buf, "%.*g", p, static_cast<double>(v));
    if (std::strtof(buf, nullptr) == v)
      break;
  }
  return buf;
}

std::string color_text(const std::array<float, 3> &c) {
  return num_text(c[0]) + "," + num_text(c[1]) + "," + num_text(c[2]);
}

bool parse_num(std::string_view s, float &out) {
  const std::string t(s);
  char *end = nullptr;
  const float v = std::strtof(t.c_str(), &end);
  if (end == t.c_str() || !std::isfinite(v))
    return false;
  while (*end == ' ' || *end == '\t')
    ++end;
  if (*end != '\0')
    return false;
  out = v;
  return true;
}

// A credential's name as the store takes one (cvc::net::CredentialStore::valid_name): 1-64 of
// [A-Za-z0-9._-].
bool credential_name(std::string_view s) {
  if (s.empty() || s.size() > 64)
    return false;
  for (const char c : s)
    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
          c == '_' || c == '-'))
      return false;
  return true;
}

bool parse_flag(std::string_view s, bool &out) {
  const int b = to_bool_int(std::string(s), -1);
  if (b < 0)
    return false;
  out = b != 0;
  return true;
}

const char *canvas_fit_name(CanvasFit f) {
  switch (f) {
  case CanvasFit::Contain:
    return "contain";
  case CanvasFit::Cover:
    return "cover";
  case CanvasFit::Fill:
    return "fill";
  }
  return "contain";
}

void bad(std::vector<std::string> *warns, std::string_view leaf, std::string_view text,
         std::string_view want) {
  if (warns)
    warns->push_back("ari: main_window: " + std::string(leaf) + " '" + std::string(text) +
                     "' is not " + std::string(want) + " — the default is used");
}

} // namespace

bool MainWindow::operator==(const MainWindow &o) const {
  return show == o.show && image_src == o.image_src && image_fit == o.image_fit &&
         image_auth == o.image_auth && video_src == o.video_src && video_fit == o.video_fit &&
         video_auth == o.video_auth && video_loop == o.video_loop && video_muted == o.video_muted &&
         color == o.color && gradient_colors == o.gradient_colors && gradient_at == o.gradient_at &&
         gradient_angle == o.gradient_angle && canvas_bind == o.canvas_bind &&
         canvas_has_view == o.canvas_has_view &&
         (!canvas_has_view ||
          (canvas_view.x == o.canvas_view.x && canvas_view.y == o.canvas_view.y &&
           canvas_view.w == o.canvas_view.w && canvas_view.h == o.canvas_view.h)) &&
         canvas_fit == o.canvas_fit && canvas_y_up == o.canvas_y_up && override == o.override;
}

const char *main_window_show_name(MainWindowShow s) {
  switch (s) {
  case MainWindowShow::Scene:
    return "scene";
  case MainWindowShow::Image:
    return "image";
  case MainWindowShow::Video:
    return "video";
  case MainWindowShow::Color:
    return "color";
  case MainWindowShow::Gradient:
    return "gradient";
  case MainWindowShow::Canvas:
    return "canvas";
  }
  return "scene";
}

const char *main_window_fit_name(MainWindowFit f) {
  switch (f) {
  case MainWindowFit::Cover:
    return "cover";
  case MainWindowFit::Contain:
    return "contain";
  case MainWindowFit::Fill:
    return "fill";
  case MainWindowFit::Tile:
    return "tile";
  case MainWindowFit::Center:
    return "center";
  }
  return "cover";
}

const char *main_window_override_name(MainWindowOverride o) {
  switch (o) {
  case MainWindowOverride::Never:
    return "never";
  case MainWindowOverride::Ask:
    return "ask";
  case MainWindowOverride::Always:
    return "always";
  }
  return "ask";
}

bool parse_main_window_show(std::string_view s, MainWindowShow &out) {
  const std::string t = lower_trim(s);
  for (MainWindowShow v : {MainWindowShow::Scene, MainWindowShow::Image, MainWindowShow::Video,
                           MainWindowShow::Color, MainWindowShow::Gradient, MainWindowShow::Canvas})
    if (t == main_window_show_name(v)) {
      out = v;
      return true;
    }
  if (t == "colour") {
    out = MainWindowShow::Color;
    return true;
  }
  return false;
}

bool parse_main_window_fit(std::string_view s, MainWindowFit &out) {
  const std::string t = lower_trim(s);
  for (MainWindowFit v : {MainWindowFit::Cover, MainWindowFit::Contain, MainWindowFit::Fill,
                          MainWindowFit::Tile, MainWindowFit::Center})
    if (t == main_window_fit_name(v)) {
      out = v;
      return true;
    }
  if (t == "stretch") {
    out = MainWindowFit::Fill;
    return true;
  }
  if (t == "centre") {
    out = MainWindowFit::Center;
    return true;
  }
  return false;
}

bool parse_main_window_override(std::string_view s, MainWindowOverride &out) {
  const std::string t = lower_trim(s);
  for (MainWindowOverride v :
       {MainWindowOverride::Never, MainWindowOverride::Ask, MainWindowOverride::Always})
    if (t == main_window_override_name(v)) {
      out = v;
      return true;
    }
  return false;
}

MainWindow main_window_from_leaves(const MainWindowLeafFn &get, std::vector<std::string> *warns) {
  MainWindow mw;
  if (const std::string s = get("show"); !s.empty() && !parse_main_window_show(s, mw.show))
    bad(warns, "show", s, "scene, image, video, color, gradient or canvas");
  if (const std::string s = get("override");
      !s.empty() && !parse_main_window_override(s, mw.override))
    bad(warns, "override", s, "never, ask or always");
  mw.image_src = get("image.src");
  if (const std::string s = get("image.fit"); !s.empty() && !parse_main_window_fit(s, mw.image_fit))
    bad(warns, "image.fit", s, "cover, contain, fill, tile or center");
  mw.video_src = get("video.src");
  if (const std::string s = get("video.fit"); !s.empty() && !parse_main_window_fit(s, mw.video_fit))
    bad(warns, "video.fit", s, "cover, contain, fill, tile or center");
  for (const auto &[leaf, out] :
       {std::pair<const char *, std::string *>{"image.auth", &mw.image_auth},
        {"video.auth", &mw.video_auth}})
    if (const std::string s = get(leaf); !s.empty()) {
      if (credential_name(s))
        *out = s;
      else
        bad(warns, leaf, s, "a credential's name (1 to 64 of A-Z, a-z, 0-9, '.', '_', '-')");
    }
  if (const std::string s = get("video.loop"); !s.empty() && !parse_flag(s, mw.video_loop))
    bad(warns, "video.loop", s, "1 or 0");
  if (const std::string s = get("video.muted"); !s.empty() && !parse_flag(s, mw.video_muted))
    bad(warns, "video.muted", s, "1 or 0");
  if (const std::string s = get("color"); !s.empty()) {
    float c[3];
    if (parse_color_text(s, c))
      mw.color = {c[0], c[1], c[2]};
    else
      bad(warns, "color", s, "a colour (r,g,b or #rrggbb)");
  }
  if (const std::string s = get("gradient.angle"); !s.empty() && !parse_num(s, mw.gradient_angle))
    bad(warns, "gradient.angle", s, "a number of degrees");
  // show: canvas's (docs/roadmap/ARIADNE_CANVAS.md 5.1). Its bind is a state key, as any bind; a
  // view is four numbers here (a key or an expression is the block's own canvas: view:, a program
  // of the document's, never a leaf).
  if (const std::string s = get("canvas.bind"); !s.empty()) {
    if (s.front() == '(')
      bad(warns, "canvas.bind", s, "a state key");
    else
      mw.canvas_bind = s;
  }
  if (const std::string s = get("canvas.view"); !s.empty()) {
    if (parse_canvas_view(s, mw.canvas_view))
      mw.canvas_has_view = true;
    else
      bad(warns, "canvas.view", s, "x, y, w, h with w and h above 0");
  }
  if (const std::string s = get("canvas.fit"); !s.empty() && !parse_canvas_fit(s, mw.canvas_fit))
    bad(warns, "canvas.fit", s, "contain, cover or fill");
  if (const std::string s = get("canvas.y_up"); !s.empty() && !parse_flag(s, mw.canvas_y_up))
    bad(warns, "canvas.y_up", s, "1 or 0");
  std::vector<std::array<float, 3>> colors;
  std::vector<float> places;
  for (int i = 0; i < kMaxGradientColors; ++i) {
    const std::string leaf = "gradient.colors." + std::to_string(i);
    const std::string s = get(leaf);
    if (s.empty())
      break;
    float c[3];
    if (!parse_color_text(s, c)) {
      bad(warns, leaf, s, "a colour (r,g,b or #rrggbb)");
      break;
    }
    colors.push_back({c[0], c[1], c[2]});
    float at = -1.0f;
    const std::string at_leaf = "gradient.at." + std::to_string(i);
    if (const std::string a = get(at_leaf); !a.empty() && !parse_num(a, at)) {
      bad(warns, at_leaf, a, "a place from 0 to 1");
      at = -1.0f;
    }
    places.push_back(at < 0.0f ? -1.0f : std::clamp(at, 0.0f, 1.0f));
  }
  // None set: the default two. No place given for any colour: no list of places at all.
  if (!colors.empty()) {
    mw.gradient_colors = std::move(colors);
    if (std::any_of(places.begin(), places.end(), [](float a) { return a >= 0.0f; }))
      mw.gradient_at = std::move(places);
  }
  return mw;
}

std::vector<std::pair<std::string, std::string>> main_window_leaves(const MainWindow &mw) {
  std::vector<std::pair<std::string, std::string>> out;
  out.emplace_back("show", main_window_show_name(mw.show));
  out.emplace_back("override", main_window_override_name(mw.override));
  out.emplace_back("image.src", mw.image_src);
  out.emplace_back("image.fit", main_window_fit_name(mw.image_fit));
  out.emplace_back("image.auth", mw.image_auth);
  out.emplace_back("video.src", mw.video_src);
  out.emplace_back("video.fit", main_window_fit_name(mw.video_fit));
  out.emplace_back("video.auth", mw.video_auth);
  out.emplace_back("video.loop", mw.video_loop ? "1" : "0");
  out.emplace_back("video.muted", mw.video_muted ? "1" : "0");
  out.emplace_back("color", color_text(mw.color));
  out.emplace_back("gradient.angle", num_text(mw.gradient_angle));
  for (std::size_t i = 0; i < mw.gradient_colors.size(); ++i) {
    out.emplace_back("gradient.colors." + std::to_string(i), color_text(mw.gradient_colors[i]));
    if (i < mw.gradient_at.size() && mw.gradient_at[i] >= 0.0f)
      out.emplace_back("gradient.at." + std::to_string(i), num_text(mw.gradient_at[i]));
  }
  out.emplace_back("canvas.bind", mw.canvas_bind);
  const CanvasView &v = mw.canvas_view;
  out.emplace_back("canvas.view", mw.canvas_has_view ? num_text(static_cast<float>(v.x)) + "," +
                                                           num_text(static_cast<float>(v.y)) + "," +
                                                           num_text(static_cast<float>(v.w)) + "," +
                                                           num_text(static_cast<float>(v.h))
                                                     : std::string());
  out.emplace_back("canvas.fit", canvas_fit_name(mw.canvas_fit));
  out.emplace_back("canvas.y_up", mw.canvas_y_up ? "1" : "0");
  return out;
}

MainWindow read_main_window(cvc::app &app, const std::string &key,
                            const std::vector<std::pair<std::string, std::string>> &defaults,
                            std::vector<std::string> *warns) {
  const auto get = [&](std::string_view leaf) -> std::string {
    if (!key.empty()) {
      std::string v = read_or<std::string>(app, key + "." + std::string(leaf), std::string());
      if (!v.empty())
        return v;
    }
    for (const auto &[k, v] : defaults)
      if (k == leaf)
        return v;
    return std::string();
  };
  return main_window_from_leaves(get, warns);
}

void write_main_window(cvc::app &app, const std::string &key, const MainWindow &mw) {
  for (const auto &[leaf, text] : main_window_leaves(mw))
    write<std::string>(app, key + "." + leaf, text);
}

namespace {

// C:\... or C:/...: a path from a drive's root.
bool drive_path(std::string_view s) {
  return s.size() >= 3 && std::isalpha(static_cast<unsigned char>(s[0])) && s[1] == ':' &&
         (s[2] == '\\' || s[2] == '/');
}

int hex_digit(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

// A URI's path with its %XX escapes decoded; a '%' that starts no escape, and %00, stay as they
// are.
std::string percent_decoded(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size()) {
      const int hi = hex_digit(s[i + 1]), lo = hex_digit(s[i + 2]);
      if (hi >= 0 && lo >= 0 && (hi | lo) != 0) {
        out += static_cast<char>(hi * 16 + lo);
        i += 2;
        continue;
      }
    }
    out += s[i];
  }
  return out;
}

bool starts_with_nocase(std::string_view s, std::string_view prefix) {
  if (s.size() < prefix.size())
    return false;
  for (std::size_t i = 0; i < prefix.size(); ++i)
    if (std::tolower(static_cast<unsigned char>(s[i])) != prefix[i])
      return false;
  return true;
}

} // namespace

std::string main_window_source(std::string_view typed) {
  const auto trim = [](std::string_view s) {
    const char *ws = " \t\r\n\v\f";
    const std::size_t a = s.find_first_not_of(ws);
    if (a == std::string_view::npos)
      return std::string_view();
    return s.substr(a, s.find_last_not_of(ws) - a + 1);
  };
  std::string_view s = trim(typed);
  if (s.size() >= 2 && (s.front() == '"' || s.front() == '\'') && s.back() == s.front())
    s = trim(s.substr(1, s.size() - 2));
  if (s.empty())
    return std::string();
  // A file URI (RFC 8089): file:///C:/..., file://localhost/..., file:/..., the path escaped.
  if (starts_with_nocase(s, "file:")) {
    std::string_view path = s.substr(5);
    if (starts_with_nocase(path, "//localhost/"))
      path.remove_prefix(11);
    else if (path.substr(0, 2) == "//")
      path.remove_prefix(2);
    if (path.size() > 1 && path.front() == '/' && drive_path(path.substr(1)))
      path.remove_prefix(1); // /C:/... is C:/...
    if (!drive_path(path) && (path.empty() || path.front() != '/'))
      return std::string(s); // file://wall.png: beside the document, as §5.11 has it
    return "file://" + percent_decoded(path);
  }
  // A local path from a root: a drive's, a share's (\\host\share), or /.
  if (drive_path(s) || s.substr(0, 2) == "\\\\" || s.front() == '/')
    return "file://" + std::string(s);
  return std::string(s);
}

GradientStops gradient_stops(const MainWindow &mw) {
  GradientStops s;
  if (mw.gradient_colors.empty()) {
    s.colors = {kDefaultGradient[0], kDefaultGradient[1]};
  } else {
    s.colors = mw.gradient_colors;
  }
  if (s.colors.size() == 1) // one colour: flat
    s.colors.push_back(s.colors.front());
  const std::size_t n = s.colors.size();
  s.at.assign(n, -1.0f);
  for (std::size_t i = 0; i < n && i < mw.gradient_at.size(); ++i)
    s.at[i] = mw.gradient_at[i];
  if (s.at.front() < 0.0f)
    s.at.front() = 0.0f;
  if (s.at.back() < 0.0f)
    s.at.back() = 1.0f;
  // A place before an earlier one's is moved up to it.
  float hi = s.at.front();
  for (float &a : s.at)
    if (a >= 0.0f) {
      a = std::max(a, hi);
      hi = a;
    }
  // Unplaced runs spread evenly between their placed neighbours.
  for (std::size_t i = 1; i < n;) {
    if (s.at[i] >= 0.0f) {
      ++i;
      continue;
    }
    std::size_t j = i;
    while (s.at[j] < 0.0f)
      ++j; // the last is placed, so this stops
    const float a = s.at[i - 1], b = s.at[j];
    for (std::size_t k = i; k < j; ++k)
      s.at[k] = a + (b - a) * static_cast<float>(k - i + 1) / static_cast<float>(j - i + 1);
    i = j + 1;
  }
  return s;
}

float gradient_param(float angle_deg, float w, float h, float x, float y) {
  const double a = static_cast<double>(angle_deg) * 3.14159265358979323846 / 180.0;
  const double dx = std::sin(a), dy = -std::cos(a); // y down: 0 degrees points up
  const double len = std::abs(w * dx) + std::abs(h * dy);
  if (len <= 0.0)
    return 0.0f;
  const double cx = w * 0.5, cy = h * 0.5;
  return static_cast<float>(((x - cx) * dx + (y - cy) * dy) / len + 0.5);
}

std::array<float, 3> gradient_color(const GradientStops &s, float t) {
  if (s.colors.empty())
    return {0.0f, 0.0f, 0.0f};
  if (t <= s.at.front())
    return s.colors.front();
  if (t >= s.at.back())
    return s.colors.back();
  for (std::size_t i = 1; i < s.at.size(); ++i)
    if (t <= s.at[i]) {
      const float span = s.at[i] - s.at[i - 1];
      const float u = span > 0.0f ? (t - s.at[i - 1]) / span : 1.0f;
      std::array<float, 3> c;
      for (int k = 0; k < 3; ++k)
        c[k] = s.colors[i - 1][k] + (s.colors[i][k] - s.colors[i - 1][k]) * u;
      return c;
    }
  return s.colors.back();
}

std::vector<GradientPolygon> gradient_polygons(const GradientStops &s, float angle_deg, float w,
                                               float h) {
  std::vector<GradientPolygon> out;
  if (s.colors.empty() || w <= 0.0f || h <= 0.0f)
    return out;
  struct P {
    float x, y, t;
  };
  const auto t_at = [&](float x, float y) { return gradient_param(angle_deg, w, h, x, y); };
  const std::vector<P> rect = {
      {0.0f, 0.0f, t_at(0.0f, 0.0f)},
      {w, 0.0f, t_at(w, 0.0f)},
      {w, h, t_at(w, h)},
      {0.0f, h, t_at(0.0f, h)},
  };
  // The polygon's part where t >= lo (keep_above) or t <= lo: Sutherland-Hodgman against one
  // half-plane; t is affine in x and y, so it interpolates along each edge as they do.
  const auto clip = [](const std::vector<P> &poly, float lo, bool keep_above) {
    std::vector<P> res;
    const auto in = [&](const P &p) { return keep_above ? p.t >= lo : p.t <= lo; };
    for (std::size_t i = 0; i < poly.size(); ++i) {
      const P &a = poly[i];
      const P &b = poly[(i + 1) % poly.size()];
      const bool ia = in(a), ib = in(b);
      if (ia)
        res.push_back(a);
      if (ia != ib && b.t != a.t) {
        const float u = (lo - a.t) / (b.t - a.t);
        res.push_back({a.x + (b.x - a.x) * u, a.y + (b.y - a.y) * u, lo});
      }
    }
    return res;
  };
  const std::size_t n = s.colors.size();
  const auto emit = [&](const std::vector<P> &poly, const std::array<float, 3> &c0,
                        const std::array<float, 3> &c1, float lo, float hi) {
    if (poly.size() < 3)
      return;
    GradientPolygon g;
    for (const P &p : poly) {
      const float span = hi - lo;
      const float u = span > 0.0f ? std::clamp((p.t - lo) / span, 0.0f, 1.0f) : 0.0f;
      std::array<float, 3> c;
      for (int k = 0; k < 3; ++k)
        c[k] = c0[k] + (c1[k] - c0[k]) * u;
      g.push_back({p.x, p.y, c});
    }
    out.push_back(std::move(g));
  };
  // Before the first stop, flat in the first colour; between each pair, the blend; after the
  // last, flat in the last.
  emit(clip(rect, s.at.front(), false), s.colors.front(), s.colors.front(), 0.0f, 0.0f);
  for (std::size_t i = 1; i < n; ++i) {
    if (s.at[i] <= s.at[i - 1])
      continue; // a hard edge: no stretch between them
    emit(clip(clip(rect, s.at[i - 1], true), s.at[i], false), s.colors[i - 1], s.colors[i],
         s.at[i - 1], s.at[i]);
  }
  emit(clip(rect, s.at.back(), true), s.colors.back(), s.colors.back(), 0.0f, 0.0f);
  // Drop slivers: a polygon of no area (a stop exactly at a corner).
  std::erase_if(out, [](const GradientPolygon &g) {
    double area = 0.0;
    for (std::size_t i = 0; i < g.size(); ++i) {
      const GradientVertex &a = g[i], &b = g[(i + 1) % g.size()];
      area += static_cast<double>(a.x) * b.y - static_cast<double>(b.x) * a.y;
    }
    return std::abs(area) < 1e-6;
  });
  return out;
}

std::vector<ImageQuad> image_quads(MainWindowFit fit, float w, float h, float img_w, float img_h) {
  std::vector<ImageQuad> out;
  if (w <= 0.0f || h <= 0.0f || img_w <= 0.0f || img_h <= 0.0f)
    return out;
  switch (fit) {
  case MainWindowFit::Fill:
    out.push_back({0.0f, 0.0f, w, h, 0.0f, 0.0f, 1.0f, 1.0f});
    break;
  case MainWindowFit::Cover: {
    const float k = std::max(w / img_w, h / img_h);
    const float u = std::min(1.0f, w / (img_w * k)), v = std::min(1.0f, h / (img_h * k));
    const float u0 = (1.0f - u) * 0.5f, v0 = (1.0f - v) * 0.5f;
    out.push_back({0.0f, 0.0f, w, h, u0, v0, u0 + u, v0 + v});
    break;
  }
  case MainWindowFit::Contain: {
    const float k = std::min(w / img_w, h / img_h);
    const float sw = img_w * k, sh = img_h * k;
    const float x0 = (w - sw) * 0.5f, y0 = (h - sh) * 0.5f;
    out.push_back({x0, y0, x0 + sw, y0 + sh, 0.0f, 0.0f, 1.0f, 1.0f});
    break;
  }
  case MainWindowFit::Center: {
    // Each axis: the picture centred at its own size, cropped to the area where it is larger.
    const auto axis = [](float area, float img, float &p0, float &p1, float &t0, float &t1) {
      if (img <= area) {
        p0 = (area - img) * 0.5f;
        p1 = p0 + img;
        t0 = 0.0f;
        t1 = 1.0f;
      } else {
        p0 = 0.0f;
        p1 = area;
        t0 = (img - area) * 0.5f / img;
        t1 = 1.0f - t0;
      }
    };
    ImageQuad q;
    axis(w, img_w, q.x0, q.x1, q.u0, q.u1);
    axis(h, img_h, q.y0, q.y1, q.v0, q.v1);
    out.push_back(q);
    break;
  }
  case MainWindowFit::Tile: {
    float tw = img_w, th = img_h;
    // Too many tiles: a whole multiple of the picture's size per tile.
    const double count = std::ceil(w / tw) * std::ceil(h / th);
    if (count > kMaxTiles) {
      const float k = std::ceil(static_cast<float>(std::sqrt(count / kMaxTiles)));
      tw *= k;
      th *= k;
    }
    for (float y = 0.0f; y < h; y += th)
      for (float x = 0.0f; x < w; x += tw) {
        const float x1 = std::min(x + tw, w), y1 = std::min(y + th, h);
        out.push_back({x, y, x1, y1, 0.0f, 0.0f, (x1 - x) / tw, (y1 - y) / th});
      }
    break;
  }
  }
  return out;
}

} // namespace ariadne
} // namespace cvc

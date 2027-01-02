/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Real places, from OpenStreetMap (docs/roadmap/REAL-PLACES.md, sections 5 and 6): buildings seated
// on the terrain, streets draped over it, and its cells' surfaces. Every position is a whole
// centimetre of the world's frame from the start, so clipping, triangles and the files' numbers are
// exact, and the result is the same on every platform.

#include "real_place_osm.h"

#include "real_place_text.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cvc/core/text.h>
#include <cvc/world/geo.h>
#include <cvc/world/int_polygon.h>
#include <cvc/world/road_mesh.h>
#include <cvc/world/roads.h>
#include <cvc/world/surface.h>
#include <initializer_list>
#include <limits>
#include <map>
#include <string>
#include <tuple>
#include <utility>

namespace cvc {
namespace world {

namespace {

namespace ip = int_polygon;

constexpr std::int64_t kFarCm = 100000000; // int_polygon's range

double metres(std::int64_t cm) { return static_cast<double>(cm) / 100.0; }
std::int64_t to_cm(double m) { return std::llround(m * 100.0); }
std::shared_ptr<const std::string> bytes_of(std::string s) {
  return std::make_shared<const std::string>(std::move(s));
}

bool one_of(const std::string &v, std::initializer_list<const char *> names) {
  for (const char *n : names)
    if (v == n)
      return true;
  return false;
}

// A whole number from a tag ("-1", "2"), or `none`.
int whole(const std::string &v, int none) {
  double d = 0.0;
  if (v.empty() || !cvc::text::parse_number(v, d) || !(std::fabs(d) <= 1000.0) ||
      d != std::floor(d))
    return none;
  return static_cast<int>(d);
}

// ── The ground ──────────────────────────────────────────────────────────────────────────────────

class place {
public:
  place(const real_place_frame &f, const cvc::height_field &t) : _f(f), _t(t) {
    _box.lo = {to_cm(f.min_x), to_cm(f.min_y)};
    _box.hi = {to_cm(f.max_x), to_cm(f.max_y)};
  }
  const real_place_frame &frame() const { return _f; }
  const cvc::height_field &terrain() const { return _t; }
  const ip::box &box() const { return _box; }

  // The line in the world's centimetres. False when some of it is too far off to be placed.
  bool line(const std::vector<osm::position> &in, std::vector<ip::point> &out) const {
    out.clear();
    out.reserve(in.size());
    for (const osm::position &p : in) {
      const geo::lat_lon at{static_cast<double>(p.lat_e7) / 1e7,
                            static_cast<double>(p.lon_e7) / 1e7};
      if (std::fabs(at.lat) > 84.0 || std::fabs(at.lon - geo::utm_central_meridian(_f.zone)) > 20.0)
        return false;
      const geo::utm_point u = geo::to_utm(at, _f.zone, _f.north);
      const ip::point q{to_cm(u.easting - _f.origin_easting),
                        to_cm(u.northing - _f.origin_northing)};
      if (std::abs(q.x) > kFarCm || std::abs(q.y) > kFarCm)
        return false;
      out.push_back(q);
    }
    return true;
  }

  double height(double x, double y) const {
    return _t.height(std::min(std::max(x, _f.min_x), _f.max_x),
                     std::min(std::max(y, _f.min_y), _f.max_y));
  }

  // The ground's lowest and highest along the rings, sampled at least twice a cell, and, with
  // `within`, at the terrain's own samples inside them.
  void range(const ip::polygon &p, bool within, double &lo, double &hi) const {
    lo = std::numeric_limits<double>::infinity();
    hi = -lo;
    const auto take = [&](double z) {
      if (std::isfinite(z)) {
        lo = std::min(lo, z);
        hi = std::max(hi, z);
      }
    };
    const auto along = [&](const ip::ring &r) {
      for (std::size_t i = 0; i < r.size(); ++i) {
        const ip::point &a = r[i], &b = r[(i + 1) % r.size()];
        const double dx = metres(b.x - a.x), dy = metres(b.y - a.y);
        const int n = 1 + static_cast<int>(2.0 * std::sqrt(dx * dx + dy * dy) / _f.cell_m);
        for (int k = 0; k < n; ++k)
          take(height(metres(a.x) + dx * k / n, metres(a.y) + dy * k / n));
      }
    };
    along(p.outer);
    for (const ip::ring &h : p.holes)
      along(h);
    if (!within)
      return;
    std::vector<const ip::ring *> rings{&p.outer};
    for (const ip::ring &h : p.holes)
      rings.push_back(&h);
    spans(rings, 0, [&](int r, int c0, int c1) {
      for (int c = c0; c < c1; ++c)
        take(static_cast<double>(_t.height_at(r, c)));
    });
  }

  // f(row, c0, c1): the run of points c0 <= c < c1 of a row inside the rings by the even-odd rule.
  // The points are the terrain's samples (half = 0) or its cells' centres (half = 1).
  template <class F> void spans(const std::vector<const ip::ring *> &rings, int half, F f) const {
    const std::int64_t cell = std::int64_t(_f.cell_m) * 100;
    const int rows = _f.rows - half, cols = _f.cols - half;
    const std::int64_t x0 = _box.lo.x + half * cell / 2, y0 = _box.lo.y + half * cell / 2;
    // The first row (column) at or past v.
    const auto first = [cell](std::int64_t v, std::int64_t from, int n) {
      if (v <= from)
        return 0;
      return static_cast<int>(std::min<std::int64_t>(n, (v - from + cell - 1) / cell));
    };
    std::int64_t lo = std::numeric_limits<std::int64_t>::max(), hi = -lo;
    for (const ip::ring *r : rings)
      for (const ip::point &p : *r) {
        lo = std::min(lo, p.y);
        hi = std::max(hi, p.y);
      }
    if (lo > hi)
      return;
    const int r0 = first(lo, y0, rows), r1 = first(hi, y0, rows);
    std::vector<std::vector<double>> cuts(static_cast<std::size_t>(std::max(0, r1 - r0)));
    for (const ip::ring *r : rings)
      for (std::size_t i = 0; i < r->size(); ++i) {
        ip::point a = (*r)[i], b = (*r)[(i + 1) % r->size()];
        if (a.y == b.y)
          continue;
        if (a.y > b.y)
          std::swap(a, b);
        // Rows with a.y <= y < b.y, so a vertex on a row counts once.
        for (int k = std::max(r0, first(a.y, y0, rows)), e = std::min(r1, first(b.y, y0, rows));
             k < e; ++k) {
          const double t =
              static_cast<double>(y0 + k * cell - a.y) / static_cast<double>(b.y - a.y);
          cuts[static_cast<std::size_t>(k - r0)].push_back(static_cast<double>(a.x) +
                                                           t * static_cast<double>(b.x - a.x));
        }
      }
    for (std::size_t k = 0; k < cuts.size(); ++k) {
      std::vector<double> &x = cuts[k];
      std::sort(x.begin(), x.end());
      for (std::size_t i = 0; i + 1 < x.size(); i += 2) {
        const int c0 = first(static_cast<std::int64_t>(std::ceil(x[i])), x0, cols);
        const int c1 = first(static_cast<std::int64_t>(std::ceil(x[i + 1])), x0, cols);
        if (c0 < c1)
          f(r0 + static_cast<int>(k), c0, c1);
      }
    }
  }

  // f(row, column) for each cell whose centre is within `reach` metres of the segment.
  template <class F>
  void each_within(const ip::point &a, const ip::point &b, double reach, F f) const {
    const double cell = _f.cell_m;
    const double ax = metres(a.x), ay = metres(a.y), dx = metres(b.x) - ax, dy = metres(b.y) - ay;
    const auto index = [cell](double v, double from, int n) {
      const double k = std::floor((v - from) / cell);
      return static_cast<int>(std::min(std::max(k, -1.0), static_cast<double>(n)));
    };
    const int rows = _f.rows - 1, cols = _f.cols - 1;
    const int r0 = std::max(0, index(std::min(ay, ay + dy) - reach, _f.min_y, rows));
    const int r1 = std::min(rows - 1, index(std::max(ay, ay + dy) + reach, _f.min_y, rows));
    const int c0 = std::max(0, index(std::min(ax, ax + dx) - reach, _f.min_x, cols));
    const int c1 = std::min(cols - 1, index(std::max(ax, ax + dx) + reach, _f.min_x, cols));
    const double l2 = dx * dx + dy * dy;
    for (int r = r0; r <= r1; ++r)
      for (int c = c0; c <= c1; ++c) {
        const double px = _f.min_x + (c + 0.5) * cell - ax, py = _f.min_y + (r + 0.5) * cell - ay;
        const double t = l2 > 0.0 ? std::min(std::max((px * dx + py * dy) / l2, 0.0), 1.0) : 0.0;
        const double ex = px - t * dx, ey = py - t * dy;
        if (ex * ex + ey * ey <= reach * reach)
          f(r, c);
      }
  }

private:
  const real_place_frame &_f;
  const cvc::height_field &_t;
  ip::box _box;
};

// A closed way's or a multipolygon's areas. Empty for a line.
std::vector<ip::polygon> areas_of(const place &w, const osm::feature &f) {
  std::vector<std::vector<ip::point>> outer, inner;
  std::vector<ip::point> line;
  if (!f.relation) {
    if (f.nodes.size() < 4 || f.nodes.front() != f.nodes.back() || !w.line(f.line, line))
      return {};
    outer.push_back(line);
  } else {
    if (!f.is("type", "multipolygon") && !f.is("type", "boundary"))
      return {};
    for (const osm::member &m : f.members) {
      if (!w.line(m.line, line))
        return {}; // part of it is out of reach: its rings cannot close
      (m.role == "inner" ? inner : outer).push_back(line);
    }
  }
  return ip::assemble(outer, inner);
}

// ── Buildings (section 6) ───────────────────────────────────────────────────────────────────────

constexpr double kLevelM = 3.2, kRoofM = 1.0;
constexpr double kSinkM = 0.3; // the walls' feet, this far below the lowest ground around them

// "height_rules": "osm_v1" — a building's height (m) when OSM has none, by its `building` value.
double default_height(const std::string &kind) {
  if (one_of(kind, {"house", "detached", "semidetached_house", "terrace", "farm", "bungalow"}))
    return 7.0;
  if (one_of(kind, {"garage", "garages", "carport", "shed", "hut", "cabin", "kiosk", "greenhouse",
                    "roof", "static_caravan", "toilets", "service"}))
    return 3.0;
  if (one_of(kind, {"apartments", "dormitory", "hotel", "hospital", "office", "government"}))
    return 15.0;
  if (one_of(kind,
             {"commercial", "retail", "industrial", "warehouse", "supermarket", "school",
              "university", "college", "public", "civic", "parking", "train_station", "hangar"}))
    return 10.0;
  if (one_of(kind, {"church", "cathedral", "chapel", "mosque", "synagogue", "temple", "stadium",
                    "grandstand"}))
    return 12.0;
  return 6.0; // "yes" and the rest
}

struct building {
  const osm::feature *of = nullptr;
  std::vector<ip::polygon> parts; // in the box
  std::uint16_t surface = 0;
  double height = 0.0;
  const char *source = "default";
  int levels = 0; // 0: not given
  double min_height = 0.0;
  double ground = 0.0, top = 0.0;
  std::int64_t area2_cm = 0;
  std::size_t triangles = 0;
};

std::uint16_t building_surface(const surface_registry &reg, const osm::feature &f) {
  const std::string m = f.tag("building:material");
  const char *name = "building_concrete";
  if (one_of(m, {"brick", "bricks", "brickwork"}))
    name = "building_brick";
  else if (one_of(m, {"glass", "mirror"}))
    name = "building_glass";
  else if (one_of(m, {"metal", "steel", "metal_plates", "tin"}))
    name = "building_metal";
  return reg.by_name(name);
}

// The building's height, where it starts, and where they came from.
void set_heights(building &b) {
  const osm::feature &f = *b.of;
  double v = 0.0;
  const auto number = [&](const char *key, double most) {
    return cvc::text::parse_number(f.tag(key), v) && std::isfinite(v) && v > 0.0 && v <= most;
  };
  if (number("building:levels", 300.0))
    b.levels = std::max(1, static_cast<int>(std::floor(v)));
  const double by_levels = b.levels ? v * kLevelM + kRoofM : 0.0;
  if (osm::parse_length(f.tag("height"), v) && v >= 1.0 && v <= 1000.0) {
    b.height = v;
    b.source = "height";
  } else if (b.levels) {
    b.height = by_levels;
    b.source = "levels";
  } else {
    b.height = default_height(f.tag("building"));
  }
  if (osm::parse_length(f.tag("min_height"), v))
    b.min_height = v;
  else if (number("building:min_level", 300.0))
    b.min_height = v * kLevelM;
  else if (one_of(f.tag("building"), {"roof", "carport"}))
    b.min_height = b.height - 0.3; // open below: a slab on nothing
  if (!(b.min_height < b.height))
    b.min_height = 0.0;
  b.height = metres(to_cm(b.height));
  b.min_height = metres(to_cm(b.min_height));
}

// One building's walls, roof and, lifted off the ground, its underside.
void add_building(cvc::geometry &g, building &b, double foot, const surface_registry &reg) {
  const surface_class &s = reg[b.surface];
  // A shade of its own, from its id, so neighbours of one material can be told apart.
  const std::uint32_t h = static_cast<std::uint32_t>(b.of->id) * 2654435761u;
  const double shade = 0.85 + 0.3 * static_cast<double>(h >> 24) / 255.0;
  cvc::geometry::color_t wall, roof;
  for (int k = 0; k < 3; ++k) {
    wall[k] = std::min(1.0, static_cast<double>(s.albedo[k]) * shade);
    roof[k] = wall[k] * 0.8;
  }
  const std::size_t before = g.const_tris().size();
  const auto vertex = [&](const ip::point &p, double z, double nx, double ny, double nz,
                          const cvc::geometry::color_t &c) {
    cvc::geometry::point_t v;
    v[0] = metres(p.x);
    v[1] = metres(p.y);
    v[2] = z;
    cvc::geometry::normal_t n;
    n[0] = nx;
    n[1] = ny;
    n[2] = nz;
    g.points().push_back(v);
    g.normals().push_back(n);
    g.colors().push_back(c);
    return static_cast<cvc::geometry::index_t>(g.const_points().size() - 1);
  };
  const auto face = [&](cvc::geometry::index_t i, cvc::geometry::index_t j,
                        cvc::geometry::index_t k) {
    cvc::geometry::tri_t t;
    t[0] = i;
    t[1] = j;
    t[2] = k;
    g.tris().push_back(t);
    g.face_materials().push_back(b.surface);
  };
  for (const ip::polygon &p : b.parts) {
    const ip::triangles t = ip::triangulate(p);
    const auto cap = [&](double z, bool up) {
      const cvc::geometry::index_t base = g.const_points().size();
      for (const ip::point &q : t.vertices)
        vertex(q, z, 0.0, 0.0, up ? 1.0 : -1.0, roof);
      for (const auto &f : t.faces)
        face(base + f[0], base + (up ? f[1] : f[2]), base + (up ? f[2] : f[1]));
    };
    // The outer ring runs counterclockwise and the holes clockwise, so a wall's outside is on the
    // right of each edge.
    const auto walls = [&](const ip::ring &r) {
      for (std::size_t i = 0; i < r.size(); ++i) {
        const ip::point &a = r[i], &c = r[(i + 1) % r.size()];
        const double dx = metres(c.x - a.x), dy = metres(c.y - a.y);
        const double l = std::sqrt(dx * dx + dy * dy);
        const double nx = dy / l, ny = -dx / l;
        const cvc::geometry::index_t v0 = vertex(a, foot, nx, ny, 0.0, wall);
        vertex(c, foot, nx, ny, 0.0, wall);
        vertex(c, b.top, nx, ny, 0.0, wall);
        vertex(a, b.top, nx, ny, 0.0, wall);
        face(v0, v0 + 1, v0 + 2);
        face(v0, v0 + 2, v0 + 3);
      }
    };
    cap(b.top, true);
    walls(p.outer);
    for (const ip::ring &h2 : p.holes)
      walls(h2);
    if (b.min_height > 0.0)
      cap(foot, false);
  }
  b.triangles = g.const_tris().size() - before;
}

void make_buildings(const place &w, const osm::extract &e, real_place_layers &out,
                    std::size_t &count) {
  const surface_registry &reg = surface_registry::builtin();
  std::vector<building> all;
  std::size_t skipped = 0;
  for (const osm::feature &f : e.features) {
    const std::string kind = f.tag("building");
    if (kind.empty() || one_of(kind, {"no", "entrance", "proposed", "construction", "razed",
                                      "demolished", "ruins", "destroyed"}))
      continue;
    if (f.is("location", "underground") || whole(f.tag("layer"), 0) < 0)
      continue;
    building b;
    b.of = &f;
    bool sound = true;
    for (const ip::polygon &p : areas_of(w, f)) {
      const ip::polygon c = ip::clip(p, w.box());
      if (c.outer.empty())
        continue;
      bool simple = ip::is_simple(p.outer);
      for (const ip::ring &h : p.holes)
        simple = simple && ip::is_simple(h);
      if (!simple) { // first: a ring that crosses itself can have no area
        sound = false;
        continue;
      }
      if (ip::area2(c) < 20000) // under a square metre in the box is no building
        continue;
      if (ip::triangulate(c).faces.empty()) {
        sound = false;
        continue;
      }
      b.area2_cm += ip::area2(c);
      b.parts.push_back(c);
    }
    skipped += !sound;
    if (b.parts.empty())
      continue;
    b.surface = building_surface(reg, f);
    set_heights(b);
    all.push_back(std::move(b));
  }
  // By surface, as buildings.glb keeps its faces: a row's triangles follow the last row's.
  std::stable_sort(all.begin(), all.end(),
                   [](const building &a, const building &b) { return a.surface < b.surface; });

  auto g = std::make_shared<cvc::geometry>();
  std::string rows;
  for (building &b : all) {
    double lo = std::numeric_limits<double>::infinity(), hi = -lo;
    for (const ip::polygon &p : b.parts) {
      double a, z;
      w.range(p, true, a, z);
      lo = std::min(lo, a);
      hi = std::max(hi, z);
    }
    // It stands on its lowest ground (rounded down), and its walls reach below it. A roof stays
    // clear of the ground on a slope steeper than the building is high.
    b.ground = metres(static_cast<std::int64_t>(std::floor(lo * 100.0)));
    b.top = metres(to_cm(std::max(b.ground + b.height, hi + 2.0)));
    const double foot = b.min_height > 0.0 ? b.top - (b.height - b.min_height) : b.ground - kSinkM;
    add_building(*g, b, foot, reg);
    rows += std::string(rows.empty() ? "\n    " : ",\n    ") + "[" + json_string(b.of->name()) +
            "," + cm_text(to_cm(b.height)) + "," + json_string(b.source) + "," +
            std::to_string(b.levels) + "," + cm_text(to_cm(b.min_height)) + "," +
            scaled_text(b.area2_cm / 200, 2) + "," + cm_text(to_cm(b.ground)) + "," +
            cm_text(to_cm(b.top)) + "," + json_string(reg[b.surface].name) + "," +
            std::to_string(b.triangles) + "]";
  }
  count = all.size();
  if (!all.empty())
    out.buildings = g;
  out.extra["buildings.json"] = bytes_of(
      "{\n  \"height_rules\": \"osm_v1\",\n  \"skipped\": " + std::to_string(skipped) +
      ",\n  \"fields\": [\"osm\",\"height\",\"height_source\",\"levels\",\"min_height\",\"area\","
      "\"ground\",\"top\",\"surface\",\"triangles\"],\n  \"buildings\": [" +
      rows + (rows.empty() ? "]" : "\n  ]") + "\n}\n");
}

// ── Streets (sections 5 and 6) ──────────────────────────────────────────────────────────────────

struct street {
  const osm::feature *of = nullptr;
  const char *mode = "vehicle"; // vehicle, foot or both
  road_class kind = road_class::local;
  double width = 0.0;
  const char *width_source = "class";
  int oneway = 0; // 1: in the segments' direction; -1: against it
  bool bridge = false, tunnel = false;
  int layer = 0, lanes = 0; // lanes 0: not given
  std::uint16_t surface = 0;
  bool draped() const { return !bridge && !tunnel; }
};

std::uint16_t street_surface(const surface_registry &reg, const osm::feature &f, bool foot) {
  const std::string s = f.tag("surface"), h = f.tag("highway");
  const char *name = foot ? "concrete_ext" : "asphalt";
  if (one_of(s, {"asphalt", "paved", "chipseal"}))
    name = "asphalt";
  else if (one_of(s, {"concrete", "concrete:plates", "concrete:lanes", "paving_stones", "sett",
                      "cobblestone", "bricks", "brick"}))
    name = "concrete_ext";
  else if (one_of(s, {"gravel", "fine_gravel", "compacted", "pebblestone"}))
    name = "gravel";
  else if (one_of(s, {"unpaved", "dirt", "earth", "ground", "mud", "grass", "sand", "woodchips"}) ||
           (s.empty() && one_of(h, {"path", "track", "bridleway"})))
    name = "dirt";
  return reg.by_name(name);
}

// A way as a street; false for one that is not (or not yet, or no longer) there to use.
bool street_of(const surface_registry &reg, const osm::feature &f, street &s) {
  std::string h = f.tag("highway");
  if (h.empty() || f.relation || f.is("area", "yes"))
    return false;
  if (h.size() > 5 && h.compare(h.size() - 5, 5, "_link") == 0)
    h.resize(h.size() - 5);
  s.of = &f;
  double lane = 3.5;
  if (one_of(h, {"motorway", "trunk", "primary"})) {
    s.kind = road_class::arterial;
    s.width = h == "motorway" ? 11.0 : 10.5;
  } else if (one_of(h, {"secondary", "tertiary"})) {
    s.kind = road_class::collector;
    s.width = h == "secondary" ? 9.0 : 8.0;
  } else if (one_of(h, {"unclassified", "residential", "road", "busway"})) {
    s.width = 7.0;
  } else if (h == "living_street") {
    s.width = 5.0;
    s.mode = "both";
  } else if (h == "service") {
    s.width = one_of(f.tag("service"), {"driveway", "alley"}) ? 3.0 : 4.5;
    lane = 3.0;
  } else if (h == "track") {
    s.width = 3.0;
    s.mode = "both";
  } else if (one_of(h, {"footway", "path", "steps", "pedestrian", "cycleway", "bridleway"})) {
    s.width = h == "pedestrian" ? 4.0 : h == "cycleway" ? 2.5 : h == "path" ? 1.2 : 1.5;
    s.mode = "foot";
  } else {
    return false; // construction, proposed, platform, corridor, elevator, raceway, ...
  }
  const bool foot = std::string(s.mode) == "foot";
  s.lanes = std::min(20, std::max(0, whole(f.tag("lanes"), 0)));
  double v = 0.0;
  if (osm::parse_length(f.tag("width"), v) && v >= 0.5 && v <= 60.0) {
    s.width = v;
    s.width_source = "width";
  } else if (s.lanes > 0 && !foot) {
    s.width = s.lanes * lane;
    s.width_source = "lanes";
  }
  s.width = metres(to_cm(s.width));
  const std::string one = f.tag("oneway");
  if (one == "-1" || one == "reverse")
    s.oneway = -1;
  else if (one_of(one, {"yes", "true", "1"}) ||
           (one.empty() &&
            (h == "motorway" || one_of(f.tag("junction"), {"roundabout", "circular"}))))
    s.oneway = 1;
  const std::string b = f.tag("bridge"), t = f.tag("tunnel");
  s.bridge = !b.empty() && b != "no";
  s.tunnel = (!t.empty() && t != "no") || f.is("location", "underground");
  s.layer = whole(f.tag("layer"), 0);
  s.surface = street_surface(reg, f, foot);
  return true;
}

struct street_piece {
  int a = 0, b = 0; // nodes
  std::size_t way = 0;
};

struct street_map {
  std::vector<street> ways; // those with a piece in the box
  std::vector<ip::point> nodes;
  std::vector<street_piece> pieces;
};

street_map make_street_map(const place &w, const osm::extract &e) {
  const surface_registry &reg = surface_registry::builtin();
  const ip::box &box = w.box();
  street_map m;
  std::map<std::int64_t, int> by_id; // an OSM node in the box
  std::vector<ip::point> line;
  for (const osm::feature &f : e.features) {
    street s;
    if (!street_of(reg, f, s) || !w.line(f.line, line))
      continue;
    const std::size_t way = m.ways.size();
    bool any = false;
    const auto node = [&](std::size_t i) {
      const auto [it, made] = by_id.emplace(f.nodes[i], static_cast<int>(m.nodes.size()));
      if (made)
        m.nodes.push_back(line[i]);
      return it->second;
    };
    for (std::size_t i = 0; i + 1 < line.size(); ++i) {
      const ip::point &p = line[i], &q = line[i + 1];
      const bool pin = box.contains(p), qin = box.contains(q);
      if (p == q) { // one place, so one node, whichever of the two a street meets
        if (pin && f.nodes[i] != f.nodes[i + 1])
          by_id.emplace(f.nodes[i + 1], node(i));
        continue;
      }
      int a, b;
      if (pin && qin) {
        a = node(i);
        b = node(i + 1);
      } else {
        // Liang and Barsky: the part of p + t (q - p) in the box. A new end where it is cut.
        double t0 = 0.0, t1 = 1.0;
        const double dx = static_cast<double>(q.x - p.x), dy = static_cast<double>(q.y - p.y);
        bool in = true;
        const auto edge = [&](double d, double room) {
          if (d == 0.0) {
            in = in && room >= 0.0;
          } else if (d < 0.0) {
            t0 = std::max(t0, room / d);
          } else {
            t1 = std::min(t1, room / d);
          }
        };
        edge(-dx, static_cast<double>(p.x - box.lo.x));
        edge(dx, static_cast<double>(box.hi.x - p.x));
        edge(-dy, static_cast<double>(p.y - box.lo.y));
        edge(dy, static_cast<double>(box.hi.y - p.y));
        if (!in || !(t0 < t1))
          continue;
        const auto at = [&](double t) {
          const auto held = [](std::int64_t v, std::int64_t lo, std::int64_t hi) {
            return std::min(std::max(v, lo), hi);
          };
          return ip::point{held(p.x + std::llround(t * dx), box.lo.x, box.hi.x),
                           held(p.y + std::llround(t * dy), box.lo.y, box.hi.y)};
        };
        const ip::point pc = pin ? p : at(t0), qc = qin ? q : at(t1);
        if (pc == qc)
          continue;
        const auto cut = [&](const ip::point &c) {
          m.nodes.push_back(c);
          return static_cast<int>(m.nodes.size() - 1);
        };
        a = pin ? node(i) : cut(pc);
        b = qin ? node(i + 1) : cut(qc);
      }
      if (a == b || m.nodes[std::size_t(a)] == m.nodes[std::size_t(b)])
        continue;
      m.pieces.push_back({a, b, way});
      any = true;
    }
    if (any)
      m.ways.push_back(s);
  }
  return m;
}

// The pieces `keep` takes as a network of their own, each node's degree counted in it.
template <class Keep> road_network network_of(const street_map &m, double half, Keep keep) {
  road_network n;
  n.half = half;
  std::vector<int> index(m.nodes.size(), -1);
  const auto node = [&](int i) {
    int &k = index[static_cast<std::size_t>(i)];
    if (k < 0) {
      k = static_cast<int>(n.nodes.size());
      road_node r;
      r.x = metres(m.nodes[static_cast<std::size_t>(i)].x);
      r.y = metres(m.nodes[static_cast<std::size_t>(i)].y);
      n.nodes.push_back(r);
    }
    ++n.nodes[static_cast<std::size_t>(k)].degree;
    return k;
  };
  for (const street_piece &p : m.pieces) {
    const street &s = m.ways[p.way];
    if (!keep(s))
      continue;
    road_segment r;
    r.a = node(p.a);
    r.b = node(p.b);
    r.width = s.width;
    r.kind = s.kind;
    r.arterial = s.kind == road_class::arterial;
    n.segments.push_back(r);
  }
  return n;
}

// The street surfaces on the terrain, one network per surface: dirt lowest and asphalt on top, so a
// path that crosses a street passes under its pavement. Bridges and tunnels are left out: on the
// terrain a bridge would run along the valley's floor (RP7 draws them).
std::shared_ptr<cvc::geometry> make_road_mesh(const place &w, const street_map &m, double half) {
  const surface_registry &reg = surface_registry::builtin();
  auto g = std::make_shared<cvc::geometry>();
  double lift = 0.06;
  for (const char *name : {"dirt", "gravel", "concrete_ext", "asphalt"}) {
    const std::uint16_t id = reg.by_name(name);
    const road_network n =
        network_of(m, half, [&](const street &s) { return s.draped() && s.surface == id; });
    if (!n.empty()) {
      road_mesh_params p;
      p.lift = lift;
      p.sample_step = std::max(2.0, static_cast<double>(w.frame().cell_m));
      p.skirt_depth = 0.5;
      p.centerline = id == reg.by_name("asphalt");
      p.centerline_min_width = 6.5; // no stripe on a driveway or an alley
      for (int k = 0; k < 3; ++k)
        p.local_rgb[k] = p.arterial_rgb[k] =
            p.centerline ? 0.27 : static_cast<double>(reg[id].albedo[k]);
      cvc::geometry r = extrude_roads(n, p, [&](double x, double y) { return w.height(x, y); });
      r.face_materials().assign(r.const_tris().size(), id);
      g->merge(r);
    }
    lift += 0.02;
  }
  return g->const_tris().empty() ? nullptr : g;
}

void write_streets(const street_map &m, double half, std::size_t buildings,
                   real_place_layers &out) {
  // streets.json, as a generated world's (world_bundle.cpp), and roads.json beside it: what its
  // fixed rows have no room for.
  std::vector<int> degree(m.nodes.size(), 0);
  double length = 0.0;
  std::string segments, of;
  for (std::size_t i = 0; i < m.pieces.size(); ++i) {
    const street_piece &p = m.pieces[i];
    const street &s = m.ways[p.way];
    ++degree[static_cast<std::size_t>(p.a)];
    ++degree[static_cast<std::size_t>(p.b)];
    const ip::point &a = m.nodes[std::size_t(p.a)], &b = m.nodes[std::size_t(p.b)];
    const double dx = metres(b.x - a.x), dy = metres(b.y - a.y);
    length += std::sqrt(dx * dx + dy * dy);
    segments += std::string(i ? ",\n    " : "\n    ") + "[" + std::to_string(p.a) + "," +
                std::to_string(p.b) + "," + cm_text(to_cm(s.width)) + "," +
                std::to_string(static_cast<int>(s.kind)) + "," +
                (s.kind == road_class::arterial ? "true" : "false") + "]";
    of += (i % 20 ? "," : i ? ",\n    " : "\n    ") + std::to_string(p.way);
  }
  std::string nodes;
  for (std::size_t i = 0; i < m.nodes.size(); ++i)
    nodes += std::string(i ? ",\n    " : "\n    ") + "[" + cm_text(m.nodes[i].x) + "," +
             cm_text(m.nodes[i].y) + "," + std::to_string(degree[i]) + "]";
  const auto close = [](const std::string &rows) { return rows.empty() ? "]" : "\n  ]"; };
  out.extra["streets.json"] = bytes_of(
      "{\n  \"half\": " + cm_text(to_cm(half)) +
      ",\n  \"buildings\": " + std::to_string(buildings) +
      ",\n  \"archetypes\": false,\n  \"districts\": 0,\n  \"road_length\": " +
      cm_text(to_cm(length)) +
      ",\n  \"fields\": [\"a\",\"b\",\"width\",\"class\",\"arterial\"],\n  \"nodes\": [" + nodes +
      close(nodes) + ",\n  \"segments\": [" + segments + close(segments) + "\n}\n");

  const surface_registry &reg = surface_registry::builtin();
  std::string ways;
  for (std::size_t i = 0; i < m.ways.size(); ++i) {
    const street &s = m.ways[i];
    ways += std::string(i ? ",\n    " : "\n    ") + "[" + json_string(s.of->name()) + "," +
            json_string(s.of->tag("highway")) + "," + json_string(s.of->tag("name")) + "," +
            json_string(s.mode) + "," + std::to_string(s.oneway) + "," +
            (s.bridge ? "true" : "false") + "," + (s.tunnel ? "true" : "false") + "," +
            std::to_string(s.layer) + "," + std::to_string(s.lanes) + "," +
            json_string(s.width_source) + "," + json_string(reg[s.surface].name) + "]";
  }
  out.extra["roads.json"] = bytes_of(
      "{\n  \"fields\": [\"osm\",\"highway\",\"name\",\"mode\",\"oneway\",\"bridge\",\"tunnel\","
      "\"layer\",\"lanes\",\"width_source\",\"surface\"],\n  \"ways\": [" +
      ways + close(ways) + ",\n  \"segments\": [" + of + close(of) + "\n}\n");
}

// ── The ground's surfaces and the water (section 5) ─────────────────────────────────────────────

struct cover {
  int rank = 0; // painted in this order
  const char *surface = "";
  bool water = false;
};

// What an area's tags say is on the ground. False for one that says nothing of it (residential,
// commercial: what is there is a mix).
bool cover_of(const osm::feature &f, cover &c) {
  const std::string natural = f.tag("natural"), landuse = f.tag("landuse"),
                    leisure = f.tag("leisure"), waterway = f.tag("waterway");
  if (whole(f.tag("layer"), 0) < 0 || f.is("location", "underground") || f.is("tunnel", "culvert"))
    return false;
  if (natural == "water" || waterway == "riverbank" || waterway == "dock" ||
      landuse == "reservoir" || leisure == "swimming_pool") {
    c = {3, "water_deep", true};
    return true;
  }
  if (f.is("amenity", "parking") && !one_of(f.tag("parking"), {"underground", "multi-storey"})) {
    c = {4, "asphalt", false};
    return true;
  }
  if (one_of(f.tag("highway"), {"pedestrian", "footway"}) && f.is("area", "yes")) {
    c = {4, "concrete_ext", false};
    return true;
  }
  if (one_of(natural, {"wood", "grassland"}) ||
      one_of(leisure, {"park", "garden", "golf_course", "pitch", "playground", "dog_park",
                       "nature_reserve", "common"})) {
    c = {2, "grass", false};
  } else if (one_of(natural, {"scrub", "heath"})) {
    c = {2, "bush_cover", false};
  } else if (one_of(natural, {"beach", "sand", "shoal"})) {
    c = {2, "sand", false};
  } else if (one_of(natural, {"bare_rock", "rock"})) {
    c = {2, "bare_rock", false};
  } else if (one_of(natural, {"scree", "shingle"})) {
    c = {2, "gravel", false};
  } else if (natural == "wetland" || natural == "mud") {
    c = {2, "mud", false};
  } else if (one_of(landuse, {"grass", "forest", "meadow", "cemetery", "recreation_ground",
                              "village_green", "orchard", "vineyard", "flowerbed"})) {
    c = {1, "grass", false};
  } else if (one_of(landuse, {"farmland", "brownfield", "construction", "landfill"})) {
    c = {1, "dirt", false};
  } else if (landuse == "quarry") {
    c = {1, "gravel", false};
  } else {
    return false;
  }
  return true;
}

// A stream's width when OSM has none (m); 0: not open water.
double stream_width(const osm::feature &f) {
  const std::string w = f.tag("waterway");
  const std::string t = f.tag("tunnel");
  if ((!t.empty() && t != "no") || whole(f.tag("layer"), 0) < 0 || f.is("intermittent", "yes"))
    return 0.0;
  const double usual = w == "river"                    ? 5.0
                       : w == "canal"                  ? 6.0
                       : w == "stream"                 ? 2.0
                       : one_of(w, {"ditch", "drain"}) ? 1.0
                                                       : 0.0;
  double v = 0.0;
  if (usual > 0.0 && osm::parse_length(f.tag("width"), v) && v >= 0.5 && v <= 500.0)
    return v;
  return usual;
}

void make_surfaces(const place &w, const osm::extract &e, const street_map &m,
                   real_place_layers &out) {
  const surface_registry &reg = surface_registry::builtin();
  const std::size_t cols = static_cast<std::size_t>(w.frame().cols - 1);
  const std::size_t cells = static_cast<std::size_t>(w.frame().rows - 1) * cols;
  std::vector<cvc::face_material_t> ids(cells, reg.by_name("dirt"));
  const auto at = [&](int r, int c) -> cvc::face_material_t & {
    return ids[static_cast<std::size_t>(r) * cols + static_cast<std::size_t>(c)];
  };

  struct area {
    cover on;
    const osm::feature *of;
    ip::polygon shape;
    std::int64_t size2;
  };
  std::vector<area> areas;
  for (const osm::feature &f : e.features) {
    cover c;
    if (!cover_of(f, c))
      continue;
    for (ip::polygon &p : areas_of(w, f)) {
      const std::int64_t size = ip::area2(p);
      areas.push_back({c, &f, std::move(p), size});
    }
  }
  // The larger first, so a pitch in a park is drawn over it. The features are in id order already.
  std::stable_sort(areas.begin(), areas.end(), [](const area &a, const area &b) {
    return a.on.rank != b.on.rank ? a.on.rank < b.on.rank : a.size2 > b.size2;
  });

  const cvc::face_material_t shallow = reg.by_name("water_shallow"),
                             deep = reg.by_name("water_deep");
  const auto paint_streams = [&] {
    std::vector<ip::point> line;
    for (const osm::feature &f : e.features) {
      const double width = f.relation ? 0.0 : stream_width(f);
      if (width <= 0.0 || !w.line(f.line, line))
        continue;
      for (std::size_t i = 0; i + 1 < line.size(); ++i)
        w.each_within(line[i], line[i + 1], width / 2.0, [&](int r, int c) { at(r, c) = shallow; });
    }
  };
  // Within a metre of the shore, or the cells along it where those are larger.
  const double shore = std::max(1.0, 0.5 * w.frame().cell_m);
  std::string bodies;
  bool streams = false;
  for (const area &a : areas) {
    if (!streams && a.on.rank >= 3) { // under the water areas, over the land
      paint_streams();
      streams = true;
    }
    std::vector<const ip::ring *> rings{&a.shape.outer};
    for (const ip::ring &h : a.shape.holes)
      rings.push_back(&h);
    const cvc::face_material_t id = reg.by_name(a.on.surface);
    w.spans(rings, 1, [&](int r, int c0, int c1) {
      for (int c = c0; c < c1; ++c)
        at(r, c) = id;
    });
    if (!a.on.water)
      continue;
    for (const ip::ring *r : rings)
      for (std::size_t i = 0; i < r->size(); ++i)
        w.each_within((*r)[i], (*r)[(i + 1) % r->size()], shore, [&](int row, int c) {
          if (at(row, c) == deep)
            at(row, c) = shallow;
        });
    if (a.of->is("leisure", "swimming_pool"))
      continue;
    const ip::polygon in = ip::clip(a.shape, w.box());
    if (in.outer.empty())
      continue;
    double lo, hi;
    w.range(in, false, lo, hi);
    const auto ring_text = [](const ip::ring &r) {
      std::string s = "[";
      for (std::size_t i = 0; i < r.size(); ++i)
        s += std::string(i ? "," : "") + "[" + cm_text(r[i].x) + "," + cm_text(r[i].y) + "]";
      return s + "]";
    };
    std::string shape = ring_text(in.outer);
    for (const ip::ring &h : in.holes)
      shape += "," + ring_text(h);
    const std::string kind = !a.of->tag("water").empty()        ? a.of->tag("water")
                             : a.of->is("landuse", "reservoir") ? std::string("reservoir")
                             : !a.of->tag("waterway").empty()   ? a.of->tag("waterway")
                                                                : std::string("water");
    bodies += std::string(bodies.empty() ? "\n    " : ",\n    ") +
              "{\"osm\":" + json_string(a.of->name()) +
              ",\"name\":" + json_string(a.of->tag("name")) + ",\"kind\":" + json_string(kind) +
              ",\"level\":" + cm_text(static_cast<std::int64_t>(std::floor(lo * 100.0))) +
              ",\"area\":" + scaled_text(ip::area2(in) / 200, 2) + ",\"rings\":[" + shape + "]}";
  }
  if (!streams)
    paint_streams();

  // The streets, each at its own width: unpaved, then footways, then what is driven on.
  for (const char *name : {"dirt", "gravel", "concrete_ext", "asphalt"}) {
    const std::uint16_t id = reg.by_name(name);
    for (const street_piece &p : m.pieces) {
      const street &s = m.ways[p.way];
      if (s.draped() && s.surface == id)
        w.each_within(m.nodes[std::size_t(p.a)], m.nodes[std::size_t(p.b)], s.width / 2.0,
                      [&](int r, int c) { at(r, c) = id; });
    }
  }
  out.surfaces = std::move(ids);
  out.extra["water_bodies.json"] =
      bytes_of("{\n  \"water_bodies\": [" + bodies + (bodies.empty() ? "]" : "\n  ]") + "\n}\n");
}

} // namespace

real_place_layers real_place_layers_of(const real_place_params &p, const real_place_frame &f,
                                       const osm::extract &e, const cvc::height_field &terrain) {
  const place w(f, terrain);
  const double half = std::max({std::fabs(f.min_x), std::fabs(f.min_y), f.max_x, f.max_y});
  real_place_layers out;
  std::size_t buildings = 0;
  if (p.buildings)
    make_buildings(w, e, out, buildings);
  street_map m;
  if (p.streets || p.surfaces) // the ground is paved under them, drawn or not
    m = make_street_map(w, e);
  if (p.streets) {
    out.roads = make_road_mesh(w, m, half);
    write_streets(m, half, buildings, out);
  }
  if (p.surfaces)
    make_surfaces(w, e, m, out);
  return out;
}

} // namespace world
} // namespace cvc

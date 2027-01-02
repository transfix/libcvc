/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// What a real place's OpenStreetMap layers stand on (docs/roadmap/REAL-PLACES.md, RP3): reading an
// Overpass reply (cvc/world/osm.h) and the integer polygons (cvc/world/int_polygon.h).

#include <cstdint>
#include <cstdlib>
#include <cvc/world/int_polygon.h>
#include <cvc/world/osm.h>
#include <gtest/gtest.h>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace osm = cvc::world::osm;
namespace ip = cvc::world::int_polygon;

// ── the reply ──────────────────────────────────────────────────────────────────────────────────

namespace {

constexpr char kReply[] = R"({
  "version": 0.6, "generator": "Overpass API",
  "osm3s": {"timestamp_osm_base": "2026-12-26T00:00:00Z", "copyright": "..."},
  "elements": [
    {"type": "relation", "id": 7, "bounds": {"minlat": 1, "minlon": 2, "maxlat": 3, "maxlon": 4},
     "members": [
       {"type": "way", "ref": 70, "role": "outer", "geometry": [{"lat": 1, "lon": 2}, {"lat": 1.5, "lon": 2}]},
       {"type": "node", "ref": 71, "role": "label", "lat": 1, "lon": 2},
       {"type": "way", "ref": 72, "role": "inner", "geometry": [null, {"lat": 1.5, "lon": 2}]}],
     "tags": {"type": "multipolygon"}},
    {"type": "way", "id": 9, "nodes": [1, 2], "geometry": [{"lat": 30.2599999, "lon": -97.75}, {"lat": -0.0000001, "lon": 0}],
     "tags": {"name": "Caf\u00e9 \"A\"\/B \ud83d\ude00", "highway": "service"}},
    {"type": "way", "id": 3, "nodes": [1, 2], "geometry": [{"lat": 30, "lon": -97}, {"lat": 30.1, "lon": -97}]},
    {"type": "way", "id": 4, "nodes": [1, 2], "geometry": [null, {"lat": 30.1, "lon": -97}]},
    {"type": "way", "id": 3, "nodes": [5, 6], "geometry": [{"lat": 1, "lon": 1}, {"lat": 2, "lon": 2}]},
    {"type": "node", "id": 1, "lat": 30, "lon": -97}
  ]
})";

} // namespace

TEST(WorldOsm, ReadsAReplyInOrder) {
  const osm::extract e = osm::parse(kReply);
  ASSERT_EQ(e.features.size(), 3u); // no way with a missing position, none twice, no nodes
  EXPECT_EQ(e.features[0].name(), "way/3");
  EXPECT_EQ(e.features[0].nodes[0], 1);
  EXPECT_EQ(e.features[1].name(), "way/9");
  EXPECT_EQ(e.features[2].name(), "relation/7");
  const osm::feature &w = e.features[1];
  EXPECT_EQ(w.line[0].lat_e7, 302599999);
  EXPECT_EQ(w.line[0].lon_e7, -977500000);
  EXPECT_EQ(w.line[1].lat_e7, -1);
  EXPECT_EQ(w.tag("name"), "Caf\xc3\xa9 \"A\"/B \xf0\x9f\x98\x80");
  EXPECT_EQ(w.tag("surface"), "");
  ASSERT_EQ(e.features[2].members.size(), 1u);
  EXPECT_EQ(e.features[2].members[0].role, "outer");
  EXPECT_EQ(e.features[2].members[0].line[1].lat_e7, 15000000);
}

TEST(WorldOsm, TheCanonicalTextHoldsOnlyTheData) {
  const std::string text = osm::to_json(osm::parse(kReply));
  EXPECT_EQ(osm::to_json(osm::parse(text)), text);
  // Another answer to the same query has another time in its header, and the same text.
  std::string later = kReply;
  later.replace(later.find("2026-12-26"), 10, "2027-01-02");
  EXPECT_EQ(osm::to_json(osm::parse(later)), text);
  EXPECT_NE(text.find("{\"lat\":30.2599999,\"lon\":-97.7500000}"), std::string::npos) << text;
  EXPECT_NE(text.find("{\"lat\":-0.0000001,\"lon\":0.0000000}"), std::string::npos) << text;
}

TEST(WorldOsm, RefusesWhatIsNotAReply) {
  for (const char *bad :
       {"", "<html>busy</html>", "{}", "{\"elements\":[", "{\"elements\":[]} x",
        "{\"elements\":[{\"type\":\"way\",\"id\":1.5}]}",
        "{\"elements\":[{\"type\":\"way\",\"id\":1,\"geometry\":[{\"lat\":\"x\"}]}]}"})
    EXPECT_THROW(osm::parse(bad), std::runtime_error) << bad;
  std::string deep = "{\"x\":";
  deep.append(100000, '[');
  EXPECT_THROW(osm::parse(deep), std::runtime_error);
  try { // a query that ran out of time is answered with 200
    osm::parse(
        R"({"elements":[],"remark":"runtime error: Query timed out in \"query\" at line 1"})");
    FAIL() << "no throw";
  } catch (const std::runtime_error &e) {
    EXPECT_NE(std::string(e.what()).find("timed out"), std::string::npos) << e.what();
  }
  EXPECT_TRUE(osm::parse("{\"elements\":[]}").features.empty());
}

TEST(WorldOsm, Lengths) {
  const auto m = [](const char *s) {
    double v = -1.0;
    return osm::parse_length(s, v) ? v : -1.0;
  };
  EXPECT_DOUBLE_EQ(m("12"), 12.0);
  EXPECT_DOUBLE_EQ(m("12.5 m"), 12.5);
  EXPECT_DOUBLE_EQ(m(" 3m "), 3.0);
  EXPECT_DOUBLE_EQ(m("10 ft"), 3.048);
  EXPECT_DOUBLE_EQ(m("10'"), 3.048);
  EXPECT_NEAR(m("5'11\""), 1.8034, 1e-9);
  for (const char *bad : {"", "m", "-3", "12 km", "3;4", "5'x", "about 4", "1e9"})
    EXPECT_EQ(m(bad), -1.0) << bad;
}

// ── polygons ───────────────────────────────────────────────────────────────────────────────────

namespace {

ip::ring rect(std::int64_t x0, std::int64_t y0, std::int64_t x1, std::int64_t y1) {
  return {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
}
ip::ring reversed(ip::ring r) { return {r.rbegin(), r.rend()}; }

// The triangles' twice-area; each must turn left.
std::int64_t covered(const ip::triangles &t) {
  std::int64_t a = 0;
  for (const auto &f : t.faces) {
    const std::int64_t one =
        ip::area2(ip::ring{t.vertices[std::size_t(f[0])], t.vertices[std::size_t(f[1])],
                           t.vertices[std::size_t(f[2])]});
    EXPECT_GT(one, 0);
    a += one;
  }
  return a;
}

} // namespace

TEST(WorldIntPolygon, CleansAndChecksRings) {
  const ip::ring r =
      ip::clean({{0, 0}, {5, 0}, {10, 0}, {10, 0}, {10, 10}, {10, 15}, {10, 10}, {0, 10}, {0, 0}});
  EXPECT_EQ(r, rect(0, 0, 10, 10)); // the doubled, the collinear and the spike are gone
  EXPECT_TRUE(ip::clean({{0, 0}, {5, 5}, {9, 9}}).empty());
  EXPECT_TRUE(ip::is_simple(r));
  EXPECT_FALSE(ip::is_simple({{0, 0}, {10, 10}, {10, 0}, {0, 10}})); // a bow tie
  EXPECT_EQ(ip::area2(r), 200);
  EXPECT_EQ(ip::area2(reversed(r)), -200);
  EXPECT_TRUE(ip::inside(r, {5, 5}));
  EXPECT_FALSE(ip::inside(r, {15, 5}));
}

TEST(WorldIntPolygon, ClipsToTheBox) {
  const ip::box b{{0, 0}, {100, 100}};
  ip::polygon p;
  p.outer = reversed(rect(-50, 20, 50, 60));
  p.holes.push_back(rect(-20, 30, 20, 50));
  p.holes.push_back(rect(-40, 30, -30, 50)); // outside
  const ip::polygon c = ip::clip(p, b);
  EXPECT_EQ(ip::area2(c.outer), 2 * 50 * 40); // counterclockwise now
  ASSERT_EQ(c.holes.size(), 1u);
  EXPECT_EQ(ip::area2(c.holes[0]), -2 * 20 * 20);
  EXPECT_EQ(ip::area2(c), 2 * (50 * 40 - 20 * 20));
  p.outer = rect(200, 200, 300, 300);
  EXPECT_TRUE(ip::clip(p, b).outer.empty());
}

TEST(WorldIntPolygon, TrianglesCoverThePolygonExactly) {
  ip::polygon p;
  p.outer = {{0, 0},   {100, 0}, {100, 100}, {60, 100},
             {60, 40}, {40, 40}, {40, 100},  {0, 100}}; // a U
  EXPECT_EQ(covered(ip::triangulate(p)), ip::area2(p));
  p.outer = rect(0, 0, 100, 100);
  p.holes = {rect(10, 10, 30, 30), rect(50, 10, 70, 30), rect(40, 50, 90, 80)};
  const ip::triangles t = ip::triangulate(p);
  EXPECT_EQ(t.vertices.size(), 16u);
  EXPECT_EQ(covered(t), ip::area2(p));
  // No triangle's middle is in a hole.
  for (const auto &f : t.faces) {
    ip::point m{0, 0};
    for (const int i : f) {
      m.x += t.vertices[std::size_t(i)].x;
      m.y += t.vertices[std::size_t(i)].y;
    }
    for (ip::ring h : p.holes) {
      for (ip::point &q : h)
        q = {3 * q.x, 3 * q.y};
      EXPECT_FALSE(ip::inside(h, m));
    }
  }
}

// Star-shaped rings, some with a hole, whole and cut by a box: the area is always covered.
TEST(WorldIntPolygon, TrianglesCoverRandomPolygons) {
  std::mt19937 rng(7);
  // Directions in order round the circle, on a square.
  std::vector<ip::point> around;
  for (int i = -10; i < 10; ++i)
    around.push_back({10, i});
  for (int i = -10; i < 10; ++i)
    around.push_back({-i, 10});
  for (int i = -10; i < 10; ++i)
    around.push_back({-10, -i});
  for (int i = -10; i < 10; ++i)
    around.push_back({i, -10});
  for (int n = 0; n < 400; ++n) {
    ip::polygon p;
    for (std::size_t i = 0; i < around.size(); i += 1 + rng() % 5) {
      const std::int64_t k = 100 + rng() % 900;
      p.outer.push_back({around[i].x * k, around[i].y * k});
    }
    p.outer = ip::clean(p.outer);
    ASSERT_TRUE(ip::is_simple(p.outer)) << n;
    if (n % 2)
      p.holes.push_back(reversed(rect(-200, -300, 250, 200)));
    EXPECT_EQ(covered(ip::triangulate(p)), ip::area2(p)) << n;
    const ip::polygon c = ip::clip(p, {{-3000, -2500}, {2000, 9000}});
    EXPECT_EQ(covered(ip::triangulate(c)), ip::area2(c)) << n;
  }
}

TEST(WorldIntPolygon, AssemblesAMultipolygon) {
  const std::vector<std::vector<ip::point>> outer = {
      {{0, 0}, {100, 0}, {100, 100}},                         // joined to the next by its end,
      {{0, 0}, {0, 100}, {100, 100}},                         // which runs the other way
      {{200, 0}, {300, 0}, {300, 100}, {200, 100}, {200, 0}}, // closed alone
      {{500, 0}, {600, 0}, {600, 100}},                       // never closes
  };
  const std::vector<std::vector<ip::point>> inner = {
      {{220, 20}, {220, 40}, {240, 40}, {240, 20}, {220, 20}},
      {{900, 0}, {900, 10}, {910, 10}, {900, 0}}, // in none
  };
  std::size_t dropped = 0;
  const std::vector<ip::polygon> p = ip::assemble(outer, inner, &dropped);
  ASSERT_EQ(p.size(), 2u);
  EXPECT_EQ(dropped, 2u);
  EXPECT_EQ(ip::area2(p[0]), 2 * 100 * 100);
  EXPECT_TRUE(p[0].holes.empty());
  ASSERT_EQ(p[1].holes.size(), 1u);
  EXPECT_EQ(ip::area2(p[1]), 2 * (100 * 100 - 20 * 20));
}

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Real places (cvc/world/geo.h, cvc/world/real_place.h; docs/roadmap/REAL-PLACES.md). RP2: the UTM
// frame against PROJ, the params, the frame and its elevation request, decoding a 3DEP reply, the
// bundle (deterministic, read back with its geo), and the fetch through a fake HTTP client. RP3:
// buildings, streets, surfaces and water from a made-up OpenStreetMap extract. A live fetch from
// USGS and Overpass runs only with CVC_REAL_PLACE_LIVE set.

#include "temp_path.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cvc/ariadne/data.h>
#include <cvc/core/app.h>
#include <cvc/geometry/height_field.h>
#include <cvc/net/http_client.h>
#include <cvc/net/net_policy.h>
#include <cvc/state/state.h>
#include <cvc/state/state_blob_store.h> // sha256_hex
#include <cvc/world/city_bundle.h>
#include <cvc/world/geo.h>
#include <cvc/world/osm.h>
#include <cvc/world/real_place.h>
#include <cvc/world/surface.h>
#include <filesystem>
#include <functional>
#include <future>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace cvc::world;
namespace fs = std::filesystem;

namespace {

// PROJ 9.8.1 (pyproj 3.8.0), EPSG:4326 -> EPSG:326zz/327zz, 2026-12-27.
struct utm_ref {
  const char *name;
  double lat, lon;
  int zone;
  bool north;
  double easting, northing;
};
const utm_ref kRefs[] = {
    {"austin", 30.260000, -97.750000, 14, true, 620248.8273, 3348257.0992},
    {"seattle", 47.606200, -122.332100, 10, true, 550200.2134, 5272748.5916},
    {"miami", 25.761700, -80.191800, 17, true, 581046.9416, 2849542.5054},
    {"anchorage", 61.218100, -149.900300, 6, true, 344247.2065, 6790536.8713},
    {"honolulu", 21.306900, -157.858300, 4, true, 618417.0902, 2356542.4574},
    {"zone_edge_w", 40.000000, -101.999000, 14, true, 243985.7322, 4432066.1812},
    {"zone_edge_e", 40.000000, -96.001000, 14, true, 756014.2678, 4432066.1812},
    {"outside_zone", 35.000000, -95.000000, 14, true, 865108.8070, 3880360.1495},
    {"equator", 0.000000, -99.000000, 14, true, 500000.0000, 0.0000},
    {"sydney", -33.868800, 151.209300, 56, false, 334368.6336, 6250948.3454},
    {"denver", 39.739200, -104.990300, 13, true, 500831.1304, 4398811.6676},
    {"nyc", 40.712800, -74.006000, 18, true, 583959.3723, 4507350.9982},
};

// A small box in south Austin (about 100 m x 110 m).
real_place_params small_box() {
  real_place_params p;
  p.south = 30.260;
  p.west = -97.751;
  p.north = 30.261;
  p.east = -97.750;
  p.cell_m = 1;
  p.buildings = p.streets = p.surfaces = false; // the terrain alone
  return p;
}

void put_le_float(std::string &out, float f) {
  std::uint32_t bits;
  std::memcpy(&bits, &f, sizeof bits);
  for (int k = 0; k < 4; ++k)
    out.push_back(static_cast<char>((bits >> (8 * k)) & 0xffu));
}

// A 3DEP-shaped bsq reply: rows x cols float32s, north row first, height 100 + row + col / 1000,
// then an all-valid mask.
std::string fake_dem(int rows, int cols) {
  std::string b;
  for (int r = 0; r < rows; ++r)
    for (int c = 0; c < cols; ++c)
      put_le_float(b, 100.0f + static_cast<float>(r) + static_cast<float>(c) / 1000.0f);
  b.append((static_cast<std::size_t>(rows) * cols + 7) / 8, static_cast<char>(0xff));
  return b;
}

real_place_inputs fake_inputs(const real_place_params &p) {
  const real_place_frame f = real_place_frame_of(p);
  real_place_inputs in;
  in.dem.uri = real_place_dem_url(f);
  in.dem.bytes = std::make_shared<const std::string>(fake_dem(f.rows, f.cols));
  return in;
}

// Answers in order from `replies` (the last one repeats) and records each URL asked for.
class FakeHttp : public cvc::net::HttpClient {
public:
  struct reply {
    bool ok;
    long status;
    std::string body;
  };
  FakeHttp(std::vector<reply> replies, std::shared_ptr<std::vector<std::string>> urls)
      : _replies(std::move(replies)), _urls(std::move(urls)) {}
  cvc::net::HttpResponse send(const cvc::net::HttpRequest &req) override {
    _urls->push_back(req.url);
    const reply &r = _replies[std::min(_next++, _replies.size() - 1)];
    cvc::net::HttpResponse out;
    out.ok = r.ok;
    out.status = r.ok ? r.status : 0;
    out.body = r.body;
    out.error = r.ok ? "" : "fake: no route";
    return out;
  }

private:
  std::vector<reply> _replies;
  std::size_t _next = 0;
  std::shared_ptr<std::vector<std::string>> _urls;
};

} // namespace

// ── geo
// ───────────────────────────────────────────────────────────────────────────────────────────

TEST(WorldGeo, ForwardMatchesProjToAMillimetre) {
  for (const utm_ref &r : kRefs) {
    const geo::utm_point u = geo::to_utm({r.lat, r.lon}, r.zone, r.north);
    EXPECT_NEAR(u.easting, r.easting, 1e-3) << r.name;
    EXPECT_NEAR(u.northing, r.northing, 1e-3) << r.name;
  }
}

TEST(WorldGeo, InverseRoundTrips) {
  for (const utm_ref &r : kRefs) {
    const geo::lat_lon back = geo::from_utm({r.zone, r.north, r.easting, r.northing});
    // PROJ's coordinates are to 0.1 mm, about 1e-9 degrees.
    EXPECT_NEAR(back.lat, r.lat, 2e-9) << r.name;
    EXPECT_NEAR(back.lon, r.lon, 2e-9) << r.name;
    const geo::lat_lon again = geo::from_utm(geo::to_utm({r.lat, r.lon}, r.zone, r.north));
    EXPECT_NEAR(again.lat, r.lat, 1e-11) << r.name;
    EXPECT_NEAR(again.lon, r.lon, 1e-11) << r.name;
  }
}

TEST(WorldGeo, Zones) {
  EXPECT_EQ(geo::utm_zone(-180.0), 1);
  EXPECT_EQ(geo::utm_zone(180.0), 60);
  EXPECT_EQ(geo::utm_zone(-97.75), 14);
  EXPECT_EQ(geo::utm_zone(-96.0), 15); // a zone's west edge is in it
  EXPECT_DOUBLE_EQ(geo::utm_central_meridian(14), -99.0);
  EXPECT_EQ(geo::utm_epsg(14, true), 32614);
  EXPECT_EQ(geo::utm_epsg(56, false), 32756);
  const geo::utm_point u = geo::to_utm({-33.8688, 151.2093});
  EXPECT_EQ(u.zone, 56);
  EXPECT_FALSE(u.north);
  EXPECT_THROW(geo::to_utm({85.0, 0.0}), std::invalid_argument);
  EXPECT_THROW(geo::to_utm({30.0, -97.0}, 61, true), std::invalid_argument);
  EXPECT_THROW(geo::to_utm({30.0, -40.0}, 14, true), std::invalid_argument);
}

// ── params and frame
// ──────────────────────────────────────────────────────────────────────────────

TEST(WorldRealPlace, ParamsFromJson) {
  const real_place_params a = real_place_params_from_json(
      R"({"bbox": {"south": 30.25, "west": -97.76, "north": 30.27, "east": -97.74}, "cell_m": 2})");
  EXPECT_DOUBLE_EQ(a.south, 30.25);
  EXPECT_DOUBLE_EQ(a.east, -97.74);
  EXPECT_EQ(a.cell_m, 2);
  const real_place_params b =
      real_place_params_from_json(R"({"bbox": [30.25, -97.76, 30.27, -97.74]})");
  EXPECT_DOUBLE_EQ(b.west, -97.76);
  EXPECT_EQ(b.cell_m, 1);
  // Held to millionths, and written canonically.
  const real_place_params c =
      real_place_params_from_json(R"({"bbox": [30.2500004, -97.7600006, 30.27, -97.74]})");
  EXPECT_EQ(real_place_params_json(c),
            R"({"bbox":{"east":-97.74,"north":30.27,"south":30.25,"west":-97.760001},"cell_m":1,)"
            R"("layers":["terrain","buildings","streets","surfaces"]})");
  // The layers and OpenStreetMap's day.
  EXPECT_TRUE(b.buildings && b.streets && b.surfaces);
  const real_place_params d = real_place_params_from_json(
      R"({"bbox": [30.25, -97.76, 30.27, -97.74], "layers": ["surfaces", "buildings"],
          "osm_date": "2026-12-01"})");
  EXPECT_TRUE(d.buildings && d.surfaces && !d.streets);
  EXPECT_EQ(real_place_params_json(d),
            R"({"bbox":{"east":-97.74,"north":30.27,"south":30.25,"west":-97.76},"cell_m":1,)"
            R"("layers":["terrain","buildings","surfaces"],"osm_date":"2026-12-01"})");
  EXPECT_FALSE(
      real_place_params_from_json(R"({"bbox": [30, -97, 30.1, -96.9], "layers": ["terrain"]})")
          .osm());
  for (const char *bad : {R"("layers": ["trees"])", R"("layers": [])", R"("layers": "terrain")",
                          R"("osm_date": "yesterday")", R"("osm_date": "2026-13-01")"})
    EXPECT_THROW(real_place_params_from_json(std::string(R"({"bbox": [30, -97, 30.1, -96.9], )") +
                                             bad + "}"),
                 std::invalid_argument)
        << bad;

  EXPECT_THROW(real_place_params_from_json("{}"), std::invalid_argument);
  EXPECT_THROW(real_place_params_from_json("not json"), std::invalid_argument);
  EXPECT_THROW(real_place_params_from_json(R"({"bbox": [30.27, -97.76, 30.25, -97.74]})"),
               std::invalid_argument); // inverted
  EXPECT_THROW(real_place_params_from_json(R"({"bbox": [30.25, -105, 30.27, -97]})"),
               std::invalid_argument); // wider than 6 degrees
  EXPECT_THROW(real_place_params_from_json(R"({"bbox": [30.25, -97.76, 30.27], "cell_m": 1})"),
               std::invalid_argument);
  EXPECT_THROW(
      real_place_params_from_json(R"({"bbox": [30.25, -97.76, 30.27, -97.74], "cell_m": 0})"),
      std::invalid_argument);
  EXPECT_THROW(
      real_place_params_from_json(R"({"bbox": [30.25, -97.76, 30.27, -97.74], "cell_m": 1.5})"),
      std::invalid_argument);
}

TEST(WorldRealPlace, FrameCoversTheBoxInWholeCells) {
  for (const int cell : {1, 3}) {
    real_place_params p = small_box();
    p.cell_m = cell;
    const real_place_frame f = real_place_frame_of(p);
    EXPECT_EQ(f.zone, 14);
    EXPECT_TRUE(f.north);
    EXPECT_EQ(f.epsg, 32614);
    EXPECT_EQ(f.origin_easting, std::round(f.origin_easting));
    EXPECT_EQ(f.origin_northing, std::round(f.origin_northing));
    EXPECT_EQ(std::fmod(f.min_x, cell), 0.0);
    EXPECT_EQ(std::fmod(f.min_y, cell), 0.0);
    EXPECT_DOUBLE_EQ(f.max_x - f.min_x, (f.cols - 1) * cell);
    EXPECT_DOUBLE_EQ(f.max_y - f.min_y, (f.rows - 1) * cell);
    // Every corner of the box is inside the grid, and the grid is no more than a cell bigger.
    for (const geo::lat_lon c : {geo::lat_lon{p.south, p.west}, geo::lat_lon{p.north, p.east},
                                 geo::lat_lon{p.south, p.east}, geo::lat_lon{p.north, p.west}}) {
      const geo::utm_point u = geo::to_utm(c, f.zone, f.north);
      const double x = u.easting - f.origin_easting, y = u.northing - f.origin_northing;
      EXPECT_GE(x, f.min_x);
      EXPECT_LE(x, f.max_x);
      EXPECT_GE(y, f.min_y);
      EXPECT_LE(y, f.max_y);
    }
    EXPECT_LT(f.cols * cell, 100 + 2 * cell + 2);
    EXPECT_LT(f.rows * cell, 112 + 2 * cell + 2);
  }
  real_place_params big = small_box();
  big.north = big.south + 0.2; // 22 km at 1 m
  EXPECT_THROW(real_place_frame_of(big), std::invalid_argument);
  big.cell_m = 10;
  EXPECT_NO_THROW(real_place_frame_of(big));
}

TEST(WorldRealPlace, DemUrlCentresAPixelOnEachSample) {
  const real_place_frame f = real_place_frame_of(small_box());
  const std::string url = real_place_dem_url(f);
  const long long x0 = static_cast<long long>(f.origin_easting + f.min_x);
  const long long y1 = static_cast<long long>(f.origin_northing + f.max_y);
  EXPECT_NE(url.find("bbox=" + std::to_string(x0 - 1) + ".5,"), std::string::npos) << url;
  EXPECT_NE(url.find("," + std::to_string(y1) + ".5&"), std::string::npos) << url;
  EXPECT_NE(url.find("size=" + std::to_string(f.cols) + "," + std::to_string(f.rows)),
            std::string::npos);
  EXPECT_NE(url.find("bboxSR=32614&imageSR=32614"), std::string::npos);
  EXPECT_NE(url.find("format=bsq&pixelType=F32"), std::string::npos);
  EXPECT_EQ(url.rfind("https://elevation.nationalmap.gov/", 0), 0u);
}

// ── decoding
// ──────────────────────────────────────────────────────────────────────────────────────

TEST(WorldRealPlace, DecodeFillsInvalidSamples) {
  const int rows = 3, cols = 4;
  std::string b;
  for (int i = 0; i < rows * cols; ++i)
    put_le_float(b, i == 5 ? std::nanf("") : 10.0f + i);
  std::string mask(2, static_cast<char>(0xff));
  mask[0] = static_cast<char>(0xff & ~(1u << (7 - 2))); // sample 2 invalid
  const real_place_dem d = decode_real_place_dem(b + mask, rows, cols);
  EXPECT_EQ(d.filled, 2u);
  EXPECT_FLOAT_EQ(d.heights[0], 10.0f);
  EXPECT_FLOAT_EQ(d.heights[2], 11.0f); // from sample 1, the first neighbour reached
  EXPECT_FLOAT_EQ(d.heights[5], 11.0f); // from sample 1 too
  // Without a mask it reads too.
  const real_place_dem plain = decode_real_place_dem(b, rows, cols);
  EXPECT_EQ(plain.filled, 1u);
}

TEST(WorldRealPlace, DecodeRefusesWrongReplies) {
  try {
    decode_real_place_dem(R"({"error":{"code":400,"message":"Invalid bbox"}})", 10, 10);
    FAIL() << "no throw";
  } catch (const std::runtime_error &e) {
    EXPECT_NE(std::string(e.what()).find("Invalid bbox"), std::string::npos) << e.what();
  }
  std::string none;
  for (int i = 0; i < 4; ++i)
    put_le_float(none, std::nanf(""));
  EXPECT_THROW(decode_real_place_dem(none, 2, 2), std::runtime_error);
  EXPECT_THROW(decode_real_place_dem(std::string(17, '\0'), 2, 2), std::runtime_error);
}

// ── the bundle
// ────────────────────────────────────────────────────────────────────────────────────

TEST(WorldRealPlace, BundleReadsBackWithItsFrame) {
  cvc::app app;
  const real_place_params p = small_box();
  const real_place_frame f = real_place_frame_of(p);
  const real_place_inputs in = fake_inputs(p);
  const city_bundle_files files = real_place_bundle(app, p, in);
  for (const char *name : {"world.json", "terrain.json", "terrain.f32", "attribution.json"})
    EXPECT_EQ(files.count(name), 1u) << name;

  const city_bundle b = load_city_bundle(app, city_bundle_memory_reader(files), "real_place");
  EXPECT_EQ(b.version, 2);
  EXPECT_EQ(b.generator.name, "real_place");
  EXPECT_EQ(b.generator.version, std::to_string(real_place_generator_version));
  // The generator's record names the params and the input, so the bundle can be built again from
  // it.
  boost::property_tree::ptree made;
  std::istringstream params(b.generator.params);
  boost::property_tree::read_json(params, made);
  EXPECT_EQ(made.get<std::string>("inputs.dem.uri", ""), in.dem.uri);
  EXPECT_EQ(made.get<std::string>("inputs.dem.sha256", "").size(), 64u);
  EXPECT_EQ(real_place_params_json(real_place_params_from_json(b.generator.params)),
            real_place_params_json(p));
  ASSERT_TRUE(b.geo.has_value());
  EXPECT_EQ(b.geo->epsg, 32614);
  EXPECT_DOUBLE_EQ(b.geo->origin_easting, f.origin_easting);
  EXPECT_DOUBLE_EQ(b.geo->origin_northing, f.origin_northing);
  EXPECT_DOUBLE_EQ(b.geo->south, p.south);
  EXPECT_DOUBLE_EQ(b.geo->east, p.east);
  EXPECT_DOUBLE_EQ(b.min_x, f.min_x);
  EXPECT_DOUBLE_EQ(b.max_y, f.max_y);
  EXPECT_FALSE(b.water_level.has_value());

  // The reply's first row is the north edge: world row rows-1.
  const geometry_item *t = b.geometry.find("terrain");
  ASSERT_NE(t, nullptr);
  const auto hf = t->height_field();
  ASSERT_NE(hf, nullptr);
  ASSERT_EQ(hf->rows(), f.rows);
  ASSERT_EQ(hf->cols(), f.cols);
  EXPECT_FLOAT_EQ(hf->height_at(f.rows - 1, 0), 100.0f);
  EXPECT_FLOAT_EQ(hf->height_at(0, 0), 100.0f + (f.rows - 1));
  EXPECT_FLOAT_EQ(hf->height_at(f.rows - 1, 7), 100.007f);
}

TEST(WorldRealPlace, BundleIsDeterministicAndChecksItsInputs) {
  cvc::app app;
  const real_place_params p = small_box();
  real_place_inputs in = fake_inputs(p);
  const city_bundle_files a = real_place_bundle(app, p, in);
  const city_bundle_files b = real_place_bundle(app, p, in);
  ASSERT_EQ(a.size(), b.size());
  for (const auto &[name, bytes] : a)
    EXPECT_EQ(*bytes, *b.at(name)) << name;
  EXPECT_EQ(city_bundle_hash(a), city_bundle_hash(b));
  // retrieved is provenance, not part of the world.
  in.dem.retrieved = "2026-12-27T00:00:00Z";
  EXPECT_EQ(city_bundle_hash(real_place_bundle(app, p, in)), city_bundle_hash(a));
  // A SHA-256 that does not match the bytes is refused.
  in.dem.sha256 = std::string(64, '0');
  EXPECT_THROW(real_place_bundle(app, p, in), std::invalid_argument);
  in.dem.bytes.reset();
  EXPECT_THROW(real_place_bundle(app, p, in), std::invalid_argument);
}

// ── the fetch
// ─────────────────────────────────────────────────────────────────────────────────────

TEST(WorldRealPlace, FetchRetriesAndCaches) {
  cvc_test::TempPath cache("real_place_cache");
  cvc::app app;
  const real_place_params p = small_box();
  const real_place_frame f = real_place_frame_of(p);
  auto urls = std::make_shared<std::vector<std::string>>();
  cvc::net::set_http_client(
      app, std::make_unique<FakeHttp>(
               std::vector<FakeHttp::reply>{
                   {false, 0, ""}, {true, 502, "busy"}, {true, 200, fake_dem(f.rows, f.cols)}},
               urls));
  real_place_fetch_options o;
  o.cache_dir = cache.string();
  std::vector<int> waits;
  o.sleep = [&](int ms) { waits.push_back(ms); };
  const real_place_inputs in = fetch_real_place(app, p, o);
  ASSERT_EQ(urls->size(), 3u);
  EXPECT_EQ((*urls)[0], real_place_dem_url(f));
  EXPECT_EQ(waits, (std::vector<int>{1000, 2000}));
  ASSERT_TRUE(in.dem.bytes);
  EXPECT_EQ(*in.dem.bytes, fake_dem(f.rows, f.cols));
  EXPECT_EQ(in.dem.sha256.size(), 64u);
  EXPECT_FALSE(in.dem.retrieved.empty());

  // From the cache now: no request, the same bytes, and a bundle with the same hash.
  const real_place_inputs again = fetch_real_place(app, p, o);
  EXPECT_EQ(urls->size(), 3u);
  EXPECT_EQ(again.dem.sha256, in.dem.sha256);
  EXPECT_EQ(city_bundle_hash(real_place_bundle(app, p, again)),
            city_bundle_hash(real_place_bundle(app, p, in)));
  std::size_t kept = 0;
  for (const auto &e : fs::directory_iterator(cache))
    kept += e.path().extension() == ".bin" || e.path().extension() == ".json";
  EXPECT_EQ(kept, 2u);
}

TEST(WorldRealPlace, FetchFailsOnServiceErrors) {
  cvc::app app;
  const real_place_params p = small_box();
  auto urls = std::make_shared<std::vector<std::string>>();
  real_place_fetch_options o;
  o.sleep = [](int) {};
  // An ArcGIS error answered with 200 fails at once, saying why.
  cvc::net::set_http_client(
      app,
      std::make_unique<FakeHttp>(
          std::vector<FakeHttp::reply>{{true, 200, R"({"error":{"message":"Bad box"}})"}}, urls));
  try {
    fetch_real_place(app, p, o);
    FAIL() << "no throw";
  } catch (const std::runtime_error &e) {
    EXPECT_NE(std::string(e.what()).find("Bad box"), std::string::npos) << e.what();
  }
  EXPECT_EQ(urls->size(), 1u);
  // A 4xx is not tried again; a 5xx is, attempts times.
  urls->clear();
  cvc::net::set_http_client(
      app, std::make_unique<FakeHttp>(std::vector<FakeHttp::reply>{{true, 404, ""}}, urls));
  EXPECT_THROW(fetch_real_place(app, p, o), std::runtime_error);
  EXPECT_EQ(urls->size(), 1u);
  urls->clear();
  cvc::net::set_http_client(
      app, std::make_unique<FakeHttp>(std::vector<FakeHttp::reply>{{true, 503, ""}}, urls));
  o.attempts = 3;
  EXPECT_THROW(fetch_real_place(app, p, o), std::runtime_error);
  EXPECT_EQ(urls->size(), 3u);
}

// ── OpenStreetMap's layers ─────────────────────────────────────────────────────────────────────

namespace {

// A made-up extract, its points given in the world's metres.
class Town {
public:
  explicit Town(const real_place_params &p) : _f(real_place_frame_of(p)) {}

  // A way through the points; a closed one ends with its first. Points at one place share a node.
  Town &way(std::int64_t id, std::vector<std::pair<double, double>> at, const std::string &tags) {
    std::string nodes;
    for (const auto &q : at) {
      const auto it = _nodes.emplace(q, 1000 + static_cast<std::int64_t>(_nodes.size())).first;
      nodes += (nodes.empty() ? "" : ",") + std::to_string(it->second);
    }
    add("{\"type\":\"way\",\"id\":" + std::to_string(id) + ",\"nodes\":[" + nodes +
        "],\"geometry\":" + line(at) + ",\"tags\":{" + tags + "}}");
    return *this;
  }
  Town &
  relation(std::int64_t id,
           std::vector<std::pair<std::string, std::vector<std::pair<double, double>>>> members,
           const std::string &tags) {
    std::string m;
    for (const auto &[role, at] : members)
      m += std::string(m.empty() ? "" : ",") + "{\"type\":\"way\",\"ref\":1,\"role\":\"" + role +
           "\",\"geometry\":" + line(at) + "}";
    add("{\"type\":\"relation\",\"id\":" + std::to_string(id) + ",\"members\":[" + m +
        "],\"tags\":{\"type\":\"multipolygon\"," + tags + "}}");
    return *this;
  }
  std::string json(const std::string &time = "2026-12-01") const {
    return "{\"osm3s\":{\"timestamp_osm_base\":\"" + time + "\"},\"elements\":[" + _all + "]}";
  }

private:
  void add(const std::string &e) { _all += (_all.empty() ? "" : ",") + e; }
  std::string line(const std::vector<std::pair<double, double>> &at) const {
    std::string s;
    for (const auto &[x, y] : at) {
      const geo::lat_lon p =
          geo::from_utm({_f.zone, _f.north, _f.origin_easting + x, _f.origin_northing + y});
      char b[96];
      std::snprintf(b, sizeof b, "%s{\"lat\":%.7f,\"lon\":%.7f}", s.empty() ? "" : ",", p.lat,
                    p.lon);
      s += b;
    }
    return "[" + s + "]";
  }
  real_place_frame _f;
  std::map<std::pair<double, double>, std::int64_t> _nodes;
  std::string _all;
};

std::vector<std::pair<double, double>> square(double x0, double y0, double x1, double y1) {
  return {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}, {x0, y0}};
}

real_place_params town_box() {
  real_place_params p = small_box();
  p.buildings = p.streets = p.surfaces = true;
  return p;
}

// The world runs about 48 m each way from its middle, and its ground (fake_dem) falls a metre for
// each metre north.
Town town(const real_place_params &p) {
  Town t(p);
  t.way(10, square(-30, 10, -20, 20), R"("building":"house","height":"9")");
  t.way(11, square(-10, 10, 0, 20),
        R"("building":"yes","building:levels":"3","building:material":"brick")");
  t.way(12, square(10, 10, 20, 20), R"("building":"garage")");
  t.way(13, square(40, 10, 90, 20), R"("building":"yes","height":"40 ft")"); // across the east edge
  t.way(14, square(30, 10, 34, 20), R"("building":"yes","location":"underground")");
  t.way(15, {{20, 30}, {30, 40}, {30, 30}, {20, 40}, {20, 30}}, R"("building":"yes")"); // a bow tie
  t.relation(20, {{"outer", square(-30, 25, -10, 45)}, {"inner", square(-25, 30, -15, 40)}},
             R"("building":"office","height":"12")");
  // A crossing, a footway from it, a bridge and a street out of the box.
  t.way(30, {{-40, 0}, {0, 0}, {40, 0}}, R"("highway":"residential","name":"First \"A\" St")");
  t.way(31, {{0, -40}, {0, 0}, {0, 300}}, R"("highway":"secondary","lanes":"2","oneway":"yes")");
  t.way(32, {{0, 0}, {20, -10}}, R"("highway":"footway")");
  t.way(33, {{-40, -20}, {-20, -20}}, R"("highway":"primary","bridge":"yes","layer":"1")");
  t.way(34, {{-40, -40}, {-20, -40}}, R"("highway":"construction")");
  // A park with a pond in it, and the pond's island.
  t.way(40, square(5, -45, 45, -5), R"("leisure":"park")");
  t.relation(41, {{"outer", square(15, -40, 40, -15)}, {"inner", square(25, -30, 30, -25)}},
             R"("natural":"water","water":"pond","name":"Duck Pond")");
  return t;
}

real_place_inputs town_inputs(const real_place_params &p, const std::string &time = "2026-12-01") {
  real_place_inputs in = fake_inputs(p);
  in.osm.uri = real_place_osm_url(p, real_place_frame_of(p));
  in.osm.bytes = std::make_shared<const std::string>(osm::to_json(osm::parse(town(p).json(time))));
  return in;
}

boost::property_tree::ptree json_file(const city_bundle_files &files, const char *name) {
  boost::property_tree::ptree j;
  std::istringstream in(*files.at(name));
  boost::property_tree::read_json(in, j);
  return j;
}

// A row of an array file, its values as text.
std::vector<std::string> row_of(const boost::property_tree::ptree &row) {
  std::vector<std::string> v;
  for (const auto &kv : row)
    v.push_back(kv.second.data());
  return v;
}

} // namespace

TEST(WorldRealPlace, OsmUrlCoversTheTerrainOnItsDay) {
  real_place_params p = town_box();
  p.osm_date = "2026-12-01";
  const std::string url = real_place_osm_url(p, real_place_frame_of(p));
  EXPECT_EQ(url.rfind("https://overpass-api.de/api/interpreter?data=%5Bout%3Ajson%5D", 0), 0u)
      << url;
  EXPECT_NE(url.find("%5Bdate%3A%222026-12-01T00%3A00%3A00Z%22%5D"), std::string::npos) << url;
  const std::size_t at = url.find("%5Bbbox%3A");
  ASSERT_NE(at, std::string::npos) << url;
  double s = 0, w = 0, n = 0, e = 0;
  ASSERT_EQ(std::sscanf(url.c_str() + at, "%%5Bbbox%%3A%lf%%2C%lf%%2C%lf%%2C%lf", &s, &w, &n, &e),
            4);
  EXPECT_LT(s, p.south);
  EXPECT_LT(w, p.west);
  EXPECT_GT(n, p.north);
  EXPECT_GT(e, p.east);
  EXPECT_LT(n - s, 0.0025);
  // The layers asked for do not change the query, and the day does.
  p.streets = false;
  EXPECT_EQ(real_place_osm_url(p, real_place_frame_of(p)), url);
  p.osm_date.clear();
  EXPECT_NE(real_place_osm_url(p, real_place_frame_of(p)), url);
  p.north = p.south + 0.4; // 44 km
  p.cell_m = 10;
  EXPECT_THROW(real_place_osm_url(p, real_place_frame_of(p)), std::invalid_argument);
}

TEST(WorldRealPlace, BuildingsStandOnTheGround) {
  cvc::app app;
  const real_place_params p = town_box();
  const real_place_frame f = real_place_frame_of(p);
  const city_bundle_files files = real_place_bundle(app, p, town_inputs(p));
  const auto j = json_file(files, "buildings.json");
  EXPECT_EQ(j.get<int>("skipped"), 1); // the bow tie
  std::map<std::string, std::vector<std::string>> rows;
  std::vector<std::vector<std::string>> in_order;
  for (const auto &kv : j.get_child("buildings")) {
    in_order.push_back(row_of(kv.second));
    rows[in_order.back().at(0)] = in_order.back();
  }
  // osm, height, height_source, levels, min_height, area, ground, top, surface, triangles
  ASSERT_EQ(rows.size(), 5u);
  EXPECT_EQ(rows["way/10"][1], "9");
  EXPECT_EQ(rows["way/10"][2], "height");
  EXPECT_NEAR(std::stod(rows["way/10"][5]), 100.0, 0.5);
  EXPECT_EQ(rows["way/11"][1], "10.6"); // three levels and the roof
  EXPECT_EQ(rows["way/11"][2], "levels");
  EXPECT_EQ(rows["way/11"][3], "3");
  EXPECT_EQ(rows["way/11"][8], "building_brick");
  EXPECT_EQ(rows["way/12"][1], "3");
  EXPECT_EQ(rows["way/12"][2], "default");
  EXPECT_EQ(rows["way/13"][1], "12.19");
  EXPECT_NEAR(std::stod(rows["way/13"][5]), (f.max_x - 40.0) * 10.0, 0.5); // cut at the edge
  EXPECT_NEAR(std::stod(rows["relation/20"][5]), 300.0, 1.0);
  EXPECT_EQ(rows["way/10"][9], "10"); // two up, eight round

  // Each wall's foot is under the ground along it, by 0.3 m at the lowest, and the roof is over it.
  const world_geometry w = real_place_world(p, town_inputs(p));
  const auto ground = w.find("terrain")->height_field();
  const auto &g = *w.find("buildings")->geometry;
  ASSERT_EQ(g.const_face_materials().size(), g.const_tris().size());
  std::size_t at = 0;
  for (const auto &row : in_order) {
    const std::size_t n = std::stoul(row[9]);
    double foot = 1e9, top = -1e9, lowest = 1e9, highest = -1e9;
    for (std::size_t t = at; t < at + n; ++t) {
      EXPECT_EQ(surface_registry::builtin()[g.const_face_materials()[t]].name, row[8]);
      for (const auto i : g.const_tris()[t]) {
        const auto &v = g.const_points()[i];
        foot = std::min(foot, v[2]);
        top = std::max(top, v[2]);
        const double z = ground->height(std::min(v[0], f.max_x), v[1]);
        lowest = std::min(lowest, z);
        highest = std::max(highest, z);
      }
    }
    at += n;
    EXPECT_LE(foot, lowest - 0.29) << row[0];
    EXPECT_GE(foot, lowest - 0.4) << row[0];
    EXPECT_GE(top, highest + 1.9) << row[0];
    EXPECT_NEAR(top, std::stod(row[7]), 1e-9) << row[0];
  }
  EXPECT_EQ(at, g.const_tris().size());
  // Closed: every edge is in two faces, once each way, by position.
  std::map<std::array<double, 6>, int> edges;
  for (const auto &t : g.const_tris())
    for (int k = 0; k < 3; ++k) {
      const auto &a = g.const_points()[t[k]], &b = g.const_points()[t[(k + 1) % 3]];
      ++edges[{a[0], a[1], a[2], b[0], b[1], b[2]}];
      --edges[{b[0], b[1], b[2], a[0], a[1], a[2]}];
    }
  std::set<double> open; // only the feet: a building has no floor
  for (const auto &[e, n] : edges)
    if (n != 0) {
      EXPECT_EQ(e[2], e[5]);
      open.insert(e[2]);
    }
  EXPECT_LE(open.size(), in_order.size());
}

TEST(WorldRealPlace, StreetsMeetAtTheirSharedNodes) {
  cvc::app app;
  const real_place_params p = town_box();
  const real_place_frame f = real_place_frame_of(p);
  const city_bundle_files files = real_place_bundle(app, p, town_inputs(p));
  const auto streets = json_file(files, "streets.json"), roads = json_file(files, "roads.json");
  std::vector<std::vector<std::string>> nodes, segments, ways;
  std::vector<int> way_of;
  for (const auto &kv : streets.get_child("nodes"))
    nodes.push_back(row_of(kv.second));
  for (const auto &kv : streets.get_child("segments"))
    segments.push_back(row_of(kv.second));
  for (const auto &kv : roads.get_child("ways"))
    ways.push_back(row_of(kv.second));
  for (const auto &kv : roads.get_child("segments"))
    way_of.push_back(std::stoi(kv.second.data()));
  EXPECT_EQ(streets.get<int>("buildings"), 5);
  ASSERT_EQ(ways.size(), 4u); // not the one under construction
  ASSERT_EQ(segments.size(), 6u);
  ASSERT_EQ(way_of.size(), segments.size());
  // osm, highway, name, mode, oneway, bridge, tunnel, layer, lanes, width_source, surface
  EXPECT_EQ(ways[0][0], "way/30");
  EXPECT_EQ(ways[0][2], "First \"A\" St");
  EXPECT_EQ(ways[1][4], "1");
  EXPECT_EQ(ways[1][9], "lanes");
  EXPECT_EQ(ways[2][3], "foot");
  EXPECT_EQ(ways[3][5], "true");
  EXPECT_EQ(ways[3][7], "1");
  int crossings = 0, cut = 0;
  for (const auto &n : nodes) {
    const double x = std::stod(n[0]), y = std::stod(n[1]);
    if (std::abs(x) < 0.02 && std::abs(y) < 0.02) {
      ++crossings;
      EXPECT_EQ(n[2], "5"); // two streets through it and the footway
    }
    cut += std::abs(y - f.max_y) < 1e-9 && std::abs(x) < 0.02;
    EXPECT_LE(y, f.max_y);
  }
  EXPECT_EQ(crossings, 1);
  EXPECT_EQ(cut, 1); // the street out of the box ends on its edge
  for (std::size_t i = 0; i < segments.size(); ++i)
    EXPECT_EQ(segments[i][2], way_of[i] == 0   ? "7"
                              : way_of[i] == 1 ? "7"
                              : way_of[i] == 2 ? "1.5"
                                               : "10.5");

  // The drawn streets lie just over the ground, and the bridge is not among them.
  const world_geometry w = real_place_world(p, town_inputs(p));
  const geometry_item *r = w.find("roads");
  ASSERT_NE(r, nullptr);
  EXPECT_TRUE(r->has(role_render));
  EXPECT_FALSE(r->has(role_collide));
  ASSERT_EQ(r->geometry->const_face_materials().size(), r->geometry->const_tris().size());
  for (const auto &v : r->geometry->const_points())
    EXPECT_FALSE(v[0] < -19 && v[1] < -15) << v[0] << ", " << v[1];

  // The bundle reads back as a world with the same items.
  const city_bundle b = load_city_bundle(app, city_bundle_memory_reader(files), "town");
  EXPECT_NE(b.geometry.find("buildings"), nullptr);
  EXPECT_NE(b.geometry.find("roads"), nullptr);
  EXPECT_FALSE(b.water_level.has_value());
}

TEST(WorldRealPlace, TheGroundTakesItsSurfaces) {
  cvc::app app;
  const real_place_params p = town_box();
  const real_place_frame f = real_place_frame_of(p);
  const world_geometry w = real_place_world(p, town_inputs(p));
  const auto ground = w.find("terrain")->height_field();
  const auto at = [&](double x, double y) -> std::string {
    return surface_registry::builtin()[ground->cell_material(static_cast<int>(y - f.min_y),
                                                             static_cast<int>(x - f.min_x))]
        .name;
  };
  EXPECT_EQ(at(-35.5, -30.5), "dirt");
  EXPECT_EQ(at(-30.5, 0.5), "asphalt");
  EXPECT_EQ(at(0.5, 30.5), "asphalt");
  EXPECT_EQ(at(10.5, -40.5), "grass");
  EXPECT_EQ(at(20.5, -20.5), "water_deep");
  EXPECT_EQ(at(15.5, -20.5), "water_shallow"); // the shore
  EXPECT_EQ(at(27.5, -27.5), "grass");         // the island
  EXPECT_EQ(at(-30.5, -20.5), "dirt");         // under the bridge

  const auto j = json_file(real_place_bundle(app, p, town_inputs(p)), "water_bodies.json");
  ASSERT_EQ(j.get_child("water_bodies").size(), 1u);
  const auto &pond = j.get_child("water_bodies").front().second;
  EXPECT_EQ(pond.get<std::string>("osm"), "relation/41");
  EXPECT_EQ(pond.get<std::string>("name"), "Duck Pond");
  EXPECT_EQ(pond.get<std::string>("kind"), "pond");
  EXPECT_NEAR(pond.get<double>("area"), 600.0, 2.0);
  EXPECT_EQ(pond.get_child("rings").size(), 2u);
  EXPECT_NEAR(pond.get<double>("level"), ground->height(27.0, -15.0), 0.1); // its north shore

  // Without the streets' layer the ground is still paved, and there is no network.
  real_place_params q = p;
  q.streets = q.buildings = false;
  const city_bundle_files files = real_place_bundle(app, q, town_inputs(q));
  EXPECT_EQ(files.count("streets.json") + files.count("roads.json") + files.count("buildings.json"),
            0u);
  EXPECT_EQ(files.count("terrain_surfaces.u16"), 1u);
  EXPECT_EQ(*files.at("terrain_surfaces.u16"),
            *real_place_bundle(app, p, town_inputs(p)).at("terrain_surfaces.u16"));
}

TEST(WorldRealPlace, TheTownIsTheSameWheneverItWasFetched) {
  cvc::app app;
  const real_place_params p = town_box();
  const city_bundle_files a = real_place_bundle(app, p, town_inputs(p));
  EXPECT_EQ(city_bundle_hash(a),
            city_bundle_hash(real_place_bundle(app, p, town_inputs(p, "2027-01-02"))));
  EXPECT_EQ(*a.at("world.json"),
            *real_place_bundle(app, p, town_inputs(p, "2027-01-02")).at("world.json"));
  EXPECT_NE(a.at("attribution.json")->find("\xc2\xa9 OpenStreetMap contributors, ODbL"),
            std::string::npos);
  EXPECT_NE(json_file(a, "attribution.json").get_child("sources").size(), 1u);
  // The extract is needed, unless the place is terrain only.
  EXPECT_THROW(real_place_bundle(app, p, fake_inputs(p)), std::invalid_argument);
  EXPECT_NO_THROW(real_place_bundle(app, small_box(), fake_inputs(small_box())));
  // Nothing mapped there: the layers' files, with nothing in them.
  real_place_inputs none = fake_inputs(p);
  none.osm.bytes = std::make_shared<const std::string>("{\"elements\":[]}");
  const city_bundle_files empty = real_place_bundle(app, p, none);
  EXPECT_EQ(empty.count("buildings.glb") + empty.count("roads.glb"), 0u);
  EXPECT_EQ(json_file(empty, "streets.json").get_child("segments").size(), 0u);
  EXPECT_NO_THROW(load_city_bundle(app, city_bundle_memory_reader(empty), "empty"));
}

// The same bytes on every platform: the layers' files of the town, as one hash. It changes when
// what is made of an extract does, and then real_place_generator_version must too.
TEST(WorldRealPlace, TheTownIsTheSameOnEveryPlatform) {
  cvc::app app;
  const real_place_params p = town_box();
  const city_bundle_files files = real_place_bundle(app, p, town_inputs(p));
  std::string all;
  for (const char *name : {"buildings.json", "roads.json", "streets.json", "terrain.f32",
                           "terrain_surfaces.u16", "water_bodies.json"})
    all += *files.at(name);
  EXPECT_EQ(cvc::sha256_hex(reinterpret_cast<const unsigned char *>(all.data()), all.size()),
            "f159b3309f3d84502f1dc9a2a40a25898fe4ea79ebff677ec0e249c772e428f2");
}

TEST(WorldRealPlace, FetchesAndKeepsTheExtract) {
  cvc_test::TempPath cache("real_place_osm_cache");
  const real_place_params p = town_box();
  const real_place_frame f = real_place_frame_of(p);
  std::vector<std::string> urls;
  std::vector<int> waits;
  int asked = 0;
  real_place_fetch_options o;
  o.cache_dir = cache.string();
  o.sleep = [&](int ms) { waits.push_back(ms); };
  o.send = [&](const cvc::net::HttpRequest &req) {
    urls.push_back(req.url);
    cvc::net::HttpResponse r;
    r.ok = true;
    r.status = 200;
    if (req.url == real_place_dem_url(f))
      r.body = fake_dem(f.rows, f.cols);
    else if (++asked == 1)
      r.status = 429; // too many requests: tried again, later than a 5xx is
    else
      r.body = town(p).json("now");
    return r;
  };
  const real_place_inputs in = fetch_real_place(p, o);
  EXPECT_EQ(urls.size(), 3u);
  EXPECT_EQ(urls.back(), real_place_osm_url(p, f));
  EXPECT_EQ(waits, (std::vector<int>{5000}));
  EXPECT_EQ(*in.osm.bytes, *town_inputs(p).osm.bytes); // the canonical text, not the reply
  EXPECT_EQ(fetch_real_place(p, o).osm.sha256, in.osm.sha256);
  EXPECT_EQ(urls.size(), 3u);
  // A query that failed is not kept.
  o.cache_dir.clear();
  o.send = [&](const cvc::net::HttpRequest &req) {
    cvc::net::HttpResponse r;
    r.ok = true;
    r.status = 200;
    r.body = req.url == real_place_dem_url(f)
                 ? fake_dem(f.rows, f.cols)
                 : std::string(R"({"elements":[],"remark":"runtime error: out of memory"})");
    return r;
  };
  EXPECT_THROW(fetch_real_place(p, o), std::runtime_error);
}

TEST(WorldRealPlace, IsABuiltInDataGenerator) {
  cvc::app app;
  EXPECT_TRUE(cvc::ariadne::has_data_generator(app, "real_place"));
}

// ── the data generator, through the store
// ─────────────────────────────────────────────────────────

namespace {

void set_env(const char *name, const std::string &value) {
#ifdef _WIN32
  _putenv_s(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

// The data cache in a folder of the test's own while this lives.
struct OwnDataCache {
  cvc_test::TempPath dir{"real_place_store"};
  OwnDataCache() { set_env("CVC_DATA_CACHE", dir.string()); }
  ~OwnDataCache() { set_env("CVC_DATA_CACHE", ""); }
};

// Runs `body` for each request.
class CallHttp : public cvc::net::HttpClient {
public:
  explicit CallHttp(std::function<cvc::net::HttpResponse(const cvc::net::HttpRequest &)> body)
      : _body(std::move(body)) {}
  cvc::net::HttpResponse send(const cvc::net::HttpRequest &req) override { return _body(req); }
  bool checks_addresses() const override { return true; }

private:
  std::function<cvc::net::HttpResponse(const cvc::net::HttpRequest &)> _body;
};

cvc::ariadne::DataSpec small_box_spec() {
  cvc::ariadne::DataSpec s;
  s.name = "place";
  s.generate = "real_place";
  s.params = real_place_params_json(small_box());
  return s;
}

std::string at(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}

cvc::net::HttpResponse small_box_reply() {
  const real_place_frame f = real_place_frame_of(small_box());
  cvc::net::HttpResponse r;
  r.ok = true;
  r.status = 200;
  r.body = fake_dem(f.rows, f.cols);
  return r;
}

} // namespace

TEST(WorldRealPlace, TheStoreLoadsItThenFromTheCacheWithTheNetworkOff) {
  OwnDataCache cache;
  std::atomic<int> requests{0};
  std::string hash;
  for (const bool on : {true, false}) {
    cvc::app app;
    cvc::net::set_http_client(app, std::make_unique<CallHttp>([&](const cvc::net::HttpRequest &) {
                                ++requests;
                                return small_box_reply();
                              }));
    auto store = cvc::ariadne::DataStore::of(app);
    if (on)
      store->set_network(nullptr); // on, to every origin
    const std::string node = store->load(small_box_spec());
    ASSERT_TRUE(store->wait(node, 60)) << at(app, node + ".error");
    EXPECT_EQ(at(app, node + ".as"), "city_bundle");
    EXPECT_EQ(at(app, node + ".generator"), "real_place");
    EXPECT_FALSE(at(app, node + ".hash").empty());
    if (on)
      hash = at(app, node + ".hash");
    else
      EXPECT_EQ(at(app, node + ".hash"), hash);
  }
  EXPECT_EQ(requests, 1);
}

// The fetch keeps the rules a uri's does: refused, it says why and sends nothing.
TEST(WorldRealPlace, TheStoresNetworkRulesHoldForIt) {
  OwnDataCache cache;
  std::atomic<int> requests{0};
  const auto load = [&](const std::function<void(cvc::ariadne::DataStore &)> &network,
                        const std::string &sandbox) {
    cvc::app app;
    cvc::net::set_http_client(app, std::make_unique<CallHttp>([&](const cvc::net::HttpRequest &) {
                                ++requests;
                                return small_box_reply();
                              }));
    auto store = cvc::ariadne::DataStore::of(app);
    network(*store);
    cvc::ariadne::DataSpec spec = small_box_spec();
    spec.sandbox = sandbox;
    const std::string node = store->load(spec);
    return store->wait(node, 60) ? std::string() : at(app, node + ".error");
  };
  const auto allow = [](const char *host) {
    auto p = std::make_shared<cvc::net::NetPolicy>();
    cvc::net::Origin o;
    o.scheme = "https";
    o.host = host;
    o.port = 443;
    p->allow(o);
    return [p](cvc::ariadne::DataStore &s) { s.set_network(p); };
  };
  const auto off = [](cvc::ariadne::DataStore &) {};
  const auto every = [](cvc::ariadne::DataStore &s) { s.set_network(nullptr); };

  EXPECT_NE(load(off, "").find("network is off"), std::string::npos);
  const std::string elsewhere = load(allow("example.org"), "");
  EXPECT_NE(elsewhere.find("elevation.nationalmap.gov"), std::string::npos) << elsewhere;
  const std::string sandboxed = load(every, "remote:https://example.org");
  EXPECT_NE(sandboxed.find("sandboxed document"), std::string::npos) << sandboxed;
  EXPECT_EQ(requests, 0);

  EXPECT_EQ(load(allow("elevation.nationalmap.gov"), ""), "");
  EXPECT_EQ(requests, 1);
}

// The wait for the service holds no app: another load finishes while the reply is still to come.
TEST(WorldRealPlace, TheAppIsFreeWhileItFetches) {
  OwnDataCache cache;
  std::promise<void> asked, answer;
  std::shared_future<void> may_answer = answer.get_future().share();
  cvc::app app;
  cvc::net::set_http_client(app, std::make_unique<CallHttp>([&](const cvc::net::HttpRequest &) {
                              asked.set_value();
                              may_answer.wait_for(std::chrono::seconds(60));
                              return small_box_reply();
                            }));
  cvc::ariadne::register_data_generator(app, "quick", [](cvc::ariadne::DataDecode &d) {
    d.out("done").value(std::string("yes"));
    return std::vector<cvc::archive::file>();
  });
  auto store = cvc::ariadne::DataStore::of(app);
  store->set_network(nullptr);
  const std::string place = store->load(small_box_spec());
  const bool was_asked =
      asked.get_future().wait_for(std::chrono::seconds(30)) == std::future_status::ready;
  cvc::ariadne::DataSpec quick;
  quick.name = "quick";
  quick.generate = "quick";
  // On a thread of its own, so that a held app fails the test and does not hang it.
  std::future<bool> other =
      std::async(std::launch::async, [&] { return store->wait(store->load(quick), 20); });
  const bool free = other.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
  answer.set_value();
  EXPECT_TRUE(was_asked);
  EXPECT_TRUE(free);
  EXPECT_TRUE(other.get());
  EXPECT_TRUE(store->wait(place, 60)) << at(app, place + ".error");
}

// Fetches the small box from USGS: run with CVC_REAL_PLACE_LIVE=1 (needs the network).
TEST(WorldRealPlace, LiveFetchFromUsgs) {
  if (!std::getenv("CVC_REAL_PLACE_LIVE"))
    GTEST_SKIP() << "set CVC_REAL_PLACE_LIVE=1 to fetch from USGS";
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "no HTTP backend in this build";
  cvc_test::TempPath cache("real_place_live");
  cvc::app app;
  const real_place_params p = small_box();
  real_place_fetch_options o;
  o.cache_dir = cache.string();
  const real_place_inputs in = fetch_real_place(app, p, o);
  const city_bundle_files files = real_place_bundle(app, p, in);
  const city_bundle b = load_city_bundle(app, city_bundle_memory_reader(files), "live");
  const auto hf = b.geometry.find("terrain")->height_field();
  float lo = 1e9f, hi = -1e9f;
  for (int r = 0; r < hf->rows(); ++r)
    for (int c = 0; c < hf->cols(); ++c) {
      lo = std::min(lo, hf->height_at(r, c));
      hi = std::max(hi, hf->height_at(r, c));
    }
  // South Austin, along the river terraces: about 135 to 145 m.
  EXPECT_GT(lo, 100.0f);
  EXPECT_LT(hi, 200.0f);
  std::printf("live: %d x %d samples, %.2f .. %.2f m, dem sha256 %s\n", hf->rows(), hf->cols(), lo,
              hi, in.dem.sha256.c_str());
}

// The same with OpenStreetMap, a few blocks of south Austin on a fixed day.
TEST(WorldRealPlace, LiveFetchFromOverpass) {
  if (!std::getenv("CVC_REAL_PLACE_LIVE"))
    GTEST_SKIP() << "set CVC_REAL_PLACE_LIVE=1 to fetch from USGS and Overpass";
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "no HTTP backend in this build";
  cvc_test::TempPath cache("real_place_live_osm");
  cvc::app app;
  real_place_params p;
  p.south = 30.250;
  p.west = -97.760;
  p.north = 30.256;
  p.east = -97.752;
  p.osm_date = "2026-12-01";
  real_place_fetch_options o;
  o.cache_dir = cache.string();
  const real_place_inputs in = fetch_real_place(app, p, o);
  const auto t0 = std::chrono::steady_clock::now();
  const city_bundle_files files = real_place_bundle(app, p, in);
  const double ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  const auto buildings = json_file(files, "buildings.json"),
             streets = json_file(files, "streets.json");
  const std::size_t n = buildings.get_child("buildings").size();
  EXPECT_GT(n, 400u);
  EXPECT_LT(buildings.get<int>("skipped"), 10);
  EXPECT_GT(streets.get_child("segments").size(), 300u);
  // No wall ends above the ground, but a canopy's or another lifted building's.
  const world_geometry w = real_place_world(p, in);
  const auto ground = w.find("terrain")->height_field();
  const real_place_frame f = real_place_frame_of(p);
  const auto &g = *w.find("buildings")->geometry;
  double gap = -1e9;
  std::size_t at = 0, lifted = 0;
  for (const auto &kv : buildings.get_child("buildings")) {
    const std::vector<std::string> row = row_of(kv.second);
    const std::size_t end = at + std::stoul(row[9]);
    const bool up = std::stod(row[4]) > 0.0;
    lifted += up;
    for (; at < end; ++at) {
      const auto &t = g.const_tris()[at];
      const double low = std::min(
          {g.const_points()[t[0]][2], g.const_points()[t[1]][2], g.const_points()[t[2]][2]});
      for (const auto i : t) {
        const auto &v = g.const_points()[i];
        if (!up && g.const_normals()[i][2] == 0.0 && v[2] == low)
          gap = std::max(gap, v[2] - ground->height(std::min(std::max(v[0], f.min_x), f.max_x),
                                                    std::min(std::max(v[1], f.min_y), f.max_y)));
      }
    }
  }
  EXPECT_EQ(at, g.const_tris().size());
  EXPECT_LE(gap, 0.0);
  std::printf(
      "live: the highest wall foot is %.2f m from the ground (%zu lifted buildings aside)\n", gap,
      lifted);
  if (const char *dir = std::getenv("CVC_REAL_PLACE_OUT"))
    write_city_bundle(dir, files);
  std::printf("live: %zu buildings (%d skipped), %zu street segments, built in %.0f ms, osm sha256 "
              "%s, hash %s\n",
              n, buildings.get<int>("skipped"), streets.get_child("segments").size(), ms,
              in.osm.sha256.c_str(), city_bundle_hash(files).c_str());
}

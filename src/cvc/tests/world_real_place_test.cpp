/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Real places, RP2 (cvc/world/geo.h, cvc/world/real_place.h; docs/roadmap/REAL-PLACES.md): the
// UTM frame against PROJ, the params, the frame and its elevation request, decoding a 3DEP reply,
// the bundle (deterministic, read back with its geo), and the fetch through a fake HTTP client.
// A live fetch from USGS runs only with CVC_REAL_PLACE_LIVE set.

#include "temp_path.h"

#include <algorithm>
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
#include <cvc/world/city_bundle.h>
#include <cvc/world/geo.h>
#include <cvc/world/real_place.h>
#include <filesystem>
#include <functional>
#include <future>
#include <gtest/gtest.h>
#include <memory>
#include <sstream>
#include <string>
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
            R"({"bbox":{"east":-97.74,"north":30.27,"south":30.25,"west":-97.760001},"cell_m":1})");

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
  EXPECT_EQ(b.generator.version, "1");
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

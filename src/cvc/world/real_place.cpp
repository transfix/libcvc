/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Real places, the deterministic half (cvc/world/real_place.h): params, the frame, the elevation
// request, decoding its reply, and the bundle. The fetch is real_place_fetch.cpp.

#include <algorithm>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cvc/core/text.h>
#include <cvc/geometry/height_field.h>
#include <cvc/state/state_blob_store.h> // sha256_hex
#include <cvc/world/real_place.h>
#include <cvc/world/surface.h>
#include <deque>
#include <sstream>
#include <stdexcept>

namespace cvc {
namespace world {

namespace {

namespace pt = boost::property_tree;

// ── Exact text ──────────────────────────────────────────────────────────────────────────────────

// A value in millionths as a decimal: no exponent, no trailing zeros, "-0" as "0".
std::string millionths_text(long long m) {
  const bool neg = m < 0;
  const unsigned long long a =
      neg ? 0ull - static_cast<unsigned long long>(m) : static_cast<unsigned long long>(m);
  std::string s = std::to_string(a / 1000000ull);
  unsigned long long frac = a % 1000000ull;
  if (frac != 0) {
    std::string f = std::to_string(frac);
    f.insert(0, 6 - f.size(), '0');
    while (!f.empty() && f.back() == '0')
      f.pop_back();
    s += "." + f;
  }
  return (neg && a != 0 ? "-" : "") + s;
}

long long to_millionths(double v) { return std::llround(v * 1e6); }
double from_millionths(long long m) { return static_cast<double>(m) / 1e6; }

// Half-metres as a decimal: twice the value in, "620000" or "620000.5" out.
std::string halves_text(long long twice) {
  const bool neg = twice < 0;
  const long long a = neg ? -twice : twice;
  std::string s = std::to_string(a / 2) + (a % 2 ? ".5" : "");
  return (neg ? "-" : "") + s;
}

std::string json_string(const std::string &v) {
  std::string out = "\"";
  for (const char ch : v) {
    const unsigned char c = static_cast<unsigned char>(ch);
    switch (c) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      if (c < 0x20) {
        char b[8];
        std::snprintf(b, sizeof b, "\\u%04x", c);
        out += b;
      } else {
        out.push_back(ch);
      }
    }
  }
  return out + "\"";
}

double number_field(const pt::ptree &j, const std::string &key) {
  const auto v = j.get_optional<std::string>(key);
  double d = 0.0;
  if (!v || !cvc::text::parse_number(*v, d) || !std::isfinite(d))
    throw std::invalid_argument("real_place: params: '" + key + "' is missing or not a number");
  return d;
}

void check_params(const real_place_params &p) {
  for (const double v : {p.south, p.west, p.north, p.east})
    if (!std::isfinite(v))
      throw std::invalid_argument("real_place: the box has a value that is not finite");
  if (!(p.south < p.north) || !(p.west < p.east))
    throw std::invalid_argument("real_place: the box is empty or inverted (south < north and "
                                "west < east are needed)");
  if (p.south < -84.0 || p.north > 84.0)
    throw std::invalid_argument("real_place: the box is outside UTM's latitudes [-84, 84]");
  if (p.west < -180.0 || p.east > 180.0)
    throw std::invalid_argument("real_place: the box is outside longitudes [-180, 180]");
  if (p.east - p.west > 6.0)
    throw std::invalid_argument("real_place: the box is more than 6 degrees wide");
  if (p.cell_m < 1 || p.cell_m > 100)
    throw std::invalid_argument("real_place: cell_m is not a whole number of metres in 1..100");
}

std::uint32_t le32(const char *p) {
  const auto *u = reinterpret_cast<const unsigned char *>(p);
  return static_cast<std::uint32_t>(u[0]) | (static_cast<std::uint32_t>(u[1]) << 8) |
         (static_cast<std::uint32_t>(u[2]) << 16) | (static_cast<std::uint32_t>(u[3]) << 24);
}

float le_float(const char *p) {
  const std::uint32_t bits = le32(p);
  float f;
  std::memcpy(&f, &bits, sizeof f);
  return f;
}

// An ArcGIS error reply's message, or the start of whatever came back.
std::string error_reply_text(const std::string &bytes) {
  try {
    std::istringstream in(bytes);
    pt::ptree j;
    pt::read_json(in, j);
    const std::string msg = j.get<std::string>("error.message", "");
    if (!msg.empty())
      return msg;
  } catch (const std::exception &) {
  }
  std::string head = bytes.substr(0, 200);
  for (char &c : head)
    if (static_cast<unsigned char>(c) < 0x20)
      c = ' ';
  return head;
}

void check_input(const real_place_input &in, const char *name) {
  if (!in.bytes)
    throw std::invalid_argument(std::string("real_place: input '") + name + "' has no bytes");
  const std::string sha =
      sha256_hex(reinterpret_cast<const unsigned char *>(in.bytes->data()), in.bytes->size());
  if (!in.sha256.empty() && sha != in.sha256)
    throw std::invalid_argument(std::string("real_place: input '") + name +
                                "''s bytes do not match its SHA-256");
}

std::string input_json(const real_place_input &in) {
  const std::string sha =
      in.sha256.empty()
          ? sha256_hex(reinterpret_cast<const unsigned char *>(in.bytes->data()), in.bytes->size())
          : in.sha256;
  return "{\"sha256\":" + json_string(sha) + ",\"uri\":" + json_string(in.uri) + "}";
}

const char *kAttribution = "{\n"
                           "  \"sources\": [\n"
                           "    {\n"
                           "      \"layer\": \"terrain\",\n"
                           "      \"name\": \"USGS 3D Elevation Program (3DEP) Bare Earth DEM\",\n"
                           "      \"licence\": \"Public domain (U.S. Government work)\",\n"
                           "      \"credit\": \"USGS National Map 3D Elevation Program (3DEP)\",\n"
                           "      \"url\": \"https://www.usgs.gov/3d-elevation-program\"\n"
                           "    }\n"
                           "  ]\n"
                           "}\n";

} // namespace

// ── Params ──────────────────────────────────────────────────────────────────────────────────────

real_place_params real_place_params_from_json(const std::string &json) {
  pt::ptree j;
  try {
    std::istringstream in(json.empty() ? std::string("{}") : json);
    pt::read_json(in, j);
  } catch (const std::exception &e) {
    throw std::invalid_argument("real_place: params are not a JSON object: " +
                                std::string(e.what()));
  }
  const auto box = j.get_child_optional("bbox");
  if (!box)
    throw std::invalid_argument("real_place: params have no 'bbox'");
  real_place_params p;
  double s, w, n, e;
  if (box->count("south") || box->count("west") || box->count("north") || box->count("east")) {
    s = number_field(*box, "south");
    w = number_field(*box, "west");
    n = number_field(*box, "north");
    e = number_field(*box, "east");
  } else {
    // [south, west, north, east]: a ptree array is children with empty keys.
    std::vector<double> v;
    for (const auto &kv : *box) {
      double d = 0.0;
      if (!kv.first.empty() || !cvc::text::parse_number(kv.second.data(), d) || !std::isfinite(d))
        throw std::invalid_argument("real_place: params: 'bbox' is not [south, west, north, east]");
      v.push_back(d);
    }
    if (v.size() != 4)
      throw std::invalid_argument("real_place: params: 'bbox' is not [south, west, north, east]");
    s = v[0];
    w = v[1];
    n = v[2];
    e = v[3];
  }
  p.south = from_millionths(to_millionths(s));
  p.west = from_millionths(to_millionths(w));
  p.north = from_millionths(to_millionths(n));
  p.east = from_millionths(to_millionths(e));
  if (const auto c = j.get_optional<std::string>("cell_m")) {
    double d = 0.0;
    if (!cvc::text::parse_number(*c, d) || d != std::floor(d) || d < 1.0 || d > 100.0)
      throw std::invalid_argument("real_place: cell_m is not a whole number of metres in 1..100");
    p.cell_m = static_cast<int>(d);
  }
  check_params(p);
  return p;
}

std::string real_place_params_json(const real_place_params &p) {
  return "{\"bbox\":{\"east\":" + millionths_text(to_millionths(p.east)) +
         ",\"north\":" + millionths_text(to_millionths(p.north)) +
         ",\"south\":" + millionths_text(to_millionths(p.south)) +
         ",\"west\":" + millionths_text(to_millionths(p.west)) +
         "},\"cell_m\":" + std::to_string(p.cell_m) + "}";
}

// ── The frame ───────────────────────────────────────────────────────────────────────────────────

real_place_frame real_place_frame_of(const real_place_params &p) {
  check_params(p);
  real_place_frame f;
  f.cell_m = p.cell_m;
  const geo::lat_lon centre{(p.south + p.north) / 2.0, (p.west + p.east) / 2.0};
  f.zone = geo::utm_zone(centre.lon);
  f.north = centre.lat >= 0.0;
  f.epsg = geo::utm_epsg(f.zone, f.north);
  const geo::utm_point o = geo::to_utm(centre, f.zone, f.north);
  f.origin_easting = static_cast<double>(std::llround(o.easting));
  f.origin_northing = static_cast<double>(std::llround(o.northing));

  double min_e = 1e300, max_e = -1e300, min_n = 1e300, max_n = -1e300;
  for (const geo::lat_lon c : {geo::lat_lon{p.south, p.west}, geo::lat_lon{p.south, p.east},
                               geo::lat_lon{p.north, p.west}, geo::lat_lon{p.north, p.east}}) {
    const geo::utm_point u = geo::to_utm(c, f.zone, f.north);
    min_e = std::min(min_e, u.easting);
    max_e = std::max(max_e, u.easting);
    min_n = std::min(min_n, u.northing);
    max_n = std::max(max_n, u.northing);
  }
  const double cell = p.cell_m;
  const long long c0 = static_cast<long long>(std::floor((min_e - f.origin_easting) / cell));
  const long long c1 = static_cast<long long>(std::ceil((max_e - f.origin_easting) / cell));
  const long long r0 = static_cast<long long>(std::floor((min_n - f.origin_northing) / cell));
  const long long r1 = static_cast<long long>(std::ceil((max_n - f.origin_northing) / cell));
  const long long cols = c1 - c0 + 1, rows = r1 - r0 + 1;
  if (cols > real_place_max_samples || rows > real_place_max_samples)
    throw std::invalid_argument("real_place: the terrain would be " + std::to_string(cols) + " x " +
                                std::to_string(rows) + " samples; one request takes at most " +
                                std::to_string(real_place_max_samples) +
                                " a side (a smaller box, or a larger cell_m)");
  f.cols = static_cast<int>(std::max(2LL, cols));
  f.rows = static_cast<int>(std::max(2LL, rows));
  f.min_x = static_cast<double>(c0 * p.cell_m);
  f.min_y = static_cast<double>(r0 * p.cell_m);
  f.max_x = f.min_x + static_cast<double>((f.cols - 1) * p.cell_m);
  f.max_y = f.min_y + static_cast<double>((f.rows - 1) * p.cell_m);
  return f;
}

std::string real_place_dem_url(const real_place_frame &f) {
  // Twice each coordinate, so a half cell stays an integer: the box is the samples' extent grown
  // by half a cell, so each pixel is centred on a sample.
  const long long oe = std::llround(f.origin_easting) * 2, on = std::llround(f.origin_northing) * 2;
  const long long c = f.cell_m;
  const long long xmin = oe + std::llround(f.min_x) * 2 - c,
                  xmax = oe + std::llround(f.max_x) * 2 + c;
  const long long ymin = on + std::llround(f.min_y) * 2 - c,
                  ymax = on + std::llround(f.max_y) * 2 + c;
  const std::string sr = std::to_string(f.epsg);
  return "https://elevation.nationalmap.gov/arcgis/rest/services/3DEPElevation/ImageServer/"
         "exportImage?bbox=" +
         halves_text(xmin) + "," + halves_text(ymin) + "," + halves_text(xmax) + "," +
         halves_text(ymax) + "&bboxSR=" + sr + "&imageSR=" + sr +
         "&size=" + std::to_string(f.cols) + "," + std::to_string(f.rows) +
         "&format=bsq&pixelType=F32&interpolation=RSP_BilinearInterpolation&f=image";
}

// ── Decoding the elevation ──────────────────────────────────────────────────────────────────────

real_place_dem decode_real_place_dem(const std::string &bytes, int rows, int cols) {
  if (rows < 2 || cols < 2)
    throw std::invalid_argument("real_place: the DEM needs at least 2 x 2 samples");
  const std::size_t n = static_cast<std::size_t>(rows) * static_cast<std::size_t>(cols);
  const std::size_t mask_bytes = (n + 7) / 8;
  const bool has_mask = bytes.size() == n * 4 + mask_bytes;
  if (bytes.size() != n * 4 && !has_mask)
    throw std::runtime_error("real_place: the DEM reply is " + std::to_string(bytes.size()) +
                             " bytes, not " + std::to_string(rows) + " x " + std::to_string(cols) +
                             " float32s: " + error_reply_text(bytes));
  real_place_dem d;
  d.rows = rows;
  d.cols = cols;
  d.heights.resize(n);
  std::vector<char> valid(n, 1);
  for (std::size_t i = 0; i < n; ++i) {
    const float h = le_float(bytes.data() + 4 * i);
    d.heights[i] = h;
    bool ok = std::isfinite(h) && h >= -1000.0f && h <= 9000.0f;
    if (ok && has_mask) {
      const unsigned char m = static_cast<unsigned char>(bytes[n * 4 + i / 8]);
      ok = ((m >> (7 - i % 8)) & 1u) != 0;
    }
    valid[i] = ok ? 1 : 0;
  }
  // Fill each invalid sample from its nearest valid one, breadth first from all valid samples at
  // once, in row-major order, so the result does not depend on anything but the bytes.
  std::deque<std::size_t> q;
  for (std::size_t i = 0; i < n; ++i)
    if (valid[i])
      q.push_back(i);
  if (q.empty())
    throw std::runtime_error("real_place: the DEM reply has no valid sample");
  while (!q.empty()) {
    const std::size_t i = q.front();
    q.pop_front();
    const std::size_t r = i / cols, c = i % cols;
    const std::size_t nb[4] = {r > 0 ? i - cols : n, c > 0 ? i - 1 : n,
                               c + 1 < std::size_t(cols) ? i + 1 : n,
                               r + 1 < std::size_t(rows) ? i + cols : n};
    for (const std::size_t j : nb)
      if (j < n && !valid[j]) {
        valid[j] = 1;
        d.heights[j] = d.heights[i];
        ++d.filled;
        q.push_back(j);
      }
  }
  return d;
}

// ── The world and its bundle ────────────────────────────────────────────────────────────────────

world_geometry real_place_world(const real_place_params &p, const real_place_inputs &inputs) {
  check_input(inputs.dem, "dem");
  const real_place_frame f = real_place_frame_of(p);
  const real_place_dem dem = decode_real_place_dem(*inputs.dem.bytes, f.rows, f.cols);
  // The reply runs north first; the height field's row 0 is the minimum y.
  std::vector<float> heights(dem.heights.size());
  const std::size_t cols = static_cast<std::size_t>(f.cols);
  for (int r = 0; r < f.rows; ++r)
    std::copy_n(dem.heights.begin() + static_cast<std::ptrdiff_t>((f.rows - 1 - r) * cols), cols,
                heights.begin() + static_cast<std::ptrdiff_t>(r * cols));
  auto field = std::make_shared<cvc::height_field>(
      f.rows, f.cols, f.min_x, f.min_y, static_cast<double>(f.cell_m),
      static_cast<double>(f.cell_m), std::move(heights));
  world_geometry w;
  geometry_item t;
  t.name = "terrain";
  t.geometry = field;
  t.surface = surface_registry::builtin().by_name("dirt");
  w.add(t);
  return w;
}

city_bundle_files real_place_bundle(app &ctx, const real_place_params &p,
                                    const real_place_inputs &inputs) {
  const world_geometry w = real_place_world(p, inputs);
  const real_place_frame f = real_place_frame_of(p);

  city_bundle_write info;
  info.generator.name = real_place_generator;
  info.generator.version = std::to_string(real_place_generator_version);
  info.generator.seed = 0;
  // The params, and each input by content (REAL-PLACES.md section 2): the same params and inputs
  // build the same world.
  std::string params = real_place_params_json(p);
  params.pop_back(); // the closing brace
  params += ",\"inputs\":{\"dem\":" + input_json(inputs.dem) + "}}";
  info.generator.params = params;

  city_bundle_geo g;
  g.epsg = f.epsg;
  g.origin_easting = f.origin_easting;
  g.origin_northing = f.origin_northing;
  g.south = p.south;
  g.west = p.west;
  g.north = p.north;
  g.east = p.east;
  info.geo = g;
  info.extra["attribution.json"] = std::make_shared<const std::string>(kAttribution);
  return city_bundle_bytes(ctx, w, info);
}

} // namespace world
} // namespace cvc

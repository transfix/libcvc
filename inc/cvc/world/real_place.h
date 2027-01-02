/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::world real places — a world for any place in the US, from public data
// (docs/roadmap/REAL-PLACES.md). RP2: the frame and the terrain. RP3: buildings, streets, the
// ground's surfaces and the water, from OpenStreetMap.
//
// Two stages (REAL-PLACES.md section 2):
//   fetch   real_place_params -> real_place_inputs: the network, not deterministic. Each input is
//           a service's reply, kept in a content cache with where it came from.
//   build   (params, inputs) -> a version 2 city bundle (city_bundle.h): deterministic. The same
//           inputs give the same bytes and the same content hash on every platform.
//
// The frame (section 4): UTM on WGS 84 in the zone of the box's centre; world x east, y north,
// z up, in metres, origin at the box's centre in UTM rounded to a whole metre. The terrain's
// samples are a whole number of cells from the origin, so the grid is the same wherever the box's
// edges fall inside a cell.
//
// The terrain (section 3): USGS 3DEP's Bare Earth DEM ImageServer, asked for the grid in the
// world's UTM zone as raw little-endian float32 (`format=bsq`), one sample per pixel centre: the
// request's box is the terrain's bounds grown by half a cell, so pixel (r, c) is centred on
// sample (r, c). Public domain; the bundle credits it in attribution.json.
//
// OpenStreetMap (sections 5 and 6), from the Overpass API: the buildings as one mesh seated on the
// terrain, the streets as a network and a surface draped over it, and a surface for each terrain
// cell. Water is a surface only: the bundle has no water level. What the meshes cannot say is in
// files beside them, which a reader that does not know them ignores:
//   buildings.json     a row a building, in buildings.glb's order of triangles: its OSM element,
//                      height and where that came from, levels, area, ground, top and surface
//   streets.json       the network, as a generated world's
//   roads.json         the OSM ways under it (name, mode, oneway, bridge, tunnel, layer, lanes),
//                      and for each of streets.json's segments the index of its way
//   water_bodies.json  each water area's outline, and its level: the lowest ground on its shore
// Bridges and tunnels are in the network, marked, and not in the draped surface. An area whose
// outline passes wholly outside the box (a lake or a park all of it lies in) is not found.
// The data is under the ODbL 1.0, and so are a bundle's files made from it.

#ifndef CVC_WORLD_REAL_PLACE_H
#define CVC_WORLD_REAL_PLACE_H

#include <cstddef>
#include <cvc/net/http_client.h>
#include <cvc/world/city_bundle.h>
#include <cvc/world/geo.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace world {

// The generator's name and output version, as a bundle's world.json names them.
inline constexpr const char *real_place_generator = "real_place";
inline constexpr int real_place_generator_version = 2;

// The most samples a side one elevation request returns (the service's maxImageWidth/Height).
inline constexpr int real_place_max_samples = 8000;

// The longest side (m) the OpenStreetMap layers are fetched for: the Overpass API is shared, and is
// not for bulk downloads.
inline constexpr int real_place_max_osm_m = 30000;

// What to build: a box on WGS 84 in degrees, and the terrain's spacing in whole metres (1 to 100).
// Degrees are held to millionths (about 0.1 m), as a world spec holds its real parameters
// (WORLD_IDENTITY.md section 2.2), so the params' text is exact.
struct real_place_params {
  double south = 0.0, west = 0.0, north = 0.0, east = 0.0;
  int cell_m = 1;
  // The layers over the terrain, which is always made.
  bool buildings = true, streets = true, surfaces = true;
  // OpenStreetMap as it was at the start of this day (UTC), "2026-12-01"; empty: as it is when
  // fetched.
  std::string osm_date;

  bool osm() const { return buildings || streets || surfaces; }
};

// The params from a JSON object: {"bbox": {"south": .., "west": .., "north": .., "east": ..},
// "cell_m": 1, "layers": ["terrain", "buildings", "streets", "surfaces"], "osm_date": "2026-12-01"}
// (all but the box optional; every layer by default), or with "bbox" as [south, west, north, east].
// Throws std::invalid_argument for missing or malformed fields, a box that is empty, inverted,
// outside UTM's latitudes or wider than 6 degrees, a cell_m outside 1..100, or an unknown layer.
real_place_params real_place_params_from_json(const std::string &json);
// The params as canonical JSON: no whitespace, keys sorted, degrees as decimals to millionths.
std::string real_place_params_json(const real_place_params &p);

// Where the world is: its UTM zone, origin, and the terrain's grid.
struct real_place_frame {
  int zone = 0;
  bool north = true;
  int epsg = 0;
  double origin_easting = 0.0, origin_northing = 0.0;        // world (0, 0): whole metres
  double min_x = 0.0, min_y = 0.0, max_x = 0.0, max_y = 0.0; // the terrain's corner samples
  int rows = 0, cols = 0;
  int cell_m = 1;
};

// The frame for `p`: the box's four corners in its centre's zone, the smallest grid of whole
// cells from the origin that covers them. Throws std::invalid_argument for params
// real_place_params_from_json would refuse, or a grid wider than real_place_max_samples.
real_place_frame real_place_frame_of(const real_place_params &p);

// The 3DEP request for the frame's terrain (an exportImage URL, no credentials).
std::string real_place_dem_url(const real_place_frame &f);

// The Overpass request for the OpenStreetMap layers over the frame's terrain (an interpreter URL,
// no credentials). Throws std::invalid_argument for a terrain over real_place_max_osm_m a side.
std::string real_place_osm_url(const real_place_params &p, const real_place_frame &f);

// One fetched input: the request, its reply's bytes and their SHA-256 (lowercase hex). `retrieved`
// (UTC, ISO 8601) is provenance only: the build never reads it.
struct real_place_input {
  std::string uri;
  std::string sha256;
  std::string retrieved;
  std::shared_ptr<const std::string> bytes;
};

struct real_place_inputs {
  real_place_input dem;
  // The extract in its canonical form (osm::to_json), so the same data has the same SHA-256
  // whenever it was fetched. Not needed for a place that is terrain only.
  real_place_input osm;
};

// A 3DEP `bsq` reply as heights: rows x cols little-endian float32, north row first, optionally
// followed by a validity mask of one bit a sample (row-major, most significant bit first; 1 is
// valid). A sample the mask marks invalid, that is not finite, or that is outside [-1000, 9000] m
// takes the height of its nearest valid sample (breadth first, 4-connected). Throws
// std::runtime_error for a reply of the wrong size (an ArcGIS error reply is JSON: its message is
// in the error) or with no valid sample.
struct real_place_dem {
  int rows = 0, cols = 0;
  std::vector<float> heights; // north row first
  std::size_t filled = 0;     // samples that took a neighbour's height
};
real_place_dem decode_real_place_dem(const std::string &bytes, int rows, int cols);

// Build the world for `p` from `inputs` as a version 2 bundle's files: the terrain (terrain.json
// and terrain.f32), the OpenStreetMap layers asked for (buildings.glb, roads.glb,
// terrain_surfaces.u16 and the files above), world.json with the generator (`real_place`, its
// version, the params and each input's uri and SHA-256) and `geo`, and attribution.json. Throws
// std::invalid_argument when an input is missing or its bytes do not match its SHA-256,
// std::runtime_error as decode_real_place_dem and osm::parse do.
city_bundle_files real_place_bundle(app &ctx, const real_place_params &p,
                                    const real_place_inputs &inputs);

// The world itself, as real_place_bundle's files would load: its items `terrain` and, where there
// are any, `buildings` and `roads` (drawn only: the terrain under them is what is stood on).
world_geometry real_place_world(const real_place_params &p, const real_place_inputs &inputs);

struct real_place_fetch_options {
  // The content cache: each reply as <key>.bin with <key>.json (its uri, SHA-256 and when it was
  // retrieved), <key> the SHA-256 of its uri. A reply already there is used without a request.
  // Empty: nothing is kept.
  std::string cache_dir;
  // A transport failure or a 5xx is tried again, after 1, 2, 4 ... s; a 429 (the service asks for
  // fewer requests) after 5, 10, 20 ... s.
  int attempts = 4;
  // How a wait between attempts passes (milliseconds); empty: the thread sleeps. A test passes one
  // that returns at once.
  std::function<void(int)> sleep;
  // What sends a request and waits for its reply. A caller with rules of its own about the network
  // passes one that keeps them; what it throws ends the fetch at once, with no more attempts.
  std::function<cvc::net::HttpResponse(const cvc::net::HttpRequest &)> send;
};

// Fetch what real_place_bundle needs for `p`, through options.send, which must be set.
// Throws std::runtime_error when a request fails after its attempts, the service answers with an
// error, or a reply does not decode.
real_place_inputs fetch_real_place(const real_place_params &p,
                                   const real_place_fetch_options &options);
// The same through `ctx`'s HTTP client (cvc/net/http_client.h) when options.send is not set. That
// client must block: a browser's fetch does not, and only a cached place is found through it.
real_place_inputs fetch_real_place(app &ctx, const real_place_params &p,
                                   const real_place_fetch_options &options = {});

} // namespace world
} // namespace cvc

#endif // CVC_WORLD_REAL_PLACE_H

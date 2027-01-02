/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <cvc/ariadne/real_place_dataset.h>
#include <cvc/world/real_place.h>
#include <filesystem>
#include <stdexcept>
#include <string>

namespace cvc {
namespace ariadne {

namespace {

constexpr const char *kDem = "dem";
constexpr const char *kOsm = "osm";

world::real_place_params params_of(const DataSpec &spec) {
  return world::real_place_params_from_json(spec.params);
}

} // namespace

std::vector<cvc::archive::file> real_place_sources(
    const DataSpec &spec,
    const std::function<cvc::net::HttpResponse(const cvc::net::HttpRequest &)> &send) {
  try {
    world::real_place_fetch_options options;
    const std::string cache = data_cache_dir();
    if (!cache.empty())
      options.cache_dir = (std::filesystem::path(cache) / "real_place").string();
    options.send = send;
    const world::real_place_params p = params_of(spec);
    const world::real_place_inputs inputs = world::fetch_real_place(p, options);
    std::vector<cvc::archive::file> files{{kDem, inputs.dem.bytes}};
    if (p.osm())
      files.push_back({kOsm, inputs.osm.bytes});
    return files;
  } catch (const std::exception &e) {
    throw std::runtime_error("generate: real_place: " + std::string(e.what()));
  }
}

std::vector<cvc::archive::file> real_place_dataset(DataDecode &d) {
  world::city_bundle_files files;
  try {
    const world::real_place_params p = params_of(d.spec);
    world::real_place_inputs inputs;
    const world::real_place_frame f = world::real_place_frame_of(p);
    inputs.dem.uri = world::real_place_dem_url(f);
    inputs.dem.bytes = d.file(kDem);
    if (p.osm()) {
      inputs.osm.uri = world::real_place_osm_url(p, f);
      inputs.osm.bytes = d.file(kOsm);
    }
    files = world::real_place_bundle(d.app, p, inputs);
  } catch (const std::exception &e) {
    throw std::runtime_error("generate: real_place: " + std::string(e.what()));
  }
  std::vector<cvc::archive::file> out;
  for (const auto &[name, bytes] : files)
    out.push_back({name, bytes});
  return out;
}

} // namespace ariadne
} // namespace cvc

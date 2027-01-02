/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// What real_place.cpp takes from OpenStreetMap (real_place_osm.cpp): the buildings, the streets and
// the ground's surfaces over a terrain already made.

#ifndef CVC_WORLD_REAL_PLACE_OSM_H
#define CVC_WORLD_REAL_PLACE_OSM_H

#include <cvc/geometry/geometry.h>
#include <cvc/geometry/height_field.h>
#include <cvc/world/city_bundle.h>
#include <cvc/world/osm.h>
#include <cvc/world/real_place.h>
#include <memory>
#include <vector>

namespace cvc {
namespace world {

struct real_place_layers {
  std::shared_ptr<const cvc::geometry> buildings; // null: none
  std::shared_ptr<const cvc::geometry> roads;     // null: none
  std::vector<cvc::face_material_t> surfaces;     // one per terrain cell, or empty: not asked for
  // buildings.json, streets.json, roads.json and water_bodies.json, for the layers asked for.
  city_bundle_files extra;
};

real_place_layers real_place_layers_of(const real_place_params &p, const real_place_frame &f,
                                       const osm::extract &e, const cvc::height_field &terrain);

} // namespace world
} // namespace cvc

#endif // CVC_WORLD_REAL_PLACE_OSM_H

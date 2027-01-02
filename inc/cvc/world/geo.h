/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::world::geo — the geographic frame a real place is built in
// (docs/roadmap/REAL-PLACES.md, section 4): UTM on WGS 84, without a projection library.
//
// The transverse Mercator is Krüger's series in n to order 6, as Karney (2011, "Transverse
// Mercator with an accuracy of a few nanometers") gives it: well under a millimetre anywhere a
// zone is used, and a few millimetres 10 degrees off its central meridian. The inverse solves the
// conformal latitude by Newton's method. Zones are the standard 6-degree ones, numbered 1 to 60
// from 180 W; the Norway and Svalbard exceptions are not applied (no US place falls in them).

#ifndef CVC_WORLD_GEO_H
#define CVC_WORLD_GEO_H

#include <string>

namespace cvc {
namespace world {
namespace geo {

// A point on WGS 84, in degrees: latitude north positive, longitude east positive.
struct lat_lon {
  double lat = 0.0;
  double lon = 0.0;
};

// A point in a UTM zone: easting and northing in metres (false easting 500 km; false northing
// 10,000 km in the south).
struct utm_point {
  int zone = 0;
  bool north = true;
  double easting = 0.0;
  double northing = 0.0;
};

// The zone a longitude falls in, 1 to 60 (180 W starts zone 1; 180 E is zone 60). Throws
// std::invalid_argument for a longitude that is not finite or outside [-180, 180].
int utm_zone(double lon);
// The central meridian of a zone, in degrees.
double utm_central_meridian(int zone);
// The EPSG code of a zone: 32600 + zone north, 32700 + zone south.
int utm_epsg(int zone, bool north);

// Project `p` into `zone` (north or south of the equator as given), which need not be the zone
// `p` falls in: a box keeps its centre's zone. Throws std::invalid_argument for a latitude outside
// [-84, 84] (UTM's range), a zone outside 1..60, or a point more than 30 degrees of longitude off
// the zone's central meridian.
utm_point to_utm(const lat_lon &p, int zone, bool north);
// Project `p` into the zone it falls in, north or south by its latitude.
utm_point to_utm(const lat_lon &p);
// The inverse. Throws std::invalid_argument for a zone outside 1..60 or a coordinate that is not
// finite.
lat_lon from_utm(const utm_point &p);

} // namespace geo
} // namespace world
} // namespace cvc

#endif // CVC_WORLD_GEO_H

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <cmath>
#include <cvc/algo/det_math.h>
#include <cvc/world/geo.h>
#include <stdexcept>

namespace cvc {
namespace world {
namespace geo {

namespace {

// The frame decides a world's grid, so it is made of functions that give the same bits everywhere
// (WORLD_IDENTITY.md section 4.3, D2): no libm transcendental, asinh and atanh included.
namespace det = cvc::algo::det;

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;

// WGS 84 and UTM's constants.
constexpr double kA = 6378137.0;
constexpr double kF = 1.0 / 298.257223563;
constexpr double kK0 = 0.9996;
constexpr double kFalseEasting = 500000.0;
constexpr double kFalseNorthingSouth = 10000000.0;

// Krüger's series to order 6 (Karney 2011, eqs. 35 and 36), and the rectifying radius A.
struct series {
  double a_rect; // A: the meridian's rectifying radius
  double alpha[6];
  double beta[6];
};

constexpr series make_series() {
  const double n = kF / (2.0 - kF);
  const double n2 = n * n, n3 = n2 * n, n4 = n3 * n, n5 = n4 * n, n6 = n5 * n;
  series s{};
  s.a_rect = kA / (1.0 + n) * (1.0 + n2 / 4.0 + n4 / 64.0 + n6 / 256.0);
  s.alpha[0] =
      n / 2 - 2 * n2 / 3 + 5 * n3 / 16 + 41 * n4 / 180 - 127 * n5 / 288 + 7891 * n6 / 37800;
  s.alpha[1] =
      13 * n2 / 48 - 3 * n3 / 5 + 557 * n4 / 1440 + 281 * n5 / 630 - 1983433 * n6 / 1935360;
  s.alpha[2] = 61 * n3 / 240 - 103 * n4 / 140 + 15061 * n5 / 26880 + 167603 * n6 / 181440;
  s.alpha[3] = 49561 * n4 / 161280 - 179 * n5 / 168 + 6601661 * n6 / 7257600;
  s.alpha[4] = 34729 * n5 / 80640 - 3418889 * n6 / 1995840;
  s.alpha[5] = 212378941 * n6 / 319334400;
  s.beta[0] = n / 2 - 2 * n2 / 3 + 37 * n3 / 96 - n4 / 360 - 81 * n5 / 512 + 96199 * n6 / 604800;
  s.beta[1] = n2 / 48 + n3 / 15 - 437 * n4 / 1440 + 46 * n5 / 105 - 1118711 * n6 / 3870720;
  s.beta[2] = 17 * n3 / 480 - 37 * n4 / 840 - 209 * n5 / 4480 + 5569 * n6 / 90720;
  s.beta[3] = 4397 * n4 / 161280 - 11 * n5 / 504 - 830251 * n6 / 7257600;
  s.beta[4] = 4583 * n5 / 161280 - 108847 * n6 / 3991680;
  s.beta[5] = 20648693 * n6 / 638668800;
  return s;
}

constexpr series kKrueger = make_series();

// The first eccentricity.
double eccentricity() { return std::sqrt(kF * (2.0 - kF)); }

void check_zone(int zone) {
  if (zone < 1 || zone > 60)
    throw std::invalid_argument("geo: UTM zone " + std::to_string(zone) + " is not in 1..60");
}

// asinh, to an absolute error of a few 1e-16 (a nanometre of easting).
double det_asinh(double x) {
  const double a = std::fabs(x);
  return std::copysign(det::log(a + std::sqrt(a * a + 1.0)), x);
}

// atanh for |x| <= 0.09 (here at most the eccentricity, 0.0818) by its series, which is below one
// ULP there after x^19.
double det_atanh_small(double x) {
  const double x2 = x * x;
  double sum = 0.0;
  for (int k = 19; k >= 1; k -= 2)
    sum = sum * x2 + 1.0 / k;
  return x * sum;
}

// The conformal latitude's tangent from the geodetic latitude's (Karney 2011, eq. 7).
double tau_prime(double tau, double e) {
  const double sigma = det::sinh(e * det_atanh_small(e * tau / std::sqrt(1.0 + tau * tau)));
  return tau * std::sqrt(1.0 + sigma * sigma) - sigma * std::sqrt(1.0 + tau * tau);
}

} // namespace

int utm_zone(double lon) {
  if (!std::isfinite(lon) || lon < -180.0 || lon > 180.0)
    throw std::invalid_argument("geo: longitude is not in [-180, 180]");
  const int z = static_cast<int>(std::floor((lon + 180.0) / 6.0)) + 1;
  return z > 60 ? 60 : z;
}

double utm_central_meridian(int zone) {
  check_zone(zone);
  return -183.0 + 6.0 * zone;
}

int utm_epsg(int zone, bool north) {
  check_zone(zone);
  return (north ? 32600 : 32700) + zone;
}

utm_point to_utm(const lat_lon &p, int zone, bool north) {
  check_zone(zone);
  if (!std::isfinite(p.lat) || p.lat < -84.0 || p.lat > 84.0)
    throw std::invalid_argument("geo: latitude is not in UTM's range [-84, 84]");
  if (!std::isfinite(p.lon))
    throw std::invalid_argument("geo: longitude is not finite");
  double dlon = p.lon - utm_central_meridian(zone);
  while (dlon > 180.0)
    dlon -= 360.0;
  while (dlon < -180.0)
    dlon += 360.0;
  if (std::fabs(dlon) > 30.0)
    throw std::invalid_argument("geo: the point is more than 30 degrees off the zone's meridian");

  const series &s = kKrueger;
  const double e = eccentricity();
  const double phi = p.lat * kDeg;
  const double lam = dlon * kDeg;
  const double t = tau_prime(det::tan(phi), e);
  const double xi_p = det::atan2(t, det::cos(lam));
  const double eta_p = det_asinh(det::sin(lam) / std::sqrt(t * t + det::cos(lam) * det::cos(lam)));
  double xi = xi_p, eta = eta_p;
  for (int j = 1; j <= 6; ++j) {
    xi += s.alpha[j - 1] * det::sin(2 * j * xi_p) * det::cosh(2 * j * eta_p);
    eta += s.alpha[j - 1] * det::cos(2 * j * xi_p) * det::sinh(2 * j * eta_p);
  }
  utm_point out;
  out.zone = zone;
  out.north = north;
  out.easting = kFalseEasting + kK0 * s.a_rect * eta;
  out.northing = (north ? 0.0 : kFalseNorthingSouth) + kK0 * s.a_rect * xi;
  return out;
}

utm_point to_utm(const lat_lon &p) { return to_utm(p, utm_zone(p.lon), p.lat >= 0.0); }

lat_lon from_utm(const utm_point &p) {
  check_zone(p.zone);
  if (!std::isfinite(p.easting) || !std::isfinite(p.northing))
    throw std::invalid_argument("geo: UTM coordinate is not finite");
  const series &s = kKrueger;
  const double e = eccentricity();
  const double xi = (p.northing - (p.north ? 0.0 : kFalseNorthingSouth)) / (kK0 * s.a_rect);
  const double eta = (p.easting - kFalseEasting) / (kK0 * s.a_rect);
  double xi_p = xi, eta_p = eta;
  for (int j = 1; j <= 6; ++j) {
    xi_p -= s.beta[j - 1] * det::sin(2 * j * xi) * det::cosh(2 * j * eta);
    eta_p -= s.beta[j - 1] * det::cos(2 * j * xi) * det::sinh(2 * j * eta);
  }
  const double sh = det::sinh(eta_p), c = det::cos(xi_p);
  const double r = std::sqrt(sh * sh + c * c);
  const double tp = det::sin(xi_p) / r; // tau' of the conformal latitude
  const double lam = det::atan2(sh, c);

  // Newton's method for tau from tau' (Karney 2011, eqs. 19 and 20).
  const double e2 = e * e;
  double tau = tp;
  for (int i = 0; i < 8; ++i) {
    const double tpi = tau_prime(tau, e);
    const double dtau = (tp - tpi) / std::sqrt(1.0 + tpi * tpi) * (1.0 + (1.0 - e2) * tau * tau) /
                        ((1.0 - e2) * std::sqrt(1.0 + tau * tau));
    tau += dtau;
    if (std::fabs(dtau) < 1e-14 * std::max(1.0, std::fabs(tau)))
      break;
  }
  lat_lon out;
  out.lat = det::atan(tau) / kDeg;
  out.lon = utm_central_meridian(p.zone) + lam / kDeg;
  return out;
}

} // namespace geo
} // namespace world
} // namespace cvc

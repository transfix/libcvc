/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::world::int_polygon — the little polygon geometry a real place's footprints need
// (real_place.h), on integer coordinates: clipping to a box, triangles, and joining ways into
// rings. In every build, and with the same result on each: cvc::planar (cvc/geometry/planar.h)
// does far more, but only where libcvc has Clipper2, CDT and Shewchuk's predicates.
//
// A coordinate is within +-10^8 (real places use centimetres, so 1000 km), and areas and
// predicates are then exact. A ring is a closed chain whose last vertex joins its first, which is
// not repeated.

#ifndef CVC_WORLD_INT_POLYGON_H
#define CVC_WORLD_INT_POLYGON_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace cvc {
namespace world {
namespace int_polygon {

struct point {
  std::int64_t x = 0, y = 0;
  friend bool operator==(const point &a, const point &b) { return a.x == b.x && a.y == b.y; }
  friend bool operator!=(const point &a, const point &b) { return !(a == b); }
};
using ring = std::vector<point>;

// An outer ring, counterclockwise, and the holes in it, clockwise.
struct polygon {
  ring outer;
  std::vector<ring> holes;
};

struct box {
  point lo, hi; // both corners are inside
  bool contains(const point &p) const {
    return p.x >= lo.x && p.x <= hi.x && p.y >= lo.y && p.y <= hi.y;
  }
};

// Twice the signed area: positive for a counterclockwise ring.
std::int64_t area2(const ring &r);
// Twice the area: the outer ring's less the holes'.
std::int64_t area2(const polygon &p);

// The ring without repeated and collinear vertices, spikes included. Empty when none are left.
ring clean(const ring &r);

// At least three vertices, and no two edges meet but neighbours at their shared vertex.
bool is_simple(const ring &r);

// Is p inside by the even-odd rule? A point on the boundary may be either.
bool inside(const ring &r, const point &p);

// The part of the polygon in the box, each ring cleaned; a new vertex is rounded to the nearest
// point. A concave ring the box cuts in several pieces stays one ring, its pieces joined along the
// box's edge. Rings with nothing in the box are left out; the outer ring is empty when all is.
polygon clip(const polygon &p, const box &b);

// Triangles that cover the polygon, counterclockwise, as indices into `vertices`: the outer ring's
// vertices, then each hole's. Ear clipping, each hole first joined to the rest by a segment. For
// simple rings that do not cross, and clip's results. Empty when it finds no way through.
struct triangles {
  std::vector<point> vertices;
  std::vector<std::array<int, 3>> faces;
};
triangles triangulate(const polygon &p);

// A multipolygon's ways joined end to end into rings, each hole given to the smallest outer ring
// around it. Chains that do not close, and holes in no outer ring, are dropped and counted. The
// rings are cleaned; whether they are simple is not checked.
std::vector<polygon> assemble(const std::vector<std::vector<point>> &outer,
                              const std::vector<std::vector<point>> &inner,
                              std::size_t *dropped = nullptr);

} // namespace int_polygon
} // namespace world
} // namespace cvc

#endif // CVC_WORLD_INT_POLYGON_H

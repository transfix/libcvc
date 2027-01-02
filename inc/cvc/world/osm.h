/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::world::osm — an OpenStreetMap extract: the ways and relations an Overpass API reply holds
// (`[out:json]` with `out body geom`), with their tags and geometry.
//
// Coordinates are degrees in ten-millionths, as OSM stores them, so reading and writing them is
// exact. to_json writes an extract in one canonical form, which parse reads back: a reply's header
// has the time it was answered, so two replies with the same data differ, and their canonical forms
// do not. real_place.h keeps an extract in that form.
//
// OSM data is © OpenStreetMap contributors, under the ODbL 1.0.

#ifndef CVC_WORLD_OSM_H
#define CVC_WORLD_OSM_H

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace cvc {
namespace world {
namespace osm {

// A position in ten-millionths of a degree.
struct position {
  std::int64_t lat_e7 = 0, lon_e7 = 0;
  friend bool operator==(const position &a, const position &b) {
    return a.lat_e7 == b.lat_e7 && a.lon_e7 == b.lon_e7;
  }
};

// A way in a relation: its role ("outer", "inner", ...) and its line.
struct member {
  std::int64_t ref = 0;
  std::string role;
  std::vector<position> line;
};

struct feature {
  bool relation = false; // else a way
  std::int64_t id = 0;
  std::map<std::string, std::string> tags;
  // A way's: its nodes' ids and positions, one for one.
  std::vector<std::int64_t> nodes;
  std::vector<position> line;
  // A relation's ways. Its nodes and relations are left out.
  std::vector<member> members;

  // The tag's value, or an empty string.
  std::string tag(const std::string &key) const;
  bool is(const std::string &key, const std::string &value) const { return tag(key) == value; }
  // "way/15376099"
  std::string name() const;
};

struct extract {
  std::vector<feature> features; // ways, then relations, each by id, none twice
};

// Read an Overpass JSON reply, or to_json's text. A way with no geometry, or with a position the
// reply leaves out, is dropped, and so is a relation's member. Throws std::runtime_error for text
// that is not such a reply, and for one that says the query failed (Overpass answers a query that
// ran out of time or memory with 200 and a "remark").
extract parse(const std::string &json);

// The canonical text: no whitespace, the features in order, each one's tags by key, degrees with
// seven decimals. parse(to_json(e)) is e.
std::string to_json(const extract &e);

// A length in metres from a tag's value: "12", "12.5 m", "40 ft", "40'", "5'11\"". Returns false
// for anything else, and for a value that is negative or over 100 km.
bool parse_length(const std::string &value, double &metres);

} // namespace osm
} // namespace world
} // namespace cvc

#endif // CVC_WORLD_OSM_H

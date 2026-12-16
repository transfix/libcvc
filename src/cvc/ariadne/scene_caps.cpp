/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// SH17d-6b procedural nodes' parameter caps for an application in a process of its own
// (scene_caps.h).

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cvc/ariadne/scene.h>
#include <cvc/ariadne/scene_caps.h>
#include <cvc/ariadne/scene_generated_world.h>
#include <cvc/ariadne/scene_swarm.h>
#include <cvc/world/generated_world.h>
#include <iterator>
#include <limits>

namespace cvc {
namespace ariadne {

namespace {

// Well above what the shipped examples ask (80 trees of 4 levels and 3 branches, a 500-tree
// world, 800 agents on a 120 grid, an SDF of 96 a side, 34 bodies), and well below what would
// hold the shell's frames: a forest's mesh grows as count x (branches + 0.4)^levels. A constant
// table, built when the library is compiled: no process-wide object (tools/singleton_scan).
constexpr SceneParamCap kCaps[] = {
    {"forest_trees", "count", 500, "trees"},
    {"forest_trees", "levels", 5, "levels"},
    {"forest_trees", "branches", 4, "branches a level"},
    {"cloud_sky", "variants", 8, "cloud maps"},
    {"cloud_sky", "layers", 32, "layers"},
    {"nav_swarm", "agents", 5000, "agents"},
    {"nav_swarm", "grid", 256, "cells a side"},
    {"generated_world", "trees", 5000, "trees"},
    {"generated_world", "rocks", 2000, "rocks"},
    {"generated_world", "buildings", 1000, "buildings"},
    {"generated_world", "tree_gen", 7, "generations"},
    {"entity_layer", "promote", 256, "entities"},
    {"entity_layer", "threshold", 256, "entities"},
    {"ribbon", "capacity", 1000000, "points"},
    {"ribbon", "source.depth", 64, "frames"},
    {"*", "sdf.dim", 256, "voxels a side"},
};

std::string num(double v) {
  char b[32];
  std::snprintf(b, sizeof b, "%.10g", v);
  return b;
}

// A prop's value as the document wrote it ("a.b": key b of map prop a); NaN when it is absent or
// not a number (a bound value is read live, at its cap).
double prop_value(const SceneNode &n, const std::string &prop) {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const std::size_t dot = prop.find('.');
  const Value *v = n.props.find(dot == std::string::npos ? prop : prop.substr(0, dot));
  if (v && dot != std::string::npos)
    v = v->find(prop.substr(dot + 1));
  return v && v->is_scalar() ? v->as_double(nan) : nan;
}

// Node n's `prop` as its realizer will take it: a nav_swarm's agents and grid as swarm_spec reads
// them (a vehicles: list sets its agents), a generated_world's counts after its preset, an SDF's
// grid from its node; any other from its props. NaN: none to check.
double value_of(const SceneNode &n, const SceneParamCap &c) {
  const std::string type = c.type, prop = c.prop;
  if (type == "*" && prop == "sdf.dim")
    return n.source_sdf_mesh.empty() ? std::numeric_limits<double>::quiet_NaN() : n.sdf_dim;
  if (type == "nav_swarm") { // as written, or as parsed when more (a vehicles: list's length)
    const swarm_spec s = swarm_spec::from_props(n.props);
    const double parsed = prop == "agents" ? s.agents : s.grid, written = prop_value(n, prop);
    return std::isfinite(written) ? std::max(written, parsed) : parsed;
  }
  if (type == "generated_world") {
    const world::generated_world_params p = generated_world_params_from(n);
    return prop == "trees"       ? p.trees
           : prop == "rocks"     ? p.rocks
           : prop == "buildings" ? p.buildings
                                 : p.tree_gen;
  }
  return prop_value(n, prop);
}

bool applies(const SceneParamCap &c, const SceneNode &n) {
  return std::string(c.type) == "*" || n.type == c.type;
}

const char *const kWhere = " for an application in a process of its own";

void refuse_in(std::vector<SceneNode> &nodes, std::size_t &bodies,
               std::vector<std::string> *warnings) {
  for (auto it = nodes.begin(); it != nodes.end();) {
    std::string why = scene_cap_refusal(*it);
    if (why.empty() && it->body.present && ++bodies > kSceneProcessBodiesMax)
      why = "its body: is past the " + std::to_string(kSceneProcessBodiesMax) +
            " bodies one scene may have" + kWhere;
    if (!why.empty()) {
      if (warnings)
        warnings->push_back("ari: scene node '" + it->id + "' (" + it->type + "): " + why +
                            "; it is not built");
      it = nodes.erase(it);
      continue;
    }
    refuse_in(it->children, bodies, warnings);
    ++it;
  }
}

} // namespace

std::vector<SceneParamCap> scene_param_caps() {
  return std::vector<SceneParamCap>(std::begin(kCaps), std::end(kCaps));
}

double scene_cap(const SceneNode &n, const std::string &prop, double otherwise) {
  if (n.process.empty())
    return otherwise;
  for (const SceneParamCap &c : kCaps)
    if (applies(c, n) && prop == c.prop)
      return std::min(c.max, otherwise);
  return otherwise;
}

std::string scene_cap_refusal(const SceneNode &n) {
  if (n.process.empty())
    return std::string();
  for (const SceneParamCap &c : kCaps) {
    if (!applies(c, n))
      continue;
    const double v = value_of(n, c);
    if (std::isfinite(v) && v > c.max)
      return std::string("its ") + c.prop + " " + num(v) + " is past its cap of " + num(c.max) +
             " " + c.what + kWhere;
  }
  if (n.type == "nav_swarm") {
    const swarm_spec s = swarm_spec::from_props(n.props);
    const double cells = double(s.agents) * s.grid * s.grid;
    if (s.belief == "private" && cells > kSceneProcessPrivateBeliefCells)
      return "its private belief (" + num(s.agents) + " agents on a " + num(s.grid) + " grid, " +
             num(cells) + " cells) is past its cap of " + num(kSceneProcessPrivateBeliefCells) +
             " cells" + kWhere;
  }
  return std::string();
}

void refuse_scene_past_caps(Scene &scene, std::vector<std::string> *warnings) {
  std::size_t bodies = 0;
  refuse_in(scene.nodes, bodies, warnings);
}

} // namespace ariadne
} // namespace cvc

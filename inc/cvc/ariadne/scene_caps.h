/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_ARIADNE_SCENE_CAPS_H__
#define __CVC_ARIADNE_SCENE_CAPS_H__

// SH17d-6b (docs/roadmap/ARIADNE_SHELL_SH17.md 4.4, 5.5) the caps on procedural nodes' parameters
// for an application that runs in a process of its own. Its scene's description crosses as state,
// and the shell computes what a procedural node's parameters ask for: an L-system's trees, a
// swarm's agents, a generated world's scatter, a scene's bodies. For such a node (one with a
// SceneNode::process), each of those parameters has a cap. As the document wrote it, a value past
// its cap refuses the node by name: it is not built (refuse_scene_past_caps, before the scene is
// realized). A live key a program writes later is read at its cap (scene_cap).
//
// A node with no process (an application in the shell's process, the shell's own documents) has no
// cap here: the realizers' own clamps apply, as before.

#include <cstddef>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {

struct Scene;
struct SceneNode;

// One cap: node type `type`'s parameter `prop` (a prop of SceneNode::props; "a.b" a key of the map
// prop a, as source: { depth } is "source.depth"; "" for the built-in types' own fields below) at
// most `max`. `what` says what it counts, for the refusal.
struct SceneParamCap {
  const char *type;
  const char *prop;
  double max;
  const char *what;
};

// Every cap, in order. Built-in fields: any node's SDF grid (source: { sdf: { dim } }) is type "*"
// prop "sdf.dim". A copy: the table itself is constant data.
std::vector<SceneParamCap> scene_param_caps();

// The most nodes with a body: one scene of an application in a process of its own may declare.
constexpr std::size_t kSceneProcessBodiesMax = 1024;
// A nav_swarm's private belief keeps a grid per agent: agents x grid x grid cells at most.
constexpr double kSceneProcessPrivateBeliefCells = 16.0 * 1024 * 1024;

// The cap on node n's `prop` when n's application runs in a process of its own; `otherwise` when
// it does not, or its type has no cap on `prop`. A realizer reading a live key holds it at this.
double scene_cap(const SceneNode &n, const std::string &prop, double otherwise);

// Why n, as written, is refused for its parameters ("its count 5000 is past its cap of 500 trees
// for an application in a process of its own"), or "" when it is within them or has no process.
// n's children are not looked at.
std::string scene_cap_refusal(const SceneNode &n);

// Each node of `scene` (at any depth) refused by scene_cap_refusal, removed with its children and
// warned by name ("ari: scene node '<id>' (<type>): <why>; it is not built"). Then, past
// kSceneProcessBodiesMax nodes with a body:, each one more is removed and warned likewise. The
// assets' sources are meshes, not procedural, and stay. What AppRuntime does to the scene of a
// mount whose application runs in a process of its own, after stamping it (stamp_scene_process).
void refuse_scene_past_caps(Scene &scene, std::vector<std::string> *warnings);

} // namespace ariadne
} // namespace cvc

#endif

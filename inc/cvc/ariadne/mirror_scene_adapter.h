/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

// mirror_scene_adapter.h -- a SceneAdapter that keeps a SceneMirror (scene_mirror.h): the scene a
// renderer with no cvcGL draws (an Unreal backend), run as arigl runs it.
//
// realize() builds the scene's world (SceneWorld::from_scene: its physics, its vehicles, its
// generated worlds) and its clock (SceneClockDriver), and a mirror node for each scene node: a
// group, a mesh (a primitive, a heightfield or a file, read as scene_geometry.h reads it; a
// dataset's world, as its items), or what a node type's realizer makes. tick() then runs one frame
// as cvcGL's tick_scene does: the clock driven, the world stepped and its moving bodies posed
// between its last two states (physics::pose_binding), the nodes' pose and visible keys followed
// (§9.1), the node types' ticks (a swarm's agents, a fleet's vehicles), and the viewers' cameras
// from their keys (CameraRig). The renderer drains the mirror after each tick.
//
// The built-in node types (mirror_nodes.cpp): nav_swarm with its swarm_layer children,
// entity_layer, generated_world. A host adds its own with register_node_type. A node of a type
// with no realizer is left out with a warning, as cvcGL leaves out one it cannot realize.
#ifndef __CVC_ARIADNE_MIRROR_SCENE_ADAPTER_H__
#define __CVC_ARIADNE_MIRROR_SCENE_ADAPTER_H__

#include <cvc/ariadne/scene_adapter.h>
#include <cvc/ariadne/scene_mirror.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace physics {
class pose_binding;
} // namespace physics

namespace ariadne {

class CameraRig;
class MirrorSceneAdapter;

// One frame, as a node type's tick sees it.
struct mirror_frame {
  cvc::app &app;
  SceneMirror &mirror;
  MirrorSceneAdapter &adapter;
  SceneWorld *world;            // null: the scene has none
  physics::pose_binding *poses; // the world's moving bodies, posed this frame; null with no world
  long frame = 0;               // ticks since realize
  double dt = 0.0;              // wall seconds since the last tick (the fixed dt when set)
};

// A node that changes as the scene runs (a swarm, a fleet, a generated world).
class mirror_driver {
public:
  virtual ~mirror_driver() = default;
  // A child scene node of this node's that is part of it (a nav_swarm's swarm_layer), realized
  // under `id` (a group the adapter made). False: an ordinary child.
  virtual bool adopt(const SceneNode &child, mirror_id id, std::vector<std::string> *warnings) {
    (void)child;
    (void)id;
    (void)warnings;
    return false;
  }
  // Once every node is realized (a driver that reads another node finds it now).
  virtual void realized(mirror_frame &f) { (void)f; }
  // Each frame, after the world stepped.
  virtual void tick(mirror_frame &f) = 0;
};

// What a node type's realizer gets.
struct mirror_context {
  cvc::app &app;
  SceneMirror &mirror;
  MirrorSceneAdapter &adapter;
  const Scene &scene;
  std::string prefix; // the document's bind prefix
  SceneWorld *world;  // null: the scene has none
  std::vector<std::string> *warnings;
};

// Makes node `n`'s mirror node under `parent` (0: top level) and returns it, 0 when it declines
// (with a warning). A node that changes as the scene runs sets `driver`.
using mirror_realizer =
    std::function<mirror_id(mirror_context &ctx, const SceneNode &n, mirror_id parent,
                            std::shared_ptr<mirror_driver> &driver)>;

class MirrorSceneAdapter : public SceneAdapter {
public:
  explicit MirrorSceneAdapter(cvc::app &app);
  ~MirrorSceneAdapter() override;
  MirrorSceneAdapter(const MirrorSceneAdapter &) = delete;
  MirrorSceneAdapter &operator=(const MirrorSceneAdapter &) = delete;

  SceneMirror &mirror();
  const SceneMirror &mirror() const;

  // A node type's realizer, in place of any before it (a built-in's too).
  void register_node_type(const std::string &type, mirror_realizer realizer);
  bool has_node_type(const std::string &type) const;

  // Each tick() advances `seconds` of wall time (a deterministic run); < 0 (the default): the time
  // since the last tick.
  void set_fixed_dt(double seconds);
  // A viewer whose camera the mirror carries beside `main` (a minimap's), from its keys
  // (<prefix>.viewers.<viewer>.camera).
  void add_viewer(const std::string &viewer);
  CameraRig *camera(const std::string &viewer = "main") const;
  // A viewer's width / height, for its map and slice modes' fit (0: unknown).
  void set_aspect(const std::string &viewer, double aspect);

  const std::string &prefix() const;
  physics::pose_binding *poses() const;
  long frame() const;

  // SceneAdapter
  bool verify(const LoadResult &loaded, std::vector<std::string> *errors) override;
  void realize(const Scene &scene, const std::string &prefix,
               std::vector<std::string> *warns) override;
  void clear() override;
  void no_scene() override;
  void show_main_view(bool on) override;
  bool main_view_shown() const;
  void sync_visibility(cvc::app &app) override;
  bool restart(std::vector<std::string> *warns) override;
  SceneWorld *scene_world() const override;
  void tick() override;

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

// The built-in node types' realizers (mirror_nodes.cpp), registered by MirrorSceneAdapter's
// constructor.
void register_mirror_node_types(MirrorSceneAdapter &adapter);

} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_MIRROR_SCENE_ADAPTER_H__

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
*/

#ifndef CVC_GL_ARIADNE_SCENE_TAGGED_H
#define CVC_GL_ARIADNE_SCENE_TAGGED_H

// A scene node with its view tags (`tags:`, docs/ARIADNE.md §9.5.1): what a viewport widget's
// show: / hide: and override: (scene_views.h) and the scene's main_view: reach by tag or id. A
// realized scene lists its own (RealizedScene::nodes, whose TaggedNode this is); a host lists the
// nodes it draws into the main scene itself, outside the document's scene: (a relay's entities,
// room_view::entity_tagged), through AriRuntime::set_scene_extras. Light, so a header that only
// passes these lists along need not include scene_realize.h.

#include <memory>
#include <string>
#include <vector>

namespace cvc {
namespace gl {
class GraphicsNode;
namespace ariadne {

struct SceneTaggedNode {
  std::string id;
  std::vector<std::string> tags;
  std::weak_ptr<GraphicsNode> node;
  bool subtree = true; // false: the tags are the node's own props', not its children's
  std::string on_pick; // the node's on_pick: (realize_node's entry; a part's is empty)
};

} // namespace ariadne
} // namespace gl
} // namespace cvc

#endif // CVC_GL_ARIADNE_SCENE_TAGGED_H

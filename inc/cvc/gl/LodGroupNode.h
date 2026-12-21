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

// LodGroupNode.h -- a scene-graph node whose levels of detail are groups of child nodes, finest
// first, one group drawn at a time: a quadtree's tiles, where a tile's finer rung is its four
// children. LodGraphicsNode's rungs are meshes; these are subtrees.
//
// Rung k is a set of this node's children (addToRung). The active rung's nodes are attached as
// children; every other rung's are detached (removeGraphicsChild) and held here, so they draw
// nothing and come back as they were: their own visibility, transforms, state and buffers' data.
// Children that belong to no rung (addGraphicsChild as usual) always draw. A rung with no nodes
// draws nothing: past it the node is gone, and whatever is drawn under it shows.
//
// A rung's nodes need not exist yet: rungRealized(k) is false until markRealized(k), and whoever
// owns the node (Ariadne's tick_scene) makes them when want() first asks for that rung, then
// activates it. Until then the rung it showed stays.
//
// Selection: the distance from the eye to the node's bounds box in its own frame (times its world
// scale), then cvc::lod::select_rung's hysteresis over the ladder's errors, as LodGraphicsNode's.
// The bounds are setBounds()'s, in the node's own frame, or else what is attached (its active rung
// and its other children). The errors are in the node's units and are scaled by its world scale.
//
// Threading: as every scene node, on the scene's owner thread.

#ifndef __CVC_GL_LOD_GROUP_NODE_H__
#define __CVC_GL_LOD_GROUP_NODE_H__

#include <cvc/gl/GraphicsNode.h>
#include <cvc/lod/select.h>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
namespace gl {

class LodGroupNode : public GraphicsNode {
public:
  LodGroupNode(cvc::app &ctx, const std::string &statePath, const std::string &name = "lodgroup");
  ~LodGroupNode() override;

  // The ladder: rung k's world error, finest first (each at least the one before it). Replaces the
  // rungs: their nodes are dropped, none is realized, none is active.
  void setRungErrors(std::vector<double> worldError);
  int rungCount() const { return static_cast<int>(m_error.size()); }
  double rungError(int k) const;

  // Whether rung k's nodes have been made (markRealized).
  bool rungRealized(int k) const;
  void markRealized(int k);
  // Put `child` in rung k: attached now when k is the active rung, else held detached.
  void addToRung(int k, std::shared_ptr<GraphicsNode> child);
  // Rung k's nodes, attached or not (empty out of range).
  const std::vector<std::shared_ptr<GraphicsNode>> &rungNodes(int k) const;

  // The node's extent in its own frame, for the distance; a null box: what is attached.
  void setBounds(const cvc::bounding_box &b);
  cvc::bounding_box getBoundingBox() const override;

  // The rung `view` wants now, from the active one's hysteresis, without switching (-1: none). The
  // distance is from the eye to the node's box in its own frame, times its world scale.
  int want(const cvc::lod::view_params &view) const;
  // Whether it can be seen: it and every node above it shown, and the top of that chain the scene
  // graph's root (a ladder in a rung that is put away is not). One that cannot is not chosen for.
  bool drawn() const;
  // Draw rung k (clamped into the ladder): its nodes attached, the other rungs' detached. Returns
  // the rung, or -1 for an empty ladder.
  int activate(int k);
  // The active rung, -1 before the first activate().
  int selectedRung() const { return m_current; }

  // The largest of the node's world axes' lengths, as LodGraphicsNode::worldScale.
  double worldScale() const;

protected:
  vtkProp *getProp() override { return nullptr; } // a group: its rungs draw

private:
  std::vector<double> m_error;
  std::vector<std::vector<std::shared_ptr<GraphicsNode>>> m_nodes;
  const std::vector<std::shared_ptr<GraphicsNode>> m_none; // rungNodes() past the last rung
  std::vector<char> m_realized;
  cvc::bounding_box m_bounds; // null: what is attached
  bool m_hasBounds = false;
  mutable std::vector<double> m_scaled;
  int m_current = -1;
};

} // namespace gl
} // namespace cvc

#endif // __CVC_GL_LOD_GROUP_NODE_H__

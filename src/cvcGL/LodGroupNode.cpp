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

#include <algorithm>
#include <cmath>
#include <cvc/gl/LodGroupNode.h>
#include <cvc/gl/SceneGraph.h>
#include <vtkMatrix4x4.h>

namespace cvc {
namespace gl {

namespace {
const std::vector<std::shared_ptr<GraphicsNode>> kNone;
}

LodGroupNode::LodGroupNode(cvc::app &ctx, const std::string &statePath, const std::string &name)
    : GraphicsNode(ctx, statePath, name) {}

LodGroupNode::~LodGroupNode() = default;

void LodGroupNode::setRungErrors(std::vector<double> worldError) {
  for (int k = 0; k < rungCount(); ++k)
    if (k == m_current)
      for (const auto &c : m_nodes[k])
        removeGraphicsChild(c);
  double last = 0.0;
  for (double &e : worldError) { // a ladder coarsens rung by rung
    if (!(e >= last))
      e = last;
    last = e;
  }
  m_error = std::move(worldError);
  m_nodes.assign(m_error.size(), {});
  m_realized.assign(m_error.size(), 0);
  m_current = -1;
}

double LodGroupNode::rungError(int k) const { return k >= 0 && k < rungCount() ? m_error[k] : 0.0; }

bool LodGroupNode::rungRealized(int k) const {
  return k >= 0 && k < rungCount() && m_realized[k] != 0;
}

void LodGroupNode::markRealized(int k) {
  if (k >= 0 && k < rungCount())
    m_realized[k] = 1;
}

void LodGroupNode::addToRung(int k, std::shared_ptr<GraphicsNode> child) {
  if (!child || k < 0 || k >= rungCount())
    return;
  // A node made under this one (addGraphicsChild<T>) is attached already: it stays so only while
  // its rung is the one drawn.
  const bool attached = std::find(m_graphicsChildren.begin(), m_graphicsChildren.end(), child) !=
                        m_graphicsChildren.end();
  if (k == m_current && !attached)
    addGraphicsChild(child);
  else if (k != m_current && attached)
    removeGraphicsChild(child);
  m_nodes[k].push_back(std::move(child));
}

const std::vector<std::shared_ptr<GraphicsNode>> &LodGroupNode::rungNodes(int k) const {
  return k >= 0 && k < rungCount() ? m_nodes[k] : kNone;
}

void LodGroupNode::setBounds(const cvc::bounding_box &b) {
  m_bounds = b;
  m_hasBounds = !b.isNull();
  ownBoundsChanged();
}

cvc::bounding_box LodGroupNode::getBoundingBox() const {
  return m_hasBounds ? m_bounds : cvc::bounding_box(); // else a group's: its children's
}

double LodGroupNode::worldScale() const {
  const vtkSmartPointer<vtkMatrix4x4> m = getWorldTransform();
  if (!m)
    return 1.0;
  double s = 0.0;
  for (int c = 0; c < 3; ++c) {
    const double x = m->GetElement(0, c), y = m->GetElement(1, c), z = m->GetElement(2, c);
    s = std::max(s, std::sqrt(x * x + y * y + z * z));
  }
  return s;
}

int LodGroupNode::want(const cvc::lod::view_params &view) const {
  const int n = rungCount();
  if (n == 0)
    return -1;
  // The distance from the eye to the node's box, in the node's own frame (the eye taken into it):
  // a tile's box hugs its patch of a globe, where a sphere round its world box (rotated with the
  // globe, and so much larger) would bring far tiles near.
  const cvc::bounding_box bb = m_hasBounds ? m_bounds : getCombinedBoundingBox();
  if (bb.isNull())
    return m_current;
  double eye[3];
  worldToLocal(view.eye, eye);
  const double lo[3] = {bb.minx, bb.miny, bb.minz}, hi[3] = {bb.maxx, bb.maxy, bb.maxz};
  double d2 = 0.0;
  for (int i = 0; i < 3; ++i) {
    const double o = eye[i] < lo[i] ? lo[i] - eye[i] : (eye[i] > hi[i] ? eye[i] - hi[i] : 0.0);
    d2 += o * o;
  }
  const double s = worldScale();
  const double scale = std::isfinite(s) && s > 0.0 ? s : 1.0;
  const double dist = std::max(view.z_near, std::sqrt(d2) * scale);
  m_scaled.resize(m_error.size());
  for (std::size_t k = 0; k < m_error.size(); ++k)
    m_scaled[k] = m_error[k] * scale;
  return cvc::lod::select_rung(dist, m_scaled.data(), n, m_current, view);
}

bool LodGroupNode::drawn() const {
  // Shown, and in the graph: a ladder inside a rung that is put away has no parent up the chain.
  const GraphicsNode *top = this;
  for (const GraphicsNode *p = this; p; p = p->getParentNode()) {
    if (!p->isVisible())
      return false;
    top = p;
  }
  SceneGraph *sg = getSceneGraph();
  return sg && top == sg->getGraphicsRoot().get();
}

int LodGroupNode::activate(int k) {
  const int n = rungCount();
  if (n == 0)
    return -1;
  k = std::clamp(k, 0, n - 1);
  if (k == m_current)
    return k;
  if (m_current >= 0)
    for (const auto &c : m_nodes[m_current])
      removeGraphicsChild(c);
  for (const auto &c : m_nodes[k])
    addGraphicsChild(c);
  m_current = k;
  if (SceneGraph *sg = getSceneGraph())
    sg->markContentChanged();
  return k;
}

} // namespace gl
} // namespace cvc

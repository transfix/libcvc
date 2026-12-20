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
  const cvc::bounding_box bb = m_hasBounds ? getWorldBoundingBox() : getCombinedWorldBoundingBox();
  if (bb.isNull())
    return m_current;
  const double centre[3] = {0.5 * (bb.minx + bb.maxx), 0.5 * (bb.miny + bb.maxy),
                            0.5 * (bb.minz + bb.maxz)};
  const double dx = bb.maxx - bb.minx, dy = bb.maxy - bb.miny, dz = bb.maxz - bb.minz;
  const double radius = 0.5 * std::sqrt(dx * dx + dy * dy + dz * dz);
  const double dist = cvc::lod::bound_distance_m(centre, radius, view);
  const double s = worldScale();
  m_scaled.resize(m_error.size());
  for (std::size_t k = 0; k < m_error.size(); ++k)
    m_scaled[k] = m_error[k] * (std::isfinite(s) && s > 0.0 ? s : 1.0);
  return cvc::lod::select_rung(dist, m_scaled.data(), n, m_current, view);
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

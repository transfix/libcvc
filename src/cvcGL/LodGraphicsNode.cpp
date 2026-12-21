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
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/LodGraphicsNode.h>
#include <cvc/gl/SceneGraph.h>
#include <vtkCamera.h>
#include <vtkMatrix4x4.h>
#include <vtkProp.h>
#include <vtkRenderer.h>

namespace cvc {
namespace gl {

namespace {

// One container of a mesh: the same storage (copies of one cvc::geometry share
// it, copy-on-write), or equal contents.
template <class C> bool same_array(const C &a, const C &b) { return &a == &b || a == b; }

// Same drawable content -- everything GeometryNode turns into buffers.
bool same_mesh(const cvc::geometry &a, const cvc::geometry &b) {
  return a.get_geometry_type() == b.get_geometry_type() &&
         same_array(a.const_points(), b.const_points()) &&
         same_array(a.const_tris(), b.const_tris()) &&
         same_array(a.const_quads(), b.const_quads()) &&
         same_array(a.const_lines(), b.const_lines()) &&
         same_array(a.const_normals(), b.const_normals()) &&
         same_array(a.const_colors(), b.const_colors()) && same_array(a.const_uvs(), b.const_uvs());
}

} // namespace

void lod_stats::reset() {
  nodes = 0;
  hidden = 0;
  changes = 0;
  std::fill(rung_nodes.begin(), rung_nodes.end(), 0);
  drawn_tris = 0;
  full_tris = 0;
}

LodGraphicsNode::LodGraphicsNode(cvc::app &ctx, const std::string &statePath,
                                 const std::string &name)
    : GraphicsNode(ctx, statePath, name) {}

LodGraphicsNode::~LodGraphicsNode() = default;

void LodGraphicsNode::clearRungs(std::size_t keep) {
  // Detach through removeGraphicsChild so each rung's actor leaves the renderer
  // and its node dies with the last reference -- a re-populate must not leave
  // the old ladder behind, still registered and still drawing.
  while (m_rungs.size() > keep) {
    std::shared_ptr<GeometryNode> r = m_rungs.back();
    m_rungs.pop_back();
    removeGraphicsChild(r);
  }
  m_worldError.resize(m_rungs.size());
  m_tris.resize(m_rungs.size());
  if (m_rungs.empty()) {
    m_base.reset();
    ownBoundsChanged(); // no rung 0, no box
  }
}

void LodGraphicsNode::addRung(const cvc::geometry &g, double worldError) {
  auto child = addGraphicsChild<GeometryNode>("lod" + std::to_string(m_rungs.size()));
  child->setGeometry(g);
  if (m_style)
    m_style(*child); // before the rung can draw, so every rung looks the same
  const bool first = m_rungs.empty();
  if (first)
    m_base = std::make_unique<cvc::geometry>(g); // shares g's storage
  m_rungs.push_back(child);
  m_worldError.push_back(worldError);
  m_tris.push_back(g.num_tris());
  if (first)
    ownBoundsChanged(); // the box is rung 0's
}

void LodGraphicsNode::setPyramid(const cvc::lod::mesh_pyramid &pyr) {
  clearRungs();
  m_current = -1;
  for (std::size_t k = 0; k < pyr.rungs.size(); ++k)
    addRung(pyr.rungs[k], k < pyr.world_error_m.size() ? pyr.world_error_m[k] : 0.0);
  applyRungVisibility(); // rung 0 (finest) draws until the first select()
}

void LodGraphicsNode::setBase(const cvc::geometry &finest) {
  clearRungs();
  m_current = -1;
  addRung(finest, 0.0);
  applyRungVisibility();
}

bool LodGraphicsNode::appendRungs(const cvc::lod::mesh_pyramid &pyr) {
  if (pyr.rungs.empty())
    return false;
  if (!m_base || !same_mesh(*m_base, pyr.rungs[0])) {
    setPyramid(pyr);
    return false;
  }
  clearRungs(1); // keep rung 0: its node, its style, its uploaded buffers
  if (!pyr.world_error_m.empty())
    m_worldError[0] = pyr.world_error_m[0];
  for (std::size_t k = 1; k < pyr.rungs.size(); ++k)
    addRung(pyr.rungs[k], k < pyr.world_error_m.size() ? pyr.world_error_m[k] : 0.0);
  if (m_current >= rungCount())
    m_current = rungCount() - 1;
  applyRungVisibility();
  return true;
}

void LodGraphicsNode::setRungStyle(RungStyle style) {
  m_style = std::move(style);
  if (!m_style)
    return;
  for (auto &r : m_rungs)
    m_style(*r);
}

double LodGraphicsNode::rungError(int k) const {
  return (k >= 0 && k < static_cast<int>(m_worldError.size())) ? m_worldError[k] : 0.0;
}

std::uint64_t LodGraphicsNode::rungTriangles(int k) const {
  return (k >= 0 && k < static_cast<int>(m_tris.size())) ? m_tris[k] : 0;
}

std::shared_ptr<GeometryNode> LodGraphicsNode::rung(int k) const {
  return (k >= 0 && k < rungCount()) ? m_rungs[k] : nullptr;
}

int LodGraphicsNode::activeRung() const {
  if (m_rungs.empty())
    return -1;
  return m_current >= 0 ? m_current : 0;
}

cvc::bounding_box LodGraphicsNode::getBoundingBox() const {
  if (m_rungs.empty())
    return cvc::bounding_box();
  return m_rungs.front()->getBoundingBox(); // rung 0 = the full-detail extent
}

vtkProp *LodGraphicsNode::getProp() {
  return nullptr; // prop-less container; the visible rung is a child GeometryNode
}

bool LodGraphicsNode::isRung(const SceneNode *child) const {
  for (const auto &r : m_rungs)
    if (static_cast<const SceneNode *>(r.get()) == child)
      return true;
  return false;
}

void LodGraphicsNode::propagateVisible(bool visible) {
  // The base would show or hide every rung together, and showing them together
  // is the bug: exactly one rung may draw. Re-derive the rung actors from this
  // node's (now updated) visibility instead. Children that are not rungs keep
  // the ordinary propagation.
  for (auto &child : m_children)
    if (!isRung(child.get()))
      pushVisible(*child, visible);
  runOnMainThread([this]() { applyRungVisibility(); });
}

void LodGraphicsNode::ancestorVisibilityChanged() {
  // An ancestor was shown or hidden while this node's own flag already matched,
  // so setVisible() -- and propagateVisible() above -- never ran here. Whether
  // the active rung may draw is a question about the whole hierarchy, so ask it
  // again: a node attached under a hidden parent lights up when that parent is
  // shown. (The rungs' own subtrees hear of it too, to no effect.)
  GraphicsNode::ancestorVisibilityChanged();
  runOnMainThread([this]() { applyRungVisibility(); });
}

void LodGraphicsNode::addToRenderer(vtkRenderer *renderer) {
  GraphicsNode::addToRenderer(renderer);
  // Attached (or re-attached under a new parent, which removeGraphicsChild /
  // addGraphicsChild route through here): the hierarchy above may now be hidden
  // where it was not, or the reverse, so re-derive the rung actors at once
  // rather than at the next select().
  runOnMainThread([this]() { applyRungVisibility(); });
}

void LodGraphicsNode::applyRungVisibility() {
  const bool drawable = isVisibleInHierarchy();
  const int active = activeRung();
  const int n = rungCount();
  bool changed = false;
  for (int i = 0; i < n; ++i) {
    // SetVisibility, not Add/RemoveViewProp: the rung stays registered and keeps
    // its GPU buffers (see the header). vtkSetMacro only bumps the MTime on a
    // real change, so an unchanged frame costs the shadow bake nothing.
    if (vtkProp *p = m_rungs[i]->prop()) {
      const int want = drawable && i == active ? 1 : 0;
      if (p->GetVisibility() != want) {
        p->SetVisibility(want);
        changed = true;
      }
    }
  }
  // What is drawn changed without the renderer's prop list changing, which is
  // all a still camera watches besides the scene's content version: bump it,
  // so the clipping range is re-fitted to the rung now showing.
  if (changed)
    if (SceneGraph *sg = getSceneGraph())
      sg->markContentChanged();
}

int LodGraphicsNode::select(const cvc::lod::view_params &view) {
  const int n = rungCount();
  if (n == 0)
    return -1;
  const cvc::bounding_box bb = getWorldBoundingBox();
  const double centre[3] = {0.5 * (bb.minx + bb.maxx), 0.5 * (bb.miny + bb.maxy),
                            0.5 * (bb.minz + bb.maxz)};
  const double dx = bb.maxx - bb.minx, dy = bb.maxy - bb.miny, dz = bb.maxz - bb.minz;
  const double radius = 0.5 * std::sqrt(dx * dx + dy * dy + dz * dz);
  const double dist = cvc::lod::bound_distance_m(centre, radius, view);
  // The ladder's errors are in the mesh's own units and the distance is in the world's: a node
  // its transforms scale (a fitted model, a globe drawn at its radius) has its errors scaled
  // by the largest of its world axes' lengths, so it coarsens where its size on screen says.
  const double *errors = m_worldError.data();
  const double s = worldScale();
  if (std::isfinite(s) && s > 0.0 && std::abs(s - 1.0) > 1e-9) {
    m_scaledError.resize(m_worldError.size());
    for (std::size_t k = 0; k < m_worldError.size(); ++k)
      m_scaledError[k] = m_worldError[k] * s;
    errors = m_scaledError.data();
  }
  // m_current < 0 is "no history": the first choice is made without hysteresis.
  m_current = cvc::lod::select_rung(dist, errors, n, m_current, view);
  applyRungVisibility();
  return m_current;
}

double LodGraphicsNode::worldScale() const {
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

int LodGraphicsNode::setRung(int k) {
  const int n = rungCount();
  if (n == 0)
    return -1;
  m_current = std::clamp(k, 0, n - 1);
  applyRungVisibility();
  return m_current;
}

cvc::lod::view_params make_view_params(vtkRenderer *renderer, const cvc::lod::view_params &base) {
  cvc::lod::view_params v = base;
  if (!renderer)
    return v;

  // The renderer's viewport in pixels -- its share of the window, not the
  // window -- so each view of a split layout budgets against its own height.
  // {0, 0} without a window, in which case base's height stands.
  const int *size = renderer->GetSize();
  const double w = size ? size[0] : 0.0;
  const double h = size ? size[1] : 0.0;
  if (h > 0.0)
    v.viewport_h_px = h;

  // Never CREATE the camera: GetActiveCamera() would, on a renderer that has
  // none yet, and VTK auto-frames (ResetCamera) only a camera the renderer
  // creates itself during its first render -- so the first frame would look
  // from VTK's default pose instead of at the scene. No camera yet, no view to
  // read: base's eye and projection stand.
  if (!renderer->IsActiveCameraCreated())
    return v;
  vtkCamera *cam = renderer->GetActiveCamera();
  cam->GetPosition(v.eye);

  if (cam->GetParallelProjection()) {
    // ParallelScale is half the view HEIGHT in world units.
    const double scale = cam->GetParallelScale();
    v.ortho_px_per_m = scale > 0.0 ? v.viewport_h_px / (2.0 * scale) : 0.0;
    return v;
  }
  v.ortho_px_per_m = 0.0;
  constexpr double kPi = 3.14159265358979323846;
  double t = std::tan(0.5 * cam->GetViewAngle() * kPi / 180.0);
  // ViewAngle is vertical unless UseHorizontalViewAngle says otherwise; the
  // selection math wants the vertical half-angle, so scale by the aspect.
  if (cam->GetUseHorizontalViewAngle() && w > 0.0 && h > 0.0)
    t *= h / w;
  v.tan_half_fov = t;
  return v;
}

} // namespace gl
} // namespace cvc

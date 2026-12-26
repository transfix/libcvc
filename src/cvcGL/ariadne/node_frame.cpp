/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// node_frame.cpp — where a node that works in metres draws (node_frame.h).

#include "node_frame.h"

#include <algorithm>
#include <cmath>
#include <cvc/ariadne/scene.h>
#include <cvc/gl/GraphicsNode.h>
#include <cvc/gl/SceneGraph.h>
#include <vtkCamera.h>
#include <vtkLight.h>
#include <vtkLightCollection.h>
#include <vtkRenderer.h>

namespace cvc {
namespace gl {
namespace ariadne {
namespace {

double dot3(const double a[3], const double b[3]) {
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

bool unit3(double v[3]) {
  const double l = std::sqrt(dot3(v, v));
  if (!(l > 1e-300) || !std::isfinite(l))
    return false;
  for (int k = 0; k < 3; ++k)
    v[k] /= l;
  return true;
}

// The point of the ellipsoid sum (x_i / r_i)^2 = 1 nearest p: x_i = p_i r_i^2 / (r_i^2 + t), t the
// root of g(t) = sum (p_i r_i / (r_i^2 + t))^2 - 1, which falls from +inf to -1 over
// t > -min r_i^2 (bisection: once a frame, a hundred steps of three divisions each).
void nearest_on_ellipsoid(const double p[3], const std::array<double, 3> &r, double out[3]) {
  const double r2[3] = {r[0] * r[0], r[1] * r[1], r[2] * r[2]};
  const auto g = [&](double t) {
    double s = 0.0;
    for (int i = 0; i < 3; ++i) {
      const double q = p[i] * r[i] / (r2[i] + t);
      s += q * q;
    }
    return s - 1.0;
  };
  const double rmin2 = std::min({r2[0], r2[1], r2[2]});
  double lo = -rmin2 * (1.0 - 1e-12), hi = std::max({r2[0], r2[1], r2[2]});
  for (int k = 0; k < 200 && g(hi) > 0.0; ++k)
    hi *= 2.0;
  if (g(lo) > 0.0)
    for (int k = 0; k < 100 && hi - lo > 1e-15 * std::max(1.0, std::fabs(hi)); ++k) {
      const double m = 0.5 * (lo + hi);
      (g(m) > 0.0 ? lo : hi) = m;
    }
  const double t = 0.5 * (lo + hi);
  double s = 0.0;
  for (int i = 0; i < 3; ++i) {
    out[i] = p[i] * r2[i] / (r2[i] + t);
    s += (out[i] / r[i]) * (out[i] / r[i]);
  }
  if (!(s > 0.0) || !std::isfinite(s)) { // the camera at the centre: the +z pole
    out[0] = out[1] = 0.0;
    out[2] = r[2];
    return;
  }
  for (int i = 0; i < 3; ++i)
    out[i] /= std::sqrt(s); // on the surface to the last bit
}

} // namespace

double frame_wrap(double v, double period) {
  double r = std::fmod(v, period);
  if (r < 0.0)
    r += period;
  return r >= period ? 0.0 : r;
}

double frame_wrap_centred(double v, double period) {
  const double r = frame_wrap(v + 0.5 * period, period) - 0.5 * period;
  return r >= 0.5 * period ? r - period : r;
}

bool scene_sun(vtkRenderer *ren, double d[3]) {
  if (!ren || !ren->GetLights())
    return false;
  vtkLightCollection *lights = ren->GetLights();
  lights->InitTraversal();
  while (vtkLight *l = lights->GetNextItem()) {
    if (!l->GetSwitch() || !l->LightTypeIsSceneLight() || l->GetPositional())
      continue;
    double p[3], f[3];
    l->GetPosition(p);
    l->GetFocalPoint(f);
    double v[3] = {p[0] - f[0], p[1] - f[1], p[2] - f[2]};
    if (unit3(v)) {
      for (int k = 0; k < 3; ++k)
        d[k] = v[k];
      return true;
    }
  }
  return false;
}

void NodeFrame::read(const cvc::ariadne::SceneNode &n, const std::string &type,
                     std::vector<std::string> *warnings) {
  const auto warn = [&](const std::string &m) {
    if (warnings)
      warnings->push_back("ari: " + type + " '" + n.id + "': " + m);
  };
  if (n.props.has("metres_per_unit")) {
    const double m = n.props.num("metres_per_unit", -1.0);
    if (std::isfinite(m) && m > 0.0)
      mpu = m;
    else
      warn("metres_per_unit: wants a number above 0 (1 kept)");
  }
  const std::string a = n.props.str("anchor");
  if (a == "camera")
    anchor = Anchor::camera;
  else if (a == "tangent")
    anchor = Anchor::tangent;
  else if (!a.empty() && a != "none")
    warn("anchor: '" + a + "' is not none, camera or tangent (none kept)");
  if (const cvc::ariadne::Value *rv = n.props.find("radii")) {
    std::vector<double> v;
    if (rv->is_seq())
      for (const cvc::ariadne::Value &i : rv->items)
        v.push_back(i.as_double(-1.0));
    else
      v.push_back(rv->as_double(-1.0)); // one number: a sphere
    if (v.size() == 1)
      v.assign(3, v[0]);
    if (v.size() == 3 &&
        std::all_of(v.begin(), v.end(), [](double x) { return std::isfinite(x) && x > 0.0; }))
      radii = {v[0], v[1], v[2]};
    else
      warn("radii: wants one number or three, each above 0 (a unit sphere kept)");
  }
  if (n.props.has("anchor_step")) {
    const double s = n.props.num("anchor_step", -1.0);
    if (std::isfinite(s) && s > 0.0)
      step_m = s;
    else
      warn("anchor_step: wants metres above 0 (500 kept)");
  }
}

std::shared_ptr<GraphicsNode> NodeFrame::build(SceneGraph &sg, GraphicsNode *parent,
                                               const std::string &id) {
  std::shared_ptr<GraphicsNode> g = parent ? parent->createChild(id) : sg.addGraphics(id);
  std::shared_ptr<GraphicsNode> f = g ? g->createChild("frame") : nullptr;
  node = g;
  frame = f;
  if (f) {
    vtkNew<vtkMatrix4x4> m;
    for (int k = 0; k < 3; ++k)
      m->SetElement(k, k, 1.0 / mpu);
    f->setTransform(m);
  }
  return g;
}

bool NodeFrame::update(vtkRenderer *ren) {
  auto g = node.lock();
  auto f = frame.lock();
  if (!g || !f)
    return false;
  const vtkSmartPointer<vtkMatrix4x4> mn = g->getWorldTransform();
  bool moved = false;
  vtkCamera *cam = ren && ren->IsActiveCameraCreated() ? ren->GetActiveCamera() : nullptr;
  if (anchor != Anchor::none && cam) {
    vtkNew<vtkMatrix4x4> inv;
    vtkMatrix4x4::Invert(mn, inv);
    double e[4] = {0.0, 0.0, 0.0, 1.0};
    cam->GetPosition(e);
    inv->MultiplyPoint(e, e);
    const double c[3] = {e[0] / e[3], e[1] / e[3], e[2] / e[3]};
    if (anchor == Anchor::camera) {
      const double foot[3] = {c[0], c[1], 0.0};
      if (!placed || std::hypot(foot[0] - origin[0], foot[1] - origin[1]) * mpu > step_m) {
        origin[0] = foot[0];
        origin[1] = foot[1];
        origin[2] = 0.0;
        pattern[0] = mpu * origin[0]; // the plane is the node's own: its coordinate is exact
        pattern[1] = mpu * origin[1];
        placed = moved = true;
        ++moves;
      }
    } else {
      double s[3];
      nearest_on_ellipsoid(c, radii, s);
      const double d[3] = {s[0] - origin[0], s[1] - origin[1], s[2] - origin[2]};
      if (!placed || std::sqrt(dot3(d, d)) * mpu > step_m) {
        // The plane's coordinate carried from the last anchor along its east and north.
        if (placed) {
          pattern[0] += mpu * dot3(d, ex);
          pattern[1] += mpu * dot3(d, ey);
        }
        double up[3] = {s[0] / (radii[0] * radii[0]), s[1] / (radii[1] * radii[1]),
                        s[2] / (radii[2] * radii[2])};
        unit3(up);
        // East is the pole's turn about the body; at a pole, the last east kept in the plane.
        double east[3] = {-up[1], up[0], 0.0};
        if (!unit3(east)) {
          const double k = dot3(ex, up);
          for (int i = 0; i < 3; ++i)
            east[i] = ex[i] - k * up[i];
          if (!unit3(east)) {
            east[0] = 1.0;
            east[1] = east[2] = 0.0;
          }
        }
        const double north[3] = {up[1] * east[2] - up[2] * east[1],
                                 up[2] * east[0] - up[0] * east[2],
                                 up[0] * east[1] - up[1] * east[0]};
        for (int i = 0; i < 3; ++i) {
          origin[i] = s[i];
          ex[i] = east[i];
          ey[i] = north[i];
          ez[i] = up[i];
        }
        // The surface's second fundamental form there along east and north: for the implicit
        // sum (x_i / r_i)^2 = 1, II(t, u) = sum t_i u_i / r_i^2 over |x / r^2| (node units), per
        // metre over metres_per_unit.
        double g[3] = {s[0] / (radii[0] * radii[0]), s[1] / (radii[1] * radii[1]),
                       s[2] / (radii[2] * radii[2])};
        const double gl = std::sqrt(dot3(g, g));
        auto ii = [&](const double t[3], const double u[3]) {
          double v = 0.0;
          for (int i = 0; i < 3; ++i)
            v += t[i] * u[i] / (radii[i] * radii[i]);
          return v / (gl * mpu);
        };
        bend[0] = 0.5 * ii(ex, ex);
        bend[1] = 0.5 * ii(ey, ey);
        bend[2] = ii(ex, ey);
        placed = moved = true;
        ++moves;
      }
    }
  }
  // The frame under the node: the anchor's place and turn, and the units.
  double fm[16] = {0.0};
  for (int i = 0; i < 3; ++i) {
    fm[i * 4 + 0] = ex[i] / mpu;
    fm[i * 4 + 1] = ey[i] / mpu;
    fm[i * 4 + 2] = ez[i] / mpu;
    fm[i * 4 + 3] = origin[i];
  }
  fm[15] = 1.0;
  if (moved)
    f->setPoseMatrix(fm); // change-detected; a moved frame moves every mesh under it
  vtkNew<vtkMatrix4x4> fmat;
  fmat->DeepCopy(fm);
  vtkNew<vtkMatrix4x4> w;
  vtkMatrix4x4::Multiply4x4(mn, fmat, w);
  bool changed = moved;
  for (int i = 0; i < 4 && !changed; ++i)
    for (int j = 0; j < 4 && !changed; ++j)
      changed = w->GetElement(i, j) != toWorld->GetElement(i, j);
  toWorld->DeepCopy(w);
  vtkMatrix4x4::Invert(toWorld, toLocal);
  return changed;
}

bool NodeFrame::camera(vtkRenderer *ren, double eye[3], double focal[3]) const {
  vtkCamera *cam = ren && ren->IsActiveCameraCreated() ? ren->GetActiveCamera() : nullptr;
  if (!cam)
    return false;
  double e[3], f[3];
  cam->GetPosition(e);
  cam->GetFocalPoint(f);
  point(e, eye);
  point(f, focal);
  return true;
}

void NodeFrame::point(const double w[3], double l[3]) const {
  double p[4] = {w[0], w[1], w[2], 1.0};
  toLocal->MultiplyPoint(p, p);
  for (int k = 0; k < 3; ++k)
    l[k] = p[k] / p[3];
}

void NodeFrame::dir(const double w[3], double l[3]) const {
  double v[3];
  for (int i = 0; i < 3; ++i)
    v[i] = toLocal->GetElement(i, 0) * w[0] + toLocal->GetElement(i, 1) * w[1] +
           toLocal->GetElement(i, 2) * w[2];
  if (!unit3(v)) {
    v[0] = v[1] = 0.0;
    v[2] = 1.0;
  }
  for (int k = 0; k < 3; ++k)
    l[k] = v[k];
}

void NodeFrame::dir_to_view(vtkRenderer *ren, const double l[3], double v[3]) const {
  double w[3];
  for (int i = 0; i < 3; ++i)
    w[i] = toWorld->GetElement(i, 0) * l[0] + toWorld->GetElement(i, 1) * l[1] +
           toWorld->GetElement(i, 2) * l[2];
  vtkCamera *cam = ren && ren->IsActiveCameraCreated() ? ren->GetActiveCamera() : nullptr;
  if (cam) {
    vtkMatrix4x4 *mv = cam->GetModelViewTransformMatrix();
    double t[3];
    for (int i = 0; i < 3; ++i)
      t[i] =
          mv->GetElement(i, 0) * w[0] + mv->GetElement(i, 1) * w[1] + mv->GetElement(i, 2) * w[2];
    for (int k = 0; k < 3; ++k)
      w[k] = t[k];
  }
  if (!unit3(w)) {
    w[0] = w[1] = 0.0;
    w[2] = 1.0;
  }
  for (int k = 0; k < 3; ++k)
    v[k] = w[k];
}

void NodeFrame::view_to_local(vtkRenderer *ren, double m[16]) const {
  vtkNew<vtkMatrix4x4> vcwc;
  vtkCamera *cam = ren && ren->IsActiveCameraCreated() ? ren->GetActiveCamera() : nullptr;
  if (cam)
    vtkMatrix4x4::Invert(cam->GetModelViewTransformMatrix(), vcwc);
  vtkNew<vtkMatrix4x4> out;
  vtkMatrix4x4::Multiply4x4(toLocal, vcwc, out);
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j)
      m[i * 4 + j] = out->GetElement(i, j);
}

bool NodeFrame::plain() const {
  double big = 0.0;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      big = std::max(big, std::fabs(toWorld->GetElement(i, j)));
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) {
      const double v = toWorld->GetElement(i, j);
      if (i == j ? !(v > 0.0) : std::fabs(v) > 1e-12 * big)
        return false;
    }
  return true;
}

bool NodeFrame::world_metres() const {
  if (anchor != Anchor::none || !plain())
    return false;
  for (int i = 0; i < 3; ++i)
    if (std::fabs(toWorld->GetElement(i, i) - 1.0) > 1e-12 ||
        std::fabs(toWorld->GetElement(i, 3)) > 1e-12)
      return false;
  return true;
}

double NodeFrame::world_per_metre() const {
  double m[3][3];
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      m[i][j] = toWorld->GetElement(i, j);
  const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
                     m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                     m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
  const double s = std::cbrt(std::fabs(det));
  return s > 0.0 && std::isfinite(s) ? s : 1.0;
}

} // namespace ariadne
} // namespace gl
} // namespace cvc

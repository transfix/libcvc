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

#include <algorithm>
#include <cmath>
#include <cvc/ariadne/camera_rig.h>
#include <sstream>
#include <utility>

namespace cvc {
namespace ariadne {

using namespace camera_math;

camera_view camera_view_of(const camera_state &s, double default_fov) {
  camera_view v;
  s.pose(v.eye, v.focal, v.up);
  v.mode = s.mode;
  v.clip_near = s.fixedClip() ? s.clipNear : 0.0;
  v.clip_far = s.fixedClip() ? s.clipFar : 0.0;
  if (s.parallel()) {
    v.parallel = true;
    v.parallel_scale = s.mode == camera_mode::Slice ? s.sliceScale : s.mapScale;
    return v;
  }
  v.fov = s.fieldOfView > 0.0 ? s.fieldOfView : 0.0;
  if (s.orthographic) {
    // As tall as the field of view is at the focal point, so the distance still zooms. Fly's focal
    // point is a step ahead of the eye, not a distance: it keeps the orbit's.
    const Vec3 off{v.focal[0] - v.eye[0], v.focal[1] - v.eye[1], v.focal[2] - v.eye[2]};
    const double dist = s.mode == camera_mode::Fly ? s.orbitDistance : length(off);
    const double fov = s.fieldOfView > 0.0 ? s.fieldOfView : default_fov;
    v.parallel = true;
    v.parallel_scale = std::max(1e-9, std::tan(0.5 * fov * kDeg2Rad) * dist);
  }
  return v;
}

struct CameraRig::impl {
  camera_state s;
  node_lookup lookup;
  bounds_lookup bounds;
  double aspect = 0.0;
  bool selfWrite = false;
  camera_view last;
  bool haveLast = false;
  // The live pose mirrored to pose.eye.* and pose.focal.*, at most this often and only on a change.
  double mirrorEvery = 1.0 / 15.0, sinceMirror = 0.0;
  double mirrored[6] = {0, 0, 0, 0, 0, 0};
  bool mirrorValid = false;
};

std::string CameraRig::viewer_state_path(const std::string &prefix, const std::string &viewer) {
  return prefix + ".viewers." + viewer + ".camera";
}

CameraRig::CameraRig(cvc::app &ctx, const std::string &state_path)
    : cvc::state_object<CameraRig>(ctx, state_path), _impl(std::make_unique<impl>()) {
  this->setInstanceThreading(false); // synchronous, on the thread that writes the keys
  const camera_state &s = _impl->s;
  {
    // The defaults, where a key is unset (a document's init: may have written some already).
    cvc::state_init_scope<CameraRig> guard(*this);
    auto seed = [&](const char *k, const auto &v) {
      if (getState(k).value().empty())
        getState(k).value(v);
    };
    seed("mode", static_cast<int>(s.mode));
    seed("up.x", s.up.x);
    seed("up.y", s.up.y);
    seed("up.z", s.up.z);
    seed("orbit.center.x", s.orbitCenter.x);
    seed("orbit.center.y", s.orbitCenter.y);
    seed("orbit.center.z", s.orbitCenter.z);
    seed("orbit.distance", s.orbitDistance);
    seed("orbit.azimuth", s.orbitAzimuth);
    seed("orbit.elevation", s.orbitElevation);
    seed("orbit.min_elevation", s.minElevation);
    seed("orbit.max_elevation", s.maxElevation);
    seed("orbit.floor.on", s.floorOn ? 1 : 0);
    seed("orbit.floor.height", s.floorHeight);
    seed("orbit.floor.clearance", s.floorClearance);
    seed("fly.position.x", s.flyPos.x);
    seed("fly.position.y", s.flyPos.y);
    seed("fly.position.z", s.flyPos.z);
    seed("fly.yaw", s.flyYaw);
    seed("fly.pitch", s.flyPitch);
    seed("map.center.x", s.mapCenterX);
    seed("map.center.y", s.mapCenterY);
    seed("map.scale", s.mapScale);
    seed("slice.axis", std::string(sliceAxisName(s.sliceAxis)));
    seed("slice.center.x", s.sliceCenter.x);
    seed("slice.center.y", s.sliceCenter.y);
    seed("slice.center.z", s.sliceCenter.z);
    seed("slice.scale", s.sliceScale);
    seed("settings.move_speed", s.moveSpeed);
    seed("settings.field_of_view", s.fieldOfView);
    seed("settings.orthographic", s.orthographic ? 1 : 0);
    seed("settings.clip_near", s.clipNear);
    seed("settings.clip_far", s.clipFar);
    seed("track.target", s.trackTarget);
    seed("track.back", s.trackBack);
    seed("track.height", s.trackHeight);
    seed("track.look_ahead", s.trackLookAhead);
    seed("track.look_up", s.trackLookUp);
    seed("track.pos_tau", s.trackPosTau);
    seed("track.vel_tau", s.trackVelTau);
    seed("track.cam_tau", s.trackCamTau);
    seed("track.min_speed", s.trackMinSpeed);
    seed("track.widen_tau", s.trackWidenTau);
    seed("home", std::string());
  }
  read_keys();
  _impl->last = camera_view_of(_impl->s);
}

CameraRig::~CameraRig() = default;

void CameraRig::set_node_lookup(node_lookup lookup) { _impl->lookup = std::move(lookup); }
void CameraRig::set_bounds_lookup(bounds_lookup lookup) { _impl->bounds = std::move(lookup); }
void CameraRig::set_aspect(double aspect) { _impl->aspect = aspect > 0.0 ? aspect : 0.0; }

const camera_state &CameraRig::state() const { return _impl->s; }
camera_view CameraRig::view() const { return _impl->last; }

void CameraRig::read_keys() {
  camera_state &s = _impl->s;
  auto d = [&](const char *k, double def) {
    try {
      const std::string v = getState(k).value();
      return v.empty() ? def : getState(k).value<double>();
    } catch (...) {
      return def;
    }
  };
  auto i = [&](const char *k, int def) {
    try {
      const std::string v = getState(k).value();
      return v.empty() ? def : getState(k).value<int>();
    } catch (...) {
      return def;
    }
  };
  auto str = [&](const char *k, const std::string &def) {
    std::string v = getState(k).value();
    return v.empty() ? def : v;
  };
  switch (i("mode", static_cast<int>(s.mode))) {
  case 1:
    s.mode = camera_mode::Fly;
    break;
  case 2:
    s.mode = camera_mode::Track;
    break;
  case 3:
    s.mode = camera_mode::Map;
    break;
  case 4:
    s.mode = camera_mode::Slice;
    break;
  default:
    s.mode = camera_mode::Orbit;
  }
  s.up = {d("up.x", s.up.x), d("up.y", s.up.y), d("up.z", s.up.z)};
  s.orbitCenter = {d("orbit.center.x", s.orbitCenter.x), d("orbit.center.y", s.orbitCenter.y),
                   d("orbit.center.z", s.orbitCenter.z)};
  s.orbitDistance = d("orbit.distance", s.orbitDistance);
  s.orbitAzimuth = d("orbit.azimuth", s.orbitAzimuth);
  s.orbitElevation = d("orbit.elevation", s.orbitElevation);
  s.minElevation = d("orbit.min_elevation", s.minElevation);
  s.maxElevation = d("orbit.max_elevation", s.maxElevation);
  s.floorOn = i("orbit.floor.on", s.floorOn ? 1 : 0) != 0;
  s.floorHeight = d("orbit.floor.height", s.floorHeight);
  s.floorClearance = d("orbit.floor.clearance", s.floorClearance);
  s.flyPos = {d("fly.position.x", s.flyPos.x), d("fly.position.y", s.flyPos.y),
              d("fly.position.z", s.flyPos.z)};
  s.flyYaw = d("fly.yaw", s.flyYaw);
  s.flyPitch = d("fly.pitch", s.flyPitch);
  s.mapCenterX = d("map.center.x", s.mapCenterX);
  s.mapCenterY = d("map.center.y", s.mapCenterY);
  s.mapScale = std::max(kMinMapScale, d("map.scale", s.mapScale));
  s.sliceAxis = sliceAxisOf(str("slice.axis", sliceAxisName(s.sliceAxis)), s.sliceAxis);
  s.sliceCenter = {d("slice.center.x", s.sliceCenter.x), d("slice.center.y", s.sliceCenter.y),
                   d("slice.center.z", s.sliceCenter.z)};
  s.sliceScale = std::max(kMinMapScale, d("slice.scale", s.sliceScale));
  s.moveSpeed = d("settings.move_speed", s.moveSpeed);
  s.fieldOfView = d("settings.field_of_view", s.fieldOfView);
  s.orthographic = i("settings.orthographic", s.orthographic ? 1 : 0) != 0;
  s.clipNear = d("settings.clip_near", s.clipNear);
  s.clipFar = d("settings.clip_far", s.clipFar);
  s.trackTarget = str("track.target", s.trackTarget);
  s.trackBack = d("track.back", s.trackBack);
  s.trackHeight = d("track.height", s.trackHeight);
  s.trackLookAhead = d("track.look_ahead", s.trackLookAhead);
  s.trackLookUp = d("track.look_up", s.trackLookUp);
  s.trackPosTau = d("track.pos_tau", s.trackPosTau);
  s.trackVelTau = d("track.vel_tau", s.trackVelTau);
  s.trackCamTau = d("track.cam_tau", s.trackCamTau);
  s.trackMinSpeed = d("track.min_speed", s.trackMinSpeed);
  s.trackWidenTau = d("track.widen_tau", s.trackWidenTau);
}

void CameraRig::write_pose_keys() {
  const camera_state &s = _impl->s;
  _impl->selfWrite = true;
  getState("mode").value(static_cast<int>(s.mode));
  getState("orbit.center.x").value(s.orbitCenter.x);
  getState("orbit.center.y").value(s.orbitCenter.y);
  getState("orbit.center.z").value(s.orbitCenter.z);
  getState("orbit.distance").value(s.orbitDistance);
  getState("orbit.azimuth").value(s.orbitAzimuth);
  getState("orbit.elevation").value(s.orbitElevation);
  getState("fly.position.x").value(s.flyPos.x);
  getState("fly.position.y").value(s.flyPos.y);
  getState("fly.position.z").value(s.flyPos.z);
  getState("fly.yaw").value(s.flyYaw);
  getState("fly.pitch").value(s.flyPitch);
  getState("map.center.x").value(s.mapCenterX);
  getState("map.center.y").value(s.mapCenterY);
  getState("map.scale").value(s.mapScale);
  getState("slice.center.x").value(s.sliceCenter.x);
  getState("slice.center.y").value(s.sliceCenter.y);
  getState("slice.center.z").value(s.sliceCenter.z);
  getState("slice.scale").value(s.sliceScale);
  getState("settings.move_speed").value(s.moveSpeed);
  _impl->selfWrite = false;
}

void CameraRig::frame_bounds(const double box[6]) {
  camera_state &s = _impl->s;
  s.frame_orbit(box);
  s.frame_flat(box, _impl->aspect);
  write_pose_keys();
  _impl->last = camera_view_of(s);
}

void CameraRig::handleStateChanged(const std::string &childState) {
  if (_impl->selfWrite)
    return; // our own write echoing back
  auto is = [&childState](const std::string &key) {
    return childState == key || (childState.size() > key.size() &&
                                 childState.compare(childState.size() - key.size() - 1,
                                                    std::string::npos, "." + key) == 0);
  };
  // A frame request: "min_x min_y min_z max_x max_y max_z" frames those bounds.
  if (is("frame")) {
    std::istringstream in(getState("frame").value());
    double b[6];
    if (in >> b[0] >> b[1] >> b[2] >> b[3] >> b[4] >> b[5])
      frame_bounds(b);
    return;
  }
  // A home request: anything written to home frames the opening view again, and the key is
  // cleared so the next write is a change too.
  if (is("home")) {
    if (getState("home").value().empty())
      return;
    _impl->selfWrite = true;
    getState("home").value(std::string());
    _impl->selfWrite = false;
    double b[6];
    bool have = _impl->bounds && _impl->bounds(b);
    if (!have && _impl->s.haveHome) {
      std::copy(_impl->s.home, _impl->s.home + 6, b);
      have = true;
    }
    if (!have)
      return;
    if (_impl->s.mode == camera_mode::Fly || _impl->s.mode == camera_mode::Track)
      _impl->s.mode = camera_mode::Orbit; // the opening view is an orbit
    _impl->s.mapFitUserZoomed = false;
    frame_bounds(b);
    return;
  }
  if (is("pose.eye.x") || is("pose.eye.y") || is("pose.eye.z") || is("pose.focal.x") ||
      is("pose.focal.y") || is("pose.focal.z"))
    return; // the live pose, mirrored: read by others, never steering
  read_keys();
}

camera_view CameraRig::update(double dt_seconds) {
  impl &m = *_impl;
  camera_state &s = m.s;
  if (s.mode == camera_mode::Track && m.lookup && !s.trackTarget.empty()) {
    double p[3];
    if (m.lookup(s.trackTarget, p))
      s.track_follow({p[0], p[1], p[2]}, dt_seconds);
  }
  m.last = camera_view_of(s);
  m.haveLast = true;
  // The live pose, for a document that reads where the camera is.
  m.sinceMirror += std::max(0.0, dt_seconds);
  if (m.sinceMirror >= m.mirrorEvery) {
    m.sinceMirror = 0.0;
    const double v[6] = {m.last.eye[0],   m.last.eye[1],   m.last.eye[2],
                         m.last.focal[0], m.last.focal[1], m.last.focal[2]};
    if (!m.mirrorValid || !std::equal(v, v + 6, m.mirrored)) {
      m.selfWrite = true;
      getState("pose.eye.x").value(v[0]);
      getState("pose.eye.y").value(v[1]);
      getState("pose.eye.z").value(v[2]);
      getState("pose.focal.x").value(v[3]);
      getState("pose.focal.y").value(v[4]);
      getState("pose.focal.z").value(v[5]);
      m.selfWrite = false;
      std::copy(v, v + 6, m.mirrored);
      m.mirrorValid = true;
    }
  }
  return m.last;
}

} // namespace ariadne
} // namespace cvc

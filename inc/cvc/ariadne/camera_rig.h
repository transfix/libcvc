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

// ----------------
// A viewer's camera as its state keys describe it, with no renderer
// ----------------
// A document steers each viewer's camera through keys under <prefix>.viewers.<viewer>.camera
// (cvcGL's CameraController.h says what each one does): `mode` (0 orbit, 1 fly, 2 track, 3 map,
// 4 slice), `up.{x,y,z}`, `orbit.{center.{x,y,z},distance,azimuth,elevation,min_elevation,
// max_elevation,floor.{on,height,clearance}}`, `fly.{position.{x,y,z},yaw,pitch}`,
// `map.{center.{x,y},scale}`, `slice.{axis,center.{x,y,z},scale}`, `track.{target,back,height,
// look_ahead,look_up,pos_tau,vel_tau,cam_tau,min_speed,widen_tau}`, `settings.{field_of_view,
// orthographic,clip_near,clip_far,move_speed}`, and two requests: `frame` ("min_x min_y min_z
// max_x max_y max_z": frame those bounds) and `home` (anything: back to the opening view).
//
// This is that contract's model, shared by every renderer:
//   * camera_math: the vectors, the up axis's basis, the orbit offset, the track's easing;
//   * camera_model: the pose the keys hold and what each mode makes of it (pose()), the track
//     mode's two-stage smoothing (track_follow), and framing a box (frame_orbit, fit_map,
//     fit_slice). cvcGL's CameraController keeps its state in one, so arigl's camera and
//     a renderer with no VTK compute the same pose from the same keys;
//   * CameraRig: a camera that follows the keys for a renderer with no CameraController (an Unreal
//     backend, a headless mirror, scene_mirror.h). It reads every key as it changes, frames a
//     `frame` request and a `home` one (writing the pose it framed back to the keys, as
//     CameraController does), eases the track mode toward the node it names (a lookup the host
//     gives) and reports the pose each update(). It takes no input: a host that steers the camera
//     writes the keys (orbit.azimuth, orbit.distance, ...) and the rig follows.
//
// Frames: world coordinates, the up axis +z by default (`up`). The map mode looks straight down
// -z with north (+y) up whatever `up` says.

#ifndef CVC_ARIADNE_CAMERA_RIG_H
#define CVC_ARIADNE_CAMERA_RIG_H

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cvc/state/state_object.h>
#include <functional>
#include <memory>
#include <string>

namespace cvc {
class app;
namespace ariadne {

namespace camera_math {

constexpr double kDeg2Rad = 3.14159265358979323846 / 180.0;

// Map mode looks straight down -z from this height (parallel projection, so the height only places
// the eye above the content), and never zooms in past this parallel scale.
constexpr double kMapEyeHeight = 1000.0;
constexpr double kMinMapScale = 1e-3;
// A framed scene's fly key speed at most, metres a second (a Quake spectator's).
constexpr double kFlyDefaultSpeed = 10.0;

struct Vec3 {
  double x = 0, y = 0, z = 0;
};
inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline double length(Vec3 a) { return std::sqrt(dot(a, a)); }
inline Vec3 cross(Vec3 a, Vec3 b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline Vec3 normalize(Vec3 a) {
  double l = length(a);
  return l > 1e-12 ? a * (1.0 / l) : Vec3{0, 0, 1};
}
// Frame-rate-independent exponential move toward `nw` with time constant `tau`.
inline Vec3 ema(Vec3 prev, Vec3 nw, double dt, double tau) {
  double a = tau > 0.0 ? (1.0 - std::exp(-dt / tau)) : 1.0;
  return prev + (nw - prev) * a;
}

// The horizontal basis (north N = yaw-0 forward, east E = yaw-90) derived from an
// arbitrary world up. For up=+Z this is N=+X, E=+Y (so the Z-up math is unchanged);
// it generalises predictably to any up (e.g. +Y).
struct Basis {
  Vec3 up, N, E;
};
inline Basis basisFromUp(Vec3 up) {
  Vec3 u = normalize(up);
  // Pick the world axis most perpendicular to u as the forward reference.
  Vec3 cand;
  double ax = std::fabs(u.x), ay = std::fabs(u.y), az = std::fabs(u.z);
  if (ax <= ay && ax <= az)
    cand = {1, 0, 0};
  else if (ay <= az)
    cand = {0, 1, 0};
  else
    cand = {0, 0, 1};
  Vec3 N = normalize(cand - u * dot(cand, u));
  Vec3 E = normalize(cross(u, N));
  return {u, N, E};
}
inline Vec3 forwardVec(const Basis &b, double yawDeg, double pitchDeg) {
  double y = yawDeg * kDeg2Rad, p = pitchDeg * kDeg2Rad;
  return b.N * (std::cos(p) * std::cos(y)) + b.E * (std::cos(p) * std::sin(y)) + b.up * std::sin(p);
}
inline Vec3 rightVec(const Basis &b, double yawDeg) {
  double y = yawDeg * kDeg2Rad;
  return b.N * std::sin(y) - b.E * std::cos(y);
}
inline Vec3 orbitOffset(const Basis &b, double azDeg, double elDeg, double dist) {
  double a = azDeg * kDeg2Rad, e = elDeg * kDeg2Rad;
  return (b.N * (std::cos(e) * std::cos(a)) + b.E * (std::cos(e) * std::sin(a)) +
          b.up * std::sin(e)) *
         dist;
}
// yaw/pitch of a direction in a basis.
inline void dirToYawPitch(const Basis &b, Vec3 d, double &yawDeg, double &pitchDeg) {
  d = normalize(d);
  pitchDeg = std::asin(std::max(-1.0, std::min(1.0, dot(d, b.up)))) / kDeg2Rad;
  Vec3 h = d - b.up * dot(d, b.up);
  if (length(h) > 1e-9)
    yawDeg = std::atan2(dot(h, b.E), dot(h, b.N)) / kDeg2Rad;
}

// Slice mode looks down one axis (0 x, 1 y, 2 z) with the screen's right and up along two others,
// VolumeGridRover's views: down z, x right and y up (XY); down y, x right and z up (XZ); down x,
// z right and y up (ZY). `toEye` points from the view's centre back to the eye.
inline void sliceBasis(int axis, Vec3 &right, Vec3 &up, Vec3 &toEye) {
  if (axis == 0) {
    right = {0, 0, 1};
    up = {0, 1, 0};
    toEye = {-1, 0, 0};
  } else if (axis == 1) {
    right = {1, 0, 0};
    up = {0, 0, 1};
    toEye = {0, -1, 0};
  } else {
    right = {1, 0, 0};
    up = {0, 1, 0};
    toEye = {0, 0, 1};
  }
}
inline const char *sliceAxisName(int axis) { return axis == 0 ? "x" : axis == 1 ? "y" : "z"; }
// An axis by name: x | y | z, 0 | 1 | 2, or a view's name (xy z, xz y, zy x); `def` otherwise.
inline int sliceAxisOf(std::string s, int def) {
  std::string t;
  for (char c : s)
    if (c != ' ')
      t += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (t == "x" || t == "0" || t == "zy" || t == "yz")
    return 0;
  if (t == "y" || t == "1" || t == "xz" || t == "zx")
    return 1;
  if (t == "z" || t == "2" || t == "xy" || t == "yx")
    return 2;
  return def;
}

} // namespace camera_math

// The camera's modes, as the `mode` key numbers them.
enum class camera_mode { Orbit = 0, Fly = 1, Track = 2, Map = 3, Slice = 4 };

// The pose a camera's keys hold, and what each mode makes of it. A template on the mode enum only
// so cvcGL's CameraController keeps its own nested Mode (its Python binding's
// CameraController.Mode_Orbit) while it keeps its state in one of these; the enumerators must be
// camera_mode's. The members' names are CameraController's, whose state they were.
template <class ModeT> struct camera_model {
  using Vec3 = camera_math::Vec3;
  using Basis = camera_math::Basis;

  ModeT mode = ModeT::Orbit;
  Vec3 up{0, 0, 1};
  Vec3 orbitCenter{0, 0, 0};
  double orbitDistance = 10.0;
  double orbitAzimuth = -60.0;
  double orbitElevation = 30.0;
  Vec3 flyPos{0, 0, 0};
  double flyYaw = 0.0, flyPitch = 0.0;
  // Map pose: the point straight below the eye and the parallel scale (half the view height, in
  // world units). Map's own pose, as orbit and fly have theirs, so a trip through another mode
  // comes back to the same map.
  double mapCenterX = 0.0, mapCenterY = 0.0, mapScale = 10.0;
  // Slice pose: the axis it looks down (0 x, 1 y, 2 z), the point at the view's centre and the
  // parallel scale; its own, as Map's. sliceDepth is how far back along the axis the eye stands
  // (fit_slice puts it past the box framed), not state: a parallel view's eye only has to be in
  // front of what it shows.
  int sliceAxis = 2;
  Vec3 sliceCenter{0, 0, 0};
  double sliceScale = 10.0;
  double sliceDepth = 1000.0;
  double moveSpeed = 5.0; // fly's key speed (frame_orbit sets it from the box)
  double minElevation = -89.0, maxElevation = 89.0; // the orbit's elevation limits
  bool floorOn = false; // the orbit's eye stays above floorHeight + floorClearance
  double floorHeight = 0.0, floorClearance = 0.25;

  // The cinematic track's settings (state "track.*").
  std::string trackTarget;
  double trackBack = 55.0, trackHeight = 40.0, trackLookAhead = 0.0, trackLookUp = 3.0;
  double trackPosTau = 0.15, trackVelTau = 0.40, trackCamTau = 0.55, trackMinSpeed = 0.05;
  double trackWidenTau = 0.0; // 0 = symmetric follow
  // The track's smoothing state (harvested from grl-snam's ChaseCamera).
  Vec3 trackP, trackPrev, trackV, trackHead, trackEye, trackFocal;
  bool havP = false, havPrev = false, haveV = false, haveHead = false, haveEye = false;

  double fieldOfView = 0.0;             // 0 = the renderer's default; > 0 applied (not Map)
  bool orthographic = false;            // settings.orthographic: parallel in Orbit, Fly, Track
  double clipNear = 0.0, clipFar = 0.0; // settings.clip_near/far: a fixed range (0, 0: fitted)
  bool fixedClip() const { return clipNear > 0.0 && clipFar > clipNear; }

  // Map-mode fit: the rect fit_map() was asked to show, the aspect it was last fitted at, and
  // whether the user has since zoomed (which ends auto-fitting). The same for Slice.
  double mapFitHalfW = 0.0, mapFitHalfH = 0.0, mapFitAspect = 0.0;
  bool mapFitUserZoomed = false;
  double sliceFitHalfW = 0.0, sliceFitHalfH = 0.0, sliceFitAspect = 0.0;
  bool sliceFitUserZoomed = false;
  // The bounds frame_orbit() last framed: a home request frames them again when there is nothing
  // else to measure.
  bool haveHome = false;
  double home[6] = {0, 0, 0, 0, 0, 0};

  Basis basis() const { return camera_math::basisFromUp(up); }
  // Map and Slice: parallel projection, no rotation.
  bool parallel() const { return mode == ModeT::Map || mode == ModeT::Slice; }

  // The pose the mode makes of the keys: the eye, what it looks at, and the view-up (the world up
  // axis, or north (+y) in Map).
  void pose(double eye[3], double focal[3], double vup[3]) const {
    using namespace camera_math;
    Basis b = basis();
    Vec3 e, f, vu = b.up;
    if (mode == ModeT::Fly) {
      e = flyPos;
      f = flyPos + forwardVec(b, flyYaw, flyPitch);
    } else if (mode == ModeT::Track) {
      e = trackEye;
      f = trackFocal;
    } else if (mode == ModeT::Map) {
      // Straight down the +z axis, +y up — a north-up map.
      e = {mapCenterX, mapCenterY, kMapEyeHeight};
      f = {mapCenterX, mapCenterY, 0.0};
      vu = {0.0, 1.0, 0.0};
    } else if (mode == ModeT::Slice) {
      // Straight down the slice axis from in front of what it shows.
      Vec3 right, toEye;
      sliceBasis(sliceAxis, right, vu, toEye);
      f = sliceCenter;
      e = sliceCenter + toEye * sliceDepth;
    } else {
      e = orbitCenter + orbitOffset(b, orbitAzimuth, orbitElevation, orbitDistance);
      f = orbitCenter;
      // Under the floor: slide the eye in along its line of sight until it is just above it. A
      // centre below the floor is left alone (there is nowhere above it to slide to).
      const double lo = floorHeight + floorClearance, ce = dot(f, b.up), ee = dot(e, b.up);
      if (floorOn && ee < lo && ce > lo)
        e = f + (e - f) * ((ce - lo) / (ce - ee));
    }
    eye[0] = e.x;
    eye[1] = e.y;
    eye[2] = e.z;
    focal[0] = f.x;
    focal[1] = f.y;
    focal[2] = f.z;
    vup[0] = vu.x;
    vup[1] = vu.y;
    vup[2] = vu.z;
  }

  // The track's smoothing forgotten: the next track_follow() starts from the target.
  void track_clear() { havP = havPrev = haveV = haveHead = false; }
  // The track eases in from the orbit view (a view straight down, the map's, has no line of sight
  // a chase view can start from).
  void track_from_orbit() {
    trackFocal = orbitCenter;
    trackEye = orbitCenter +
               camera_math::orbitOffset(basis(), orbitAzimuth, orbitElevation, orbitDistance);
    haveEye = true;
  }
  // The track eases in from a view the renderer has now.
  void track_from(const double eye[3], const double focal[3]) {
    trackEye = {eye[0], eye[1], eye[2]};
    trackFocal = {focal[0], focal[1], focal[2]};
    haveEye = true;
  }

  // One frame of the cinematic follow of a target at `tp` (world), `dtSeconds` since the last:
  // its position eased (pos_tau), its velocity (vel_tau), its heading held while it is slower than
  // min_speed, and the eye `back` behind it and `height` up, looking `look_ahead` ahead and
  // `look_up` up, eased with cam_tau (widen_tau while the eye falls behind).
  void track_follow(Vec3 tp, double dtSeconds) {
    using namespace camera_math;
    Basis b = basis();
    double dtc = std::max(dtSeconds, 1e-4);
    trackP = havP ? ema(trackP, tp, dtc, trackPosTau) : tp;
    havP = true;
    if (havPrev) {
      Vec3 rawv = (trackP - trackPrev) * (1.0 / dtc);
      trackV = haveV ? ema(trackV, rawv, dtc, trackVelTau) : rawv;
      haveV = true;
    }
    trackPrev = trackP;
    havPrev = true;
    if (haveV) {
      Vec3 vh = trackV - b.up * dot(trackV, b.up); // horizontal velocity
      double sp = length(vh);
      if (sp >= trackMinSpeed) {
        trackHead = vh * (1.0 / sp);
        haveHead = true;
      }
    }
    Vec3 h = haveHead ? trackHead : b.N; // hold heading (stop-safe)
    Vec3 teye = trackP - h * trackBack + b.up * trackHeight;
    Vec3 tlook = trackP + h * trackLookAhead + b.up * trackLookUp;
    if (haveEye) {
      // Asymmetric easing: a slower tau while the eye falls behind (widening),
      // dot(teye - eye, heading) < 0. widen_tau == 0 uses cam_tau both ways.
      double camTau =
          (trackWidenTau > 0.0 && dot(teye - trackEye, h) < 0.0) ? trackWidenTau : trackCamTau;
      trackEye = ema(trackEye, teye, dtc, camTau);
      trackFocal = ema(trackFocal, tlook, dtc, camTau);
    } else {
      trackEye = teye;
      trackFocal = tlook;
      haveEye = true;
    }
  }

  // Frame the box {min x, y, z, max x, y, z} as the opening view: the orbit centred on it at 1.1
  // of its diagonal, a 3/4 view (azimuth -60, elevation 30), fly's key speed an eighth of the
  // diagonal a second (at most kFlyDefaultSpeed) and its pose the orbit's eye looking at the
  // centre. Remembered as home. The map and the slice are fitted apart (fit_map, fit_slice):
  // they need the viewport's aspect.
  void frame_orbit(const double box[6]) {
    using namespace camera_math;
    std::copy(box, box + 6, home);
    haveHome = true;
    Vec3 lo{box[0], box[1], box[2]}, hi{box[3], box[4], box[5]};
    orbitCenter = (lo + hi) * 0.5;
    double diag = length(hi - lo);
    if (diag < 1e-9)
      diag = 1.0;
    orbitDistance = diag * 1.1;
    orbitAzimuth = -60.0;
    orbitElevation = 30.0;
    // Fly's key speed: an eighth of the diagonal a second for a small scene, and at most a Quake
    // spectator's (kFlyDefaultSpeed, metres a second): an eighth of terrain_lab's 1.7 km diagonal
    // was 212 m/s, so a tap of a key leapt the eye tens of metres.
    moveSpeed = std::min(diag / 8.0, kFlyDefaultSpeed);
    Basis b = basis();
    flyPos = orbitCenter + orbitOffset(b, orbitAzimuth, orbitElevation, orbitDistance);
    dirToYawPitch(b, orbitCenter - flyPos, flyYaw, flyPitch);
  }
  // The map's and the slice's share of framing the box frame_orbit() framed: the box's footprint
  // from straight above with the orbit's slack (and a floor, so a flat sliver of a box still
  // frames), and its face down the slice axis. `aspect` is the viewport's width / height (0:
  // unknown, the height alone is fitted).
  void frame_flat(const double box[6], double aspect) {
    using namespace camera_math;
    Vec3 lo{box[0], box[1], box[2]}, hi{box[3], box[4], box[5]};
    double diag = length(hi - lo);
    if (diag < 1e-9)
      diag = 1.0;
    fit_map(orbitCenter.x, orbitCenter.y, std::max(0.55 * (box[4] - box[1]), 0.05 * diag),
            std::max(0.55 * (box[3] - box[0]), 0.05 * diag), aspect);
    const double sb[6] = {box[0], box[3], box[1], box[4], box[2], box[5]};
    fit_slice(sb, aspect);
  }

  // The parallel scale that shows a (2 halfWidth x 2 halfHeight) rect whole in a viewport of
  // `aspect` (width / height): the half-height, or the half-width over the aspect when that is
  // more. A half-width of 0, or an unknown aspect, fits the height alone.
  static double map_fit_scale(double halfHeight, double halfWidth, double aspect) {
    if (halfWidth <= 0.0)
      return halfHeight;
    if (aspect <= 0.0)
      return halfHeight;
    return std::max(halfHeight, halfWidth / aspect);
  }
  // The map pose showing the rect centred on (cx, cy), remembered so a resize can fit it again.
  void fit_map(double cx, double cy, double halfHeight, double halfWidth, double aspect) {
    mapCenterX = cx;
    mapCenterY = cy;
    mapFitHalfH = halfHeight;
    mapFitHalfW = halfWidth;
    mapFitUserZoomed = false;
    mapScale = std::max(camera_math::kMinMapScale, map_fit_scale(halfHeight, halfWidth, aspect));
    mapFitAspect = aspect;
  }
  // The slice pose showing the box {x0, x1, y0, y1, z0, z1}'s face seen down the slice axis,
  // centred on the box, the eye back along the axis past it.
  void fit_slice(const double b[6], double aspect) {
    using namespace camera_math;
    Vec3 right, vu, toEye;
    sliceBasis(sliceAxis, right, vu, toEye);
    const Vec3 lo{b[0], b[2], b[4]}, hi{b[1], b[3], b[5]};
    const Vec3 ext = hi - lo;
    const double diag = std::max(length(ext), 1e-6);
    sliceCenter = (lo + hi) * 0.5;
    // Half the box's extent along the view's right and up, with a floor so a flat box frames.
    const double halfW = std::max(0.5 * std::fabs(dot(ext, right)), 0.05 * diag);
    const double halfH = std::max(0.5 * std::fabs(dot(ext, vu)), 0.05 * diag);
    sliceFitHalfW = halfW;
    sliceFitHalfH = halfH;
    sliceFitUserZoomed = false;
    sliceScale = std::max(kMinMapScale, map_fit_scale(halfH, halfW, aspect));
    sliceFitAspect = aspect;
    sliceDepth = std::fabs(dot(ext, toEye)) + 2.0 * diag + 1.0;
  }

  // Look from `eye` at `target` as the pose of every 3-D mode: the orbit centred on the target at
  // the eye's distance and direction (its elevation within the orbit's limits), fly at the eye
  // facing the target, the map centred on the target's x and y. An eye on the target moves only
  // the centre.
  void look_at(const double eye[3], const double target[3]) {
    using namespace camera_math;
    const Basis b = basis();
    const Vec3 e{eye[0], eye[1], eye[2]}, t{target[0], target[1], target[2]};
    orbitCenter = t;
    mapCenterX = t.x;
    mapCenterY = t.y;
    const Vec3 off = e - t;
    if (length(off) > 1e-9) {
      orbitDistance = length(off);
      dirToYawPitch(b, off, orbitAzimuth, orbitElevation);
      const double lo = std::max(-89.0, minElevation), hi = std::min(89.0, maxElevation);
      orbitElevation = std::max(lo, std::min(hi, orbitElevation));
      flyPos = e;
      dirToYawPitch(b, t - e, flyYaw, flyPitch);
    }
  }
};

using camera_state = camera_model<camera_mode>;

// What a renderer puts on its camera: the pose, the lens and the projection.
struct camera_view {
  double eye[3] = {0, 0, 0}, focal[3] = {0, 0, 0}, up[3] = {0, 0, 1};
  camera_mode mode = camera_mode::Orbit;
  double fov = 0.0;            // vertical field of view, degrees (0: the renderer's own)
  bool parallel = false;       // parallel projection: Map, Slice, or settings.orthographic
  double parallel_scale = 0.0; // its half-height, world units (with an orthographic 3-D mode, at
                               // the renderer's own field of view when fov is 0: 30 degrees)
  double clip_near = 0.0, clip_far = 0.0; // a fixed clipping range; 0, 0: fitted
};

// The view a camera_state gives: its pose(), its lens and its projection, as cvcGL's
// CameraController applies them (`default_fov`: the renderer's own field of view, for an
// orthographic 3-D mode's height).
camera_view camera_view_of(const camera_state &s, double default_fov = 30.0);

// A viewer's camera following its keys at `state_path` (<prefix>.viewers.<viewer>.camera) for a
// renderer with no CameraController. On the thread that writes the keys (its handler runs there,
// synchronously). See the top of this header.
class CameraRig : public cvc::state_object<CameraRig> {
public:
  // The keys it follows are seeded with the camera's defaults where they are unset, so a document
  // that read them before any camera existed sees what it would under arigl.
  CameraRig(cvc::app &ctx, const std::string &state_path);
  ~CameraRig();
  CameraRig(const CameraRig &) = delete;
  CameraRig &operator=(const CameraRig &) = delete;

  // <prefix>.viewers.<viewer>.camera (CameraController::viewerStatePath).
  static std::string viewer_state_path(const std::string &prefix, const std::string &viewer);

  // Where a node is now, by its name: what the track mode follows (`track.target`). False when it
  // is not there (the track then holds where it is).
  using node_lookup = std::function<bool(const std::string &node, double out[3])>;
  void set_node_lookup(node_lookup lookup);
  // The bounds of everything drawn now {min x, y, z, max x, y, z}: what a home request frames
  // (else the last frame request's). False when there is nothing.
  using bounds_lookup = std::function<bool(double out[6])>;
  void set_bounds_lookup(bounds_lookup lookup);
  // The viewport's width / height: the map and slice fit their rect to it. 0 (the default):
  // unknown, the rect's height is fitted.
  void set_aspect(double aspect);

  // Frame a box as a `frame` request does, and the pose it gives written to the keys.
  void frame_bounds(const double box[6]);
  // One frame of `dt_seconds`: the track eased toward its target. Returns the view now.
  camera_view update(double dt_seconds);
  // The view as of the last update() (or the keys, before the first).
  camera_view view() const;
  const camera_state &state() const;

protected:
  void handleStateChanged(const std::string &childState) override;

private:
  void read_keys();       // every key the model holds, from state
  void write_pose_keys(); // the pose a frame gave, to state (its own write: not read back)
  struct impl;
  std::unique_ptr<impl> _impl;
};

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_CAMERA_RIG_H

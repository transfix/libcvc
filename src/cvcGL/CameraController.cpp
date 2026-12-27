/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cctype> // sliceAxisOf
#include <cmath>
#include <cstdint>
#include <cstdlib>            // std::abs(int): click slop
#include <cvc/ariadne/keys.h> // canonical_key: a binding may use SDL's key names or VTK's
#include <cvc/gl/CameraController.h>
#include <cvc/gl/GraphicsNode.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <iterator>
#include <set>
#include <sstream> // a frame request's bounds
#include <string>
#include <thread>
#include <utility> // std::move: the UI regions
#include <vtkCamera.h>
#include <vtkInteractorStyle.h>
#include <vtkObjectFactory.h>
#include <vtkPropCollection.h>
#include <vtkRenderWindow.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkRenderer.h>
#include <vtkRendererCollection.h>
#include <vtkSmartPointer.h>

// VTK's own X11 window has no SetCursorPosition, so the pointer warp for continuous (Quake)
// mouse-look under it goes through Xlib. cvcGL's SDL window, and VTK's Win32 and Cocoa windows,
// warp through SetCursorPosition. VTK already links X11 on Linux.
#if defined(__linux__) && __has_include(<X11/Xlib.h>)
#define CVCGL_HAVE_X11 1
#include <X11/Xlib.h>
#endif
#ifdef CVC_ENABLE_SDL
#include "SdlWindow.h" // pointer capture on cvcGL's SDL window: SDL's relative mouse mode
#endif

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <vtkWebAssemblyRenderWindowInteractor.h> // the canvas the pointer lock is on
// Pointer capture in the browser is the page's pointer lock on the canvas (SDL's window, or VTK's
// canvas window). While it holds, the interactor's pointer positions stand still, so the motion
// comes from the document's mousemove events (movementX/Y), summed here until update() takes it.
// The browser ends the lock on Escape or when the tab loses focus; `lost` counts those, so
// update() releases the capture too. An exit the camera asked for itself is not counted.
// A refusal comes as pointerlockerror, as the request's rejected promise, or both (Chromium
// rejects a page that can never lock, an embedded one, with WrongDocumentError and no event): it
// counts once, and the console says why. The lock is taken inside the press on the canvas itself
// while mouse look waits for one (`armed`: on, in Orbit) and the press is not on one of the UI's
// windows (`ui`, cvcgl_pointer_lock_ui: tested against the press's own position, as the frame's
// idea of where the pointer is can be a frame or two old): a browser grants it there, where a
// request from the frame -- after the click, the interactor's events being queued -- can be
// refused. That request from the frame is still made (a host that captures in code); when it is
// refused it is asked again inside the next click on the canvas. A second refusal, or one that
// can never be granted, counts as lost.
// The lock asks for the mouse's raw motion (unadjustedMovement: no pointer acceleration, and
// none of the jumps Chromium's adjusted motion can have under a lock); a browser that cannot
// give it gets the plain lock instead.
// clang-format off: JavaScript bodies (only == and != in them: the preprocessor reads them as C++
// tokens, and a === would come out split)
// on: 1 wants the lock, 0 lets it go, -1 leaves it as it is (only `armed` changes).
EM_JS(void, cvcgl_pointer_lock, (int on, int armed, const char *selector), {
  var st = Module.cvcglPointerLock;
  if (!st) {
    st = Module.cvcglPointerLock = {dx: 0, dy: 0, locked: false, exiting: false, lost: 0,
                                    canvas: null, want: false, pending: false, retried: false,
                                    armed: false, ui: [], raw: true, skipError: false,
                                    lockKey: ''};
    // Whether a press is on one of the UI's windows (canvas pixels, origin top-left).
    st.overUi = function(e) {
      var c = st.canvas;
      var r = c ? c.getBoundingClientRect() : null;
      if (!r || !r.width || !r.height)
        return false;
      var x = (e.clientX - r.left) * c.width / r.width;
      var y = (e.clientY - r.top) * c.height / r.height;
      for (var i = 0; i + 3 < st.ui.length; i += 4)
        if (x >= st.ui[i] && y >= st.ui[i + 1] && x < st.ui[i + 2] && y < st.ui[i + 3])
          return true;
      return false;
    };
    st.refused = function(name) {
      if (!st.pending)
        return; // the same refusal's other report
      st.pending = false;
      console.warn('cvcGL: the browser refused the pointer lock (' + (name || 'pointerlockerror') +
                   ')');
      if (st.want && !st.retried && name != 'WrongDocumentError' && name != 'NotSupportedError') {
        st.retried = true; // again in the next click
        return;
      }
      st.retried = false;
      st.lost++;
    };
    st.request = function() {
      var c = st.canvas;
      if (!c || !c.requestPointerLock || document.pointerLockElement == c)
        return;
      st.pending = true;
      var p = c.requestPointerLock(st.raw ? {unadjustedMovement: true} : undefined);
      if (p && p.catch)
        p.catch(function(e) {
          if (st.raw && e && e.name == 'NotSupportedError') {
            // No raw motion here: the plain lock, still inside the press's activation, and not the
            // pointerlockerror this refusal also fires.
            st.raw = false;
            st.skipError = true;
            st.pending = false;
            st.request();
            return;
          }
          st.refused(e && e.name);
        });
    };
    document.addEventListener('pointerlockchange', function() {
      var locked = !!st.canvas && document.pointerLockElement == st.canvas;
      if (st.locked && !locked && !st.exiting)
        st.lost++;
      st.locked = locked;
      st.exiting = false;
      if (locked) {
        st.pending = false;
        st.retried = false;
      }
    });
    document.addEventListener('pointerlockerror', function() {
      if (st.skipError) {
        st.skipError = false;
        return;
      }
      st.refused('');
    });
    // Before VTK's own handlers (capture), so the press is still the user's gesture: it takes the
    // lock while mouse look waits for one (armed), and while the camera wants it and has not got it
    // (Fly, whose request from the frame was refused).
    document.addEventListener('mousedown', function(e) {
      if (e.button == 0 && (st.armed || st.want) && !st.locked && e.target == st.canvas &&
          !st.overUi(e)) {
        st.want = true;
        st.retried = false;
        st.request();
      }
    }, true);
    // The key that takes the camera into Fly (lockKey, set while it orbits) asks for the lock in
    // its own keydown, where the browser grants it: a request from the frame that handles the key
    // comes after the gesture and can be refused. Not a key typed into a page field.
    document.addEventListener('keydown', function(e) {
      var t = e.target;
      if (!st.lockKey || st.locked || e.repeat || !st.canvas ||
          (t && (t.tagName == 'INPUT' || t.tagName == 'TEXTAREA' || t.tagName == 'SELECT' ||
                 t.isContentEditable)))
        return;
      if (String(e.key || '').toLowerCase().split(' ').join('') != st.lockKey)
        return;
      st.want = true;
      st.retried = false;
      if (!st.pending)
        st.request();
    }, true);
    document.addEventListener('mouseup', function(e) {
      if (st.want && st.retried && !st.locked && e.target == st.canvas && !st.overUi(e))
        st.request();
    });
    document.addEventListener('mousemove', function(e) {
      if (st.locked) {
        st.dx += e.movementX || 0;
        st.dy += e.movementY || 0;
      }
    });
  }
  st.canvas = document.querySelector(UTF8ToString(selector)) || Module.canvas || null;
  st.armed = armed != 0;
  if (on > 0) {
    st.want = true;
    if (!st.pending) // the press already asked
      st.request();
  } else if (on == 0) {
    st.want = false;
    st.pending = false;
    st.retried = false;
    if (st.canvas && document.pointerLockElement == st.canvas) {
      st.exiting = true;
      document.exitPointerLock();
    }
  }
});
// The key whose keydown asks for the lock (the camera's toggle key while it orbits: the key that
// takes it into Fly), lower case without spaces; "" for none.
EM_JS(void, cvcgl_pointer_lock_key, (const char *key), {
  var st = Module.cvcglPointerLock;
  if (st)
    st.lockKey = UTF8ToString(key);
});
// Where the UI's windows are: n floats, x0 y0 x1 y1 each (canvas pixels, origin top-left). A press
// in one is the UI's: it takes no lock.
EM_JS(void, cvcgl_pointer_lock_ui, (const float *rects, int n), {
  var st = Module.cvcglPointerLock;
  if (st)
    st.ui = n > 0 ? Array.from(HEAPF32.subarray(rects >> 2, (rects >> 2) + n)) : [];
});
// The motion along `axis` (0 = x, 1 = y; CSS pixels, y down) since the last call.
EM_JS(double, cvcgl_pointer_lock_motion, (int axis), {
  var st = Module.cvcglPointerLock;
  if (!st)
    return 0;
  var v = axis ? st.dy : st.dx;
  if (axis)
    st.dy = 0;
  else
    st.dx = 0;
  return v;
});
// Whether the page holds the lock now.
EM_JS(int, cvcgl_pointer_locked, (), {
  var st = Module.cvcglPointerLock;
  return st && st.locked ? 1 : 0;
});
// How many times the browser ended the lock since the last call.
EM_JS(int, cvcgl_pointer_lock_lost, (), {
  var st = Module.cvcglPointerLock;
  if (!st)
    return 0;
  var n = st.lost;
  st.lost = 0;
  return n;
});
// clang-format on
#endif

namespace {

constexpr double kDeg2Rad = 3.14159265358979323846 / 180.0;
constexpr int kClickSlop = 4; // px: farther than this from the press is a drag, not a click

// Map mode looks straight down -z from this height (parallel projection, so the
// height only places the eye above the content), and never zooms in past this
// parallel scale.
constexpr double kMapEyeHeight = 1000.0;
constexpr double kMinMapScale = 1e-3;

// A wheel notch scales the zoom (the orbit distance, the map's or the slice's scale) by
// settings.zoom_step, kept within these: 0.5 halves it at a notch, and the top is a billionth short
// of 1, since an orbit about a body's middle, close over its ground, takes notches of a few parts
// in a million (the earth's, 2 km up: 1 - 8e-6 for 2.6% of the height). A value that is not a
// number leaves the step as it was.
constexpr double kMinZoomStep = 0.5, kMaxZoomStep = 1.0 - 1e-9;
inline double zoomStepWithin(double v, double keep) {
  return std::isfinite(v) ? std::clamp(v, kMinZoomStep, kMaxZoomStep) : keep;
}
// Where the wheel's glide ends: this close to its goal, in the log of the zoom. A hundredth of a
// notch, at most 1e-3 (the default step's, 0.9, is 1.05e-3), so a small step glides as far into
// its notch as a large one does; a fixed 1e-3 ended a glide of 1 - 8e-6 on its first frame.
inline double zoomGlideEnd(double step) { return std::min(1e-3, 0.01 * std::fabs(std::log(step))); }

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

// Fly's spectator movement, as a Quake spectator moves (CameraController.h, "Fly"). Its numbers
// are a Quake spectator's over a key's speed: the wish speed is capped at 1.25 of it (500 over
// 400), friction brakes at a constant rate below a quarter of it (100) and stops the eye below
// 1/400 of it (1), and the rates are per second, so they carry over unchanged.
constexpr double kFlyTickHz = 77.0;       // the step: a frame's time in steps no longer than this
constexpr double kFlyCapOfKey = 1.25;     // the wish speed's cap, over a key's speed
constexpr double kFlyStopOfKey = 0.25;    // below this share of a key's speed friction is constant
constexpr double kFlyRestOfKey = 0.0025;  // below this share the eye stops
constexpr double kFlyDefaultSpeed = 10.0; // a framed scene's key speed at most, metres a second

// One step of `h` seconds: friction on the velocity left from the step before (on all three axes:
// in proportion to the speed above `stop`, at a constant rate below it, and nothing at all below
// `rest`), then acceleration toward the wish velocity `wish` (its speed capped at `cap`) at a rate
// in proportion to the speed wished for, never past it along the wish. Returns how far the eye
// moves: the new velocity for the step.
inline Vec3 spectatorStep(Vec3 &vel, Vec3 wish, double cap, double stop, double rest,
                          double accelerate, double friction, double h) {
  const double speed = length(vel);
  if (speed < rest) {
    vel = {0, 0, 0};
  } else {
    const double drop = std::max(speed, stop) * friction * h;
    vel = vel * (std::max(0.0, speed - drop) / speed);
  }
  double w = length(wish);
  if (w > 0.0) {
    const Vec3 dir = wish * (1.0 / w);
    w = std::min(w, cap);
    const double missing = w - dot(vel, dir);
    if (missing > 0.0)
      vel = vel + dir * std::min(accelerate * h * w, missing);
  }
  return vel * h;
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

} // namespace

// File-local interactor style: forwards VTK window events to a CameraController,
// swallows VTK's default single-key bindings, and (fly + captured) recenters the
// pointer for continuous mouse-look.
class CvcCameraInteractorStyle : public vtkInteractorStyle {
public:
  static CvcCameraInteractorStyle *New();
  vtkTypeMacro(CvcCameraInteractorStyle, vtkInteractorStyle);

  void setController(cvc::gl::CameraController *c) { m_controller = c; }
  // The pointer's events reach the controller (CameraController::setPointerEnabled).
  bool pointer() const { return m_controller && m_controller->pointerEnabled(); }

  void OnKeyDown() override {
    if (!m_controller || !this->Interactor)
      return;
    const char *ks = this->Interactor->GetKeySym();
    m_controller->keyDown(ks ? ks : ""); // its release_pointer key (Escape) lets the pointer go
  }
  void OnKeyUp() override {
    if (!m_controller || !this->Interactor)
      return;
    const char *ks = this->Interactor->GetKeySym();
    m_controller->keyUp(ks ? ks : "");
  }
  void OnChar() override {} // our navigation owns the keyboard

  void OnMouseMove() override {
    if (!pointer() || !this->Interactor)
      return;
    int x, y, lx, ly;
    this->Interactor->GetEventPosition(x, y);
    this->Interactor->GetLastEventPosition(lx, ly);
    m_controller->notePointerMove(x, y);
    m_controller->mouseLook(x - lx, y - ly);
  }
  void OnLeftButtonDown() override {
    if (!pointer())
      return;
    if (this->Interactor) {
      int x, y;
      this->Interactor->GetEventPosition(x, y);
      m_controller->notePointerDown(x, y);
    }
    if (!m_controller->steering()) // a steering drag turns the host's avatar, not the view
      m_controller->beginDrag();
  }
  void OnLeftButtonUp() override {
    if (!pointer())
      return;
    if (this->Interactor) {
      int x, y;
      this->Interactor->GetEventPosition(x, y);
      m_controller->notePointerUp(x, y);
    }
    m_controller->endDrag();
  }
  // Right button: turns the view, whatever the primary drag does (one that steers).
  void OnRightButtonDown() override {
    if (pointer())
      m_controller->beginSecondaryDrag();
  }
  void OnRightButtonUp() override {
    if (m_controller)
      m_controller->endSecondaryDrag();
  }
  // Middle button = pan, the standard "move the scene" drag.
  void OnMiddleButtonDown() override {
    if (pointer())
      m_controller->beginPan();
  }
  void OnMiddleButtonUp() override {
    if (m_controller)
      m_controller->endPan();
  }

  // At the pointer: Slice zooms about the point under it (mouseWheelAt; the other modes as
  // mouseWheel).
  void OnMouseWheelForward() override { wheel(1.0); }
  void OnMouseWheelBackward() override { wheel(-1.0); }
  void wheel(double steps) {
    if (!pointer())
      return;
    if (this->Interactor) {
      const int *p = this->Interactor->GetEventPosition();
      m_controller->mouseWheelAt(steps, p[0], p[1]);
    } else {
      m_controller->mouseWheel(steps);
    }
  }

  // ---- multi-touch gestures (desktop touchscreens) -------------------------
  // vtkInteractorStyle declares these as EMPTY virtuals and only
  // vtkInteractorStyleMultiTouchCamera overrides them, so without these a
  // recognized pinch is silently dropped. VTK's recognizer reports an ABSOLUTE
  // scale relative to the gesture start, so convert to relative steps.
  // (In the browser VTK's recognizer never fires — its wasm interactor mis-feeds
  // multi-touch — which is what cvc::gl::TouchGestures exists to work around.)
  void OnStartPinch() override {
    if (this->Interactor)
      m_lastScale = this->Interactor->GetScale();
  }
  void OnPinch() override {
    if (!pointer() || !this->Interactor)
      return;
    const double s = this->Interactor->GetScale();
    if (s > 0.0 && m_lastScale > 0.0 && std::abs(s - m_lastScale) > 1e-6) {
      m_controller->mouseWheel(4.0 * std::log2(s / m_lastScale));
      m_lastScale = s;
    }
  }
  void OnEndPinch() override { m_lastScale = 1.0; }
  void OnPan() override {
    if (!pointer() || !this->Interactor)
      return;
    double *t = this->Interactor->GetTranslation();
    double *lt = this->Interactor->GetLastTranslation();
    if (!t || !lt)
      return;
    m_controller->beginDrag();
    m_controller->mouseLook(static_cast<int>(t[0] - lt[0]), static_cast<int>(t[1] - lt[1]));
    m_controller->endDrag();
  }

private:
  cvc::gl::CameraController *m_controller = nullptr;
  double m_lastScale = 1.0; // pinch: VTK reports absolute scale, we need relative
};
vtkStandardNewMacro(CvcCameraInteractorStyle);

namespace cvc {
namespace gl {

struct CameraController::Impl {
  bool pointerEnabled = true; // setPointerEnabled: the pointer reaches the camera
  // config / pose (mirrored to state)
  Mode mode = Mode::Orbit;
  Vec3 up{0, 0, 1};
  Vec3 orbitCenter{0, 0, 0};
  double orbitDistance = 10.0;
  double orbitAzimuth = -60.0;
  double orbitElevation = 30.0;
  Vec3 flyPos{0, 0, 0};
  double flyYaw = 0.0, flyPitch = 0.0;
  // Map pose: the point straight below the eye and the parallel scale (half the
  // view height, in world units). Map's own pose, as orbit and fly have theirs,
  // so a trip through another mode comes back to the same map.
  double mapCenterX = 0.0, mapCenterY = 0.0, mapScale = 10.0;
  // Slice pose: the axis it looks down (0 x, 1 y, 2 z), the point at the view's centre and the
  // parallel scale; its own, as Map's. sliceDepth is how far back along the axis the eye stands
  // (frameSlice puts it past the box framed), not state: a parallel view's eye only has to be in
  // front of what it shows.
  int sliceAxis = 2;
  Vec3 sliceCenter{0, 0, 0};
  double sliceScale = 10.0;
  double sliceDepth = 1000.0;
  double moveSpeed = 5.0, sprintMultiplier = 4.0, sensitivity = 0.25;
  bool invertPitch = false, invertYaw = false, pointerCapture = false;
  bool mouseLook = false; // setMouseLookEnabled: in Orbit, the captured pointer turns the view
  // setMouseLookOrbits: mouse look turns the orbit about its centre (a third-person camera behind
  // an avatar) instead of turning the eye where it stands.
  bool lookOrbits = false;
  double minElevation = -89.0, maxElevation = 89.0; // setOrbitElevationRange
  bool floorOn = false; // setOrbitFloor: the eye stays above floorHeight + floorClearance
  double floorHeight = 0.0, floorClearance = 0.25;
  double poseMirrorHz = 15.0;
  // The wheel's zoom eases to its goal (zoomGoal, of the orbit distance or the map scale) with this
  // time constant, in seconds; 0 zooms at once. zoomWrote is the value the easing last wrote, so a
  // zoom set by anyone else (a fit, a focus, state) ends it.
  double zoomTau = 0.15;
  // What a wheel notch scales the zoom by (kMinZoomStep to kMaxZoomStep): "settings.zoom_step".
  double zoomStep = 0.9;
  bool zooming = false;
  double zoomGoal = 0.0, zoomWrote = 0.0;
  double zoomEnd = 1e-3; // zoomGlideEnd of the step the last notch took
  // key bindings, in SDL's names (canonical_key matches them with VTK's keysyms)
  std::string kForward = "W", kBackward = "S", kLeft = "A", kRight = "D";
  std::string kUp = "Space", kDown = "Left Ctrl", kToggle = "Tab", kSprint = "Left Shift";
  std::string kRelease = "Escape"; // lets the captured pointer go (the browser's own Escape too)
  std::string kHome = "H";         // resetView(): back to the view the scene opened with (Home too)
  // Orbit and Map take the movement keys too (the arrows as well): they slide the view across the
  // ground and Up / Down zoom. A host whose Orbit keys walk an avatar turns it off.
  bool orbitKeys = true;
  // The bounds frameBounds() last framed: resetView() frames them again when there is no scene to
  // measure.
  bool haveHome = false;
  double home[6] = {0, 0, 0, 0, 0, 0};

  // cinematic track config (mirrored to state "track.*")
  std::string trackTarget;
  double trackBack = 55.0, trackHeight = 40.0, trackLookAhead = 0.0, trackLookUp = 3.0;
  double trackPosTau = 0.15, trackVelTau = 0.40, trackCamTau = 0.55, trackMinSpeed = 0.05;

  // Fly's spectator movement (spectatorStep): the rates, per second (state
  // "settings.fly_accelerate" and "settings.fly_friction"), and the eye's velocity, carried from
  // frame to frame.
  double flyAccelerate = 10.0, flyFriction = 6.0;
  Vec3 flyVel{0, 0, 0};

  // runtime (not state)
  std::set<std::string> held;
  // The keys that went down, and that came up, since the last update(), by canonical name: a key
  // tapped between two frames still moves the eye (key_value).
  std::set<std::string> pressedEdge, releasedEdge;
  bool dragging = false;
  bool secondaryDragging = false; // the right button's drag: it turns the view
  // Click detection (notePointerDown/Up, takeClick).
  bool pointerDown = false;
  int pressX = 0, pressY = 0;
  bool clickPending = false;
  int clickX = 0, clickY = 0;
  bool panning = false; // middle-button drag, or primary drag on touch
  bool primaryDragPans = false;
  bool primaryDragSteers = false; // setPrimaryDragSteers
  // A steering drag (primaryDragSteers): the primary button is down, whether the pointer has gone
  // further than a click's slop from the press, and where it is.
  bool steering = false, steerMoved = false;
  int steerX = 0, steerY = 0;
  bool captureApplied = false;           // what the window / the browser was last told (capture)
  bool browserLock = false;              // the browser was asked for its pointer lock (ever)
  std::string lockKeySent = "-";         // the page's lock key, last sent ("-": none yet)
  std::vector<float> uiRegions;          // setUiRegions: x0 y0 x1 y1 each, top-left origin
  bool uiRegionsSent = false;            // the page has the latest uiRegions
  int armedSent = -1;                    // what the page was last told of `armed` (-1: nothing)
  double lockRemX = 0.0, lockRemY = 0.0; // the pointer lock's fractions of a pixel, carried
  double poseMirrorAccum = 0.0;
  // Map-mode fit: the rect frameMap() was asked to show, the aspect it was last
  // fitted at, and whether the user has since zoomed (which ends auto-fitting).
  double mapFitHalfW = 0.0, mapFitHalfH = 0.0, mapFitAspect = 0.0;
  bool mapFitUserZoomed = false;
  // The same for Slice (frameSlice), and the wheel's anchor there (mouseWheelAt): the world point
  // under the pointer, and its offset from the view's centre along the view's right and up in
  // units of the parallel scale, held while the zoom glides so the point stays under the pointer.
  double sliceFitHalfW = 0.0, sliceFitHalfH = 0.0, sliceFitAspect = 0.0;
  bool sliceFitUserZoomed = false;
  bool sliceAnchored = false;
  Vec3 sliceAnchor{0, 0, 0};
  double sliceAnchorU = 0.0, sliceAnchorV = 0.0;
  bool mapProjection = false; // applyToCamera() turned parallel projection on (Map or Slice)
  std::atomic<bool> selfWrite{false};
  // The thread that built this, so connected it to its state path: the render thread. Every
  // state change must reach handleStateChanged there (debug-asserted; STATE_EXEC_THREADED.md
  // 4.8: a document group pumped on a worker would run it on the worker).
  std::thread::id renderThread = std::this_thread::get_id();
  // track smoothing state (harvested from ChaseCamera)
  Vec3 trackP, trackPrev, trackV, trackHead, trackEye, trackFocal;
  bool havP = false, havPrev = false, haveV = false, haveHead = false, haveEye = false;
  // Phase A: pushed target (sim stream), per-viewport lens, asymmetric widen.
  Vec3 fedTarget;             // used when trackFed (a pushed position, not a node)
  bool trackFed = false;      // true => use fedTarget, ignore the scene node
  double fieldOfView = 0.0;   // 0 = leave VTK default untouched; >0 applied (non-Map)
  double trackWidenTau = 0.0; // 0 = symmetric follow (bit-identical to before)
  bool orthographic = false;  // settings.orthographic: parallel projection in Orbit, Fly, Track
  bool orthoProjection = false;         // applyToCamera() turned parallel projection on for it
  double clipNear = 0.0, clipFar = 0.0; // settings.clip_near/far: a fixed range (0, 0: fitted)
  bool fixedClip() const { return clipNear > 0.0 && clipFar > clipNear; }

  vtkCamera *camera = nullptr;
  vtkRenderer *renderer = nullptr;
  vtkRenderWindow *window = nullptr;
  vtkRenderWindowInteractor *interactor = nullptr;
  SceneGraph *scene = nullptr;
  vtkSmartPointer<CvcCameraInteractorStyle> style;
  CameraController *inputTarget = nullptr; // setInputTarget: the style feeds it instead

  // What applyToCamera() last put on the camera, and everything its clipping
  // range was derived from. update() re-applies only when one of them moved; see
  // applyNeeded(). `valid` is false until the first apply.
  struct Applied {
    bool valid = false;
    double eye[3] = {0, 0, 0}, focal[3] = {0, 0, 0}, up[3] = {0, 0, 0};
    double fieldOfView = 0.0;
    double mapScale = 0.0;
    double sliceScale = 0.0;
    bool orthographic = false;
    double clipNear = 0.0, clipFar = 0.0;
    Mode mode = Mode::Orbit;
    vtkCamera *camera = nullptr;
    vtkRenderer *renderer = nullptr;
    SceneGraph *scene = nullptr;
    vtkMTimeType cameraMTime = 0; // read AFTER the clipping-range reset
    vtkMTimeType propsMTime = 0;  // the renderer's view-prop list
    std::uint64_t content = 0;    // SceneGraph::contentVersion()
  } applied;

  // The values syncPoseToState() last wrote, so the throttled mirror in update()
  // can skip 17 state writes (each a path lookup) when nothing moved.
  static constexpr int kMirrored = 21;
  bool mirrorValid = false;
  double mirror[kMirrored] = {};

  Basis basis() const { return basisFromUp(up); }
  // Map and Slice: parallel projection, no rotation.
  bool parallel() const { return mode == Mode::Map || mode == Mode::Slice; }
  // `k` is a binding: VTK's keysym ("space", "Shift_L") or SDL's name ("Space", "Left Shift"),
  // which the Keys window writes. `held` holds canonical names.
  bool held_has(const std::string &k) const {
    return !k.empty() && held.count(cvc::ariadne::canonical_key(k)) > 0;
  }
  // How much a movement key (a binding, and an arrow key beside it, or none) counts over the time
  // since the last update(), as Quake samples its buttons: held throughout, or pressed and still
  // held, 1; pressed and let go again, 0.25; let go and pressed again, 0.75; up, 0.
  double key_value(const std::string &binding, const char *arrow) const {
    const auto in = [&](const std::set<std::string> &set) {
      return (!binding.empty() && set.count(cvc::ariadne::canonical_key(binding)) > 0) ||
             (arrow && set.count(cvc::ariadne::canonical_key(arrow)) > 0);
    };
    const bool down = in(held), pressed = in(pressedEdge), released = in(releasedEdge);
    if (down)
      return pressed && released ? 0.75 : 1.0;
    return pressed && released ? 0.25 : 0.0;
  }
  // The same as the keys stand now.
  double key_now(const std::string &binding, const char *arrow) const {
    return held_has(binding) || (arrow && held_has(arrow)) ? 1.0 : 0.0;
  }
  // Whether Fly's movement has anything to do: a movement key held or tapped, or the eye still
  // gliding.
  bool spectatorBusy() const {
    return !held.empty() || !pressedEdge.empty() || length(flyVel) > 0.0;
  }
  // Fly's movement over `dtSeconds`, its eye looking along (yawDeg, pitchDeg): how far it goes. A
  // Quake spectator's (spectatorStep): forward and back along the look, pitch included; left and
  // right across it, level; up and down along the world's up. Each key adds its speed (the move
  // speed, times sprint's multiplier while held) along its axis, unnormalised, so a diagonal is
  // faster until the cap. The frame's time goes in steps of at most 1/kFlyTickHz s, the first
  // taking the keys' values over the frame (key_value: a tap counts), the rest the keys as they
  // are now.
  Vec3 spectatorMove(double yawDeg, double pitchDeg, double dtSeconds) {
    const double dt = std::clamp(dtSeconds, 0.0, 1.0); // a host caps a frame at less
    if (dt <= 0.0)
      return {0, 0, 0};
    const double key = moveSpeed * (held_has(kSprint) ? sprintMultiplier : 1.0);
    const double cap = kFlyCapOfKey * key;
    const double stop = kFlyStopOfKey * moveSpeed, rest = kFlyRestOfKey * moveSpeed;
    const Basis b = basis();
    const Vec3 ahead = forwardVec(b, yawDeg, pitchDeg), right = rightVec(b, yawDeg);
    const int steps = std::max(1, static_cast<int>(std::ceil(dt * kFlyTickHz - 1e-9)));
    const double h = dt / steps;
    Vec3 moved{0, 0, 0};
    for (int i = 0; i < steps; ++i) {
      const auto value = [&](const std::string &binding, const char *arrow) {
        return i == 0 ? key_value(binding, arrow) : key_now(binding, arrow);
      };
      const double f = value(kForward, "Up") - value(kBackward, "Down");
      const double r = value(kRight, "Right") - value(kLeft, "Left");
      const double u = value(kUp, nullptr) - value(kDown, nullptr);
      const Vec3 wish = (ahead * f + right * r + b.up * u) * key;
      moved = moved + spectatorStep(flyVel, wish, cap, stop, rest, flyAccelerate, flyFriction, h);
    }
    return moved;
  }
};

std::string CameraController::viewerStatePath(const std::string &scenePrefix,
                                              const std::string &viewerName) {
  return scenePrefix + ".viewers." + viewerName + ".camera";
}

CameraController::CameraController(cvc::app &ctx, const std::string &statePath)
    : cvc::state_object<CameraController>(ctx, statePath), m_impl(std::make_unique<Impl>()) {
  // Synchronous reactions on the calling thread; no thread-per-change floods,
  // no teardown races. Drive the camera from the render thread.
  this->setInstanceThreading(false);
  seedState();
}

CameraController::CameraController(SceneRenderer &viewer)
    : CameraController(viewer.scene().appContext(),
                       viewerStatePath(viewer.scene().getStatePrefix(), viewer.name())) {
  setScene(&viewer.scene());
  setRenderer(viewer.renderer());
  if (viewer.renderer())
    setCamera(viewer.renderer()->GetActiveCamera());
  setRenderWindow(viewer.renderWindow());
  if (viewer.renderWindow())
    attach(viewer.renderWindow()->GetInteractor());
}

CameraController::~CameraController() { detach(); }

// ---- wiring ----
void CameraController::setCamera(vtkCamera *camera) { m_impl->camera = camera; }
void CameraController::setRenderer(vtkRenderer *renderer) { m_impl->renderer = renderer; }
void CameraController::setRenderWindow(vtkRenderWindow *window) { m_impl->window = window; }

void CameraController::attach(vtkRenderWindowInteractor *interactor) {
  m_impl->interactor = interactor;
  if (!interactor)
    return;
  if (!m_impl->renderer && interactor->GetRenderWindow())
    if (auto *rens = interactor->GetRenderWindow()->GetRenderers())
      m_impl->renderer = rens->GetFirstRenderer();
  if (!m_impl->window)
    m_impl->window = interactor->GetRenderWindow();
  if (!m_impl->camera && m_impl->renderer)
    m_impl->camera = m_impl->renderer->GetActiveCamera();
  m_impl->style = vtkSmartPointer<CvcCameraInteractorStyle>::New();
  m_impl->style->setController(m_impl->inputTarget ? m_impl->inputTarget : this);
  if (m_impl->renderer)
    m_impl->style->SetDefaultRenderer(m_impl->renderer);
  interactor->SetInteractorStyle(m_impl->style);
}

void CameraController::detach() {
  if (m_impl->interactor && m_impl->style &&
      m_impl->interactor->GetInteractorStyle() == m_impl->style.Get())
    m_impl->interactor->SetInteractorStyle(nullptr);
  m_impl->style = nullptr;
  m_impl->interactor = nullptr;
}

void CameraController::setInputTarget(CameraController *target) {
  if (target == this)
    target = nullptr;
  if (target == m_impl->inputTarget)
    return;
  // What the one handing over was doing ends with it: a drag, a turn, a pan, a held key.
  CameraController &from = m_impl->inputTarget ? *m_impl->inputTarget : *this;
  from.cancelPointer();
  from.endSecondaryDrag();
  from.endPan();
  from.releaseHeldKeys();
  m_impl->inputTarget = target;
  if (m_impl->style)
    m_impl->style->setController(target ? target : this);
}

CameraController *CameraController::inputTarget() const { return m_impl->inputTarget; }

// ---- state seeding / sync ----
void CameraController::seedState() {
  cvc::state_init_scope<CameraController> guard(*this); // suppress change signals
  Impl &s = *m_impl;
  getState("mode").value(static_cast<int>(s.mode));
  getState("up.x").value(s.up.x);
  getState("up.y").value(s.up.y);
  getState("up.z").value(s.up.z);
  getState("orbit.center.x").value(s.orbitCenter.x);
  getState("orbit.center.y").value(s.orbitCenter.y);
  getState("orbit.center.z").value(s.orbitCenter.z);
  getState("orbit.distance").value(s.orbitDistance);
  getState("orbit.azimuth").value(s.orbitAzimuth);
  getState("orbit.elevation").value(s.orbitElevation);
  getState("orbit.min_elevation").value(s.minElevation);
  getState("orbit.max_elevation").value(s.maxElevation);
  getState("orbit.floor.on").value(s.floorOn ? 1 : 0);
  getState("orbit.floor.height").value(s.floorHeight);
  getState("orbit.floor.clearance").value(s.floorClearance);
  getState("fly.position.x").value(s.flyPos.x);
  getState("fly.position.y").value(s.flyPos.y);
  getState("fly.position.z").value(s.flyPos.z);
  getState("fly.yaw").value(s.flyYaw);
  getState("fly.pitch").value(s.flyPitch);
  getState("map.center.x").value(s.mapCenterX);
  getState("map.center.y").value(s.mapCenterY);
  getState("map.scale").value(s.mapScale);
  getState("slice.axis").value(std::string(sliceAxisName(s.sliceAxis)));
  getState("slice.center.x").value(s.sliceCenter.x);
  getState("slice.center.y").value(s.sliceCenter.y);
  getState("slice.center.z").value(s.sliceCenter.z);
  getState("slice.scale").value(s.sliceScale);
  getState("settings.move_speed").value(s.moveSpeed);
  getState("settings.sprint_multiplier").value(s.sprintMultiplier);
  getState("settings.mouse_sensitivity").value(s.sensitivity);
  getState("settings.invert_pitch").value(s.invertPitch ? 1 : 0);
  getState("settings.invert_yaw").value(s.invertYaw ? 1 : 0);
  getState("settings.pointer_capture").value(s.pointerCapture ? 1 : 0);
  getState("settings.mouse_look").value(s.mouseLook ? 1 : 0);
  getState("settings.mouse_look_orbits").value(s.lookOrbits ? 1 : 0);
  getState("settings.primary_drag_pans").value(s.primaryDragPans ? 1 : 0);
  getState("settings.primary_drag_steers").value(s.primaryDragSteers ? 1 : 0);
  getState("settings.pose_mirror_hz").value(s.poseMirrorHz);
  getState("settings.zoom_tau").value(s.zoomTau);
  getState("settings.zoom_step").value(s.zoomStep);
  getState("settings.orbit_keys").value(s.orbitKeys ? 1 : 0);
  getState("keys.forward").value(s.kForward);
  getState("keys.backward").value(s.kBackward);
  getState("keys.strafe_left").value(s.kLeft);
  getState("keys.strafe_right").value(s.kRight);
  getState("keys.up").value(s.kUp);
  getState("keys.down").value(s.kDown);
  getState("keys.toggle_mode").value(s.kToggle);
  getState("keys.sprint").value(s.kSprint);
  getState("keys.release_pointer").value(s.kRelease);
  getState("keys.home").value(s.kHome);
  getState("home").value(std::string());
  getState("track.target").value(s.trackTarget);
  getState("track.back").value(s.trackBack);
  getState("track.height").value(s.trackHeight);
  getState("track.look_ahead").value(s.trackLookAhead);
  getState("track.look_up").value(s.trackLookUp);
  getState("track.pos_tau").value(s.trackPosTau);
  getState("track.vel_tau").value(s.trackVelTau);
  getState("track.cam_tau").value(s.trackCamTau);
  getState("track.min_speed").value(s.trackMinSpeed);
  getState("settings.field_of_view").value(s.fieldOfView);
  getState("settings.orthographic").value(s.orthographic ? 1 : 0);
  getState("settings.clip_near").value(s.clipNear);
  getState("settings.clip_far").value(s.clipFar);
  getState("track.widen_tau").value(s.trackWidenTau);
  getState("settings.fly_accelerate").value(s.flyAccelerate);
  getState("settings.fly_friction").value(s.flyFriction);
}

void CameraController::readAllFromState() {
  Impl &s = *m_impl;
  auto d = [&](const char *k, double def) {
    try {
      return getState(k).value<double>();
    } catch (...) {
      return def;
    }
  };
  auto i = [&](const char *k, int def) {
    try {
      return getState(k).value<int>();
    } catch (...) {
      return def;
    }
  };
  auto str = [&](const char *k, const std::string &def) {
    std::string v = getState(k).value();
    return v.empty() ? def : v;
  };
  // A pose key (one syncPoseToState mirrors, its index there) is taken from state only when someone
  // else wrote it: its value there differs from the one this controller last put there. Otherwise
  // the live value stays. State holds the pose only as of the last mirror (poseMirrorHz, 15 a
  // second), so reading it all back on any outside write -- a settings slider, a key binding, the
  // Controls window -- put the camera back where it was up to a mirror period ago: in Fly at speed,
  // a snap back along its path.
  auto pose = [&](const char *k, int idx, double live) {
    const double v = d(k, live);
    if (s.mirrorValid && std::abs(v - s.mirror[idx]) <= 1e-9 * std::max(1.0, std::abs(v)))
      return live;
    return v;
  };
  switch (i("mode", static_cast<int>(s.mode))) {
  case 1:
    s.mode = Mode::Fly;
    break;
  case 2:
    s.mode = Mode::Track;
    break;
  case 3:
    s.mode = Mode::Map; // not Orbit: an outside write (a settings slider) must not leave the map
    break;
  case 4:
    s.mode = Mode::Slice; // as Map
    break;
  default:
    s.mode = Mode::Orbit;
  }
  s.up = {d("up.x", s.up.x), d("up.y", s.up.y), d("up.z", s.up.z)};
  s.orbitCenter = {d("orbit.center.x", s.orbitCenter.x), d("orbit.center.y", s.orbitCenter.y),
                   d("orbit.center.z", s.orbitCenter.z)};
  s.orbitDistance = pose("orbit.distance", 2, s.orbitDistance);
  s.orbitAzimuth = pose("orbit.azimuth", 0, s.orbitAzimuth);
  s.orbitElevation = pose("orbit.elevation", 1, s.orbitElevation);
  s.minElevation = d("orbit.min_elevation", s.minElevation);
  s.maxElevation = d("orbit.max_elevation", s.maxElevation);
  s.floorOn = i("orbit.floor.on", s.floorOn ? 1 : 0) != 0;
  s.floorHeight = d("orbit.floor.height", s.floorHeight);
  s.floorClearance = d("orbit.floor.clearance", s.floorClearance);
  s.flyPos = {pose("fly.position.x", 3, s.flyPos.x), pose("fly.position.y", 4, s.flyPos.y),
              pose("fly.position.z", 5, s.flyPos.z)};
  s.flyYaw = pose("fly.yaw", 6, s.flyYaw);
  s.flyPitch = pose("fly.pitch", 7, s.flyPitch);
  s.mapCenterX = pose("map.center.x", 14, s.mapCenterX);
  s.mapCenterY = pose("map.center.y", 15, s.mapCenterY);
  s.mapScale = std::max(kMinMapScale, pose("map.scale", 16, s.mapScale));
  s.sliceAxis = sliceAxisOf(str("slice.axis", sliceAxisName(s.sliceAxis)), s.sliceAxis);
  s.sliceCenter = {pose("slice.center.x", 17, s.sliceCenter.x),
                   pose("slice.center.y", 18, s.sliceCenter.y),
                   pose("slice.center.z", 19, s.sliceCenter.z)};
  s.sliceScale = std::max(kMinMapScale, pose("slice.scale", 20, s.sliceScale));
  s.moveSpeed = d("settings.move_speed", s.moveSpeed);
  s.sprintMultiplier = d("settings.sprint_multiplier", s.sprintMultiplier);
  s.sensitivity = d("settings.mouse_sensitivity", s.sensitivity);
  s.invertPitch = i("settings.invert_pitch", s.invertPitch ? 1 : 0) != 0;
  s.invertYaw = i("settings.invert_yaw", s.invertYaw ? 1 : 0) != 0;
  s.pointerCapture = i("settings.pointer_capture", s.pointerCapture ? 1 : 0) != 0;
  s.mouseLook = i("settings.mouse_look", s.mouseLook ? 1 : 0) != 0;
  s.lookOrbits = i("settings.mouse_look_orbits", s.lookOrbits ? 1 : 0) != 0;
  s.primaryDragPans = i("settings.primary_drag_pans", s.primaryDragPans ? 1 : 0) != 0;
  s.primaryDragSteers = i("settings.primary_drag_steers", s.primaryDragSteers ? 1 : 0) != 0;
  s.poseMirrorHz = d("settings.pose_mirror_hz", s.poseMirrorHz);
  s.zoomTau = std::max(0.0, d("settings.zoom_tau", s.zoomTau));
  s.zoomStep = zoomStepWithin(d("settings.zoom_step", s.zoomStep), s.zoomStep);
  s.orbitKeys = i("settings.orbit_keys", s.orbitKeys ? 1 : 0) != 0;
  s.kForward = str("keys.forward", s.kForward);
  s.kBackward = str("keys.backward", s.kBackward);
  s.kLeft = str("keys.strafe_left", s.kLeft);
  s.kRight = str("keys.strafe_right", s.kRight);
  s.kUp = str("keys.up", s.kUp);
  s.kDown = str("keys.down", s.kDown);
  s.kToggle = str("keys.toggle_mode", s.kToggle);
  s.kSprint = str("keys.sprint", s.kSprint);
  s.kRelease = str("keys.release_pointer", s.kRelease);
  s.kHome = str("keys.home", s.kHome);
  s.trackTarget = str("track.target", s.trackTarget);
  s.trackBack = d("track.back", s.trackBack);
  s.trackHeight = d("track.height", s.trackHeight);
  s.trackLookAhead = d("track.look_ahead", s.trackLookAhead);
  s.trackLookUp = d("track.look_up", s.trackLookUp);
  s.trackPosTau = d("track.pos_tau", s.trackPosTau);
  s.trackVelTau = d("track.vel_tau", s.trackVelTau);
  s.trackCamTau = d("track.cam_tau", s.trackCamTau);
  s.trackMinSpeed = d("track.min_speed", s.trackMinSpeed);
  s.fieldOfView = d("settings.field_of_view", s.fieldOfView);
  s.orthographic = i("settings.orthographic", s.orthographic ? 1 : 0) != 0;
  s.clipNear = d("settings.clip_near", s.clipNear);
  s.clipFar = d("settings.clip_far", s.clipFar);
  s.trackWidenTau = d("track.widen_tau", s.trackWidenTau);
  s.flyAccelerate = std::max(0.0, d("settings.fly_accelerate", s.flyAccelerate));
  s.flyFriction = std::max(0.0, d("settings.fly_friction", s.flyFriction));
}

void CameraController::syncConfigToState() {
  Impl &s = *m_impl;
  s.selfWrite = true;
  getState("mode").value(static_cast<int>(s.mode));
  getState("slice.axis").value(std::string(sliceAxisName(s.sliceAxis)));
  getState("up.x").value(s.up.x);
  getState("up.y").value(s.up.y);
  getState("up.z").value(s.up.z);
  getState("orbit.center.x").value(s.orbitCenter.x);
  getState("orbit.center.y").value(s.orbitCenter.y);
  getState("orbit.center.z").value(s.orbitCenter.z);
  getState("orbit.distance").value(s.orbitDistance);
  s.mirror[2] = s.orbitDistance; // the mirrored distance is this one now (readAllFromState)
  getState("orbit.min_elevation").value(s.minElevation);
  getState("orbit.max_elevation").value(s.maxElevation);
  getState("orbit.floor.on").value(s.floorOn ? 1 : 0);
  getState("orbit.floor.height").value(s.floorHeight);
  getState("orbit.floor.clearance").value(s.floorClearance);
  getState("settings.move_speed").value(s.moveSpeed);
  getState("settings.sprint_multiplier").value(s.sprintMultiplier);
  getState("settings.mouse_sensitivity").value(s.sensitivity);
  getState("settings.invert_pitch").value(s.invertPitch ? 1 : 0);
  getState("settings.invert_yaw").value(s.invertYaw ? 1 : 0);
  getState("settings.pointer_capture").value(s.pointerCapture ? 1 : 0);
  getState("settings.mouse_look").value(s.mouseLook ? 1 : 0);
  getState("settings.mouse_look_orbits").value(s.lookOrbits ? 1 : 0);
  getState("settings.primary_drag_pans").value(s.primaryDragPans ? 1 : 0);
  getState("settings.primary_drag_steers").value(s.primaryDragSteers ? 1 : 0);
  getState("settings.pose_mirror_hz").value(s.poseMirrorHz);
  getState("settings.zoom_tau").value(s.zoomTau);
  getState("settings.zoom_step").value(s.zoomStep);
  getState("settings.orbit_keys").value(s.orbitKeys ? 1 : 0);
  getState("keys.forward").value(s.kForward);
  getState("keys.backward").value(s.kBackward);
  getState("keys.strafe_left").value(s.kLeft);
  getState("keys.strafe_right").value(s.kRight);
  getState("keys.up").value(s.kUp);
  getState("keys.down").value(s.kDown);
  getState("keys.toggle_mode").value(s.kToggle);
  getState("keys.sprint").value(s.kSprint);
  getState("keys.release_pointer").value(s.kRelease);
  getState("keys.home").value(s.kHome);
  getState("track.target").value(s.trackTarget);
  getState("track.back").value(s.trackBack);
  getState("track.height").value(s.trackHeight);
  getState("track.look_ahead").value(s.trackLookAhead);
  getState("track.look_up").value(s.trackLookUp);
  getState("track.pos_tau").value(s.trackPosTau);
  getState("track.vel_tau").value(s.trackVelTau);
  getState("track.cam_tau").value(s.trackCamTau);
  getState("track.min_speed").value(s.trackMinSpeed);
  getState("settings.field_of_view").value(s.fieldOfView);
  getState("settings.orthographic").value(s.orthographic ? 1 : 0);
  getState("settings.clip_near").value(s.clipNear);
  getState("settings.clip_far").value(s.clipFar);
  getState("track.widen_tau").value(s.trackWidenTau);
  getState("settings.fly_accelerate").value(s.flyAccelerate);
  getState("settings.fly_friction").value(s.flyFriction);
  s.selfWrite = false;
}

// The values syncPoseToState() writes, in its order.
void CameraController::poseMirrorValues(double out[21]) const {
  const Impl &s = *m_impl;
  double e[3], f[3], u[3];
  getPose(e, f, u);
  const double v[] = {s.orbitAzimuth,
                      s.orbitElevation,
                      s.orbitDistance,
                      s.flyPos.x,
                      s.flyPos.y,
                      s.flyPos.z,
                      s.flyYaw,
                      s.flyPitch,
                      e[0],
                      e[1],
                      e[2],
                      f[0],
                      f[1],
                      f[2],
                      s.mapCenterX,
                      s.mapCenterY,
                      s.mapScale,
                      s.sliceCenter.x,
                      s.sliceCenter.y,
                      s.sliceCenter.z,
                      s.sliceScale};
  static_assert(sizeof(v) / sizeof(v[0]) == Impl::kMirrored, "one value per mirrored key");
  std::copy(std::begin(v), std::end(v), out);
}

void CameraController::syncPoseToState() {
  Impl &s = *m_impl;
  double v[Impl::kMirrored];
  poseMirrorValues(v);
  s.selfWrite = true;
  getState("orbit.azimuth").value(v[0]);
  getState("orbit.elevation").value(v[1]);
  getState("orbit.distance").value(v[2]);
  getState("fly.position.x").value(v[3]);
  getState("fly.position.y").value(v[4]);
  getState("fly.position.z").value(v[5]);
  getState("fly.yaw").value(v[6]);
  getState("fly.pitch").value(v[7]);
  getState("pose.eye.x").value(v[8]);
  getState("pose.eye.y").value(v[9]);
  getState("pose.eye.z").value(v[10]);
  getState("pose.focal.x").value(v[11]);
  getState("pose.focal.y").value(v[12]);
  getState("pose.focal.z").value(v[13]);
  getState("map.center.x").value(v[14]);
  getState("map.center.y").value(v[15]);
  getState("map.scale").value(v[16]);
  getState("slice.center.x").value(v[17]);
  getState("slice.center.y").value(v[18]);
  getState("slice.center.z").value(v[19]);
  getState("slice.scale").value(v[20]);
  s.selfWrite = false;
  std::copy(v, v + Impl::kMirrored, s.mirror);
  s.mirrorValid = true;
}

bool CameraController::poseMirrorStale() const {
  const Impl &s = *m_impl;
  if (!s.mirrorValid)
    return true;
  double v[Impl::kMirrored];
  poseMirrorValues(v);
  return !std::equal(v, v + Impl::kMirrored, s.mirror);
}

void CameraController::handleStateChanged(const std::string &childState) {
  assert(std::this_thread::get_id() == m_impl->renderThread &&
         "CameraController: a state change off its render thread (STATE_EXEC_THREADED.md 4.8)");
  if (m_impl->selfWrite.load())
    return; // our own write echoing back
  // A frame request: "min_x min_y min_z max_x max_y max_z" written to <camera>.frame (a scene's
  // data node, when its dataset draws: scene_realize's `frame:`) frames those bounds as
  // frameBounds does. Anything else in it is ignored.
  auto is = [&childState](const std::string &key) {
    return childState == key || (childState.size() > key.size() &&
                                 childState.compare(childState.size() - key.size() - 1,
                                                    std::string::npos, "." + key) == 0);
  };
  if (is("frame")) {
    std::istringstream in(getState("frame").value());
    double b[6];
    if (in >> b[0] >> b[1] >> b[2] >> b[3] >> b[4] >> b[5])
      frameBounds(b[0], b[1], b[2], b[3], b[4], b[5]);
    return;
  }
  // A home request: anything written to <camera>.home resets the view (a button's
  // (state-set "viewers.main.camera.home" "1")), and the key is cleared again so the next write
  // is a change too.
  if (is("home") && !is("keys.home")) { // keys.home is the key's binding, read below
    if (getState("home").value().empty())
      return;
    m_impl->selfWrite = true;
    getState("home").value(std::string());
    m_impl->selfWrite = false;
    resetView();
    return;
  }
  readAllFromState();
  applyToCamera();
}

// ---- mode / up ----
CameraController::Mode CameraController::mode() const { return m_impl->mode; }

// Reset the cinematic smoothing so Track eases in from the current view.
void CameraController::resetTrack() {
  Impl &s = *m_impl;
  s.havP = s.havPrev = s.haveV = s.haveHead = false;
  if (s.parallel()) {
    // The map camera looks straight down, a line of sight no chase view (world up
    // as its view-up) can start from: ease in from the orbit view instead.
    s.trackFocal = s.orbitCenter;
    s.trackEye =
        s.orbitCenter + orbitOffset(s.basis(), s.orbitAzimuth, s.orbitElevation, s.orbitDistance);
    s.haveEye = true;
  } else if (s.camera) {
    double e[3], f[3];
    s.camera->GetPosition(e);
    s.camera->GetFocalPoint(f);
    s.trackEye = {e[0], e[1], e[2]};
    s.trackFocal = {f[0], f[1], f[2]};
    s.haveEye = true;
  } else {
    s.haveEye = false;
  }
}

// World position of the tracked node (its transform origin). false if unresolved.
bool CameraController::trackedWorldPos(double out[3]) {
  Impl &s = *m_impl;
  if (!s.scene || s.trackTarget.empty())
    return false;
  auto node = s.scene->getGraphics(s.trackTarget);
  if (!node)
    return false;
  auto wt = node->getWorldTransform();
  if (!wt)
    return false;
  out[0] = wt->GetElement(0, 3);
  out[1] = wt->GetElement(1, 3);
  out[2] = wt->GetElement(2, 3);
  return true;
}

void CameraController::setMode(Mode m) {
  Impl &s = *m_impl;
  if (m == s.mode)
    return;
  Basis b = s.basis();
  // Seed the interactive modes seamlessly from the live camera pose -- unless it
  // is the map's. A view straight down has no heading to carry over, so leaving
  // Map returns Orbit and Fly to their own poses, as Map keeps its own.
  if (s.camera && !s.parallel() && (m == Mode::Orbit || m == Mode::Fly)) {
    double e[3], f[3];
    s.camera->GetPosition(e);
    s.camera->GetFocalPoint(f);
    Vec3 eye{e[0], e[1], e[2]}, focal{f[0], f[1], f[2]};
    if (m == Mode::Fly) {
      s.flyPos = eye;
      dirToYawPitch(b, focal - eye, s.flyYaw, s.flyPitch);
    } else {
      s.orbitCenter = focal;
      Vec3 off = eye - focal;
      s.orbitDistance = std::max(1e-6, length(off));
      dirToYawPitch(b, off, s.orbitAzimuth, s.orbitElevation);
    }
  }
  if (m == Mode::Track)
    resetTrack();
  s.mode = m;
  s.held.clear();
  s.pressedEdge.clear();
  s.releasedEdge.clear();
  s.flyVel = {0, 0, 0}; // each mode starts at rest
  setPointerCapture(m == Mode::Fly);
  syncConfigToState();
  syncPoseToState();
  applyToCamera();
}

// Tab toggles the two interactive modes; Track is entered explicitly (it needs a
// target). From Track, Tab returns to Orbit.
void CameraController::toggleMode() {
  // Map and Slice are deliberate 2-D locks: Tab must not tumble the view out of them.
  if (m_impl->parallel())
    return;
  setMode(mode() == Mode::Orbit ? Mode::Fly : Mode::Orbit);
}

void CameraController::setScene(SceneGraph *scene) { m_impl->scene = scene; }

void CameraController::setTrackTarget(const std::string &nodeName) {
  m_impl->trackTarget = nodeName;
  if (!nodeName.empty())
    m_impl->trackFed = false; // naming a node reverts push mode to node-pull
  if (m_impl->mode == Mode::Track)
    resetTrack();
  syncConfigToState();
}
std::string CameraController::trackTarget() const { return m_impl->trackTarget; }

// ── Phase A: pushed-stream Track feed, per-viewport lens, asymmetric widen ──
void CameraController::feedTrackTarget(double x, double y, double z) {
  Impl &s = *m_impl;
  s.fedTarget = {x, y, z};
  s.trackFed = true; // Track now uses the fed position; the scene node is ignored
}
void CameraController::clearTrackFeed() { m_impl->trackFed = false; }
bool CameraController::trackFed() const { return m_impl->trackFed; }
void CameraController::resetTracking() { resetTrack(); }
void CameraController::setFieldOfView(double degrees) {
  Impl &s = *m_impl;
  s.fieldOfView = degrees > 0.0 ? std::min(179.0, std::max(1.0, degrees)) : 0.0;
  syncConfigToState();
  applyToCamera();
}
double CameraController::fieldOfView() const { return m_impl->fieldOfView; }
void CameraController::lookAt(const double eye[3], const double target[3]) {
  Impl &s = *m_impl;
  const Basis b = s.basis();
  const Vec3 e{eye[0], eye[1], eye[2]}, t{target[0], target[1], target[2]};
  s.zooming = false; // a glide would carry the distance off the one given
  s.orbitCenter = t;
  s.mapCenterX = t.x;
  s.mapCenterY = t.y;
  const Vec3 off = e - t;
  if (length(off) > 1e-9) {
    s.orbitDistance = length(off);
    dirToYawPitch(b, off, s.orbitAzimuth, s.orbitElevation);
    const double lo = std::max(-89.0, s.minElevation), hi = std::min(89.0, s.maxElevation);
    s.orbitElevation = std::max(lo, std::min(hi, s.orbitElevation));
    s.flyPos = e;
    dirToYawPitch(b, t - e, s.flyYaw, s.flyPitch);
  }
  syncConfigToState();
  syncPoseToState();
  applyToCamera();
}
void CameraController::setOrthographic(bool on) {
  m_impl->orthographic = on;
  syncConfigToState();
  applyToCamera();
}
bool CameraController::orthographic() const { return m_impl->orthographic; }
void CameraController::setClipRange(double nearDist, double farDist) {
  Impl &s = *m_impl;
  s.clipNear = std::max(0.0, nearDist);
  s.clipFar = std::max(0.0, farDist);
  syncConfigToState();
  applyToCamera();
}
bool CameraController::clipRange(double &nearDist, double &farDist) const {
  nearDist = m_impl->clipNear;
  farDist = m_impl->clipFar;
  return m_impl->fixedClip();
}
void CameraController::setWidenTau(double tau) {
  m_impl->trackWidenTau = std::max(0.0, tau);
  syncConfigToState();
}
double CameraController::widenTau() const { return m_impl->trackWidenTau; }

void CameraController::setUpAxis(double x, double y, double z) {
  m_impl->up = normalize({x, y, z});
  syncConfigToState();
  applyToCamera();
}
void CameraController::getUpAxis(double &x, double &y, double &z) const {
  x = m_impl->up.x;
  y = m_impl->up.y;
  z = m_impl->up.z;
}

// The parallel scale that fits a (2*halfWidth x 2*halfHeight) rect in the
// current viewport. VTK's parallel scale is the half-HEIGHT of the view, so
// fitting the width means dividing by the aspect ratio; taking the max of the
// two fits the whole rect (letterboxed) instead of cropping its sides.
double CameraController::mapFitScale(double halfHeight, double halfWidth) const {
  if (halfWidth <= 0.0)
    return halfHeight;
  const double aspect = viewportAspect();
  if (aspect <= 0.0)
    return halfHeight; // unknown yet: refitMapIfResized() corrects on frame 1
  return std::max(halfHeight, halfWidth / aspect);
}

// The map pose showing the (2*halfWidth x 2*halfHeight) rect centred on (cx, cy),
// kept fitted across viewport resizes (refitMapIfResized) until the user zooms.
void CameraController::fitMap(double cx, double cy, double halfHeight, double halfWidth) {
  Impl &s = *m_impl;
  s.mapCenterX = cx;
  s.mapCenterY = cy;
  s.mapFitHalfH = halfHeight;
  s.mapFitHalfW = halfWidth;
  s.mapFitUserZoomed = false;
  s.mapScale = std::max(kMinMapScale, mapFitScale(halfHeight, halfWidth));
  s.mapFitAspect = viewportAspect();
}

void CameraController::frameMap(double cx, double cy, double halfHeight, double halfWidth) {
  Impl &s = *m_impl;
  s.mode = Mode::Map;
  s.held.clear();
  setPointerCapture(false);
  fitMap(cx, cy, halfHeight, halfWidth);
  syncConfigToState();
  syncPoseToState();
  applyToCamera();
}

// The slice pose showing the box's face seen down the slice axis, centred on the box, kept fitted
// across viewport resizes (refitSliceIfResized) until the user zooms. The eye stands back along
// the axis past the box.
void CameraController::fitSlice(const double b[6]) {
  Impl &s = *m_impl;
  Vec3 right, up, toEye;
  sliceBasis(s.sliceAxis, right, up, toEye);
  const Vec3 lo{b[0], b[2], b[4]}, hi{b[1], b[3], b[5]};
  const Vec3 ext = hi - lo;
  const double diag = std::max(length(ext), 1e-6);
  s.sliceCenter = (lo + hi) * 0.5;
  // Half the box's extent along the view's right and up, with a floor so a flat box frames.
  const double halfW = std::max(0.5 * std::fabs(dot(ext, right)), 0.05 * diag);
  const double halfH = std::max(0.5 * std::fabs(dot(ext, up)), 0.05 * diag);
  s.sliceFitHalfW = halfW;
  s.sliceFitHalfH = halfH;
  s.sliceFitUserZoomed = false;
  s.sliceAnchored = false;
  s.sliceScale = std::max(kMinMapScale, mapFitScale(halfH, halfW));
  s.sliceFitAspect = viewportAspect();
  s.sliceDepth = std::fabs(dot(ext, toEye)) + 2.0 * diag + 1.0;
}

void CameraController::frameSlice(double minX, double minY, double minZ, double maxX, double maxY,
                                  double maxZ) {
  Impl &s = *m_impl;
  s.mode = Mode::Slice;
  s.held.clear();
  s.zooming = false;
  setPointerCapture(false);
  const double b[6] = {minX, maxX, minY, maxY, minZ, maxZ};
  fitSlice(b);
  syncConfigToState();
  syncPoseToState();
  applyToCamera();
}

void CameraController::setSliceAxis(int axis) {
  Impl &s = *m_impl;
  axis = std::max(0, std::min(2, axis));
  if (axis == s.sliceAxis)
    return;
  s.sliceAxis = axis;
  s.sliceAnchored = false;
  syncConfigToState();
  syncPoseToState();
  applyToCamera();
}
int CameraController::sliceAxis() const { return m_impl->sliceAxis; }

void CameraController::refitSliceIfResized() {
  Impl &s = *m_impl;
  if (s.mode != Mode::Slice || s.sliceFitHalfW <= 0.0 || s.sliceFitUserZoomed)
    return;
  const double aspect = viewportAspect();
  if (aspect <= 0.0 || std::abs(aspect - s.sliceFitAspect) < 1e-4)
    return;
  s.sliceFitAspect = aspect;
  s.sliceScale = std::max(kMinMapScale, mapFitScale(s.sliceFitHalfH, s.sliceFitHalfW));
  syncPoseToState();
}

double CameraController::viewportAspect() const {
  const Impl &s = *m_impl;
  if (!s.renderer)
    return 0.0;
  // Prefer the RENDERER (viewport) size so a PiP inset fits to its OWN aspect,
  // not the whole window's. A renderer only reports a real size once it has
  // rendered, so fall back to the window until then; refitMapIfResized() corrects
  // the transient first-frame case.
  const int *sz = s.renderer->GetSize();
  if (!sz || sz[0] <= 0 || sz[1] <= 0) {
    if (vtkRenderWindow *w = s.renderer->GetRenderWindow())
      sz = w->GetSize();
  }
  if (!sz || sz[0] <= 0 || sz[1] <= 0)
    return 0.0;
  return static_cast<double>(sz[0]) / static_cast<double>(sz[1]);
}

// Re-fit after the viewport changes shape — a phone rotating, entering
// fullscreen, or any window resize. Without this the map crops the moment the
// aspect narrows. Once the user zooms, the framing is theirs and we stop.
void CameraController::refitMapIfResized() {
  Impl &s = *m_impl;
  if (s.mode != Mode::Map || s.mapFitHalfW <= 0.0 || s.mapFitUserZoomed)
    return;
  const double aspect = viewportAspect();
  if (aspect <= 0.0 || std::abs(aspect - s.mapFitAspect) < 1e-4)
    return;
  s.mapFitAspect = aspect;
  s.mapScale = std::max(kMinMapScale, mapFitScale(s.mapFitHalfH, s.mapFitHalfW));
  syncPoseToState(); // update() applies it: applyNeeded() sees the new scale
}

void CameraController::setOrbitCenter(double x, double y, double z) {
  m_impl->orbitCenter = {x, y, z};
  syncConfigToState();
  applyToCamera();
}

void CameraController::frameBounds(double minX, double minY, double minZ, double maxX, double maxY,
                                   double maxZ) {
  Impl &s = *m_impl;
  const double box[6] = {minX, minY, minZ, maxX, maxY, maxZ};
  std::copy(box, box + 6, s.home);
  s.haveHome = true;
  Vec3 lo{minX, minY, minZ}, hi{maxX, maxY, maxZ};
  s.orbitCenter = (lo + hi) * 0.5;
  double diag = length(hi - lo);
  if (diag < 1e-9)
    diag = 1.0;
  s.orbitDistance = diag * 1.1;
  s.orbitAzimuth = -60.0;
  s.orbitElevation = 30.0;
  // Fly's key speed: an eighth of the diagonal a second for a small scene, and at most a Quake
  // spectator's (kFlyDefaultSpeed, metres a second): an eighth of terrain_lab's 1.7 km diagonal
  // was 212 m/s, so a tap of a key leapt the eye tens of metres. Sprint and the wheel (in Fly) go
  // faster.
  s.moveSpeed = std::min(diag / 8.0, kFlyDefaultSpeed);
  s.flyVel = {0, 0, 0};
  Basis b = s.basis();
  s.flyPos = s.orbitCenter + orbitOffset(b, s.orbitAzimuth, s.orbitElevation, s.orbitDistance);
  dirToYawPitch(b, s.orbitCenter - s.flyPos, s.flyYaw, s.flyPitch);
  // ...and the map: the box's footprint from straight above, with the same slack
  // (and a floor, so a flat sliver of a box still frames).
  fitMap(s.orbitCenter.x, s.orbitCenter.y, std::max(0.55 * (maxY - minY), 0.05 * diag),
         std::max(0.55 * (maxX - minX), 0.05 * diag));
  // ...and the slice: the box's face down the slice axis.
  const double sb[6] = {minX, maxX, minY, maxY, minZ, maxZ};
  fitSlice(sb);
  syncConfigToState();
  syncPoseToState();
  applyToCamera();
}

void CameraController::resetView() {
  Impl &s = *m_impl;
  double b[6];
  bool have = false;
  if (s.scene) { // what the scene holds now: a world regenerated larger is framed whole
    const cvc::bounding_box bb = s.scene->computeGraphicsBounds();
    if (!bb.isNull()) {
      const double v[6] = {bb.minx, bb.miny, bb.minz, bb.maxx, bb.maxy, bb.maxz};
      std::copy(v, v + 6, b);
      have = true;
    }
  }
  if (!have && s.haveHome) {
    std::copy(s.home, s.home + 6, b);
    have = true;
  }
  if (!have)
    return;
  s.zooming = false;
  if (s.mode == Mode::Fly || s.mode == Mode::Track)
    setMode(Mode::Orbit); // the opening view is an orbit; lets a captured pointer go
  s.mapFitUserZoomed = false;
  frameBounds(b[0], b[1], b[2], b[3], b[4], b[5]);
}

void CameraController::setOrbitKeys(bool on) {
  m_impl->orbitKeys = on;
  syncConfigToState();
}
bool CameraController::orbitKeys() const { return m_impl->orbitKeys; }

// ---- per-frame ----
void CameraController::update(double dtSeconds) {
  Impl &s = *m_impl;
  refitMapIfResized(); // cheap: only does work when the viewport changed shape
  refitSliceIfResized();
  // Pointer capture: the browser's motion and its end of the lock; then the pointer let go when
  // mouse look was turned off (a settings write), and the window told what state now says.
  pollPointerLock();
  if (s.pointerCapture && s.mode == Mode::Orbit && !s.mouseLook) {
    s.pointerCapture = false;
    syncConfigToState();
  }
  applyPointerCapture();
  // The movement keys: the bindings, and the arrow keys beside them (forward, back, left, right).
  const double fwd = ((s.held_has(s.kForward) || s.held_has("Up")) ? 1 : 0) -
                     ((s.held_has(s.kBackward) || s.held_has("Down")) ? 1 : 0);
  const double strafe = ((s.held_has(s.kRight) || s.held_has("Right")) ? 1 : 0) -
                        ((s.held_has(s.kLeft) || s.held_has("Left")) ? 1 : 0);
  const double rise = (s.held_has(s.kUp) ? 1 : 0) - (s.held_has(s.kDown) ? 1 : 0);
  const bool firstPerson = s.mode == Mode::Orbit && s.orbitKeys && firstPersonLook();
  if (s.mode != Mode::Fly && !firstPerson)
    s.flyVel = {0, 0, 0}; // the glide is Fly's and first person's: none waits to resume later
  if (firstPerson && s.spectatorBusy()) {
    // Mouse look, first person: the eye moves as Fly's does (spectatorMove). The orbit centre
    // moves with the eye, so the view only translates.
    const Vec3 moved = s.spectatorMove(s.orbitAzimuth + 180.0, -s.orbitElevation, dtSeconds);
    if (length(moved) > 0.0) {
      s.zooming = false; // the keys take the zoom from a wheel glide
      s.orbitCenter = s.orbitCenter + moved;
      applyToCamera();
      syncConfigToState(); // as a pan by the mouse: a later state write must not put it back
    }
  } else if ((s.mode == Mode::Orbit || s.parallel()) && s.orbitKeys &&
             (fwd != 0 || strafe != 0 || rise != 0)) {
    // Orbit and Map: forward / back / left / right slide the view across the ground, at a rate
    // that is the same share of the view whatever the zoom (the orbit distance, or the map's
    // height, a second: kKeyPanPerS of it); up / down (Space / Ctrl) zoom out / in, by
    // e^kKeyZoomPerS a second. Sprint is faster at both.
    constexpr double kKeyPanPerS = 0.6, kKeyZoomPerS = 1.2;
    const double dt = std::max(0.0, dtSeconds) * (s.held_has(s.kSprint) ? s.sprintMultiplier : 1.0);
    s.zooming = false; // the keys take the zoom from a wheel glide
    const Basis b = s.basis();
    if (s.mode == Mode::Orbit) {
      // The ground's forward is the way the eye looks, flattened; right is across it.
      const double a = (s.orbitAzimuth + 180.0) * kDeg2Rad;
      const Vec3 ahead = b.N * std::cos(a) + b.E * std::sin(a);
      const Vec3 right = normalize(cross(ahead, b.up));
      const double step = kKeyPanPerS * s.orbitDistance * dt;
      s.orbitCenter = s.orbitCenter + ahead * (fwd * step) + right * (strafe * step);
      s.orbitDistance = std::max(1e-4, s.orbitDistance * std::exp(rise * kKeyZoomPerS * dt));
      syncConfigToState(); // as a pan by the mouse: a later state write must not put it back
    } else if (s.mode == Mode::Slice) {
      // Forward is the view's up, right its right.
      Vec3 right, up, toEye;
      sliceBasis(s.sliceAxis, right, up, toEye);
      const double step = kKeyPanPerS * 2.0 * s.sliceScale * dt;
      s.sliceCenter = s.sliceCenter + right * (strafe * step) + up * (fwd * step);
      s.sliceScale = std::max(kMinMapScale, s.sliceScale * std::exp(rise * kKeyZoomPerS * dt));
      if (rise != 0)
        s.sliceFitUserZoomed = true;
      s.sliceAnchored = false;
      syncPoseToState();
    } else {
      // Map looks down -z with north (+y) up: forward is +y, right is +x.
      const double step = kKeyPanPerS * 2.0 * s.mapScale * dt;
      s.mapCenterX += strafe * step;
      s.mapCenterY += fwd * step;
      s.mapScale = std::max(kMinMapScale, s.mapScale * std::exp(rise * kKeyZoomPerS * dt));
      if (rise != 0)
        s.mapFitUserZoomed = true; // their framing now, as a wheel zoom
      syncPoseToState();
    }
  }
  if (s.mode == Mode::Fly) {
    if (s.spectatorBusy())
      s.flyPos = s.flyPos + s.spectatorMove(s.flyYaw, s.flyPitch, dtSeconds);
  } else if (s.mode == Mode::Track) {
    // Cinematic follow of the tracked actor (ChaseCamera math, up-axis aware).
    // Push mode (feedTrackTarget) uses the streamed position; otherwise pull the
    // tracked node's world position.
    double tp3[3];
    bool haveTarget =
        s.trackFed ? (tp3[0] = s.fedTarget.x, tp3[1] = s.fedTarget.y, tp3[2] = s.fedTarget.z, true)
                   : trackedWorldPos(tp3);
    if (haveTarget) {
      Vec3 tp{tp3[0], tp3[1], tp3[2]};
      Basis b = s.basis();
      double dtc = std::max(dtSeconds, 1e-4);
      s.trackP = s.havP ? ema(s.trackP, tp, dtc, s.trackPosTau) : tp;
      s.havP = true;
      if (s.havPrev) {
        Vec3 rawv = (s.trackP - s.trackPrev) * (1.0 / dtc);
        s.trackV = s.haveV ? ema(s.trackV, rawv, dtc, s.trackVelTau) : rawv;
        s.haveV = true;
      }
      s.trackPrev = s.trackP;
      s.havPrev = true;
      if (s.haveV) {
        Vec3 vh = s.trackV - b.up * dot(s.trackV, b.up); // horizontal velocity
        double sp = length(vh);
        if (sp >= s.trackMinSpeed) {
          s.trackHead = vh * (1.0 / sp);
          s.haveHead = true;
        }
      }
      Vec3 h = s.haveHead ? s.trackHead : b.N; // hold heading (stop-safe)
      Vec3 teye = s.trackP - h * s.trackBack + b.up * s.trackHeight;
      Vec3 tlook = s.trackP + h * s.trackLookAhead + b.up * s.trackLookUp;
      if (s.haveEye) {
        // Asymmetric easing: a slower tau while the eye falls behind (widening),
        // dot(teye - eye, heading) < 0. widen_tau == 0 uses cam_tau both ways.
        double camTau = (s.trackWidenTau > 0.0 && dot(teye - s.trackEye, h) < 0.0) ? s.trackWidenTau
                                                                                   : s.trackCamTau;
        s.trackEye = ema(s.trackEye, teye, dtc, camTau);
        s.trackFocal = ema(s.trackFocal, tlook, dtc, camTau);
      } else {
        s.trackEye = teye;
        s.trackFocal = tlook;
        s.haveEye = true;
      }
    }
  }
  // The wheel's glide: the zoom eases toward its goal in log space (each frame closes the same
  // share of the remaining ratio), and ends at the goal, or when anyone else has set the zoom
  // (or the mode has changed) since the glide last wrote it.
  if (s.zooming) {
    const bool map = s.mode == Mode::Map, slice = s.mode == Mode::Slice;
    double &v = slice ? s.sliceScale : map ? s.mapScale : s.orbitDistance;
    if (s.mode == Mode::Fly || v != s.zoomWrote || !(v > 0.0) || !(s.zoomGoal > 0.0)) {
      s.zooming = false;
    } else {
      const double a = 1.0 - std::exp(-std::max(0.0, dtSeconds) / std::max(1e-6, s.zoomTau));
      const double lv = std::log(v), lg = std::log(s.zoomGoal);
      v = std::exp(lv + (lg - lv) * a);
      if (std::fabs(lg - std::log(v)) < s.zoomEnd) {
        v = s.zoomGoal;
        s.zooming = false;
      }
      s.zoomWrote = v;
      if (slice && s.sliceAnchored)
        anchorSlice();
      if (!s.zooming) { // the glide is over: state takes the zoom it ended at
        s.sliceAnchored = false;
        if (map || slice)
          syncPoseToState();
        syncConfigToState();
      }
    }
  }
  // A still camera over a still scene costs nothing here: re-applying the same
  // pose is a no-op for vtkCamera, but the clipping-range reset re-derives every
  // visible prop's bounds (a mapper Update + cell-bounds pass per rewritten mesh)
  // -- a measurable per-frame cost in a large WebGL2 scene with heavy per-frame
  // overlays, for a range that cannot have changed. applyNeeded() says when it can have.
  if (applyNeeded())
    applyToCamera();
  // The keys' edges are this frame's (key_value): the next frame starts from the keys as they are.
  s.pressedEdge.clear();
  s.releasedEdge.clear();
  // Mirror the live pose to state on a throttle (per-frame writes are a known
  // state-tree perf sink; poseMirrorHz<=0 disables) -- and not at all while the
  // pose is the one last mirrored, which would be 14 no-op writes.
  if (s.poseMirrorHz > 0.0) {
    s.poseMirrorAccum += dtSeconds;
    if (s.poseMirrorAccum >= 1.0 / s.poseMirrorHz) {
      s.poseMirrorAccum = 0.0;
      if (poseMirrorStale())
        syncPoseToState();
    }
  }
}

bool CameraController::applyNeeded() const {
  const Impl &s = *m_impl;
  const Impl::Applied &a = s.applied;
  if (!s.camera)
    return false; // applyToCamera() would do nothing
  // Without a scene nothing tells us the content moved, so keep the old
  // behaviour: re-apply (and re-fit the clipping range) every frame.
  if (!s.scene || !a.valid)
    return true;
  if (a.camera != s.camera || a.renderer != s.renderer || a.scene != s.scene || a.mode != s.mode ||
      a.fieldOfView != s.fieldOfView || a.orthographic != s.orthographic ||
      a.clipNear != s.clipNear || a.clipFar != s.clipFar ||
      (s.mode == Mode::Map && a.mapScale != s.mapScale) ||
      (s.mode == Mode::Slice && a.sliceScale != s.sliceScale))
    return true;
  double e[3], f[3], u[3];
  getPose(e, f, u);
  if (!std::equal(e, e + 3, a.eye) || !std::equal(f, f + 3, a.focal) || !std::equal(u, u + 3, a.up))
    return true;
  // Someone else moved the camera (another style, a host's setCamera): put ours
  // back, exactly as the unconditional apply did.
  if (s.camera->GetMTime() != a.cameraMTime)
    return true;
  // A prop added to or removed from the renderer changes what the range must
  // enclose. (A bare vtkProp::SetVisibility toggle changes only that prop's
  // MTime, which is not watched: cvcGL nodes that show or hide that way --
  // SceneNode::setVisible, an LOD rung switch -- bump contentVersion instead.)
  if (s.renderer && s.renderer->GetViewProps()->GetMTime() != a.propsMTime)
    return true;
  // Content added, removed, moved, re-meshed, shown or hidden, or a streaming
  // node's box grown -- anything that can change the scene's extent while the
  // camera holds still.
  return s.scene->contentVersion() != a.content;
}

// ---- events ----
void CameraController::keyDown(const std::string &keySym) {
  const std::string k = cvc::ariadne::canonical_key(keySym);
  if (k == cvc::ariadne::canonical_key(m_impl->kToggle)) {
    toggleMode();
    return;
  }
  if (cvc::ariadne::key_matches(m_impl->kRelease, keySym)) { // not held: it would never move us
    if (m_impl->pointerCapture)
      setPointerCapture(false);
    return;
  }
  // The home key (and Home itself): back to the opening view. Not held either.
  if (cvc::ariadne::key_matches(m_impl->kHome, keySym) ||
      k == cvc::ariadne::canonical_key("Home")) {
    resetView();
    return;
  }
  if (m_impl->held.insert(k).second) // not a key's auto-repeat
    m_impl->pressedEdge.insert(k);
}
void CameraController::keyUp(const std::string &keySym) {
  const std::string k = cvc::ariadne::canonical_key(keySym);
  if (m_impl->held.erase(k) > 0)
    m_impl->releasedEdge.insert(k);
}

void CameraController::mouseLook(int dxPixels, int dyPixels) {
  Impl &s = *m_impl;
  const double dpitch = (s.invertPitch ? -1.0 : 1.0) * dyPixels * s.sensitivity;
  const double dyaw = (s.invertYaw ? -1.0 : 1.0) * dxPixels * s.sensitivity;
  const bool looking = s.mouseLook && s.pointerCapture; // Orbit: the mouse turns it, no button
  if (s.mode == Mode::Fly) {
    // The mouse turns the view while the pointer is held (SDL's relative mode; the browser's lock,
    // whose motion pollPointerLock feeds here) or while a button drags. Until the browser grants
    // the lock, a bare move of the cursor -- across the canvas to click it -- turns nothing.
    if (!s.dragging && !s.secondaryDragging && !pointerHeld())
      return;
    s.flyYaw -= dyaw;
    s.flyPitch = std::max(-89.0, std::min(89.0, s.flyPitch + dpitch));
    applyToCamera();
    // Recenter the OS pointer so continuous look never stops at the edge.
    if (s.pointerCapture)
      recenterPointer();
  } else if (s.mode == Mode::Map) {
    // 2-D map: drag PANS the view; rotation is deliberately unreachable.
    if (s.dragging || s.secondaryDragging) {
      // Convert pixel motion to world units through the parallel scale so the
      // grabbed point stays under the cursor at any zoom. Scale by the VIEWPORT's
      // pixel height (the renderer's), not the whole window's, so a PiP inset
      // that fills a fraction of the window still pans at the right rate; fall
      // back to the window, then to 1.0, when no renderer size is available.
      int *sz = s.renderer ? s.renderer->GetSize() : nullptr;
      if (!sz || sz[1] <= 0)
        sz = s.window ? s.window->GetSize() : nullptr;
      const double vh = (sz && sz[1] > 0) ? sz[1] : 1.0;
      const double perPx = 2.0 * s.mapScale / vh;
      // Map looks down -z with +y up, so screen right/up are world +x/+y, and the
      // view moves against the drag on BOTH axes (VTK display y grows upward).
      s.mapCenterX -= dxPixels * perPx;
      s.mapCenterY -= dyPixels * perPx;
      applyToCamera();
      syncPoseToState();
    }
  } else if (s.mode == Mode::Slice) {
    // As Map: a drag pans, the grabbed point staying under the pointer, along the view's own right
    // and up; nothing turns.
    if (s.dragging || s.secondaryDragging) {
      int *sz = s.renderer ? s.renderer->GetSize() : nullptr;
      if (!sz || sz[1] <= 0)
        sz = s.window ? s.window->GetSize() : nullptr;
      const double vh = (sz && sz[1] > 0) ? sz[1] : 1.0;
      const double perPx = 2.0 * s.sliceScale / vh;
      Vec3 right, up, toEye;
      sliceBasis(s.sliceAxis, right, up, toEye);
      s.sliceCenter = s.sliceCenter - right * (dxPixels * perPx) - up * (dyPixels * perPx);
      s.sliceAnchored = false; // a glide still running zooms about the view's centre now
      applyToCamera();
      syncPoseToState();
    }
  } else if (s.dragging && (s.panning || s.primaryDragPans)) {
    // PAN: slide the orbit centre across the screen plane. Scaled by orbit
    // distance so the world tracks the cursor at any zoom, and by the vertical
    // field of view so it is right for any lens.
    if (s.camera) {
      const Basis b = basisFromUp(s.up);
      const Vec3 fwd = normalize(orbitOffset(b, s.orbitAzimuth, s.orbitElevation, 1.0) * -1.0);
      const Vec3 right = normalize(cross(fwd, b.up));
      const Vec3 up = normalize(cross(right, fwd));
      // Viewport (renderer) pixel height, not the window's, so a PiP inset pans
      // at the correct rate; fall back to window, then 1.0.
      int *sz = s.renderer ? s.renderer->GetSize() : nullptr;
      if (!sz || sz[1] <= 0)
        sz = s.window ? s.window->GetSize() : nullptr;
      const double vh = (sz && sz[1] > 0) ? sz[1] : 1.0;
      const double perPx =
          2.0 * s.orbitDistance * std::tan(0.5 * s.camera->GetViewAngle() * kDeg2Rad) / vh;
      s.orbitCenter = s.orbitCenter + right * (-dxPixels * perPx) + up * (-dyPixels * perPx);
      applyToCamera();
      syncConfigToState();
    }
  } else if (looking && !s.lookOrbits) {
    // MOUSE LOOK, first person: the eye stays where it is and turns, yaw about the world's up and
    // pitch, as Fly's does (moving the mouse up looks up, right turns right). Orbit keeps the
    // eye's look as its azimuth / elevation (the look is the reverse of the eye's offset from the
    // centre: yaw = azimuth + 180, pitch = -elevation), so the angles move as an orbit drag moves
    // them and the centre moves round the eye. The orbit's elevation range does not limit it:
    // that keeps an orbiting eye above its subject, and here it would stop the eye looking up.
    const Basis b = s.basis();
    const Vec3 eye =
        s.orbitCenter + orbitOffset(b, s.orbitAzimuth, s.orbitElevation, s.orbitDistance);
    s.orbitAzimuth -= dyaw;
    s.orbitElevation = std::max(-89.0, std::min(89.0, s.orbitElevation - dpitch));
    s.orbitCenter = eye - orbitOffset(b, s.orbitAzimuth, s.orbitElevation, s.orbitDistance);
    applyToCamera();
    syncConfigToState(); // the centre moved, as in a pan
    if (!s.dragging && !s.secondaryDragging)
      recenterPointer();
  } else if (s.dragging || s.secondaryDragging || looking) {
    // ORBIT: the scene turns WITH the pointer, so dragging DOWN has to lift the
    // eye up and over the subject — you pull its top toward you and see more of
    // it — which is the OPPOSITE sign from Fly, where dragging down looks down.
    // Both modes read the same dpitch (so invert_pitch still applies to both),
    // so orbit negates it here rather than fighting over the shared value.
    // Mouse look turns it the same way: moving the mouse up looks up, as the
    // eye goes down, and right turns the view right.
    // The elevation range holds the turn, but an elevation already outside it (first-person
    // mouse look looked up or down past it) is not snapped back: it can only move toward it.
    s.orbitAzimuth -= dyaw;
    const double lo = std::min(std::max(-89.0, s.minElevation), s.orbitElevation);
    const double hi = std::max(std::min(89.0, s.maxElevation), s.orbitElevation);
    s.orbitElevation = std::max(lo, std::min(hi, s.orbitElevation - dpitch));
    applyToCamera();
    if (looking && !s.dragging && !s.secondaryDragging)
      recenterPointer();
  }
}

void CameraController::mouseWheel(double steps) {
  m_impl->sliceAnchored = false;
  wheelZoom(steps);
}

void CameraController::mouseWheelAt(double steps, int x, int y) {
  Impl &s = *m_impl;
  if (s.mode != Mode::Slice || !s.renderer) {
    mouseWheel(steps);
    return;
  }
  // Where the pointer is in the view, from its centre, in world units along its right and up.
  const int *org = s.renderer->GetOrigin();
  const int *sz = s.renderer->GetSize();
  if (!org || !sz || sz[0] <= 0 || sz[1] <= 0) {
    mouseWheel(steps);
    return;
  }
  // A notch during a glide anchors at the point under the pointer as the view stands now.
  const double perPx = 2.0 * s.sliceScale / sz[1];
  const double ox = (x - (org[0] + 0.5 * sz[0])) * perPx;
  const double oy = (y - (org[1] + 0.5 * sz[1])) * perPx;
  Vec3 right, up, toEye;
  sliceBasis(s.sliceAxis, right, up, toEye);
  s.sliceAnchor = s.sliceCenter + right * ox + up * oy;
  s.sliceAnchorU = ox / s.sliceScale;
  s.sliceAnchorV = oy / s.sliceScale;
  s.sliceAnchored = true;
  wheelZoom(steps);
}

// Slice: the view's centre where the anchor stays under the pointer at the scale it has now.
void CameraController::anchorSlice() {
  Impl &s = *m_impl;
  Vec3 right, up, toEye;
  sliceBasis(s.sliceAxis, right, up, toEye);
  s.sliceCenter = s.sliceAnchor - (right * s.sliceAnchorU + up * s.sliceAnchorV) * s.sliceScale;
}

void CameraController::wheelZoom(double steps) {
  Impl &s = *m_impl;
  if (s.mode == Mode::Fly) {
    s.moveSpeed = std::max(1e-4, s.moveSpeed * std::pow(1.25, steps));
    syncConfigToState();
    return;
  }
  // Zoom = the map's parallel scale (the only 2-D zoom that means anything), else the orbit
  // distance. A notch scales the goal by zoomStep (0.9, 10% in); with zoomTau > 0, update() eases
  // the zoom to it, so a run of notches is one smooth glide instead of a jump per notch. A notch
  // during the glide moves the goal on from where it was headed, by the step as it is now.
  const bool map = s.mode == Mode::Map, slice = s.mode == Mode::Slice;
  if (map)
    s.mapFitUserZoomed = true; // their framing now — stop auto-fitting on resize
  if (slice)
    s.sliceFitUserZoomed = true;
  double &v = slice ? s.sliceScale : map ? s.mapScale : s.orbitDistance;
  const double from = s.zooming && v == s.zoomWrote ? s.zoomGoal : v;
  const double goal =
      std::max(map || slice ? kMinMapScale : 1e-4, from * std::pow(s.zoomStep, steps));
  if (s.zoomTau > 0.0) {
    s.zooming = true;
    s.zoomGoal = goal;
    s.zoomWrote = v;
    s.zoomEnd = zoomGlideEnd(s.zoomStep);
    return;
  }
  s.zooming = false;
  v = goal;
  if (slice && s.sliceAnchored)
    anchorSlice();
  s.sliceAnchored = false;
  applyToCamera();
  if (map || slice)
    syncPoseToState();
  syncConfigToState();
}

void CameraController::setZoomSmoothing(double tauSeconds) {
  m_impl->zoomTau = std::max(0.0, tauSeconds);
  syncConfigToState();
}
double CameraController::zoomSmoothing() const { return m_impl->zoomTau; }
void CameraController::setZoomStep(double ratio) {
  m_impl->zoomStep = zoomStepWithin(ratio, m_impl->zoomStep);
  syncConfigToState();
}
double CameraController::zoomStep() const { return m_impl->zoomStep; }
bool CameraController::zooming() const { return m_impl->zooming; }

void CameraController::dolly(double steps) {
  Impl &s = *m_impl;
  if (s.mode != Mode::Fly) {
    mouseWheel(steps); // orbit/map already zoom correctly through the wheel
    return;
  }
  // Step along the view direction, scaled by move speed so the gesture feels
  // the same in a room-sized scene and an island-sized one.
  const Basis b = basisFromUp(s.up);
  const Vec3 fwd = forwardVec(b, s.flyYaw, s.flyPitch);
  s.flyPos = s.flyPos + fwd * (steps * s.moveSpeed * 0.35);
  applyToCamera();
  syncPoseToState();
}

void CameraController::beginPan() {
  m_impl->panning = true;
  m_impl->dragging = true;
}
void CameraController::endPan() {
  m_impl->panning = false;
  m_impl->dragging = false;
}
void CameraController::setPrimaryDragPans(bool on) {
  m_impl->primaryDragPans = on;
  // selfWrite, like every other config writer here. Without it this write
  // echoes back through handleStateChanged -> readAllFromState ->
  // applyToCamera, which re-reads a pose that is only mirrored at poseMirrorHz
  // and so can undo motion applied in the same frame — which is exactly what
  // made TouchGestures' old flag-flipping two-finger drag a no-op.
  m_impl->selfWrite = true;
  getState("settings.primary_drag_pans").value(on ? 1 : 0);
  m_impl->selfWrite = false;
}
bool CameraController::primaryDragPans() const { return m_impl->primaryDragPans; }

void CameraController::setPrimaryDragSteers(bool on) {
  m_impl->primaryDragSteers = on;
  m_impl->selfWrite = true; // as setPrimaryDragPans: no echo through readAllFromState
  getState("settings.primary_drag_steers").value(on ? 1 : 0);
  m_impl->selfWrite = false;
}
bool CameraController::primaryDragSteers() const { return m_impl->primaryDragSteers; }

bool CameraController::steering() const {
  const Impl &s = *m_impl;
  return s.steering && s.mode == Mode::Orbit && !s.mouseLook;
}

bool CameraController::steerPoint(int &x, int &y) const {
  const Impl &s = *m_impl;
  if (!steering() || !s.steerMoved)
    return false;
  x = s.steerX;
  y = s.steerY;
  return true;
}

void CameraController::beginSecondaryDrag() { m_impl->secondaryDragging = true; }
void CameraController::endSecondaryDrag() { m_impl->secondaryDragging = false; }

void CameraController::beginDrag() { m_impl->dragging = true; }

void CameraController::notePointerDown(int x, int y) {
  Impl &s = *m_impl;
  s.pointerDown = true;
  s.pressX = x;
  s.pressY = y;
  // Drag to look with a host that steers: the drag points, once it is more than a click.
  s.steering = s.primaryDragSteers && s.mode == Mode::Orbit && !s.mouseLook;
  s.steerMoved = false;
  s.steerX = x;
  s.steerY = y;
}

void CameraController::notePointerMove(int x, int y) {
  Impl &s = *m_impl;
  if (!s.steering)
    return;
  s.steerMoved =
      s.steerMoved || std::abs(x - s.pressX) > kClickSlop || std::abs(y - s.pressY) > kClickSlop;
  s.steerX = x;
  s.steerY = y;
}

void CameraController::cancelPointer() {
  Impl &s = *m_impl;
  s.pointerDown = false;
  s.steering = false;
  s.dragging = false;
}

void CameraController::setPointerEnabled(bool on) {
  if (!on && m_impl->pointerEnabled) { // what the pointer was doing ends with it
    cancelPointer();
    endSecondaryDrag();
    endPan();
  }
  m_impl->pointerEnabled = on;
}
bool CameraController::pointerEnabled() const { return m_impl->pointerEnabled; }

void CameraController::notePointerUp(int x, int y) {
  Impl &s = *m_impl;
  s.steering = false;
  if (!s.pointerDown)
    return;
  s.pointerDown = false;
  if (std::abs(x - s.pressX) <= kClickSlop && std::abs(y - s.pressY) <= kClickSlop) {
    if (s.mouseLook && s.mode == Mode::Orbit) {
      // Mouse look: a click on the scene takes the pointer (the browser grants its lock only
      // inside a click, so at once); one while it is taken points at nothing.
      if (!s.pointerCapture)
        setPointerCapture(true);
      return;
    }
    s.clickPending = true;
    s.clickX = x;
    s.clickY = y;
  }
}

bool CameraController::takeClick(int &x, int &y) {
  Impl &s = *m_impl;
  if (!s.clickPending)
    return false;
  s.clickPending = false;
  x = s.clickX;
  y = s.clickY;
  return true;
}
void CameraController::endDrag() { m_impl->dragging = false; }

// ---- tunables ----
// _ctx is the protected app reference state_object already holds; a reference
// member is unaffected by this method's constness, so no cast is needed.
cvc::app &CameraController::appContext() const { return _ctx; }

void CameraController::setMoveSpeed(double u) {
  m_impl->moveSpeed = u;
  syncConfigToState();
}
void CameraController::setSprintMultiplier(double f) {
  m_impl->sprintMultiplier = f;
  syncConfigToState();
}
void CameraController::setMouseSensitivity(double d) {
  m_impl->sensitivity = d;
  syncConfigToState();
}
void CameraController::setInvertPitch(bool invert) {
  m_impl->invertPitch = invert;
  syncConfigToState();
}
void CameraController::setPoseMirrorHz(double hz) {
  m_impl->poseMirrorHz = hz;
  syncConfigToState();
}

void CameraController::releaseHeldKeys() { m_impl->held.clear(); }

bool CameraController::keyHeld(const std::string &keySym) const { return m_impl->held_has(keySym); }

void CameraController::setPointerCapture(bool on) {
  Impl &s = *m_impl;
  s.pointerCapture = on;
  applyPointerCapture();
  syncConfigToState();
}
bool CameraController::pointerCapture() const { return m_impl->pointerCapture; }

void CameraController::setMouseLookEnabled(bool on) {
  Impl &s = *m_impl;
  s.mouseLook = on;
  if (!on && s.mode == Mode::Orbit && s.pointerCapture) // the pointer is the UI's again
    setPointerCapture(false);
  syncConfigToState();
}
bool CameraController::mouseLookEnabled() const { return m_impl->mouseLook; }
void CameraController::setMouseLookOrbits(bool on) {
  m_impl->lookOrbits = on;
  syncConfigToState();
}
bool CameraController::mouseLookOrbits() const { return m_impl->lookOrbits; }
bool CameraController::firstPersonLook() const {
  const Impl &s = *m_impl;
  return s.mouseLook && !s.lookOrbits && s.mode == Mode::Orbit;
}
bool CameraController::mouseLooking() const {
  const Impl &s = *m_impl;
  return s.mouseLook && s.mode == Mode::Orbit && s.pointerCapture;
}
void CameraController::setUiRegions(std::vector<float> rects) {
  Impl &s = *m_impl;
  if (rects == s.uiRegions)
    return;
  s.uiRegions = std::move(rects);
  s.uiRegionsSent = false;
}

double CameraController::orbitDistance() const { return m_impl->orbitDistance; }

void CameraController::setInvertYaw(bool invert) {
  m_impl->invertYaw = invert;
  syncConfigToState();
}

void CameraController::setOrbitElevationRange(double minDeg, double maxDeg) {
  Impl &s = *m_impl;
  s.minElevation = std::min(minDeg, maxDeg);
  s.maxElevation = std::max(minDeg, maxDeg);
  s.orbitElevation = std::max(s.minElevation, std::min(s.maxElevation, s.orbitElevation));
  syncConfigToState();
  applyToCamera();
}

void CameraController::setOrbitFloor(double height, double clearance) {
  Impl &s = *m_impl;
  s.floorOn = true;
  s.floorHeight = height;
  s.floorClearance = std::max(0.0, clearance);
  syncConfigToState();
  applyToCamera();
}

void CameraController::clearOrbitFloor() {
  m_impl->floorOn = false;
  syncConfigToState();
  applyToCamera();
}

void CameraController::applyPointerCapture() {
  Impl &s = *m_impl;
#ifdef __EMSCRIPTEN__
  const char *selector = "#canvas";
#ifdef CVC_ENABLE_SDL
  if (auto *sdl = SdlGLRenderWindow::SafeDownCast(s.window))
    selector = sdl->GetCanvasSelector();
#endif
  if (auto *wi = vtkWebAssemblyRenderWindowInteractor::SafeDownCast(s.interactor))
    if (wi->GetCanvasSelector())
      selector = wi->GetCanvasSelector();
  // A press on the canvas takes the lock itself while mouse look waits for one (one outside the
  // UI's windows, which the page tests against the press's own position): tell the page.
  const int armed = s.mouseLook && s.mode == Mode::Orbit ? 1 : 0;
  if (s.captureApplied != s.pointerCapture) {
    s.browserLock = s.browserLock || s.pointerCapture;
    cvcgl_pointer_lock(s.pointerCapture ? 1 : 0, armed, selector); // the browser hides the cursor
    s.armedSent = armed;
  } else if (armed != s.armedSent && (armed || s.browserLock)) {
    s.browserLock = true;
    cvcgl_pointer_lock(-1, armed, selector);
    s.armedSent = armed;
  }
  if (s.browserLock && !s.uiRegionsSent) {
    cvcgl_pointer_lock_ui(s.uiRegions.data(), static_cast<int>(s.uiRegions.size()));
    s.uiRegionsSent = true;
  }
  // While it orbits, the toggle key's own keydown asks the page for the lock Fly will want.
  const std::string lockKey = s.mode == Mode::Orbit ? cvc::ariadne::canonical_key(s.kToggle) : "";
  if (lockKey != s.lockKeySent) {
    if (!s.browserLock) // the page's lock state is made by the first call
      cvcgl_pointer_lock(-1, armed, selector);
    s.browserLock = true;
    cvcgl_pointer_lock_key(lockKey.c_str());
    s.lockKeySent = lockKey;
  }
#else
  if (s.captureApplied == s.pointerCapture)
    return;
  if (!s.window)
    return; // no window yet: update() tries again
#ifdef CVC_ENABLE_SDL
  if (auto *sdl = SdlGLRenderWindow::SafeDownCast(s.window)) {
    sdl->SetRelativeMouse(s.pointerCapture);
    s.captureApplied = s.pointerCapture;
    return;
  }
#endif
  if (s.pointerCapture)
    s.window->HideCursor();
  else
    s.window->ShowCursor();
#endif
  s.captureApplied = s.pointerCapture;
}

void CameraController::pollPointerLock() {
#ifdef __EMSCRIPTEN__
  Impl &s = *m_impl;
  if (!s.browserLock)
    return;
  const double dx = cvcgl_pointer_lock_motion(0) + s.lockRemX;
  const double dy = cvcgl_pointer_lock_motion(1) + s.lockRemY;
  if (cvcgl_pointer_lock_lost() > 0 && s.pointerCapture) {
    s.pointerCapture = false; // the browser ended it (Escape, the tab lost focus): it is let go
    s.captureApplied = false;
    s.lockRemX = s.lockRemY = 0.0;
    syncConfigToState();
    return;
  }
  // The page took the lock in a press on the canvas (mouse look, armed; or Fly, after Escape let
  // the pointer go): the pointer is captured.
  if (!s.pointerCapture && ((s.mouseLook && s.mode == Mode::Orbit) || s.mode == Mode::Fly) &&
      cvcgl_pointer_locked()) {
    s.pointerCapture = true;
    s.captureApplied = true;
    s.lockRemX = s.lockRemY = 0.0;
    syncConfigToState();
    return; // the press's own motion is not a turn
  }
  // Locked for the toggle key, and the key went elsewhere (the UI took it): let the pointer go.
  if (!s.pointerCapture && cvcgl_pointer_locked()) {
    s.captureApplied = true; // applyPointerCapture() tells the page to let it go
    return;
  }
  if (!s.pointerCapture)
    return;
  const int ix = static_cast<int>(std::trunc(dx)), iy = static_cast<int>(std::trunc(dy));
  s.lockRemX = dx - ix;
  s.lockRemY = dy - iy;
  if (ix != 0 || iy != 0)
    mouseLook(ix, -iy); // VTK's y is up
#endif
}

bool CameraController::pointerHeld() const {
#ifdef __EMSCRIPTEN__
  return m_impl->pointerCapture && m_impl->browserLock && cvcgl_pointer_locked();
#else
  return m_impl->pointerCapture;
#endif
}

void CameraController::recenterPointer() {
#ifndef __EMSCRIPTEN__ // the browser's pointer lock keeps the pointer still
  Impl &s = *m_impl;
  if (!s.window)
    return;
#ifdef CVC_ENABLE_SDL
  if (auto *sdl = SdlGLRenderWindow::SafeDownCast(s.window); sdl && sdl->relativeMouse())
    return; // and SDL's relative mode
#endif
  int *size = s.window->GetSize();
  const int cx = size[0] / 2, cy = size[1] / 2; // VTK's coordinates: y up
#ifdef CVCGL_HAVE_X11
  auto *dpy = s.window->IsA("vtkXOpenGLRenderWindow")
                  ? static_cast<Display *>(s.window->GetGenericDisplayId())
                  : nullptr;
  if (dpy) {
    const auto win = reinterpret_cast<Window>(s.window->GetGenericWindowId());
    if (!win)
      return;
    XWarpPointer(dpy, None, win, 0, 0, 0, 0, cx, size[1] - 1 - cy);
    XFlush(dpy);
  } else
#endif
    s.window->SetCursorPosition(cx, cy);
  // Tell VTK the pointer is now at centre so the next move delta is measured from
  // there rather than reporting a huge jump.
  if (s.interactor)
    s.interactor->SetLastEventPosition(cx, cy);
#endif
}

void CameraController::setKeyBinding(const std::string &action, const std::string &keySym) {
  Impl &s = *m_impl;
  if (action == "forward")
    s.kForward = keySym;
  else if (action == "backward")
    s.kBackward = keySym;
  else if (action == "strafe_left")
    s.kLeft = keySym;
  else if (action == "strafe_right")
    s.kRight = keySym;
  else if (action == "up")
    s.kUp = keySym;
  else if (action == "down")
    s.kDown = keySym;
  else if (action == "toggle_mode")
    s.kToggle = keySym;
  else if (action == "sprint")
    s.kSprint = keySym;
  else if (action == "release_pointer")
    s.kRelease = keySym;
  else if (action == "home")
    s.kHome = keySym;
  syncConfigToState();
}
std::string CameraController::keyBinding(const std::string &action) const {
  Impl &s = *m_impl;
  if (action == "forward")
    return s.kForward;
  if (action == "backward")
    return s.kBackward;
  if (action == "strafe_left")
    return s.kLeft;
  if (action == "strafe_right")
    return s.kRight;
  if (action == "up")
    return s.kUp;
  if (action == "down")
    return s.kDown;
  if (action == "toggle_mode")
    return s.kToggle;
  if (action == "sprint")
    return s.kSprint;
  if (action == "release_pointer")
    return s.kRelease;
  if (action == "home")
    return s.kHome;
  return "";
}

// ---- apply / query ----
void CameraController::applyToCamera() {
  Impl &s = *m_impl;
  if (!s.camera)
    return;
  double e[3], f[3], u[3];
  getPose(e, f, u);
  s.camera->SetPosition(e);
  s.camera->SetFocalPoint(f);
  s.camera->SetViewUp(u);
  if (s.parallel()) {
    s.camera->ParallelProjectionOn();
    s.camera->SetParallelScale(s.mode == Mode::Slice ? s.sliceScale : s.mapScale);
    s.mapProjection = true;
    s.orthoProjection = false; // Map's or Slice's own now
  } else if (s.mapProjection) {
    // Leaving Map gives the 3-D modes their perspective back. Only a projection
    // Map turned on: a host's own parallel camera in Orbit is left alone.
    s.camera->ParallelProjectionOff();
    s.mapProjection = false;
  }
  // Per-viewport lens: apply an explicit FoV in perspective modes only (Map is
  // parallel). 0 leaves whatever VTK/app default the camera already carries.
  if (!s.parallel() && s.fieldOfView > 0.0)
    s.camera->SetViewAngle(s.fieldOfView);
  // settings.orthographic in the 3-D modes: parallel, as tall as the field of view is at the
  // focal point, so the wheel's distance still zooms. Only a projection it turned on goes off.
  if (!s.parallel() && s.orthographic) {
    // Fly's focal point is a step ahead of the eye, not a distance: it keeps the orbit's.
    const Vec3 off{f[0] - e[0], f[1] - e[1], f[2] - e[2]};
    const double dist = s.mode == Mode::Fly ? s.orbitDistance : length(off);
    const double half = std::tan(0.5 * s.camera->GetViewAngle() * kDeg2Rad) * dist;
    s.camera->ParallelProjectionOn();
    s.camera->SetParallelScale(std::max(1e-9, half));
    s.orthoProjection = true;
  } else if (s.orthoProjection) {
    s.camera->ParallelProjectionOff();
    s.orthoProjection = false;
  }
  // Read the content version BEFORE the reset, so a change racing it (another
  // thread) is seen again next frame rather than lost.
  const std::uint64_t content = s.scene ? s.scene->contentVersion() : 0;
  if (s.fixedClip())
    s.camera->SetClippingRange(s.clipNear, s.clipFar);
  else if (s.renderer)
    s.renderer->ResetCameraClippingRange();

  Impl::Applied &a = s.applied;
  std::copy(e, e + 3, a.eye);
  std::copy(f, f + 3, a.focal);
  std::copy(u, u + 3, a.up);
  a.fieldOfView = s.fieldOfView;
  a.orthographic = s.orthographic;
  a.clipNear = s.clipNear;
  a.clipFar = s.clipFar;
  a.mapScale = s.mapScale;
  a.sliceScale = s.sliceScale;
  a.mode = s.mode;
  a.camera = s.camera;
  a.renderer = s.renderer;
  a.scene = s.scene;
  a.cameraMTime = s.camera->GetMTime();
  a.propsMTime = s.renderer ? s.renderer->GetViewProps()->GetMTime() : 0;
  a.content = content;
  a.valid = true;
}

void CameraController::getPose(double eye[3], double focal[3], double up[3]) const {
  Impl &s = *m_impl;
  Basis b = s.basis();
  Vec3 e, f, vu = b.up;
  if (s.mode == Mode::Fly) {
    e = s.flyPos;
    f = s.flyPos + forwardVec(b, s.flyYaw, s.flyPitch);
  } else if (s.mode == Mode::Track) {
    e = s.trackEye;
    f = s.trackFocal;
  } else if (s.mode == Mode::Map) {
    // Straight down the +z axis, +y up — a north-up map.
    e = {s.mapCenterX, s.mapCenterY, kMapEyeHeight};
    f = {s.mapCenterX, s.mapCenterY, 0.0};
    vu = {0.0, 1.0, 0.0};
  } else if (s.mode == Mode::Slice) {
    // Straight down the slice axis from in front of what it shows.
    Vec3 right, toEye;
    sliceBasis(s.sliceAxis, right, vu, toEye);
    f = s.sliceCenter;
    e = s.sliceCenter + toEye * s.sliceDepth;
  } else {
    e = s.orbitCenter + orbitOffset(b, s.orbitAzimuth, s.orbitElevation, s.orbitDistance);
    f = s.orbitCenter;
    // Under the floor (setOrbitFloor): slide the eye in along its line of sight until it is just
    // above it. A centre below the floor is left alone (there is nowhere above it to slide to).
    const double lo = s.floorHeight + s.floorClearance, ce = dot(f, b.up), ee = dot(e, b.up);
    if (s.floorOn && ee < lo && ce > lo)
      e = f + (e - f) * ((ce - lo) / (ce - ee));
  }
  eye[0] = e.x;
  eye[1] = e.y;
  eye[2] = e.z;
  focal[0] = f.x;
  focal[1] = f.y;
  focal[2] = f.z;
  up[0] = vu.x;
  up[1] = vu.y;
  up[2] = vu.z;
}

} // namespace gl
} // namespace cvc

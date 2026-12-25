// walk_controls.cpp - the user's avatar from the keys, the mouse and a gamepad, and the camera that
// follows it (see the header). Moved out of arigl's ConferenceSession (OW7f), so a relay-less
// host walks its user the same way.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/bind.h> // read_or, read_or_seed
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/keys.h> // split_keys
#include <cvc/core/app.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/SdlGamepad.h>
#include <cvc/gl/ariadne/room_view.h>
#include <cvc/gl/ariadne/walk_controls.h>
#include <cvc/state/state.h>

namespace cvc {
namespace gl {
namespace ariadne {

namespace {
namespace ari = cvc::ariadne;

constexpr double kEyeHeight = 1.2; // orbit centre above the avatar's feet (m)
// The gamepad's right stick turns the camera this fast at a full push.
constexpr double kPadLookDegS = 150.0;
constexpr double kChaseS = 0.6;     // the chase camera's swing behind a moving vehicle
constexpr double kChaseSpeed = 1.0; // m/s: slower, the camera orbits as you leave it
// Mouse look: the camera looks past our right shoulder at a point ahead of us.
constexpr double kShoulder = 0.45; // the pivot's offset to the right (m)
constexpr double kAimAhead = 4.0;  // and ahead of us: the crosshair's point (m)
constexpr double kAimEaseS = 0.2;  // the pivot's easing as mouse look turns on and off
// First person under mouse look: the eyes a share of the body's height up, the camera this far
// behind them (m).
constexpr double kEyeShare = 0.92;
constexpr double kEyeBehind = 0.05;
// Drag to look: we face the point under the pointer, not nearer our feet than this, where the
// direction swings wildly (m).
constexpr double kSteerDeadZone = 0.3;
// Either look: the ground under us is the camera's floor, and an eye inside our own avatar hides
// it.
constexpr double kFloorClearance = 0.25; // the eye's least height above the ground (m)
constexpr double kInsideRadius = 0.6;    // around our feet, and up to
constexpr double kInsideTop = 1.9;       // this high, the eye is inside our avatar (m)
} // namespace

std::string controls_path(const SceneRenderer &view, const std::string &scheme) {
  const std::string viewer = view.scene().getStatePrefix() + ".viewers." + view.name();
  return scheme == "walk" ? viewer + ".avatar.keys." : viewer + ".controls." + scheme + ".";
}

std::string pad_path(const SceneRenderer &view, const std::string &scheme) {
  return view.scene().getStatePrefix() + ".viewers." + view.name() + ".pad." + scheme + ".";
}

walk_controls::walk_controls() : _controls(ari::default_control_scheme("walk")) {}

void walk_controls::attach(cvc::app &app, CameraController &cam, const SceneRenderer &view) {
  if (_cam)
    detach();
  _app = &app;
  _cam = &cam;
  _view = &view;
  _was_drag_steers = cam.primaryDragSteers();
  _was_orbit_keys = cam.orbitKeys();
  _was_look_orbits = cam.mouseLookOrbits();
  cam.setPrimaryDragSteers(true); // the right button, or two fingers, turns the view
  cam.setOrbitKeys(false);        // in Orbit the movement keys walk our avatar (_controls)
  cam.setMouseLookOrbits(true);   // mouse look turns the camera about us (or our eyes)
  // Mouse look is first person until the Controls window says otherwise (section 18.6).
  ari::read_or_seed<int>(app, cam.stateName("settings.first_person"), 1);
}

void walk_controls::detach() {
  if (!_cam)
    return;
  _cam->setPrimaryDragSteers(_was_drag_steers);
  _cam->setOrbitKeys(_was_orbit_keys);
  _cam->setMouseLookOrbits(_was_look_orbits);
  if (_first_person && _third_distance > kEyeBehind)
    _app->root()(_cam->stateName("orbit.distance")).value(_third_distance);
  _cam = nullptr;
  _view = nullptr;
  _app = nullptr;
  _first_person = false;
  _framed = false;
}

walk_controls::input walk_controls::read(const room_view &view, const ari::holon &h,
                                         const std::string &self_pid, std::uint64_t driving,
                                         const std::string &ride_controls, double wall_dt) {
  input out;
  if (!_cam || !_app || !_view)
    return out;
  CameraController &cam = *_cam;
  cvc::app &app = *_app;
  const bool orbit_mode = cam.mode() == CameraController::Mode::Orbit;
  out.look = cam.mouseLookEnabled() && orbit_mode;
  // A click on the scene (not one the UI took) turns us to face the ground point under it, and so
  // does a drag (in drag to look): we face the point under the pointer as it moves, until the
  // button comes up. Only once we are in the world: the pick needs our position. (Under mouse look
  // the camera takes the clicks: one captures the pointer.)
  int cx = 0, cy = 0;
  double self[3];
  const bool placed = view.self_position(self);
  const auto face = [&](int x, int y, double dead_zone) {
    double g[3];
    if (view.pick_ground(x, y, self[2], g) &&
        std::hypot(g[0] - self[0], g[1] - self[1]) > dead_zone) { // on our own feet: no turn
      _facing_yaw = std::atan2(g[1] - self[1], g[0] - self[0]);
      _facing_chosen = true;
    }
  };
  if (cam.takeClick(cx, cy) && placed)
    face(cx, cy, 0.05);
  // Only as the pointer moves: two fingers turning the view (the press's finger held) leave us as
  // we were.
  out.steering = cam.steerPoint(cx, cy);
  if (out.steering && placed && (!_steer_held || cx != _steer_x || cy != _steer_y))
    face(cx, cy, kSteerDeadZone);
  _steer_held = out.steering;
  _steer_x = cx;
  _steer_y = cy;
  // What we control (section 18.6): walking, or the vehicle we drive, by its scheme (a car's or a
  // boat's).
  out.driving = driving != 0;
  out.scheme = driving == 0 ? "walk" : (!ride_controls.empty() ? ride_controls : "car");
  if (out.scheme != _controls.scheme().id)
    _controls.set_scheme(ari::default_control_scheme(out.scheme));
  // Keys -> intent, only in Orbit: in Fly the same keys move the camera instead. The camera's held
  // set is dropped while the UI has the keyboard, so typing a name never walks. The scheme's keys
  // as the Controls window has them (their defaults until the document's load seeds them): any of
  // an action's keys held.
  const std::string keys_at = controls_path(*_view, out.scheme);
  const std::string pad_at = pad_path(*_view, out.scheme);
  for (const ari::control_action &a : ari::default_control_scheme(out.scheme).actions) {
    const std::string stored = ari::read_or<std::string>(app, keys_at + a.id, std::string());
    _controls.set_keys(a.id, stored.empty() ? a.binding.keys : ari::split_keys(stored));
    const std::string pad = ari::read_or<std::string>(app, pad_at + a.id, std::string());
    _controls.set_pad(a.id, pad.empty() ? a.binding.pad : ari::split_keys(pad));
  }
  const bool pad_on = _pad && _pad->connected();
  if (_pad && _pad->name() != _pad_name) {
    _pad_name = _pad->name();
    std::fprintf(stderr, "room: gamepad %s%s\n", pad_on ? "connected: " : "gone",
                 _pad_name.c_str());
  }
  _controls.update([&](const std::string &k) { return orbit_mode && cam.keyHeld(k); }, wall_dt,
                   orbit_mode && pad_on ? ari::control_resolver::pad_fn(
                                              [&](const std::string &n) { return _pad->input(n); })
                                        : ari::control_resolver::pad_fn());
  // The right stick turns the camera about us (look_*): right turns the view right, up looks up.
  double look_x = 0.0, look_y = 0.0;
  _controls.look_axes(look_x, look_y);
  out.pad_looking = orbit_mode && (look_x != 0.0 || look_y != 0.0);
  if (out.pad_looking) {
    const double turn = kPadLookDegS * std::max(0.0, wall_dt);
    const auto deg = [&](const char *leaf, double fallback) {
      return ari::read_or<double>(app, cam.stateName(leaf), fallback);
    };
    cvc::state &az = app.root()(cam.stateName("orbit.azimuth"));
    az.value(deg("orbit.azimuth", 0.0) - look_x * turn);
    cvc::state &el = app.root()(cam.stateName("orbit.elevation"));
    el.value(std::clamp(deg("orbit.elevation", 0.0) - look_y * turn,
                        deg("orbit.min_elevation", -89.0), deg("orbit.max_elevation", 89.0)));
  }
  // Played on the gamepad, we face where the camera looks, as under mouse look.
  out.pad_aims = orbit_mode && driving == 0 && _controls.from_pad();
  unsigned bit = 1;
  for (const ari::control_action &a : _controls.scheme().actions) {
    out.keys |= _controls.held(a.id) ? bit : 0u;
    bit <<= 1;
  }
  if (_controls.pressed("mouse_look"))
    cam.setMouseLookEnabled(!cam.mouseLookEnabled());
  double walk_f = 0.0, walk_r = 0.0;
  _controls.walk_axes(walk_f, walk_r);
  out.walking = driving == 0 && (walk_f != 0.0 || walk_r != 0.0);
  ari::avatar_intent &in = out.intent;
  if (out.look || out.pad_aims) {
    // We face where the camera looks, standing or walking: the mouse aims.
    double eye[3], focal[3], up[3];
    cam.getPose(eye, focal, up);
    _facing_yaw = heading_yaw(eye, focal);
    _facing_chosen = true; // back in drag to look, we keep facing where we last aimed
  } else if (!_facing_chosen && !out.walking) {
    // No facing of the user's own yet: track where the camera looks, so the first W walks into
    // the screen.
    double eye[3], focal[3], up[3];
    cam.getPose(eye, focal, up);
    _facing_yaw = heading_yaw(eye, focal);
    out.facing_default = true;
  }
  in.yaw = _facing_yaw;
  if (orbit_mode && driving == 0) {
    // As fast as the stick is pushed; a key is a full push. Run held: the controller's run_speed.
    const ari::avatar_controller &ctl = h.controller_of(self_pid);
    out.running = _controls.held("run");
    in = intent_from_axes(walk_f, walk_r, _facing_yaw,
                          out.running ? ari::controller_run_speed(ctl)
                                      : ari::controller_walk_speed(ctl));
    in.jump = _controls.held("jump");
    in.move.z = _controls.held("dive") ? -1.0 : 0.0; // a swimmer's dive (walker@2)
  } else if (driving != 0) {
    _controls.drive_axes(in); // the vehicle's: steer, throttle, brake
  }
  return out;
}

void walk_controls::follow(room_view &view, const ari::holon &h, const std::string &self_pid,
                           const input &in, double wall_dt) {
  if (!_cam || !_app)
    return;
  CameraController &cam = *_cam;
  cvc::app &app = *_app;
  // Third person: frame our avatar once, then keep the orbit centre on it.
  double p[3];
  if (!view.self_position(p))
    return;
  if (!_framed) {
    // Frame the world around you, not just you: arriving, you want to see who's here.
    cam.frameBounds(p[0] - 8.0, p[1] - 8.0, p[2], p[0] + 8.0, p[1] + 8.0, p[2] + 2.0);
    _framed = true;
  }
  const bool look = in.look;
  // Under mouse look the camera looks past us: at a point over our right shoulder and kAimAhead
  // down the way we face, so the crosshair marks where we aim, ahead of us, and clears our own
  // head. We face where the camera looks, so that point turns with us and the camera still turns
  // about us. Never more than a third of the orbit's distance ahead, so the camera stays behind
  // us; eased in and out as mouse look turns on and off.
  _aim_blend +=
      ((look ? 1.0 : 0.0) - _aim_blend) * (1.0 - std::exp(-std::max(0.0, wall_dt) / kAimEaseS));
  if (std::fabs(_aim_blend - (look ? 1.0 : 0.0)) < 1e-3)
    _aim_blend = look ? 1.0 : 0.0;
  // First person (the Controls window's, on by default): walking under mouse look, the camera is
  // at our eyes, a hair behind them, and we are hidden. The orbit's distance comes back as it was
  // when it ends.
  const bool first_person =
      look && !in.driving && ari::read_or<int>(app, cam.stateName("settings.first_person"), 1) != 0;
  if (first_person != _first_person) {
    _first_person = first_person;
    cvc::state &dist = app.root()(cam.stateName("orbit.distance"));
    if (first_person) {
      _third_distance = cam.orbitDistance();
      dist.value(kEyeBehind);
    } else if (_third_distance > kEyeBehind) {
      dist.value(_third_distance);
    }
  }
  const double over = first_person ? 0.0 : _aim_blend;
  const double ahead = over * std::min(kAimAhead, cam.orbitDistance() / 3.0);
  const double side = over * kShoulder;
  const double fx = std::cos(_facing_yaw), fy = std::sin(_facing_yaw); // right is (fy, -fx)
  const double rise = first_person ? kEyeShare * h.avatar_body_of(self_pid).height : kEyeHeight;
  const double c[3] = {p[0] + ahead * fx + side * fy, p[1] + ahead * fy - side * fx, p[2] + rise};
  if (std::fabs(c[0] - _orbit_center[0]) + std::fabs(c[1] - _orbit_center[1]) +
          std::fabs(c[2] - _orbit_center[2]) >
      1e-4) {
    cam.setOrbitCenter(c[0], c[1], c[2]);
    _orbit_center[0] = c[0], _orbit_center[1] = c[1], _orbit_center[2] = c[2];
  }
  if (std::fabs(p[2] - _floor_z) > 1e-3) { // we stand on the ground: the camera's floor
    cam.setOrbitFloor(p[2], kFloorClearance);
    _floor_z = p[2];
  }
  double eye[3], focal[3], up[3];
  cam.getPose(eye, focal, up);
  // Driving: the camera swings round behind the vehicle as it moves (a chase camera), unless the
  // mouse or a drag is turning it; parked, it orbits as you leave it.
  if (in.driving && !look && !in.steering && !in.pad_looking) {
    const cvc::physics::body_state car = h.state(self_pid);
    const cvc::physics::quat &q = car.rotation;
    const double heading =
        std::atan2(2.0 * (q.w * q.z + q.x * q.y), 1.0 - 2.0 * (q.y * q.y + q.z * q.z));
    const double speed = std::hypot(car.linear_velocity.x, car.linear_velocity.y);
    if (speed > kChaseSpeed) {
      constexpr double kPi = 3.14159265358979323846;
      const double off = std::remainder(heading - heading_yaw(eye, focal), 2.0 * kPi);
      const double k = 1.0 - std::exp(-std::max(0.0, wall_dt) / kChaseS);
      cvc::state &az = app.root()(cam.stateName("orbit.azimuth"));
      az.value(std::strtod(az.value().c_str(), nullptr) + off * k * 180.0 / kPi);
    }
  }
  // Looking straight up from just above the floor, the eye comes inside our own avatar: hide it
  // then, rather than show its inside.
  view.set_self_visible(
      !first_person &&
      (std::hypot(eye[0] - p[0], eye[1] - p[1]) >= kInsideRadius || eye[2] >= p[2] + kInsideTop));
}

} // namespace ariadne
} // namespace gl
} // namespace cvc

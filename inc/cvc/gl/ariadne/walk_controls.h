// walk_controls.h - the user's avatar from the keys, the mouse and a gamepad, and the camera that
// follows it (ARIADNE_WORLDS.md sections 18.6 and 18.11, OW7f).
//
// What a host does to walk its user's avatar, wherever the avatar's holon runs: a room client's
// (arigl's ConferenceSession, the relay's world predicted) or the host's own (local_user.h, the
// document's world in the host's local holon). Each frame, in two halves around the host's pump:
//
//   1. read(): the facing (a click on the floor, a drag that steers, mouse look, the gamepad's
//      look), the control scheme (walking, or the vehicle the user drives), its keys and pad as
//      the Controls window has them, and from them the intent the user asks for this frame. The
//      host decides what to do with it: a room client proposes it to the relay (rate-limited while
//      only the facing turns), a local host writes it for its own holon.
//   2. follow(): after the holon has stepped and room_view shows it, the camera on the avatar:
//      framed once, its orbit centre on it (over the shoulder under mouse look, at the eyes in
//      first person), its floor the ground under it, a chase behind a vehicle being driven, and
//      the avatar hidden when the eye is inside it.
//
// attach() takes the camera over for walking (the movement keys walk the avatar in Orbit, a drag
// on the floor steers, mouse look turns about the avatar); detach() gives it back as it was.

#pragma once

#include <cstdint>
#include <cvc/ariadne/avatar_sim.h> // avatar_intent
#include <cvc/ariadne/controls.h>   // control_resolver
#include <string>

namespace cvc {
class app;
namespace ariadne {
class holon;
} // namespace ariadne
namespace gl {
class CameraController;
class SceneRenderer;
class SdlGamepad;
namespace ariadne {
class room_view;

// Where a scheme's keys are, as the Controls window keeps them: walking's at
// <viewer>.avatar.keys.<action> (where they always were), the vehicles' at
// <viewer>.controls.<scheme>.<action>; each one key or more.
std::string controls_path(const SceneRenderer &view, const std::string &scheme);
// A scheme's gamepad bindings where they differ from its defaults (controls.h):
// <viewer>.pad.<scheme>.<action>, each one input or more.
std::string pad_path(const SceneRenderer &view, const std::string &scheme);

class walk_controls {
public:
  // Our walk keys ask for the controller's walk_speed (the room's rules: its params), this until
  // the rules say; with run held, its run_speed (controller_run_speed, world_rules.h).
  static constexpr double kWalkSpeed = 2.0; // m/s

  walk_controls();

  // Take CAM over for walking in VIEW's scene, with APP's state (the bindings, the camera's
  // settings): in Orbit the movement keys walk, a drag on the floor steers, mouse look turns about
  // the avatar, first person until the Controls window says otherwise. detach() puts the camera's
  // three switches back as attach() found them.
  void attach(cvc::app &app, CameraController &cam, const SceneRenderer &view);
  void detach();
  bool attached() const { return _cam != nullptr; }

  // The first gamepad plugged in (OW6b), or null (none, or the Controls window waits for a button
  // and it moves nothing).
  void set_gamepad(SdlGamepad *pad) { _pad = pad; }

  // What read() made of this frame's input.
  struct input {
    cvc::ariadne::avatar_intent intent; // what the user asks for
    unsigned keys = 0;        // the scheme's actions held, a bit each (in the scheme's order)
    bool look = false;        // mouse look, in Orbit
    bool pad_aims = false;    // played on the gamepad, walking: we face where the camera looks
    bool pad_looking = false; // the gamepad's look stick turned the camera
    bool steering = false;    // a drag on the floor steers
    bool walking = false;     // walking keys or stick held
    bool running = false;     // run held: the walk asks the controller's run_speed
    bool driving = false;     // the user drives a vehicle
    // No facing of the user's own yet: it followed the camera's heading this frame, a default
    // rather than an ask (a host that proposes on change proposes nothing for it).
    bool facing_default = false;
    std::string scheme; // "walk", or the vehicle's ("car", "boat", ...)
    // The facing moves every frame (mouse look, the pad, a steering drag, or driving): a host
    // that proposes rate-limits what only turns.
    bool turning() const { return look || pad_aims || pad_looking || steering || driving; }
  };

  // Half 1, once a frame before the host's pump. VIEW draws the avatars (the pick, our position);
  // H's controller gives the walk speed. DRIVING is the entity the user drives (0: walking) and
  // RIDE_CONTROLS its scheme ("" a car's). WALL_DT is the frame's wall time.
  input read(const room_view &view, const cvc::ariadne::holon &h, const std::string &self_pid,
             std::uint64_t driving, const std::string &ride_controls, double wall_dt);

  // Half 2, once a frame after VIEW's update: the camera on our avatar (see the header). LOOK and
  // the rest as read() returned them this frame; DRIVING as given to read().
  void follow(room_view &view, const cvc::ariadne::holon &h, const std::string &self_pid,
              const input &in, double wall_dt);

  // Our facing (radians about +Z from +X).
  double facing_yaw() const { return _facing_yaw; }
  // The facing is the user's own from a click, a drag or mouse look (until then it follows the
  // camera's heading while no movement key is held).
  bool facing_chosen() const { return _facing_chosen; }
  // The scheme in force and its keys' state (fired, held, progress), for a host that gets in and
  // out of vehicles.
  const cvc::ariadne::control_resolver &controls() const { return _controls; }
  // Whether the camera is at our eyes (first person under mouse look).
  bool first_person() const { return _first_person; }

private:
  cvc::app *_app = nullptr;
  CameraController *_cam = nullptr;
  const SceneRenderer *_view = nullptr;
  SdlGamepad *_pad = nullptr;
  // The camera's switches as attach() found them.
  bool _was_drag_steers = false, _was_orbit_keys = true, _was_look_orbits = false;
  cvc::ariadne::control_resolver _controls;
  std::string _pad_name; // the one logged as connected (log on change)
  double _facing_yaw = 0.0;
  bool _facing_chosen = false;
  bool _steer_held = false; // a steering drag was held last frame
  int _steer_x = 0, _steer_y = 0;
  bool _framed = false; // the camera framed on our avatar once
  double _orbit_center[3] = {0.0, 0.0, 0.0};
  double _aim_blend = 0.0; // 0 = the pivot on us, 1 = over the shoulder, ahead
  bool _first_person = false;
  double _third_distance = 0.0;
  double _floor_z = -1e300; // the floor last given to the camera
};

} // namespace ariadne
} // namespace gl
} // namespace cvc

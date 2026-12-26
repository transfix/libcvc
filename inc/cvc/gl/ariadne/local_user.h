// local_user.h - the user walking in the document's own world, with no relay (ARIADNE_WORLDS.md
// section 18.11, OW7f).
//
// A drawn host runs its document's world in a local server-role holon (world_worker, OW7e). The
// user is a participant of that holon, not a client of it: with nothing between them there is
// nothing to predict. local_user serves them through a room tree on the host's own app, as a relay
// serves its clients, so the room's verbs, the Avatar window and a document's own (room-set-intent
// ...) see the same keys they do in a room:
//
//   - at start: the rules (the document's world: avatars:, AppRuntime::avatar_rules) published to
//     the room and the holon's spawns set from them, and the user joined (room_join);
//   - each frame, under the world's lock, after the frame has stepped the holon: the user's intent
//     from walk_controls written to the room when it changes (untimed: the holon takes it at
//     once), server_pump without advancing (the roster and intents in; poses, reserves and motion
//     out), room_view drawing the avatars from the holon, and the camera following the user.
//
// room_view draws only the avatars here: the document's scene is the world they walk in, drawn by
// the document, and its vehicles with it. The room's own scene and the relay's world are a
// client's. A document that also joins a relay keeps the two apart (the hand-over is later).

#pragma once

#include <cvc/ariadne/avatar_sim.h> // avatar_intent
#include <cvc/gl/ariadne/walk_controls.h>
#include <memory>
#include <string>

namespace cvc {
class app;
namespace physics {
struct body_state;
} // namespace physics
namespace ariadne {
class world_worker;
struct world_rules;
} // namespace ariadne
namespace gl {
class CameraController;
class SceneRenderer;
class SdlGamepad;
namespace ariadne {
class room_view;

class local_user {
public:
  // The room local_user serves the user through, on the host's app.
  static constexpr const char *kRoom = "local";

  // The user PID (NAME their display name) walking in WORKER's holon under RULES, drawn in VIEW,
  // CAM following them. APP is the host's (the world's). Takes the camera over until destroyed.
  // Made and stepped under the world's lock; destroyed only just before WORKER (it leaves the
  // holon's participant to go with the holon). START, when given, is where they stand (their feet:
  // the hand-over back from a relay, ARIADNE_WORLDS.md section 18.11), else a spawn, or where a
  // user made before left them; AT_SPAWN puts that one at a spawn too (back from another
  // document's room, whose poses mean nothing here).
  local_user(cvc::app &app, SceneRenderer &view, CameraController &cam,
             cvc::ariadne::world_worker &worker, const cvc::ariadne::world_rules &rules,
             std::string pid = "you", std::string name = std::string(),
             const cvc::physics::body_state *start = nullptr, bool at_spawn = false);
  ~local_user();
  local_user(const local_user &) = delete;
  local_user &operator=(const local_user &) = delete;

  // Once a frame, after the frame stepped the world, under the world's lock (world_worker::lock;
  // AriRuntime holds it for the frame).
  void step(double wall_dt);

  // The first gamepad plugged in, or null.
  void set_gamepad(SdlGamepad *pad) { _walk.set_gamepad(pad); }

  const std::string &pid() const { return _pid; }
  const cvc::ariadne::world_worker &worker() const { return _worker; }
  room_view &view() { return *_view; }
  const walk_controls &controls() const { return _walk; }
  // The intent last written for the user (what the keys asked for).
  const cvc::ariadne::avatar_intent &intent() const { return _written; }

private:
  cvc::app &_app;
  cvc::ariadne::world_worker &_worker;
  std::string _pid;
  walk_controls _walk;
  std::unique_ptr<room_view> _view;
  cvc::ariadne::avatar_intent _written; // the intent last written to the room
  bool _wrote = false;
};

} // namespace ariadne
} // namespace gl
} // namespace cvc

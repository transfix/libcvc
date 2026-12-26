// local_user.cpp - the user walking in the document's own world, with no relay (see the header).

#include <cmath>
#include <cvc/ariadne/conference/room_intrinsics.h> // room_join, room_leave
#include <cvc/ariadne/conference/room_rules.h>      // write_room_rules
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/holon_sync.h> // server_pump, write_intent, read_driving
#include <cvc/ariadne/world_rules.h>
#include <cvc/ariadne/world_worker.h>
#include <cvc/core/app.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/ariadne/local_user.h>
#include <cvc/gl/ariadne/room_view.h>

namespace cvc {
namespace gl {
namespace ariadne {

namespace ari = cvc::ariadne;

namespace {
bool same_intent(const ari::avatar_intent &a, const ari::avatar_intent &b) {
  const auto eq = [](double x, double y) { // none (NaN) is none
    return std::isnan(x) == std::isnan(y) && (std::isnan(x) || x == y);
  };
  return a.move.x == b.move.x && a.move.y == b.move.y && a.move.z == b.move.z && a.yaw == b.yaw &&
         eq(a.steer, b.steer) && eq(a.throttle, b.throttle) && eq(a.brake, b.brake) &&
         a.jump == b.jump;
}
} // namespace

local_user::local_user(cvc::app &app, SceneRenderer &view, CameraController &cam,
                       ari::world_worker &worker, const ari::world_rules &rules, std::string pid,
                       std::string name, const cvc::physics::body_state *start, bool at_spawn)
    : _app(app), _worker(worker), _pid(std::move(pid)) {
  // The rules every holon in the room reads (server_pump's sync_rules), and where the user starts
  // (the document's world: spawns:, which the server alone uses).
  ari::conference::write_room_rules(app, kRoom, rules);
  worker.local_holon().set_avatar_spawns(rules.spawns);
  if (start) { // placed before the join, so server_pump does not spawn them
    ari::holon &h = worker.local_holon();
    if (h.has_participant(_pid))
      h.override_state(_pid, *start);
    else
      h.add_participant(_pid, /*local=*/false, *start);
  } else if (at_spawn && worker.local_holon().has_participant(_pid)) {
    ari::holon &h = worker.local_holon();
    h.override_state(_pid, h.spawn_for(_pid)); // not where a user made before left them
  }
  ari::conference::room_join(app, kRoom, _pid, name.empty() ? _pid : name);
  _view = std::make_unique<room_view>(view, app, kRoom, _pid, view.scene().getStatePrefix());
  _walk.attach(app, cam, view);
}

local_user::~local_user() {
  _walk.detach();
  _view.reset(); // its markers out of the scene
  // Out of the room. The holon is not touched (a worker's thread may be stepping it): its owner
  // destroys this just before the worker, and the participant goes with the holon.
  ari::conference::room_leave(_app, kRoom, _pid);
}

void local_user::step(double wall_dt) {
  ari::holon &h = _worker.local_holon();
  // What we control: walking, or a vehicle the room says we drive (its keys a car's until the
  // world's entities say; getting in and out here is later).
  const std::uint64_t driving = ari::read_driving(_app, kRoom, _pid);
  const walk_controls::input in = _walk.read(*_view, h, _pid, driving, std::string(), wall_dt);
  // Written when the user asks for something else: untimed, the holon takes it at once. A
  // document that drives us itself (room-set-intent) is overruled only by a change of ours.
  if (!_wrote || !same_intent(in.intent, _written)) {
    ari::write_intent(_app, kRoom, _pid, in.intent);
    _written = in.intent;
    _wrote = true;
  }
  // The roster and the intents into the holon, its poses out; the frame stepped it.
  ari::server_pump(h, _app, kRoom, wall_dt, /*write_poses=*/true, /*pose_heartbeat_s=*/1.0,
                   /*advance=*/false);
  _view->update(h, wall_dt, nullptr);
  _walk.follow(*_view, h, _pid, in, wall_dt);
}

} // namespace ariadne
} // namespace gl
} // namespace cvc

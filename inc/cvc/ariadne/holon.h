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

#ifndef __CVC_ARIADNE_HOLON_H__
#define __CVC_ARIADNE_HOLON_H__

#include <array>
#include <cstdint>
#include <cvc/ariadne/avatar_physics.h>
#include <cvc/ariadne/avatar_sim.h>
#include <cvc/ariadne/humanoid_pose.h>
#include <cvc/ariadne/section.h> // section_stamp
#include <cvc/ariadne/vehicle_dynamics.h>
#include <cvc/ariadne/vehicle_kinematics.h>
#include <cvc/ariadne/world_rules.h> // world_rules
#include <cvc/core/clock_driver.h>
#include <cvc/core/namespace.h>
#include <cvc/core/world_clock.h>
#include <cvc/physics/body.h>
#include <cvc/physics/flow_velocity.h>
#include <cvc/physics/pose_tracker.h>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
namespace ariadne {

class SceneWorld;
class arena_world;

// ----------------
// cvc::ariadne::holon (H1 slice 3)
// ----------------
// A holon is a server-authoritative, client-replicable bundle of ONE world_clock
// and the participant avatars that live on it. It is the object the roadmap's §5h
// names: the server drives the clock and owns every avatar's authoritative pose; a
// client runs a replica -- it PREDICTS its own avatar locally (slice 2) and
// RECONCILES to the authoritative state when it arrives, and INTERPOLATES peers.
//
// This slice is the headless clock + avatar-pose core. The holon owns its own
// world_clock and cvc::clock_driver BY VALUE (never the app-global clock, so two
// holons in one process never fight over time), and it drives avatar integration
// as a clock_driver STEP observer and presentation as a FRAME observer -- the same
// step-then-present shape tick_scene uses. The shared SCENE geometry, the Jolt
// cvc::physics::world (replacing the linear avatar_sim behind the same shape), and
// the cvcGL rendering of all this layer on top in later slices; none of that is
// here, so the model stays headless and deterministically testable.
//
// Authority (slice 4 adds the verb path): a client NEVER writes another avatar's
// pose; it writes only its own intent, the server validates/vetoes/overrides and
// is the sole writer of the authoritative pose, and the client respects that on
// reconcile. This class embodies that split -- set_intent on a client only drives
// its own (local) avatar's prediction; apply_authoritative is how the server's
// word reaches the client.

enum class holon_role { server, client };

struct holon_config {
  // A holon is advanced at its HOST's cadence, not a render loop's: arisrv pumps its server holon
  // at ~5 Hz (24 quanta due per advance at 120 Hz) and a throttled browser tab may run at 10 fps.
  // world_clock's default catch-up cap (8 quanta, sized for a 60+ Hz frame loop) would silently
  // drop the rest -- running the room's avatars, and its tick, at a third of real time -- so a
  // holon's clock allows 0.5 s of catch-up per advance.
  holon_config() { clock.max_steps_per_advance = 60; }

  cvc::world_clock::config clock; // the holon's own quantum / scale / mode
  double reconcile_tol = 0.05;    // metres; the client's snap threshold (slice 2)
  // CLIENT: a predicted vehicle is placed again from a sample also when its heading or its
  // velocity is off what was predicted for that tick by more than these (rad, m/s), not only its
  // place (OW5r): a heading a little off, its place still within reconcile_tol, carries it off
  // line.
  double reconcile_yaw_tol = 0.01;
  double reconcile_speed_tol = 0.05;
  // CLIENT: how far (in ticks) the replica's clock may drift from the server's tick before
  // apply_authoritative re-aligns it. 60 = 0.5 s at the default 120 Hz. See apply_authoritative.
  std::uint64_t max_skew_ticks = 60;
  // CLIENT: a sample older than the newest one applied, from any participant, is no clock reading
  // unless it is more than this many ticks older: a restarted relay, whose ticks start again near
  // zero. 1200 = 10 s at the default 120 Hz, client_pump's window for a departed peer's leftover
  // pose. See apply_authoritative.
  std::uint64_t stale_reading_ticks = 1200;
  // CLIENT with a lead (set_lead_ticks > 0): how far the replica may fall BEHIND its lead target
  // (late inputs: the server would apply them after their tick, a correction each time) or run
  // AHEAD of it (only delays what peers see) before it re-aligns.
  std::uint64_t lead_slack_behind_ticks = 6;
  std::uint64_t lead_slack_ahead_ticks = 24;
  // CLIENT with a lead: a drift past the slack but within max_skew_ticks is closed by SLEWING the
  // replica's clock -- running it this fraction faster (behind) or slower (ahead) than its scale --
  // until it is within a tick of the target, instead of seeking, which drops the local avatar's
  // logged inputs (the next sample then snaps it back a round trip: a visible jump). A lead moves
  // with the round trip, so this is the common case. 0.05 closes 6 ticks in about a second; 0
  // always seeks.
  double lead_slew = 0.05;
  // CLIENT peers (display_pose): each is played out from a buffer of its samples on the server's
  // timeline, a delay behind its newest: the time between samples plus `peer_jitter_margin` times
  // how much later than the earliest they arrive, so a late one rarely leaves the buffer dry.
  //
  // The longest time between samples the delay covers, in ticks. The relay steps the room every
  // 6 and pushes a far peer every 24 (room_aoi), a step late at worst; a still peer's heartbeat
  // gap is not a walk (its first sample after standing still is walked in over one interval).
  std::uint64_t max_peer_span_ticks = 30;
  double peer_jitter_margin = 1.5;
  std::uint64_t peer_max_delay_ticks = 48; // 400 ms: the most a peer is shown behind its newest
  // The time between samples assumed until it is measured: the relay's room step (60 Hz: 2 ticks).
  std::uint64_t peer_interval_ticks = 2;
  // Past its newest sample (a late one), a peer carries on along that sample's velocity for at
  // most this long, then holds.
  std::uint64_t peer_max_extrapolate_ticks = 24;
  // A change of course a new sample brings (one late, or after an extrapolation it disagrees
  // with) eases out with this time constant, in seconds, instead of jumping; one of more than
  // peer_snap_distance metres (a teleport, a respawn) is shown at once.
  double peer_smoothing_s = 0.1;
  double peer_snap_distance = 2.0;
  // How fast the playout delay follows a change (more jitter, a new route): the peer's clock runs
  // at most this fraction faster or slower than real time while it does.
  double peer_retime = 0.1;
  // SERVER: how far ahead of its own tick a stamped intent may be (queue_intent); a stamp
  // further out (a client whose clock is off) takes effect at once instead of waiting.
  std::uint64_t max_intent_lead_ticks = 240;
  // Rigid-body avatars in a Jolt world (avatar_world): mass, inertia, gravity, collisions with
  // each other and the room's statics (set_statics). Off = the kinematic avatar_sim (no
  // collisions). A build without the Jolt backend falls back to avatar_sim with a warning
  // (physics() reports which is running).
  bool physics = false;
  // The world's rules (world_rules.h) until its sections say otherwise (set_physics and the rest):
  // the avatars' body and controller, the veto's max_speed and allow_vertical, the energy budget
  // every controller spends under (§5k), gravity. A room's holons take the room's from its tree
  // (holon_sync), the relay's and each client's alike.
  world_rules rules;
  // HUMANOID@1 (ARIADNE_WORLDS.md section 18.12): where the robot's model is, the MuJoCo
  // Menagerie (its unitree_g1/scene.xml); empty, wherever find_mujoco_menagerie finds one. A holon
  // that finds none, or a build without MuJoCo, walks humanoid@1's avatars as walker@1's boxes, and
  // says so on stderr.
  std::string mujoco_menagerie;
  // CLIENT: predict the local avatar with its full model (the robot in MuJoCo, as the server runs
  // it), corrected to the server's poses, rather than with the walker's box (the default). The
  // owner's choice (2026-12-04): possible for better prediction, not the default. MuJoCo is
  // deterministic only within one build, so a client's robot drifts from the server's and is
  // corrected like any prediction. A server and a host's local holon always run the full model.
  bool humanoid_prediction = false;
  // SERVER with physics: an avatar with no ground beneath it (ground_at) respawns (spawn_for)
  // once it is below this z, or `respawn_depth` metres below where it last stood, whichever
  // comes first. An avatar over ground never respawns, however low that ground is (a valley, a
  // seabed), and one that walked off a city's edge high above 0 comes back after a short fall.
  double respawn_below_z = -10.0;
  double respawn_depth = 10.0;
};

// CFG on a clock of HZ ticks a second (a world's rate, cvc::sim_rate_valid: a room's, room_clock):
// its quantum 1/HZ, and every span it counts in ticks -- the catch-up, the windows above, all sized
// for the default 120 Hz -- the same time at HZ as at CFG's own quantum, at least one tick each.
// At 60 Hz max_skew_ticks 60 (0.5 s) becomes 30. Throws std::invalid_argument for another HZ.
holon_config holon_config_at(holon_config cfg, double hz);

// HUMANOID@1: the MuJoCo Menagerie a host runs the robot from. GIVEN when it is not empty (the
// host's setting: holon_config::mujoco_menagerie, the app property kMujocoMenagerieProperty that
// arisrv --mujoco-menagerie sets); else the CVC_MUJOCO_MENAGERIE environment variable's (a web
// page's config env:); else, when it holds unitree_g1/scene.xml, the one installed beside the
// program (<its directory>/../share/mujoco-menagerie, a cvcpkg prefix's layout); else empty.
std::string find_mujoco_menagerie(const std::string &given = std::string());
// The app property a host's own Menagerie setting is kept in (cvc::app::properties), which the
// hosts' local holons (world_worker::options::mujoco_menagerie) take.
inline constexpr const char *kMujocoMenagerieProperty = "system.mujoco_menagerie";

// The world's four rules sections, as a holon takes them (holon::set_physics and the rest).
enum class rules_section : int { physics = 0, archetypes, policy, controllers };

class holon {
public:
  explicit holon(holon_role role, holon_config cfg = holon_config{});

  // Non-copyable and non-movable: the clock_driver observers capture `this` and
  // _driver holds a reference to _clock, so a moved holon would dangle both. This
  // is already implicit (world_clock's mutex deletes the defaults), but the
  // explicit deletes pin the invariant against a future refactor that makes the
  // clock movable.
  holon(const holon &) = delete;
  holon &operator=(const holon &) = delete;
  holon(holon &&) = delete;
  holon &operator=(holon &&) = delete;

  holon_role role() const noexcept { return _role; }
  cvc::world_clock &clock() noexcept { return _clock; }
  const cvc::world_clock &clock() const noexcept { return _clock; }
  cvc::clock_driver &driver() noexcept { return _driver; }
  std::uint64_t tick() const { return _clock.tick(); }

  // Register a participant. `local` marks the CLIENT's own avatar (predicted); on a
  // server every participant is authoritative, and on a client a non-local
  // participant is an interpolated peer.
  //
  // POSE_KNOWN = false (CLIENT): `start` is a placeholder, not a pose -- the host saw the
  // participant in the roster before its first authoritative sample. It is a member like any
  // other, but pose_known() stays false until apply_authoritative brings that sample, so a
  // renderer can leave it undrawn. With physics a non-local one has no kinematic body until then
  // (one held at the placeholder would be an invisible obstacle, at the origin, inside the room's
  // reference object); the first sample creates it there. The local avatar keeps its body (its
  // prediction steps it). A server ignores the flag: it is the authority, so every pose it holds
  // is known.
  void add_participant(const std::string &pid, bool local = false,
                       const cvc::physics::body_state &start = cvc::physics::body_state{},
                       bool pose_known = true);
  // CLIENT: the newest server tick seen from `pid` is remembered when it is removed (left_tick).
  void remove_participant(const std::string &pid);
  bool has_participant(const std::string &pid) const;
  // Whether `pid` is this client's own, predicted avatar (added with local); false for a peer, an
  // unknown pid, and on a server.
  bool is_local(const std::string &pid) const;
  // CLIENT: the newest server tick seen from `pid` before it was last removed, until a sample of
  // it is applied again; 0 otherwise. The pose subtree a departed peer leaves behind in the room
  // tree carries a tick no newer, so the host (client_pump) can tell it from a pose for its rejoin.
  std::uint64_t left_tick(const std::string &pid) const;
  // Every registered pid, in pid order: the participants, not the world's people (people()).
  std::vector<std::string> participants() const;
  // SERVER with a world attached: the world's people (WorldPeople, ARIADNE_WORLDS.md section 18.4,
  // OW3), each a body in the world under pid world_person_pid(id), in pid order. The holon runs
  // them as it runs its participants (their drives, the energy books, a respawn when one falls off
  // the world, the cars' braking and contacts), with the intents their navigator gives: their
  // bodies come and go with the world's people (SceneWorld::people), at their starts, on the
  // ground there, and go back to them when their navigator puts them back (a new ground, a
  // restart). They are no one's: a pid's own functions (state, energy, display_pose, ...) answer
  // for them, and set_intent is overruled by their navigator at the next step.
  std::vector<std::string> people() const;
  // (On a client, the people a host registered under their pids, as client_pump registers the
  // room's people: peers it plays out, never predicts.)

  // Whether `pid`'s pose is real: it was added with pose_known, or a sample has arrived since.
  // False for an unknown pid.
  bool pose_known(const std::string &pid) const;
  // Whether `pid` has a rigid body in the physics world. False without physics, for an unknown
  // pid, and for a client peer whose pose is not known yet.
  bool has_body(const std::string &pid) const;

  // Set a participant's latest intent. Server: the validated input it integrates
  // into the authoritative pose, from the next quantum on (any queued stamped
  // intents are dropped). Client: only the LOCAL avatar's own input (a non-local
  // pid is ignored -- a client cannot drive a peer). Either way the intent passes
  // sanitize_intent first.
  void set_intent(const std::string &pid, const avatar_intent &in);
  // PID's intent now (the last set_intent, or the queued one in force); false for an unknown pid.
  bool intent(const std::string &pid, avatar_intent &out) const;
  // SERVER: the same with its stamp (queue_intent's; 0 for set_intent's). False, too, for a
  // participant none of whose intents has taken effect in this holon.
  bool intent(const std::string &pid, avatar_intent &out, std::uint64_t &stamp) const;
  // SERVER: forget PID's intents, the one in force and the queued ones, as if it had proposed none.
  void drop_intents(const std::string &pid);

  // The server's VETO over a proposed intent (§5h propose -> veto -> override), under the policy
  // in force now: a non-finite move is no move, a non-finite yaw faces +X, the vertical is dropped
  // unless allow_vertical, the horizontal speed is capped at max_speed and the yaw is wrapped to
  // [-pi, pi]. An honest client applies the same rule to its own prediction, so it agrees with
  // what the server will integrate (no correction); a client that asks for more is overruled on
  // reconcile. The holon keeps an intent with only its non-finite parts fixed and applies the
  // policy's parts at each step, under the policy in force at that step's tick: an intent proposed
  // before a policy change and stepped after it is held to the new one, on the relay and in a
  // client's prediction and replay alike. The policy is the avatar's controller's
  // (world_rules::policy_of): this one is the room's person's; each participant's intent is held
  // to its own person's.
  avatar_intent sanitize_intent(const avatar_intent &in) const;
  // SERVER: how many intents the veto has changed (each under its participant's policy).
  std::uint64_t vetoes() const noexcept { return _vetoes; }

  // SERVER OVERRIDES (§5h): the authority acts on an avatar at will, and the result
  // replicates like any authoritative pose (the owning client reconciles to it).
  // Teleport `pid` to `feet` (pose + velocities). False for an unknown pid or on a
  // client holon.
  bool override_state(const std::string &pid, const cvc::physics::body_state &feet);
  // Re-mass `pid` (kg, finite and > 0). Physics only: false without a world, for an
  // unknown pid, a bad mass, or on a client holon.
  bool set_mass(const std::string &pid, double kg);

  // SERVER: a participant's intent STAMPED with the tick the client applied it from
  // in its prediction. It takes effect at that tick -- so the authoritative pose
  // matches the prediction exactly when it arrives in time (the client runs ahead by
  // its lead, set_lead_ticks) -- or at once when it arrives late (that tick is
  // already integrated) or stamped too far ahead (max_intent_lead_ticks). Re-queueing
  // the stamp already queued last is a no-op, so a host may re-read the tree every
  // frame. A client holon ignores this.
  void queue_intent(const std::string &pid, const avatar_intent &in, std::uint64_t tick);

  // Whether avatars are rigid bodies in a Jolt world (holon_config::physics, and a build that
  // has the backend).
  bool physics() const noexcept { return _world != nullptr; }

  // ONE WORLD (ARIADNE_WORLDS.md section 18.2). SERVER with physics: run WORLD -- a server
  // document's SceneWorld, its statics, vehicles and other bodies -- as this holon's one physics
  // world. The avatars move into it, where they stood, and leave the holon's own world; from then
  // on WORLD steps on this holon's clock (SceneWorld::follow from the holon's step), with each
  // avatar driven just before each of its steps, so a car shoves an avatar and an avatar stops what
  // it is heavy enough to stop. The room's statics (set_statics) are kept but not used: the
  // scene's bodies are the statics. Its host stops stepping WORLD itself
  // (AppRuntime::set_world_external). WORLD's step must be the holon's quantum. If its owner
  // replaces its physics world (a restart), the avatars follow, from where they were last.
  //
  // Null detaches: the avatars go back to a world of the holon's own, with the room's statics.
  // False (with WHY) on a client, without physics, or for a world on another step; the holon is
  // then as it was. WORLD must outlive the holon, or be detached first.
  bool attach_world(SceneWorld *world, std::string *why = nullptr);
  SceneWorld *attached_world() const noexcept { return _scene; }

  // ONE ARENA (ARIADNE_CANVAS_CV10.md 6.3, BK3a). SERVER, with physics or without: run ARENA, a
  // game whose rules are its own, in place of the avatars' world. Each quantum steps it once, with
  // the intent in force at that tick (queue_intent) of everyone it has seated; nothing else is
  // stepped, no participant has a body, and state() is where it stood when the arena came, or was
  // added since, until override_state moves it. The arena takes this
  // holon's tick and rate and keeps its game, so a holon built again goes on with it. The quantum
  // must be a rate it runs at (arena_world::rate_runs). server_pump reads and writes its leaves
  // (conference/room_arena.h) in place of the avatars'.
  //
  // Null detaches: everyone is back in the avatars' world, at a spawn point; the room's arena
  // leaves stay as they were (conference::clear_room_arena removes them). False (with WHY) on a
  // client, with a world attached, or at another rate; the holon is then as it was. ARENA must
  // outlive the holon, or be detached first.
  bool attach_arena(arena_world *arena, std::string *why = nullptr);
  arena_world *attached_arena() const noexcept { return _arena; }

  // SERVER: where avatars start and come back (ARISRV_SCENES.md, SC1). The points of SPAWNS that
  // serve avatars -- archetype "", "avatar" or one of the rules' avatar archetype ids, and world
  // "" or the one the attached world has on -- taken by its policy: `fixed` the first, `random`,
  // `round_robin`, or `nearest_free` the first no other avatar stands within 1.5 m of (else
  // random). With none, the points are read off the attached world's ground
  // (open_ground_spawn_points over SceneWorld::vehicle_ground's grid): eight open, dry, gentle
  // spots nearest the world's middle (the origin, or the grid's centre when the origin is off it),
  // clear of buildings, each where a ray down lands on the ground, made again each time the ground
  // changes (ground_rev). Only with no grid either (no world attached, or a world not loaded yet)
  // does the 4 m golden-angle ring round the origin serve, and then an avatar that fell off the
  // world comes back where it joined. Either way the feet go on the ground there (ground_at), so
  // a joiner on a generated world or a city stands on it rather than inside it or on a roof. The
  // relay gives it the document's world: spawns: (the room carries no spawns).
  void set_avatar_spawns(const spawn_rules &spawns);
  const spawn_rules &avatar_spawns() const noexcept { return _avatar_spawns; }
  // Where the next avatar starts, or where PID comes back: as above, its feet on the ground.
  cvc::physics::body_state spawn_for(const std::string &pid);
  // An avatar's start at (X, Y), facing HEADING degrees from +x, its feet on the ground there as
  // spawn_for's: where a joiner from the same world asked to start (spawn_near, holon_sync.h).
  cvc::physics::body_state placed(double x, double y, double heading) const;
  // SERVER with physics: the height of the first static surface straight down from (x, y, Z_FROM)
  // -- a terrain, a building, a floor; never a body with mass (an avatar, a dynamic vehicle) or one
  // in motion. A kinematic body standing still counts as ground (the physics world tells static
  // from kinematic only by motion). False when there is none below, or no physics.
  bool ground_at(double x, double y, double z_from, double &z) const;

  // GENERIC ENTITIES (ARIADNE_WORLDS.md section 18.4). Every thing that moves in the holon's world,
  // one table: each participant's person, and the attached world's entities (its vehicles, boats).
  struct entity {
    // "p:<pid>" for a participant's person, "n<id>" for one of the world's people (people()),
    // "e<id>" for a world entity
    std::string id;
    std::string kind;       // "person" (a world person's: its archetype), or the entity's archetype
    std::string controller; // what turns an intent into forces: its walker, or its plant
    // Who supplies the intent: "participant:<pid>", or the entity's own controller as its spec
    // names it (nav@1, external, none); a person no one drives is its participant's; a world
    // person's is its driver (nav@1, none).
    std::string driver;
    std::string owner;    // "server", or the participant's pid
    std::string policy;   // nav@1's policy (a .cvcnav), "" the default
    bool in_world = true; // a body in the physics world now (a person driving a vehicle: false)
    cvc::physics::body_state state; // a person's feet, an entity's chassis centre
  };
  std::vector<entity> entities() const;

  // SERVER with a world attached: participant PID drives world entity ENTITY (its id in the
  // world's WorldVehicles), or nothing with 0. Driving, the participant's intent's drive axes
  // (avatar_intent::steer, throttle, brake) replace the entity's controller's command: after each
  // step, from the intent in force at that step's tick and the vehicle as the step left it
  // (drive_command), for the navigator's next tick to take -- so a client can run the same steps
  // (predict_vehicle). Its person
  // leaves the world (its feet and reserve kept), and its state() and display_pose() are the
  // vehicle's. Getting out, the person comes back at a clear point beside the vehicle, and the
  // vehicle goes back to its controller. False (with WHY) on a client, with no world or no such
  // pid or entity, or for an entity someone else drives; nothing changes then. A participant
  // removed while driving gets out first.
  bool set_driver(const std::string &pid, std::uint64_t entity, std::string *why = nullptr);
  // The world entity PID drives, 0 for none (or an unknown pid).
  std::uint64_t drives(const std::string &pid) const;
  // SERVER: a participant's own ask to get in (section 18.6; the room's drive request): set_driver
  // under the world's rules. ENTITY's archetype must be drivable, and PID's person within its
  // reach (metres from its feet to the vehicle's chassis box, in plan). 0 gets out, always.
  bool get_in(const std::string &pid, std::uint64_t entity, std::string *why = nullptr);

  // SERVER: participant PID's avatar archetype (the world's avatars: archetypes:, by id; "" the
  // first). One that is another person is PID's body and controller from now on (avatar_body_of,
  // controller_of; section 18.12: a G1 on humanoid@1 among people on walker@2), made again where
  // it stands. One that is a vehicle (avatar_archetype::vehicle) is PID's body (section 18.6,
  // OW6c): the server spawns that vehicle where PID's person stands, facing its way, and seats PID
  // in it for good -- its person leaves the world as when it gets in, get_in refuses it any other
  // vehicle and getting out, and the vehicle goes when PID leaves the room. Back to a person, it
  // stands beside its vehicle, which goes. False (with WHY) on a client, for an unknown pid or
  // archetype, a vehicle with no world to spawn it in, or one the world will not spawn; nothing
  // changes then.
  bool set_archetype(const std::string &pid, const std::string &archetype,
                     std::string *why = nullptr);
  // PID's archetype as set_archetype (or take_archetype) last took it ("" until then: the first).
  std::string archetype_of(const std::string &pid) const;
  // CLIENT: PID's archetype as the server ruled it (archetype_status; "" the first), so that its
  // avatar here is that person: the local participant's prediction runs its body and controller,
  // and a peer's box the local one meets is its body. A vehicle's id leaves it the room's person
  // (the server seats it, and it gets out as that). client_pump does this for every participant.
  // False on a server, or for an unknown pid.
  bool take_archetype(const std::string &pid, const std::string &archetype);
  // The world entity that is PID's body (0: PID is a person).
  std::uint64_t embodies(const std::string &pid) const;

  // What a driven vehicle can do, which a driver's drive axes are shares of (avatar_intent): its
  // steering lock (rad), its acceleration and braking (m/s^2; a boat's max_decel is its
  // propeller astern), and whether it floats (a boat: no brakes).
  struct drive_envelope {
    double max_steer = 0.6, max_accel = 3.0, max_decel = 7.0;
    bool floats = false;
  };
  // Faster than this forward (m/s), a car's reverse brakes first.
  static constexpr double kRollingForward = 0.5;
  // A driver's drive axes as the vehicle's command, for a vehicle at SPEED (m/s along its heading)
  // commanded every DT s: steer times the lock; a brake toward a stop within DT and no further, at
  // most its share of max_decel (a boat: none); throttle forward its share of max_accel; reverse,
  // a boat's propeller astern (its share of max_decel), a car braking while it rolls forward faster
  // than kRollingForward and backing up from there (its share of max_accel). None is 0. The
  // command is entity_intent's: steer in rad (+ left), accel in m/s^2 along the heading.
  struct drive_cmd {
    double steer = 0.0, accel = 0.0;
  };
  static drive_cmd drive_command(const avatar_intent &in, const drive_envelope &env, double speed,
                                 double dt);

  // With physics: the room's static objects (the ground, the cube, ...), from the room scene at
  // STAMP (scene_stamp; a pump compares it to the tree's). Avatars stand still until the first
  // set_statics with a written stamp (there is nothing to stand on). WATER: the world's water
  // with them (OW5j: world_replica's), which a boat's model floats on, and the avatars too in a
  // world of the holon's own (OW9a: a dynamic avatar floats and is dragged in it as in the relay's
  // world, the water of each tick's step in a replay as set_water keeps it by tick). An attached
  // world (attach_world) has its own water.
  void set_statics(const std::vector<avatar_static> &statics, const section_stamp &stamp,
                   const std::vector<cvc::physics::field> &water = {});
  // ... at REVISION of no epoch (a host with no room tree).
  void set_statics(const std::vector<avatar_static> &statics, std::uint64_t revision,
                   const std::vector<cvc::physics::field> &water = {});
  const section_stamp &statics_stamp() const noexcept { return _statics; }

  // THE WORLD'S RULES (world_rules.h; ARIADNE_WORLDS.md §3): four sections, each from its
  // activation tick on. The holon keeps them by tick, and every step -- the server's, a client's
  // prediction, and a client's replay -- runs under the rules in force at that step's tick: the
  // avatars' body (a change re-creates their bodies, keeping where they stand), gravity, the
  // veto, the energy policy and the controller.
  //
  // STAMP says which version of the section this is (room_rules.h writes it; a pump passes it
  // along). A section's first version, and its first of a new epoch, is in force from the start:
  // what came before it is unknown. A new epoch (a restarted relay) also drops the old run's
  // schedule. A later version of the same epoch takes effect at its stamp's `at`, or at once when
  // `at` is 0. A SERVER whose tick has
  // already passed `at` switches at its next tick (the authority does not rewind). A CLIENT that
  // has stepped past it re-runs its local avatar's prediction from that tick under the new rules
  // (its input log reaches 20 s back); the server's next sample reconciles anything left.
  void set_physics(const world_physics &p, const section_stamp &stamp = {});
  void set_archetypes(const std::vector<avatar_archetype> &a, const section_stamp &stamp = {});
  void set_policy(const avatar_policy &p, const section_stamp &stamp = {});
  // The policy section with the room's shared reserve it carries (room_rules.h).
  void set_policy(const avatar_policy &p, const avatar_shared_policy &shared,
                  const section_stamp &stamp = {});
  void set_controllers(const std::vector<avatar_controller> &c, const section_stamp &stamp = {});
  // The stamp of the version of WHICH last taken (a pump compares it to the tree's).
  const section_stamp &rules_stamp(rules_section which) const noexcept {
    return _stamps[static_cast<int>(which)];
  }
  // The rules in force at TICK, and now (at the holon's tick).
  const world_rules &rules_at(std::uint64_t tick) const;
  const world_rules &rules() const { return rules_at(_clock.tick()); }
  // In force now: the room's energy policy (avatars: policy:), and the room's person's body and
  // controller (world_rules::avatar), every avatar's until its participant picks another person.
  // An avatar spends under its controller's (energy_policy(pid)).
  const avatar_energy_policy &energy_policy() const { return rules().policy.energy; }
  const avatar_body &body() const { return rules().avatar().body; }
  const avatar_controller &controller() const { return rules().controller(); }
  // PID's own, now: its archetype's when that is a person the rules have (set_archetype on the
  // server, take_archetype on a client), else the room's person's (body(), controller()).
  const avatar_body &avatar_body_of(const std::string &pid) const;
  const avatar_controller &controller_of(const std::string &pid) const;
  // And the policy it moves and spends under: its controller's, over the room's
  // (world_rules::policy_of).
  avatar_policy policy_of(const std::string &pid) const;
  avatar_energy_policy energy_policy(const std::string &pid) const { return policy_of(pid).energy; }
  // The policy section with only its energy budget replaced, at once (a host with no room tree).
  void set_energy_policy(const avatar_energy_policy &p, std::uint64_t revision = 0);
  std::uint64_t energy_policy_revision() const noexcept {
    return rules_stamp(rules_section::policy).rev;
  }
  // With physics: PID's energy now (on a client, the local avatar's is its prediction). False
  // without physics or for a pid with no body.
  bool energy(const std::string &pid, avatar_energy &out) const;
  // SERVER: PID's reserve set to JOULES (a holon built again carries its avatars' reserves on:
  // restart_server_holon). False for a pid with no avatar in the world (none, or driving).
  bool set_reserve(const std::string &pid, double joules);
  // With physics: the room's shared reserve (ARIADNE_WORLDS.md section 18.13), the one every
  // battery refills from. The server runs it; a client's follows the server's
  // (apply_shared_reserve). False without physics.
  bool shared_reserve(avatar_shared_reserve &out) const;
  // CLIENT: the server's shared reserve as of SERVER_TICK: its level, and the share of each
  // battery's ask its refills give (our prediction's refills get the same). A tick no newer than
  // the last one applied is a no-op. Ignored on a server or without physics.
  void apply_shared_reserve(std::uint64_t server_tick, double level, double share);
  // SERVER: the room's shared reserve set to JOULES (held to its capacity), as set_reserve sets a
  // battery's (a holon built again carries it on). False without physics or with it off.
  bool set_shared_reserve(double joules);
  // With physics: PID's motion as of its last drive (walker@2: walking, wading or swimming; always
  // walking under walker@1). False without physics or for a pid with no body.
  bool motion(const std::string &pid, avatar_motion &out) const;
  // HUMANOID@1: PID's robot (null when it has none: another controller, no physics, no model);
  // its save(), restore() and digest() are what a snapshot of the world takes. And its joint block
  // (humanoid_pose.h: the pelvis less the feet, the 29 angles): its robot's now, at the holon's
  // tick, when this holon runs one; else the newest the relay sent in the pose stream
  // (apply_humanoid_pose), at its tick; false when there is neither.
  const cvc::physics::g1_walker *walker(const std::string &pid) const;
  bool humanoid_pose(const std::string &pid, cvc::ariadne::humanoid_pose &out) const;
  // What to draw PID's body with this frame. Where this holon runs its robot, humanoid_pose's. A
  // CLIENT drawing the relay's blocks plays them out as a peer's samples are (display_pose): its
  // blocks come about 30 times a second, unevenly, and each frame shows the joints and pelvis
  // eased between the two blocks around a server tick that runs with wall time a delay behind the
  // newest (one block's interval plus a margin for the measured jitter), for a peer never ahead
  // of the tick its root is shown at (shown_tick), so the limbs move every frame rather than in
  // 30 Hz steps. Before a block's interval is known it holds the newest; past the newest the
  // joints carry on as the last two blocks moved them for at most one interval (a block lost on
  // the way), then hold.
  // OUT.tick is the newest block's (how fresh the joints are). False as humanoid_pose.
  bool shown_humanoid_pose(const std::string &pid, cvc::ariadne::humanoid_pose &out) const;
  // A joint block the relay sent for PID (its pose stream's entries: apply_pose_samples), at
  // POSE.tick. An older one than PID's newest is ignored (one at the same tick replaces it), as
  // is one for a pid that is not here.
  void apply_humanoid_pose(const std::string &pid, const cvc::ariadne::humanoid_pose &pose);
  // CLIENT: the server's reserve for the local avatar PID as of SERVER_TICK. The prediction is
  // corrected by how far it was off at that tick (its log of what it predicted then), and the
  // inputs replayed since keep their spending on top; with no log entry for that tick it takes
  // the server's value as it stands. A tick no newer than the last one applied is a no-op, so a
  // pump may re-read the tree every frame. Ignored on a server, for a peer, or without physics.
  void apply_authoritative_reserve(const std::string &pid, std::uint64_t server_tick,
                                   double joules);

  // CLIENT: run the replica's clock `ticks` AHEAD of the server's (default 0: in step
  // with the samples). With a lead, an intent the client applies at its tick T reaches
  // the server before the server integrates T, so the server's pose agrees with the
  // prediction and reconcile has nothing to correct. The host sets it from the measured
  // round trip plus a margin (one way for the sample, one way for the intent).
  void set_lead_ticks(std::uint64_t ticks) { _lead = ticks; }
  std::uint64_t lead_ticks() const { return _lead; }

  // CLIENT ONLY: an authoritative state for `pid`, valid as of `server_tick`,
  // arrived via replication. The local avatar reconciles to it (snap + replay on
  // divergence); a peer takes it as its newest interpolation sample. No-op on a
  // server holon or an unknown pid.
  //
  // A sample at or below the newest one already seen for `pid` is ignored outright
  // (a re-read of an unchanged pose is not news, and must not move the clock). The
  // first one makes the pose known (pose_known), and gives a peer registered without
  // one its kinematic body, at the sample.
  //
  // Reconcile compares ticks, so the replica's clock must count the server's ticks.
  // The two clocks start independently (a client joins a server that has run for
  // hours), so a sample more than max_skew_ticks from the replica's tick -- the first
  // one after joining, or one after a backgrounded browser tab stalled the frame
  // loop -- re-aligns the replica: its clock seeks to server_tick (+ the lead) and the
  // local avatar's unacknowledged input log is dropped (its ticks no longer mean
  // anything; its state is kept). With a lead the target is server_tick + lead and the
  // tolerance the lead slack (holon_config). Between re-alignments both clocks run
  // from wall time at the same rate.
  //
  // Only a sample at least as new as the newest one applied, from any participant, is
  // a clock reading. An older one updates its participant and leaves the clock alone:
  // a still peer's pose in the room tree carries the tick of its last heartbeat while
  // the pose stream's samples are current, and seeking back to it, then forward again
  // at the next, would drop the local avatar's logged inputs twice. One more than
  // holon_config::stale_reading_ticks older is a restarted relay: a reading.
  //
  // STEER: the sample carries its angular velocity and steering angle (pose_sample::steer, OW5n):
  // the vehicle the local participant drives takes them at reconcile (dynamic_vehicle_model::at).
  // Unset (an older relay), auth's angular velocity is not known and the model's are kept.
  void apply_authoritative(const std::string &pid, const cvc::physics::body_state &auth,
                           std::uint64_t server_tick, std::optional<double> steer = std::nullopt);

  // CLIENT: how many times apply_authoritative has re-aligned the replica's clock (each seek also
  // drops the local avatar's unacknowledged inputs: a visible jump). The first sample after
  // joining is one if the clock was not already in step; after that the count should stay flat
  // (later drifts slew, clock_slews), and a rising one means samples keep
  // arriving with ticks far from the replica's (a stalled frame loop, or a sender stamping stale
  // ticks).
  std::uint64_t clock_realigns() const noexcept { return _realigns; }
  // CLIENT: how many times it has started slewing its clock toward the lead target instead
  // (holon_config::lead_slew), and whether it is slewing now.
  std::uint64_t clock_slews() const noexcept { return _slews; }
  bool clock_slewing() const noexcept { return _slewing; }

  // Advance the holon one frame. SERVER: drives its clock from wall time (wall_dt<0)
  // or an injected dt, then integrates every authoritative avatar over the quanta
  // that fell due. CLIENT: drives its clock to predict its own avatar over the due
  // quanta; peers are sample-driven (apply_authoritative) and only re-interpolated.
  void advance(double wall_dt = -1.0);

  // A participant's authoritative body_state: the server's integrated state, the
  // client-local avatar's current prediction, or a peer's newest sample. Throws
  // std::out_of_range for an unknown pid.
  cvc::physics::body_state state(const std::string &pid) const;
  // SERVER: the steering angle (rad, + left) of the vehicle a participant drives, with state()'s
  // pose for the pose stream (OW5n); 0 for one on foot. Throws std::out_of_range for an unknown
  // pid.
  double steer(const std::string &pid) const;

  // A participant's DISPLAY pose this frame: predicted for the local avatar (between its last two
  // quanta), the integrated pose on a server, and for a peer its path through its samples.
  //
  // A peer's samples arrive every 2, 4 or 6 ticks (the relay's pose snapshots at 60, 30 or 20 Hz,
  // by this client's link) and unevenly (the network). Each is buffered by its server tick, and the
  // peer is shown at a server tick that runs with wall time a delay behind its newest sample
  // (holon_config::peer_*): one interval plus a margin for the measured jitter, adapting smoothly.
  // Between two samples the position follows a cubic through both and their velocities (a straight
  // line when their velocities do not fit the move); past the newest it carries on along that
  // sample's velocity for a while. A sample that changes the path already shown eases the
  // difference out rather than jumping. Wall time, not this holon's clock, so the clock's
  // re-alignments and slews never move a peer. Computed once a frame (advance); a sample applied
  // since shows from the next frame.
  cvc::physics::pose display_pose(const std::string &pid) const;
  // CLIENT: the server tick peer PID is shown at this frame (its playout's), and where its samples
  // put it at server tick TICK (between two, or on along its velocity past the newest), as
  // display_pose's path has it before any easing. False for the local avatar, an unknown pid, or a
  // peer with no sample yet.
  bool shown_tick(const std::string &pid, double &tick) const;
  bool path_at(const std::string &pid, double tick, cvc::physics::pose &out) const;
  // With physics: PID's body in the world its avatars are in (an invalid id without one).
  cvc::physics::body_id body_of(const std::string &pid) const;

  // CLIENT: the position jumps reconcile has applied to the local avatar `pid`
  // (snap + replay on divergence) since the last call, summed, then cleared. A
  // renderer eases this out so a correction reads as a glide rather than a jump; the
  // holon itself stays exact. Zero for a peer, on a server, or for an unknown pid.
  cvc::physics::vec3 take_correction(const std::string &pid);

  // CLIENT with physics: how the local avatar's prediction has met the server's samples since it
  // joined (or reset_prediction). Each sample for a tick the client logged a prediction for is
  // checked against it (world_reconcile): its error is the distance between the two positions,
  // and it is corrected (snap + replay) past reconcile_tol. A sample for a tick with no logged
  // prediction (the first, one after a re-alignment) is taken as it is and only counted. What a
  // host shows or logs to say how well its prediction holds: a G1 predicted with its full model
  // (humanoid_prediction) or with the walker's box. Zeros for a peer, on a server, or an unknown
  // pid.
  struct prediction_stats {
    std::uint64_t checked = 0;   // samples compared with the prediction for their tick
    std::uint64_t corrected = 0; // of those, the ones further off than reconcile_tol
    std::uint64_t unlogged = 0;  // samples for a tick with no prediction logged
    double sum_error = 0.0;      // m, over `checked`
    double sum_sq_error = 0.0;   // m^2
    double max_error = 0.0;      // m
  };
  prediction_stats prediction(const std::string &pid) const;
  void reset_prediction(const std::string &pid);

  // THE SAME WORLD ON A CLIENT (ARIADNE_WORLDS.md section 18.5, OW5). CLIENT with physics: hold
  // world entity ID -- one of the room's entities (its vehicles) this client does not drive -- as
  // a kinematic box of SIZE (full extents in metres: x forward, y left, z up) where the client
  // shows it, AT (its chassis centre, heading and velocity), so the local avatar's prediction bumps
  // into it and is pushed by it as the server's will be. Through the frame's steps it carries on
  // from AT along AT's velocity; a replay holds it where it is. The host holds each again every
  // frame (holon_sync's client_pump with an entity_playout does) and releases one it no longer
  // shows. False on a server, without physics, or for a size that is not finite and positive.
  // MASS (kg): the vehicle's on the relay, when something there can push it (a jolt vehicle, a
  // dynamic plant's box); 0 for a kinematic box. A jolt or boat model the participant drives meets
  // it so (OW5o, held_obstacles).
  bool hold_entity(std::uint64_t id, const std::array<double, 3> &size,
                   const cvc::physics::body_state &at, double mass = 0.0);
  void release_entity(std::uint64_t id);
  // The entities held, in id order; and where entity ID's box is now (false for one not held).
  std::vector<std::uint64_t> held_entities() const;
  bool held_entity_state(std::uint64_t id, cvc::physics::body_state &out) const;
  // The entities held as the vehicle the local participant drives meets them (OW5o): a jolt or
  // boat model holds their boxes in its world (dynamic_vehicle_model::hold_obstacles), each where
  // it is at the end of the coming step; so does a dynamic plant's model, in a world made for its
  // chassis box with the statics (OW5p). How many times a model was made again for room for more.
  // With them, the peers' avatars (OW5p): each peer the walker's world holds, as a frictionless
  // box of the avatar body's size and mass where it is shown, so the car shoves it as the relay's
  // shoves that avatar -- but not one aboard a vehicle (set_aboard), whose pose is the vehicle's.
  std::vector<vehicle_obstacle> held_obstacles() const;
  // CLIENT: peer PID rides a vehicle the room shows (drives it, or is it): its pose is that
  // vehicle's, so the car the local participant drives meets the vehicle, not an avatar there
  // (held_obstacles). holon_sync's client_pump sets it from the room's entities.
  void set_aboard(const std::string &pid, bool aboard);
  std::uint64_t vehicle_rebuilds() const { return _vehicle_rebuilds; }

  // THE VEHICLE IT DRIVES, PREDICTED (section 18.5, OW5b). CLIENT: the local avatar PID drives (or
  // is) a vehicle on the kinematic plant with DRIVE's numbers (room_entity::drive): from now on its
  // pose is that vehicle's, predicted as the relay's world runs it -- each quantum one physics step
  // of it (kinematic_vehicle_step), on the drive axes of the intent in force at the tick before
  // (drive_command), as the walker is predicted -- and its samples (the vehicle's, while it drives)
  // reconcile it: within reconcile_tol in plan of what it predicted for that tick, nothing; else it
  // starts again from the sample (kinematic_vehicle_at) and replays the inputs since. Its first
  // sample after this places it; until then it holds where it was. Its walker leaves the world
  // (with physics) while it drives. Calling it again with the same DRIVE is a no-op; with other
  // numbers (a navigator built again) it starts again from where it is. False on a server, for a
  // peer or an unknown pid, or for a DRIVE that is not valid(). A host stops it by registering the
  // participant again (client_pump does when the relay lets it out).
  bool predict_vehicle(const std::string &pid, const kinematic_drive &drive);
  // The same for a vehicle on the dynamic, dynamic4w, jolt or dynamicboat plant (OW5d, OW5e,
  // OW5i, OW5j, room_entity::dynamics): each quantum one step of its model (dynamic_vehicle_model:
  // the relay's dyn_bike_plant or dyn_4w_plant without a world; a Jolt vehicle, or a boat, in a
  // world of its own with the statics and water, set_statics, and the physics rules' gravity), and
  // a sample it is not within reconcile_tol of starts it again from the sample, with the yaw rate,
  // steering and driver (on jolt and dynamicboat, the whole of its world) it had predicted for that
  // tick (dynamic_vehicle_model::at). New statics rebuild a jolt or boat model, its vehicle placed
  // again where it is, at rest. A boat without water (no set_statics gave any) is not predicted.
  bool predict_vehicle(const std::string &pid, const dynamic_drive &drive);
  // The ground a dynamic plant's vehicle is predicted on (OW5g): the ground the relay's vehicles
  // drive on, as this client has it (world_replica::ground: the same document's grid and terrain);
  // empty: flat. REVISION names it (a new one rebuilds each predicted model on it, its state
  // kept); 0 is none. client_pump sets it from its world_replica.
  void set_vehicle_ground(std::function<double(double, double)> ground, std::uint64_t revision);
  std::uint64_t vehicle_ground_revision() const { return _vground_rev; }
  // The world's water from the step that ends past FROM_TICK on (OW5q): the relay's sea took a new
  // keyframe, which its storms grew (world_replica::water, after water_from_tick). A boat's model
  // and the avatars float on it from that step, and on the water before it in a replay from
  // before it; a boat's model made later has it too. REVISION names it
  // (world_replica::water_revision); set_statics starts the water afresh with its own.
  void set_water(const std::vector<cvc::physics::field> &water, std::uint64_t from_tick,
                 std::uint64_t revision);
  std::uint64_t water_revision() const { return _water_rev; }
  // Whether PID's vehicle is predicted (predict_vehicle), and its model as of now (false for the
  // other plant's).
  bool predicts_vehicle(const std::string &pid) const;
  bool predicted_vehicle(const std::string &pid, kinematic_vehicle &out) const;
  bool predicted_vehicle(const std::string &pid, dynamic_vehicle &out) const;

private:
  struct participant {
    bool local = false;
    // SERVER: one of the attached world's people (WorldPeople's id; 0: a participant), and the
    // epoch of its start it was last put at.
    std::uint64_t person = 0;
    std::uint64_t person_epoch = 0;
    // SERVER with a world attached: the world entity it drives (0: none), its person's feet and
    // reserve while it is out of the world, and the vehicle's state as of the last step.
    std::uint64_t drives = 0;
    drive_envelope envelope; // the vehicle's, while it drives one
    // Its archetype (set_archetype; "" the first), and the entity that is its body when that is
    // a vehicle (0: a person).
    std::string archetype;
    std::uint64_t body = 0;
    cvc::physics::body_state parked_feet;
    double parked_reserve = 0.0;
    cvc::physics::body_state ride;
    double ride_steer = 0.0; // its vehicle's steering angle (rad, + left), with ride
    // SERVER with a world attached: its feet after the last step, where it goes back in if the
    // world is replaced.
    cvc::physics::body_state last_feet;
    // CLIENT: its pose is real (added with one, or a sample has arrived); see add_participant.
    bool pose_known = true;
    // CLIENT peer: aboard a vehicle the room shows (set_aboard), and the key its avatar's box has
    // in the car the local participant drives (held_obstacles; apart from the entities' ids).
    bool aboard = false;
    std::uint64_t obstacle_key = 0;
    avatar_sim sim;       // server authoritative integrator
    avatar_intent intent; // latest intent (server input / client-local input)
    // SERVER: stamped intents waiting for their tick (queue_intent), in tick order: the tick each
    // takes effect at, and the stamp it came with.
    struct queued_intent {
      std::uint64_t at = 0;
      avatar_intent in;
      std::uint64_t stamp = 0;
    };
    std::deque<queued_intent> queued;
    bool have_intent = false;       // SERVER: one of its intents has taken effect
    std::uint64_t intent_stamp = 0; // ... and `intent`'s stamp (0: set_intent's)
    bool have_stamp = false;      // a stamped intent has been queued (last_stamp is meaningful)
    std::uint64_t last_stamp = 0; // the stamp queued last (re-queueing it is a no-op)
    // CLIENT: the newest sample tick seen for this participant. A host re-reads an unchanged pose
    // every frame (and a server publishing only changes leaves a still avatar's tick old for up to
    // a heartbeat), so a sample already seen must not count as a clock reading.
    bool have_seen = false;
    std::uint64_t last_seen = 0;
    predicted_avatar predicted;                   // client-local prediction + reconcile
    cvc::physics::vec3 correction{0.0, 0.0, 0.0}; // reconcile jumps not yet taken
    // CLIENT-local: its state before the last quantum, so display_pose interpolates between the
    // last two quanta by alpha as a peer is (a frame that falls between quanta otherwise shows the
    // avatar standing still, then moving a whole quantum: judder the following camera spreads to
    // the whole view). A reconcile shifts it with the correction.
    bool have_render_prev = false;
    cvc::physics::body_state render_prev;
    // CLIENT peer playout (display_pose): its samples in tick order, newest last, behind a
    // monotonic guard (mirroring predicted_avatar's stale/duplicate-ack rejection) so a reordered
    // or duplicate sample never rewinds the path.
    struct sample {
      std::uint64_t tick = 0;
      cvc::physics::body_state s;
    };
    bool have_sample = false;
    std::uint64_t last_sample_tick = 0;
    std::deque<sample> samples;
    cvc::physics::body_state newest; // its newest sample (state)
    int samples_seen = 0;            // up to kSettleSamples: the timeline snaps until then
    // The timeline, in ticks of the holon's wall-time clock (_peer_clock): a sample's server tick
    // minus its arrival, the best (earliest) of late, decaying; how much later than that samples
    // arrive, and the ticks between them, smoothed; and the offset of the server tick shown.
    double arrival_lead = 0.0;
    double last_arrival = 0.0;
    double lateness = 0.0;
    double interval = 0.0;
    bool interval_known = false; // measured, not the configured guess
    bool last_moved = false;     // its newest sample moved from the one before
    double play_offset = 0.0;
    // Last frame: the server tick shown, the path there, the correction still easing out (shown =
    // path + ease_pos, rotated by ease_rot), and what that came to.
    double render_tick = 0.0;
    cvc::physics::pose path;
    cvc::physics::vec3 ease_pos{0.0, 0.0, 0.0};
    cvc::physics::quat ease_rot;
    bool have_shown = false;
    cvc::physics::pose shown;
    // humanoid@1: the relay's joint blocks for it (apply_humanoid_pose), oldest first, newest
    // last; and their timeline (shown_humanoid_pose), in ticks of the peers' wall-time clock as a
    // peer's samples' is: the best lead of a block's tick over its arrival, decaying; how much
    // later than that they arrive, smoothed; and the ticks between them.
    std::deque<cvc::ariadne::humanoid_pose> relay_joints;
    double joints_lead = 0.0;
    double joints_last_arrival = 0.0;
    double joints_lateness = 0.0;
    double joints_interval = 0.0;
    int joints_seen = 0; // up to 2: the interval is measured from the second block
    // physics: where it joined, and the CLIENT-local avatar's
    // prediction log -- predicted_avatar's, over the Jolt world instead of avatar_sim.
    cvc::physics::body_state spawn;
    // SERVER with physics: the ground's height where it last stood (respawn_if_lost).
    double last_ground_z = 0.0;
    bool stood = false;
    struct logged {
      std::uint64_t tick = 0;
      avatar_intent in;
      cvc::physics::body_state after; // its state after the step at `tick`
      double reserve_before = 0.0;    // its reserve (J) before that step, where a replay begins
      double reserve_after = 0.0;     // and after it, to compare with the server's
      // humanoid@1, predicted with the full model: its robot after the step, which a reconcile
      // takes back (carried to the server's root) so that the robot keeps its gait.
      std::shared_ptr<const avatar_world::humanoid_state> robot;
    };
    std::deque<logged> log;
    // CLIENT: the vehicle it drives, predicted (predict_vehicle): its numbers, the model now and
    // before the last quantum, whether a sample has placed it, and its log (the input in force at
    // each tick and the model after that tick's step).
    bool vehicle = false;
    bool vehicle_placed = false;
    kinematic_drive vdrive;
    kinematic_vehicle vnow, vprev;
    // On a dynamic plant: its model (null: the kinematic plant's numbers above), and the model's
    // vehicle now and before the last quantum.
    std::shared_ptr<dynamic_vehicle_model> vdyn;
    dynamic_vehicle dnow, dprev;
    struct vlogged {
      std::uint64_t tick = 0;
      avatar_intent in;
      kinematic_vehicle after;
      dynamic_vehicle dafter;
    };
    std::deque<vlogged> vlog;
    bool acked = false;
    std::uint64_t last_acked = 0;
    std::uint64_t reserve_tick = 0; // the server tick of the last reserve applied (0: none)
    prediction_stats pstats;        // CLIENT: world_reconcile's checks (prediction())
  };

  // physics: one quantum of the world at TICK, under the rules in force then (the drive, the
  // peers' kinematic poses, the step).
  void world_step_client(const std::string &self, const avatar_intent &in, std::uint64_t tick);
  // CLIENT physics: the entities held (hold_entity), where the host last held each, and the live
  // steps since (each carries it on along its velocity; a replay's steps do not).
  struct held {
    cvc::physics::vec3 half_extents;
    cvc::physics::body_state at;
    int steps = 0;
    double mass = 0.0;
  };
  std::map<std::uint64_t, held> _held;
  std::uint64_t _vehicle_rebuilds = 0; // models made again for room for the room's vehicles
  std::uint64_t _next_obstacle_key = std::uint64_t{1} << 63; // a peer's avatar box's (OW5p)
  bool world_reconcile(const std::string &pid, participant &p, const cvc::physics::body_state &auth,
                       std::uint64_t server_tick);
  // CLIENT: the predicted vehicle one quantum at TICK on IN (its step, then the command for the
  // navigator's next tick); and reconciled to a sample.
  void vehicle_step(participant &p, const avatar_intent &in, std::uint64_t tick);
  void vehicle_reconcile(participant &p, const cvc::physics::body_state &auth,
                         std::uint64_t server_tick, std::optional<double> steer);
  // Whether a vehicle predicted at heading YAW and velocity (VX, VY) moves as the sample AUTH does:
  // within reconcile_yaw_tol and reconcile_speed_tol (OW5r).
  bool moves_as_predicted(double yaw, double vx, double vy,
                          const cvc::physics::body_state &auth) const;
  void dynamic_reconcile(participant &p, const cvc::physics::body_state &auth,
                         std::uint64_t server_tick, std::optional<double> steer);
  // The world a jolt vehicle or a boat is predicted in: the statics, the water and the gravity
  // (OW5i, OW5j).
  jolt_vehicle_world jolt_world() const;
  // CLIENT: the predicted vehicle's chassis now, and before the last quantum.
  static cvc::physics::body_state vehicle_body(const participant &p, bool before = false);
  // CLIENT physics: re-run the logged steps of the local avatar from FIRST on (the one before it,
  // if any, is where they start) under the rules in force at each; the jump is a correction.
  void replay_log(const std::string &pid, participant &p, std::size_t first);
  // CLIENT: PID's avatar placed at FEET for a replay: its robot back as ROBOT logged it, carried
  // there (avatar_world::restore_humanoid), so it keeps its gait; else (none) stood there afresh.
  void place_predicted(const std::string &pid, const cvc::physics::body_state &feet,
                       const avatar_world::humanoid_state *robot);

  // The rules: WHICH section's new version, applied to every entry of the timeline from the tick
  // it takes effect on (see set_physics); then the world runs under the rules in force now.
  template <class Edit>
  void update_rules(rules_section which, const section_stamp &stamp, Edit edit);
  // Make the physics world run under R (a no-op for what it already runs under), and under the
  // rules in force at TICK (a no-op while that is still the set it runs under).
  void apply_world_rules(const world_rules &r);
  void world_rules_for(std::uint64_t tick);
  // The veto's policy-free part (non-finite moves and yaws; set_intent keeps this), and its
  // policy part (the vertical and the speed cap; each step applies it under its tick's policy).
  // DIVES (a walker@2 avatar with physics, OW9c): move.z without allow_vertical is a swimmer's
  // dive or rise, kept from -1 to 1 rather than dropped.
  static avatar_intent finite_intent(const avatar_intent &in);
  static avatar_intent veto(const avatar_intent &in, const avatar_policy &p, bool dives = false);
  // Without physics: P's avatar standing at `feet` under the rules at `tick` moves as `in` asks
  // plus its drift in the rules' wind (avatar_wind_drift, on its person's body against its
  // controller's force_max), the same on the server and in a client's prediction, at the tick's
  // time.
  avatar_intent blown(const avatar_intent &in, const participant &p, const cvc::physics::vec3 &feet,
                      std::uint64_t tick);

  // CLIENT: a clock reading (apply_authoritative): slew or seek the replica toward SERVER_TICK.
  void read_clock(std::uint64_t server_tick);
  void on_step(const cvc::clock_driver::clock_frame &f);
  void on_present(const cvc::clock_driver::clock_frame &f);
  // CLIENT peer playout (display_pose): take a sample; show this frame (`frame_ticks` of wall time
  // since the last); the path through the samples at server tick `t`.
  void receive_peer_sample(participant &p, const cvc::physics::body_state &auth,
                           std::uint64_t server_tick);
  void present_peer(participant &p, double frame_ticks);
  cvc::physics::pose peer_path(const participant &p, double t) const;

  holon_role _role;
  holon_config _cfg;
  cvc::world_clock _clock; // declared before _driver: _driver references it
  cvc::clock_driver _driver;
  std::map<std::string, participant> _participants;
  // The ground dynamic plants' vehicles are predicted on (set_vehicle_ground), and its revision.
  std::function<double(double, double)> _vground;
  std::uint64_t _vground_rev = 0;
  // CLIENT: pid -> the newest tick seen before it left (remove_participant), until a sample of it
  // is applied; at most kMaxLeft of them (a client sees a fresh pid per launch of every peer).
  std::map<std::string, std::uint64_t> _left;
  static constexpr std::size_t kMaxLeft = 1024;
  double _alpha = 0.0;                  // the last frame's interpolation alpha, for display_pose
  double _peer_clock = 0.0;             // CLIENT: wall time in ticks, for the peers' playout
  std::uint64_t _lead = 0;              // CLIENT: ticks ahead of the server (set_lead_ticks)
  std::unique_ptr<avatar_world> _world; // physics (holon_config::physics + a Jolt build)
  // The rules by the tick each set of them takes effect on; the first at 0. Entries no step can
  // reach any more (older than a replay goes back) are dropped.
  std::map<std::uint64_t, world_rules> _rules;
  std::array<section_stamp, 4> _stamps{}; // by rules_section: the version of each last taken
  std::uint64_t _shared_tick = 0;         // the server's shared reserve last applied (a client's)
  bool _have_shared_tick = false;
  std::uint64_t _rules_gen = 0;           // bumped by every change to _rules
  bool _have_epoch = false;               // _epoch holds the run of the sections last taken
  std::uint64_t _epoch = 0;
  world_rules _applied;           // physics: what the world runs under now
  std::uint64_t _applied_key = 0; // ... the _rules entry it came from, and its generation
  std::uint64_t _applied_gen = 0;
  // Without physics: the rules' wind as blown() last made it, and the physics it was made from.
  std::shared_ptr<const cvc::physics::wind_flow> _kinematic_wind;
  world_physics _kinematic_wind_for;
  std::uint64_t _vetoes = 0;            // SERVER: intents sanitize_intent changed
  std::uint64_t _realigns = 0;          // CLIENT: clock seeks in apply_authoritative
  std::uint64_t _slews = 0;             // CLIENT: slews started in apply_authoritative
  bool _slewing = false;                // CLIENT: the clock runs off its scale toward the target
  bool _synced = false;                 // CLIENT: a first sample has set (or found) the clock
  bool _have_reading = false;           // CLIENT: _newest_reading holds a tick
  std::uint64_t _newest_reading = 0;    // CLIENT: the newest tick taken as a clock reading
  section_stamp _statics;               // the room scene the statics came from
  std::vector<avatar_static> _statics_list; // ... and the statics themselves (for a detach)
  std::vector<cvc::physics::field> _water;  // ... and the water with them (a boat's model's)
  std::vector<timed_water> _water_after;    // ... and since, by tick (set_water, OW5q)
  std::uint64_t _water_rev = 0;
  // The water in the avatar world (OW9a): which of the above, as of which change to them. The
  // water a step ends in is put there before it (avatar_water_for), so a replay from before a
  // change runs in the water before it.
  std::uint64_t _water_gen = 0;                        // bumped by set_statics and set_water
  std::uint64_t _avatar_water_gen = ~std::uint64_t{0}; // _water_gen when it was put there
  std::size_t _avatar_water_index = 0;                 // 0: _water; i: _water_after[i - 1]
  bool _water_trimmed = false; // _water_after lost its oldest: _water is older than any kept
  void avatar_water_for(std::uint64_t tick);
  // SERVER: PID's queued intents up to TICK take effect.
  static void take_queued(participant &p, std::uint64_t tick);
  arena_world *_arena = nullptr; // SERVER: the arena attached (attach_arena)
  void arena_step(std::uint64_t first_tick, int steps);
  SceneWorld *_scene = nullptr;             // SERVER: the world attached (attach_world)
  std::uint64_t _scene_ground = 0;          // ... its ground_rev when everyone last spawned
  const void *_scene_world = nullptr;       // ... its physics world when the avatars went in
  void scene_step();                        // SERVER with a world attached: the due steps
  // ... the world's people's bodies, as its people are now (people()), and the WorldPeople
  // revision they were made from.
  void sync_people();
  std::uint64_t _people_rev = ~std::uint64_t{0};
  void drop_people();                       // ... all of them gone (another world, none)
  void update_rides();                      // ... each driver's ride, from its vehicle
  void get_out(const std::string &pid, participant &p); // ... its person back beside it

  // SERVER with physics: PID back at a spawn point (where it joined, when the world has no avatar
  // spawns) when it has fallen off the world.
  void respawn_if_lost(const std::string &pid, participant &p);
  // SERVER with a world attached: its ground changed (SceneWorld::ground_rev: a switch, a
  // Regenerate, a dataset loaded), so drives end (get_out) and every avatar respawns (spawn_for)
  // on the new ground. One whose own body is a vehicle stays in it.
  void respawn_all_on_new_ground();
  // The avatars' kinds in W under R (avatar_world::set_kind): the world's from R's person, and
  // its own for each participant whose person is another -- a robot for humanoid@1 (on the ground
  // of SCENE, or of the statics without one), or walker@1's box when there can be none: said on
  // stderr when the reason is new.
  void apply_kinds(avatar_world &w, const world_rules &r, SceneWorld *scene);
  std::string _humanoid_note; // the last reason said
  // PID's body into the world at FEET (avatar_world::add_avatar), of its own kind when its person
  // is not the room's.
  void add_body(const std::string &pid, const cvc::physics::body_state &feet, bool dynamic);
  // The person P is under R: its archetype when that is a person R has, else R's (avatar()).
  static const avatar_archetype &person_of(const participant &p, const world_rules &r);
  // Whether P's intent may dive under R (veto's DIVES): with physics, a walker@2 person's.
  bool dives(const participant &p, const world_rules &r) const;
  // The policy P moves and spends under in R: its person's controller's (world_rules::policy_of).
  static avatar_policy policy_of(const participant &p, const world_rules &r) {
    return r.policy_of(r.controller_of(person_of(p, r)));
  }
  std::vector<const spawn_point *> avatar_points(); // the spawns that serve avatars now
  // The points read off the attached world's ground when the document gives none for the world on
  // (made again when ground_rev or the world on changes).
  std::vector<spawn_point> _ground_spawns;
  std::uint64_t _ground_spawns_rev = ~std::uint64_t{0};
  std::string _ground_spawns_world;
  void read_ground_spawns();
  cvc::physics::body_state grounded(cvc::physics::body_state s) const; // s's feet on the ground
  spawn_rules _avatar_spawns;                                          // SERVER: set_avatar_spawns
  std::uint64_t _spawn_draw = 0; // ... the random draw's state
  std::size_t _spawn_cursor = 0; // ... round_robin's next point
  std::uint64_t _spawned = 0;    // ... the ring's next step
};

// The pid of the world's person ID (holon::people(), WorldPeople's id): "~n<id>". A participant's
// pid never starts with '~'.
std::string world_person_pid(std::uint64_t id);
// Whether PID is one of the world's people's, and its id (ID untouched otherwise).
bool world_person_id(const std::string &pid, std::uint64_t &id);

} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_HOLON_H__

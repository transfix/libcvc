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

#ifndef __CVC_ARIADNE_WORLD_WORKER_H__
#define __CVC_ARIADNE_WORLD_WORKER_H__

#include <cstdint>
#include <cvc/core/namespace.h>
#include <cvc/core/sim_tick.h> // kSimCatchup: options::max_lag
#include <functional>
#include <memory>
#include <string>

namespace cvc {
class world_clock;
namespace ariadne {

class SceneWorld;
class arena_world;
class holon;

// A drawn host's scene world, stepped off its frame's thread (FLEETS_AND_NIGHT_ROADMAP.md D3) in
// a local server-role holon (ARIADNE_WORLDS.md §18.2, "Local is the same"; OW7's first part).
//
// The worker attaches `world` to a holon of its own (server role, physics on, at the world's
// rate) and runs a thread that keeps the holon's clock on the host's: tick for tick behind
// `leader`, one quantum at a time (lockstep), so the world takes the same steps, in the same
// order, as the host's own follow() would. The host keeps driving `leader` (its transport, the
// sim.* keys) and everything else that reads it.
//
// The world is deferred (SceneWorld::set_deferred) while the worker has it: a step writes no key,
// and the host calls SceneWorld::publish_due() on its own thread. Everything the host does with
// the world (a pump that reaches it, sync and publish, reading its vehicles and bodies to draw
// them, a restart) runs under lock(). The worker takes the same lock for each step and lets a
// host that is waiting for it go first, so the host waits at most one step.
//
// On the frame's thread (options::threaded false; OW7e, ARIADNE_WORLDS.md §18.11) it is the same
// holon with no thread: the host calls catch_up() each frame where it would call follow(), and the
// world takes the same steps, bit for bit. A drawn host's world is always in a holon this way, so
// its participants and the document's spawns have one (holon::add_participant, under lock()),
// whether or not a thread steps it; every build has it, single-thread wasm included.
//
// Headless hosts, the gym and the relay don't use it: the relay and the gym have holons of their
// own, and a headless runtime steps its world synchronously.
// Caller-owned; destroy it before the world (and before what `capture` reads).
class world_worker {
public:
  struct options {
    // After each step, on the worker, under the lock: a view's pose_tracker::capture.
    std::function<void()> capture;
    // How far the world may fall behind `leader` before behind() tells the host to hold its
    // clock (s of world time at 1x, growing with the speed as the clock's stall guard does): a
    // world too heavy for its speed runs slower, as it would on the frame's thread, instead of
    // drifting further behind. A scene's `clock: { max_lag }` (SceneClock::max_lag), which on the
    // frame's thread is the catch-up a frame may run; cvc::kSimCatchup, 0.25 s, by default.
    double max_lag = cvc::kSimCatchup;
    // A thread of its own (D3, arigl --world-thread), or none: the host steps the holon on its
    // frame with catch_up(). The world is deferred either way, so the host's thread publishes it
    // (SceneWorld::publish_due) the same way in both.
    bool threaded = true;
    // HUMANOID@1: the host's MuJoCo Menagerie (holon_config::mujoco_menagerie; the hosts pass
    // their app's kMujocoMenagerieProperty); empty, wherever find_mujoco_menagerie finds one.
    std::string mujoco_menagerie;
  };

  // Throws std::runtime_error (saying why) when the holon cannot take the world: threaded in a
  // build without threads (single-thread wasm), a build without Jolt, a world whose quantum is no
  // holon rate or not its host's, or a max_lag that is no catch-up (cvc::sim_catchup_valid).
  // Without one the host steps the world itself with follow(), as before OW7e.
  world_worker(SceneWorld &world, const cvc::world_clock &leader, options opt);
  world_worker(SceneWorld &world, const cvc::world_clock &leader);
  // The same for an arena (ARIADNE_CANVAS_CV10.md 6.3): a holon of the worker's own runs `arena`
  // (holon::attach_arena), on `leader`'s ticks and at its rate, in any build (it needs no Jolt).
  // Nothing is deferred: the arena writes no key, and its host reads it under lock(). When the
  // host's clock goes back the game goes on, from that tick. Throws, too, for a rate no arena runs
  // at. The arena outlives the worker, which leaves it as its last step did.
  world_worker(arena_world &arena, const cvc::world_clock &leader, options opt);
  // Stops and joins the thread (when it has one), then hands the world back synchronous (and
  // published).
  ~world_worker();
  world_worker(const world_worker &) = delete;
  world_worker &operator=(const world_worker &) = delete;

  // The lock a frame_lock takes, apart from any worker: what a worker's thread and its host's
  // frame_locks share. A host that steps a world itself on one thread while other threads reach
  // into it (arisrv's holon steps its server document's world on the relay's thread, and arisrvx's
  // Python reaches it through host.entities) makes one (make_hold), holds it around each step and
  // each read (frame_lock(hold)), and gives it to the world's runtime (AppRuntime::set_world_hold),
  // whose lock_world() then takes it.
  struct hold_state;
  static std::shared_ptr<hold_state> make_hold();

  // The host's hold on the world, released when it goes. It may outlive the worker (a frame that
  // drops its world, or a failed one, while it holds it): it then only lets go. A thread that holds
  // one may take another (a host function inside a frame that holds the world): it holds the world
  // until its last one goes.
  class frame_lock {
  public:
    frame_lock() = default;
    explicit frame_lock(world_worker &w);
    explicit frame_lock(std::shared_ptr<hold_state> hold); // a hold no worker steps (make_hold)
    ~frame_lock();
    frame_lock(frame_lock &&o) noexcept;
    frame_lock &operator=(frame_lock &&o) noexcept;
    frame_lock(const frame_lock &) = delete;
    frame_lock &operator=(const frame_lock &) = delete;

  private:
    struct impl;
    std::shared_ptr<impl> _d;
    friend class world_worker;
  };
  frame_lock lock() { return frame_lock(*this); }

  // Whether this build can step a world on a thread: false in single-thread wasm, where a
  // threaded worker throws. One on the frame's thread (options::threaded false) needs none.
  static bool available();
  // Whether a thread steps the world (options::threaded).
  bool threaded() const;

  // On the frame's thread: run the holon, one quantum at a time, to `leader`'s tick (back to it
  // when the host's clock went back, as the thread does), on the host's thread, where follow()
  // would run. The capture runs after each step. Returns the steps run; 0 on a threaded worker,
  // whose thread does this, and once a step has thrown (error()). Call it holding lock() or not:
  // it takes no lock, since nothing else steps the holon.

  // Quanta the world has still to run to reach `leader`'s tick.
  std::uint64_t lag() const;
  // max_lag in quanta at `leader`'s speed now (cvc::sim_catchup_quanta_at).
  std::uint64_t max_lag_quanta() const;
  // lag() at or past max_lag_quanta(): the host holds its clock (advances it by no time) this
  // frame.
  bool behind() const;
  // Steps the worker has run.
  std::uint64_t steps() const;
  std::uint64_t catch_up();
  // Why the worker stopped: a step (or the capture) threw. Empty while it runs. The world steps no
  // more; the host stops its physics, as when its own follow() throws.
  std::string error() const;
  // Block until the world has run every quantum `leader` had when called, or `timeout_seconds`
  // pass; true when it got there. Not under lock().
  bool wait_caught_up(double timeout_seconds) const;

  // The holon the world runs in (its clock is the world's).
  holon &local_holon();
  // The world it steps. Throws std::logic_error on an arena's worker.
  const SceneWorld &world() const;
  // The arena it steps; null on a world's worker.
  arena_world *arena() const;

private:
  struct impl;
  std::shared_ptr<impl> _impl;
  void make_holon(double dt);
  void start();
};

} // namespace ariadne
} // namespace cvc

#endif

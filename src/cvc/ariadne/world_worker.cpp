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

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/scene_world.h>
#include <cvc/ariadne/world_worker.h>
#include <cvc/core/sim_tick.h>
#include <cvc/core/thread_support.h>
#include <cvc/core/world_clock.h>
#include <cvc/physics/world.h>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace cvc {
namespace ariadne {

// The world's lock: a worker's (its impl is one), or a host's own (make_hold).
struct world_worker::hold_state {
  // The world: one step on the worker, or the host's frame_lock.
  std::mutex mu;
  // A host waiting for `mu` goes first: the worker takes it only while none waits.
  std::mutex gate_mu;
  std::condition_variable gate;
  std::atomic<int> want{0};
  // The host thread holding `mu` through its frame_locks, and how many it holds (OW7h): a host
  // that takes the lock again while it holds it (a Python call inside a frame that holds it)
  // goes on at once. The worker never sets it: it takes `mu` without a frame_lock.
  std::atomic<std::thread::id> owner{};
  int depth = 0; // under `mu`, by the owner
};

std::shared_ptr<world_worker::hold_state> world_worker::make_hold() {
  return std::make_shared<hold_state>();
}

struct world_worker::impl : world_worker::hold_state {
  SceneWorld *world = nullptr;  // what it steps: a world,
  arena_world *arena = nullptr; // or an arena
  const cvc::world_clock &leader;
  options opt;
  std::unique_ptr<holon> h;

  std::atomic<bool> run{true};
  std::atomic<std::uint64_t> steps{0};
  // The holon's tick after the worker's last step or seek: what the world has run up to.
  std::atomic<std::uint64_t> at{0};
  mutable std::mutex at_mu;
  mutable std::condition_variable at_cv;
  std::string failed; // under at_mu: why the loop stopped
  std::thread thread;

  impl(SceneWorld *w, arena_world *a, const cvc::world_clock &l, options o)
      : world(w), arena(a), leader(l), opt(std::move(o)) {}

  // Whatever it steps, back with its host.
  void detach() {
    if (arena) {
      h->attach_arena(nullptr);
      return;
    }
    h->attach_world(nullptr);
    world->set_deferred(false);
  }

  void note_at(std::uint64_t tick) {
    {
      std::lock_guard<std::mutex> g(at_mu);
      at.store(tick);
    }
    at_cv.notify_all();
  }

  // The world under `mu`, a waiting host first; false once stopped.
  bool take() {
    for (;;) {
      {
        std::unique_lock<std::mutex> g(gate_mu);
        gate.wait(g, [&] { return want.load() == 0 || !run.load(); });
      }
      if (!run.load())
        return false;
      if (mu.try_lock())
        return true;
      std::this_thread::yield(); // a host took it between the gate and here: wait for it again
    }
  }

  enum class stepped { none, one, failed };
  // Toward the host's clock by one move, with the world held (the thread under `mu`, or the
  // host's own frame): the host may have reset or moved its clock meanwhile (sim.restart goes back
  // to tick 0). Back, the holon's clock follows it, and the world's follower anchors again at its
  // next step; ahead by one or more, one quantum runs.
  stepped step_toward() {
    const std::uint64_t t = leader.tick(), own = h->tick();
    if (t < own) {
      h->clock().seek_tick(t);
      note_at(t);
      return stepped::none;
    }
    if (t == own) {
      note_at(own);
      return stepped::none;
    }
    try {
      h->advance(0.0); // lockstep: exactly one quantum, the world's step in the holon's
      if (arena && opt.capture)
        opt.capture(); // (a SceneWorld calls it itself, after its step)
    } catch (const std::exception &e) {
      stop_with(e.what());
      return stepped::failed;
    } catch (...) {
      stop_with("a step threw");
      return stepped::failed;
    }
    steps.fetch_add(1);
    note_at(h->tick());
    return stepped::one;
  }

  void loop() {
    while (run.load()) {
      const std::uint64_t target = leader.tick();
      if (target == at.load()) {
        // Caught up: wake when the host's clock moves (or after 20 ms, to notice a stop).
        leader.wait_for_tick_change(target, 0.02);
        continue;
      }
      if (!take())
        return;
      std::lock_guard<std::mutex> held(mu, std::adopt_lock);
      if (step_toward() == stepped::failed)
        return;
    }
  }

  void stop_with(const std::string &why) {
    {
      std::lock_guard<std::mutex> g(at_mu);
      failed = why;
    }
    run.store(false);
    at_cv.notify_all();
  }
};

world_worker::world_worker(SceneWorld &world, const cvc::world_clock &leader)
    : world_worker(world, leader, options{}) {}

// The worker's holon, lockstep at the host's tick. DT: the quantum of what it is to step.
void world_worker::make_holon(double dt) {
  impl &d = *_impl;
#if defined(CVC_NO_THREADS)
  if (d.opt.threaded)
    throw std::runtime_error("world_worker: this build has no threads");
#endif
  if (!cvc::sim_catchup_valid(d.opt.max_lag))
    throw std::runtime_error("world_worker: max_lag is " + std::to_string(d.opt.max_lag) +
                             " s; it is more than 0 and at most " +
                             std::to_string(static_cast<int>(cvc::kSimCatchupMax)) + " s");
  if (std::fabs(dt - d.leader.fixed_dt()) > 1e-12)
    throw std::runtime_error("world_worker: the world steps " + std::to_string(dt) +
                             " s, its host's clock " + std::to_string(d.leader.fixed_dt()) +
                             " s; it runs on the host's thread");
  holon_config cfg;
  // The world's bodies, which attach_world takes the avatars into; an arena has none.
  cfg.physics = d.world != nullptr;
  cfg.mujoco_menagerie = d.opt.mujoco_menagerie;
  try {
    cfg = holon_config_at(cfg, std::round(1.0 / dt));
  } catch (const std::invalid_argument &e) {
    throw std::runtime_error(std::string("world_worker: ") + e.what());
  }
  // Lockstep: each advance() runs exactly one quantum, whatever the wall time.
  cfg.clock.lockstep_steps = 1;
  d.h = std::make_unique<holon>(holon_role::server, cfg);
  d.h->clock().set_mode(cvc::world_clock::mode::lockstep);
  d.h->clock().seek_tick(d.leader.tick()); // the host's tick: the world's follower goes on from it
}

world_worker::world_worker(SceneWorld &world, const cvc::world_clock &leader, options opt)
    : _impl(std::make_shared<impl>(&world, nullptr, leader, std::move(opt))) {
  impl &d = *_impl;
  make_holon(world.world().config().fixed_dt);
  std::string why;
  if (!d.h->attach_world(&world, &why))
    throw std::runtime_error("world_worker: " + why);
  d.at.store(d.h->tick());
  // Anchored here, at the host's tick: a world its host never followed would otherwise spend the
  // holon's first quantum anchoring (SceneWorld::follow runs none on its first call).
  world.follow(d.h->clock());
  // A restart (on the host's thread, under its lock) takes the holon's clock to the host's tick and
  // anchors the world there, as the first follow() after a restart on the host's thread would.
  world.set_deferred(true, d.opt.capture, [&d] {
    const std::uint64_t t = d.leader.tick();
    d.h->clock().seek_tick(t);
    d.world->follow(d.h->clock());
    d.note_at(t);
  });
  start();
}

world_worker::world_worker(arena_world &arena, const cvc::world_clock &leader, options opt)
    : _impl(std::make_shared<impl>(nullptr, &arena, leader, std::move(opt))) {
  impl &d = *_impl;
  make_holon(leader.fixed_dt());
  // The holon's quantum is a whole rate's: a game on a clock near one would run fast or slow.
  if (std::fabs(leader.fixed_dt() - d.h->clock().fixed_dt()) > 1e-12)
    throw std::runtime_error("world_worker: an arena runs at 60, 120 or 240 Hz; "
                             "its host's clock steps " +
                             std::to_string(leader.fixed_dt()) + " s");
  std::string why;
  if (!d.h->attach_arena(&arena, &why))
    throw std::runtime_error("world_worker: " + why);
  d.at.store(d.h->tick());
  start();
}

void world_worker::start() {
  impl &d = *_impl;
  if (!d.opt.threaded)
    return; // the host steps it, catch_up() on its frame
#if !defined(CVC_NO_THREADS)
  try {
    d.thread = std::thread([&d] { d.loop(); });
  } catch (...) {
    d.detach();
    throw;
  }
#endif
}

world_worker::~world_worker() {
  impl &d = *_impl;
  {
    std::lock_guard<std::mutex> g(d.gate_mu);
    d.run.store(false);
  }
  d.gate.notify_all();
  if (d.thread.joinable())
    d.thread.join();
  // The world back on its host: synchronous, what ran published. The holon goes now, though a
  // frame_lock may keep the rest until it lets go.
  d.detach();
  d.h.reset();
}

// What a frame_lock holds: the lock's state (a worker's whole state), kept alive while it holds it.
struct world_worker::frame_lock::impl {
  std::shared_ptr<world_worker::hold_state> w;
  explicit impl(std::shared_ptr<world_worker::hold_state> p) : w(std::move(p)) {
    if (w->owner.load() == std::this_thread::get_id()) {
      ++w->depth; // this thread holds it already
      return;
    }
    w->want.fetch_add(1);
    w->mu.lock();
    w->owner.store(std::this_thread::get_id());
    w->depth = 1;
  }
  ~impl() {
    if (--w->depth > 0)
      return; // an outer frame_lock of this thread still holds it
    w->owner.store(std::thread::id{});
    w->mu.unlock();
    {
      std::lock_guard<std::mutex> g(w->gate_mu);
      w->want.fetch_sub(1);
    }
    w->gate.notify_all();
  }
};

world_worker::frame_lock::frame_lock(world_worker &w) : _d(std::make_shared<impl>(w._impl)) {}

world_worker::frame_lock::frame_lock(std::shared_ptr<hold_state> hold)
    : _d(hold ? std::make_shared<impl>(std::move(hold)) : nullptr) {}

world_worker::frame_lock::~frame_lock() = default;

world_worker::frame_lock::frame_lock(frame_lock &&o) noexcept = default;

world_worker::frame_lock &world_worker::frame_lock::operator=(frame_lock &&o) noexcept = default;

bool world_worker::available() {
#if defined(CVC_NO_THREADS)
  return false;
#else
  return true;
#endif
}

std::uint64_t world_worker::lag() const {
  const std::uint64_t t = _impl->leader.tick(), at = _impl->at.load();
  return t > at ? t - at : 0;
}

std::uint64_t world_worker::max_lag_quanta() const {
  const cvc::world_clock &l = _impl->leader;
  return cvc::sim_catchup_quanta_at(_impl->opt.max_lag, l.fixed_dt(), l.scale());
}

bool world_worker::behind() const { return lag() >= max_lag_quanta(); }

std::uint64_t world_worker::steps() const { return _impl->steps.load(); }

bool world_worker::threaded() const { return _impl->opt.threaded; }

std::uint64_t world_worker::catch_up() {
  impl &d = *_impl;
  if (d.opt.threaded || !d.run.load())
    return 0;
  std::uint64_t ran = 0;
  for (;;) {
    const impl::stepped s = d.step_toward();
    if (s != impl::stepped::one)
      return ran;
    ++ran;
  }
}

std::string world_worker::error() const {
  std::lock_guard<std::mutex> g(_impl->at_mu);
  return _impl->failed;
}

bool world_worker::wait_caught_up(double timeout_seconds) const {
  const impl &d = *_impl;
  const std::uint64_t target = d.leader.tick();
  std::unique_lock<std::mutex> g(d.at_mu);
  return d.at_cv.wait_for(g, std::chrono::duration<double>(timeout_seconds),
                          [&] { return d.at.load() >= target; });
}

holon &world_worker::local_holon() { return *_impl->h; }

const SceneWorld &world_worker::world() const {
  if (!_impl->world)
    throw std::logic_error("world_worker: it steps an arena, not a world");
  return *_impl->world;
}

arena_world *world_worker::arena() const { return _impl->arena; }

} // namespace ariadne
} // namespace cvc

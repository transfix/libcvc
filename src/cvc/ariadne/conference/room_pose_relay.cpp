/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <cmath>
#include <cvc/ariadne/conference/room_aoi.h>
#include <cvc/ariadne/conference/room_entities.h>
#include <cvc/ariadne/conference/room_pose_relay.h>
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/pose_stream.h>
#include <cvc/state/state_transport.h>
#include <map>
#include <mutex>
#include <set>
#include <utility>
#include <vector>

namespace cvc {
namespace ariadne {
namespace conference {

std::uint32_t pose_send_interval_steps(double rtt_ms, std::uint32_t current) noexcept {
  if (!(rtt_ms >= 0.0))
    return current != 0 ? current : 2;
  // The thresholds move 10% away from the current rate, so it holds near one.
  double fast = 80.0, mid = 160.0;
  if (current == 1)
    fast *= 1.1;
  else if (current == 2)
    fast *= 0.9, mid *= 1.1;
  else if (current == 3)
    mid *= 0.9;
  return rtt_ms < fast ? 1 : (rtt_ms < mid ? 2 : 3);
}

namespace {
// One viewer's stream.
struct viewer {
  pose_stream_encoder enc;
  std::uint32_t interval = 0; // steps between snapshots (pose_send_interval_steps)
  std::uint32_t phase = 0;    // spreads viewers on the same interval over the steps
  std::uint64_t key_tick = 0; // its stream's last restart that was written (0: none yet)
  double rtt_ms = -1.0;
  bool on_lane = false; // its stream is the acked one on its pose lane
  std::map<std::string, entity_interest> interest; // by entity pid (entity_enter_m > 0)
};
} // namespace

bool step_entity_interest(entity_interest &s, double d, double enter_m, double exit_m,
                          std::uint64_t tick, std::uint64_t dwell_ticks) noexcept {
  exit_m = std::max(exit_m, enter_m);
  if (d <= enter_m || (s.in && d <= exit_m)) {
    s.in = true;
    s.beyond = false;
    return true;
  }
  if (!s.in)
    return false;
  // In, and past the exit radius: out once it has stayed there long enough.
  if (!s.beyond) {
    s.beyond = true;
    s.beyond_since = tick;
  }
  if (tick >= s.beyond_since + dwell_ticks) {
    s.in = false;
    s.beyond = false;
  }
  return s.in;
}

struct room_pose_relay::impl {
  config cfg;
  std::vector<cvc::state_transport *> transports;
  std::map<std::string, viewer> viewers;
  std::map<std::string, double> rtts; // measured before a viewer's first step, too
  std::uint32_t next_phase = 0;
  stats st;
  pose_snapshot_lane *lane = nullptr;
  std::mutex ack_mu; // acks arrive on lane threads
  std::vector<std::pair<std::string, std::uint32_t>> acks;
};

room_pose_relay::room_pose_relay(config c) : _impl(std::make_unique<impl>()) { _impl->cfg = c; }
room_pose_relay::room_pose_relay() : room_pose_relay(config{}) {}
room_pose_relay::~room_pose_relay() = default;

void room_pose_relay::restart(config c) {
  _impl->cfg = c;
  for (auto &[pid, v] : _impl->viewers) {
    v.enc.reset();
    v.key_tick = 0;
  }
}

void room_pose_relay::add_transport(cvc::state_transport *tp) {
  if (tp &&
      std::find(_impl->transports.begin(), _impl->transports.end(), tp) == _impl->transports.end())
    _impl->transports.push_back(tp);
}

void room_pose_relay::set_lane(pose_snapshot_lane *lane) { _impl->lane = lane; }

void room_pose_relay::acknowledge(const std::string &pid, std::uint32_t seq) {
  std::lock_guard<std::mutex> lk(_impl->ack_mu);
  _impl->acks.emplace_back(pid, seq);
}

void room_pose_relay::set_rtt(const std::string &pid, double rtt_ms) {
  _impl->rtts[pid] = rtt_ms;
  const auto it = _impl->viewers.find(pid);
  if (it != _impl->viewers.end()) {
    it->second.rtt_ms = rtt_ms;
    it->second.interval = pose_send_interval_steps(rtt_ms, it->second.interval);
  }
}

std::uint32_t room_pose_relay::interval_steps(const std::string &pid) const {
  const auto it = _impl->viewers.find(pid);
  return it == _impl->viewers.end() ? 0 : it->second.interval;
}

void room_pose_relay::step(const holon &server, std::uint64_t step, const aoi_snapshot *aoi,
                           const std::vector<pose_subject> *entities) {
  impl &m = *_impl;
  const std::vector<std::string> pids = server.participants();
  // Forget viewers that left (their next connection starts a fresh stream).
  const std::set<std::string> present(pids.begin(), pids.end());
  for (auto it = m.viewers.begin(); it != m.viewers.end();)
    it = present.count(it->first) ? std::next(it) : m.viewers.erase(it);
  for (auto it = m.rtts.begin(); it != m.rtts.end();)
    it = present.count(it->first) ? std::next(it) : m.rtts.erase(it);
  // The lane acks since the last step: each moves its viewer's base on.
  std::vector<std::pair<std::string, std::uint32_t>> acks;
  {
    std::lock_guard<std::mutex> lk(m.ack_mu);
    acks.swap(m.acks);
  }
  for (const auto &[pid, seq] : acks) {
    const auto it = m.viewers.find(pid);
    if (it != m.viewers.end() && it->second.on_lane && it->second.enc.ack(seq))
      ++m.st.acks;
  }
  if (pids.empty() || m.transports.empty())
    return;

  // Every participant's pose once.
  struct pose_of {
    std::string pid;
    cvc::physics::body_state state;
    double steer;       // a driver's vehicle's (OW5n)
    std::string joints; // a humanoid's joint block (humanoid@1)
  };
  std::vector<pose_of> poses;
  poses.reserve(pids.size());
  for (const std::string &pid : pids) {
    pose_of p{pid, server.state(pid), server.steer(pid), std::string()};
    humanoid_pose joints;
    if (server.humanoid_pose(pid, joints))
      p.joints = encode_humanoid_pose(joints);
    poses.push_back(std::move(p));
  }
  const std::uint64_t tick = server.tick();
  // The entities a participant drives or is: in every viewer's area of interest (or its own).
  const bool aoi_on = entities && m.cfg.entity_enter_m > 0.0;
  std::set<std::string> ridden;
  std::map<std::string, std::set<std::string>> own; // viewer -> the entities it drives or is
  if (aoi_on)
    for (const std::string &pid : pids)
      for (const std::uint64_t id : {server.drives(pid), server.embodies(pid)})
        if (id != 0) {
          ridden.insert(entity_pid(id));
          own[pid].insert(entity_pid(id));
        }

  std::vector<pose_subject> subjects;
  for (const std::string &pid : pids) {
    auto [it, fresh] = m.viewers.try_emplace(pid);
    viewer &v = it->second;
    if (fresh) {
      const auto r = m.rtts.find(pid);
      v.rtt_ms = r == m.rtts.end() ? -1.0 : r->second;
      v.interval = pose_send_interval_steps(v.rtt_ms);
      v.phase = m.next_phase++;
      v.enc.set_joints_interval(m.cfg.joints_interval_ticks);
    }
    // On its lane or on its connection: a switch restarts the stream (a keyframe on the new path).
    const bool lane_now = m.lane && m.lane->carries(pid);
    if (lane_now != v.on_lane) {
      v.on_lane = lane_now;
      v.enc.set_acked(lane_now);
      v.key_tick = 0;
    }
    if ((step + v.phase) % v.interval != 0)
      continue;
    const bool key = v.key_tick == 0 || tick >= v.key_tick + m.cfg.keyframe_ticks;
    if (key)
      v.enc.reset(); // every participant it sees, named and absolute
    subjects.clear();
    for (const pose_of &each : poses) {
      const std::string &subject = each.pid;
      pose_subject s;
      s.pid = subject;
      s.state = each.state;
      s.steer = each.steer;
      s.joints = each.joints;
      const aoi_tier tier = aoi ? aoi->tier(pid, subject) : aoi_tier::inner;
      if (!key && tier != aoi_tier::inner) {
        const std::uint64_t last = v.enc.last_sent_tick(subject);
        s.due = last == 0 || tick >= last + m.cfg.push_interval_ticks;
      }
      subjects.push_back(std::move(s));
    }
    if (entities) {
      // Where this viewer stands, for the entities' distances.
      const cvc::physics::vec3 at = server.state(pid).position;
      if (aoi_on) { // forget the interest in entities that went
        std::set<std::string> listed;
        for (const pose_subject &e : *entities)
          listed.insert(e.pid);
        for (auto it = v.interest.begin(); it != v.interest.end();)
          it = listed.count(it->first) ? std::next(it) : v.interest.erase(it);
      }
      const auto mine = own.find(pid);
      for (const pose_subject &e : *entities) {
        const double d = std::hypot(e.state.position.x - at.x, e.state.position.y - at.y);
        if (aoi_on) {
          entity_interest &in = v.interest[e.pid];
          const bool was = in.in;
          bool now = step_entity_interest(in, d, m.cfg.entity_enter_m, m.cfg.entity_exit_m, tick,
                                          m.cfg.entity_dwell_ticks);
          if (!now && ((mine != own.end() && mine->second.count(e.pid)) ||
                       (m.cfg.entity_ridden_for_all && ridden.count(e.pid)))) {
            in.in = now = true; // always in: one it, or anyone, rides
            in.beyond = false;
          }
          if (now != was)
            ++(now ? m.st.entity_in : m.st.entity_out);
          if (!now)
            continue; // out of its interest: in the next snapshot's gone, if it was sent
        }
        pose_subject s = e;
        if (!key) {
          std::uint64_t every = m.cfg.entity_interval_ticks;
          if (m.cfg.entity_near_m > 0.0) {
            if (d > m.cfg.entity_near_m)
              every = d <= std::max(m.cfg.entity_far_m, m.cfg.entity_near_m)
                          ? m.cfg.push_interval_ticks
                          : m.cfg.push_interval_ticks *
                                std::max<std::uint64_t>(1, m.cfg.entity_beyond_factor);
          }
          const std::uint64_t last = v.enc.last_sent_tick(e.pid);
          s.due = last == 0 || tick >= last + every;
        }
        subjects.push_back(std::move(s));
      }
    }
    const cvc::pose_snapshot snap = v.enc.encode(tick, subjects, m.cfg.heartbeat_ticks);
    if (snap.entries.empty() && snap.gone.empty())
      continue; // nothing new for this viewer (it is all still, between heartbeats)
    std::size_t written = 0;
    if (v.on_lane)
      written = m.lane->send(pid, snap) ? 1 : 0;
    else
      for (cvc::state_transport *tp : m.transports)
        if ((written = tp->push_pose_snapshot_to(pid, snap)) > 0)
          break;
    if (written == 0) {
      ++m.st.unsent;
      continue; // not connected here (yet), or backed up: the next snapshot carries it
    }
    if (v.on_lane)
      ++m.st.lane; // its base moves on the viewer's ack, not here
    else
      v.enc.commit();
    if (key)
      v.key_tick = tick;
    ++m.st.snapshots;
    m.st.entries += snap.entries.size();
  }
}

room_pose_relay::stats room_pose_relay::take_stats() {
  const stats s = _impl->st;
  _impl->st = stats{};
  return s;
}

} // namespace conference
} // namespace ariadne
} // namespace cvc

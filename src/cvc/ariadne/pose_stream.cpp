/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <cmath>
#include <cstdint>
#include <cvc/ariadne/pose_stream.h>
#include <deque>
#include <limits>
#include <map>
#include <set>
#include <utility>

namespace cvc {
namespace ariadne {

namespace {
constexpr double kMetre = 1000.0; // mm
constexpr double kUnit = 32767.0; // quaternion component scale
constexpr double kRate = 1000.0;  // mrad/s
constexpr double kSteer = 1e6;    // microradians

std::int32_t to_fixed(double v, double scale) {
  const double s = std::round(v * scale);
  if (!(s == s)) // NaN
    return 0;
  constexpr double lo = static_cast<double>(std::numeric_limits<std::int32_t>::min());
  constexpr double hi = static_cast<double>(std::numeric_limits<std::int32_t>::max());
  return static_cast<std::int32_t>(s < lo ? lo : (s > hi ? hi : s));
}

// a - b and a + b, wrapping like the int32 the wire carries (a difference never overflows a
// decoder that adds it back the same way).
std::int32_t sub(std::int32_t a, std::int32_t b) {
  return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) - static_cast<std::uint32_t>(b));
}
std::int32_t add(std::int32_t a, std::int32_t b) {
  return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) + static_cast<std::uint32_t>(b));
}

// An entry's numbers: a slot's absolute pose (its first entry), the difference from what the slot
// was last sent, and that difference added back.
void put_absolute(cvc::pose_entry &e, const pose_q &q) {
  e.x = q.x, e.y = q.y, e.z = q.z;
  e.vx = q.vx, e.vy = q.vy, e.vz = q.vz;
  e.qw = q.qw, e.qx = q.qx, e.qy = q.qy, e.qz = q.qz;
  e.wx = q.wx, e.wy = q.wy, e.wz = q.wz;
  e.steer = q.steer;
}
void put_difference(cvc::pose_entry &e, const pose_q &q, const pose_q &was) {
  e.x = sub(q.x, was.x), e.y = sub(q.y, was.y), e.z = sub(q.z, was.z);
  e.vx = sub(q.vx, was.vx), e.vy = sub(q.vy, was.vy), e.vz = sub(q.vz, was.vz);
  e.qw = sub(q.qw, was.qw), e.qx = sub(q.qx, was.qx), e.qy = sub(q.qy, was.qy);
  e.qz = sub(q.qz, was.qz);
  e.wx = sub(q.wx, was.wx), e.wy = sub(q.wy, was.wy), e.wz = sub(q.wz, was.wz);
  e.steer = sub(q.steer, was.steer);
}
pose_q absolute_of(const cvc::pose_entry &e) {
  pose_q q{e.x, e.y, e.z, e.vx, e.vy, e.vz, e.qw, e.qx, e.qy, e.qz};
  q.wx = e.wx, q.wy = e.wy, q.wz = e.wz;
  q.steer = e.steer;
  return q;
}
void add_difference(pose_q &q, const cvc::pose_entry &e) {
  q.x = add(q.x, e.x), q.y = add(q.y, e.y), q.z = add(q.z, e.z);
  q.vx = add(q.vx, e.vx), q.vy = add(q.vy, e.vy), q.vz = add(q.vz, e.vz);
  q.qw = add(q.qw, e.qw), q.qx = add(q.qx, e.qx), q.qy = add(q.qy, e.qy);
  q.qz = add(q.qz, e.qz);
  q.wx = add(q.wx, e.wx), q.wy = add(q.wy, e.wy), q.wz = add(q.wz, e.wz);
  q.steer = add(q.steer, e.steer);
}

// A slot's sample: its angular velocity and steering angle when the snapshot carries them.
pose_sample sample_of(const std::string &pid, const pose_q &q, bool motion) {
  pose_sample s{pid, dequantize_pose(q), std::nullopt};
  if (motion)
    s.steer = dequantize_steer(q);
  else
    s.state.angular_velocity = {};
  return s;
}

// One connection's view of a participant: its slot and what it was last sent, and the joint block
// it was last sent and when.
struct sent_state {
  std::uint32_t slot = 0;
  pose_q q;
  std::uint64_t tick = 0;
  std::string joints;
  std::uint64_t joints_tick = 0;
};
} // namespace

pose_q quantize_pose(const cvc::physics::body_state &s, double steer) {
  pose_q q;
  q.x = to_fixed(s.position.x, kMetre);
  q.y = to_fixed(s.position.y, kMetre);
  q.z = to_fixed(s.position.z, kMetre);
  q.vx = to_fixed(s.linear_velocity.x, kMetre);
  q.vy = to_fixed(s.linear_velocity.y, kMetre);
  q.vz = to_fixed(s.linear_velocity.z, kMetre);
  // One sign of the quaternion (w >= 0), so a rotation that did not change sends no difference.
  const double sign = s.rotation.w < 0.0 ? -1.0 : 1.0;
  q.qw = to_fixed(sign * s.rotation.w, kUnit);
  q.qx = to_fixed(sign * s.rotation.x, kUnit);
  q.qy = to_fixed(sign * s.rotation.y, kUnit);
  q.qz = to_fixed(sign * s.rotation.z, kUnit);
  q.wx = to_fixed(s.angular_velocity.x, kRate);
  q.wy = to_fixed(s.angular_velocity.y, kRate);
  q.wz = to_fixed(s.angular_velocity.z, kRate);
  q.steer = to_fixed(steer, kSteer);
  return q;
}

double dequantize_steer(const pose_q &q) { return q.steer / kSteer; }

cvc::physics::body_state dequantize_pose(const pose_q &q) {
  cvc::physics::body_state s;
  s.position = {q.x / kMetre, q.y / kMetre, q.z / kMetre};
  s.linear_velocity = {q.vx / kMetre, q.vy / kMetre, q.vz / kMetre};
  const double w = q.qw / kUnit, x = q.qx / kUnit, y = q.qy / kUnit, z = q.qz / kUnit;
  const double n = std::sqrt(w * w + x * x + y * y + z * z);
  s.rotation = n > 1e-9 ? cvc::physics::quat{w / n, x / n, y / n, z / n} : cvc::physics::quat{};
  s.angular_velocity = {q.wx / kRate, q.wy / kRate, q.wz / kRate};
  s.active = true;
  return s;
}

// ── encoder ──

struct pose_stream_encoder::impl {
  // Committed: what the connection has.
  std::map<std::string, sent_state> sent;
  std::uint32_t next_slot = 1;
  std::uint32_t seq = 0;
  bool restart = true;
  // The last encode(), until it is committed.
  bool have_pending = false;
  std::map<std::string, sent_state> pending_sent;
  std::uint32_t pending_next_slot = 1;
  std::uint32_t pending_seq = 0;
  // Acked mode (set_acked): every snapshot encoded since the base was acknowledged, oldest first,
  // each with its own seq and the state the viewer has once it applies it.
  struct unacked {
    std::uint32_t seq = 0;
    std::uint64_t order = 0; // encode order: an ack never moves the base back
    std::map<std::string, sent_state> sent;
    std::uint32_t next_slot = 1;
  };
  bool acked = false;
  std::uint32_t issued = 0; // the last seq handed out in acked mode
  std::uint64_t joints_every = 0; // set_joints_interval
  std::uint64_t order = 0, base_order = 0;
  std::deque<unacked> ring;
};

pose_stream_encoder::pose_stream_encoder() : _impl(std::make_unique<impl>()) {}
pose_stream_encoder::~pose_stream_encoder() = default;
pose_stream_encoder::pose_stream_encoder(pose_stream_encoder &&) noexcept = default;
pose_stream_encoder &pose_stream_encoder::operator=(pose_stream_encoder &&) noexcept = default;

cvc::pose_snapshot pose_stream_encoder::encode(std::uint64_t tick,
                                               const std::vector<pose_subject> &subjects,
                                               std::uint64_t heartbeat_ticks) {
  impl &m = *_impl;
  cvc::pose_snapshot out;
  out.server_tick = tick;
  if (m.acked) // a seq of its own: several are in flight on the base at once
    out.seq = m.issued = m.issued + 1 == 0 ? 1 : m.issued + 1;
  else
    out.seq = m.seq + 1 == 0 ? 1 : m.seq + 1; // 0 is reserved for "restart"
  out.base_seq = m.restart ? 0 : m.seq;
  out.carries = cvc::pose_snapshot::kCarriesMotion | cvc::pose_snapshot::kCarriesJoints;
  std::map<std::string, sent_state> next = m.restart ? std::map<std::string, sent_state>{} : m.sent;
  std::uint32_t next_slot = m.next_slot;
  std::set<std::string> present;
  for (const pose_subject &subject : subjects) {
    present.insert(subject.pid);
    const auto it = next.find(subject.pid);
    if (!subject.due)
      continue;
    const pose_q q = quantize_pose(subject.state, subject.steer);
    cvc::pose_entry e;
    if (it == next.end()) { // new to the connection: named, absolute, with its joints
      sent_state st;
      st.slot = next_slot++;
      st.q = q;
      st.tick = tick;
      st.joints = subject.joints;
      st.joints_tick = tick;
      e.slot = st.slot;
      e.pid = subject.pid;
      e.joints = subject.joints;
      next.emplace(subject.pid, std::move(st));
      put_absolute(e, q);
      out.entries.push_back(std::move(e));
      continue;
    }
    sent_state &st = it->second;
    const bool moved = q != st.q;
    const bool joints = !subject.joints.empty() && subject.joints != st.joints &&
                        tick >= st.joints_tick + m.joints_every;
    if (!moved && !joints && tick < st.tick + heartbeat_ticks)
      continue;
    e.slot = st.slot;
    put_difference(e, q, st.q);
    st.q = q;
    st.tick = tick;
    if (joints) {
      e.joints = subject.joints;
      st.joints = subject.joints;
      st.joints_tick = tick;
    }
    out.entries.push_back(std::move(e));
  }
  for (auto it = next.begin(); it != next.end();) {
    if (present.count(it->first)) {
      ++it;
      continue;
    }
    out.gone.push_back(it->second.slot);
    it = next.erase(it);
  }
  if (m.acked) {
    m.ring.push_back(impl::unacked{out.seq, ++m.order, std::move(next), next_slot});
    if (m.ring.size() > kAckWindow)
      m.ring.pop_front();
    return out;
  }
  m.pending_sent = std::move(next);
  m.pending_next_slot = next_slot;
  m.pending_seq = out.seq;
  m.have_pending = true;
  return out;
}

void pose_stream_encoder::commit() {
  impl &m = *_impl;
  if (m.acked || !m.have_pending)
    return;
  m.sent = std::move(m.pending_sent);
  m.next_slot = m.pending_next_slot;
  m.seq = m.pending_seq;
  m.restart = false;
  m.have_pending = false;
}

void pose_stream_encoder::reset() {
  impl &m = *_impl;
  m.sent.clear();
  m.restart = true;
  m.have_pending = false;
  m.ring.clear(); // only an ack of a snapshot from the restart on moves the base again
}

void pose_stream_encoder::set_acked(bool on) {
  impl &m = *_impl;
  if (m.acked)
    m.seq = m.issued; // seqs carry on either way, so a viewer never sees one repeat
  m.acked = on;
  m.issued = m.seq;
  reset();
}

bool pose_stream_encoder::acked() const noexcept { return _impl->acked; }

bool pose_stream_encoder::ack(std::uint32_t seq) {
  impl &m = *_impl;
  if (!m.acked)
    return false;
  for (auto it = m.ring.begin(); it != m.ring.end(); ++it) {
    if (it->seq != seq)
      continue;
    if (it->order <= m.base_order)
      return false;
    m.sent = std::move(it->sent);
    m.next_slot = it->next_slot;
    m.seq = seq;
    m.restart = false;
    m.base_order = it->order;
    m.ring.erase(m.ring.begin(), std::next(it)); // the base, and every older one with it
    return true;
  }
  return false;
}

void pose_stream_encoder::set_joints_interval(std::uint64_t ticks) { _impl->joints_every = ticks; }

std::uint64_t pose_stream_encoder::last_sent_tick(const std::string &pid) const {
  const auto it = _impl->sent.find(pid);
  return it == _impl->sent.end() ? 0 : it->second.tick;
}

// ── decoder ──

struct pose_stream_decoder::impl {
  struct slot_state {
    std::string pid;
    pose_q q;
  };
  std::map<std::uint32_t, slot_state> slots;
  bool started = false;
  std::uint32_t seq = 0;
  std::uint64_t gaps = 0;
  // set_bases(n > 1): the last `keep` snapshots' slots by seq, oldest first in `base_seqs`.
  std::size_t keep = 1;
  std::map<std::uint32_t, std::map<std::uint32_t, slot_state>> bases;
  std::deque<std::uint32_t> base_seqs;
  std::uint64_t newest_tick = 0;
  std::uint32_t newest_seq = 0; // the highest seq applied since the bases began
  bool any = false;             // a snapshot has been applied since the bases began
  std::set<std::string> carried; // the pids the newest snapshot applied left in its slots
};

namespace {
// The pids of SLOTS; a gone sample, appended to OUT, for each of CARRIED's that is not among them.
// CARRIED becomes them.
template <class Slots>
void report_gone(const Slots &slots, std::set<std::string> &carried,
                 std::vector<pose_sample> &out) {
  std::set<std::string> now;
  for (const auto &[slot, st] : slots)
    now.insert(st.pid);
  for (const std::string &pid : carried)
    if (!now.count(pid)) {
      pose_sample g;
      g.pid = pid;
      g.gone = true;
      out.push_back(std::move(g));
    }
  carried.swap(now);
}
} // namespace

pose_stream_decoder::pose_stream_decoder() : _impl(std::make_unique<impl>()) {}
pose_stream_decoder::~pose_stream_decoder() = default;
pose_stream_decoder::pose_stream_decoder(pose_stream_decoder &&) noexcept = default;
pose_stream_decoder &pose_stream_decoder::operator=(pose_stream_decoder &&) noexcept = default;

bool pose_stream_decoder::decode(const cvc::pose_snapshot &snap, std::vector<pose_sample> &out) {
  impl &m = *_impl;
  if (m.keep > 1) {
    // An acked stream: apply against the base it names, kept by seq.
    const bool newest = !m.any || snap.server_tick > m.newest_tick;
    std::map<std::uint32_t, impl::slot_state> slots;
    if (snap.base_seq != 0) {
      const auto b = m.bases.find(snap.base_seq);
      if (b == m.bases.end()) {
        ++m.gaps;
        return false;
      }
      slots = b->second;
    } else if (newest && m.any && snap.seq <= m.newest_seq) {
      // A new encoder (its seqs start again): the old bases could be mistaken for its own. A
      // keyframe of the same encoder keeps them -- every snapshot until its ack names base 0, and
      // the relay may take the ack of any one of them for the base.
      m.bases.clear();
      m.base_seqs.clear();
    }
    for (std::uint32_t g : snap.gone)
      slots.erase(g);
    std::vector<pose_sample> samples;
    const bool motion = (snap.carries & cvc::pose_snapshot::kCarriesMotion) != 0;
    for (const cvc::pose_entry &e : snap.entries) {
      impl::slot_state *st = nullptr;
      if (!e.pid.empty()) {
        impl::slot_state &n = slots[e.slot];
        n.pid = e.pid;
        n.q = absolute_of(e);
        st = &n;
      } else {
        const auto it = slots.find(e.slot);
        if (it == slots.end())
          continue;
        st = &it->second;
        add_difference(st->q, e);
      }
      samples.push_back(sample_of(st->pid, st->q, motion));
      samples.back().joints = e.joints;
    }
    std::vector<pose_sample> gone; // before SLOTS moves into the bases
    if (newest)
      report_gone(slots, m.carried, gone);
    if (m.bases.emplace(snap.seq, std::move(slots)).second) {
      m.base_seqs.push_back(snap.seq);
      while (m.base_seqs.size() > m.keep) {
        m.bases.erase(m.base_seqs.front());
        m.base_seqs.pop_front();
      }
    }
    if (newest) { // an older one is a base still, but the holon already has newer poses
      m.any = true;
      m.newest_tick = snap.server_tick;
      m.newest_seq = snap.seq;
      out.insert(out.end(), samples.begin(), samples.end());
      out.insert(out.end(), gone.begin(), gone.end());
    }
    return true;
  }
  if (snap.base_seq == 0) {
    m.slots.clear();
    m.started = true;
  } else if (!m.started || snap.base_seq != m.seq) {
    ++m.gaps;
    return false;
  }
  m.seq = snap.seq;
  for (std::uint32_t g : snap.gone)
    m.slots.erase(g);
  const bool motion = (snap.carries & cvc::pose_snapshot::kCarriesMotion) != 0;
  for (const cvc::pose_entry &e : snap.entries) {
    impl::slot_state *st = nullptr;
    if (!e.pid.empty()) { // named: absolute
      impl::slot_state &n = m.slots[e.slot];
      n.pid = e.pid;
      n.q = absolute_of(e);
      st = &n;
    } else {
      const auto it = m.slots.find(e.slot);
      if (it == m.slots.end())
        continue; // a slot this stream never named: nothing to add the difference to
      st = &it->second;
      add_difference(st->q, e);
    }
    out.push_back(sample_of(st->pid, st->q, motion));
    out.back().joints = e.joints;
  }
  report_gone(m.slots, m.carried, out);
  return true;
}

std::uint64_t pose_stream_decoder::gaps() const noexcept { return _impl->gaps; }

void pose_stream_decoder::set_bases(std::size_t n) {
  impl &m = *_impl;
  m.keep = n == 0 ? 1 : n;
  m.bases.clear();
  m.base_seqs.clear();
  m.any = false;
  m.newest_tick = 0;
  m.newest_seq = 0;
  m.carried.clear();
}

} // namespace ariadne
} // namespace cvc

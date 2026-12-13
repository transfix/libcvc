/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_ARIADNE_POSE_STREAM_H__
#define __CVC_ARIADNE_POSE_STREAM_H__

#include <cstddef>
#include <cstdint>
#include <cvc/physics/body.h>
#include <cvc/state/pose_snapshot.h>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {

// ----------------
// The conference's pose stream: avatar poses as compact per-connection snapshots
// ----------------
// The relay sends each viewer, every room step it is due (room_pose_relay), ONE cvc::pose_snapshot
// of the participants it sees, instead of their poses as room-tree leaves (about 110 bytes for each
// changed number). An entry is the participant's pose quantized -- millimetres, mm/s, quaternion
// components times 32767 -- and taken as the difference from what this connection was last sent for
// it, so a walking avatar costs about a dozen bytes and a still one two (a heartbeat) or nothing.
//
// The encoder is the relay's end of one connection, the decoder the client's. A snapshot is a
// difference from the one before it on the same connection (base_seq), which the reliable, ordered
// transports guarantee arrives; a base_seq of 0 restarts the stream (every slot named afresh). A
// snapshot the relay could not write is not lost: the encoder only moves on at commit(), so the
// next one carries the difference from what the viewer actually has.

// A pose in the stream's units, with its angular velocity (mrad/s) and a vehicle's steering angle
// (microradians, + left; 0 for anything that does not steer).
struct pose_q {
  std::int32_t x = 0, y = 0, z = 0;
  std::int32_t vx = 0, vy = 0, vz = 0;
  std::int32_t qw = 0, qx = 0, qy = 0, qz = 0;
  std::int32_t wx = 0, wy = 0, wz = 0;
  std::int32_t steer = 0;
  bool operator==(const pose_q &o) const {
    return x == o.x && y == o.y && z == o.z && vx == o.vx && vy == o.vy && vz == o.vz &&
           qw == o.qw && qx == o.qx && qy == o.qy && qz == o.qz && wx == o.wx && wy == o.wy &&
           wz == o.wz && steer == o.steer;
  }
  bool operator!=(const pose_q &o) const { return !(*this == o); }
};
pose_q quantize_pose(const cvc::physics::body_state &s, double steer = 0.0);
// Back to a body_state (the rotation renormalized, the angular velocity the stream's).
cvc::physics::body_state dequantize_pose(const pose_q &q);
// The steering angle (rad) of a pose in the stream's units.
double dequantize_steer(const pose_q &q);

// What a viewer may be sent this step about one participant: its pose, angular velocity and (a
// vehicle's, or a driver's riding one) steering angle (rad, + left).
struct pose_subject {
  std::string pid;
  cvc::physics::body_state state;
  double steer = 0.0;
  bool due = true; // false: it stays known to the viewer, but no entry this step
  // A humanoid's joint block now (humanoid_pose.h's bytes); empty for anything else.
  std::string joints;
};

class pose_stream_encoder {
public:
  pose_stream_encoder();
  ~pose_stream_encoder();
  pose_stream_encoder(pose_stream_encoder &&) noexcept;
  pose_stream_encoder &operator=(pose_stream_encoder &&) noexcept;

  // The snapshot at `tick` of `subjects`: an entry for each due one that is new to the connection
  // (its pid and absolute pose), has moved since it was last sent (the difference), or has not been
  // sent for `heartbeat_ticks` (an empty entry: still here, at this tick); `gone` for each
  // participant sent before that is not among `subjects`. Its seq and base_seq follow the last
  // commit. Nothing changes until commit(); a second encode() without one starts again from the
  // last commit, so an unwritten snapshot's changes are carried by the next.
  cvc::pose_snapshot encode(std::uint64_t tick, const std::vector<pose_subject> &subjects,
                            std::uint64_t heartbeat_ticks);
  // The last encode() was written: the connection now has it. (Acked mode: no-op; see ack.)
  void commit();
  // Start the stream again: the next snapshot names every slot afresh, with base_seq 0.
  void reset();

  // ACKED mode, for an unreliable path (the fast lane, room_lane.h): a written snapshot is not
  // known to have arrived, so nothing is committed on write. Every encode() gets a seq of its own
  // and its state is kept (the last kAckWindow of them) until the viewer acknowledges a seq; that
  // snapshot then becomes the base the next ones differ from. A lost snapshot costs only its own
  // latency: the next one still differs from what the viewer has. Switching the mode restarts the
  // stream.
  static constexpr std::size_t kAckWindow = 64;
  void set_acked(bool on);
  bool acked() const noexcept;
  // The viewer applied snapshot SEQ (acked mode): it becomes the base. False for a seq that is
  // unknown, out of the window, or older than the base already acknowledged.
  bool ack(std::uint32_t seq);
  // The tick `pid` was last committed at, 0 if never (or since it went).
  std::uint64_t last_sent_tick(const std::string &pid) const;
  // A subject's joint block goes into its entry when it is new to the connection, or has changed
  // and was last put in at least `ticks` ago (0, the default: whenever it changed): the room's
  // relay sends them about 30 times a second (room_pose_relay::config::joints_interval_ticks).
  // An entry is written for a block due even when the pose has not moved. A block is absolute,
  // so a snapshot that is lost costs only until the next one.
  void set_joints_interval(std::uint64_t ticks);

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

// A participant's pose from one snapshot. STEER is set when the snapshot carries its angular
// velocity and steering angle (pose_snapshot::kCarriesMotion, OW5n): then state.angular_velocity
// is the relay's and *steer its steering angle (rad, + left). A relay before it carries neither,
// and its samples' angular velocity is zero and steer unset: not known, rather than not turning.
struct pose_sample {
  std::string pid;
  cvc::physics::body_state state;
  std::optional<double> steer;
  // The joint block the entry carried (humanoid_pose.h's bytes; pose_snapshot::kCarriesJoints),
  // empty when it carried none: the participant's last one still holds.
  std::string joints;
  // The stream no longer carries PID (it went out of the viewer's area of interest, or left): no
  // state. A participant's comes and goes with the roster instead; an entity's playout lets it go.
  bool gone = false;
};

class pose_stream_decoder {
public:
  pose_stream_decoder();
  ~pose_stream_decoder();
  pose_stream_decoder(pose_stream_decoder &&) noexcept;
  pose_stream_decoder &operator=(pose_stream_decoder &&) noexcept;

  // Apply `snap`, appending a sample to `out` for each of its entries (at snap.server_tick),
  // then a gone sample (pose_sample::gone) for each pid the stream carried before it and no longer
  // does: one in its gone, or one a keyframe leaves out.
  // False, with nothing applied, when it is not the next one (its base_seq is not the seq last
  // applied, nor 0): the stream is out of step, and waits for a restart.
  //
  // With set_bases(n > 1), for an acked stream (pose_stream_encoder::set_acked): the states of the
  // last n snapshots applied are kept, and `snap` is applied against whichever one its base_seq
  // names (false, counted as a gap, when it is not among them). Snapshots arrive in any order: one
  // whose server_tick is not newer than the newest applied is kept as a base but gives no samples
  // (true, so it may still be acknowledged). A keyframe (base_seq 0) keeps the older bases, since
  // its encoder's seqs carry on; one whose seq goes back (a new encoder) forgets them.
  bool decode(const cvc::pose_snapshot &snap, std::vector<pose_sample> &out);
  // Keep the last `n` snapshots' states as bases (default 1: the reliable stream's rule).
  void set_bases(std::size_t n);
  // Snapshots refused for being out of step.
  std::uint64_t gaps() const noexcept;

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_POSE_STREAM_H__

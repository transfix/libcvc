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

#ifndef __CVC_STATE_LINK_STATS_H__
#define __CVC_STATE_LINK_STATS_H__

#include <array>
#include <atomic>
#include <cstdint>
#include <cvc/core/namespace.h>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace cvc {

struct state_call_member; // state_call_gate.h

// ----------------
// cvc::state_link_stats
// ----------------
// The quality of ONE transport connection (a link): traffic both ways and the round-trip time
// measured by the transport's Ping/Pong probe (state_transport.proto). Every connection of
// state_transport_ws and state_transport_grpc owns one, so a client's link to its relay, a relay's
// link to each client, and a server's links to other servers (delegation peers included) are all
// measured the same way. Counters are lock-free: the reader thread notes inbound bytes, any writer
// notes outbound bytes, and the pinger notes round trips concurrently.
//
// RTT: rtt_ms is the MEDIAN of the last kRttWindow round trips, so a one-off stall (a probe that
// waited while a browser tab was frozen) does not distort it for long -- an average would carry a
// multi-second outlier for dozens of probes. Last and min are kept beside it. All negative until
// the first Pong.
class state_link_stats {
public:
  void note_rx(std::size_t bytes) noexcept;
  void note_tx(std::size_t bytes) noexcept;
  // The next Ping's sequence number (and counts the Ping as sent).
  std::uint64_t next_ping_seq() noexcept;
  // A Pong arrived: rtt_ns is now minus the echoed sent_ns, on the sender's own clock.
  void note_rtt(std::int64_t rtt_ns) noexcept;
  // ... and it carried the answerer's wall clock (Pong.wall_ns): the peer's clock is taken to have
  // read peer_wall_ns half a round trip ago. `local_wall_ns` is this end's wall clock now (0: read
  // it); a test passes its own.
  void note_peer_clock(std::int64_t peer_wall_ns, std::int64_t rtt_ns,
                       std::int64_t local_wall_ns = 0) noexcept;
  // A media frame for this link was written, or dropped because the link could not take it (a
  // backed-up send buffer, a stalled write): the share dropped is how far the link falls short.
  void note_media_sent() noexcept;
  void note_media_dropped() noexcept;

  struct counters {
    std::uint64_t bytes_in = 0, bytes_out = 0;
    std::uint64_t frames_in = 0, frames_out = 0;
    std::uint64_t pings_sent = 0, pongs_received = 0;
    std::uint64_t media_sent = 0, media_dropped = 0;
    double rtt_ms = -1.0, rtt_last_ms = -1.0, rtt_min_ms = -1.0;
    // The peer's clock minus this end's, in ms (peer_clock: known). It is the reading with the
    // shortest round trip among the last kRttWindow, whose half-round-trip guess is the tightest
    // (as NTP picks); clock_rtt_ms is that round trip, the reading's error bound.
    bool peer_clock = false;
    double clock_offset_ms = 0.0, clock_rtt_ms = -1.0;
  };
  counters read() const noexcept;

  static constexpr int kRttWindow = 8;

private:
  std::atomic<std::uint64_t> _bytes_in{0}, _bytes_out{0};
  std::atomic<std::uint64_t> _frames_in{0}, _frames_out{0};
  std::atomic<std::uint64_t> _pings{0}, _pongs{0};
  std::atomic<std::uint64_t> _media_sent{0}, _media_dropped{0};
  // RTTs in microseconds (-1 = none yet): the recent window (ring) for the median, last, and min.
  mutable std::mutex _rtt_mu;
  std::array<std::int64_t, kRttWindow> _rtt_ring{};
  int _rtt_count = 0, _rtt_next = 0;
  std::atomic<std::int64_t> _rtt_last_us{-1}, _rtt_min_us{-1};
  // The peer clock readings (round trip, offset) in microseconds, under _rtt_mu.
  std::array<std::pair<std::int64_t, std::int64_t>, kRttWindow> _clock_ring{};
  int _clock_count = 0, _clock_next = 0;
};

// One link as a transport reports it (state_transport::link_reports()).
struct state_link_report {
  std::string transport;      // "ws" | "grpc"
  std::string remote_node_id; // the peer's node id (from its Hello); "" before the Hello
  std::string remote_device_id; // the device id its Hello carried; "" when none
  std::string remote_local_address; // the address its Hello reported for its own end; "" when none
  std::string remote_address;       // an accepted link's peer address, as the transport saw it
  std::uint64_t connection = 0; // the transport's number for it, unique while the transport runs
  bool secure = false;          // it is TLS (an accepted stream on a gRPC relay with --tls-cert)
  bool accepted = false;      // this end ACCEPTED the connection (a relay's link to a client)
  // It holds its node id at the transport's inbound gate (always true without one): a relay
  // writes a participant's per-link values (net.relay, device) only from the link holding it.
  bool holds_id = true;
  // Its device proof checked out against the device id's pin (state_device_key.h); a relay gives a
  // device's tag (and later its roles) to a verified link only.
  bool device_verified = false;
  // The device key it proved (32 raw Ed25519 bytes), "" unless device_verified: a relay publishes
  // it for the participant the link holds (RELAY_STREAMS.md §2.2, X9).
  std::string remote_device_key;
  double age_s = 0.0;         // since the connection opened
  double idle_s = 0.0;        // since the last inbound frame
  // The silence the peer last asked this end to allow (Ping.quiet_ms: a hidden browser page), in
  // seconds, before this end's own limit; 0 when it asks for none.
  double quiet_s = 0.0;
  state_link_stats::counters stats;
  // A call connection's member (state_call_gate.h), once it has joined its call's room; null for
  // any other link.
  std::shared_ptr<const state_call_member> call;
};

// Turns successive cumulative link reports into rates. update() is called periodically (say once a
// second) with the transports' current reports; it returns each link's bytes-per-second since the
// previous call, keyed like key_of(). A link seen for the first time reports 0 (no interval yet).
class state_link_rate_meter {
public:
  struct rate {
    double in_bps = 0.0, out_bps = 0.0;
  };
  std::map<std::string, rate> update(const std::vector<state_link_report> &reports, double now_s);
  // "<transport>:<remote node id>" (+ ":in" for an accepted link), unique per live link.
  static std::string key_of(const state_link_report &r);

private:
  struct sample {
    std::uint64_t bytes_in = 0, bytes_out = 0;
    double t = 0.0;
  };
  std::map<std::string, sample> _last;
};

} // namespace cvc

#endif // __CVC_STATE_LINK_STATS_H__

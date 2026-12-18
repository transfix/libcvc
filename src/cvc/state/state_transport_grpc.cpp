/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include "grpc_dns_resolver.h"
#include "pose_snapshot_wire.h"
#include "proto/state_transport.grpc.pb.h"
#include "proto/state_transport.pb.h"
#include "relay_stream_wire.h"

#include <algorithm>
#include <chrono>
#include <cstdio> // the write watchdog's report
#include <cvc/state/state.h> // isValidStateName: a call member's pid
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_device_key.h>
#include <cvc/state/state_identity.h> // constant_time_equal
#include <cvc/state/state_message_bus.h>
#include <cvc/state/state_transport_grpc.h>
#include <functional>
#include <grpcpp/grpcpp.h>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace cvc {

namespace {

namespace pb = ::cvc::transport::v1;

// Steady-clock nanoseconds: the link probe's clock (a Ping carries it; the Pong echoes it back to
// the same process, so no cross-host clock sync is involved) and the link report's age / idle base.
inline std::int64_t link_now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// Largest gRPC message we accept/send, in bytes. The gRPC default receive cap is ~4 MiB, too small
// for a large binary message payload (a 1080p RGBA frame is ~8 MiB); match the IPC transport's
// 64 MiB frame cap so both wire paths agree on the ceiling.
constexpr int kMaxGrpcMessageBytes = 64 * 1024 * 1024;

// Queue probes (state_transport_grpc::set_media_delay_drop). A probe is a Ping whose seq has the
// top bit set, so its Pong is told apart from the link probe's (which feeds the RTT stats). One
// follows the loss-tolerant writes on a stream at most every kProbeIntervalNs, once kProbeBytes
// more have been written; at most kMaxProbes are out at once. The base round trip is the least
// probe round trip over the last kBaseRttWindowNs (two half-window buckets).
constexpr std::uint64_t kProbeSeqBit = std::uint64_t{1} << 63;
constexpr std::int64_t kProbeIntervalNs = 50'000'000;
constexpr std::uint64_t kProbeBytes = 1024;
constexpr std::size_t kMaxProbes = 8;
constexpr std::int64_t kBaseRttWindowNs = 10'000'000'000;
// How long a pose snapshot waits for a busy stream before it is skipped.
constexpr std::uint64_t kPoseLockWaitNs = 1'000'000;

pb::MutationOp encode_op(state_mutation_op op) {
  switch (op) {
  case state_mutation_op::set_value:
    return pb::MUTATION_OP_SET_VALUE;
  case state_mutation_op::set_data:
    return pb::MUTATION_OP_SET_DATA;
  case state_mutation_op::set_comment:
    return pb::MUTATION_OP_SET_COMMENT;
  case state_mutation_op::set_hidden:
    return pb::MUTATION_OP_SET_HIDDEN;
  case state_mutation_op::set_read_only:
    return pb::MUTATION_OP_SET_READ_ONLY;
  case state_mutation_op::touch:
    return pb::MUTATION_OP_TOUCH;
  case state_mutation_op::reset_node:
    return pb::MUTATION_OP_RESET_NODE;
  case state_mutation_op::delete_subtree:
    return pb::MUTATION_OP_DELETE_SUBTREE;
  case state_mutation_op::delegate_subtree:
    return pb::MUTATION_OP_DELEGATE_SUBTREE;
  case state_mutation_op::revoke_delegation:
    return pb::MUTATION_OP_REVOKE_DELEGATION;
  case state_mutation_op::set_property:
    return pb::MUTATION_OP_SET_PROPERTY;
  }
  return pb::MUTATION_OP_UNSPECIFIED;
}

state_mutation_op decode_op(pb::MutationOp op) {
  switch (op) {
  case pb::MUTATION_OP_SET_VALUE:
    return state_mutation_op::set_value;
  case pb::MUTATION_OP_SET_DATA:
    return state_mutation_op::set_data;
  case pb::MUTATION_OP_SET_COMMENT:
    return state_mutation_op::set_comment;
  case pb::MUTATION_OP_SET_HIDDEN:
    return state_mutation_op::set_hidden;
  case pb::MUTATION_OP_SET_READ_ONLY:
    return state_mutation_op::set_read_only;
  case pb::MUTATION_OP_TOUCH:
    return state_mutation_op::touch;
  case pb::MUTATION_OP_RESET_NODE:
    return state_mutation_op::reset_node;
  case pb::MUTATION_OP_DELETE_SUBTREE:
    return state_mutation_op::delete_subtree;
  case pb::MUTATION_OP_DELEGATE_SUBTREE:
    return state_mutation_op::delegate_subtree;
  case pb::MUTATION_OP_REVOKE_DELEGATION:
    return state_mutation_op::revoke_delegation;
  case pb::MUTATION_OP_SET_PROPERTY:
    return state_mutation_op::set_property;
  default:
    return state_mutation_op::set_value;
  }
}

// Shared state_payload <-> pb::Payload mapping, used by both Mutation framing
// and the snapshot entry's data() payload.
void set_pb_payload(pb::Payload *p, const state_payload &pl) {
  switch (pl.kind) {
  case state_payload_kind::none:
    p->set_none(true);
    break;
  case state_payload_kind::inline_bytes:
    p->set_inline_bytes(std::string(pl.inline_bytes.begin(), pl.inline_bytes.end()));
    break;
  case state_payload_kind::blob: {
    auto *b = p->mutable_blob();
    b->set_digest(pl.blob.digest);
    b->set_size_bytes(pl.blob.size_bytes);
    b->set_codec(pl.blob.codec);
    break;
  }
  }
}

void read_pb_payload(const pb::Payload &p, state_payload &pl) {
  switch (p.kind_case()) {
  case pb::Payload::kInlineBytes: {
    const std::string &s = p.inline_bytes();
    pl.kind = state_payload_kind::inline_bytes;
    pl.inline_bytes.assign(s.begin(), s.end());
    break;
  }
  case pb::Payload::kBlob:
    pl.kind = state_payload_kind::blob;
    pl.blob.digest = p.blob().digest();
    pl.blob.size_bytes = p.blob().size_bytes();
    pl.blob.codec = p.blob().codec();
    break;
  case pb::Payload::kNone:
  case pb::Payload::KIND_NOT_SET:
    pl.kind = state_payload_kind::none;
    break;
  }
}

void encode_mutation(const state_mutation &m, pb::Mutation *out) {
  out->set_cluster_id(m.cluster_id);
  out->set_tree_id(m.tree_id);
  out->set_origin_node_id(m.origin_node_id);
  out->set_sequence(m.sequence);
  out->set_mutation_id(m.mutation_id);
  out->set_path(m.path);
  out->set_op(encode_op(m.op));
  out->set_type_name(m.type_name);
  out->set_string_value(m.string_value);
  out->set_latest_value_only(m.latest_value_only);
  out->set_hlc_time(m.hlc_time);

  set_pb_payload(out->mutable_payload(), m.payload);
}

state_mutation decode_mutation(const pb::Mutation &in) {
  state_mutation m;
  m.cluster_id = in.cluster_id();
  m.tree_id = in.tree_id();
  m.origin_node_id = in.origin_node_id();
  m.sequence = in.sequence();
  m.mutation_id = in.mutation_id();
  m.path = in.path();
  m.op = decode_op(in.op());
  m.type_name = in.type_name();
  m.string_value = in.string_value();
  m.latest_value_only = in.latest_value_only();
  m.hlc_time = in.hlc_time();
  if (in.has_payload())
    read_pb_payload(in.payload(), m.payload);
  return m;
}

void encode_message(const state_message &m, pb::Message *out) {
  out->set_cluster_id(m.cluster_id);
  out->set_origin_node_id(m.origin_node_id);
  out->set_message_id(m.message_id);
  out->set_path(m.path);
  out->set_ttl_hops(m.ttl_hops);
  out->set_content_type(m.content_type);
  out->set_string_value(m.string_value);
  out->set_bytes_payload(std::string(m.bytes.begin(), m.bytes.end()));
}

state_message decode_message(const pb::Message &in) {
  state_message m;
  m.cluster_id = in.cluster_id();
  m.origin_node_id = in.origin_node_id();
  m.message_id = in.message_id();
  m.path = in.path();
  m.ttl_hops = in.ttl_hops();
  m.content_type = in.content_type();
  m.string_value = in.string_value();
  const std::string &b = in.bytes_payload();
  m.bytes.assign(b.begin(), b.end());
  return m;
}

cvc::media_frame decode_media(const pb::MediaFrame &in) {
  cvc::media_frame m;
  m.origin_node_id = in.origin_node_id();
  m.stream_id = in.stream_id();
  m.codec = in.codec();
  m.width = in.width();
  m.height = in.height();
  m.seq = in.seq();
  m.pts_seconds = in.pts_seconds();
  m.sample_rate = in.sample_rate();
  m.channels = in.channels();
  m.layer = in.layer();
  const std::string &p = in.payload();
  m.payload.assign(p.begin(), p.end());
  return m;
}

// Encode `entries` into `rsp`, skipping each one `view` (when given) would not deliver. The single
// SnapshotEntry encoding behind the admit snapshot, the request responder and the targeted push.
// Returns the number of entries encoded.
std::size_t fill_snapshot_response(pb::SnapshotResponse *rsp,
                                   const std::vector<state_transport::snapshot_entry> &entries,
                                   const state_peer_registry::delivery_view *view) {
  std::size_t n = 0;
  for (const auto &e : entries) {
    if (view && !view->deliver(e.path))
      continue;
    auto *pe = rsp->add_entries();
    pe->set_path(e.path);
    pe->set_string_value(e.string_value);
    pe->set_comment(e.comment);
    pe->set_hidden(e.hidden);
    pe->set_read_only(e.read_only);
    for (const auto &p : e.properties)
      (*pe->mutable_properties())[p.first] = p.second;
    pe->set_type_name(e.type_name);
    pe->set_origin_node_id(e.origin_node_id);
    pe->set_sequence(e.sequence);
    pe->set_data_type_name(e.data_type_name);
    if (e.data_payload.kind != state_payload_kind::none)
      set_pb_payload(pe->mutable_data_payload(), e.data_payload);
    ++n;
  }
  return n;
}

// The inverse of fill_snapshot_response, for a received SnapshotResponse.
std::vector<state_transport::snapshot_entry> read_snapshot_entries(const pb::SnapshotResponse &sr) {
  std::vector<state_transport::snapshot_entry> entries;
  entries.reserve(sr.entries_size());
  for (const auto &e : sr.entries()) {
    state_transport::snapshot_entry se;
    se.path = e.path();
    se.string_value = e.string_value();
    se.comment = e.comment();
    se.hidden = e.hidden();
    se.read_only = e.read_only();
    for (const auto &p : e.properties())
      se.properties[p.first] = p.second;
    se.type_name = e.type_name();
    se.origin_node_id = e.origin_node_id();
    se.sequence = e.sequence();
    se.data_type_name = e.data_type_name();
    if (e.has_data_payload())
      read_pb_payload(e.data_payload(), se.data_payload);
    entries.push_back(std::move(se));
  }
  return entries;
}

// The registry's verdict on sending `path` to a connection whose peer is `pid`; nullptr (a peer
// that has not identified yet) gets everything. SUBTREE: for a delete or reset, which reaches the
// paths below it too (state_peer_registry::should_deliver). A refusal is counted against the peer.
bool registry_allows(state_peer_registry &peers, const std::string *pid, const std::string &path,
                     bool subtree = false) {
  if (pid == nullptr || peers.should_deliver(*pid, path, subtree))
    return true;
  peers.note_delivery_filtered(*pid);
  return false;
}

} // namespace

// Connection abstracts a single bidirectional stream. Server-side
// streams run inside a gRPC handler thread; client-side streams own
// a reader thread that we manage. Writes go through write() under
// write_mu so that the publish() fan-out and the per-stream Hello
// path serialize on the same lock.
//
// write_locked() exists for admit_connection(), which has to keep
// write_mu held across several frames; write_raw is the underlying
// stream write and must only be called with write_mu held. It is a
// timed mutex so a media frame can give up on a receiver whose stream
// stays busy (the stall drop, state_transport_grpc::write_media).
class state_transport_grpc::connection {
public:
  std::timed_mutex write_mu;
  std::function<bool(const pb::Frame &)> write_raw;
  std::atomic<bool> alive{true};
  // The peer's identity, from the first Hello that names one. Written once, on this connection's
  // reader thread, before `identified` is released; a later Hello is ignored, so neither string
  // changes after that. Any other thread reads them only through peer_id().
  std::string remote_node_id;
  std::string remote_cluster_id;
  std::string remote_device_id; // the device id of that Hello ("" when none), written the same way
  std::string remote_local_address; // the local address that Hello reported ("" when none)
  // Set before the connection is admitted and constant after: an accepted connection's peer
  // address, and a dialed one's own end toward the relay, for its Hello. admit numbers each
  // connection.
  std::string peer_address;
  std::string local_address;
  std::uint64_t serial = 0;
  std::atomic<bool> identified{false};
  // The principal an authenticator admitted it as ("" without one); set before it is admitted.
  std::string principal;
  // Its read scope (state_transport::set_read_scope), for a stream accepted as a principal while
  // the relay has one: `scoped` is set before the stream is admitted, with `scope` delivering
  // nothing; at its Hello the scope's answer replaces that and `scope_ready` is set
  // (on_identified); refresh_read_scope swaps it under write_mu. A null scope is every path.
  std::atomic<bool> scoped{false};
  std::atomic<bool> scope_ready{false};
  mutable std::mutex scope_mu;
  std::shared_ptr<const state_delivery_filter> scope;
  std::shared_ptr<const state_delivery_filter> read_scope() const {
    if (!scoped.load(std::memory_order_acquire))
      return nullptr;
    std::lock_guard<std::mutex> lk(scope_mu);
    return scope;
  }
  bool reads(const std::string &path) const {
    if (!scoped.load(std::memory_order_acquire))
      return true;
    std::lock_guard<std::mutex> lk(scope_mu);
    return !scope || scope->deliver(path);
  }
  bool reads(const state_mutation &m) const {
    if (!scoped.load(std::memory_order_acquire))
      return true;
    std::lock_guard<std::mutex> lk(scope_mu);
    return state_transport::read_scope_delivers(scope.get(), m);
  }

  // The peer's node id once its Hello has arrived; nullptr before (an unknown peer, which the
  // registry delivers everything to).
  const std::string *peer_id() const noexcept {
    return identified.load(std::memory_order_acquire) ? &remote_node_id : nullptr;
  }

  // Reader thread only. A Hello without a node id identifies nothing.
  void on_hello(const pb::Hello &h) {
    if (identified.load(std::memory_order_relaxed) || h.node_id().empty())
      return;
    remote_node_id = h.node_id();
    remote_cluster_id = h.cluster_id();
    // An id that is not a valid_device_id (oversized, say) is ignored, not stored.
    remote_device_id = valid_device_id(h.device_id()) ? h.device_id() : std::string();
    remote_local_address =
        valid_reported_address(h.local_address()) ? h.local_address() : std::string();
    identified.store(true, std::memory_order_release);
  }

  // The inbound gate (state_transport::set_inbound_gate) this ACCEPTED stream is held to, copied
  // before its first read; null for a dialed stream or an ungated relay. `bound`: it held its node
  // id at its last check, and `displaced`: a later claim took it over since (set by the gate). Used
  // only on this stream's reader thread, apart from `displaced`.
  std::shared_ptr<state_inbound_gate> gate;
  bool bound = false;
  std::atomic<bool> displaced{false};
  // Its Hello named one of the relay's own ids (the transport's or a shard's): never a client's.
  bool local_id = false;
  // Device proof (state_device_key.h), on an ACCEPTED stream:
  //   - device_nonce: the challenge the relay's Hello carried, taken by the first proof checked
  //     (guarded by proof_mu, as the Hello may go out on another thread);
  //   - pending_*: a proof that came before the client's own Hello (its reader can answer ours
  //     before its Hello is written), checked once that Hello names the device; reader only;
  //   - device_verified: the proof checked out against the device id's pin, and device_key (under
  //     proof_mu) is the key it proved, which a relay publishes (RELAY_STREAMS.md §2.2, X9).
  std::mutex proof_mu;
  std::string device_nonce;
  bool proof_pending = false;
  std::string pending_key, pending_signature;
  std::atomic<bool> device_verified{false};
  std::string device_key;
  // A call stream (state_call_gate.h), on a relay with a call gate: `call` is its member, set
  // before it is admitted, and `call_joined` is set by its reader once its room took it (after
  // `bound`); its media is held to `call_kbps` by `call_meter` (reader only), and `call_refusal`
  // (reader only) is why its handler ends it. `hide_calls`: any other stream that relay accepts,
  // which reads none of the call rooms.
  std::shared_ptr<const state_call_member> call;
  std::atomic<bool> call_joined{false};
  double call_kbps = 0.0;
  state_call_meter call_meter;
  std::string call_refusal;
  bool hide_calls = false;
  // Whether this stream may speak now: always without a gate; with one, once it has identified and
  // holds its node id (a duplicate claim retries here until the holder closes or falls silent).
  // A call stream speaks only once it has joined.
  bool speaks() {
    if (call && !call_joined.load(std::memory_order_acquire))
      return false;
    if (!gate)
      return true;
    if (local_id)
      return false;
    if (bound && displaced.load(std::memory_order_relaxed))
      bound = false;
    if (!bound) {
      const std::string *pid = peer_id();
      displaced.store(false, std::memory_order_relaxed);
      bound = pid != nullptr && gate->bind(*pid, this, &last_rx_ns, &displaced, principal);
    }
    return bound;
  }
  // As speaks(), naming its own node id as `origin`.
  bool speaks_as(const std::string &origin) {
    return speaks() && (!gate || origin == remote_node_id);
  }
  // Give the node id up at close. True when this close is that peer leaving: always without a
  // gate; with one, when it held the id until now.
  bool unbind() {
    bound = false;
    if (!gate)
      return true;
    return identified.load() && gate->release(remote_node_id, this);
  }

  // Link quality (state_link_stats): traffic both ways + the Ping/Pong round trip. `accepted` marks
  // the server end of the stream; opened/last-rx are steady-clock ns for the report's age / idle.
  state_link_stats link;
  bool accepted = false;
  std::int64_t opened_ns = 0;
  std::atomic<std::int64_t> last_rx_ns{0};
  // Steady-clock ns when the write in progress started; 0 when none is. A peer that stops reading
  // makes a stream Write block on flow control while holding write_mu, so every other writer to it
  // would wait forever; the probe thread's watchdog cancels a stream whose write has been blocked
  // too long (state_transport_grpc::ping_loop). `cancel` cancels the stream; the server handler
  // clears it (under cancel_mu) before its ServerContext goes away.
  std::atomic<std::int64_t> write_started_ns{0};
  std::mutex cancel_mu;
  std::function<void()> cancel;
  // Waiting for its bootstrap (the admission hold): every write fails until release_locked clears
  // it. Set and cleared only under write_mu, so a write that saw it set happened before the release
  // took its snapshot, and so is in it.
  std::atomic<bool> held{false};

  bool can_write() const { return static_cast<bool>(write_raw); }

  // THROUGH_HOLD: written even while held (send_message_to: an out-of-band answer is not tree
  // state, so it cannot get ahead of the bootstrap's view of the tree).
  bool write_locked(const pb::Frame &f, bool through_hold = false) {
    if (!alive.load() || !write_raw || (held.load(std::memory_order_relaxed) && !through_hold))
      return false;
    const std::size_t bytes = f.ByteSizeLong();
    write_started_ns.store(link_now_ns(), std::memory_order_relaxed);
    const bool ok = write_raw(f);
    write_started_ns.store(0, std::memory_order_relaxed);
    if (!ok)
      return false;
    link.note_tx(bytes);
    tx_bytes += bytes;
    return true;
  }

  // Write only if no other write holds the stream right now (the link probe never waits).
  bool try_write(const pb::Frame &f) {
    std::unique_lock<std::timed_mutex> lk(write_mu, std::try_to_lock);
    return lk.owns_lock() && write_locked(f);
  }

  // Take write_mu (deferred in LK) for a loss-tolerant write: give up at once when the write in
  // progress has already run longer than WAIT_NS (it is blocked on flow control), else wait for the
  // stream at most that long.
  bool lock_within(std::unique_lock<std::timed_mutex> &lk, std::uint64_t wait_ns) {
    const auto started =
        static_cast<std::uint64_t>(write_started_ns.load(std::memory_order_relaxed));
    if (state_transport_grpc::media_write_stalled(
            started, static_cast<std::uint64_t>(link_now_ns()), wait_ns))
      return false;
    return lk.try_lock_for(std::chrono::nanoseconds(wait_ns));
  }

  // ── Queue probes (state_transport_grpc::set_media_delay_drop) ──
  // tx_bytes, probe_tx_mark, last_probe_ns and probe_seq are written only under write_mu; the
  // probes out and the base round trip are under probe_mu, mirrored into the two atomics that
  // queue_delay_ns() reads without a lock.
  std::uint64_t tx_bytes = 0;
  std::uint64_t probe_tx_mark = 0;
  std::int64_t last_probe_ns = 0;
  std::uint64_t probe_seq = 0;
  struct probe {
    std::uint64_t seq;
    std::int64_t sent_ns;
  };
  std::mutex probe_mu;
  std::vector<probe> probes_out; // oldest first, at most kMaxProbes
  std::int64_t rtt_min_now = -1, rtt_min_before = -1, rtt_bucket_ns = 0;
  std::atomic<std::int64_t> oldest_probe_ns{0}; // 0: none out
  std::atomic<std::int64_t> base_rtt_ns{-1};    // -1: no probe answered yet

  std::int64_t queue_delay_ns(std::int64_t now) const {
    return state_transport_grpc::probe_queue_delay_ns(
        oldest_probe_ns.load(std::memory_order_relaxed),
        base_rtt_ns.load(std::memory_order_relaxed), now);
  }

  // After a loss-tolerant write (write_mu held): follow it with a probe when one is due. The probe
  // is recorded before it is written, so its Pong can never come back first.
  void probe_after_write_locked() {
    const std::int64_t now = link_now_ns();
    if (tx_bytes - probe_tx_mark < kProbeBytes || now - last_probe_ns < kProbeIntervalNs)
      return;
    const std::uint64_t seq = kProbeSeqBit | ++probe_seq;
    {
      std::lock_guard<std::mutex> lk(probe_mu);
      if (probes_out.size() >= kMaxProbes) {
        // Until one is answered, the oldest dates nothing (an older relay does not answer a Ping
        // during its admission hold): make room. After that, it dates the queue.
        if (base_rtt_ns.load(std::memory_order_relaxed) >= 0)
          return;
        probes_out.erase(probes_out.begin());
      }
      probes_out.push_back({seq, now});
      oldest_probe_ns.store(probes_out.front().sent_ns, std::memory_order_relaxed);
    }
    last_probe_ns = now;
    pb::Frame f;
    f.mutable_ping()->set_seq(seq);
    f.mutable_ping()->set_sent_ns(now);
    if (!write_locked(f)) {
      // Never answered, so never left out: it would hold the stream back for good.
      std::lock_guard<std::mutex> lk(probe_mu);
      if (!probes_out.empty() && probes_out.back().seq == seq)
        probes_out.pop_back();
      oldest_probe_ns.store(probes_out.empty() ? 0 : probes_out.front().sent_ns,
                            std::memory_order_relaxed);
    }
    probe_tx_mark = tx_bytes; // its own bytes do not count toward the next one
  }

  // A probe's Pong (reader thread). The stream is in order, so it answers every probe sent before
  // it too, whether or not their Pongs are still on the way.
  void on_probe_pong(std::uint64_t seq, std::int64_t now) {
    std::lock_guard<std::mutex> lk(probe_mu);
    std::int64_t sent = -1;
    std::size_t answered = 0;
    while (answered < probes_out.size() && probes_out[answered].seq <= seq) {
      if (probes_out[answered].seq == seq)
        sent = probes_out[answered].sent_ns;
      ++answered;
    }
    if (sent < 0)
      return; // not one of ours, or already answered
    probes_out.erase(probes_out.begin(),
                     probes_out.begin() + static_cast<std::ptrdiff_t>(answered));
    oldest_probe_ns.store(probes_out.empty() ? 0 : probes_out.front().sent_ns,
                          std::memory_order_relaxed);
    const std::int64_t rtt = now - sent;
    if (now - rtt_bucket_ns >= kBaseRttWindowNs / 2) {
      rtt_min_before = rtt_min_now;
      rtt_min_now = -1;
      rtt_bucket_ns = now;
    }
    if (rtt_min_now < 0 || rtt < rtt_min_now)
      rtt_min_now = rtt;
    base_rtt_ns.store(rtt_min_before < 0 ? rtt_min_now : (std::min)(rtt_min_now, rtt_min_before),
                      std::memory_order_relaxed);
  }

  // Cancel the stream: a blocked Write fails and frees write_mu (the write watchdog).
  void abort_io() {
    alive.store(false);
    std::lock_guard<std::mutex> lk(cancel_mu);
    if (cancel)
      cancel();
  }

  bool write(const pb::Frame &f) {
    std::lock_guard<std::timed_mutex> lk(write_mu);
    return write_locked(f);
  }
  bool write_through_hold(const pb::Frame &f) {
    std::lock_guard<std::timed_mutex> lk(write_mu);
    return write_locked(f, /*through_hold=*/true);
  }
  // write() for a frame of tree state at `path`: not written when the read scope does not deliver
  // it, as checked under write_mu, which refresh_read_scope holds while it swaps the scope and
  // retracts, so nothing it retracts follows its deletes. THROUGH_HOLD as write_locked's.
  bool write_at(const pb::Frame &f, const std::string &path, bool through_hold = false) {
    std::lock_guard<std::timed_mutex> lk(write_mu);
    return reads(path) && write_locked(f, through_hold);
  }
  // write_at() for a frame carrying the mutation `m` (a delete or reset reaches below its path).
  bool write_mutation(const pb::Frame &f, const state_mutation &m) {
    std::lock_guard<std::timed_mutex> lk(write_mu);
    return reads(m) && write_locked(f);
  }

  // The transport it belongs to, and its stream frames (relay_streams.h), drained by `writer`,
  // which the first push starts (state_transport_grpc::stream_writer). writer_mu guards starting
  // and stopping it: once the stream's streams end (end_streams) none starts.
  state_transport_grpc *owner = nullptr;
  class stream_link final : public relay_stream_link {
  public:
    explicit stream_link(connection &c) : _c(c) {}

  protected:
    void ensure_writer() override {
      if (_c.owner != nullptr)
        _c.owner->start_stream_writer(_c);
    }

  private:
    connection &_c;
  };
  stream_link streams{*this};
  std::mutex writer_mu;
  std::thread writer;
  bool writer_started = false;
  bool writer_stopped = false;

  // Client-side only.
  std::shared_ptr<grpc::ClientContext> client_ctx;
  std::shared_ptr<grpc::ClientReaderWriter<pb::Frame, pb::Frame>> client_stream;
  std::unique_ptr<pb::StateTransport::Stub> client_stub;
  std::shared_ptr<grpc::Channel> client_channel;
  std::thread client_reader;
};

namespace {

class StateTransportServiceImpl final : public pb::StateTransport::Service {
public:
  explicit StateTransportServiceImpl(state_transport_grpc *owner) : _owner(owner) {}

  grpc::Status Channel(grpc::ServerContext *ctx,
                       grpc::ServerReaderWriter<pb::Frame, pb::Frame> *stream) override {
    // Phase 5: bearer-token check (a room token, §5f), before the stream is admitted, so a peer
    // without it is sent nothing. With an authenticator (§6.5.4), it judges the bearer instead.
    std::string principal;
    const std::string &expected = _owner->auth().expected_token;
    // A call token goes to the call gate (state_call_gate.h, step 1), ahead of the room token and
    // the authenticator, which never see it.
    const std::shared_ptr<state_call_gate> calls = _owner->call_gate();
    std::shared_ptr<const state_call_member> member;
    std::string call_token;
    if (calls) {
      const auto &md = ctx->client_metadata();
      const auto it = md.find("authorization");
      const std::string want = std::string("Bearer ") + kCallBearerPrefix;
      if (it != md.end() && it->second.size() > want.size() &&
          std::string(it->second.data(), want.size()) == want)
        call_token.assign(it->second.data() + want.size(), it->second.size() - want.size());
    }
    if (!call_token.empty()) {
      std::string reason;
      try {
        member = calls->check(call_token, "grpc", ctx->peer(), reason);
      } catch (const std::exception &) {
        member.reset();
      }
      if (!member) {
        _owner->note_auth_rejected();
        return grpc::Status(grpc::StatusCode::UNAUTHENTICATED,
                            reason.empty() ? std::string("refused") : reason);
      }
      principal = member->principal;
    } else if (const state_authenticator authenticate = _owner->authenticator()) {
      const auto &md = ctx->client_metadata();
      auto it = md.find("authorization");
      std::string bearer;
      if (it != md.end()) {
        const std::string got(it->second.data(), it->second.size());
        if (got.rfind("Bearer ", 0) == 0)
          bearer = got.substr(7);
      }
      std::string why;
      try {
        principal = authenticate(state_credential{bearer, "grpc", ctx->peer()}, why);
      } catch (const std::exception &e) {
        why = e.what();
        principal.clear();
      }
      if (principal.empty()) {
        _owner->note_auth_rejected();
        return grpc::Status(grpc::StatusCode::UNAUTHENTICATED,
                            why.empty() ? "the relay refused this connection" : why);
      }
    } else if (!expected.empty()) {
      const auto &md = ctx->client_metadata();
      auto it = md.find("authorization");
      bool ok = false;
      if (it != md.end()) {
        std::string got(it->second.data(), it->second.size());
        ok = constant_time_equal(got, "Bearer " + expected);
      }
      if (!ok) {
        _owner->note_auth_rejected();
        return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "missing or invalid bearer token");
      }
    }

    auto conn = std::make_shared<state_transport_grpc::connection>();
    conn->owner = _owner;
    conn->accepted = true;
    conn->peer_address = ctx->peer();
    conn->principal = std::move(principal);
    if (member) {
      // A call stream reads nothing, and is held, until it joins its room (call_join).
      conn->call = std::move(member);
      conn->call_kbps = calls->kbps_max();
      conn->scope = state_delivery_filter::nothing();
      conn->scoped.store(true, std::memory_order_release);
    } else if (!conn->principal.empty() && _owner->read_scope()) {
      // Under a read scope a principal is sent no tree state until its Hello says who it is.
      conn->scope = state_delivery_filter::nothing();
      conn->scoped.store(true, std::memory_order_release);
    }
    // Any other stream of a relay with call rooms reads none of them: from now, or, under a read
    // scope, from its Hello (on_identified).
    if (calls && !conn->call) {
      conn->hide_calls = true;
      if (!conn->scoped.load(std::memory_order_relaxed)) {
        conn->scope = state_call_rooms_hidden(nullptr);
        conn->scope_ready.store(true, std::memory_order_relaxed);
        conn->scoped.store(true, std::memory_order_release);
      }
    }
    conn->gate = _owner->inbound_gate();
    conn->opened_ns = link_now_ns();
    conn->last_rx_ns.store(conn->opened_ns);
    conn->cancel = [ctx] { ctx->TryCancel(); };
    auto *raw_stream = stream;
    conn->write_raw = [raw_stream](const pb::Frame &f) -> bool { return raw_stream->Write(f); };

    // Registers the connection and sends Hello followed by the
    // journal backfill, all under this connection's write mutex.
    _owner->admit_connection(conn);

    pb::Frame in;
    // A call stream refused after it was admitted (call_refusal) ends here, with that status.
    while (!ctx->IsCancelled() && conn->call_refusal.empty() && stream->Read(&in)) {
      _owner->increment_recv_frames();
      if (_owner->on_link_frame(*conn, in))
        continue;
      if (relay_stream_frame f; relay_stream_wire::decode(in, f)) {
        _owner->on_stream_frame(*conn, std::move(f));
        continue;
      }
      if (in.has_hello()) {
        const bool first = !conn->identified.load(std::memory_order_relaxed);
        conn->on_hello(in.hello());
        if (first && conn->gate && conn->identified.load(std::memory_order_relaxed)) {
          conn->local_id = _owner->is_local_id(conn->remote_node_id);
          (void)conn->speaks(); // claim the node id now
        }
        if (first && conn->identified.load(std::memory_order_relaxed))
          _owner->on_identified(*conn);
        // A proof that came first can be checked now that the Hello names the device.
        if (conn->proof_pending && conn->identified.load(std::memory_order_relaxed)) {
          conn->proof_pending = false;
          const std::string key = std::move(conn->pending_key);
          const std::string signature = std::move(conn->pending_signature);
          _owner->on_device_proof(*conn, key, signature);
        }
      } else if (in.has_device_proof()) {
        _owner->on_device_proof(*conn, in.device_proof().public_key(),
                                in.device_proof().signature());
      } else if (in.has_mutation()) {
        _owner->on_inbound_mutation(decode_mutation(in.mutation()), conn.get());
        _owner->increment_recv_mutations();
      } else if (in.has_message()) {
        _owner->on_inbound_message(decode_message(in.message()), conn.get());
        _owner->increment_recv_messages();
      } else if (in.has_media()) {
        _owner->on_inbound_media(decode_media(in.media()), conn.get());
      } else if (in.has_pose_snapshot()) {
        _owner->on_inbound_pose_snapshot(cvc::pose_wire::decode(in.pose_snapshot()));
      } else if (in.has_chunk_request()) {
        _owner->on_inbound_chunk_request(conn.get(), in.chunk_request().digest(),
                                         in.chunk_request().request_id());
      } else if (in.has_chunk_response()) {
        const auto &cr = in.chunk_response();
        std::string data_str = cr.data();
        std::vector<unsigned char> data_vec(data_str.begin(), data_str.end());
        _owner->on_inbound_chunk_response(cr.request_id(), cr.found(), std::move(data_vec));
      } else if (in.has_snapshot_request()) {
        // Under a gate, only a peer that speaks as itself is answered (so through its own rule).
        if (!conn->speaks()) {
          _owner->note_inbound_rejected();
          continue;
        }
        _owner->on_inbound_snapshot_request(conn.get(), in.snapshot_request().cluster_id(),
                                            in.snapshot_request().path_prefix(),
                                            in.snapshot_request().request_id());
      } else if (in.has_snapshot_response()) {
        // A gated relay takes none from its clients (state_inbound_gate).
        if (conn->gate) {
          _owner->note_inbound_rejected();
          continue;
        }
        const auto &sr = in.snapshot_response();
        _owner->on_inbound_snapshot_response(sr.request_id(), read_snapshot_entries(sr),
                                             sr.final());
      } else if (in.has_heartbeat()) {
        if (!conn->speaks_as(in.heartbeat().node_id())) {
          _owner->note_inbound_rejected(); // a heartbeat for another peer
          continue;
        }
        _owner->on_inbound_heartbeat(in.heartbeat().node_id(), in.heartbeat().cluster_id());
      }
    }

    conn->alive.store(false);
    {
      std::lock_guard<std::mutex> lk(conn->cancel_mu);
      conn->cancel = nullptr; // ctx dies with this handler
    }
    // So does STREAM, which other threads write to (publish, the relay's forwards, the link
    // probe): fail any Write still blocked on it, then wait out the one in progress. Every write
    // runs under write_mu and checks `alive` there, so none starts after this.
    ctx->TryCancel();
    _owner->end_streams(*conn); // its writer writes to STREAM too: joined here
    { std::lock_guard<std::timed_mutex> wl(conn->write_mu); }
    _owner->unregister_connection(conn.get());
    // A call stream that joined leaves its room (state_call_gate.h, step 3), before its pid is free
    // at the inbound gate; it is never the relay's room's participant, so it is not reported as
    // one closing.
    if (conn->call && conn->call_joined.load(std::memory_order_acquire) && calls)
      calls->leave(*conn->call, conn->remote_node_id, conn.get());
    // Under an inbound gate, only the stream holding its node id leaves as that peer.
    const bool left = conn->unbind();
    const std::string *pid = conn->peer_id();
    _owner->notify_connection_closed(pid && left && !conn->call ? *pid : std::string());
    if (!conn->call_refusal.empty())
      return grpc::Status(conn->call_refusal == "full" ? grpc::StatusCode::RESOURCE_EXHAUSTED
                                                       : grpc::StatusCode::PERMISSION_DENIED,
                          conn->call_refusal);
    return grpc::Status::OK;
  }

private:
  state_transport_grpc *_owner;
};

} // namespace

struct state_transport_grpc::impl {
  std::string listen_addr_resolved;
  std::unique_ptr<StateTransportServiceImpl> service;
  std::unique_ptr<grpc::Server> server;
};

state_transport_grpc::state_transport_grpc() : _impl(new impl()) {
  cvc::grpc_dns::default_to_native_on_windows();
}

state_transport_grpc::~state_transport_grpc() {
  stop();
  if (std::shared_ptr<relay_streams> r = stream_relay())
    r->remove_finder(this); // its finder reads this transport's connections
}

void state_transport_grpc::set_tls_config(tls_config cfg) {
  if (_running.load())
    throw std::runtime_error("state_transport_grpc::set_tls_config: already running");
  _tls = std::move(cfg);
  _tls_set = true;
}

void state_transport_grpc::set_auth_config(auth_config cfg) {
  if (_running.load())
    throw std::runtime_error("state_transport_grpc::set_auth_config: already running");
  _auth = std::move(cfg);
}

void state_transport_grpc::start(const std::string &listen_addr, const std::string &node_id,
                                 const std::string &cluster_id) {
  if (_running.load())
    throw std::runtime_error("state_transport_grpc::start: already running");

  _node_id = node_id;
  _cluster_id = cluster_id;

  _impl->service.reset(new StateTransportServiceImpl(this));

  grpc::ServerBuilder builder;
  int bound_port = 0;
  std::shared_ptr<grpc::ServerCredentials> server_creds;
  if (_tls_set && !_tls.server_cert_pem.empty() && !_tls.server_key_pem.empty()) {
    grpc::SslServerCredentialsOptions opts(
        _tls.require_client_auth ? GRPC_SSL_REQUEST_AND_REQUIRE_CLIENT_CERTIFICATE_AND_VERIFY
                                 : GRPC_SSL_DONT_REQUEST_CLIENT_CERTIFICATE);
    grpc::SslServerCredentialsOptions::PemKeyCertPair pkcp{_tls.server_key_pem,
                                                           _tls.server_cert_pem};
    opts.pem_key_cert_pairs.push_back(pkcp);
    if (!_tls.root_ca_pem.empty())
      opts.pem_root_certs = _tls.root_ca_pem;
    server_creds = grpc::SslServerCredentials(opts);
  } else {
    server_creds = grpc::InsecureServerCredentials();
  }
  // Raise the message-size limits from the ~4 MiB gRPC default so large binary payloads round-trip
  // (see kMaxGrpcMessageBytes); the client channel below sets the matching caps.
  builder.SetMaxReceiveMessageSize(kMaxGrpcMessageBytes);
  builder.SetMaxSendMessageSize(kMaxGrpcMessageBytes);
  builder.AddListeningPort(listen_addr, server_creds, &bound_port);
  builder.RegisterService(_impl->service.get());
  _impl->server = builder.BuildAndStart();
  if (!_impl->server)
    throw std::runtime_error("state_transport_grpc::start: BuildAndStart failed");

  auto colon = listen_addr.find_last_of(':');
  std::string host = (colon == std::string::npos) ? listen_addr : listen_addr.substr(0, colon);
  if (bound_port > 0)
    _impl->listen_addr_resolved = host + ":" + std::to_string(bound_port);
  else
    _impl->listen_addr_resolved = listen_addr;

  _running.store(true);

  // Start heartbeat sender if configured.
  if (_heartbeat_interval.count() > 0) {
    _heartbeat_thread = std::thread([this]() { heartbeat_loop(); });
  }
  _ping_thread = std::thread([this]() { ping_loop(); });
}

void state_transport_grpc::set_heartbeat_interval(std::chrono::milliseconds interval) noexcept {
  _heartbeat_interval = interval;
}

std::chrono::milliseconds state_transport_grpc::heartbeat_interval() const noexcept {
  return _heartbeat_interval;
}

std::string state_transport_grpc::listen_address() const {
  return _impl ? _impl->listen_addr_resolved : std::string();
}

bool state_transport_grpc::connect_to_peer(const std::string &target,
                                           std::chrono::milliseconds timeout) {
  if (!_running.load())
    return false;

  std::shared_ptr<grpc::ChannelCredentials> chan_creds;
  if (_tls_set && (!_tls.root_ca_pem.empty() || _tls.client_tls)) {
    grpc::SslCredentialsOptions opts;
    opts.pem_root_certs = _tls.root_ca_pem; // empty: gRPC's default roots
    if (!_tls.server_cert_pem.empty() && !_tls.server_key_pem.empty() && _tls.require_client_auth) {
      opts.pem_cert_chain = _tls.server_cert_pem;
      opts.pem_private_key = _tls.server_key_pem;
    }
    chan_creds = grpc::SslCredentials(opts);
  } else {
    chan_creds = grpc::InsecureChannelCredentials();
  }
  grpc::ChannelArguments chan_args;
  chan_args.SetMaxReceiveMessageSize(kMaxGrpcMessageBytes);
  chan_args.SetMaxSendMessageSize(kMaxGrpcMessageBytes);
  // Its own connection: gRPC otherwise carries every channel in the process to the same target on
  // one HTTP/2 connection, so two transports dialing one relay (a bench, a test) would share its
  // flow-control window and every TCP stall, as two separate clients never do.
  chan_args.SetInt(GRPC_ARG_USE_LOCAL_SUBCHANNEL_POOL, 1);
  auto channel = grpc::CreateCustomChannel(target, chan_creds, chan_args);
  auto deadline = std::chrono::system_clock::now() + timeout;
  if (!channel->WaitForConnected(deadline))
    return false;

  auto stub = pb::StateTransport::NewStub(channel);
  auto ctx = std::make_shared<grpc::ClientContext>();
  if (!_auth.outbound_token.empty())
    ctx->AddMetadata("authorization", "Bearer " + _auth.outbound_token);
  std::shared_ptr<grpc::ClientReaderWriter<pb::Frame, pb::Frame>> stream(
      stub->Channel(ctx.get()).release());
  if (!stream)
    return false;

  auto conn = std::make_shared<connection>();
  conn->owner = this;
  conn->client_ctx = ctx;
  conn->client_stream = stream;
  conn->client_stub = std::move(stub);
  conn->client_channel = channel;
  conn->local_address = local_address_toward(target);

  conn->write_raw = [stream](const pb::Frame &f) -> bool { return stream->Write(f); };

  // Spawn the reader before publishing the connection. admit_connection()
  // makes it visible to stop(), which joins client_reader — so the thread
  // has to already be assigned or stop() could miss it and leave a
  // joinable std::thread to destruct.
  conn->opened_ns = link_now_ns();
  conn->last_rx_ns.store(conn->opened_ns);
  conn->cancel = [ctx = conn->client_ctx] {
    if (ctx)
      ctx->TryCancel();
  };
  conn->client_reader = std::thread([this, conn, target]() {
    pb::Frame in;
    while (conn->alive.load() && conn->client_stream->Read(&in)) {
      increment_recv_frames();
      if (on_link_frame(*conn, in))
        continue;
      if (relay_stream_frame f; relay_stream_wire::decode(in, f)) {
        on_stream_frame(*conn, std::move(f));
        continue;
      }
      if (in.has_hello()) {
        const bool first = !conn->identified.load(std::memory_order_relaxed);
        conn->on_hello(in.hello());
        // A relay that verifies device keys challenges the clients it accepts; answer it.
        if (first && conn->identified.load(std::memory_order_relaxed) &&
            !in.hello().nonce().empty())
          answer_device_challenge(*conn, in.hello().nonce(), in.hello().node_id());
      } else if (in.has_mutation()) {
        on_inbound_mutation(decode_mutation(in.mutation()), conn.get());
        increment_recv_mutations();
      } else if (in.has_message()) {
        on_inbound_message(decode_message(in.message()), conn.get());
        increment_recv_messages();
      } else if (in.has_media()) {
        on_inbound_media(decode_media(in.media()), conn.get());
      } else if (in.has_pose_snapshot()) {
        on_inbound_pose_snapshot(cvc::pose_wire::decode(in.pose_snapshot()));
      } else if (in.has_chunk_request()) {
        on_inbound_chunk_request(conn.get(), in.chunk_request().digest(),
                                 in.chunk_request().request_id());
      } else if (in.has_chunk_response()) {
        const auto &cr = in.chunk_response();
        std::string data_str = cr.data();
        std::vector<unsigned char> data_vec(data_str.begin(), data_str.end());
        on_inbound_chunk_response(cr.request_id(), cr.found(), std::move(data_vec));
      } else if (in.has_snapshot_request()) {
        on_inbound_snapshot_request(conn.get(), in.snapshot_request().cluster_id(),
                                    in.snapshot_request().path_prefix(),
                                    in.snapshot_request().request_id());
      } else if (in.has_snapshot_response()) {
        const auto &sr = in.snapshot_response();
        on_inbound_snapshot_response(sr.request_id(), read_snapshot_entries(sr), sr.final());
      } else if (in.has_heartbeat()) {
        on_inbound_heartbeat(in.heartbeat().node_id(), in.heartbeat().cluster_id());
      }
    }
    // Still alive: the relay ended the stream (Read failed). Otherwise this end gave up on it.
    const bool ended_by_peer = conn->alive.load();
    // A server sends its Hello first; a stream that ended without one was refused (a missing or
    // wrong bearer token, most likely), though connect_to_peer reported the dial a success.
    if (!conn->identified.load() && _running.load())
      std::fprintf(stderr,
                   "cvc: grpc: %s ended the stream before its Hello: refused (bearer/room token "
                   "missing or wrong?)\n",
                   target.c_str());
    conn->alive.store(false);
    end_streams(*conn);
    // The relay's status, read once no write can be under way (each checks `alive` under
    // write_mu): a refused call stream's message is the reason (state_call_gate.h).
    {
      std::lock_guard<std::timed_mutex> wl(conn->write_mu);
      if (!ended_by_peer)
        conn->client_ctx->TryCancel(); // so Finish returns at once
      const grpc::Status st = conn->client_stream->Finish();
      if (!st.ok() && st.error_code() != grpc::StatusCode::CANCELLED &&
          !st.error_message().empty()) {
        std::lock_guard<std::mutex> lk(_refusal_mu);
        _refusal = st.error_message();
      }
    }
  });

  // Registers the connection and sends Hello followed by the journal
  // backfill, all under this connection's write mutex.
  admit_connection(conn);
  return true;
}

void state_transport_grpc::notify_connection_closed(const std::string &node_id) {
  // stop() clears _running before it cancels the streams, so a shutdown never reports departures.
  if (_running.load() && _on_conn_closed && !node_id.empty())
    _on_conn_closed(node_id);
}

void state_transport_grpc::stop() {
  if (!_running.exchange(false))
    return;

  std::vector<std::shared_ptr<connection>> conns;
  {
    std::lock_guard<std::mutex> lk(_conns_mu);
    conns = _conns;
    _conns.clear();
  }

  for (auto &c : conns) {
    c->alive.store(false);
    if (c->client_ctx)
      c->client_ctx->TryCancel();
  }

  if (_impl && _impl->server) {
    _impl->server->Shutdown(std::chrono::system_clock::now());
    _impl->server->Wait();
    _impl->server.reset();
  }

  if (_heartbeat_thread.joinable())
    _heartbeat_thread.join();
  if (_ping_thread.joinable())
    _ping_thread.join();

  for (auto &c : conns) {
    if (c->client_reader.joinable())
      c->client_reader.join();
  }

  if (_impl)
    _impl->service.reset();
}

void state_transport_grpc::register_shard(state_cluster_shard *shard) {
  if (shard == nullptr)
    return;
  std::lock_guard<std::mutex> lk(_shards_mu);
  if (std::find(_shards.begin(), _shards.end(), shard) == _shards.end())
    _shards.push_back(shard);
}

void state_transport_grpc::unregister_shard(state_cluster_shard *shard) {
  if (shard == nullptr)
    return;
  std::lock_guard<std::mutex> lk(_shards_mu);
  _shards.erase(std::remove(_shards.begin(), _shards.end(), shard), _shards.end());
}

state_transport::publish_stats state_transport_grpc::publish(const state_mutation &m) {
  publish_stats stats{};

  std::vector<state_cluster_shard *> local_peers;
  {
    std::lock_guard<std::mutex> lk(_shards_mu);
    local_peers.reserve(_shards.size());
    for (auto *s : _shards) {
      if (!s)
        continue;
      if (s->cluster_id() != m.cluster_id)
        continue;
      if (s->local_node_id() == m.origin_node_id)
        continue;
      local_peers.push_back(s);
    }
  }
  const bool subtree = is_subtree_op(m.op);
  for (auto *peer : local_peers) {
    if (!_peers.should_deliver(peer->local_node_id(), m.path, subtree)) {
      _peers.note_delivery_filtered(peer->local_node_id());
      continue;
    }
    auto r = peer->ingest_remote(m);
    if (r.applied) {
      ++stats.delivered;
      _delivered.fetch_add(1, std::memory_order_relaxed);
      _peers.note_mutation_delivered(peer->local_node_id());
    } else if (r.duplicate) {
      ++stats.delivered;
      ++stats.duplicates;
    } else if (r.rejected) {
      ++stats.rejected;
    }
  }

  pb::Frame frame;
  encode_mutation(m, frame.mutable_mutation());

  std::vector<std::shared_ptr<connection>> conns;
  {
    std::lock_guard<std::mutex> lk(_conns_mu);
    conns = _conns;
  }
  for (auto &c : conns) {
    if (!c || !c->alive.load() || !c->can_write())
      continue;
    const std::string *pid = c->peer_id();
    if (!registry_allows(_peers, pid, m.path, subtree))
      continue;
    if (c->write_mutation(frame, m)) {
      _sent_frames.fetch_add(1, std::memory_order_relaxed);
      ++stats.delivered;
      if (pid)
        _peers.note_mutation_delivered(*pid);
    }
  }

  _published.fetch_add(1, std::memory_order_relaxed);
  return stats;
}

std::size_t state_transport_grpc::pump_shard(state_cluster_shard &shard) {
  auto pending = shard.drain_local();
  for (const auto &m : pending)
    publish(m);
  return pending.size();
}

std::size_t state_transport_grpc::pump_all() {
  std::vector<state_cluster_shard *> snap;
  {
    std::lock_guard<std::mutex> lk(_shards_mu);
    snap = _shards;
  }
  std::size_t total = 0;
  for (auto *s : snap)
    if (s)
      total += pump_shard(*s);
  return total;
}

void state_transport_grpc::flush() {
  std::vector<std::shared_ptr<connection>> conns;
  {
    std::lock_guard<std::mutex> lk(_conns_mu);
    conns = _conns;
  }
  for (auto &c : conns) {
    if (!c)
      continue;
    std::lock_guard<std::timed_mutex> wlk(c->write_mu);
    (void)wlk;
  }
}

state_transport::publish_message_stats
state_transport_grpc::publish_message(const state_message &m) {
  publish_message_stats stats{};

  std::vector<state_cluster_shard *> local_peers;
  {
    std::lock_guard<std::mutex> lk(_shards_mu);
    local_peers.reserve(_shards.size());
    for (auto *s : _shards) {
      if (!s)
        continue;
      if (!m.cluster_id.empty() && s->cluster_id() != m.cluster_id)
        continue;
      if (s->local_node_id() == m.origin_node_id)
        continue;
      local_peers.push_back(s);
    }
  }
  for (auto *peer : local_peers) {
    if (!_peers.should_deliver(peer->local_node_id(), m.path)) {
      _peers.note_delivery_filtered(peer->local_node_id());
      continue;
    }
    if (peer->ingest_remote_message(m)) {
      ++stats.delivered;
      _peers.note_message_delivered(peer->local_node_id());
    } else
      ++stats.duplicates;
  }

  pb::Frame frame;
  encode_message(m, frame.mutable_message());

  std::vector<std::shared_ptr<connection>> conns;
  {
    std::lock_guard<std::mutex> lk(_conns_mu);
    conns = _conns;
  }
  for (auto &c : conns) {
    if (!c || !c->alive.load() || !c->can_write())
      continue;
    const std::string *pid = c->peer_id();
    if (!registry_allows(_peers, pid, m.path))
      continue;
    if (c->write_at(frame, m.path)) {
      _sent_frames.fetch_add(1, std::memory_order_relaxed);
      ++stats.peers;
      if (pid)
        _peers.note_message_delivered(*pid);
    }
  }
  return stats;
}

void state_transport_grpc::on_inbound_mutation(const state_mutation &m, connection *origin) {
  // A gated relay takes from a client only what it may write as itself (state_inbound_gate).
  if (origin != nullptr && origin->gate &&
      !(origin->speaks_as(m.origin_node_id) && origin->gate->admit(origin->remote_node_id, m))) {
    note_inbound_rejected();
    return;
  }
  std::vector<state_cluster_shard *> peers;
  {
    std::lock_guard<std::mutex> lk(_shards_mu);
    peers.reserve(_shards.size());
    for (auto *s : _shards) {
      if (!s)
        continue;
      if (s->cluster_id() != m.cluster_id)
        continue;
      if (s->local_node_id() == m.origin_node_id)
        continue;
      peers.push_back(s);
    }
  }
  bool buried = false;
  for (auto *peer : peers) {
    auto r = peer->ingest_remote(m);
    if (r.applied)
      _delivered.fetch_add(1, std::memory_order_relaxed);
    buried = buried || r.buried;
  }
  const bool relay = _relay.load(std::memory_order_relaxed);
  if (!relay && !_bridge)
    return;
  // Older than a delete this relay applied (state_cluster_shard::ingest_result::buried): the
  // relay's tree does not have it, so neither may the peers it would reach.
  if (buried)
    return;
  // The interest gate withholds the frame from the relay fan AND the bridge alike.
  if (!relay_admits(m, peers)) {
    _relay_withheld.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  // Relay (star topology): re-send this mutation to every OTHER connection so clients that only
  // reach this server still converge with each other. The origin connection is skipped (no echo);
  // origin_node_id is preserved so duplicate suppression / vector clocks still work end-to-end.
  // Each target's registry entry applies, as it does to publish().
  if (relay) {
    pb::Frame frame;
    encode_mutation(m, frame.mutable_mutation());
    std::vector<std::shared_ptr<connection>> conns;
    {
      std::lock_guard<std::mutex> lk(_conns_mu);
      conns = _conns;
    }
    for (auto &c : conns) {
      if (!c || c.get() == origin || !c->alive.load() || !c->can_write())
        continue;
      if (!registry_allows(_peers, c->peer_id(), m.path, is_subtree_op(m.op)))
        continue;
      if (c->write_mutation(frame, m))
        _sent_frames.fetch_add(1, std::memory_order_relaxed);
    }
  }
  // Bridge to a sibling transport (e.g. the relay's WebSocket side) so its connections get this
  // mutation — the WS<->gRPC bridge that puts browser (wasm) and native clients in one room. The
  // sibling's publish() applies its own registry.
  if (_bridge)
    _bridge->publish(m);
}

void state_transport_grpc::on_inbound_message(const state_message &m, connection *origin) {
  if (origin != nullptr && origin->gate &&
      !(origin->speaks_as(m.origin_node_id) && origin->gate->admit(origin->remote_node_id, m))) {
    note_inbound_rejected();
    return;
  }
  std::vector<state_cluster_shard *> peers;
  {
    std::lock_guard<std::mutex> lk(_shards_mu);
    peers.reserve(_shards.size());
    for (auto *s : _shards) {
      if (!s)
        continue;
      if (!m.cluster_id.empty() && s->cluster_id() != m.cluster_id)
        continue;
      if (s->local_node_id() == m.origin_node_id)
        continue;
      peers.push_back(s);
    }
  }
  for (auto *peer : peers)
    (void)peer->ingest_remote_message(m);
  const bool relay = _relay.load(std::memory_order_relaxed);
  if ((!relay && !_bridge) || m.ttl_hops == 0)
    return; // ttl 0: for this node alone (state_transport::send_message_to)
  if (!relay_admits(m, peers)) {
    _relay_withheld.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  // Relay (star topology): forward the message to every OTHER connection (see on_inbound_mutation).
  if (relay) {
    pb::Frame frame;
    encode_message(m, frame.mutable_message());
    std::vector<std::shared_ptr<connection>> conns;
    {
      std::lock_guard<std::mutex> lk(_conns_mu);
      conns = _conns;
    }
    for (auto &c : conns) {
      if (!c || c.get() == origin || !c->alive.load() || !c->can_write())
        continue;
      if (!registry_allows(_peers, c->peer_id(), m.path))
        continue;
      if (c->write_at(frame, m.path))
        _sent_frames.fetch_add(1, std::memory_order_relaxed);
    }
  }
  // Bridge to a sibling transport (the relay's WebSocket side) so its connections get this message.
  if (_bridge)
    _bridge->publish_message(m);
}

bool state_transport_grpc::relay_admits(const state_mutation &m,
                                        const std::vector<state_cluster_shard *> &shards) const {
  if (!_relay_requires_interest.load(std::memory_order_relaxed) || shards.empty())
    return true;
  return std::any_of(shards.begin(), shards.end(),
                     [&m](const state_cluster_shard *s) { return s->admits(m); });
}

bool state_transport_grpc::relay_admits(const state_message &m,
                                        const std::vector<state_cluster_shard *> &shards) const {
  if (!_relay_requires_interest.load(std::memory_order_relaxed) || shards.empty())
    return true;
  return std::any_of(shards.begin(), shards.end(),
                     [&m](const state_cluster_shard *s) { return s->admits_message(m); });
}

std::size_t state_transport_grpc::write_media(const media_frame &m, const void *exclude,
                                              bool gated) {
  const auto encode = [](const media_frame &src, pb::Frame &out) {
    pb::MediaFrame *mf = out.mutable_media();
    mf->set_origin_node_id(src.origin_node_id);
    mf->set_stream_id(src.stream_id);
    mf->set_codec(src.codec);
    mf->set_width(src.width);
    mf->set_height(src.height);
    mf->set_seq(src.seq);
    mf->set_pts_seconds(src.pts_seconds);
    mf->set_sample_rate(src.sample_rate);
    mf->set_channels(src.channels);
    mf->set_layer(src.layer);
    mf->set_payload(src.payload.data(), static_cast<int>(src.payload.size()));
  };
  pb::Frame frame;
  encode(m, frame);
  // The shaper's variants, each encoded once for every receiver it serves. Each is held here for
  // the whole fan: matched by address, a variant freed mid-fan could hand its address to another.
  std::vector<std::pair<std::shared_ptr<const media_frame>, pb::Frame>> variants;
  const auto variant_frame = [&](const std::shared_ptr<const media_frame> &v) -> const pb::Frame & {
    for (const auto &e : variants)
      if (e.first == v)
        return e.second;
    variants.emplace_back(v, pb::Frame());
    encode(*v, variants.back().second);
    return variants.back().second;
  };

  std::vector<std::shared_ptr<connection>> conns;
  {
    std::lock_guard<std::mutex> lk(_conns_mu);
    conns = _conns;
  }
  // One copy of the gate for the whole frame: a concurrent set_media_gate swaps the slot, never
  // the function this loop is calling.
  std::shared_ptr<const media_gate_fn> gate;
  std::shared_ptr<const media_shape_fn> shaper;
  if (gated) {
    std::lock_guard<std::mutex> lk(_media_gate_mu);
    gate = _media_gate;
    shaper = _media_shaper;
  }
  const std::uint64_t stall_ns = _media_stall_ns.load(std::memory_order_relaxed);
  // Audio is small and the first thing a listener misses, so it may queue four times as long as
  // video before it is dropped: a backed-up link sheds video first.
  const std::int64_t delay_ns =
      _media_delay_ns.load(std::memory_order_relaxed) * (m.sample_rate > 0 ? 4 : 1);
  // Media is unreplicated, un-bridged (it crosses protocols via the media_router), and carries no
  // path. `exclude` (a connection*) skips the origin peer when a relay fans; nullptr sends to all.
  std::size_t n = 0;
  for (auto &c : conns) {
    // A held connection (the admission hold) gets no media yet; skipping it here, unlocked, also
    // keeps the gate from spending a thumbnail on it.
    if (!c || c.get() == exclude || !c->alive.load() || !c->can_write() ||
        c->held.load(std::memory_order_relaxed))
      continue;
    // Only within the frame's room: a call's frames to that call's other members, the main room's
    // to the rest (media_frame::call).
    if (c->call ? c->call->call != m.call : !m.call.empty())
      continue;
    // A stream already queueing past the delay drop: this frame would only arrive later still,
    // and hold back the ones after it.
    if (delay_ns != 0 && c->queue_delay_ns(link_now_ns()) > delay_ns) {
      _media_delay_dropped.fetch_add(1, std::memory_order_relaxed);
      c->link.note_media_dropped();
      continue;
    }
    std::unique_lock<std::timed_mutex> lk(c->write_mu, std::defer_lock);
    if (stall_ns != 0) {
      // A write that has already run past the window: drop at once. Otherwise wait for the stream
      // at most the window, so this (publisher's reader) thread never queues behind a slow
      // receiver for longer -- a write that starts and then blocks on flow control would hold
      // every frame behind it until the 3 s watchdog.
      if (!c->lock_within(lk, stall_ns)) {
        _media_stall_dropped.fetch_add(1, std::memory_order_relaxed);
        c->link.note_media_dropped();
        continue;
      }
    } else {
      lk.lock();
    }
    // The gate once the stream is ours, so a frame the stall drop discards never uses up a
    // thumbnail slot. A call's frame (end-to-end encrypted, CR3) has no area of interest and no
    // rung: neither gate nor shaper sees it.
    if (gate && m.call.empty()) {
      const std::string *pid = c->peer_id();
      if (pid && !(*gate)(m, *pid)) {
        _media_gated.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
    }
    // Then its shape: the frame as sent, a smaller variant, or nothing. An unidentified receiver
    // is shaped as "", a viewer the shaper has no rung for.
    const pb::Frame *out = &frame;
    if (shaper && m.call.empty()) {
      const std::string *pid = c->peer_id();
      const media_shape s = (*shaper)(m, pid ? *pid : std::string());
      if (s.drop) {
        _media_shape_dropped.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      if (s.variant) {
        out = &variant_frame(s.variant);
        _media_shaped.fetch_add(1, std::memory_order_relaxed);
      }
    }
    if (c->write_locked(*out)) {
      _sent_frames.fetch_add(1, std::memory_order_relaxed);
      c->link.note_media_sent();
      ++n;
      if (delay_ns != 0)
        c->probe_after_write_locked();
    }
  }
  return n;
}

void state_transport_grpc::publish_media_frame(const media_frame &m) {
  _media_sent.fetch_add(write_media(m, nullptr, /*gated=*/false), std::memory_order_relaxed);
}

void state_transport_grpc::fan_media(const media_frame &f, const void *exclude) {
  _media_fwd.fetch_add(write_media(f, exclude, /*gated=*/true), std::memory_order_relaxed);
}

void state_transport_grpc::set_media_gate(media_gate_fn gate) {
  std::shared_ptr<const media_gate_fn> next;
  if (gate)
    next = std::make_shared<const media_gate_fn>(std::move(gate));
  {
    std::lock_guard<std::mutex> lk(_media_gate_mu);
    _media_gate.swap(next);
  }
  // `next` now holds the previous gate; it is released here, outside the lock (a reader thread
  // mid-frame keeps its own copy alive).
}

void state_transport_grpc::set_media_shaper(media_shape_fn shaper) {
  std::shared_ptr<const media_shape_fn> next;
  if (shaper)
    next = std::make_shared<const media_shape_fn>(std::move(shaper));
  {
    std::lock_guard<std::mutex> lk(_media_gate_mu);
    _media_shaper.swap(next);
  }
}

void state_transport_grpc::set_media_stall_drop(std::chrono::milliseconds ms) noexcept {
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(ms).count();
  _media_stall_ns.store(ns > 0 ? static_cast<std::uint64_t>(ns) : 0, std::memory_order_relaxed);
}

bool state_transport_grpc::media_write_stalled(std::uint64_t write_started_ns, std::uint64_t now_ns,
                                               std::uint64_t stall_ns) noexcept {
  return stall_ns != 0 && write_started_ns != 0 && now_ns > write_started_ns &&
         now_ns - write_started_ns > stall_ns;
}

void state_transport_grpc::set_media_delay_drop(std::chrono::milliseconds ms) noexcept {
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(ms).count();
  _media_delay_ns.store(ns > 0 ? static_cast<std::int64_t>(ns) : 0, std::memory_order_relaxed);
}

std::int64_t state_transport_grpc::probe_queue_delay_ns(std::int64_t oldest_probe_ns,
                                                        std::int64_t base_rtt_ns,
                                                        std::int64_t now_ns) noexcept {
  if (oldest_probe_ns == 0 || base_rtt_ns < 0 || now_ns - oldest_probe_ns <= base_rtt_ns)
    return 0;
  return now_ns - oldest_probe_ns - base_rtt_ns;
}

void state_transport_grpc::set_media_sink(media_sink_fn sink) { _media_sink = std::move(sink); }

void state_transport_grpc::set_on_media(media_frame_fn cb) {
  if (!cb) {
    _media_sink = {};
    return;
  }
  _media_sink = [cb = std::move(cb)](const media_frame &f, const void * /*src_conn*/) { cb(f); };
}

void state_transport_grpc::set_on_pose_snapshot(pose_snapshot_fn fn) {
  _on_pose_snapshot = std::move(fn);
}

void state_transport_grpc::on_inbound_pose_snapshot(const pose_snapshot &s) {
  _poses_recv.fetch_add(1, std::memory_order_relaxed);
  if (_on_pose_snapshot)
    _on_pose_snapshot(s);
}

std::size_t state_transport_grpc::push_pose_snapshot_to(const std::string &node_id,
                                                        const pose_snapshot &snap) {
  std::vector<std::shared_ptr<connection>> targets;
  {
    std::lock_guard<std::mutex> lk(_conns_mu);
    for (const auto &c : _conns) {
      if (!c || !c->alive.load() || !c->can_write())
        continue;
      const std::string *pid = c->peer_id();
      if (pid && *pid == node_id)
        targets.push_back(c);
    }
  }
  if (targets.empty())
    return 0;
  pb::Frame f;
  cvc::pose_wire::encode(snap, f.mutable_pose_snapshot());
  // Poses may queue twice as long as video: they are small, and an avatar that stops is missed
  // sooner than a frame of video.
  const std::int64_t delay_ns = 2 * _media_delay_ns.load(std::memory_order_relaxed);
  std::size_t n = 0;
  for (auto &c : targets) {
    // Never wait behind a busy or backed-up stream (the caller is the relay's room step): the next
    // snapshot carries what this one would have.
    std::unique_lock<std::timed_mutex> lk(c->write_mu, std::defer_lock);
    if ((delay_ns != 0 && c->queue_delay_ns(link_now_ns()) > delay_ns) ||
        !c->lock_within(lk, kPoseLockWaitNs)) {
      _poses_skipped.fetch_add(1, std::memory_order_relaxed);
      continue;
    }
    if (c->write_locked(f)) {
      _sent_frames.fetch_add(1, std::memory_order_relaxed);
      _poses_sent.fetch_add(1, std::memory_order_relaxed);
      ++n;
      if (delay_ns != 0)
        c->probe_after_write_locked();
    }
  }
  return n;
}

void state_transport_grpc::on_inbound_media(media_frame m, connection *origin) {
  _media_recv.fetch_add(1, std::memory_order_relaxed);
  if (origin != nullptr && !origin->speaks_as(m.origin_node_id)) {
    note_inbound_rejected(); // media as another peer
    return;
  }
  // A call member sends its mic, and its camera when its token allows video, within its budget,
  // to its room only (write_media).
  m.call.clear();
  if (origin != nullptr && origin->call) {
    if (!state_call_media_allowed(*origin->call, m.stream_id) ||
        !origin->call_meter.take(m.payload.size(), origin->call_kbps, link_now_ns())) {
      _call_media_dropped.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    m.call = origin->call->call;
  }
  if (_media_sink)
    _media_sink(m, /*src_conn=*/origin);
}

void state_transport_grpc::register_connection(std::shared_ptr<connection> conn) {
  std::lock_guard<std::mutex> lk(_conns_mu);
  _conns.push_back(std::move(conn));
}

void state_transport_grpc::admit_connection(const std::shared_ptr<connection> &conn) {
  conn->serial = _connection_serial.fetch_add(1, std::memory_order_relaxed) + 1;
  // Snapshot the shard list before taking the write mutex: every
  // other path releases _shards_mu before touching a connection's
  // write mutex, and keeping that order here avoids introducing a
  // lock cycle.
  const bool backfill = _backfill_on_connect.load(std::memory_order_acquire);
  const bool relay = _relay.load(std::memory_order_relaxed);
  std::vector<state_cluster_shard *> shards;
  if (backfill || relay) {
    std::lock_guard<std::mutex> lk(_shards_mu);
    shards = _shards;
  }

  // Hold the write mutex across publication of the connection so a
  // concurrent publish() blocks until Hello and the backfill are on
  // the wire. If a live mutation went out first, the older values
  // replayed behind it would land on the peer afterwards and clobber
  // the newer one (the seen-set only suppresses exact repeats).
  std::lock_guard<std::timed_mutex> wlk(conn->write_mu);
  register_connection(conn);
  send_hello_locked(*conn);
  // The admission hold: an accepted relay stream gets its bootstrap, and live traffic, only once
  // release_admissions() finds it ready, so the snapshot can go through the peer's delivery rule.
  // A scoped stream is held the same way until its Hello sets its scope, hold or none (a call
  // stream's, until it joins its room); one whose scope is set already (a relay with call rooms
  // hides them) is bootstrapped through it.
  if (conn->accepted && ((conn->scoped.load(std::memory_order_relaxed) &&
                          !conn->scope_ready.load(std::memory_order_relaxed)) ||
                         (relay && _admission_hold_ns.load(std::memory_order_relaxed) > 0))) {
    conn->held.store(true, std::memory_order_relaxed);
    _admissions_held.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  state_peer_registry::delivery_view scoped;
  scoped.scope = conn->read_scope();
  const state_peer_registry::delivery_view *view = scoped.scope ? &scoped : nullptr;
  if (backfill && !shards.empty())
    send_backfill_locked(*conn, shards, view);
  // A relay pushes its full current state so a LATE-joining client sees peers already in the room
  // (the live set_relay forwarding only carries writes that happen AFTER this client connects, and
  // the relay's room tree is all remote-origin so backfill's replay_local yields nothing). Mirrors
  // the WS relay's send_snapshot_locked — without it a native gRPC client joining a populated room
  // sees no one.
  if (relay && !shards.empty())
    send_snapshot_locked(*conn, shards, view);
}

void state_transport_grpc::set_admission_hold(std::chrono::milliseconds max_hold) {
  // A day at most, so the nanosecond count cannot overflow (milliseconds::max() means "long").
  const auto capped = (std::min)(max_hold, std::chrono::milliseconds(std::chrono::hours(24)));
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(capped).count();
  _admission_hold_ns.store(ns > 0 ? static_cast<std::int64_t>(ns) : 0, std::memory_order_relaxed);
}

void state_transport_grpc::set_inbound_gate(std::shared_ptr<state_inbound_gate> gate) {
  std::lock_guard<std::mutex> lk(_inbound_gate_mu);
  _inbound_gate = std::move(gate);
}

std::shared_ptr<state_inbound_gate> state_transport_grpc::inbound_gate() const {
  std::lock_guard<std::mutex> lk(_inbound_gate_mu);
  return _inbound_gate;
}

void state_transport_grpc::set_authenticator(state_authenticator authenticator) {
  std::lock_guard<std::mutex> lk(_inbound_gate_mu);
  _authenticator = std::move(authenticator);
}

state_authenticator state_transport_grpc::authenticator() const {
  std::lock_guard<std::mutex> lk(_inbound_gate_mu);
  return _authenticator;
}

void state_transport_grpc::set_read_scope(state_read_scope scope) {
  std::lock_guard<std::mutex> lk(_inbound_gate_mu);
  _read_scope = std::move(scope);
}

state_read_scope state_transport_grpc::read_scope() const {
  std::lock_guard<std::mutex> lk(_inbound_gate_mu);
  return _read_scope;
}

std::shared_ptr<const state_delivery_filter>
state_transport_grpc::scope_for(const connection &c) const {
  const state_read_scope scope = read_scope();
  if (!scope) // turned off since the stream was scoped: it reads nothing rather than everything
    return state_delivery_filter::nothing();
  std::shared_ptr<const state_delivery_filter> s;
  try {
    s = scope(c.principal, c.remote_node_id);
  } catch (const std::exception &e) {
    std::fprintf(stderr, "[state_transport_grpc] read scope for '%s' failed: %s\n",
                 c.principal.c_str(), e.what());
    return state_delivery_filter::nothing();
  }
  return c.hide_calls ? state_call_rooms_hidden(std::move(s)) : s;
}

void state_transport_grpc::set_call_gate(std::shared_ptr<state_call_gate> gate) {
  std::lock_guard<std::mutex> lk(_inbound_gate_mu);
  _call_gate = std::move(gate);
}

std::string state_transport_grpc::refusal() const {
  std::lock_guard<std::mutex> lk(_refusal_mu);
  return _refusal;
}

std::shared_ptr<state_call_gate> state_transport_grpc::call_gate() const {
  std::lock_guard<std::mutex> lk(_inbound_gate_mu);
  return _call_gate;
}

void state_transport_grpc::call_join(connection &c) {
  const std::shared_ptr<state_call_gate> calls = call_gate();
  const std::string *pid = c.peer_id();
  if (!calls || !pid || pid->empty() || c.local_id)
    return refuse_call(c, "refused", "its Hello named no pid of its own");
  // One segment of the room's paths (the tree trims and skips segments): an identifier of at most
  // 64 bytes, and not a bridged user's ('_' first).
  if (pid->size() > 64 || !state::isValidStateName(*pid) || (*pid)[0] == '_')
    return refuse_call(c, "refused", "its Hello's pid is not an identifier of at most 64 bytes");
  // Its pid first, as any stream's (one held by another connection is refused, not waited for),
  // then its room.
  if (c.gate) {
    c.displaced.store(false, std::memory_order_relaxed);
    if (!c.gate->bind(*pid, &c, &c.last_rx_ns, &c.displaced, c.principal))
      return refuse_call(c, "refused", "its pid is another connection's");
    c.bound = true;
  }
  std::string reason;
  bool joined = false;
  try {
    joined = calls->join(*c.call, *pid, &c, reason);
  } catch (const std::exception &) {
    reason = "refused";
  }
  if (!joined) {
    if (c.gate) {
      c.gate->release(*pid, &c);
      c.bound = false;
    }
    return refuse_call(c, reason.empty() ? std::string("refused") : reason, std::string());
  }
  {
    std::lock_guard<std::mutex> lk(c.scope_mu);
    c.scope = state_call_room_scope(c.call->room);
  }
  c.call_joined.store(true, std::memory_order_release);
  c.scope_ready.store(true, std::memory_order_release); // release_admissions bootstraps it now
}

void state_transport_grpc::refuse_call(connection &c, const std::string &reason,
                                       const std::string &why) {
  _calls_refused.fetch_add(1, std::memory_order_relaxed);
  if (const std::shared_ptr<state_call_gate> calls = call_gate()) {
    const std::string *pid = c.peer_id();
    calls->refused(*c.call, pid ? *pid : std::string(), reason, why);
  }
  c.call_refusal = reason; // its handler stops reading and ends the stream with it
}

void state_transport_grpc::on_identified(connection &c) {
  // A call stream's scope comes with its room (call_join); one set already stays.
  if (!c.scoped.load(std::memory_order_acquire) || c.call ||
      c.scope_ready.load(std::memory_order_acquire))
    return;
  std::shared_ptr<const state_delivery_filter> s = scope_for(c);
  {
    std::lock_guard<std::mutex> lk(c.scope_mu);
    c.scope = std::move(s);
  }
  c.scope_ready.store(true, std::memory_order_release); // release_admissions may bootstrap it now
}

std::size_t state_transport_grpc::refresh_read_scope(const std::string &principal) {
  if (principal.empty())
    return 0;
  // Without the hook, a stream scoped only to hide the call rooms keeps that scope.
  const bool hooked = static_cast<bool>(read_scope());
  std::vector<std::shared_ptr<connection>> conns;
  {
    std::lock_guard<std::mutex> lk(_conns_mu);
    for (const auto &c : _conns)
      if (c && c->alive.load() && !c->call && (hooked || !c->hide_calls) &&
          c->scoped.load(std::memory_order_acquire) &&
          c->scope_ready.load(std::memory_order_acquire) && c->principal == principal)
        conns.push_back(c);
  }
  if (conns.empty())
    return 0;
  std::vector<state_cluster_shard *> shards;
  {
    std::lock_guard<std::mutex> lk(_shards_mu);
    shards = _shards;
  }
  std::size_t n = 0;
  for (const auto &c : conns) {
    std::shared_ptr<const state_delivery_filter> after = scope_for(*c);
    // The registry's part of the peer's rule, read before the write lock (lock order).
    state_peer_registry::delivery_view rule;
    if (const std::string *pid = c->peer_id())
      rule = _peers.view_of(*pid);
    std::lock_guard<std::timed_mutex> wlk(c->write_mu);
    std::shared_ptr<const state_delivery_filter> before;
    {
      std::lock_guard<std::mutex> lk(c->scope_mu);
      before = c->scope;
      c->scope = after;
    }
    ++n;
    // A stream the admission hold still has is bootstrapped through its new scope.
    if (c->held.load(std::memory_order_relaxed))
      continue;
    rule.scope = after;
    for (auto *s : shards) {
      if (s == nullptr)
        continue;
      std::vector<std::string> retract;
      std::vector<snapshot_entry> grant;
      read_scope_change(s->snapshot(), before.get(), after.get(), retract, grant);
      for (const auto &path : retract) {
        pb::Frame f;
        encode_mutation(read_scope_retraction(*s, path), f.mutable_mutation());
        if (!c->write_locked(f))
          break;
        _sent_frames.fetch_add(1, std::memory_order_relaxed);
        _scope_retractions.fetch_add(1, std::memory_order_relaxed);
      }
      if (grant.empty())
        continue;
      pb::Frame f;
      auto *rsp = f.mutable_snapshot_response();
      rsp->set_request_id(0);
      rsp->set_final(true);
      if (fill_snapshot_response(rsp, grant, &rule) != 0 && c->write_locked(f))
        _sent_frames.fetch_add(1, std::memory_order_relaxed);
    }
  }
  return n;
}

std::size_t state_transport_grpc::disconnect_principal(const std::string &principal) {
  if (principal.empty())
    return 0;
  std::vector<std::shared_ptr<connection>> drop;
  {
    std::lock_guard<std::mutex> lk(_conns_mu);
    for (const auto &c : _conns)
      if (c && c->accepted && c->alive.load() && c->principal == principal)
        drop.push_back(c);
  }
  for (const auto &c : drop)
    c->abort_io(); // its handler ends the stream and retracts the peer as any close does
  return drop.size();
}

bool state_transport_grpc::disconnect_connection(std::uint64_t number) {
  std::shared_ptr<connection> drop;
  {
    std::lock_guard<std::mutex> lk(_conns_mu);
    for (const auto &c : _conns)
      if (c && c->accepted && c->alive.load() && c->serial == number) {
        drop = c;
        break;
      }
  }
  if (!drop)
    return false;
  drop->abort_io(); // its handler ends the stream and retracts the peer as any close does
  return true;
}

std::size_t state_transport_grpc::reap_idle(std::chrono::milliseconds timeout) {
  const std::int64_t now = link_now_ns();
  const std::int64_t to_ns = static_cast<std::int64_t>(timeout.count()) * 1000000;
  std::vector<std::shared_ptr<connection>> drop;
  {
    std::lock_guard<std::mutex> lk(_conns_mu);
    for (const auto &c : _conns) {
      if (!c || !c->alive.load())
        continue;
      const std::int64_t last = c->last_rx_ns.load(std::memory_order_relaxed);
      if (last != 0 && now - last > to_ns)
        drop.push_back(c);
    }
  }
  for (const auto &c : drop) {
    const std::string *pid = c->peer_id();
    std::fprintf(stderr, "[grpc] reaping idle connection node='%s' idle=%.1fs\n",
                 pid ? pid->c_str() : "",
                 static_cast<double>(now - c->last_rx_ns.load(std::memory_order_relaxed)) * 1e-9);
    c->abort_io(); // its handler (or reader) ends the stream as any close does
  }
  return drop.size();
}

bool state_transport_grpc::is_local_id(const std::string &id) const {
  if (id == _node_id)
    return true;
  std::lock_guard<std::mutex> lk(_shards_mu);
  return std::any_of(_shards.begin(), _shards.end(), [&id](const state_cluster_shard *s) {
    return s != nullptr && s->local_node_id() == id;
  });
}

std::size_t state_transport_grpc::release_admissions() {
  std::vector<std::shared_ptr<connection>> held;
  {
    std::lock_guard<std::mutex> lk(_conns_mu);
    for (const auto &c : _conns)
      if (c && c->alive.load() && c->held.load(std::memory_order_relaxed))
        held.push_back(c);
  }
  if (held.empty())
    return 0;
  std::vector<state_cluster_shard *> shards;
  {
    std::lock_guard<std::mutex> lk(_shards_mu);
    shards = _shards;
  }
  const std::int64_t hold = _admission_hold_ns.load(std::memory_order_relaxed);
  const std::int64_t now = link_now_ns();
  std::size_t n = 0;
  for (const auto &c : held) {
    const bool scoped = c->scoped.load(std::memory_order_acquire);
    if (scoped && !c->scope_ready.load(std::memory_order_acquire))
      continue; // its Hello has not set its read scope yet
    // The rule is read before the write lock is taken (no path holds the registry's lock and a
    // connection's write lock together).
    state_peer_registry::delivery_view view;
    const std::string *pid = c->peer_id();
    if (pid)
      view = _peers.view_of(*pid);
    const bool ruled = view.ruled();
    // A call stream never gets a rule (its room has no area of interest): its scope is it.
    if (!ruled && hold > 0 && !c->call && now - c->opened_ns < hold)
      continue; // no rule for the peer yet, and the hold has time left
    std::lock_guard<std::timed_mutex> wlk(c->write_mu);
    view.scope = c->read_scope(); // under write_mu: refresh_read_scope swaps it there
    if (!release_locked(*c, shards, view.filtered() ? &view : nullptr))
      continue;
    if (!ruled && hold > 0 && !c->call)
      _admission_timeouts.fetch_add(1, std::memory_order_relaxed);
    ++n;
  }
  return n;
}

bool state_transport_grpc::release_locked(connection &c,
                                          const std::vector<state_cluster_shard *> &shards,
                                          const state_peer_registry::delivery_view *view) {
  if (!c.held.exchange(false, std::memory_order_relaxed))
    return false;
  if (_backfill_on_connect.load(std::memory_order_acquire) && !shards.empty())
    send_backfill_locked(c, shards, view);
  if (_relay.load(std::memory_order_relaxed) && !shards.empty())
    send_snapshot_locked(c, shards, view);
  return true;
}

void state_transport_grpc::send_hello_locked(connection &c) {
  pb::Frame f;
  auto *h = f.mutable_hello();
  h->set_node_id(_node_id);
  h->set_cluster_id(_cluster_id);
  if (!_device_id.empty())
    h->set_device_id(_device_id);
  if (!c.accepted && !c.local_address.empty())
    h->set_local_address(c.local_address);
  // A relay with a pin store challenges each client it accepts to prove its device key.
  if (c.accepted && _device_pins && device_keys_available()) {
    std::lock_guard<std::mutex> lk(c.proof_mu);
    c.device_nonce = device_random_bytes(kDeviceNonceBytes);
    h->set_nonce(c.device_nonce);
  }
  c.write_locked(f);
}

void state_transport_grpc::answer_device_challenge(connection &c, const std::string &nonce,
                                                   const std::string &relay_node_id) {
  // Sign only a nonce of a sane size: the proof is for one relay's challenge, nothing larger.
  if (!_device_signer || _device_id.empty() || nonce.size() > kDeviceNonceMaxBytes)
    return;
  pb::Frame f;
  auto *p = f.mutable_device_proof();
  p->set_public_key(_device_signer->public_key());
  p->set_signature(
      _device_signer->sign(device_proof_message(nonce, relay_node_id, _node_id, _device_id)));
  if (p->signature().empty())
    return;
  if (c.write(f))
    _sent_frames.fetch_add(1, std::memory_order_relaxed);
}

void state_transport_grpc::on_device_proof(connection &c, const std::string &public_key,
                                           const std::string &signature) {
  if (c.accepted && !c.identified.load(std::memory_order_relaxed) && !c.proof_pending) {
    c.proof_pending = true; // checked when the Hello comes (the server's read loop)
    c.pending_key = public_key;
    c.pending_signature = signature;
    return;
  }
  if (c.call && c.call_joined.load(std::memory_order_acquire)) {
    _device_proofs_refused.fetch_add(1, std::memory_order_relaxed); // its join took its proof
    return;
  }
  std::string nonce;
  {
    std::lock_guard<std::mutex> lk(c.proof_mu);
    nonce.swap(c.device_nonce); // one proof per challenge
  }
  const std::string *pid = c.peer_id();
  if (nonce.empty() || pid == nullptr || c.local_id || c.remote_device_id.empty() ||
      !_device_pins) {
    _device_proofs_refused.fetch_add(1, std::memory_order_relaxed); // unasked, or anonymous
    if (c.call)
      refuse_call(c, "refused", "no device proof answers the relay's challenge");
    return;
  }
  const std::string message = device_proof_message(nonce, _node_id, *pid, c.remote_device_id);
  if (!verify_device_proof(public_key, message, signature)) {
    _device_proofs_refused.fetch_add(1, std::memory_order_relaxed);
    std::fprintf(stderr, "cvc: grpc device proof from %s did not verify\n", pid->c_str());
    if (c.call)
      refuse_call(c, "refused", "its device proof does not verify");
    return;
  }
  if (c.call) {
    // A call stream's device key is its token's dk: TX.WTF vouches for it for this call, so the
    // pins are neither asked nor added to (state_call_gate.h, step 2).
    if (public_key != c.call->device_key) {
      _device_proofs_refused.fetch_add(1, std::memory_order_relaxed);
      return refuse_call(c, "refused", "its device key is not its token's dk");
    }
    {
      std::lock_guard<std::mutex> lk(c.proof_mu);
      c.device_key = public_key; // the relay publishes it in the call's room (device.key)
    }
    c.device_verified.store(true, std::memory_order_relaxed);
    _devices_verified.fetch_add(1, std::memory_order_relaxed);
    return call_join(c);
  }
  const state_device_pins::verdict v = _device_pins->check(c.remote_device_id, public_key);
  if (v != state_device_pins::verdict::pinned && v != state_device_pins::verdict::matched) {
    _device_proofs_refused.fetch_add(1, std::memory_order_relaxed);
    std::fprintf(
        stderr,
        "cvc: grpc device of %s was not pinned (another key, or a full store): unverified\n",
        pid->c_str());
    return;
  }
  {
    std::lock_guard<std::mutex> lk(c.proof_mu);
    c.device_key = public_key;
  }
  c.device_verified.store(true, std::memory_order_relaxed);
  _devices_verified.fetch_add(1, std::memory_order_relaxed);
}

void state_transport_grpc::send_backfill_locked(connection &c,
                                                const std::vector<state_cluster_shard *> &shards,
                                                const state_peer_registry::delivery_view *view) {
  // At admission the peer's Hello has not arrived yet, so there is no
  // remote node id to filter on; send everything and let the receiver
  // drop what does not match its cluster (on_inbound_mutation) or its
  // interest set (ingest_remote), exactly as it would for live traffic.
  // A release from the admission hold passes the peer's rule as `view`.
  for (auto *s : shards) {
    if (s == nullptr)
      continue;
    for (const auto &m : s->replay_local()) {
      if (view != nullptr && !view->deliver(m.path, is_subtree_op(m.op)))
        continue;
      pb::Frame f;
      encode_mutation(m, f.mutable_mutation());
      if (!c.write_locked(f))
        return; // Stream died mid-backfill; the reader will reap it.
      _sent_frames.fetch_add(1, std::memory_order_relaxed);
      _backfilled.fetch_add(1, std::memory_order_relaxed);
    }
  }
}

void state_transport_grpc::send_snapshot_locked(connection &c,
                                                const std::vector<state_cluster_shard *> &shards,
                                                const state_peer_registry::delivery_view *view) {
  // Relay-only: push the full CURRENT snapshot of each shard as an unsolicited SnapshotResponse
  // (request_id 0), so a late joiner bootstraps the peers already present. replay_local() cannot do
  // this on a relay because the room tree it holds is all remote-origin (forwarded from clients).
  // The receiver applies each entry via on_inbound_snapshot_response's no-waiter path
  // (ingest_snapshot_ entry, a bulk initial load). Mirrors
  // state_transport_ws::send_snapshot_locked.
  //
  // Without the admission hold this goes out before the peer's Hello, so there is no identity to
  // look up in the registry and it is unfiltered: the receiver keeps only what its own interest
  // takes. With it, release_admissions passes the peer's rule as `view`.
  //
  // A peer back from a dropped link may still hold subtrees deleted while it was away, which a
  // snapshot cannot say. Without a backfill (which replays the deletes with the rest of the
  // journal), the deletes the shard remembers whose subtree is still gone follow the snapshot.
  const bool repeat_deletes = !_backfill_on_connect.load(std::memory_order_acquire);
  for (auto *s : shards) {
    if (s == nullptr)
      continue;
    const auto snap = s->snapshot();
    if (!snap.empty()) {
      pb::Frame f;
      auto *rsp = f.mutable_snapshot_response();
      rsp->set_request_id(0);
      rsp->set_final(true);
      fill_snapshot_response(rsp, snap, view);
      if (!c.write_locked(f))
        return; // stream died mid-snapshot; the reader will reap it
      _sent_frames.fetch_add(1, std::memory_order_relaxed);
    }
    if (!repeat_deletes)
      continue;
    for (const state_mutation &d : missed_deletes(s->tombstones(), snap)) {
      if (view != nullptr && !view->deliver(d.path, true))
        continue;
      pb::Frame f;
      encode_mutation(d, f.mutable_mutation());
      if (!c.write_locked(f))
        return;
      _sent_frames.fetch_add(1, std::memory_order_relaxed);
      _deletes_repeated.fetch_add(1, std::memory_order_relaxed);
    }
  }
}

void state_transport_grpc::unregister_connection(connection *conn) {
  std::lock_guard<std::mutex> lk(_conns_mu);
  _conns.erase(
      std::remove_if(_conns.begin(), _conns.end(),
                     [conn](const std::shared_ptr<connection> &c) { return c.get() == conn; }),
      _conns.end());
}

std::size_t state_transport_grpc::shard_count() const {
  std::lock_guard<std::mutex> lk(_shards_mu);
  return _shards.size();
}

std::vector<state_link_report> state_transport_grpc::link_reports() const {
  std::vector<std::shared_ptr<connection>> conns;
  {
    std::lock_guard<std::mutex> lk(_conns_mu);
    conns = _conns;
  }
  const std::int64_t now = link_now_ns();
  std::vector<state_link_report> out;
  for (const auto &c : conns) {
    if (!c || !c->alive.load())
      continue;
    state_link_report r;
    r.transport = "grpc";
    r.connection = c->serial;
    r.remote_address = c->peer_address;
    r.secure =
        c->accepted && _tls_set && !_tls.server_cert_pem.empty() && !_tls.server_key_pem.empty();
    if (const std::string *pid = c->peer_id()) {
      r.remote_node_id = *pid;
      r.remote_device_id = c->remote_device_id;
      r.remote_local_address = c->remote_local_address;
      r.holds_id = !c->gate || c->gate->holder(*pid) == c.get();
      r.device_verified = c->device_verified.load(std::memory_order_relaxed);
      if (r.device_verified) {
        std::lock_guard<std::mutex> lk(c->proof_mu);
        r.remote_device_key = c->device_key;
      }
    }
    r.accepted = c->accepted;
    r.age_s = static_cast<double>(now - c->opened_ns) * 1e-9;
    r.idle_s = static_cast<double>(now - c->last_rx_ns.load()) * 1e-9;
    r.stats = c->link.read();
    if (c->call && c->call_joined.load(std::memory_order_acquire))
      r.call = c->call;
    out.push_back(std::move(r));
  }
  return out;
}

bool state_transport_grpc::on_link_frame(connection &c, const pb::Frame &in) {
  c.link.note_rx(in.ByteSizeLong());
  c.last_rx_ns.store(link_now_ns(), std::memory_order_relaxed);
  if (in.has_ping()) {
    // Answered without fail, and through the admission hold (a Pong is not tree state): an
    // unanswered queue probe would hold the peer's media back.
    pb::Frame f;
    f.mutable_pong()->set_seq(in.ping().seq());
    f.mutable_pong()->set_sent_ns(in.ping().sent_ns());
    f.mutable_pong()->set_wall_ns(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                      std::chrono::system_clock::now().time_since_epoch())
                                      .count()); // the relay's time, for a client's clock
    if (c.write_through_hold(f))
      _sent_frames.fetch_add(1, std::memory_order_relaxed);
    return true;
  }
  if (in.has_pong()) {
    if (in.pong().seq() & kProbeSeqBit)
      c.on_probe_pong(in.pong().seq(), link_now_ns());
    else {
      const std::int64_t rtt = link_now_ns() - in.pong().sent_ns();
      c.link.note_rtt(rtt);
      c.link.note_peer_clock(in.pong().wall_ns(), rtt);
    }
    return true;
  }
  return false;
}

void state_transport_grpc::send_pings() {
  std::vector<std::shared_ptr<connection>> conns;
  {
    std::lock_guard<std::mutex> lk(_conns_mu);
    conns = _conns;
  }
  for (auto &c : conns) {
    if (!c || !c->alive.load() || !c->can_write())
      continue;
    pb::Frame f;
    f.mutable_ping()->set_seq(c->link.next_ping_seq());
    f.mutable_ping()->set_sent_ns(link_now_ns());
    if (c->try_write(f))
      _sent_frames.fetch_add(1, std::memory_order_relaxed);
  }
}

void state_transport_grpc::ping_loop() {
  // How long one write may block before its stream is cancelled (connection::write_started_ns).
  constexpr std::int64_t kWriteStallNs = 3'000'000'000;
  auto next = std::chrono::steady_clock::now();
  while (_running.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (std::shared_ptr<relay_streams> r = stream_relay())
      r->sweep(); // streams whose first credit is overdue
    std::vector<std::shared_ptr<connection>> conns;
    {
      std::lock_guard<std::mutex> lk(_conns_mu);
      conns = _conns;
    }
    const std::int64_t now = link_now_ns();
    for (auto &c : conns) {
      // A call stream that has not joined its room in kCallJoinS (no Hello or device proof) is
      // cancelled.
      if (c && c->call && !c->call_joined.load(std::memory_order_acquire) && c->alive.load() &&
          now - c->opened_ns > kCallJoinS * 1'000'000'000) {
        const std::string *pid = c->peer_id();
        std::fprintf(stderr, "[grpc] call stream '%s' did not join in %lld s: closing\n",
                     pid ? pid->c_str() : "", static_cast<long long>(kCallJoinS));
        c->abort_io();
        continue;
      }
      const std::int64_t started = c ? c->write_started_ns.load(std::memory_order_relaxed) : 0;
      if (started != 0 && now - started > kWriteStallNs && c->alive.load()) {
        const std::string *pid = c->peer_id();
        std::fprintf(stderr, "[grpc] write to '%s' blocked > 3 s (peer not reading): closing\n",
                     pid ? pid->c_str() : "");
        c->abort_io();
      }
    }
    const auto interval = ping_interval();
    if (interval.count() <= 0 || std::chrono::steady_clock::now() < next)
      continue;
    next = std::chrono::steady_clock::now() + interval;
    send_pings();
  }
}

// ── Relay byte streams (docs/roadmap/RELAY_STREAMS.md, X8a) ──

void state_transport_grpc::set_stream_relay(std::shared_ptr<relay_streams> streams) {
  std::shared_ptr<relay_streams> old;
  {
    std::lock_guard<std::mutex> lk(_stream_relay_mu);
    old = _stream_relay;
    _stream_relay = streams;
  }
  if (old && old != streams)
    old->remove_finder(this);
  if (streams)
    streams->add_finder(this, [this](const std::string &pid) { return stream_link_of(pid); });
}

std::shared_ptr<relay_streams> state_transport_grpc::stream_relay() const {
  std::lock_guard<std::mutex> lk(_stream_relay_mu);
  return _stream_relay;
}

relay_stream_link *state_transport_grpc::stream_link_of(const std::string &pid) {
  std::lock_guard<std::mutex> lk(_conns_mu);
  for (const auto &c : _conns) {
    if (!c || !c->accepted || !c->alive.load() || !c->can_write() || c->streams.closed())
      continue;
    const std::string *id = c->peer_id();
    if (id == nullptr || *id != pid || c->local_id)
      continue;
    if (c->gate && c->gate->holder(pid) != c.get())
      continue; // claims the id without holding it
    return &c->streams;
  }
  return nullptr;
}

void state_transport_grpc::on_stream_frame(connection &c, relay_stream_frame &&f) {
  _stream_recv.fetch_add(1, std::memory_order_relaxed);
  if (!c.accepted) { // from our relay: the client's
    if (_on_stream_frame)
      _on_stream_frame(std::move(f));
    return;
  }
  const std::shared_ptr<relay_streams> table = stream_relay();
  if (!table) {
    if (f.type == relay_stream_frame::kind::open) {
      relay_stream_frame no = relay_stream_close(std::move(f.stream_id), relay_stream_code::refused,
                                                 "this relay carries no streams");
      no.by_relay = true;
      c.streams.push({std::move(no)});
    }
    return;
  }
  // The pid it holds: under an inbound gate, only once it is bound to its Hello's id.
  const std::string *pid = c.speaks() && !c.local_id ? c.peer_id() : nullptr;
  table->on_frame(c.streams, pid ? *pid : std::string(), c.principal, std::move(f));
}

std::size_t state_transport_grpc::send_stream_frame(relay_stream_frame f) {
  std::vector<std::shared_ptr<connection>> conns;
  {
    std::lock_guard<std::mutex> lk(_conns_mu);
    for (const auto &c : _conns)
      if (c && !c->accepted && c->alive.load() && c->can_write())
        conns.push_back(c);
  }
  std::size_t n = 0;
  for (std::size_t i = 0; i < conns.size(); ++i) {
    // The last connection takes the frame itself; a client has one, so its bytes are not copied.
    relay_stream_link::item it;
    it.frame = i + 1 < conns.size() ? f : std::move(f);
    if (conns[i]->streams.push(std::move(it)))
      ++n;
  }
  return n;
}

std::uint64_t state_transport_grpc::stream_queued_bytes() const {
  std::lock_guard<std::mutex> lk(_conns_mu);
  std::uint64_t n = 0;
  for (const auto &c : _conns)
    if (c && !c->accepted)
      n += c->streams.queued_bytes();
  return n;
}

void state_transport_grpc::start_stream_writer(connection &c) {
  std::lock_guard<std::mutex> lk(c.writer_mu);
  if (c.writer_started || c.writer_stopped)
    return;
  c.writer_started = true;
  c.writer = std::thread([this, &c]() { stream_writer(c); });
}

void state_transport_grpc::stream_writer(connection &c) {
  relay_stream_link::item it;
  while (c.streams.pop(it)) {
    pb::Frame f;
    relay_stream_wire::encode(std::move(it.frame), f);
    bool ok = false;
    {
      // Through the admission hold: a stream frame is not tree state.
      std::lock_guard<std::timed_mutex> lk(c.write_mu);
      ok = c.write_locked(f, /*through_hold=*/true);
    }
    c.streams.done(it);
    it = relay_stream_link::item();
    if (ok) {
      _sent_frames.fetch_add(1, std::memory_order_relaxed);
      _stream_sent.fetch_add(1, std::memory_order_relaxed);
    }
  }
}

void state_transport_grpc::end_streams(connection &c) {
  // The table first, while the link still takes frames: the other ends hear `gone`.
  if (c.accepted)
    if (const std::shared_ptr<relay_streams> table = stream_relay())
      table->link_gone(c.streams);
  c.streams.close();
  std::thread writer;
  {
    std::lock_guard<std::mutex> lk(c.writer_mu);
    c.writer_stopped = true;
    writer.swap(c.writer);
  }
  if (writer.joinable()) {
    // A Write the writer is blocked in would hold it until the watchdog: the stream is over, so
    // cancel it now (a server stream's handler has cancelled it already).
    if (c.write_started_ns.load(std::memory_order_relaxed) != 0)
      c.abort_io();
    writer.join();
  }
}

std::size_t state_transport_grpc::connection_count() const {
  std::lock_guard<std::mutex> lk(_conns_mu);
  std::size_t n = 0;
  for (auto &c : _conns)
    if (c && c->alive.load())
      ++n;
  return n;
}

std::uint64_t state_transport_grpc::wait_for_received(std::uint64_t target,
                                                      std::chrono::milliseconds timeout) {
  auto deadline = std::chrono::steady_clock::now() + timeout;
  while (_recv_mutations.load() < target) {
    if (std::chrono::steady_clock::now() >= deadline)
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return _recv_mutations.load();
}

std::uint64_t state_transport_grpc::wait_for_received_messages(std::uint64_t target,
                                                               std::chrono::milliseconds timeout) {
  auto deadline = std::chrono::steady_clock::now() + timeout;
  while (_recv_messages.load() < target) {
    if (std::chrono::steady_clock::now() >= deadline)
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return _recv_messages.load();
}

void state_transport_grpc::on_inbound_chunk_request(connection *conn, const std::string &digest,
                                                    std::uint64_t request_id) {
  pb::Frame f;
  auto *rsp = f.mutable_chunk_response();
  rsp->set_digest(digest);
  rsp->set_request_id(request_id);
  if (_blob_store) {
    std::vector<unsigned char> bytes;
    if (_blob_store->get(digest, bytes)) {
      rsp->set_found(true);
      rsp->set_data(std::string(bytes.begin(), bytes.end()));
    } else {
      rsp->set_found(false);
    }
  } else {
    rsp->set_found(false);
  }
  if (conn && conn->alive.load() && conn->can_write()) {
    conn->write(f);
    _sent_frames.fetch_add(1, std::memory_order_relaxed);
  }
}

void state_transport_grpc::on_inbound_chunk_response(std::uint64_t request_id, bool found,
                                                     std::vector<unsigned char> data) {
  {
    std::lock_guard<std::mutex> lk(_chunk_waiters_mu);
    auto it = _chunk_waiters.find(request_id);
    if (it != _chunk_waiters.end()) {
      it->second->found = found;
      it->second->data = std::move(data);
      it->second->done = true;
    }
  }
  _chunk_waiters_cv.notify_all();
}

bool state_transport_grpc::fetch_chunk(const std::string &digest, chunk_callback on_chunk) {
  if (digest.empty())
    return false;

  // Try local blob store first.
  if (_blob_store) {
    std::vector<unsigned char> bytes;
    if (_blob_store->get(digest, bytes)) {
      if (on_chunk)
        on_chunk(digest, bytes);
      return true;
    }
  }

  // Ask connected peers.
  std::uint64_t req_id = _next_chunk_req_id.fetch_add(1, std::memory_order_relaxed);
  auto waiter = std::make_shared<chunk_waiter>();
  {
    std::lock_guard<std::mutex> lk(_chunk_waiters_mu);
    _chunk_waiters[req_id] = waiter;
  }

  pb::Frame frame;
  auto *req = frame.mutable_chunk_request();
  req->set_digest(digest);
  req->set_request_id(req_id);

  std::vector<std::shared_ptr<connection>> conns;
  {
    std::lock_guard<std::mutex> lk(_conns_mu);
    conns = _conns;
  }
  std::size_t sent = 0;
  for (auto &c : conns) {
    if (!c || !c->alive.load() || !c->can_write())
      continue;
    if (c->write(frame)) {
      _sent_frames.fetch_add(1, std::memory_order_relaxed);
      ++sent;
    }
  }

  bool result = false;
  if (sent > 0) {
    std::unique_lock<std::mutex> lk(_chunk_waiters_mu);
    _chunk_waiters_cv.wait_for(lk, std::chrono::seconds(10), [&]() { return waiter->done; });
    if (waiter->done && waiter->found) {
      if (on_chunk)
        on_chunk(digest, waiter->data);
      result = true;
    }
  }

  {
    std::lock_guard<std::mutex> lk(_chunk_waiters_mu);
    _chunk_waiters.erase(req_id);
  }
  return result;
}

void state_transport_grpc::on_inbound_snapshot_request(connection *conn,
                                                       const std::string &cluster_id,
                                                       const std::string &path_prefix,
                                                       std::uint64_t request_id) {
  // Gather entries from all local shards matching the cluster.
  std::vector<state_cluster_shard *> peers;
  {
    std::lock_guard<std::mutex> lk(_shards_mu);
    for (auto *s : _shards)
      if (s && s->cluster_id() == cluster_id)
        peers.push_back(s);
  }

  std::vector<snapshot_entry> all;
  for (auto *peer : peers) {
    auto snap = peer->snapshot(path_prefix);
    all.insert(all.end(), std::make_move_iterator(snap.begin()),
               std::make_move_iterator(snap.end()));
  }

  // The requester sees what its registry entry lets its live traffic see (a delivery policy), and
  // only what its read scope delivers (access control). A requester that has not identified gets
  // everything, unless it is scoped.
  state_peer_registry::delivery_view view;
  if (conn != nullptr)
    if (const std::string *pid = conn->peer_id())
      view = _peers.view_of(*pid);

  if (conn && conn->alive.load() && conn->can_write()) {
    std::lock_guard<std::timed_mutex> wlk(conn->write_mu);
    view.scope = conn->read_scope(); // under write_mu: refresh_read_scope swaps it there
    pb::Frame f;
    auto *rsp = f.mutable_snapshot_response();
    rsp->set_request_id(request_id);
    rsp->set_final(true);
    fill_snapshot_response(rsp, all, view.filtered() ? &view : nullptr);
    if (conn->write_locked(f))
      _sent_frames.fetch_add(1, std::memory_order_relaxed);
  }
}

void state_transport_grpc::on_inbound_snapshot_response(std::uint64_t request_id,
                                                        const std::vector<snapshot_entry> &entries,
                                                        bool final) {
  bool matched = false;
  {
    std::lock_guard<std::mutex> lk(_snap_waiters_mu);
    auto it = _snap_waiters.find(request_id);
    if (it != _snap_waiters.end()) {
      matched = true;
      for (const auto &e : entries)
        it->second->entries.push_back(e);
      if (final)
        it->second->done = true;
    }
  }
  if (final)
    _snap_waiters_cv.notify_all();
  // An UNSOLICITED snapshot (no pending request — a relay's request_id 0 push to a late joiner, see
  // send_snapshot_locked) is applied to the local shards as an initial-sync bootstrap, mirroring
  // the WS relay path, so a native client joining a populated room sees the peers already present.
  // Applied defensively: a relay snapshot carries its whole shard, including per-client read-only
  // ariadne ui.docs.* state the joiner already owns, which the local tree is EXPECTED to reject.
  // A shard that enforces interest takes from a snapshot only what it would take live (a no-op
  // for a shard that does not enforce).
  if (!matched && !entries.empty()) {
    std::vector<state_cluster_shard *> shards;
    {
      std::lock_guard<std::mutex> lk(_shards_mu);
      shards = _shards;
    }
    for (const auto &e : entries)
      for (auto *s : shards) {
        if (s == nullptr || !s->path_is_of_interest(e.path))
          continue;
        try {
          s->ingest_snapshot_entry(e);
        } catch (const std::exception &ex) {
          if (std::string(ex.what()).find("read-only") == std::string::npos)
            std::fprintf(stderr, "cvc: grpc snapshot ingest skipped path '%s': %s\n",
                         e.path.c_str(), ex.what());
        } catch (...) {
          std::fprintf(stderr, "cvc: grpc snapshot ingest skipped path '%s' (non-std)\n",
                       e.path.c_str());
        }
      }
  }
}

void state_transport_grpc::on_inbound_heartbeat(const std::string &node_id,
                                                const std::string & /*cluster_id*/) {
  auto now = std::chrono::steady_clock::now().time_since_epoch();
  _peers.note_seen(node_id, static_cast<std::uint64_t>(
                                std::chrono::duration_cast<std::chrono::nanoseconds>(now).count()));
}

bool state_transport_grpc::request_snapshot(const std::string &cluster_id,
                                            const std::string &path_prefix,
                                            snapshot_callback on_entries) {
  std::uint64_t req_id = _next_snap_req_id.fetch_add(1, std::memory_order_relaxed);
  auto waiter = std::make_shared<snap_waiter>();
  {
    std::lock_guard<std::mutex> lk(_snap_waiters_mu);
    _snap_waiters[req_id] = waiter;
  }

  pb::Frame frame;
  auto *req = frame.mutable_snapshot_request();
  req->set_cluster_id(cluster_id);
  req->set_path_prefix(path_prefix);
  req->set_request_id(req_id);

  // Send to first alive connection.
  std::vector<std::shared_ptr<connection>> conns;
  {
    std::lock_guard<std::mutex> lk(_conns_mu);
    conns = _conns;
  }
  std::size_t sent = 0;
  for (auto &c : conns) {
    if (!c || !c->alive.load() || !c->can_write())
      continue;
    if (c->write(frame)) {
      _sent_frames.fetch_add(1, std::memory_order_relaxed);
      ++sent;
      break; // only need one peer
    }
  }

  bool result = false;
  if (sent > 0) {
    std::unique_lock<std::mutex> lk(_snap_waiters_mu);
    _snap_waiters_cv.wait_for(lk, std::chrono::seconds(30), [&]() { return waiter->done; });
    if (waiter->done) {
      if (on_entries)
        on_entries(waiter->entries, true);
      result = true;
    }
  }

  {
    std::lock_guard<std::mutex> lk(_snap_waiters_mu);
    _snap_waiters.erase(req_id);
  }
  return result;
}

std::size_t state_transport_grpc::send_message_to(const std::string &node_id,
                                                  const state_message &m) {
  return send_message_impl(node_id, m, false);
}

std::size_t state_transport_grpc::send_message_to_holder(const std::string &node_id,
                                                         const state_message &m) {
  return send_message_impl(node_id, m, true);
}

std::size_t state_transport_grpc::send_message_impl(const std::string &node_id,
                                                    const state_message &m, bool holder_only) {
  if (node_id.empty())
    return 0;
  std::vector<std::shared_ptr<connection>> targets;
  {
    std::lock_guard<std::mutex> lk(_conns_mu);
    for (const auto &c : _conns) {
      if (!c || !c->alive.load() || !c->can_write())
        continue;
      // Holder only: the connection the inbound gate binds the id to, never another claiming it.
      if (holder_only && c->gate && c->gate->holder(node_id) != c.get())
        continue;
      const std::string *pid = c->peer_id();
      if (pid && *pid == node_id)
        targets.push_back(c);
    }
  }
  if (targets.empty())
    return 0;
  pb::Frame frame;
  encode_message(m, frame.mutable_message());
  std::size_t n = 0;
  for (auto &c : targets)
    if (c->write_at(frame, m.path, /*through_hold=*/true)) {
      _sent_frames.fetch_add(1, std::memory_order_relaxed);
      ++n;
    }
  return n;
}

std::size_t state_transport_grpc::push_snapshot_to(const std::string &node_id,
                                                   const std::vector<snapshot_entry> &entries) {
  return push_to(node_id, entries, false);
}

std::size_t
state_transport_grpc::push_snapshot_to_holder(const std::string &node_id,
                                              const std::vector<snapshot_entry> &entries) {
  return push_to(node_id, entries, true);
}

std::size_t state_transport_grpc::push_to(const std::string &node_id,
                                          const std::vector<snapshot_entry> &entries,
                                          bool holder_only) {
  if (entries.empty())
    return 0;
  std::vector<std::shared_ptr<connection>> targets;
  {
    std::lock_guard<std::mutex> lk(_conns_mu);
    for (const auto &c : _conns) {
      if (!c || !c->alive.load() || !c->can_write())
        continue;
      const std::string *pid = c->peer_id();
      if (!pid || *pid != node_id)
        continue;
      if (holder_only && c->gate && c->gate->holder(node_id) != c.get())
        continue; // claims the id without holding it
      targets.push_back(c);
    }
  }
  if (targets.empty())
    return 0;

  // The same frame shape as the admit snapshot, so the client applies it through the same
  // unsolicited-snapshot path. Not through the registry: the caller chose `entries` for this peer.
  // A scoped stream gets only what its read scope delivers, in a frame of its own.
  pb::Frame f;
  auto *rsp = f.mutable_snapshot_response();
  rsp->set_request_id(0);
  rsp->set_final(true);
  fill_snapshot_response(rsp, entries, /*view=*/nullptr);

  // A synchronous write per connection: a publish() on this thread afterwards lands behind it.
  std::size_t n = 0;
  for (auto &c : targets) {
    std::lock_guard<std::timed_mutex> wlk(c->write_mu);
    bool ok = false;
    if (std::shared_ptr<const state_delivery_filter> scope = c->read_scope()) {
      state_peer_registry::delivery_view only;
      only.scope = std::move(scope);
      pb::Frame g;
      auto *grsp = g.mutable_snapshot_response();
      grsp->set_request_id(0);
      grsp->set_final(true);
      ok = fill_snapshot_response(grsp, entries, &only) != 0 && c->write_locked(g);
    } else {
      ok = c->write_locked(f);
    }
    if (ok) {
      _sent_frames.fetch_add(1, std::memory_order_relaxed);
      ++n;
    }
  }
  return n;
}

void state_transport_grpc::heartbeat_loop() {
  while (_running.load()) {
    auto sleep_end = std::chrono::steady_clock::now() + _heartbeat_interval;
    while (_running.load() && std::chrono::steady_clock::now() < sleep_end)
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (!_running.load())
      break;

    pb::Frame frame;
    auto *hb = frame.mutable_heartbeat();
    hb->set_node_id(_node_id);
    hb->set_cluster_id(_cluster_id);
    hb->set_timestamp_ns(
        static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::system_clock::now().time_since_epoch())
                                       .count()));

    std::vector<std::shared_ptr<connection>> conns;
    {
      std::lock_guard<std::mutex> lk(_conns_mu);
      conns = _conns;
    }
    for (auto &c : conns) {
      // A busy stream skips this beat (the next one covers it) rather than hold up the others.
      if (!c || !c->alive.load() || !c->can_write())
        continue;
      if (c->try_write(frame))
        _sent_frames.fetch_add(1, std::memory_order_relaxed);
    }
  }
}

} // namespace cvc

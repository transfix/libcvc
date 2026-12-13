/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_STATE_TRANSPORT_H__
#define __CVC_STATE_TRANSPORT_H__

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cvc/core/namespace.h>
#include <cvc/state/pose_snapshot.h>
#include <cvc/state/relay_streams.h>
#include <cvc/state/state_call_gate.h>
#include <cvc/state/state_change_journal.h>
#include <cvc/state/state_inbound_gate.h>
#include <cvc/state/state_link_stats.h>
#include <cvc/state/state_message.h>
#include <cvc/state/state_peer_registry.h>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace cvc {

class state_device_signer;
class state_device_pins;

// What a connection presents to a relay's authenticator (state_transport::set_authenticator).
struct state_credential {
  std::string bearer;    // its bearer token: gRPC's authorization: Bearer, WS's cvc-token.<t>
  std::string transport; // "grpc" or "ws"
  std::string peer;      // its address, as the transport sees it
};
// The verdict on `credential`: the principal's id, or "" (and `why`) to refuse it.
using state_authenticator =
    std::function<std::string(const state_credential &credential, std::string &why)>;
// What the connection admitted as `principal`, which identified (Hello) as `node_id`, may read
// of the tree: a filter over the paths it is sent, or nullptr for all of them
// (state_transport::set_read_scope).
using state_read_scope = std::function<std::shared_ptr<const state_delivery_filter>(
    const std::string &principal, const std::string &node_id)>;

class state_cluster_shard;

// ----------------
// cvc::state_transport
// ----------------
// Purpose:
//   Abstract carrier between cluster shards. Concrete transports
//   (inproc, ipc, grpc) implement the same operations:
//     register_shard / unregister_shard
//     publish(mutation)
//     pump_shard(shard) -> drain that shard's local journal and
//                          publish the results
//     pump_all()        -> pump every registered shard
//     flush()           -> block until pending deliveries complete
//
//   Loop suppression is the receiving shard's responsibility: the
//   transport delivers every mutation to every peer shard sharing
//   the same cluster_id (excluding the originator); the shard's
//   replica seen-set drops duplicates.
//
//   Same-cluster routing only. Cross-cluster delegation is handled
//   above this layer by the authority map.
//
// Threading:
//   Implementations must be safe to call from multiple threads.
//
class state_transport {
public:
  struct publish_stats {
    std::size_t delivered = 0;  // peer shards that accepted (applied or duplicate)
    std::size_t duplicates = 0; // peer shards that reported duplicate
    std::size_t rejected = 0;   // peer shards that rejected (authority)
  };

  // Statistics returned by publish_message().
  struct publish_message_stats {
    std::size_t delivered = 0;  // local shards that admitted the message
    std::size_t duplicates = 0; // local shards that reported duplicate
    std::size_t peers = 0;      // remote peer streams the message was sent on
  };

  virtual ~state_transport() = default;

  // Register a shard so it can both publish and receive.
  virtual void register_shard(state_cluster_shard *shard) = 0;

  // Unregister; safe to call from the shard's destructor.
  virtual void unregister_shard(state_cluster_shard *shard) = 0;

  // Best-effort publish to other shards in the same cluster_id.
  virtual publish_stats publish(const state_mutation &m) = 0;

  // Best-effort publish of an out-of-band message. Default is a
  // no-op so transports that have not yet implemented the message
  // path remain compilable; concrete transports should override.
  // The same loop-suppression convention as publish() applies:
  // origin shards are skipped on local fan-out, and the receiving
  // shard's message bus dedups by (origin_node_id, message_id).
  virtual publish_message_stats publish_message(const state_message &m) {
    (void)m;
    return {};
  }

  // Convenience: drain the shard's local-origin journal entries and
  // publish each one. Returns the number of mutations published.
  virtual std::size_t pump_shard(state_cluster_shard &shard) = 0;

  // Pump every registered shard until none has pending local work
  // (one pass; caller may loop until 0 returned for full quiescence).
  virtual std::size_t pump_all() = 0;

  // Block until any in-flight asynchronous deliveries complete.
  // No-op for synchronous transports.
  virtual void flush() = 0;

  // Phase 5: per-peer subscription routing. Each concrete transport
  // consults this registry before fanning out a publish() or
  // publish_message() to a peer; if the peer is registered with a
  // non-empty subscription set and the path is not covered, the
  // delivery is filtered (counted via
  // state_peer_registry::note_delivery_filtered).
  // Peers not present in the registry receive everything
  // (back-compat default).
  state_peer_registry &peers() noexcept { return _peers; }
  const state_peer_registry &peers() const noexcept { return _peers; }

  // -------- Link quality (Ping/Pong probes, per-connection traffic) --------
  //
  // One report per live connection: bytes and frames both ways, and the round-trip time the
  // transport's Ping/Pong probe measures (state_link_stats). A relay sees one link per client; a
  // client sees its link to the relay; a server also sees its links to other servers. Transports
  // without connections report none (the default).
  virtual std::vector<state_link_report> link_reports() const { return {}; }

  // Close each live connection that has sent no frame for TIMEOUT, as a dropped link closes: a
  // relay's on-close retraction fires for a peer it accepted, and a client finds its link to the
  // relay gone (it reconnects). Both ends probe each other every ping_interval(), so only a peer
  // that went away without closing (a crash behind NAT, a suspended phone, a pulled cable) is
  // silent that long. Call it periodically, on a relay and a client alike. Returns how many it
  // closed (the WebSocket transport: how many it swept). Default: none (0).
  virtual std::size_t reap_idle(std::chrono::milliseconds timeout) {
    (void)timeout;
    return 0;
  }

  // How often each connection is pinged (default 2 s; 0 turns the probe off). The probe also keeps
  // a quiet-but-connected peer from looking idle to a reaper (reap_idle).
  void set_ping_interval(std::chrono::milliseconds interval) noexcept {
    _ping_interval_ms.store(interval.count(), std::memory_order_relaxed);
  }
  std::chrono::milliseconds ping_interval() const noexcept {
    return std::chrono::milliseconds(_ping_interval_ms.load(std::memory_order_relaxed));
  }

  // The device id this end's Hello carries (state_identity.h default_device_id; "" sends none),
  // which a relay reports as each link's remote_device_id. Set it before connecting.
  void set_device_id(std::string id) { _device_id = std::move(id); }
  const std::string &device_id() const noexcept { return _device_id; }

  // Device keys (state_device_key.h), which give the device id authority. A client with a SIGNER
  // answers a relay's Hello nonce with a DeviceProof. A relay with PINS (one store shared by its
  // transports) sends each connection it accepts a nonce, verifies the proof against the link's
  // device id and pins the key on first use; a link whose proof checked out reports
  // device_verified. Set both before connecting or starting.
  void set_device_signer(std::shared_ptr<const state_device_signer> signer) {
    _device_signer = std::move(signer);
  }
  void set_device_pins(std::shared_ptr<state_device_pins> pins) { _device_pins = std::move(pins); }
  // Proofs that checked out against a new or matching pin, and those refused: a bad signature,
  // another key for a pinned id, or a proof with no challenge to answer. Default: 0.
  virtual std::uint64_t total_devices_verified() const { return 0; }
  virtual std::uint64_t total_device_proofs_refused() const { return 0; }

  // -------- Chunk fetch (volume/geometry streaming) --------
  //
  // Callback-based chunk retrieval from remote peers. The
  // transport asks registered remote peers for the chunk; the
  // first peer that has it delivers the bytes to `on_chunk`.
  //
  // The default implementation is a no-op (returns false) so
  // existing transports continue to compile until they implement
  // the path. Concrete transports that support multi-host blob
  // transfer override this.
  //
  // `on_chunk(digest, bytes)` is called at most once; if no peer
  // has the chunk the call returns false.
  using chunk_callback =
      std::function<void(const std::string &digest, const std::vector<unsigned char> &bytes)>;

  virtual bool fetch_chunk(const std::string &digest, chunk_callback on_chunk) {
    (void)digest;
    (void)on_chunk;
    return false;
  }

  // Batch variant: fetch all chunks whose digests are in
  // `digests`. `on_chunk` is called once per successfully
  // fetched chunk. Returns the number of chunks fetched.
  virtual std::size_t fetch_chunks(const std::vector<std::string> &digests,
                                   chunk_callback on_chunk) {
    std::size_t n = 0;
    for (const auto &d : digests)
      if (fetch_chunk(d, on_chunk))
        ++n;
    return n;
  }

  // -------- Initial-sync snapshot protocol --------
  //
  // A snapshot entry represents one node's state.
  struct snapshot_entry {
    std::string path;
    std::string string_value;
    std::string comment;
    bool hidden = false;
    bool read_only = false;
    std::map<std::string, std::string> properties; // state::properties()
    std::string type_name;
    std::string origin_node_id;
    std::uint64_t sequence = 0;
    // data() payload (Phase 10, PR4): the node's data() encoded exactly as the live set_data path
    // (codec-encoded, offloaded to a blob_ref when large). Empty data_type_name = the node has no
    // replicable data(). Lets a late joiner reconstruct data(), not just value() + metadata.
    std::string data_type_name;
    state_payload data_payload;
  };

  // Callback invoked with batches of snapshot entries. `final` is
  // true on the last invocation.
  using snapshot_callback =
      std::function<void(const std::vector<snapshot_entry> &entries, bool final)>;

  // Request a snapshot of the remote peer's state tree rooted at
  // `path_prefix` (empty = whole tree). The entries are delivered
  // asynchronously via `on_entries`.
  //
  // Default returns false (not supported).
  virtual bool request_snapshot(const std::string &cluster_id, const std::string &path_prefix,
                                snapshot_callback on_entries) {
    (void)cluster_id;
    (void)path_prefix;
    (void)on_entries;
    return false;
  }

  // Targeted push: write `entries` as ONE unsolicited, final snapshot frame (request_id 0) to
  // every live connection whose peer identified (Hello) as `node_id`, bypassing the peer
  // registry -- the caller already decided what this peer gets. Clients apply an unsolicited
  // snapshot like a reply. A relay uses it to backfill or refresh exactly the leaves a delivery
  // filter withholds from the live stream. Returns the number of connections written; 0 (before
  // encoding anything) when no connection has that id.
  //
  // Called on the same thread as publish(), so per-connection FIFO orders a push ahead of the
  // publishes that follow it. Default: not supported (returns 0).
  virtual std::size_t push_snapshot_to(const std::string &node_id,
                                       const std::vector<snapshot_entry> &entries) {
    (void)node_id;
    (void)entries;
    return 0;
  }
  // The same push for what only that peer may read (a relay's direct messages): on a transport
  // that holds its connections to an inbound gate (set_inbound_gate), only the connection holding
  // `node_id` there is written, never a second connection that claims the same id. Default: a
  // transport with no gate, where push_snapshot_to is that already.
  virtual std::size_t push_snapshot_to_holder(const std::string &node_id,
                                              const std::vector<snapshot_entry> &entries) {
    return push_snapshot_to(node_id, entries);
  }

  // Conference avatar poses (pose_snapshot.h). A relay writes `snap` to every live connection
  // identified as `node_id`, as one frame; it is link-level, like media: never journaled, relayed
  // or bridged. Returns the connections written. A client gets each one it receives through
  // set_on_pose_snapshot's callback, on the transport's reader thread (or the browser's event
  // loop), so the callback must be thread-safe. Defaults: not supported.
  virtual std::size_t push_pose_snapshot_to(const std::string &node_id, const pose_snapshot &snap) {
    (void)node_id;
    (void)snap;
    return 0;
  }
  using pose_snapshot_fn = std::function<void(const pose_snapshot &)>;
  virtual void set_on_pose_snapshot(pose_snapshot_fn fn) { (void)fn; }
  // Write the out-of-band message M to every live connection whose peer identified (Hello) as
  // `node_id`, bypassing the peer registry, and nowhere else: never to local shards, never across
  // the bridge, and also while the admission hold still has the connection (a message is not tree
  // state, so it cannot get ahead of the bootstrap). A relay uses it to answer one client (the fast
  // lane's signaling, cvc/net/fast_lane_rtc.h). Returns the number of connections written.
  // Default: not supported (returns 0).
  //
  // A message whose ttl_hops is 0 is never forwarded: a relay delivers it to its own shards only,
  // so a client can address the relay alone (state_message's "0 means do not forward").
  virtual std::size_t send_message_to(const std::string &node_id, const state_message &m) {
    (void)node_id;
    (void)m;
    return 0;
  }
  // The same message for what only that peer may read (a relay's reply to one client's call,
  // room_calls.h): on a transport that holds its connections to an inbound gate, only the
  // connection holding `node_id` there is written, never a second one that claims the id, as
  // push_snapshot_to_holder. Default: send_message_to.
  virtual std::size_t send_message_to_holder(const std::string &node_id, const state_message &m) {
    return send_message_to(node_id, m);
  }

  // Admission hold (a relay; off, 0, by default). With `max_hold` > 0, a connection the relay
  // ACCEPTS gets its Hello at once but no bootstrap (backfill or admit snapshot) and no live
  // traffic until release_admissions() finds it ready. It is ready once its peer has identified
  // (Hello) and this transport's registry has a delivery rule for it, or once the hold has lasted
  // `max_hold`. It is then bootstrapped in one step under its write lock: the admit snapshot
  // filtered by that rule, then the live stream. A relay whose area of interest installs a
  // participant's filter only after its join arrives (which follows the Hello) holds admissions,
  // so a late joiner's first view is already the filtered one. Setting 0 releases every held
  // connection at the next release_admissions(). Default: not supported (ignored).
  virtual void set_admission_hold(std::chrono::milliseconds max_hold) { (void)max_hold; }
  // Bootstrap every held connection that is ready (see set_admission_hold). Returns the number
  // released. A relay that holds admissions calls it every room step: room_aoi_relay::step does,
  // between installing filters and the pose pushes, and relay_room_step does after it. Same thread
  // as publish(). Default: 0.
  virtual std::size_t release_admissions() { return 0; }

  // Connection-bound identity (a relay; none by default). Each connection this transport ACCEPTS
  // after the call is held to `gate` (see state_inbound_gate): it speaks only as the node id of its
  // Hello, while it holds that id, every mutation, message and media frame it sends must name that
  // id as its origin, and gate->admit() decides each mutation and message. What fails is dropped:
  // not applied, not forwarded, not bridged, and counted by total_inbound_rejected(). Give a
  // relay's transports the same gate. nullptr stops gating new connections. Default: not supported
  // (ignored).
  virtual void set_inbound_gate(std::shared_ptr<state_inbound_gate> gate) { (void)gate; }
  // Frames the inbound gate dropped (cumulative). Default: 0.
  virtual std::uint64_t total_inbound_rejected() const { return 0; }

  // -------- Who a peer is (an authenticate hook, ARIADNE_SCRIPTING_HOSTS.md §6.5.4) --------
  //
  // With an authenticator, a relay asks it about each connection it accepts, before admitting it,
  // instead of checking the room token: on the connection's own thread, which it may block (the
  // relay waits for its Python's verdict, within --auth-timeout). The verdict is the principal's
  // id; an empty one refuses the connection with `why`, before it is sent anything, as a wrong
  // room token is (gRPC UNAUTHENTICATED, a refused WebSocket upgrade). The connection's node id is
  // then bound with that principal (state_inbound_gate::bind). Set before start(); nullptr turns
  // it off. Default: not supported (ignored).
  virtual void set_authenticator(state_authenticator authenticator) { (void)authenticator; }
  // Close every connection admitted as `principal`; the number closed. Default: 0.
  virtual std::size_t disconnect_principal(const std::string &principal) {
    (void)principal;
    return 0;
  }
  // Close the connection this relay accepted that link_reports() numbers NUMBER (a kick,
  // client_registry.h); whether there was one. Default: false.
  virtual bool disconnect_connection(std::uint64_t number) {
    (void)number;
    return false;
  }

  // -------- What a peer may read (a read_scope hook, ARIADNE_SCRIPTING_HOSTS.md §6.5.6) --------
  //
  // With a read scope, each connection this relay ACCEPTS as a principal (set_authenticator) is
  // sent only the tree paths its scope delivers: the live stream, its bootstrap (backfill and admit
  // snapshot), snapshot replies, the broadcasts, targeted pushes (push_snapshot_to*) and messages
  // (publish_message's fan-out, send_message_to*), from this transport or bridged to it. Until its
  // Hello it has no node id to scope by, so it is sent no tree state, and it is held for its
  // bootstrap as the admission hold holds a connection; at its Hello, on its own thread, its scope
  // becomes `scope(principal, node_id)`. Link-level frames are not tree state and are not scoped:
  // Hello, pings, media and pose snapshots. Set before start(); nullptr turns it off for the
  // connections accepted after it. Default: not supported (ignored).
  virtual void set_read_scope(state_read_scope scope) { (void)scope; }
  // Ask the read scope again for each live connection of `principal` and swap in its answer. Each
  // is sent, under its write lock, a delete of each subtree of the tree it could read and no longer
  // can (a node above a path it can still read stays), then one snapshot frame of what it can
  // newly read. Same thread as publish(). Returns the connections it refreshed. Default: 0.
  virtual std::size_t refresh_read_scope(const std::string &principal) {
    (void)principal;
    return 0;
  }
  // -------- Call connections (state_call_gate.h, docs/roadmap/ARIADNE_CALLS.md §2, CR1) --------
  //
  // With a call gate, a connection this relay ACCEPTS whose bearer is a call token
  // (kCallBearerPrefix) is a call connection, admitted by the gate in its three steps
  // (state_call_gate.h) instead of by the room token or the authenticator, which never see it.
  // Every other connection it accepts reads nothing of the call rooms. Set before start();
  // nullptr (the default) takes no call connection, and the transport behaves as without one.
  // Default: not supported (ignored).
  virtual void set_call_gate(std::shared_ptr<state_call_gate> gate) { (void)gate; }
  // On a client: why the relay it dialed last ended a connection, as the relay said it (a WebSocket
  // upgrade's HTTP 401 body, a close frame's reason, a gRPC status message: a call connection's
  // "expired", "full" or "refused"), or "" when it gave none. Default: "".
  virtual std::string refusal() const { return std::string(); }

  // What a peer whose read scope goes from `before` to `after` (nullptr: every path) must be told
  // about `tree`, one shard's snapshot: the roots of the subtrees it could read and no longer can,
  // leaving out a node with something below it that `after` delivers (`retract`, sorted), and the
  // entries `after` delivers and `before` did not (`grant`, in tree order).
  static void read_scope_change(const std::vector<snapshot_entry> &tree,
                                const state_delivery_filter *before,
                                const state_delivery_filter *after,
                                std::vector<std::string> &retract,
                                std::vector<snapshot_entry> &grant);
  // The delete that retracts `path` from one peer (refresh_read_scope), in `shard`'s cluster. Its
  // origin is the shard's node id + "#scope", which writes nothing else, and its sequence and HLC
  // are the shard clock's time, so it never matches a journal entry in the peer's seen-set, nor an
  // earlier retraction, even after the relay restarts.
  static state_mutation read_scope_retraction(state_cluster_shard &shard, const std::string &path);
  // Whether a read scope (nullptr: every path) delivers the mutation `m`: its path, or, for a
  // delete or reset of a subtree, a path below it that the scope may deliver.
  static bool read_scope_delivers(const state_delivery_filter *scope,
                                  const state_mutation &m) noexcept;

  // -------- Deletes a peer missed --------
  //
  // A delete replicates live like any write (state_sync_adapter, Deletes). A peer that was not
  // connected for it still holds the subtree, and a snapshot only says what IS there, so a relay
  // repeats the deletes it remembers (its shards' tombstones) to a peer it admits without a
  // backfill: `missed_deletes` picks those whose subtree is still gone from `tree`, the snapshot
  // it was just sent (a subtree made again since is in it, and must stay; what the peer still
  // holds below it of the old one stays too, as the relay cannot tell what that is). Oldest
  // first. A peer that already applied one has it in its seen-set: a repeat keeps its origin and
  // sequence. Tombstones last ten minutes by default (state_sync_adapter::set_tombstone_limits),
  // which bounds the absence this repairs.
  static std::vector<state_mutation> missed_deletes(const std::vector<state_mutation> &tombstones,
                                                    const std::vector<snapshot_entry> &tree);
  // The delete that takes `path` from a peer that holds it after it left `shard`'s tree, when the
  // peer never got the live one (a WS relay's broadcast_snapshot). Its origin is the shard's node
  // id + "#sync", which writes nothing else, and its sequence the shard clock's time, so it never
  // matches a journal entry in the peer's seen-set. Untimed (hlc_time 0): it reports what the tree
  // no longer has, which is not a new delete, so it leaves the peer no tombstone.
  static state_mutation tree_removal(state_cluster_shard &shard, const std::string &path);

  // -------- Relay byte streams (docs/roadmap/RELAY_STREAMS.md, X8a) --------
  //
  // A relay: the stream frames the connections it ACCEPTS send go to `streams` (relay_streams.h),
  // with the pid each connection holds, and the frames the table queues for one of them go out
  // through that connection's own writer. Give every transport of a relay the same table, so a
  // stream may cross between them. Without one (the default), an open is answered `refused`.
  // nullptr stops carrying streams. Default: not supported (ignored).
  virtual void set_stream_relay(std::shared_ptr<relay_streams> streams) { (void)streams; }
  // A client: queue F to be sent on each connection it dialed (a client has one, to its relay),
  // behind its earlier stream frames, by that connection's writer; the caller does not wait for
  // the socket. Returns the connections it was queued on. Default: not supported (0).
  virtual std::size_t send_stream_frame(relay_stream_frame f) {
    (void)f;
    return 0;
  }
  // A client gets each stream frame its relay sends through this callback, on the transport's
  // reader thread (or the browser's event loop): it must be thread-safe, and should not block, as
  // the connection's other frames wait behind it. Set it before connecting. Default: ignored.
  using stream_frame_fn = std::function<void(relay_stream_frame &&frame)>;
  virtual void set_on_stream_frame(stream_frame_fn fn) { (void)fn; }

  // -------- Transport bridge (wasm interop) --------
  //
  // Link this transport to a sibling of a DIFFERENT backend — e.g. a gRPC transport and a
  // WebSocket transport running in ONE relay over the same shards. A mutation/message RECEIVED
  // from a connection is, after the normal same-transport relay, also handed to the bridged peer,
  // which fans it out to ITS connections. That is how a browser (WebSocket) client and a native
  // (gRPC) client end up in one room: each backend only knows its own connections, and the bridge
  // carries frames across the two connection sets.
  //
  // The forward uses the peer's publish()/publish_message() (concrete transports call
  // bridge()->publish(m) from on_inbound_*). Those do NOT re-enter on_inbound, so no relay loop
  // forms; and because origin_node_id is preserved, the receiving shard's dedup makes the redundant
  // apply a no-op. Null (the default) = not bridged — a leaf client applies locally and never
  // forwards.
  void set_bridge(state_transport *peer) noexcept { _bridge = peer; }
  state_transport *bridge() const noexcept { return _bridge; }

protected:
  state_peer_registry _peers;
  state_transport *_bridge = nullptr;
  std::atomic<std::int64_t> _ping_interval_ms{2000};
  std::string _device_id;
  std::shared_ptr<const state_device_signer> _device_signer;
  std::shared_ptr<state_device_pins> _device_pins;
};

} // namespace cvc

#endif // __CVC_STATE_TRANSPORT_H__

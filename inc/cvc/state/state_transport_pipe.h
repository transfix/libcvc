/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// state_transport_pipe.h — the state transport over one private pipe between two processes: the
// Ariadne shell and one of its sandbox processes (docs/roadmap/ARIADNE_SHELL_SH17.md 4.5, 4.10;
// SH17b). Built only with protobuf (src/cvc/CMakeLists.txt's CVC_SANDBOX_PROCESSES): a build
// without it has no sandbox processes.
//
// The wire is the gRPC and WebSocket transports' protobuf Frame (proto/state_transport.proto), in
// the sandbox's framing: a 4-byte little-endian length, then the Frame's bytes, at most 4 MiB. The
// transport does not own the pipe. Its owner hands it the bytes its reader thread reads (feed) and
// gives it a function that queues framed bytes for the pipe's writer (write_fn). On the shell's
// side that is SandboxProcess's reader and send queue; in ari-sandbox, its read loop and a direct
// write.
//
// The frames it takes, and nothing else:
//   - Hello, once, first: the peer's node id and cluster id, and a sandbox process's own fields
//     (SandboxHello). Nothing else is taken before it, and a second one closes the pipe;
//   - Ping, answered at once with a Pong, and Pong (set_on_pong);
//   - Mutation, Message, SnapshotRequest and SnapshotResponse, ChunkRequest and ChunkResponse: the
//     state traffic, for the one shard registered with it;
//   - a Message whose path begins with kControlPrefix ("@sandbox.") is the link's own control
//     (close, the tests' hooks, replies), handed to set_on_control's handler, never to the shard.
// Any other kind (Heartbeat, MediaFrame, DeviceProof, PoseSnapshot, or one this build does not
// know), a body that is not a Frame, or a length past 4 MiB closes the pipe: close_fn is called
// once with why ("a frame the pipe does not take (heartbeat)"), and nothing more is taken.
//
// One end, the shell's, holds the other to what it may write:
//   - set_inbound_gate: the peer speaks as the node id of its Hello. Every Mutation and Message it
//     sends must name that id as its origin, and the gate's admit() decides each one. What fails is
//     dropped and counted (total_inbound_rejected), and handed to set_on_refused's handler;
//   - set_read_scope: the peer is sent only the tree paths its scope delivers (the live stream,
//     snapshots, messages), the scope asked for at its Hello;
//   - set_hold_inbound: what the gate admits waits in a queue instead of being applied on the
//     reader's thread. The owner applies it on its own thread (take_inbound), at its own pace.
//     Past the backlog limit the pipe closes.
//
// Threading: feed() is called from one thread at a time (a reader); everything else from any
// thread. The handlers run on the thread that called feed(), with no lock of the transport's held.
#ifndef __CVC_STATE_TRANSPORT_PIPE_H__
#define __CVC_STATE_TRANSPORT_PIPE_H__

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cvc/core/namespace.h>
#include <cvc/state/state_transport.h>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace cvc {

// A Hello on the pipe: the link's identity, and a sandbox process's own fields when `sandbox`.
struct state_pipe_hello {
  std::string node_id;
  std::string cluster_id;
  bool sandbox = false; // the fields below were sent (proto SandboxHello)
  std::uint32_t protocol = 0;
  std::string build_id;
  std::vector<std::string> capabilities;
  std::string app;
  std::int64_t pid_base = 0;
  std::int64_t warm_pid = 0;
};

// One frame of the pipe, decoded, for a test or a fuzz harness to make and read frames with no
// protobuf of its own. `kind` is the Frame's oneof field number (proto/state_transport.proto): 1
// Hello, 2 Mutation, 3 Message, 4 ChunkRequest, 5 ChunkResponse, 6 SnapshotRequest, 7
// SnapshotResponse, 10 Ping, 11 Pong; another number makes an empty frame of that kind (8
// Heartbeat, 9 MediaFrame, 12 DeviceProof, 13 PoseSnapshot), and 0 a Frame with no kind.
struct state_pipe_frame {
  int kind = 0;
  state_pipe_hello hello;
  state_mutation mutation;
  state_message message;
  std::string digest;           // chunks
  std::uint64_t request_id = 0; // chunks, snapshots
  bool found = false;           // a chunk response
  std::vector<unsigned char> data;
  std::string cluster_id, path_prefix; // a snapshot request
  bool final = false;                  // a snapshot response
  std::vector<state_transport::snapshot_entry> entries;
  std::uint64_t seq = 0; // ping, pong
  std::int64_t sent_ns = 0;
};
// The frame's body (a protobuf Frame), unframed.
std::string encode_state_pipe_frame(const state_pipe_frame &f);
// The frame a body holds; false, with `why`, for a body that is not a Frame.
bool decode_state_pipe_frame(std::string_view body, state_pipe_frame &out, std::string *why);
// The name of a Frame kind ("hello", "heartbeat", ...; "none" for 0, "kind N" for one unknown).
std::string state_pipe_frame_kind_name(int kind);

class state_transport_pipe final : public state_transport {
public:
  static constexpr std::size_t kFrameMax = std::size_t{4} << 20; // ARIADNE_SHELL_SH17.md 4.10
  static constexpr const char *kControlPrefix = "@sandbox.";

  // Queues one framed frame for the pipe's writer: false once the pipe is closing (dropped).
  // Called from each thread that sends, maybe at once: each frame must go out whole.
  using write_fn = std::function<bool(std::string framed)>;
  // The pipe must close, and why. Called once, from the thread that found it.
  using close_fn = std::function<void(const std::string &why)>;

  state_transport_pipe(std::string node_id, std::string cluster_id, write_fn write,
                       close_fn close = nullptr);
  ~state_transport_pipe() override;

  state_transport_pipe(const state_transport_pipe &) = delete;
  state_transport_pipe &operator=(const state_transport_pipe &) = delete;

  const std::string &node_id() const noexcept { return _node_id; }
  const std::string &cluster_id() const noexcept { return _cluster_id; }

  // ── The bytes ──
  // What the pipe's reader got, in any pieces: each whole frame is taken off and handled, in order.
  // False once the pipe is closed (by a frame of this call or before).
  bool feed(const char *data, std::size_t n);
  // One frame's body, unframed (a test's, or a harness's). False once the pipe is closed.
  bool feed_frame(std::string_view body);
  bool closed() const;
  std::string close_reason() const;
  // Closes it from this end: nothing more is taken or sent, and close_fn is called (once).
  void close(const std::string &why);

  // ── The link ──
  bool send_hello(const state_pipe_hello &h);
  // The peer's Hello: false (and `why`) closes the pipe.
  using hello_fn = std::function<bool(const state_pipe_hello &h, std::string &why)>;
  void set_on_hello(hello_fn fn);
  bool have_peer_hello() const;
  state_pipe_hello peer_hello() const;
  bool send_ping(std::uint64_t seq);
  // A Pong: its seq, and the round trip on this end's steady clock.
  using pong_fn = std::function<void(std::uint64_t seq, std::int64_t round_trip_ns)>;
  void set_on_pong(pong_fn fn);

  // ── Control (Message frames on kControlPrefix paths) ──
  // `kind` is the path after the prefix. False (and `why`) closes the pipe; with no handler, any
  // control message closes it.
  using control_fn =
      std::function<bool(const std::string &kind, const state_message &m, std::string &why)>;
  void set_on_control(control_fn fn);
  bool send_control(const std::string &kind, std::vector<unsigned char> bytes,
                    const std::string &content_type = "application/cbor");

  // ── The shell's end: what the peer may write ──
  // Hold what the gate admits, up to `backlog_max` mutations (0: apply on the reader's thread, the
  // default). One more past the limit closes the pipe ("it wrote N changes the shell had not
  // applied yet").
  void set_hold_inbound(std::size_t backlog_max);
  // Up to `max` held mutations (0: all), oldest first.
  std::vector<state_mutation> take_inbound(std::size_t max = 0);
  std::size_t inbound_backlog() const;
  // A mutation or message the peer sent that was refused: by its origin, by the gate, or with no
  // shard to take it. Runs on the reader's thread.
  using refused_fn = std::function<void(const state_mutation *m, const state_message *msg,
                                        const std::string &why)>;
  void set_on_refused(refused_fn fn);
  // What a SnapshotRequest from the peer is answered with (the read scope still applies). Default:
  // the registered shard's snapshot under the request's prefix.
  using snapshot_source = std::function<std::vector<snapshot_entry>(const std::string &prefix)>;
  void set_snapshot_source(snapshot_source fn);
  // What a ChunkRequest from the peer is answered from before the registered shard's blob store:
  // true, with the chunk's bytes, when the source holds `digest` (ARIADNE_SHELL_SH17.md 4.6: the
  // buffers a sandbox process and the shell offer each other, sandbox_buffers.h). Runs on the
  // reader's thread, with no lock of the transport's held.
  using chunk_source =
      std::function<bool(const std::string &digest, std::vector<unsigned char> &out)>;
  void set_chunk_source(chunk_source fn);

  // ── Counters ──
  std::uint64_t frames_in() const noexcept { return _frames_in.load(); }
  std::uint64_t frames_out() const noexcept { return _frames_out.load(); }
  std::uint64_t bytes_in() const noexcept { return _bytes_in.load(); }
  std::uint64_t bytes_out() const noexcept { return _bytes_out.load(); }
  // Frames this end could not send: larger than kFrameMax, or the pipe was closing.
  std::uint64_t frames_unsent() const noexcept { return _frames_unsent.load(); }

  // ── state_transport ──
  // One shard: a second one replaces the first.
  void register_shard(state_cluster_shard *shard) override;
  void unregister_shard(state_cluster_shard *shard) override;
  publish_stats publish(const state_mutation &m) override;
  publish_message_stats publish_message(const state_message &m) override;
  std::size_t pump_shard(state_cluster_shard &shard) override;
  std::size_t pump_all() override;
  void flush() override {}
  // Waits up to 5 s for the peer's answer: call it only from a thread that is not the one that
  // feeds this end.
  bool fetch_chunk(const std::string &digest, chunk_callback on_chunk) override;
  bool request_snapshot(const std::string &cluster_id, const std::string &path_prefix,
                        snapshot_callback on_entries) override;
  // The peer, when `node_id` is its Hello's (or empty): one unsolicited, final snapshot frame.
  std::size_t push_snapshot_to(const std::string &node_id,
                               const std::vector<snapshot_entry> &entries) override;
  std::size_t send_message_to(const std::string &node_id, const state_message &m) override;
  void set_inbound_gate(std::shared_ptr<state_inbound_gate> gate) override;
  std::uint64_t total_inbound_rejected() const override { return _inbound_rejected.load(); }
  void set_read_scope(state_read_scope scope) override;
  std::vector<state_link_report> link_reports() const override;

private:
  struct impl;
  bool handle(std::string_view body);
  bool write_frame(const std::string &body);
  bool deliverable(const state_mutation &m) const;
  bool deliverable_path(const std::string &path) const;

  const std::string _node_id;
  const std::string _cluster_id;
  std::unique_ptr<impl> _m;

  std::atomic<std::uint64_t> _frames_in{0}, _frames_out{0}, _bytes_in{0}, _bytes_out{0};
  std::atomic<std::uint64_t> _frames_unsent{0}, _inbound_rejected{0};
};

} // namespace cvc

#endif // __CVC_STATE_TRANSPORT_PIPE_H__

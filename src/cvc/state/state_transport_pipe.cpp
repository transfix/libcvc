/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The state transport over one private pipe (docs/roadmap/ARIADNE_SHELL_SH17.md 4.10; SH17b): see
// inc/cvc/state/state_transport_pipe.h. The Frame codec below matches state_transport_ws.cpp's and
// state_transport_grpc.cpp's byte for byte, so the same frames could cross any of the three.

#include "proto/state_transport.pb.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_inbound_gate.h>
#include <cvc/state/state_link_stats.h>
#include <cvc/state/state_peer_registry.h>
#include <cvc/state/state_transport_pipe.h>
#include <deque>
#include <map>
#include <utility>

namespace cvc {

namespace {

namespace pb = ::cvc::transport::v1;

std::int64_t steady_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::int64_t wall_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

// ── The Frame codec (as state_transport_ws.cpp's) ──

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

void encode_entry(const state_transport::snapshot_entry &e, pb::SnapshotEntry *pe) {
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
  if (!e.data_type_name.empty()) {
    pe->set_data_type_name(e.data_type_name);
    set_pb_payload(pe->mutable_data_payload(), e.data_payload);
  }
}

state_transport::snapshot_entry decode_entry(const pb::SnapshotEntry &pe) {
  state_transport::snapshot_entry e;
  e.path = pe.path();
  e.string_value = pe.string_value();
  e.comment = pe.comment();
  e.hidden = pe.hidden();
  e.read_only = pe.read_only();
  for (const auto &p : pe.properties())
    e.properties[p.first] = p.second;
  e.type_name = pe.type_name();
  e.origin_node_id = pe.origin_node_id();
  e.sequence = pe.sequence();
  e.data_type_name = pe.data_type_name();
  if (pe.has_data_payload())
    read_pb_payload(pe.data_payload(), e.data_payload);
  return e;
}

void encode_hello(const state_pipe_hello &h, pb::Hello *out) {
  out->set_node_id(h.node_id);
  out->set_cluster_id(h.cluster_id);
  if (!h.sandbox)
    return;
  pb::SandboxHello *s = out->mutable_sandbox();
  s->set_protocol(h.protocol);
  s->set_build_id(h.build_id);
  for (const std::string &c : h.capabilities)
    s->add_capabilities(c);
  s->set_app(h.app);
  s->set_pid_base(h.pid_base);
  s->set_warm_pid(h.warm_pid);
}

state_pipe_hello decode_hello(const pb::Hello &in) {
  state_pipe_hello h;
  h.node_id = in.node_id();
  h.cluster_id = in.cluster_id();
  if (in.has_sandbox()) {
    const pb::SandboxHello &s = in.sandbox();
    h.sandbox = true;
    h.protocol = s.protocol();
    h.build_id = s.build_id();
    h.capabilities.assign(s.capabilities().begin(), s.capabilities().end());
    h.app = s.app();
    h.pid_base = s.pid_base();
    h.warm_pid = s.warm_pid();
  }
  return h;
}

// The frame kinds the pipe takes (4.10); every other one closes it.
bool listed(int kind) {
  switch (kind) {
  case pb::Frame::kHello:
  case pb::Frame::kMutation:
  case pb::Frame::kMessage:
  case pb::Frame::kChunkRequest:
  case pb::Frame::kChunkResponse:
  case pb::Frame::kSnapshotRequest:
  case pb::Frame::kSnapshotResponse:
  case pb::Frame::kPing:
  case pb::Frame::kPong:
    return true;
  default:
    return false;
  }
}

bool control_path(const std::string &path) {
  return path.rfind(state_transport_pipe::kControlPrefix, 0) == 0;
}

std::string framed(const std::string &body) {
  const auto n = static_cast<std::uint32_t>(body.size());
  std::string out;
  out.reserve(4 + body.size());
  for (int i = 0; i < 4; ++i)
    out.push_back(static_cast<char>((n >> (8 * i)) & 0xffu));
  out += body;
  return out;
}

// A snapshot answer of entries, as frames of at most about 1 MiB each (an entry is never split; one
// past kFrameMax alone cannot be sent and is left out).
constexpr std::size_t kSnapshotFrameBytes = std::size_t{1} << 20;

} // namespace

// ── The public codec ──

std::string state_pipe_frame_kind_name(int kind) {
  switch (kind) {
  case 0:
    return "none";
  case pb::Frame::kHello:
    return "hello";
  case pb::Frame::kMutation:
    return "mutation";
  case pb::Frame::kMessage:
    return "message";
  case pb::Frame::kChunkRequest:
    return "chunk request";
  case pb::Frame::kChunkResponse:
    return "chunk response";
  case pb::Frame::kSnapshotRequest:
    return "snapshot request";
  case pb::Frame::kSnapshotResponse:
    return "snapshot response";
  case pb::Frame::kHeartbeat:
    return "heartbeat";
  case pb::Frame::kMedia:
    return "media";
  case pb::Frame::kPing:
    return "ping";
  case pb::Frame::kPong:
    return "pong";
  case pb::Frame::kDeviceProof:
    return "device proof";
  case pb::Frame::kPoseSnapshot:
    return "pose snapshot";
  default:
    return "kind " + std::to_string(kind);
  }
}

std::string encode_state_pipe_frame(const state_pipe_frame &f) {
  pb::Frame frame;
  switch (f.kind) {
  case 0:
    break;
  case pb::Frame::kHello:
    encode_hello(f.hello, frame.mutable_hello());
    break;
  case pb::Frame::kMutation:
    encode_mutation(f.mutation, frame.mutable_mutation());
    break;
  case pb::Frame::kMessage:
    encode_message(f.message, frame.mutable_message());
    break;
  case pb::Frame::kChunkRequest: {
    pb::ChunkRequest *r = frame.mutable_chunk_request();
    r->set_digest(f.digest);
    r->set_request_id(f.request_id);
    break;
  }
  case pb::Frame::kChunkResponse: {
    pb::ChunkResponse *r = frame.mutable_chunk_response();
    r->set_digest(f.digest);
    r->set_request_id(f.request_id);
    r->set_found(f.found);
    r->set_data(std::string(f.data.begin(), f.data.end()));
    break;
  }
  case pb::Frame::kSnapshotRequest: {
    pb::SnapshotRequest *r = frame.mutable_snapshot_request();
    r->set_cluster_id(f.cluster_id);
    r->set_path_prefix(f.path_prefix);
    r->set_request_id(f.request_id);
    break;
  }
  case pb::Frame::kSnapshotResponse: {
    pb::SnapshotResponse *r = frame.mutable_snapshot_response();
    r->set_request_id(f.request_id);
    r->set_final(f.final);
    for (const auto &e : f.entries)
      encode_entry(e, r->add_entries());
    break;
  }
  case pb::Frame::kHeartbeat:
    frame.mutable_heartbeat();
    break;
  case pb::Frame::kMedia:
    frame.mutable_media();
    break;
  case pb::Frame::kPing: {
    pb::Ping *p = frame.mutable_ping();
    p->set_seq(f.seq);
    p->set_sent_ns(f.sent_ns);
    break;
  }
  case pb::Frame::kPong: {
    pb::Pong *p = frame.mutable_pong();
    p->set_seq(f.seq);
    p->set_sent_ns(f.sent_ns);
    break;
  }
  case pb::Frame::kDeviceProof:
    frame.mutable_device_proof();
    break;
  case pb::Frame::kPoseSnapshot:
    frame.mutable_pose_snapshot();
    break;
  default: {
    // A kind this build does not know: an empty submessage under that field number.
    std::string body;
    const auto tag = static_cast<std::uint32_t>(f.kind) << 3 | 2u;
    for (std::uint32_t v = tag;; v >>= 7) {
      if (v < 0x80) {
        body.push_back(static_cast<char>(v));
        break;
      }
      body.push_back(static_cast<char>((v & 0x7fu) | 0x80u));
    }
    body.push_back('\0');
    return body;
  }
  }
  return frame.SerializeAsString();
}

bool decode_state_pipe_frame(std::string_view body, state_pipe_frame &out, std::string *why) {
  pb::Frame frame;
  if (body.size() > static_cast<std::size_t>(INT32_MAX) ||
      !frame.ParseFromArray(body.data(), static_cast<int>(body.size()))) {
    if (why)
      *why = "a frame that is not a Frame";
    return false;
  }
  out = state_pipe_frame{};
  out.kind = static_cast<int>(frame.kind_case());
  switch (frame.kind_case()) {
  case pb::Frame::kHello:
    out.hello = decode_hello(frame.hello());
    break;
  case pb::Frame::kMutation:
    out.mutation = decode_mutation(frame.mutation());
    break;
  case pb::Frame::kMessage:
    out.message = decode_message(frame.message());
    break;
  case pb::Frame::kChunkRequest:
    out.digest = frame.chunk_request().digest();
    out.request_id = frame.chunk_request().request_id();
    break;
  case pb::Frame::kChunkResponse: {
    const pb::ChunkResponse &r = frame.chunk_response();
    out.digest = r.digest();
    out.request_id = r.request_id();
    out.found = r.found();
    out.data.assign(r.data().begin(), r.data().end());
    break;
  }
  case pb::Frame::kSnapshotRequest:
    out.cluster_id = frame.snapshot_request().cluster_id();
    out.path_prefix = frame.snapshot_request().path_prefix();
    out.request_id = frame.snapshot_request().request_id();
    break;
  case pb::Frame::kSnapshotResponse: {
    const pb::SnapshotResponse &r = frame.snapshot_response();
    out.request_id = r.request_id();
    out.final = r.final();
    out.entries.reserve(static_cast<std::size_t>(r.entries_size()));
    for (const pb::SnapshotEntry &e : r.entries())
      out.entries.push_back(decode_entry(e));
    break;
  }
  case pb::Frame::kPing:
    out.seq = frame.ping().seq();
    out.sent_ns = frame.ping().sent_ns();
    break;
  case pb::Frame::kPong:
    out.seq = frame.pong().seq();
    out.sent_ns = frame.pong().sent_ns();
    break;
  default:
    break;
  }
  return true;
}

// ── The transport ──

struct state_transport_pipe::impl {
  write_fn write;
  close_fn on_close;

  std::string buf; // the reader's: what has come but is not a whole frame yet

  mutable std::mutex mu;
  bool closed = false;
  std::string why;
  bool peer_hello = false;
  state_pipe_hello hello;
  hello_fn on_hello;
  pong_fn on_pong;
  control_fn on_control;
  refused_fn on_refused;
  snapshot_source snap_source;
  chunk_source chunk_src;
  state_cluster_shard *shard = nullptr;
  std::shared_ptr<state_inbound_gate> gate;
  bool bound = false; // the peer holds its node id at the gate
  state_read_scope scope_fn;
  std::shared_ptr<const state_delivery_filter> scope; // the peer's, once its Hello came
  std::size_t hold_max = 0;
  std::deque<state_mutation> held;
  std::uint64_t next_request = 0;
  std::map<std::uint64_t, snapshot_callback> snapshots;
  struct chunk_wait {
    bool done = false, found = false;
    std::vector<unsigned char> data;
  };
  std::map<std::uint64_t, std::shared_ptr<chunk_wait>> chunks;
  std::condition_variable chunk_cv;

  state_link_stats stats;
  std::chrono::steady_clock::time_point opened = std::chrono::steady_clock::now();
  std::atomic<std::int64_t> last_rx_ns{0};
};

state_transport_pipe::state_transport_pipe(std::string node_id, std::string cluster_id,
                                           write_fn write, close_fn close)
    : _node_id(std::move(node_id)), _cluster_id(std::move(cluster_id)),
      _m(std::make_unique<impl>()) {
  _m->write = std::move(write);
  _m->on_close = std::move(close);
  _m->last_rx_ns = steady_ns();
}

state_transport_pipe::~state_transport_pipe() {
  std::lock_guard<std::mutex> l(_m->mu);
  if (_m->gate && _m->bound)
    _m->gate->release(_m->hello.node_id, this);
}

bool state_transport_pipe::closed() const {
  std::lock_guard<std::mutex> l(_m->mu);
  return _m->closed;
}

std::string state_transport_pipe::close_reason() const {
  std::lock_guard<std::mutex> l(_m->mu);
  return _m->why;
}

void state_transport_pipe::close(const std::string &why) {
  close_fn fn;
  {
    std::lock_guard<std::mutex> l(_m->mu);
    if (_m->closed)
      return;
    _m->closed = true;
    _m->why = why;
    fn = _m->on_close;
    for (auto &[id, w] : _m->chunks)
      w->done = true;
  }
  _m->chunk_cv.notify_all();
  if (fn)
    fn(why);
}

bool state_transport_pipe::write_frame(const std::string &body) {
  if (body.size() > kFrameMax) {
    _frames_unsent.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  write_fn w;
  {
    std::lock_guard<std::mutex> l(_m->mu);
    if (_m->closed) {
      _frames_unsent.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    w = _m->write;
  }
  std::string f = framed(body);
  const std::size_t n = f.size();
  if (!w || !w(std::move(f))) {
    _frames_unsent.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  _frames_out.fetch_add(1, std::memory_order_relaxed);
  _bytes_out.fetch_add(n, std::memory_order_relaxed);
  _m->stats.note_tx(n);
  return true;
}

bool state_transport_pipe::feed(const char *data, std::size_t n) {
  if (closed())
    return false;
  _bytes_in.fetch_add(n, std::memory_order_relaxed);
  _m->buf.append(data, n);
  std::size_t at = 0;
  bool ok = true;
  while (ok && _m->buf.size() - at >= 4) {
    std::uint32_t len = 0;
    for (int i = 0; i < 4; ++i)
      len |= static_cast<std::uint32_t>(static_cast<unsigned char>(_m->buf[at + i])) << (8 * i);
    if (len > kFrameMax) { // refused from its length alone, before the rest arrives
      close("a frame larger than 4 MiB (" + std::to_string(len) + " bytes)");
      ok = false;
      break;
    }
    if (_m->buf.size() - at - 4 < len)
      break;
    ok = handle(std::string_view(_m->buf).substr(at + 4, len));
    at += 4 + len;
  }
  if (ok)
    _m->buf.erase(0, at);
  else
    _m->buf.clear();
  return ok && !closed();
}

bool state_transport_pipe::feed_frame(std::string_view body) {
  if (closed())
    return false;
  if (body.size() > kFrameMax) {
    close("a frame larger than 4 MiB (" + std::to_string(body.size()) + " bytes)");
    return false;
  }
  _bytes_in.fetch_add(body.size() + 4, std::memory_order_relaxed);
  return handle(body) && !closed();
}

bool state_transport_pipe::deliverable_path(const std::string &path) const {
  std::lock_guard<std::mutex> l(_m->mu);
  if (!_m->scope_fn)
    return true;
  if (!_m->peer_hello)
    return false; // no node id to scope by yet: no tree state
  return !_m->scope || _m->scope->deliver(path);
}

bool state_transport_pipe::deliverable(const state_mutation &m) const {
  std::lock_guard<std::mutex> l(_m->mu);
  if (!_m->scope_fn)
    return true;
  if (!_m->peer_hello)
    return false;
  return state_transport::read_scope_delivers(_m->scope.get(), m);
}

bool state_transport_pipe::handle(std::string_view body) {
  _frames_in.fetch_add(1, std::memory_order_relaxed);
  _m->stats.note_rx(body.size() + 4);
  _m->last_rx_ns = steady_ns();
  state_pipe_frame f;
  std::string why;
  if (!decode_state_pipe_frame(body, f, &why)) {
    close(why);
    return false;
  }
  if (!listed(f.kind)) {
    close("a frame the pipe does not take (" + state_pipe_frame_kind_name(f.kind) + ")");
    return false;
  }
  bool have_hello = false;
  {
    std::lock_guard<std::mutex> l(_m->mu);
    have_hello = _m->peer_hello;
  }
  if (f.kind == pb::Frame::kHello) {
    if (have_hello) {
      close("a second Hello");
      return false;
    }
    hello_fn fn;
    {
      std::lock_guard<std::mutex> l(_m->mu);
      fn = _m->on_hello;
    }
    if (fn && !fn(f.hello, why)) {
      close(why.empty() ? std::string("a Hello the pipe refuses") : why);
      return false;
    }
    state_read_scope scope_fn;
    std::shared_ptr<state_inbound_gate> gate;
    {
      std::lock_guard<std::mutex> l(_m->mu);
      _m->peer_hello = true;
      _m->hello = f.hello;
      scope_fn = _m->scope_fn;
      gate = _m->gate;
    }
    // The peer's own id at the gate (refused when it names this end's: then it never speaks), and
    // what it may read, asked for at its Hello.
    const bool bound = gate && !f.hello.node_id.empty() && f.hello.node_id != _node_id &&
                       gate->bind(f.hello.node_id, this, &_m->last_rx_ns);
    std::shared_ptr<const state_delivery_filter> scope;
    if (scope_fn)
      scope = scope_fn(std::string(), f.hello.node_id);
    std::lock_guard<std::mutex> l(_m->mu);
    _m->bound = bound;
    _m->scope = std::move(scope);
    return true;
  }
  if (!have_hello) {
    close("a frame before its Hello (" + state_pipe_frame_kind_name(f.kind) + ")");
    return false;
  }

  switch (f.kind) {
  case pb::Frame::kPing: {
    pb::Frame frame;
    pb::Pong *p = frame.mutable_pong();
    p->set_seq(f.seq);
    p->set_sent_ns(f.sent_ns);
    p->set_wall_ns(wall_ns());
    write_frame(frame.SerializeAsString());
    return true;
  }
  case pb::Frame::kPong: {
    const std::int64_t rtt = steady_ns() - f.sent_ns;
    _m->stats.note_rtt(rtt);
    pong_fn fn;
    {
      std::lock_guard<std::mutex> l(_m->mu);
      fn = _m->on_pong;
    }
    if (fn)
      fn(f.seq, rtt);
    return true;
  }
  case pb::Frame::kMessage: {
    if (control_path(f.message.path)) {
      control_fn fn;
      {
        std::lock_guard<std::mutex> l(_m->mu);
        fn = _m->on_control;
      }
      const std::string kind = f.message.path.substr(std::string(kControlPrefix).size());
      if (!fn) {
        close("a control message the pipe does not take (" + kind + ")");
        return false;
      }
      if (!fn(kind, f.message, why)) {
        close(why.empty() ? "a control message the pipe does not take (" + kind + ")" : why);
        return false;
      }
      return true;
    }
    std::shared_ptr<state_inbound_gate> gate;
    state_cluster_shard *shard = nullptr;
    refused_fn refused;
    std::string peer;
    bool bound = false;
    {
      std::lock_guard<std::mutex> l(_m->mu);
      gate = _m->gate;
      shard = _m->shard;
      refused = _m->on_refused;
      peer = _m->hello.node_id;
      bound = _m->bound;
    }
    if (gate && (!bound || f.message.origin_node_id != peer || !gate->admit(peer, f.message))) {
      _inbound_rejected.fetch_add(1, std::memory_order_relaxed);
      if (refused)
        refused(nullptr, &f.message, "refused by the gate");
      return true;
    }
    if (!shard) {
      if (refused)
        refused(nullptr, &f.message, "no shard takes it");
      return true;
    }
    shard->ingest_remote_message(f.message);
    return true;
  }
  case pb::Frame::kMutation: {
    std::shared_ptr<state_inbound_gate> gate;
    state_cluster_shard *shard = nullptr;
    refused_fn refused;
    std::string peer;
    bool bound = false;
    std::size_t hold_max = 0;
    {
      std::lock_guard<std::mutex> l(_m->mu);
      gate = _m->gate;
      shard = _m->shard;
      refused = _m->on_refused;
      peer = _m->hello.node_id;
      bound = _m->bound;
      hold_max = _m->hold_max;
    }
    if (gate && (!bound || f.mutation.origin_node_id != peer || !gate->admit(peer, f.mutation))) {
      _inbound_rejected.fetch_add(1, std::memory_order_relaxed);
      if (refused)
        refused(&f.mutation, nullptr,
                !bound || f.mutation.origin_node_id != peer ? "it names another origin"
                                                            : "refused by the gate");
      return true;
    }
    if (!shard) {
      if (refused)
        refused(&f.mutation, nullptr, "no shard takes it");
      return true;
    }
    if (hold_max > 0) {
      std::size_t n = 0;
      {
        std::lock_guard<std::mutex> l(_m->mu);
        n = _m->held.size();
        if (n < _m->hold_max)
          _m->held.push_back(std::move(f.mutation));
      }
      if (n >= hold_max) {
        close("more than " + std::to_string(hold_max) + " changes the shell had not applied yet");
        return false;
      }
      return true;
    }
    shard->ingest_remote(f.mutation);
    return true;
  }
  case pb::Frame::kSnapshotRequest: {
    snapshot_source src;
    state_cluster_shard *shard = nullptr;
    {
      std::lock_guard<std::mutex> l(_m->mu);
      src = _m->snap_source;
      shard = _m->shard;
    }
    std::vector<snapshot_entry> entries;
    if (src)
      entries = src(f.path_prefix);
    else if (shard && (f.cluster_id.empty() || f.cluster_id == shard->cluster_id()))
      entries = shard->snapshot(f.path_prefix);
    pb::Frame frame;
    pb::SnapshotResponse *rsp = frame.mutable_snapshot_response();
    rsp->set_request_id(f.request_id);
    for (const snapshot_entry &e : entries) {
      if (!deliverable_path(e.path))
        continue;
      pb::SnapshotEntry one;
      encode_entry(e, &one);
      if (one.ByteSizeLong() + 64 > kFrameMax) {
        _frames_unsent.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      if (rsp->entries_size() > 0 &&
          frame.ByteSizeLong() + one.ByteSizeLong() > kSnapshotFrameBytes) {
        write_frame(frame.SerializeAsString());
        rsp->clear_entries();
      }
      *rsp->add_entries() = std::move(one);
    }
    rsp->set_final(true);
    write_frame(frame.SerializeAsString());
    return true;
  }
  case pb::Frame::kSnapshotResponse: {
    snapshot_callback cb;
    state_cluster_shard *shard = nullptr;
    std::shared_ptr<state_inbound_gate> gate;
    {
      std::lock_guard<std::mutex> l(_m->mu);
      if (f.request_id != 0) {
        const auto it = _m->snapshots.find(f.request_id);
        if (it != _m->snapshots.end()) {
          cb = it->second;
          if (f.final)
            _m->snapshots.erase(it);
        }
      }
      shard = _m->shard;
      gate = _m->gate;
    }
    if (cb) {
      cb(f.entries, f.final);
      return true;
    }
    // One this end did not ask for: a push. A gated end (the shell's) never takes one from the
    // peer it holds; the other end applies it as a bootstrap.
    if (gate || f.request_id != 0 || !shard) {
      if (gate)
        _inbound_rejected.fetch_add(1, std::memory_order_relaxed);
      return true;
    }
    for (const snapshot_entry &e : f.entries)
      shard->ingest_snapshot_entry(e);
    return true;
  }
  case pb::Frame::kChunkRequest: {
    state_cluster_shard *shard = nullptr;
    chunk_source source;
    {
      std::lock_guard<std::mutex> l(_m->mu);
      shard = _m->shard;
      source = _m->chunk_src;
    }
    pb::Frame frame;
    pb::ChunkResponse *rsp = frame.mutable_chunk_response();
    rsp->set_digest(f.digest);
    rsp->set_request_id(f.request_id);
    std::vector<unsigned char> bytes;
    state_blob_store *store = shard ? shard->blob_store() : nullptr;
    const bool have = !f.digest.empty() && ((source && source(f.digest, bytes)) ||
                                            (store && store->get(f.digest, bytes)));
    if (have && bytes.size() + 256 <= kFrameMax) {
      rsp->set_found(true);
      rsp->set_data(std::string(bytes.begin(), bytes.end()));
    }
    write_frame(frame.SerializeAsString());
    return true;
  }
  case pb::Frame::kChunkResponse: {
    {
      std::lock_guard<std::mutex> l(_m->mu);
      const auto it = _m->chunks.find(f.request_id);
      if (it == _m->chunks.end())
        return true; // not asked for, or given up on
      it->second->done = true;
      it->second->found = f.found;
      it->second->data = std::move(f.data);
    }
    _m->chunk_cv.notify_all();
    return true;
  }
  default:
    break;
  }
  return true;
}

bool state_transport_pipe::send_hello(const state_pipe_hello &h) {
  pb::Frame frame;
  encode_hello(h, frame.mutable_hello());
  return write_frame(frame.SerializeAsString());
}

void state_transport_pipe::set_on_hello(hello_fn fn) {
  std::lock_guard<std::mutex> l(_m->mu);
  _m->on_hello = std::move(fn);
}

bool state_transport_pipe::have_peer_hello() const {
  std::lock_guard<std::mutex> l(_m->mu);
  return _m->peer_hello;
}

state_pipe_hello state_transport_pipe::peer_hello() const {
  std::lock_guard<std::mutex> l(_m->mu);
  return _m->hello;
}

bool state_transport_pipe::send_ping(std::uint64_t seq) {
  pb::Frame frame;
  pb::Ping *p = frame.mutable_ping();
  p->set_seq(seq);
  p->set_sent_ns(steady_ns());
  (void)_m->stats.next_ping_seq();
  return write_frame(frame.SerializeAsString());
}

void state_transport_pipe::set_on_pong(pong_fn fn) {
  std::lock_guard<std::mutex> l(_m->mu);
  _m->on_pong = std::move(fn);
}

void state_transport_pipe::set_on_control(control_fn fn) {
  std::lock_guard<std::mutex> l(_m->mu);
  _m->on_control = std::move(fn);
}

bool state_transport_pipe::send_control(const std::string &kind, std::vector<unsigned char> bytes,
                                        const std::string &content_type) {
  state_message m;
  m.cluster_id = _cluster_id;
  m.origin_node_id = _node_id;
  m.path = kControlPrefix + kind;
  m.ttl_hops = 0; // the link's own: never forwarded
  m.content_type = content_type;
  m.bytes = std::move(bytes);
  pb::Frame frame;
  encode_message(m, frame.mutable_message());
  return write_frame(frame.SerializeAsString());
}

void state_transport_pipe::set_hold_inbound(std::size_t backlog_max) {
  std::lock_guard<std::mutex> l(_m->mu);
  _m->hold_max = backlog_max;
}

std::vector<state_mutation> state_transport_pipe::take_inbound(std::size_t max) {
  std::lock_guard<std::mutex> l(_m->mu);
  const std::size_t n = max == 0 ? _m->held.size() : std::min(max, _m->held.size());
  std::vector<state_mutation> out;
  out.reserve(n);
  for (std::size_t i = 0; i < n; ++i) {
    out.push_back(std::move(_m->held.front()));
    _m->held.pop_front();
  }
  return out;
}

std::size_t state_transport_pipe::inbound_backlog() const {
  std::lock_guard<std::mutex> l(_m->mu);
  return _m->held.size();
}

void state_transport_pipe::set_on_refused(refused_fn fn) {
  std::lock_guard<std::mutex> l(_m->mu);
  _m->on_refused = std::move(fn);
}

void state_transport_pipe::set_snapshot_source(snapshot_source fn) {
  std::lock_guard<std::mutex> l(_m->mu);
  _m->snap_source = std::move(fn);
}

void state_transport_pipe::set_chunk_source(chunk_source fn) {
  std::lock_guard<std::mutex> l(_m->mu);
  _m->chunk_src = std::move(fn);
}

void state_transport_pipe::register_shard(state_cluster_shard *shard) {
  std::lock_guard<std::mutex> l(_m->mu);
  _m->shard = shard;
}

void state_transport_pipe::unregister_shard(state_cluster_shard *shard) {
  std::lock_guard<std::mutex> l(_m->mu);
  if (_m->shard == shard)
    _m->shard = nullptr;
}

state_transport::publish_stats state_transport_pipe::publish(const state_mutation &m) {
  publish_stats s;
  if (!deliverable(m))
    return s;
  pb::Frame frame;
  encode_mutation(m, frame.mutable_mutation());
  if (write_frame(frame.SerializeAsString()))
    s.delivered = 1;
  return s;
}

state_transport::publish_message_stats
state_transport_pipe::publish_message(const state_message &m) {
  publish_message_stats s;
  if (control_path(m.path) || !deliverable_path(m.path))
    return s; // control goes by send_control alone
  pb::Frame frame;
  encode_message(m, frame.mutable_message());
  if (write_frame(frame.SerializeAsString()))
    s.peers = 1;
  return s;
}

std::size_t state_transport_pipe::pump_shard(state_cluster_shard &shard) {
  std::size_t n = 0;
  for (const state_mutation &m : shard.drain_local()) {
    publish(m);
    ++n;
  }
  return n;
}

std::size_t state_transport_pipe::pump_all() {
  state_cluster_shard *shard = nullptr;
  {
    std::lock_guard<std::mutex> l(_m->mu);
    shard = _m->shard;
  }
  return shard ? pump_shard(*shard) : 0;
}

bool state_transport_pipe::fetch_chunk(const std::string &digest, chunk_callback on_chunk) {
  if (digest.empty())
    return false;
  state_cluster_shard *shard = nullptr;
  std::uint64_t id = 0;
  auto wait = std::make_shared<impl::chunk_wait>();
  {
    std::lock_guard<std::mutex> l(_m->mu);
    if (_m->closed || !_m->peer_hello)
      return false;
    shard = _m->shard;
    id = ++_m->next_request;
    _m->chunks[id] = wait;
  }
  if (state_blob_store *store = shard ? shard->blob_store() : nullptr) {
    std::vector<unsigned char> bytes;
    if (store->get(digest, bytes)) {
      std::lock_guard<std::mutex> l(_m->mu);
      _m->chunks.erase(id);
      if (on_chunk)
        on_chunk(digest, bytes);
      return true;
    }
  }
  pb::Frame frame;
  frame.mutable_chunk_request()->set_digest(digest);
  frame.mutable_chunk_request()->set_request_id(id);
  bool found = false;
  std::vector<unsigned char> data;
  if (write_frame(frame.SerializeAsString())) {
    std::unique_lock<std::mutex> l(_m->mu);
    _m->chunk_cv.wait_for(l, std::chrono::seconds(5), [&] { return wait->done; });
    found = wait->done && wait->found;
    data = std::move(wait->data);
  }
  {
    std::lock_guard<std::mutex> l(_m->mu);
    _m->chunks.erase(id);
  }
  if (found && on_chunk)
    on_chunk(digest, data);
  return found;
}

bool state_transport_pipe::request_snapshot(const std::string &cluster_id,
                                            const std::string &path_prefix,
                                            snapshot_callback on_entries) {
  std::uint64_t id = 0;
  {
    std::lock_guard<std::mutex> l(_m->mu);
    if (_m->closed)
      return false;
    id = ++_m->next_request;
    _m->snapshots[id] = std::move(on_entries);
  }
  pb::Frame frame;
  pb::SnapshotRequest *r = frame.mutable_snapshot_request();
  r->set_cluster_id(cluster_id);
  r->set_path_prefix(path_prefix);
  r->set_request_id(id);
  if (write_frame(frame.SerializeAsString()))
    return true;
  std::lock_guard<std::mutex> l(_m->mu);
  _m->snapshots.erase(id);
  return false;
}

std::size_t state_transport_pipe::push_snapshot_to(const std::string &node_id,
                                                   const std::vector<snapshot_entry> &entries) {
  {
    std::lock_guard<std::mutex> l(_m->mu);
    if (!node_id.empty() && (!_m->peer_hello || node_id != _m->hello.node_id))
      return 0;
  }
  pb::Frame frame;
  pb::SnapshotResponse *rsp = frame.mutable_snapshot_response();
  rsp->set_request_id(0);
  bool ok = true;
  for (const snapshot_entry &e : entries) {
    if (!deliverable_path(e.path))
      continue;
    pb::SnapshotEntry one;
    encode_entry(e, &one);
    if (one.ByteSizeLong() + 64 > kFrameMax) {
      _frames_unsent.fetch_add(1, std::memory_order_relaxed);
      continue;
    }
    if (rsp->entries_size() > 0 &&
        frame.ByteSizeLong() + one.ByteSizeLong() > kSnapshotFrameBytes) {
      ok = write_frame(frame.SerializeAsString()) && ok;
      rsp->clear_entries();
    }
    *rsp->add_entries() = std::move(one);
  }
  rsp->set_final(true);
  ok = write_frame(frame.SerializeAsString()) && ok;
  return ok ? 1 : 0;
}

std::size_t state_transport_pipe::send_message_to(const std::string &node_id,
                                                  const state_message &m) {
  {
    std::lock_guard<std::mutex> l(_m->mu);
    if (!node_id.empty() && (!_m->peer_hello || node_id != _m->hello.node_id))
      return 0;
  }
  return publish_message(m).peers;
}

void state_transport_pipe::set_inbound_gate(std::shared_ptr<state_inbound_gate> gate) {
  std::shared_ptr<state_inbound_gate> old;
  std::string peer;
  bool had_hello = false, was_bound = false;
  {
    std::lock_guard<std::mutex> l(_m->mu);
    old = std::move(_m->gate);
    _m->gate = gate;
    had_hello = _m->peer_hello;
    was_bound = _m->bound;
    peer = _m->hello.node_id;
    _m->bound = false;
  }
  if (old && was_bound)
    old->release(peer, this);
  // Set once the peer's Hello has come (the shell installs it as the mount opens): its id is bound
  // now, as it would have been at its Hello.
  const bool bound = had_hello && gate && !peer.empty() && peer != _node_id &&
                     gate->bind(peer, this, &_m->last_rx_ns);
  std::lock_guard<std::mutex> l(_m->mu);
  if (_m->gate == gate)
    _m->bound = bound;
}

void state_transport_pipe::set_read_scope(state_read_scope scope) {
  std::string peer;
  bool had_hello = false;
  {
    std::lock_guard<std::mutex> l(_m->mu);
    _m->scope_fn = scope;
    _m->scope.reset();
    had_hello = _m->peer_hello;
    peer = _m->hello.node_id;
  }
  // Set after the peer's Hello: its scope is asked for now.
  if (!had_hello || !scope)
    return;
  std::shared_ptr<const state_delivery_filter> f = scope(std::string(), peer);
  std::lock_guard<std::mutex> l(_m->mu);
  _m->scope = std::move(f); // null: every path, as at a Hello
}

std::vector<state_link_report> state_transport_pipe::link_reports() const {
  state_link_report r;
  r.transport = "pipe";
  {
    std::lock_guard<std::mutex> l(_m->mu);
    if (_m->closed)
      return {};
    r.remote_node_id = _m->hello.node_id;
    r.accepted = _m->gate != nullptr;
    r.holds_id = !_m->gate || _m->bound;
  }
  const auto now = std::chrono::steady_clock::now();
  r.age_s = std::chrono::duration<double>(now - _m->opened).count();
  r.idle_s = static_cast<double>(steady_ns() - _m->last_rx_ns.load()) * 1e-9;
  r.stats = _m->stats.read();
  return {r};
}

} // namespace cvc

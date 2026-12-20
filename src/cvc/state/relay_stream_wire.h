/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::relay_stream_frame <-> its wire StreamOpen / StreamCredit / StreamData / StreamClose
// (proto/state_transport.proto). Private to the transports, which carry the Frame envelope. The
// data bytes are moved, not copied, both ways.

#ifndef __CVC_STATE_RELAY_STREAM_WIRE_H__
#define __CVC_STATE_RELAY_STREAM_WIRE_H__

#include "proto/state_transport.pb.h"

#include <cvc/state/relay_streams.h>
#include <utility>

namespace cvc {
namespace relay_stream_wire {

namespace pb = ::cvc::transport::v1;

inline pb::StreamCloseCode encode_code(relay_stream_code c) {
  switch (c) {
  case relay_stream_code::done:
    return pb::STREAM_CLOSE_DONE;
  case relay_stream_code::refused:
    return pb::STREAM_CLOSE_REFUSED;
  case relay_stream_code::flow:
    return pb::STREAM_CLOSE_FLOW;
  case relay_stream_code::gone:
    return pb::STREAM_CLOSE_GONE;
  case relay_stream_code::limit:
    return pb::STREAM_CLOSE_LIMIT;
  case relay_stream_code::error:
    return pb::STREAM_CLOSE_ERROR;
  case relay_stream_code::none:
    break;
  }
  return pb::STREAM_CLOSE_UNSPECIFIED;
}

inline relay_stream_code decode_code(int c) {
  switch (c) {
  case pb::STREAM_CLOSE_DONE:
    return relay_stream_code::done;
  case pb::STREAM_CLOSE_REFUSED:
    return relay_stream_code::refused;
  case pb::STREAM_CLOSE_FLOW:
    return relay_stream_code::flow;
  case pb::STREAM_CLOSE_GONE:
    return relay_stream_code::gone;
  case pb::STREAM_CLOSE_LIMIT:
    return relay_stream_code::limit;
  case pb::STREAM_CLOSE_ERROR:
    return relay_stream_code::error;
  default:
    return relay_stream_code::none;
  }
}

// Whether IN is a stream frame.
inline bool is_stream(const pb::Frame &in) {
  switch (in.kind_case()) {
  case pb::Frame::kStreamOpen:
  case pb::Frame::kStreamCredit:
  case pb::Frame::kStreamData:
  case pb::Frame::kStreamClose:
    return true;
  default:
    return false;
  }
}

// IN's stream frame into OUT (its strings moved out of IN). False when IN is not one.
inline bool decode(pb::Frame &in, relay_stream_frame &out) {
  switch (in.kind_case()) {
  case pb::Frame::kStreamOpen: {
    pb::StreamOpen *o = in.mutable_stream_open();
    out.type = relay_stream_frame::kind::open;
    out.stream_id = std::move(*o->mutable_stream_id());
    out.room = std::move(*o->mutable_room());
    out.to_pid = std::move(*o->mutable_to_pid());
    out.from_pid = std::move(*o->mutable_from_pid());
    out.meta = std::move(*o->mutable_meta());
    out.max_chunk = o->max_chunk();
    return true;
  }
  case pb::Frame::kStreamCredit: {
    pb::StreamCredit *c = in.mutable_stream_credit();
    out.type = relay_stream_frame::kind::credit;
    out.stream_id = std::move(*c->mutable_stream_id());
    out.credit = c->bytes();
    out.handshake = std::move(*c->mutable_handshake());
    return true;
  }
  case pb::Frame::kStreamData: {
    pb::StreamData *d = in.mutable_stream_data();
    out.type = relay_stream_frame::kind::data;
    out.stream_id = std::move(*d->mutable_stream_id());
    out.seq = d->seq();
    out.bytes = std::move(*d->mutable_bytes());
    return true;
  }
  case pb::Frame::kStreamClose: {
    pb::StreamClose *c = in.mutable_stream_close();
    out.type = relay_stream_frame::kind::close;
    out.stream_id = std::move(*c->mutable_stream_id());
    out.code = decode_code(c->code());
    out.reason = std::move(*c->mutable_reason());
    out.by_relay = c->by_relay();
    return true;
  }
  default:
    return false;
  }
}

// IN (its strings moved) as OUT's stream frame.
inline void encode(relay_stream_frame &&in, pb::Frame &out) {
  switch (in.type) {
  case relay_stream_frame::kind::open: {
    pb::StreamOpen *o = out.mutable_stream_open();
    o->set_stream_id(std::move(in.stream_id));
    o->set_room(std::move(in.room));
    o->set_to_pid(std::move(in.to_pid));
    if (!in.from_pid.empty())
      o->set_from_pid(std::move(in.from_pid));
    if (!in.meta.empty())
      o->set_meta(std::move(in.meta));
    o->set_max_chunk(in.max_chunk);
    break;
  }
  case relay_stream_frame::kind::credit: {
    pb::StreamCredit *c = out.mutable_stream_credit();
    c->set_stream_id(std::move(in.stream_id));
    c->set_bytes(in.credit);
    if (!in.handshake.empty())
      c->set_handshake(std::move(in.handshake));
    break;
  }
  case relay_stream_frame::kind::data: {
    pb::StreamData *d = out.mutable_stream_data();
    d->set_stream_id(std::move(in.stream_id));
    d->set_seq(in.seq);
    d->set_bytes(std::move(in.bytes));
    break;
  }
  case relay_stream_frame::kind::close: {
    pb::StreamClose *c = out.mutable_stream_close();
    c->set_stream_id(std::move(in.stream_id));
    c->set_code(encode_code(in.code));
    if (!in.reason.empty())
      c->set_reason(std::move(in.reason));
    if (in.by_relay)
      c->set_by_relay(true);
    break;
  }
  }
}

} // namespace relay_stream_wire
} // namespace cvc

#endif // __CVC_STATE_RELAY_STREAM_WIRE_H__

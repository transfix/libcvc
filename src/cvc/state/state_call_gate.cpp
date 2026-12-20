/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <cstring>
#include <cvc/state/state_call_gate.h>
#include <cvc/state/state_peer_registry.h> // state_delivery_filter, state_prefix_filter
#include <utility>

namespace cvc {

namespace {

constexpr const char *kCallRoomsAt = "conf.rooms.call-";

// What a relay's other connections read: INNER's paths outside the call rooms.
class call_rooms_hidden final : public state_delivery_filter {
public:
  explicit call_rooms_hidden(std::shared_ptr<const state_delivery_filter> inner)
      : _inner(std::move(inner)) {}
  bool deliver(const std::string &path) const noexcept override {
    return !state_is_call_room_path(path) && (!_inner || _inner->deliver(path));
  }
  bool delivers_below(const std::string &path) const noexcept override {
    return !state_is_call_room_path(path) && (!_inner || _inner->delivers_below(path));
  }

private:
  std::shared_ptr<const state_delivery_filter> _inner;
};

} // namespace

bool state_is_call_room_path(const std::string &path) noexcept {
  const std::size_t n = std::strlen(kCallRoomsAt);
  // conf.rooms.call- and at least one character of the call's id.
  return path.size() > n && path.compare(0, n, kCallRoomsAt) == 0 && path[n] != '.';
}

std::shared_ptr<const state_delivery_filter> state_call_room_scope(const std::string &room) {
  return std::make_shared<state_prefix_filter>(std::vector<std::string>{"conf.rooms." + room});
}

std::shared_ptr<const state_delivery_filter>
state_call_rooms_hidden(std::shared_ptr<const state_delivery_filter> inner) {
  return std::make_shared<call_rooms_hidden>(std::move(inner));
}

bool state_call_media_allowed(const state_call_member &m, const std::string &stream_id) noexcept {
  return stream_id == "mic" || (stream_id == "camera" && m.video);
}

bool state_call_meter::take(std::size_t bytes, double kbps, std::int64_t now_ns) noexcept {
  if (!(kbps > 0.0))
    return true;
  const double cap = kbps * 1000.0 / 8.0; // one second's bytes
  if (_tokens < 0.0) {
    _tokens = cap;
  } else if (now_ns > _last_ns) {
    _tokens = (std::min)(cap, _tokens + static_cast<double>(now_ns - _last_ns) * 1e-9 * cap);
  }
  _last_ns = now_ns;
  if (static_cast<double>(bytes) > _tokens) {
    ++_dropped;
    return false;
  }
  _tokens -= static_cast<double>(bytes);
  return true;
}

} // namespace cvc

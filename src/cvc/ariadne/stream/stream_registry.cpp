/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <cvc/ariadne/stream/stream_registry.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h> // SEPARATOR: a scope under another
#include <memory>
#include <mutex>

namespace cvc {
namespace ariadne {
namespace stream {

namespace {

// An app's registry, held in its slot: it goes with the app, so a later app (even one made at the
// same address) starts with none of its tokens.
struct registry_slot {
  static constexpr const char *app_slot = "cvc.ariadne.stream-registry";
  std::mutex m;
  std::unique_ptr<stream_registry> registry;
};

} // namespace

stream_registry &stream_registry::for_app(app &ctx) {
  registry_slot &s = ctx.slot<registry_slot>();
  std::lock_guard<std::mutex> lk(s.m);
  if (!s.registry)
    s.registry.reset(new stream_registry());
  return *s.registry;
}

bool stream_registry::install(const std::string &token, stream_channel *ch) {
  std::lock_guard<std::mutex> lk(mu_);
  auto it = by_token_.find(token);
  if (it != by_token_.end())
    return false; // first-writer-wins
  by_token_.emplace(token, live{ch, ++installs_});
  return true;
}

void stream_registry::uninstall(const std::string &token, stream_channel *ch) {
  std::lock_guard<std::mutex> lk(mu_);
  auto it = by_token_.find(token);
  if (it != by_token_.end() && it->second.channel == ch)
    by_token_.erase(it);
}

stream_channel *stream_registry::lookup(const std::string &token) const {
  std::lock_guard<std::mutex> lk(mu_);
  auto it = by_token_.find(token);
  return it == by_token_.end() ? nullptr : it->second.channel;
}

stream_registry::live stream_registry::find(const std::string &token) const {
  std::lock_guard<std::mutex> lk(mu_);
  auto it = by_token_.find(token);
  return it == by_token_.end() ? live{} : it->second;
}

std::size_t stream_registry::size() const {
  std::lock_guard<std::mutex> lk(mu_);
  return by_token_.size();
}

void stream_registry::set_process_scope(const std::string &scope, bool on) {
  std::lock_guard<std::mutex> lk(mu_);
  if (on)
    process_scopes_.insert(scope);
  else
    process_scopes_.erase(scope);
}

std::string stream_registry::process_scope_of(const std::string &root_path) const {
  std::lock_guard<std::mutex> lk(mu_);
  std::string found;
  for (const std::string &s : process_scopes_)
    if (s.size() > found.size() &&
        (root_path == s || (root_path.size() > s.size() && root_path.compare(0, s.size(), s) == 0 &&
                            root_path[s.size()] == cvc::state::SEPARATOR[0])))
      found = s;
  return found;
}

} // namespace stream
} // namespace ariadne
} // namespace cvc

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_ARIADNE_STREAM_STREAM_REGISTRY_H__
#define __CVC_ARIADNE_STREAM_STREAM_REGISTRY_H__

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>

// stream_registry — a process-local, per-app side-table mapping a stream's
// handle token to its live stream_channel (roadmap STATE_BINARY_STREAMING.md §4).
//
// The /streams/<id> descriptor node in cvc::state carries the replicated
// metadata; the live channel object is NEVER serialized. A consumer resolves a
// token from the descriptor to the in-process channel through this table.
//
// The mapped pointer is raw and NON-OWNING: it is valid only while the channel
// is alive. The channel's owner installs the token on announce and uninstalls
// it BEFORE the channel is destroyed (erase-before-destruct), so lookup() can
// never hand back a dangling pointer. Install is first-writer-wins so the
// negotiating->live handshake for a token cannot be hijacked.

namespace cvc {

class app;

namespace ariadne {
namespace stream {

class stream_channel;

class stream_registry {
public:
  // The app's registry (made on first use, gone with the app).
  static stream_registry &for_app(app &ctx);

  stream_registry(const stream_registry &) = delete;
  stream_registry &operator=(const stream_registry &) = delete;

  // Returns false if `token` is already live (first-writer-wins).
  bool install(const std::string &token, stream_channel *ch);
  // Erases `token` only if it currently maps to `ch` (safe against a token that
  // was already reinstalled by a successor).
  void uninstall(const std::string &token, stream_channel *ch);
  // The live channel for `token`, or nullptr.
  stream_channel *lookup(const std::string &token) const;
  // The live channel for `token` and its install: every install is numbered anew in this
  // registry, so a stream closed and opened again under its token (a token is the stream's scope
  // and id) is told from the one before, even when its channel lands at the same address. A
  // consumer keeps the install it subscribed against, and compares it. {nullptr, 0} for none.
  struct live {
    stream_channel *channel = nullptr;
    std::uint64_t install = 0;
  };
  live find(const std::string &token) const;
  std::size_t size() const;

  // ARIADNE_SHELL_SH17.md SH17d-7c: the scopes whose state is a sandbox process's replica, an
  // application that runs in a process of its own (the shell marks its mount's scope while it
  // does). A stream opened at or under one keeps no descriptor (stream_params::descriptor), so
  // nothing of it crosses into that process's tree, and (stream-open) bounds what it opens there.
  void set_process_scope(const std::string &scope, bool on);
  // The marked scope that `root_path` is or is under (the innermost), or "".
  std::string process_scope_of(const std::string &root_path) const;

private:
  stream_registry() = default;
  mutable std::mutex mu_;
  std::unordered_map<std::string, live> by_token_;
  std::uint64_t installs_ = 0;
  std::set<std::string> process_scopes_;
};

} // namespace stream
} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_STREAM_STREAM_REGISTRY_H__

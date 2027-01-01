/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <chrono>
#include <cvc/state/distributed_state_session.h>
#include <cvc/state/state_data_hydrator.h>
#include <cvc/state/state_distributed_metrics.h>
#include <cvc/state/state_transport_inproc.h>
#include <stdexcept>
// The IPC transport is Unix domain sockets: not on Windows, and not on wasip1, which has no
// socket(), bind() or connect() (src/cvc/CMakeLists.txt leaves it out of both builds).
#if !defined(_WIN32) && !defined(__wasi__)
#define CVC_STATE_HAVE_IPC 1
#include <cvc/state/state_transport_ipc.h>
#endif
#ifdef CVC_ENABLE_GRPC
#include <cvc/state/state_transport_grpc.h>
#endif

namespace cvc {

distributed_state_session::distributed_state_session(const distributed_state_config &config)
    : _config(config) {}

distributed_state_session::~distributed_state_session() { stop(); }

std::shared_ptr<distributed_state_session>
distributed_state_session::join(app &ctx, const distributed_state_config &config) {
  // The ipc and gRPC transports dial only once they listen (connect_to_peer is false before
  // start()), so a node with seeds and no listen address would join connected to nothing.
  if (config.transport != transport_kind::inproc && !config.seeds.empty() &&
      config.listen_address.empty())
    throw std::runtime_error("distributed_state_session: a node that dials seeds over ipc or gRPC "
                             "needs a listen_address of its own");

  // Use shared_ptr with private ctor via raw-new + shared_ptr(raw).
  auto session = std::shared_ptr<distributed_state_session>(new distributed_state_session(config));

  // 1. Create blob store.
  session->_blob_store = std::make_unique<memory_state_blob_store>();

  // 2. Create transport.
  switch (config.transport) {
  case transport_kind::inproc: {
    session->_transport = std::make_unique<state_transport_inproc>();
    break;
  }
  case transport_kind::ipc: {
#ifdef CVC_STATE_HAVE_IPC
    auto ipc = std::make_unique<state_transport_ipc>();
    ipc->set_blob_store(session->_blob_store.get());
    if (!config.listen_address.empty())
      ipc->start(config.listen_address, config.node_id, config.cluster_id);
    session->_transport = std::move(ipc);
#else
    throw std::runtime_error(
        "distributed_state_session: IPC transport is not available on Windows or WASI");
#endif
    break;
  }
  case transport_kind::grpc: {
#ifdef CVC_ENABLE_GRPC
    if (config.require_tls &&
        (config.tls_server_cert_pem.empty() || config.tls_server_key_pem.empty())) {
      throw std::runtime_error(
          "distributed_state_session: require_tls is true but TLS certificate/key not provided");
    }
    auto grpc = std::make_unique<state_transport_grpc>();
    // Apply TLS / auth config if provided.
    if (!config.tls_server_cert_pem.empty() || !config.tls_root_ca_pem.empty()) {
      state_transport_grpc::tls_config tls;
      tls.server_cert_pem = config.tls_server_cert_pem;
      tls.server_key_pem = config.tls_server_key_pem;
      tls.root_ca_pem = config.tls_root_ca_pem;
      tls.require_client_auth = config.tls_require_client_auth;
      grpc->set_tls_config(std::move(tls));
    }
    if (!config.auth_expected_token.empty() || !config.auth_outbound_token.empty()) {
      state_transport_grpc::auth_config auth;
      auth.expected_token = config.auth_expected_token;
      auth.outbound_token = config.auth_outbound_token;
      grpc->set_auth_config(std::move(auth));
    }
    grpc->set_blob_store(session->_blob_store.get());
    if (!config.listen_address.empty())
      grpc->start(config.listen_address, config.node_id, config.cluster_id);
    session->_transport = std::move(grpc);
#else
    throw std::runtime_error(
        "distributed_state_session: gRPC transport requested but CVC_ENABLE_GRPC is not defined");
#endif
    break;
  }
  }

  // 3. Connect to seed peers.
  for (const auto &seed : config.seeds) {
#ifdef CVC_STATE_HAVE_IPC
    if (auto *ipc = dynamic_cast<state_transport_ipc *>(session->_transport.get()))
      ipc->connect_to_peer(seed);
#endif
#ifdef CVC_ENABLE_GRPC
    if (auto *grpc = dynamic_cast<state_transport_grpc *>(session->_transport.get()))
      grpc->connect_to_peer(seed);
#endif
  }

  // 4. Create shard.
  session->_shard = std::make_unique<state_cluster_shard>(ctx, config.cluster_id, config.node_id,
                                                          config.root_path);

  // 5. Configure shard policies.
  session->_shard->set_enforce_authority(config.enforce_authority);
  session->_shard->set_enforce_write_policy(config.enforce_write_policy);
  session->_shard->set_enforce_delegation(config.enforce_delegation);
  session->_shard->set_resolve_conflicts(config.resolve_conflicts);
  session->_shard->set_enforce_interest(config.enforce_interest);
  session->_shard->set_blob_store(session->_blob_store.get());
  session->_shard->set_max_inline_payload_bytes(config.max_inline_payload_bytes);

  // 6. Apply mounts.
  for (const auto &mount : config.mounts) {
    session->_shard->add_interest(mount.path);

    switch (mount.mode) {
    case sync_mode::authoritative:
      session->_shard->write_policy().allow(mount.path, {config.node_id});
      break;
    case sync_mode::read_only:
      // Interest registered but no write policy entry → reads only.
      break;
    case sync_mode::read_write:
    case sync_mode::delegated:
      break;
    }
  }

  // 7. Wire transport ↔ shard.
  session->_transport->register_shard(session->_shard.get());
  session->_shard->set_transport(session->_transport.get());

  // 8. Create admin facade.
  session->_admin = std::make_unique<state_distributed_admin>();
  session->_admin->attach_shard(session->_shard.get());
  session->_admin->attach_blob_store(session->_blob_store.get());

  // 9. Create hydrator (blob fetch + codec decode).
  session->_hydrator = std::make_unique<state_data_hydrator>(
      *session->_blob_store, session->_shard->codecs(), &state_compression_registry::shared(ctx));
  session->_hydrator->set_transport(session->_transport.get());
  // Give the shard's sync adapter the receive-side resolver for blob-ref data() payloads. The
  // hydrator shares this shard's blob store and codec registry, so an inbound set_data whose
  // payload was offloaded on the sender is fetched, decoded, and installed on the local node.
  session->_shard->set_data_hydrator(session->_hydrator.get());

  // 10. Attach shard (start observing state changes).
  session->_shard->attach();
  session->_shard->install_as_default();

  // 10b. Request initial snapshot from first seed if configured.
  if (config.snapshot_on_join && !config.seeds.empty()) {
    session->_transport->request_snapshot(
        config.cluster_id, config.root_path,
        [&session](const std::vector<state_transport::snapshot_entry> &entries, bool /*final*/) {
          // Reconstruct each node's value + metadata + data() from the snapshot. See
          // state_cluster_shard::ingest_snapshot_entry — a dedup-safe bootstrap that applies
          // directly through the adapter (previously this emitted only set_value, dropping data()
          // and metadata and sharing one ("",0) key that the seen-set would dedup away).
          for (const auto &e : entries)
            session->_shard->ingest_snapshot_entry(e);
        });
  }

  // 11. Start pump thread. It holds the session by raw pointer, never a shared_ptr: a copy there
  // would keep the session alive for as long as the pump runs, and the pump runs until stop(), so
  // the destructor's stop() would never come and the shard would outlive its app.
  session->_app_ctx = &ctx;
  session->_running.store(true, std::memory_order_release);
  if (config.pump_interval_ms > 0) {
    distributed_state_session *self = session.get();
    session->_pump_thread = std::thread([self]() { self->pump_loop(); });
  }

  return session;
}

void distributed_state_session::stop() {
  if (!_running.exchange(false, std::memory_order_acq_rel))
    return;

  // 1. Join pump thread.
  if (_pump_thread.joinable())
    _pump_thread.join();

  // 2. Detach shard.
  if (_shard) {
    _shard->uninstall_as_default();
    _shard->detach();
  }

  // 3. Unregister shard from transport.
  if (_transport && _shard)
    _transport->unregister_shard(_shard.get());

    // 4. Stop transport.
#ifdef CVC_STATE_HAVE_IPC
  if (auto *ipc = dynamic_cast<state_transport_ipc *>(_transport.get()))
    ipc->stop();
#endif
#ifdef CVC_ENABLE_GRPC
  if (auto *grpc = dynamic_cast<state_transport_grpc *>(_transport.get()))
    grpc->stop();
#endif
}

void distributed_state_session::sync_path(const std::string &path, sync_mode mode) {
  _shard->add_interest(path);

  switch (mode) {
  case sync_mode::authoritative:
    _shard->write_policy().allow(path, {_config.node_id});
    break;
  case sync_mode::read_only:
  case sync_mode::read_write:
  case sync_mode::delegated:
    break;
  }
}

void distributed_state_session::delegate(const std::string &path, const delegation_target &target) {
  _shard->publish_delegation(path, target.cluster_id, target.endpoint, target.lease_duration_ns);
}

void distributed_state_session::undelegate(const std::string &path) {
  _shard->publish_revocation(path);
}

void distributed_state_session::pump_loop() {
  const auto interval = std::chrono::milliseconds(_config.pump_interval_ms);
  while (_running.load(std::memory_order_acquire)) {
    _transport->pump_all();
    auto cycles = _pump_cycles.fetch_add(1, std::memory_order_relaxed) + 1;
    // Periodically publish conflict metrics to the state tree.
    if (_config.resolve_conflicts && _app_ctx && (cycles % 100) == 0) {
      state_distributed_metrics::publish_conflicts(*_app_ctx, *_shard);
    }
    std::this_thread::sleep_for(interval);
  }
  // Final drain.
  _transport->pump_all();
}

state_data_hydrator::hydration_status
distributed_state_session::wait_for_data(const std::string &path,
                                         std::chrono::milliseconds timeout) {
  return _hydrator->wait(path, timeout);
}

replica_status distributed_state_session::status() const {
  replica_status s;
  s.running = _running.load(std::memory_order_acquire);
  s.local_sequence = _shard ? _shard->published_cursor() : 0;
  s.pump_cycles = _pump_cycles.load(std::memory_order_relaxed);
  s.pending_hydrations = _hydrator ? _hydrator->pending_count() : 0;

  // connection_count is on the concrete transports, not the base.
#ifdef CVC_STATE_HAVE_IPC
  if (auto *ipc = dynamic_cast<state_transport_ipc *>(_transport.get()))
    s.peer_count = ipc->connection_count();
#endif
#ifdef CVC_ENABLE_GRPC
  if (auto *grpc = dynamic_cast<state_transport_grpc *>(_transport.get()))
    s.peer_count = grpc->connection_count();
#endif
  return s;
}

} // namespace cvc

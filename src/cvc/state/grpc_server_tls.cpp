/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include "grpc_server_tls.h"

#include <cstdint>
#if __has_include(<grpc/credentials.h>)
#include <grpc/credentials.h> // the SSL certificate config fetcher (grpc_security.h before)
#else
#include <grpc/grpc_security.h>
#endif
#include <grpc/grpc_security_constants.h>
#include <grpcpp/security/server_credentials.h>
#include <mutex>
#include <stdexcept>
#include <utility>

// A pair that changes while the server runs goes through gRPC's certificate config fetcher
// (grpc_ssl_server_credentials_create_options_using_config_fetcher): the server calls it as each
// connection's handshake starts, and on RELOAD_NEW builds the new handshakes' SSL context from the
// config it returns. Handshakes already done are not touched. The server makes one security
// connector for each listening port, and so one sequence of calls, which is what `served` follows.
//
// A window in gRPC 1.68 (ssl_security_connector.cc, the server connector's add_handshakers): the
// fetch and a new pair's handshaker factory swap happen under the connector's lock, but the
// factory is then read without it to make the connection's handshaker. Two connections accepted
// at once on different threads can therefore meet a swap: one frees the factory the other is
// about to use. Accepts on one listening socket run one at a time, so a port bound to one socket
// cannot hit it: one address, or a wildcard (0.0.0.0:7700, [::]:7700), which gRPC binds as one
// dual-stack socket where the system allows it. A port whose name resolves to several addresses
// (localhost: 127.0.0.1 and ::1), each its own socket, can, during a reload.
// arisrv warns about such an address. The fix is gRPC's (a patched 1.68, or the provider below on
// 1.80).
//
// Not grpc::experimental::TlsServerCredentials: the gRPC that libcvc builds with (1.68) gives it
// only a static provider or FileWatcherCertificateProvider, which reads the files on a timer of its
// own. That leaves SIGHUP nothing to act on, and the watcher checks no new pair before it serves
// it: a key that is not the certificate's, or a file caught half written, would replace the pair
// in use. Here the pair is state_tls_identity's, which takes only one that loads. gRPC 1.80 adds
// an InMemoryCertificateProvider the program updates, which would serve as well.

namespace cvc {
namespace grpc_tls {

namespace {

grpc_ssl_client_certificate_request_type request_type(bool require_client_auth) {
  return require_client_auth ? GRPC_SSL_REQUEST_AND_REQUIRE_CLIENT_CERTIFICATE_AND_VERIFY
                             : GRPC_SSL_DONT_REQUEST_CLIENT_CERTIFICATE;
}

struct fetcher {
  std::shared_ptr<state_tls_identity> identity;
  std::string root_ca_pem;          // the client certificates' CA (mutual TLS)
  bool require_client_auth = false; // then root_ca_pem is set (make_server_credentials)
  std::mutex mu;
  std::uint64_t served = 0; // the generation of the pair new handshakes use
};

grpc_ssl_certificate_config_reload_status fetch(void *user_data,
                                                grpc_ssl_server_certificate_config **config) {
  auto *f = static_cast<fetcher *>(user_data);
  std::uint64_t generation = 0;
  const std::shared_ptr<const state_tls_identity::pair> p = f->identity->current(&generation);
  std::lock_guard<std::mutex> lk(f->mu);
  if (!p)
    return GRPC_SSL_CERTIFICATE_CONFIG_RELOAD_FAIL;
  if (generation == f->served)
    return GRPC_SSL_CERTIFICATE_CONFIG_RELOAD_UNCHANGED;
  const grpc_ssl_pem_key_cert_pair pair{p->key_pem.c_str(), p->cert_pem.c_str()};
  // gRPC's debug builds check that a fetched config names client roots (a DCHECK in
  // try_replace_server_handshaker_factory). A server that asks no client for a certificate has no
  // client CA, so its own chain stands in, never used. Never with mutual TLS: there the roots are
  // trusted, and the chain's intermediate would admit any client it signed. make_server_credentials
  // requires the client CA there. The config copies the strings.
  const std::string &roots =
      f->require_client_auth || !f->root_ca_pem.empty() ? f->root_ca_pem : p->cert_pem;
  *config = grpc_ssl_server_certificate_config_create(roots.c_str(), &pair, 1);
  if (!*config)
    return GRPC_SSL_CERTIFICATE_CONFIG_RELOAD_FAIL;
  f->served = generation;
  return GRPC_SSL_CERTIFICATE_CONFIG_RELOAD_NEW;
}

// grpc::ServerCredentials over credentials made with gRPC's C API (its constructor is protected).
class fetched_credentials final : public grpc::ServerCredentials {
public:
  explicit fetched_credentials(grpc_server_credentials *creds) : grpc::ServerCredentials(creds) {}
};

} // namespace

server_credentials make_server_credentials(const std::shared_ptr<state_tls_identity> &identity,
                                           const std::string &cert_pem, const std::string &key_pem,
                                           const std::string &root_ca_pem,
                                           bool require_client_auth) {
  server_credentials out;
  if (identity) {
    if (!identity->current())
      throw std::runtime_error("grpc_tls: a TLS identity that holds no certificate and key");
    if (require_client_auth && root_ca_pem.empty())
      throw std::runtime_error(
          "grpc_tls: a TLS identity that requires client certificates and names no client CA");
    auto f = std::make_shared<fetcher>();
    f->identity = identity;
    f->root_ca_pem = root_ca_pem;
    f->require_client_auth = require_client_auth;
    grpc_ssl_server_credentials_options *options =
        grpc_ssl_server_credentials_create_options_using_config_fetcher(
            request_type(require_client_auth), fetch, f.get());
    out.credentials = std::make_shared<fetched_credentials>(
        grpc_ssl_server_credentials_create_with_options(options)); // takes the options
    out.keep = std::move(f);
    out.tls = true;
    return out;
  }
  if (!cert_pem.empty() && !key_pem.empty()) {
    grpc::SslServerCredentialsOptions opts(request_type(require_client_auth));
    opts.pem_key_cert_pairs.push_back({key_pem, cert_pem});
    if (!root_ca_pem.empty())
      opts.pem_root_certs = root_ca_pem;
    out.credentials = grpc::SslServerCredentials(opts);
    out.tls = true;
    return out;
  }
  out.credentials = grpc::InsecureServerCredentials();
  return out;
}

} // namespace grpc_tls
} // namespace cvc

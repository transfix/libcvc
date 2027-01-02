/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_STATE_GRPC_SERVER_TLS_H__
#define __CVC_STATE_GRPC_SERVER_TLS_H__

// The gRPC planes' server credentials (state_transport_grpc, stream_transport_grpc): one place
// for both, from their tls_config's fields.

#include <cvc/state/state_tls_identity.h>
#include <grpcpp/security/server_credentials.h>
#include <memory>
#include <string>

namespace cvc {
namespace grpc_tls {

struct server_credentials {
  std::shared_ptr<grpc::ServerCredentials> credentials;
  // What the credentials' certificate callback reads. gRPC holds no reference to it, so the
  // transport keeps it until its server is gone.
  std::shared_ptr<void> keep;
  bool tls = false; // the server's connections are TLS (a link report's `secure`)
};

// IDENTITY's pair, read again at each new handshake, when an identity is given: one that holds no
// pair throws std::runtime_error, never falling back to the fixed pair or to plaintext, and so
// does REQUIRE_CLIENT_AUTH with no ROOT_CA_PEM (no client could be checked). Otherwise
// CERT_PEM and KEY_PEM, fixed, when both are given. Otherwise no TLS. ROOT_CA_PEM is the client
// certificates' CA, required when REQUIRE_CLIENT_AUTH (mutual TLS).
server_credentials make_server_credentials(const std::shared_ptr<state_tls_identity> &identity,
                                           const std::string &cert_pem, const std::string &key_pem,
                                           const std::string &root_ca_pem,
                                           bool require_client_auth);

} // namespace grpc_tls
} // namespace cvc

#endif

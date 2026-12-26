/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_STATE_TLS_IDENTITY_H__
#define __CVC_STATE_TLS_IDENTITY_H__

#include <cstdint>
#include <cvc/core/namespace.h>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace cvc {

// ----------------
// A server's certificate and key that can be replaced while it serves
// ----------------
// The gRPC planes take one in their tls_config (state_transport_grpc, stream_transport_grpc):
// arisrv's --tls-cert and --tls-key, read again on SIGHUP and when the files change. Each new
// handshake uses the pair the identity holds then. A connection already open keeps the pair it
// was made with until it closes, so nothing is dropped.
//
// update() takes a new pair only when it loads: the chain and the key both parse, the key is the
// first certificate's, that certificate is within its dates (unless `dates::any`), and the pair
// loads into an SSL context as gRPC's TLS loads it (libssl's own checks, its security level's
// among them). Otherwise the pair held stays, and `why` says what was wrong. The checks are
// OpenSSL's (libcrypto, and libssl where the build has it). A build without OpenSSL
// (checks_available() false) takes any pair whose two parts are not empty, unchecked and with no
// expiry. gRPC then refuses a pair that does not load and keeps serving the one it had.
//
// Thread-safe.
class state_tls_identity {
public:
  struct pair {
    std::string cert_pem;  // the chain, the server's own certificate first
    std::string key_pem;   // its private key
    std::string not_after; // the first certificate's expiry, YYYY-MM-DD (UTC); "" if unchecked
  };

  enum class outcome {
    taken,     // new handshakes use the pair
    unchanged, // the same bytes as the pair held: nothing changes
    refused,   // the pair does not load: `why` says why, and the pair held stays
  };

  // What a certificate outside its dates (not valid yet, or expired) gets.
  enum class dates {
    current, // it is refused
    any,     // it is taken: a server that must start with the pair it has, and says so
  };

  // Whether this build checks a pair (OpenSSL's libcrypto).
  static bool checks_available() noexcept;

  // CERT_PEM and KEY_PEM checked as update() checks them: the pair, with its expiry, or nullopt
  // with WHY.
  static std::optional<pair> check(const std::string &cert_pem, const std::string &key_pem,
                                   std::string *why = nullptr, dates d = dates::current);

  // An identity that holds no pair until update() first takes one.
  state_tls_identity() = default;

  state_tls_identity(const state_tls_identity &) = delete;
  state_tls_identity &operator=(const state_tls_identity &) = delete;

  outcome update(const std::string &cert_pem, const std::string &key_pem,
                 std::string *why = nullptr, dates d = dates::current);

  // The pair held (nullptr before one is taken), and its generation: 0 before the first, one more
  // with each pair taken.
  std::shared_ptr<const pair> current(std::uint64_t *generation = nullptr) const;

private:
  mutable std::mutex _mu;
  std::shared_ptr<const pair> _pair;
  std::uint64_t _generation = 0;
};

} // namespace cvc

#endif

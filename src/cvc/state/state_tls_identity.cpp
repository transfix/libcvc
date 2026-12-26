/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <cstdio>
#include <cvc/state/state_tls_identity.h>
#include <string>
#include <utility>

#if defined(CVC_HAVE_DEVICE_KEYS)
#include <ctime>
#include <memory>
#include <openssl/asn1.h>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <vector>
#if defined(CVC_TLS_IDENTITY_SSL)
#include <openssl/ssl.h>
#endif
#endif

namespace cvc {

namespace {

bool fail(std::string *why, const std::string &what) {
  if (why)
    *why = what;
  return false;
}

#if defined(CVC_HAVE_DEVICE_KEYS)
struct bio_free {
  void operator()(BIO *b) const { BIO_free(b); }
};
struct x509_free {
  void operator()(X509 *x) const { X509_free(x); }
};
struct pkey_free {
  void operator()(EVP_PKEY *k) const { EVP_PKEY_free(k); }
};
using x509_ptr = std::unique_ptr<X509, x509_free>;
using pkey_ptr = std::unique_ptr<EVP_PKEY, pkey_free>;

// OpenSSL's reason for the error it holds, or FALLBACK; its queue is emptied.
std::string ssl_reason(const char *fallback) {
  const unsigned long e = ERR_peek_last_error();
  const char *r = e ? ERR_reason_error_string(e) : nullptr;
  ERR_clear_error();
  return r ? r : fallback;
}

// No passphrase: an encrypted key does not load (rather than OpenSSL asking on the terminal).
int no_passphrase(char *, int, int, void *) { return 0; }

// The day T names, YYYY-MM-DD (UTC), or "" when it does not parse.
std::string day_of(const ASN1_TIME *t) {
  std::tm tm{};
  if (!t || ASN1_TIME_to_tm(t, &tm) != 1)
    return std::string();
  char day[16];
  std::snprintf(day, sizeof day, "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
  return day;
}

// CERT_PEM's certificates, each one parsed, the server's own first.
bool read_chain(const std::string &cert_pem, std::vector<x509_ptr> &chain, std::string *why) {
  std::unique_ptr<BIO, bio_free> b(
      BIO_new_mem_buf(cert_pem.data(), static_cast<int>(cert_pem.size())));
  if (!b)
    return fail(why, "out of memory");
  ERR_clear_error();
  for (;;) {
    x509_ptr x(PEM_read_bio_X509(b.get(), nullptr, no_passphrase, nullptr));
    if (!x) {
      const unsigned long e = ERR_peek_last_error();
      if (!chain.empty() && ERR_GET_LIB(e) == ERR_LIB_PEM &&
          ERR_GET_REASON(e) == PEM_R_NO_START_LINE) {
        ERR_clear_error(); // the end of the file: every certificate before it parsed
        return true;
      }
      return fail(why,
                  chain.empty()
                      ? "the certificate does not parse: " + ssl_reason("no certificate")
                      : "certificate " + std::to_string(chain.size() + 1) +
                            " of the chain does not parse: " + ssl_reason("not a certificate"));
    }
    chain.push_back(std::move(x));
  }
}

#if defined(CVC_TLS_IDENTITY_SSL)
// The pair loaded into a server's SSL context as gRPC's TLS loads it (the leaf, the rest of the
// chain as extra certificates, the key): libssl's own checks, its security level's among them.
bool loads_in_ssl(const std::vector<x509_ptr> &chain, EVP_PKEY *key, std::string *why) {
  struct ctx_free {
    void operator()(SSL_CTX *c) const { SSL_CTX_free(c); }
  };
  std::unique_ptr<SSL_CTX, ctx_free> ctx(SSL_CTX_new(TLS_server_method()));
  if (!ctx)
    return fail(why, "an SSL context: " + ssl_reason("out of memory"));
  if (SSL_CTX_use_certificate(ctx.get(), chain.front().get()) != 1)
    return fail(why, "the certificate does not load: " + ssl_reason("refused"));
  for (std::size_t i = 1; i < chain.size(); ++i) {
    X509_up_ref(chain[i].get()); // the context takes this reference
    if (SSL_CTX_add_extra_chain_cert(ctx.get(), chain[i].get()) != 1) {
      X509_free(chain[i].get());
      return fail(why, "certificate " + std::to_string(i + 1) +
                           " of the chain does not load: " + ssl_reason("refused"));
    }
  }
  if (SSL_CTX_use_PrivateKey(ctx.get(), key) != 1)
    return fail(why, "the key does not load: " + ssl_reason("refused"));
  if (SSL_CTX_check_private_key(ctx.get()) != 1)
    return fail(why, "the key is not the certificate's: " + ssl_reason("they do not match"));
  ERR_clear_error();
  return true;
}
#endif
#endif

} // namespace

bool state_tls_identity::checks_available() noexcept {
#if defined(CVC_HAVE_DEVICE_KEYS)
  return true;
#else
  return false;
#endif
}

std::optional<state_tls_identity::pair> state_tls_identity::check(const std::string &cert_pem,
                                                                  const std::string &key_pem,
                                                                  std::string *why, dates d) {
  if (cert_pem.empty()) {
    fail(why, "the certificate is empty");
    return std::nullopt;
  }
  if (key_pem.empty()) {
    fail(why, "the key is empty");
    return std::nullopt;
  }
  pair p{cert_pem, key_pem, std::string()};
#if defined(CVC_HAVE_DEVICE_KEYS)
  std::vector<x509_ptr> chain;
  if (!read_chain(cert_pem, chain, why))
    return std::nullopt;
  X509 *leaf = chain.front().get();
  std::unique_ptr<BIO, bio_free> b(
      BIO_new_mem_buf(key_pem.data(), static_cast<int>(key_pem.size())));
  pkey_ptr key(b ? PEM_read_bio_PrivateKey(b.get(), nullptr, no_passphrase, nullptr) : nullptr);
  if (!key) {
    fail(why, "the key does not parse: " + ssl_reason("no private key"));
    return std::nullopt;
  }
  if (X509_check_private_key(leaf, key.get()) != 1) {
    fail(why, "the key is not the certificate's: " + ssl_reason("they do not match"));
    return std::nullopt;
  }
  p.not_after = day_of(X509_get0_notAfter(leaf));
  const std::string not_before = day_of(X509_get0_notBefore(leaf));
  if (p.not_after.empty() || not_before.empty()) {
    fail(why, "the certificate's dates do not parse");
    return std::nullopt;
  }
  if (d == dates::current) {
    // X509_cmp_current_time: below 0 when the time is past, above it when it is to come.
    const int from = X509_cmp_current_time(X509_get0_notBefore(leaf));
    const int to = X509_cmp_current_time(X509_get0_notAfter(leaf));
    if (from == 0 || to == 0) {
      fail(why, "the certificate's dates do not parse");
      return std::nullopt;
    }
    if (from > 0) {
      fail(why, "the certificate is not valid until " + not_before);
      return std::nullopt;
    }
    if (to < 0) {
      fail(why, "the certificate expired on " + p.not_after);
      return std::nullopt;
    }
  }
#if defined(CVC_TLS_IDENTITY_SSL)
  if (!loads_in_ssl(chain, key.get(), why))
    return std::nullopt;
#endif
  ERR_clear_error();
#else
  (void)d;
#endif
  return p;
}

state_tls_identity::outcome state_tls_identity::update(const std::string &cert_pem,
                                                       const std::string &key_pem, std::string *why,
                                                       dates d) {
  std::optional<pair> p = check(cert_pem, key_pem, why, d);
  if (!p)
    return outcome::refused;
  std::lock_guard<std::mutex> lk(_mu);
  if (_pair && _pair->cert_pem == cert_pem && _pair->key_pem == key_pem)
    return outcome::unchanged;
  _pair = std::make_shared<const pair>(std::move(*p));
  ++_generation;
  return outcome::taken;
}

std::shared_ptr<const state_tls_identity::pair>
state_tls_identity::current(std::uint64_t *generation) const {
  std::lock_guard<std::mutex> lk(_mu);
  if (generation)
    *generation = _generation;
  return _pair;
}

} // namespace cvc

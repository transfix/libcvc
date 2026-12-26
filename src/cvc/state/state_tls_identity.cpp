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
#include <openssl/asn1.h>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#endif

namespace cvc {

namespace {

bool fail(std::string *why, const std::string &what) {
  if (why)
    *why = what;
  return false;
}

#if defined(CVC_HAVE_DEVICE_KEYS)
// OpenSSL's reason for the error it holds, or FALLBACK; its queue is emptied.
std::string ssl_reason(const char *fallback) {
  const unsigned long e = ERR_peek_last_error();
  const char *r = e ? ERR_reason_error_string(e) : nullptr;
  ERR_clear_error();
  return r ? r : fallback;
}

// No passphrase: an encrypted key does not load (rather than OpenSSL asking on the terminal).
int no_passphrase(char *, int, int, void *) { return 0; }

// CERT_PEM's certificates, each one parsed; the first's expiry in NOT_AFTER.
bool check_chain(const std::string &cert_pem, std::string &not_after, X509 *&leaf,
                 std::string *why) {
  BIO *b = BIO_new_mem_buf(cert_pem.data(), static_cast<int>(cert_pem.size()));
  if (!b)
    return fail(why, "out of memory");
  int n = 0;
  ERR_clear_error();
  for (;;) {
    X509 *x = PEM_read_bio_X509(b, nullptr, no_passphrase, nullptr);
    if (!x) {
      const unsigned long e = ERR_peek_last_error();
      if (n > 0 && ERR_GET_LIB(e) == ERR_LIB_PEM && ERR_GET_REASON(e) == PEM_R_NO_START_LINE) {
        ERR_clear_error(); // the end of the file: every certificate before it parsed
        break;
      }
      BIO_free(b);
      return fail(why,
                  n == 0 ? "the certificate does not parse: " + ssl_reason("no certificate")
                         : "certificate " + std::to_string(n + 1) +
                               " of the chain does not parse: " + ssl_reason("not a certificate"));
    }
    if (n++ == 0)
      leaf = x;
    else
      X509_free(x);
  }
  BIO_free(b);
  std::tm t{};
  if (ASN1_TIME_to_tm(X509_get0_notAfter(leaf), &t) != 1) {
    X509_free(leaf);
    leaf = nullptr;
    return fail(why, "the certificate's expiry does not parse");
  }
  char day[16];
  std::snprintf(day, sizeof day, "%04d-%02d-%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
  not_after = day;
  return true;
}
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
                                                                  std::string *why) {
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
  X509 *leaf = nullptr;
  if (!check_chain(cert_pem, p.not_after, leaf, why))
    return std::nullopt;
  BIO *b = BIO_new_mem_buf(key_pem.data(), static_cast<int>(key_pem.size()));
  EVP_PKEY *key = b ? PEM_read_bio_PrivateKey(b, nullptr, no_passphrase, nullptr) : nullptr;
  BIO_free(b);
  std::string error;
  if (!key)
    error = "the key does not parse: " + ssl_reason("no private key");
  else if (X509_check_private_key(leaf, key) != 1)
    error = "the key is not the certificate's: " + ssl_reason("they do not match");
  EVP_PKEY_free(key);
  X509_free(leaf);
  ERR_clear_error();
  if (!error.empty()) {
    fail(why, error);
    return std::nullopt;
  }
#endif
  return p;
}

state_tls_identity::outcome state_tls_identity::update(const std::string &cert_pem,
                                                       const std::string &key_pem,
                                                       std::string *why) {
  std::optional<pair> p = check(cert_pem, key_pem, why);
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

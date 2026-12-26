/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// state_tls_identity (arisrv's --tls-cert and --tls-key, reloaded while the gRPC planes serve):
// which pairs it takes, and both planes serving a replaced pair to new handshakes while the
// connections already open keep theirs. The certificates are made as the test runs: self-signed,
// for localhost and 127.0.0.1, so a client that trusts one of them trusts no other.

#include <chrono>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_stream_transport_grpc.h>
#include <cvc/state/state_tls_identity.h>
#include <cvc/state/state_transport_grpc.h>
#include <gtest/gtest.h>
#include <memory>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

using namespace std::chrono_literals;
using outcome = cvc::state_tls_identity::outcome;

struct test_cert {
  std::string cert_pem, key_pem;
};

// A certificate for localhost and 127.0.0.1, valid from NOT_BEFORE (an hour ago when null) to
// NOT_AFTER (YYYYMMDDHHMMSSZ), on a P-256 key, or an RSA one of RSA_BITS. Self-signed, or signed
// by ISSUER. Each one may sign others (CA:TRUE).
test_cert make_cert(const std::string &cn, const char *not_after, const char *not_before = nullptr,
                    int rsa_bits = 0, const test_cert *issuer = nullptr) {
  static long serial = 1;
  test_cert out;
  EVP_PKEY *key = nullptr;
  EVP_PKEY_CTX *kc = EVP_PKEY_CTX_new_id(rsa_bits ? EVP_PKEY_RSA : EVP_PKEY_EC, nullptr);
  EVP_PKEY_keygen_init(kc);
  if (rsa_bits)
    EVP_PKEY_CTX_set_rsa_keygen_bits(kc, rsa_bits);
  else
    EVP_PKEY_CTX_set_ec_paramgen_curve_nid(kc, NID_X9_62_prime256v1);
  EVP_PKEY_keygen(kc, &key);
  EVP_PKEY_CTX_free(kc);
  X509 *x = X509_new();
  X509_set_version(x, 2);
  ASN1_INTEGER_set(X509_get_serialNumber(x), serial++);
  if (not_before)
    ASN1_TIME_set_string_X509(X509_getm_notBefore(x), not_before);
  else
    X509_gmtime_adj(X509_getm_notBefore(x), -3600);
  ASN1_TIME_set_string_X509(X509_getm_notAfter(x), not_after);
  X509_set_pubkey(x, key);
  X509_NAME *name = X509_get_subject_name(x);
  X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                             reinterpret_cast<const unsigned char *>(cn.c_str()), -1, -1, 0);
  X509 *signer = x;
  EVP_PKEY *signer_key = key;
  if (issuer) {
    BIO *b = BIO_new_mem_buf(issuer->cert_pem.data(), static_cast<int>(issuer->cert_pem.size()));
    signer = PEM_read_bio_X509(b, nullptr, nullptr, nullptr);
    BIO_free(b);
    b = BIO_new_mem_buf(issuer->key_pem.data(), static_cast<int>(issuer->key_pem.size()));
    signer_key = PEM_read_bio_PrivateKey(b, nullptr, nullptr, nullptr);
    BIO_free(b);
  }
  X509_set_issuer_name(x, X509_get_subject_name(signer));
  X509V3_CTX ctx;
  X509V3_set_ctx_nodb(&ctx);
  X509V3_set_ctx(&ctx, signer, x, nullptr, nullptr, 0);
  for (const auto &[nid, value] :
       {std::pair<int, const char *>{NID_basic_constraints, "critical,CA:TRUE"},
        {NID_subject_alt_name, "DNS:localhost,IP:127.0.0.1"}}) {
    X509_EXTENSION *ext = X509V3_EXT_conf_nid(nullptr, &ctx, nid, value);
    X509_add_ext(x, ext, -1);
    X509_EXTENSION_free(ext);
  }
  X509_sign(x, signer_key, EVP_sha256());
  if (issuer) {
    X509_free(signer);
    EVP_PKEY_free(signer_key);
  }
  const auto pem = [](auto write) {
    BIO *b = BIO_new(BIO_s_mem());
    write(b);
    char *data = nullptr;
    const long n = BIO_get_mem_data(b, &data);
    std::string s(data, static_cast<std::size_t>(n));
    BIO_free(b);
    return s;
  };
  out.cert_pem = pem([&](BIO *b) { PEM_write_bio_X509(b, x); });
  out.key_pem =
      pem([&](BIO *b) { PEM_write_bio_PrivateKey(b, key, nullptr, nullptr, 0, nullptr, nullptr); });
  X509_free(x);
  EVP_PKEY_free(key);
  return out;
}

const test_cert &cert_a() {
  static const test_cert c = make_cert("a", "20991231235959Z");
  return c;
}
const test_cert &cert_b() {
  static const test_cert c = make_cert("b", "20981130120000Z");
  return c;
}

template <typename Pred> bool wait_until(Pred pred, std::chrono::milliseconds to = 5000ms) {
  const auto deadline = std::chrono::steady_clock::now() + to;
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred())
      return true;
    std::this_thread::sleep_for(10ms);
  }
  return pred();
}

// "localhost:PORT" for a server listening on 127.0.0.1:PORT, the name its certificate has.
std::string by_name(const std::string &addr) {
  return "localhost:" + addr.substr(addr.find_last_of(':') + 1);
}

} // namespace

TEST(StateTlsIdentity, TakesAPairThatLoadsAndNamesItsExpiry) {
  cvc::state_tls_identity id;
  std::uint64_t generation = 99;
  EXPECT_EQ(id.current(&generation), nullptr);
  EXPECT_EQ(generation, 0u);

  std::string why;
  EXPECT_EQ(id.update(cert_a().cert_pem, cert_a().key_pem, &why), outcome::taken) << why;
  auto p = id.current(&generation);
  ASSERT_NE(p, nullptr);
  EXPECT_EQ(generation, 1u);
  EXPECT_EQ(p->cert_pem, cert_a().cert_pem);
  EXPECT_EQ(p->not_after, "2099-12-31");

  // The same bytes again change nothing; another pair is taken.
  EXPECT_EQ(id.update(cert_a().cert_pem, cert_a().key_pem), outcome::unchanged);
  id.current(&generation);
  EXPECT_EQ(generation, 1u);
  EXPECT_EQ(id.update(cert_b().cert_pem, cert_b().key_pem), outcome::taken);
  p = id.current(&generation);
  EXPECT_EQ(generation, 2u);
  EXPECT_EQ(p->not_after, "2098-11-30");

  // A chain: the server's own certificate first, its expiry the one named.
  const auto chain =
      cvc::state_tls_identity::check(cert_a().cert_pem + cert_b().cert_pem, cert_a().key_pem, &why);
  ASSERT_TRUE(chain.has_value()) << why;
  EXPECT_EQ(chain->not_after, "2099-12-31");
}

// A certificate outside its dates is refused, unless the caller takes any dates (arisrv at start).
TEST(StateTlsIdentity, RefusesACertificateOutsideItsDatesUnlessAnyDatesAreTaken) {
  using dates = cvc::state_tls_identity::dates;
  const test_cert expired = make_cert("old", "20200102030405Z", "20190102030405Z");
  const test_cert early = make_cert("new", "21010101000000Z", "21000615000000Z");
  std::string why;
  EXPECT_FALSE(cvc::state_tls_identity::check(expired.cert_pem, expired.key_pem, &why));
  EXPECT_EQ(why, "the certificate expired on 2020-01-02");
  EXPECT_FALSE(cvc::state_tls_identity::check(early.cert_pem, early.key_pem, &why));
  EXPECT_EQ(why, "the certificate is not valid until 2100-06-15");

  cvc::state_tls_identity id;
  ASSERT_EQ(id.update(cert_a().cert_pem, cert_a().key_pem), outcome::taken);
  EXPECT_EQ(id.update(expired.cert_pem, expired.key_pem, &why), outcome::refused);
  EXPECT_EQ(id.current()->cert_pem, cert_a().cert_pem);
  EXPECT_EQ(id.update(expired.cert_pem, expired.key_pem, &why, dates::any), outcome::taken) << why;
  EXPECT_EQ(id.current()->not_after, "2020-01-02");
}

#if defined(CVC_TLS_TEST_SSL)
// What libssl refuses to load is refused here, before gRPC would refuse it and keep the old pair
// while arisrv said it reloaded: a key below the security level (RSA 512: "ee key too small").
TEST(StateTlsIdentity, RefusesAPairThatAnSslContextWouldNotLoad) {
  const test_cert weak = make_cert("weak", "20991231235959Z", nullptr, 512);
  std::string why;
  EXPECT_FALSE(cvc::state_tls_identity::check(weak.cert_pem, weak.key_pem, &why));
  EXPECT_EQ(why.rfind("the certificate does not load: ", 0), 0u) << why;
}
#endif

TEST(StateTlsIdentity, RefusesAPairThatDoesNotLoadAndKeepsThePairItHeld) {
  cvc::state_tls_identity id;
  ASSERT_EQ(id.update(cert_a().cert_pem, cert_a().key_pem), outcome::taken);
  const std::string &cert = cert_b().cert_pem, &key = cert_b().key_pem;
  const struct {
    const char *what;
    std::string cert_pem, key_pem, why;
  } cases[] = {
      {"a key that is not the certificate's", cert, cert_a().key_pem,
       "the key is not the certificate's"},
      {"a certificate cut short", cert.substr(0, cert.size() / 2), key,
       "the certificate does not parse"},
      {"a key cut short", cert, key.substr(0, key.size() / 2), "the key does not parse"},
      {"a chain whose second certificate is cut short",
       cert + cert_a().cert_pem.substr(0, cert_a().cert_pem.size() / 2), key,
       "certificate 2 of the chain does not parse"},
      {"no certificate in the file", "not a certificate\n", key, "the certificate does not parse"},
      {"an empty certificate", "", key, "the certificate is empty"},
      {"an empty key", cert, "", "the key is empty"},
  };
  for (const auto &c : cases) {
    std::string why;
    EXPECT_EQ(id.update(c.cert_pem, c.key_pem, &why), outcome::refused) << c.what;
    EXPECT_EQ(why.rfind(c.why, 0), 0u) << c.what << ": " << why;
    std::uint64_t generation = 0;
    const auto p = id.current(&generation);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(generation, 1u) << c.what;
    EXPECT_EQ(p->cert_pem, cert_a().cert_pem) << c.what;
  }
}

// The state plane: a client joined under pair A keeps its link once B replaces it, a new client
// that trusts only A is refused (the server now shows B), and one that trusts B joins.
TEST(StateTlsIdentity, TheStatePlaneServesANewPairToNewHandshakesAndKeepsOpenLinks) {
  auto id = std::make_shared<cvc::state_tls_identity>();
  ASSERT_EQ(id->update(cert_a().cert_pem, cert_a().key_pem), outcome::taken);
  cvc::app server_app;
  cvc::state_transport_grpc server;
  server.set_tls_config({std::string(), std::string(), std::string(), false, false, id});
  server.start("127.0.0.1:0", "S", "C");
  cvc::state_cluster_shard server_shard(server_app, "C", "S");
  server_shard.attach();
  server.register_shard(&server_shard);
  const std::string target = by_name(server.listen_address());

  struct client {
    cvc::app app;
    cvc::state_transport_grpc t;
    std::unique_ptr<cvc::state_cluster_shard> shard;
    std::string node;
    client(const std::string &node_, const std::string &root_ca) : node(node_) {
      t.set_tls_config({std::string(), std::string(), root_ca, false, false, nullptr});
      t.start("127.0.0.1:0", node, "C");
      shard = std::make_unique<cvc::state_cluster_shard>(app, "C", node);
      shard->attach();
      t.register_shard(shard.get());
    }
    ~client() {
      t.unregister_shard(shard.get());
      t.stop();
    }
    void say(const std::string &v) {
      cvc::state::instance(app)("k." + node).value(v);
      t.pump_all();
      t.flush();
    }
  };
  const auto heard = [&](const std::string &node, const std::string &v) {
    return wait_until([&] {
      cvc::state *n = server_app.root().findDescendant("k." + node);
      return n && n->value() == v;
    });
  };

  client before("before", cert_a().cert_pem);
  ASSERT_TRUE(before.t.connect_to_peer(target, 3000ms));
  before.say("1");
  ASSERT_TRUE(heard("before", "1"));
  const std::size_t links = server.connection_count();
  // The link is TLS, and says so (rcon over TLS from another host rests on it).
  EXPECT_TRUE(server.serves_tls());
  EXPECT_FALSE(before.t.serves_tls()); // the client's own server has no pair
  const auto accepted_secure = [&] {
    std::size_t n = 0;
    for (const auto &r : server.link_reports())
      if (r.accepted) {
        EXPECT_TRUE(r.secure) << "connection " << r.connection;
        ++n;
      }
    return n;
  };
  EXPECT_GE(accepted_secure(), 1u);

  ASSERT_EQ(id->update(cert_b().cert_pem, cert_b().key_pem), outcome::taken);

  client trusts_a("trusts_a", cert_a().cert_pem);
  EXPECT_FALSE(trusts_a.t.connect_to_peer(target, 1500ms))
      << "a new handshake was given the pair that was replaced";
  client trusts_b("trusts_b", cert_b().cert_pem);
  ASSERT_TRUE(trusts_b.t.connect_to_peer(target, 3000ms))
      << "a new handshake was not given the new pair";
  trusts_b.say("1");
  EXPECT_TRUE(heard("trusts_b", "1"));

  before.say("2");
  EXPECT_TRUE(heard("before", "2")) << "the link made under the old pair was dropped";
  EXPECT_GE(server.connection_count(), links + 1);
  EXPECT_GE(accepted_secure(), 2u);

  server.unregister_shard(&server_shard);
  server.stop();
}

// The media plane, the same way: a channel opened under A still carries frames after B replaces
// it, and new channels shake hands with B.
TEST(StateTlsIdentity, TheMediaPlaneServesANewPairToNewHandshakesAndKeepsOpenChannels) {
  using media = cvc::stream_transport_grpc;
  auto id = std::make_shared<cvc::state_tls_identity>();
  ASSERT_EQ(id->update(cert_a().cert_pem, cert_a().key_pem), outcome::taken);
  media server;
  server.set_tls_config({std::string(), std::string(), std::string(), false, id});
  server.start("127.0.0.1:0");
  ASSERT_TRUE(server.is_running());
  EXPECT_TRUE(server.serves_tls());
  const std::string target = by_name(server.listen_address());

  const auto echoes = [](media::channel &ch, std::uint64_t seq) {
    media::frame f;
    f.stream_id = "streams.tls";
    f.seq = seq;
    f.payload = {1, 2, 3};
    media::frame back;
    return ch.send(f) && ch.recv(back) && back.seq == seq;
  };
  media client_a, client_b;
  client_a.set_tls_config({std::string(), std::string(), cert_a().cert_pem, false, nullptr});
  client_b.set_tls_config({std::string(), std::string(), cert_b().cert_pem, false, nullptr});

  std::unique_ptr<media::channel> before = client_a.open_channel(target, 3000ms);
  ASSERT_NE(before, nullptr);
  ASSERT_TRUE(echoes(*before, 1));

  ASSERT_EQ(id->update(cert_b().cert_pem, cert_b().key_pem), outcome::taken);

  EXPECT_EQ(client_a.open_channel(target, 1500ms), nullptr)
      << "a new handshake was given the pair that was replaced";
  std::unique_ptr<media::channel> after = client_b.open_channel(target, 3000ms);
  ASSERT_NE(after, nullptr) << "a new handshake was not given the new pair";
  EXPECT_TRUE(echoes(*after, 2));
  EXPECT_TRUE(echoes(*before, 3)) << "the channel opened under the old pair was dropped";

  before->close();
  after->close();
  server.stop();
}

// An identity that holds no pair never serves: neither the fixed pair beside it nor plaintext.
TEST(StateTlsIdentity, AnIdentityWithNoPairStartsNoServer) {
  auto empty = std::make_shared<cvc::state_tls_identity>();
  cvc::state_transport_grpc state;
  state.set_tls_config({cert_a().cert_pem, cert_a().key_pem, std::string(), false, false, empty});
  EXPECT_THROW(state.start("127.0.0.1:0", "S", "C"), std::runtime_error);
  EXPECT_FALSE(state.serves_tls());
  cvc::stream_transport_grpc media;
  media.set_tls_config({cert_a().cert_pem, cert_a().key_pem, std::string(), false, empty});
  EXPECT_THROW(media.start("127.0.0.1:0"), std::runtime_error);
  EXPECT_FALSE(media.is_running());

  cvc::state_transport_grpc plain;
  plain.start("127.0.0.1:0", "P", "C");
  EXPECT_FALSE(plain.serves_tls());
  plain.stop();
}

// Mutual TLS from an identity: never without a client CA, and the client CA alone is trusted. A
// server whose chain is its issuer's (a leaf and the intermediate that signed it, as a
// fullchain.pem is) must not admit a client certificate that intermediate signed.
TEST(StateTlsIdentity, MutualTlsTrustsTheClientCaAloneAndNeedsOne) {
  const test_cert issuer = make_cert("issuer", "20991231235959Z");
  const test_cert server_leaf = make_cert("server", "20991231235959Z", nullptr, 0, &issuer);
  auto id = std::make_shared<cvc::state_tls_identity>();
  std::string why;
  ASSERT_EQ(id->update(server_leaf.cert_pem + issuer.cert_pem, server_leaf.key_pem, &why),
            outcome::taken)
      << why;

  // No client CA: neither plane starts.
  cvc::state_transport_grpc none;
  none.set_tls_config({std::string(), std::string(), std::string(), true, false, id});
  EXPECT_THROW(none.start("127.0.0.1:0", "S", "C"), std::runtime_error);
  cvc::stream_transport_grpc none_media;
  none_media.set_tls_config({std::string(), std::string(), std::string(), true, id});
  EXPECT_THROW(none_media.start("127.0.0.1:0"), std::runtime_error);

  // A client CA of its own: a client it signed joins, one the server's issuer signed does not.
  const test_cert client_ca = make_cert("client-ca", "20991231235959Z");
  const test_cert member = make_cert("member", "20991231235959Z", nullptr, 0, &client_ca);
  const test_cert stranger = make_cert("stranger", "20991231235959Z", nullptr, 0, &issuer);
  cvc::state_transport_grpc server;
  server.set_tls_config({std::string(), std::string(), client_ca.cert_pem, true, false, id});
  server.start("127.0.0.1:0", "S", "C");
  const std::string target = by_name(server.listen_address());
  const auto dials = [&](const test_cert &who, const char *node) {
    cvc::state_transport_grpc c;
    // The client's own certificate and key, and the CA its server's chain ends at.
    c.set_tls_config({who.cert_pem, who.key_pem, issuer.cert_pem, true, false, nullptr});
    c.start("127.0.0.1:0", node, "C");
    const bool ok = c.connect_to_peer(target, 2000ms);
    c.stop();
    return ok;
  };
  EXPECT_TRUE(dials(member, "member")) << "a client the client CA signed is refused";
  EXPECT_FALSE(dials(stranger, "stranger"))
      << "a client the server's own issuer signed was admitted";
  server.stop();
}

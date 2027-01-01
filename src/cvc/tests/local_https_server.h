// A localhost HTTPS/1.1 server for tests (docs/roadmap/ARIADNE_SHELL.md SH15): LocalHttpServer's
// contract over TLS, at https://localhost:<port>. Its certificate is made as the test runs
// (make_localhost_identity): a certificate authority of the test's own and a server certificate
// it signed for localhost, from fresh keys held in memory, so nothing is read from or written to
// disk and no key outlives the process. A client trusts it with that authority's certificate
// (cvc::net::make_http_client's ca_pem).
//
// It listens on 127.0.0.1 and, where the machine has it, on [::1] at the same port, so a client
// that tries localhost's IPv6 address first is not kept waiting. Needs OpenSSL (libssl and
// libcrypto) and Boost.Asio's ssl.
#ifndef CVC_TESTS_LOCAL_HTTPS_SERVER_H
#define CVC_TESTS_LOCAL_HTTPS_SERVER_H

#include "local_http_server.h"

#include <atomic>
#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <cstddef>
#include <iterator>
#include <memory>
#include <mutex>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace cvc_test {

// A test's TLS identity, as PEM: the authority's certificate (what a client trusts) and the
// server's certificate and private key.
struct TlsIdentity {
  std::string ca_pem, cert_pem, key_pem;
};

namespace tls_detail {

inline EVP_PKEY *new_p256_key() {
  EVP_PKEY *key = nullptr;
  EVP_PKEY_CTX *kc = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr);
  if (kc && EVP_PKEY_keygen_init(kc) > 0 &&
      EVP_PKEY_CTX_set_ec_paramgen_curve_nid(kc, NID_X9_62_prime256v1) > 0)
    EVP_PKEY_keygen(kc, &key);
  EVP_PKEY_CTX_free(kc);
  if (!key)
    throw std::runtime_error("local_https_server: could not make a P-256 key");
  return key;
}

inline void add_extension(X509 *cert, X509 *issuer, int nid, const char *value) {
  X509V3_CTX ctx;
  X509V3_set_ctx_nodb(&ctx);
  X509V3_set_ctx(&ctx, issuer, cert, nullptr, nullptr, 0);
  X509_EXTENSION *ex = X509V3_EXT_conf_nid(nullptr, &ctx, nid, value);
  if (!ex)
    throw std::runtime_error(std::string("local_https_server: bad extension ") + value);
  X509_add_ext(cert, ex, -1);
  X509_EXTENSION_free(ex);
}

// A certificate for `key` named `cn`, signed by `issuer` with `issuer_key` (itself when null),
// valid from an hour ago for a week, with a random serial. A server's names `san`.
inline X509 *new_cert(EVP_PKEY *key, const char *cn, X509 *issuer, EVP_PKEY *issuer_key, bool ca,
                      const char *san = "DNS:localhost,IP:127.0.0.1,IP:::1") {
  X509 *x = X509_new();
  X509_set_version(x, 2);
  unsigned char serial[8];
  RAND_bytes(serial, sizeof serial);
  serial[0] &= 0x7F; // positive
  BIGNUM *bn = BN_bin2bn(serial, sizeof serial, nullptr);
  BN_to_ASN1_INTEGER(bn, X509_get_serialNumber(x));
  BN_free(bn);
  X509_gmtime_adj(X509_getm_notBefore(x), -3600);
  X509_gmtime_adj(X509_getm_notAfter(x), 7L * 86400);
  X509_set_pubkey(x, key);
  X509_NAME *name = X509_get_subject_name(x);
  X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char *>(cn),
                             -1, -1, 0);
  X509 *signer = issuer ? issuer : x;
  X509_set_issuer_name(x, X509_get_subject_name(signer));
  if (ca) {
    add_extension(x, signer, NID_basic_constraints, "critical,CA:TRUE");
    add_extension(x, signer, NID_key_usage, "critical,keyCertSign,cRLSign");
    add_extension(x, signer, NID_subject_key_identifier, "hash");
  } else {
    add_extension(x, signer, NID_basic_constraints, "critical,CA:FALSE");
    add_extension(x, signer, NID_key_usage, "critical,digitalSignature,keyAgreement");
    add_extension(x, signer, NID_ext_key_usage, "serverAuth");
    add_extension(x, signer, NID_subject_alt_name, san);
    add_extension(x, signer, NID_authority_key_identifier, "keyid:always");
  }
  if (X509_sign(x, issuer_key ? issuer_key : key, EVP_sha256()) <= 0) {
    X509_free(x);
    throw std::runtime_error("local_https_server: could not sign a certificate");
  }
  return x;
}

template <class Write> std::string to_pem(Write write) {
  BIO *b = BIO_new(BIO_s_mem());
  write(b);
  char *data = nullptr;
  const long n = BIO_get_mem_data(b, &data);
  std::string out(data, static_cast<std::size_t>(n));
  BIO_free(b);
  return out;
}

} // namespace tls_detail

// A fresh authority and a server certificate it signed for `san` ("DNS:name,IP:address", ...),
// named `cn`.
inline TlsIdentity make_identity(const char *cn, const char *san) {
  using namespace tls_detail;
  EVP_PKEY *ca_key = new_p256_key(), *key = new_p256_key();
  X509 *ca = new_cert(ca_key, "cvc test authority", nullptr, nullptr, true);
  X509 *cert = new_cert(key, cn, ca, ca_key, false, san);
  TlsIdentity id;
  id.ca_pem = to_pem([&](BIO *b) { PEM_write_bio_X509(b, ca); });
  id.cert_pem = to_pem([&](BIO *b) { PEM_write_bio_X509(b, cert); });
  id.key_pem = to_pem(
      [&](BIO *b) { PEM_write_bio_PrivateKey(b, key, nullptr, nullptr, 0, nullptr, nullptr); });
  X509_free(cert);
  X509_free(ca);
  EVP_PKEY_free(key);
  EVP_PKEY_free(ca_key);
  return id;
}

// A fresh authority and a server certificate it signed for localhost, 127.0.0.1 and ::1.
inline TlsIdentity make_localhost_identity() {
  return make_identity("localhost", "DNS:localhost,IP:127.0.0.1,IP:::1");
}

class LocalHttpsServer {
public:
  using Request = LocalHttpServer::Request;
  using Reply = LocalHttpServer::Reply;
  using Handler = LocalHttpServer::Handler;

  LocalHttpsServer(const TlsIdentity &identity, Handler handler)
      : handler_(std::move(handler)), tls_(boost::asio::ssl::context::tls_server) {
    tls_.set_options(boost::asio::ssl::context::default_workarounds |
                     boost::asio::ssl::context::no_sslv2 | boost::asio::ssl::context::no_sslv3);
    tls_.use_certificate_chain(
        boost::asio::buffer(identity.cert_pem.data(), identity.cert_pem.size()));
    tls_.use_private_key(boost::asio::buffer(identity.key_pem.data(), identity.key_pem.size()),
                         boost::asio::ssl::context::pem);
    namespace ip = boost::asio::ip;
    auto v4 = std::make_unique<ip::tcp::acceptor>(
        io_, ip::tcp::endpoint(ip::make_address("127.0.0.1"), 0));
    port_ = v4->local_endpoint().port();
    acceptors_.push_back(std::move(v4));
    try { // localhost's IPv6 address too, at the same port, where it is free
      auto v6 = std::make_unique<ip::tcp::acceptor>(io_);
      v6->open(ip::tcp::v6());
      v6->set_option(ip::v6_only(true));
      v6->bind(ip::tcp::endpoint(ip::make_address("::1"), port_));
      v6->listen();
      acceptors_.push_back(std::move(v6));
    } catch (const std::exception &) {
    }
    for (auto &a : acceptors_)
      threads_.emplace_back([this, acc = a.get()] { serve(*acc); });
  }
  ~LocalHttpsServer() {
    stop_ = true;
    for (auto &a : acceptors_) { // wake each blocking accept
      boost::system::error_code ec;
      boost::asio::io_context io;
      boost::asio::ip::tcp::socket poke(io);
      poke.connect(a->local_endpoint(ec), ec);
    }
    for (std::thread &t : threads_)
      if (t.joinable())
        t.join();
  }
  LocalHttpsServer(const LocalHttpsServer &) = delete;
  LocalHttpsServer &operator=(const LocalHttpsServer &) = delete;

  unsigned short port() const { return port_; }
  std::string origin() const { return "https://localhost:" + std::to_string(port_); }
  std::string url(const std::string &path) const { return origin() + path; }
  std::vector<Request> requests() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return requests_;
  }
  // How many requests asked for `target`.
  std::size_t asked(const std::string &target) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t n = 0;
    for (const Request &r : requests_)
      n += r.target == target ? 1 : 0;
    return n;
  }

private:
  void serve(boost::asio::ip::tcp::acceptor &acceptor) {
    while (!stop_) {
      boost::asio::ip::tcp::socket sock(io_);
      boost::system::error_code ec;
      acceptor.accept(sock, ec);
      if (ec || stop_)
        return;
      boost::asio::ssl::stream<boost::asio::ip::tcp::socket &> tls(sock, tls_);
      tls.handshake(boost::asio::ssl::stream_base::server, ec);
      if (ec)
        continue; // a client that refused the certificate, or gave up
      Request req;
      if (!read_request(tls, req))
        continue;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        requests_.push_back(req);
      }
      const Reply r = handler_(req);
      std::string out = "HTTP/1.1 " + std::to_string(r.status) + " X\r\n";
      for (const std::string &h : r.headers)
        out += h + "\r\n";
      out += "Content-Length: " + std::to_string(r.body.size()) + "\r\nConnection: close\r\n\r\n";
      if (req.method != "HEAD")
        out += r.body;
      boost::asio::write(tls, boost::asio::buffer(out), ec);
      tls.shutdown(ec);
      sock.shutdown(boost::asio::ip::tcp::socket::shutdown_both, ec);
    }
  }

  template <class Stream> static bool read_request(Stream &s, Request &req) {
    boost::asio::streambuf buf;
    boost::system::error_code ec;
    boost::asio::read_until(s, buf, "\r\n\r\n", ec);
    if (ec)
      return false;
    std::istream in(&buf);
    std::string line;
    std::getline(in, line);
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    const std::size_t sp1 = line.find(' '), sp2 = line.rfind(' ');
    if (sp1 == std::string::npos || sp2 == sp1)
      return false;
    req.method = line.substr(0, sp1);
    req.target = line.substr(sp1 + 1, sp2 - sp1 - 1);
    while (std::getline(in, line)) {
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      if (line.empty())
        break;
      req.headers.push_back(line);
    }
    const std::string length = req.header("Content-Length");
    const std::size_t want = length.empty() ? 0 : std::stoul(length);
    std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (body.size() < want) {
      std::string rest(want - body.size(), '\0');
      boost::asio::read(s, boost::asio::buffer(rest), ec);
      body += rest;
    }
    req.body = body.substr(0, want);
    return true;
  }

  Handler handler_;
  boost::asio::io_context io_;
  boost::asio::ssl::context tls_;
  std::vector<std::unique_ptr<boost::asio::ip::tcp::acceptor>> acceptors_;
  std::vector<std::thread> threads_;
  unsigned short port_ = 0;
  std::atomic<bool> stop_{false};
  mutable std::mutex mutex_;
  std::vector<Request> requests_;
};

} // namespace cvc_test

#endif // CVC_TESTS_LOCAL_HTTPS_SERVER_H

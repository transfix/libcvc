// cvc::net HTTP facade tests. Three layers, none needing the external network:
//   - parse_response_header_blob: the pure splitter the wasm fetch backend feeds into HttpResponse
//     (native CI never runs the fetch backend, so this is its only direct coverage).
//   - the injection seam: set_http_client(app, ...) swaps in a fake transport for that app;
//     send(app, ...) dispatches to it; nullptr restores the compiled default. Each app has its own
//     client: two apps (in either order, at once on threads, one after another) never see each
//     other's.
//   - the compiled backend end to end against a throwaway localhost server, asserting the NEW
//   status
//     + response-header capture (the http URI handler tests in ariadne_loader_test cover the
//     request side; here we prove the response side the cache depends on).

#include <atomic>
#include <boost/asio.hpp> // a throwaway localhost server for the live-backend test
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cvc/core/app.h>
#include <cvc/net/http_client.h>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#ifdef CVC_HTTP_TEST_TLS
#include "local_https_server.h" // the own-CA cases' server and certificates

#include <cstdlib>
#endif

using cvc::net::HttpRequest;
using cvc::net::HttpResponse;

// --- parse_response_header_blob ----------------------------------------------------------------

TEST(NetHeaderBlob, SplitsCrlfDropsStatusAndBlank) {
  const std::string blob = "HTTP/1.1 200 OK\r\n"
                           "Content-Type: text/plain\r\n"
                           "ETag: \"abc123\"\r\n"
                           "\r\n";
  const std::vector<std::string> lines = cvc::net::parse_response_header_blob(blob);
  ASSERT_EQ(lines.size(), 2u); // status line + blank dropped
  EXPECT_EQ(lines[0], "Content-Type: text/plain");
  EXPECT_EQ(lines[1], "ETag: \"abc123\"");
}

TEST(NetHeaderBlob, HandlesLfOnlyAndNoTrailingNewline) {
  const std::string blob =
      "HTTP/2 304\nETag: \"v9\"\nCache-Control: max-age=60"; // no final newline
  const std::vector<std::string> lines = cvc::net::parse_response_header_blob(blob);
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_EQ(lines[0], "ETag: \"v9\"");
  EXPECT_EQ(lines[1], "Cache-Control: max-age=60");
}

TEST(NetHeaderBlob, EmptyBlobIsEmpty) {
  EXPECT_TRUE(cvc::net::parse_response_header_blob("").empty());
  EXPECT_TRUE(cvc::net::parse_response_header_blob("HTTP/1.1 200 OK\r\n\r\n").empty());
}

// --- the injection seam ------------------------------------------------------------------------

namespace {
// A fake transport: records the last request and returns a canned response. Proves send()
// dispatches to an injected client and that status/headers/body round-trip through the facade
// unchanged.
class FakeClient : public cvc::net::HttpClient {
public:
  explicit FakeClient(HttpResponse canned) : canned_(std::move(canned)) {}
  HttpResponse send(const HttpRequest &req) override {
    last = req;
    ++calls;
    return canned_;
  }
  HttpRequest last;
  int calls = 0;

private:
  HttpResponse canned_;
};
} // namespace

TEST(NetInjection, SendDispatchesToInjectedClientAndRoundTrips) {
  cvc::app app;
  HttpResponse canned;
  canned.ok = true;
  canned.status = 200;
  canned.body = "canned-body";
  canned.headers = {"Content-Type: application/json"};
  canned.canonical_url = "http://example/final";
  auto *fake = new FakeClient(canned);
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));

  HttpRequest req;
  req.url = "http://example/x";
  req.method = "PUT";
  req.headers = {"Authorization: Bearer tok"};
  req.body = "sent";
  const HttpResponse r = cvc::net::send(app, req);

  EXPECT_EQ(fake->calls, 1);
  EXPECT_EQ(fake->last.url, "http://example/x");
  EXPECT_EQ(fake->last.method, "PUT");
  EXPECT_EQ(fake->last.body, "sent");
  ASSERT_EQ(fake->last.headers.size(), 1u);
  EXPECT_EQ(fake->last.headers[0], "Authorization: Bearer tok");
  // response round-trips untouched
  EXPECT_TRUE(r.ok);
  EXPECT_EQ(r.status, 200);
  EXPECT_EQ(r.body, "canned-body");
  EXPECT_EQ(r.canonical_url, "http://example/final");
  ASSERT_EQ(r.headers.size(), 1u);
  EXPECT_EQ(r.headers[0], "Content-Type: application/json");
}

TEST(NetInjection, NullptrRestoresCompiledDefault) {
  cvc::app app;
  {
    HttpResponse canned;
    canned.ok = true;
    canned.status = 222;
    cvc::net::set_http_client(app, std::make_unique<FakeClient>(canned));
    HttpRequest req;
    req.url = "http://example/y";
    EXPECT_EQ(cvc::net::send(app, req).status, 222); // the fake answers
  }
  cvc::net::set_http_client(app, nullptr);
  // The default is back: without a live server a real backend errors and a null backend reports "no
  // backend" — either way it is NOT the fake's 222.
  HttpRequest req;
  req.url = "http://127.0.0.1:1/nope";
  EXPECT_NE(cvc::net::send(app, req).status, 222);
}

namespace {
HttpResponse status_reply(long status) {
  HttpResponse r;
  r.ok = true;
  r.status = status;
  return r;
}
long status_of(cvc::app &app) {
  HttpRequest req;
  req.url = "http://example/which";
  return cvc::net::send(app, req).status;
}
} // namespace

// Each app sends through its own client: a fake set on one is never seen by the other, made in
// either order.
TEST(NetInjection, TwoAppsKeepTheirOwnClientsInBothOrders) {
  for (int order = 0; order < 2; ++order) {
    cvc::app a, b;
    cvc::app &first = order == 0 ? a : b;
    cvc::app &second = order == 0 ? b : a;
    cvc::net::set_http_client(first, std::make_unique<FakeClient>(status_reply(201)));
    cvc::net::set_http_client(second, std::make_unique<FakeClient>(status_reply(202)));
    EXPECT_EQ(status_of(first), 201);
    EXPECT_EQ(status_of(second), 202);
    cvc::net::set_http_client(first, nullptr); // one app's restore leaves the other's fake
    EXPECT_NE(status_of(first), 201);
    EXPECT_EQ(status_of(second), 202);
  }
}

// Apps on threads at once, each with its own fake: every send reaches its own app's.
TEST(NetInjection, AppsOnThreadsAtOnceSendThroughTheirOwnClients) {
  constexpr int kApps = 4;
  std::atomic<int> wrong{0};
  std::vector<std::thread> threads;
  for (int i = 0; i < kApps; ++i)
    threads.emplace_back([i, &wrong] {
      cvc::app app;
      cvc::net::set_http_client(app, std::make_unique<FakeClient>(status_reply(300 + i)));
      for (int k = 0; k < 50; ++k)
        if (status_of(app) != 300 + i)
          ++wrong;
    });
  for (std::thread &t : threads)
    t.join();
  EXPECT_EQ(wrong.load(), 0);
}

// A later app, made once another is gone, starts with the compiled default, not the fake.
TEST(NetInjection, LaterAppStartsWithTheDefaultClient) {
  {
    cvc::app app;
    cvc::net::set_http_client(app, std::make_unique<FakeClient>(status_reply(222)));
    EXPECT_EQ(status_of(app), 222);
  }
  cvc::app later;
  HttpRequest req;
  req.url = "http://127.0.0.1:1/nope";
  EXPECT_NE(cvc::net::send(later, req).status, 222);
}

// A client taken from an app (cvc::net::http_client) sends as the app does, and keeps answering
// once the app has replaced it.
TEST(NetInjection, ClientTakenFromAnAppOutlivesItsReplacement) {
  cvc::app app;
  cvc::net::set_http_client(app, std::make_unique<FakeClient>(status_reply(203)));
  const std::shared_ptr<cvc::net::HttpClient> taken = cvc::net::http_client(app);
  cvc::net::set_http_client(app, std::make_unique<FakeClient>(status_reply(204)));
  HttpRequest req;
  req.url = "http://example/z";
  EXPECT_EQ(cvc::net::send(*taken, req).status, 203);
  EXPECT_EQ(status_of(app), 204);
}

// The dispatcher normalizes every request so both backends see one canonical form
// (backend-agnostic, so an injected fake observes exactly what a real transport would).
TEST(NetNormalize, DefaultsMethodDropsGetHeadBodyAndRejectsInvalid) {
  cvc::app app;
  HttpResponse canned;
  canned.ok = true;
  canned.status = 200;
  auto *fake = new FakeClient(canned);
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));

  { // an empty method becomes GET (the documented default), made explicit for both backends
    HttpRequest req;
    req.url = "http://x/";
    const HttpResponse r = cvc::net::send(app, req);
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(fake->last.method, "GET");
  }
  { // a GET carrying a body: the body is stripped before dispatch (XHR would drop it anyway)
    HttpRequest req;
    req.url = "http://x/";
    req.method = "GET";
    req.body = "payload";
    cvc::net::send(app, req);
    EXPECT_TRUE(fake->last.body.empty()) << "GET body should be dropped";
  }
  { // HEAD (case-insensitive) likewise carries no body
    HttpRequest req;
    req.url = "http://x/";
    req.method = "head";
    req.body = "payload";
    cvc::net::send(app, req);
    EXPECT_TRUE(fake->last.body.empty()) << "HEAD body should be dropped";
  }
  { // a body-bearing verb keeps its body untouched
    HttpRequest req;
    req.url = "http://x/";
    req.method = "POST";
    req.body = "payload";
    cvc::net::send(app, req);
    EXPECT_EQ(fake->last.method, "POST");
    EXPECT_EQ(fake->last.body, "payload");
  }
  { // an out-of-token method is rejected at the facade — the backend is never reached
    const int before = fake->calls;
    HttpRequest req;
    req.url = "http://x/";
    req.method = "BAD VERB"; // contains a space
    const HttpResponse r = cvc::net::send(app, req);
    EXPECT_FALSE(r.ok);
    EXPECT_FALSE(r.error.empty());
    EXPECT_EQ(fake->calls, before) << "invalid method must short-circuit before dispatch";
  }
  { // a method too long for the wasm requestMethod buffer (32 bytes) is rejected uniformly
    HttpRequest req;
    req.url = "http://x/";
    req.method = std::string(40, 'A');
    EXPECT_FALSE(cvc::net::send(app, req).ok);
  }
}

// --- the compiled backend, end to end against localhost ----------------------------------------

namespace {
// Binds an OS-assigned port on 127.0.0.1, serves ONE connection a fixed 200 with two headers and a
// body, then closes. Enough to exercise the curl backend's status + response-header capture.
class OneShotServer {
public:
  OneShotServer()
      : acceptor_(io_,
                  boost::asio::ip::tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 0)) {
    port_ = acceptor_.local_endpoint().port();
    thread_ = std::thread([this] {
      boost::asio::ip::tcp::socket sock(io_);
      boost::system::error_code ec;
      acceptor_.accept(sock, ec);
      if (ec)
        return;
      char buf[4096];
      const std::size_t got = sock.read_some(boost::asio::buffer(buf), ec); // request line/headers
      const bool is_head = std::string(buf, ec ? 0 : got).rfind("HEAD ", 0) == 0;
      const std::string body = "hi-from-localhost";
      std::string reply = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nX-Test: abc\r\n"
                          "Content-Length: " +
                          std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n";
      // A standards-compliant HEAD reply carries the headers + Content-Length but NO body — exactly
      // the case that hangs a curl backend which set CUSTOMREQUEST=HEAD without CURLOPT_NOBODY.
      if (!is_head)
        reply += body;
      boost::asio::write(sock, boost::asio::buffer(reply), ec);
      sock.shutdown(boost::asio::ip::tcp::socket::shutdown_both, ec);
    });
  }
  ~OneShotServer() {
    if (thread_.joinable())
      thread_.join();
  }
  unsigned short port() const { return port_; }

private:
  boost::asio::io_context io_;
  boost::asio::ip::tcp::acceptor acceptor_;
  unsigned short port_ = 0;
  std::thread thread_;
};

bool header_present(const std::vector<std::string> &lines, const std::string &needle) {
  for (const std::string &l : lines)
    if (l.find(needle) != std::string::npos)
      return true;
  return false;
}
} // namespace

TEST(NetCurlBackend, CapturesStatusAndResponseHeaders) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "built without an HTTP backend";
  cvc::app app;
  OneShotServer server;
  HttpRequest req;
  req.url = "http://127.0.0.1:" + std::to_string(server.port()) + "/x";
  const HttpResponse r = cvc::net::send(app, req);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.status, 200);
  EXPECT_EQ(r.body, "hi-from-localhost");
  // the NEW capture: response headers surfaced as "Name: value" lines, status line dropped
  EXPECT_TRUE(header_present(r.headers, "X-Test: abc")) << "response headers not captured";
  EXPECT_TRUE(header_present(r.headers, "Content-Type: text/plain"));
  for (const std::string &l : r.headers)
    EXPECT_NE(l.rfind("HTTP/", 0), 0u) << "status line should be dropped: " << l;
}

TEST(NetCurlBackend, HeadRequestReturnsPromptlyWithNoBody) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "built without an HTTP backend";
  cvc::app app;
  OneShotServer server;
  HttpRequest req;
  req.method = "HEAD";
  req.url = "http://127.0.0.1:" + std::to_string(server.port()) + "/x";
  req.timeout_secs = 5; // without CURLOPT_NOBODY curl would block on a body until this fires
  const auto start = std::chrono::steady_clock::now();
  const HttpResponse r = cvc::net::send(app, req);
  const auto elapsed = std::chrono::steady_clock::now() - start;
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.status, 200);
  EXPECT_TRUE(r.body.empty()) << "a HEAD response must not carry a body";
  EXPECT_TRUE(header_present(r.headers, "Content-Type: text/plain")) << "HEAD headers not captured";
  EXPECT_LT(elapsed, std::chrono::seconds(3)) << "HEAD hung — CURLOPT_NOBODY not set for HEAD";
}

TEST(NetCurlBackend, TransportFailureIsErrorNotThrow) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "built without an HTTP backend";
  cvc::app app;
  HttpRequest req;
  req.url = "http://127.0.0.1:1/nope"; // nothing listens on port 1
  const HttpResponse r = cvc::net::send(app, req);
  EXPECT_FALSE(r.ok);
  EXPECT_FALSE(r.error.empty());
}

namespace {
// Binds an OS-assigned port on 127.0.0.1, accepts ONE connection, reads its request, and answers
// nothing until released (or 40 s pass): a request to it stalls in the middle of its transfer.
class StallingServer {
public:
  StallingServer()
      : acceptor_(io_,
                  boost::asio::ip::tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 0)) {
    port_ = acceptor_.local_endpoint().port();
    thread_ = std::thread([this] {
      boost::asio::ip::tcp::socket sock(io_);
      boost::system::error_code ec;
      acceptor_.accept(sock, ec);
      if (ec)
        return;
      char buf[4096];
      sock.read_some(boost::asio::buffer(buf), ec);
      asked_ = true;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_for(lock, std::chrono::seconds(40), [this] { return released_; });
      }
      const std::string reply =
          "HTTP/1.1 200 OK\r\nContent-Length: 4\r\nConnection: close\r\n\r\nlate";
      boost::asio::write(sock, boost::asio::buffer(reply), ec);
      sock.shutdown(boost::asio::ip::tcp::socket::shutdown_both, ec);
    });
  }
  ~StallingServer() {
    release();
    if (thread_.joinable())
      thread_.join();
  }
  void release() {
    std::lock_guard<std::mutex> lock(mutex_);
    released_ = true;
    cv_.notify_all();
  }
  std::string url() const { return "http://127.0.0.1:" + std::to_string(port_) + "/stall"; }
  bool asked() const { return asked_; }

private:
  boost::asio::io_context io_;
  boost::asio::ip::tcp::acceptor acceptor_;
  unsigned short port_ = 0;
  std::atomic<bool> asked_{false};
  std::mutex mutex_;
  std::condition_variable cv_;
  bool released_ = false;
  std::thread thread_;
};
} // namespace

// A request whose cancel predicate turns true stops its transfer within about a second (libcurl
// asks its progress callback about once a second while it waits), not at the server's delay or
// the request's timeout, and the reply says it was cancelled. One cancelled before it goes is
// never made.
TEST(NetCurlBackend, ACancelledRequestStopsItsTransfer) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "built without an HTTP backend";
  cvc::app app; // its client is the compiled backend
  {
    StallingServer server;
    std::atomic<bool> cancel{false};
    HttpRequest req;
    req.url = server.url();
    // Far past the cancel: on a loaded machine libcurl's once-a-second check can come seconds late
    // (seen once: the 8 s it had then ran out 3.7 s after the cancel, the sender starved).
    req.timeout_secs = 30;
    req.cancelled = [&cancel] { return cancel.load(); };
    HttpResponse r;
    std::thread sender([&] { r = cvc::net::send(app, req); });
    const auto asked_by = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!server.asked() && std::chrono::steady_clock::now() < asked_by)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    EXPECT_TRUE(server.asked());
    const auto cancelled_at = std::chrono::steady_clock::now();
    cancel = true;
    sender.join();
    const double took =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - cancelled_at).count();
    server.release();
    std::printf("[ cancel ] the transfer ended %.3f s after its cancel\n", took);
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.error, "cvc::net: cancelled");
    EXPECT_LT(took, 10.0) << "the transfer ran on to the server's reply or its timeout";
  }
  HttpRequest early;
  early.url = "http://127.0.0.1:1/never"; // nothing listens: a request made would fail to connect
  early.cancelled = [] { return true; };
  EXPECT_EQ(cvc::net::send(app, early).error, "cvc::net: cancelled");
}

#ifdef CVC_HTTP_TEST_TLS
// ── A client's own CA (make_http_client's ca_pem) ──

namespace {
cvc_test::LocalHttpsServer::Handler answer_ok() {
  return [](const cvc_test::LocalHttpsServer::Request &) {
    cvc_test::LocalHttpsServer::Reply r;
    r.body = "ok";
    return r;
  };
}
} // namespace

// Its CA is the CA alone: a server it signed answers, and one signed by another CA is refused.
TEST(NetCurlBackend, AClientsOwnCaIsTheCaAlone) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "no HTTP backend";
  if (std::getenv("CVC_TEST_CURL_CANT_TAKE_CA"))
    GTEST_SKIP() << "this libcurl can't take a CA from memory (the next case's run)";
  const cvc_test::TlsIdentity id = cvc_test::make_localhost_identity();
  cvc_test::LocalHttpsServer server(id, answer_ok());
  cvc::net::HttpRequest req;
  req.url = server.url("/own");
  std::string why;
  const std::unique_ptr<cvc::net::HttpClient> own = cvc::net::make_http_client({id.ca_pem}, &why);
  ASSERT_TRUE(own) << why;
  const cvc::net::HttpResponse r = own->send(req);
  EXPECT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.status, 200);
  EXPECT_EQ(r.body, "ok");
  const std::unique_ptr<cvc::net::HttpClient> other =
      cvc::net::make_http_client({cvc_test::make_localhost_identity().ca_pem}, &why);
  ASSERT_TRUE(other) << why;
  EXPECT_FALSE(other->send(req).ok) << "another CA's client trusts nothing this one signed";
  EXPECT_EQ(server.asked("/own"), 1u);
}

// Where libcurl's TLS can't take a CA from memory, a request with the client's own CA fails,
// saying why, and is never made: it never verifies against the default bundle instead. ctest
// net_http_client_gnutls_ca runs it with the system's GnuTLS libcurl (with_gnutls_curl.py); a
// GnuTLS libcurl that does take one must keep it the CA alone.
TEST(NetCurlBackend, AClientsOwnCaIsRefusedWhereLibcurlCantTakeIt) {
  if (!std::getenv("CVC_TEST_CURL_CANT_TAKE_CA"))
    GTEST_SKIP() << "run by ctest net_http_client_gnutls_ca (with_gnutls_curl.py)";
  ASSERT_TRUE(cvc::net::have_http_backend());
  const cvc_test::TlsIdentity id = cvc_test::make_localhost_identity();
  cvc_test::LocalHttpsServer server(id, answer_ok());
  cvc::net::HttpRequest req;
  req.url = server.url("/own");
  std::string why;
  const std::unique_ptr<cvc::net::HttpClient> own = cvc::net::make_http_client({id.ca_pem}, &why);
  ASSERT_TRUE(own) << why;
  const cvc::net::HttpResponse r = own->send(req);
  if (!r.ok) {
    EXPECT_NE(r.error.find("can't verify against the client's own CA certificates"),
              std::string::npos)
        << r.error;
    EXPECT_EQ(server.asked("/own"), 0u) << "no request was made";
  } else {
    std::printf("this libcurl takes a CA from memory: checking it is the CA alone\n");
    const std::unique_ptr<cvc::net::HttpClient> other =
        cvc::net::make_http_client({cvc_test::make_localhost_identity().ca_pem}, &why);
    ASSERT_TRUE(other) << why;
    EXPECT_FALSE(other->send(req).ok);
  }
}
#endif // CVC_HTTP_TEST_TLS

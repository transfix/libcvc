#ifndef CVC_NET_HTTP_CLIENT_H
#define CVC_NET_HTTP_CLIENT_H

// cvc::net — a small, synchronous HTTP client facade (roadmap §13.x).
//
// One transport-neutral interface (HttpClient::send) with TWO interchangeable backends chosen at
// CONFIGURE time, never at the call site:
//   - libcurl            on native builds        (CVC_NET_HAVE_CURL)
//   - Emscripten fetch    on wasm/Emscripten builds (CVC_NET_HAVE_FETCH)
//   - a NullHttpClient    when neither is compiled  (send() reports "no backend")
// so a caller writes the SAME code on both targets and the right transport is linked. Ariadne's
// http(s):// URI handler (ariadne/uri_http.cpp) and the §13.9 HTTP cache are both thin adapters
// over this — that is why they work identically native and in the browser.
//
// SYNCHRONY: send() BLOCKS until the full (capped) response body is buffered or an error occurs,
// and returns by value. This matches Ariadne's synchronous resolve()/store() contract, so those
// need no async path. On native, libcurl blocks naturally. On wasm the fetch backend issues an
// async emscripten_fetch and spins on emscripten_sleep(0) — which only returns synchronously when
// the EXECUTABLE is linked with -sASYNCIFY (the demo gallery) or runs off the main thread on a
// -pthread build; see src/cvc/net/http_client_fetch.cpp and the CMake note. This is a LINK
// requirement of the wasm executable, not a property of this interface.
//
// NOT BLOCKING: start() is the other entry. Where the transport can (the browser's fetch in a build
// without threads: starts_async()), it issues the request and returns at once, and the reply comes
// later through a callback, from the browser's event loop on the calling thread. Everywhere else it
// sends in place, calls back before it returns, and is as blocking as send(). Ariadne's network
// verbs use it (docs/ARIADNE.md 10.2), so a page's frame loop does not wait on their requests.
//
// This header is deliberately dependency-light (only <cstddef>/<functional>/<memory>/<string>/
// <vector>) and knows nothing about curl, Emscripten, or Ariadne — the dependency arrows point INTO
// cvc::net.
//
// PER APP: the client requests go through is the app's own (cvc::app), made from the compiled
// backend at its first use, so a test's fake on one app is never seen by another.

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace net {

// One HTTP request. `method` empty means the backend's default verb (GET). `headers` are verbatim
// "Name: value" lines (the libcurl slist / fetch convention preserved end to end) — a host injects
// auth here. `body` is empty for a GET; a non-empty body is sent with `method` (e.g. PUT/POST).
// `follow_redirects` is decided by the CALLER (a credentialed request should not auto-follow — see
// uri_http.cpp), never baked into the transport. `max_bytes` caps the response's body, as the
// caller gets it (after any Content-Encoding is decoded: natively the transport asks for gzip and
// deflate and decodes them, as a browser does, where its libcurl has zlib), so a chatty endpoint
// cannot OOM the process: a
// body past it fails the reply (ok false, `error` saying so, `status` and `headers` as they came,
// no `body`). A Content-Length past it fails before the body is read, and the curl backend aborts
// the transfer as the count passes it; the browser's fetch stops reading the stream there.
struct HttpRequest {
  std::string url;
  std::string method;                          // "" => GET
  std::vector<std::string> headers;            // verbatim "Name: value" request-header lines
  std::string body;                            // empty for a bodyless GET
  bool follow_redirects = true;                // caller policy; the transport just obeys it
  std::size_t max_bytes = 64u * 1024u * 1024u; // response-size cap (64 MiB)
  long connect_timeout_secs = 10;
  long timeout_secs = 30;
  long max_redirects = 5;
  std::string user_agent = "cvc-net/1";
  // Asked before the request is made and about once a second while it is in flight, on the thread
  // sending it (native): once it returns true the transfer is aborted, and the reply is a transport
  // failure (ok false, `error` "cvc::net: cancelled"). Empty: never. A blocking caller whose wait
  // someone else may end (an async call's kernel: its call's cancelled()) passes one. The
  // browser's fetch ignores it.
  std::function<bool()> cancelled;
  // Asked, on the thread sending it, with each address (an IPv4 or IPv6 address, as text) the
  // URL's host resolved to, before connecting there: "" lets it connect, anything else refuses
  // that address, and when none is left the reply is a transport failure whose `error` is the
  // last refusal. Only a transport that checks_addresses() honours it, and it then reaches the
  // host directly, past any proxy. Empty: none. send(req, policy) sets it for a request (and each
  // hop) that `allow https://*` alone admits (NetPolicy::allows_request).
  std::function<std::string(const std::string &address)> address_refusal;
};

// One HTTP response. `ok` means the TRANSPORT succeeded (a request was made and a reply received) —
// NOT that the HTTP status was 2xx. A caller inspects `status` itself: this facade never treats a
// 4xx/5xx (or a 304) as a transport error, precisely so the HTTP cache can act on a 304 and an
// adapter can map ">= 400" to failure on its own terms. `headers` are the FINAL response's header
// lines ("Name: value", status line and blank line dropped) — the validators (ETag/Last-Modified/
// Cache-Control) the cache reads. `canonical_url` is the effective post-redirect URL (best-effort
// on wasm, where the browser exposes no effective URL — it falls back to the request URL). On a
// transport failure `ok` is false and `error` is non-empty.
struct HttpResponse {
  bool ok = false;
  long status = 0; // HTTP status code; 0 if the transport never got a reply
  std::string body;
  std::string canonical_url;
  std::vector<std::string> headers; // final-response header lines "Name: value"
  std::string error;                // non-empty transport/setup error text when !ok
};

// What start() calls with the reply: once, unless the transfer is aborted first.
using HttpDone = std::function<void(HttpResponse)>;

// A request start() has issued and not yet answered. abort() ends it: once abort() has returned,
// its HttpDone is not called (nor ever was, if it had not been yet), and what it captured is
// released. Call it on the thread that started the transfer (the browser's main thread).
// Idempotent, and a no-op once the reply has been delivered. The transport keeps a transfer in
// flight alive itself; dropping the handle neither aborts it nor stops the reply.
class HttpTransfer {
public:
  virtual ~HttpTransfer() = default;
  virtual void abort() = 0;
};

// The transport interface. One synchronous, non-throwing call: a network error is reported through
// HttpResponse.ok/error, never as an exception (send() runs inside resolve()/store()'s barrier, but
// callers must be able to rely on a value either way).
class HttpClient {
public:
  virtual ~HttpClient() = default;
  virtual HttpResponse send(const HttpRequest &req) = 0;
  // Issue `req` and call `done` with the reply. A transport that starts_async() returns a handle at
  // once and calls `done` later, from the event loop of the calling thread. The default sends in
  // place (send()), calls `done` before it returns, and returns null.
  virtual std::shared_ptr<HttpTransfer> start(const HttpRequest &req, HttpDone done);
  // Whether start() returns before the reply arrives (the browser's fetch in a build without
  // threads). A caller on a frame loop's thread uses start() where this holds, never send().
  virtual bool starts_async() const { return false; }
  // Whether this is a real transport (false only for the no-backend NullHttpClient). Lets a host
  // ask "was an HTTP backend compiled in?" without special-casing the null build. See
  // have_http_backend.
  virtual bool is_real() const { return true; }
  // Whether the transport follows redirects itself whatever follow_redirects says (the browser's
  // fetch). A policy-checked send cannot see those hops; see send(req, policy).
  virtual bool follows_redirects_itself() const { return false; }
  // Whether the transport honours HttpRequest::address_refusal (libcurl's does). A request the
  // policy admits for public addresses only is refused through one that does not.
  virtual bool checks_addresses() const { return false; }
  // Whether the browser's same-origin rule holds for this transport's requests (the browser's
  // fetch): a reply from another origin that sends no CORS headers fails with no status, and the
  // caller never sees it. Such a host reaches those through a relay on its own origin
  // (cvc/ariadne/media.h, docs/roadmap/ARIADNE_SHELL_SH18b.md 8).
  virtual bool keeps_same_origin_rule() const { return false; }
};

// Send `req` through `app`'s client (the compiled backend, or one a host injected via
// set_http_client). Thread-safe: the current client is captured under a lock so a concurrent
// set_http_client cannot pull it out from under an in-flight call. This is the primary entry — the
// http URI handler and the cache both call it.
HttpResponse send(cvc::app &app, const HttpRequest &req);

class NetPolicy; // net_policy.h

// send(), checked against `policy`: a request whose URL's origin the policy does not allow is not
// made, and the reply says so (ok false, status 0, `error` naming the origin). One that
// `allow https://*` alone admits goes only to public addresses (its address_refusal, which the
// transport must honour; through one that does not, it is refused), the hops too. Redirects are
// followed here rather than by the transport, each hop checked the same way: a hop to an origin
// the policy does not allow ends the request with that error, and a hop to another origin drops
// the Authorization, Cookie and Proxy-Authorization headers. 303, and 301/302 after a POST, turn
// into a bodyless GET, as browsers do; 307/308 keep the method and body. In a browser
// (follows_redirects_itself) the browser follows them and only the first URL is checked; CORS and
// the browser's own rule of dropping Authorization on a cross-origin hop bound the rest.
HttpResponse send(cvc::app &app, const HttpRequest &req, const NetPolicy &policy);

// start() through `app`'s client: send(app, req) without blocking where the client
// starts_async(). `done` gets the reply send(app, req) would return. A request refused before it is
// made (an invalid method) is answered before start() returns, and the handle is null then. A
// transfer in flight keeps the client it started on, whatever set_http_client does meanwhile.
std::shared_ptr<HttpTransfer> start(cvc::app &app, const HttpRequest &req, HttpDone done);

// start(), checked against `policy` as send(app, req, policy) is: the URL and, where the transport
// does not follow redirects itself, each hop (each one started in turn; abort() ends whichever is
// in flight). `policy` is kept until the reply.
std::shared_ptr<HttpTransfer> start(cvc::app &app, const HttpRequest &req,
                                    std::shared_ptr<const NetPolicy> policy, HttpDone done);

// Whether `app`'s client starts_async() (an injected one included).
bool http_starts_async(cvc::app &app);
// Whether `app`'s client keeps_same_origin_rule() (an injected one included).
bool http_keeps_same_origin_rule(cvc::app &app);

// `app`'s current client: the compiled backend (made at the first use), or the one set_http_client
// gave it. Work on a thread that may outlive the app (a download) takes it while it holds the app
// and sends through it afterwards, with the two below.
std::shared_ptr<HttpClient> http_client(cvc::app &app);
// send(app, req) and send(app, req, policy) through `client`: the same normalizing and policy
// checks, on the client given.
HttpResponse send(HttpClient &client, const HttpRequest &req);
HttpResponse send(HttpClient &client, const HttpRequest &req, const NetPolicy &policy);

// The value of the first response-header line named `name` (case-insensitive), trimmed; "" when
// there is none.
std::string response_header(const std::vector<std::string> &lines, const std::string &name);

// Replace `app`'s client — the seam a HOST or a TEST uses to inject a fake transport (canned
// responses, request capture) with no live network. Pass nullptr to restore the compiled default
// backend. Thread-safe; typically called once at setup, before concurrent send()s. Another app's
// client is not touched.
void set_http_client(cvc::app &app, std::unique_ptr<HttpClient> client);

// How a client make_http_client makes is set up, beyond the compiled backend's defaults.
struct HttpClientOptions {
  // PEM certificates that https servers are verified against, in place of the system's: a test's
  // own certificate authority, or a closed deployment's. Empty: the system's, as the default
  // client verifies.
  std::string ca_pem;
};

// A client of the compiled backend set up as `options` says, for set_http_client: a test that
// serves https with a certificate it made, or a host told to trust a certificate authority of its
// own. Null, with `error` (when given) saying why, when this build's backend cannot do what is
// asked: the browser's fetch decides what it trusts itself, and a libcurl older than 7.77 takes no
// certificate from memory. A build with no backend gives its null client.
std::unique_ptr<HttpClient> make_http_client(const HttpClientOptions &options,
                                             std::string *error = nullptr);

// Whether a REAL HTTP backend is compiled into this build (curl or fetch) — i.e. whether the
// default client can actually make requests. Independent of any injected client. Ariadne's
// have_http_uri_handler() forwards to this.
bool have_http_backend();

// Parse an HTTP response-header BLOB (header lines joined by CRLF or LF, as Emscripten's
// emscripten_fetch_get_response_headers returns) into individual "Name: value" lines, dropping the
// "HTTP/… <status>" status line(s) and blank lines — matching the line form the curl backend
// produces. Exposed (and pure) so it is unit-testable on native, where the fetch backend never
// runs.
std::vector<std::string> parse_response_header_blob(const std::string &blob);

} // namespace net
} // namespace cvc

#endif // CVC_NET_HTTP_CLIENT_H

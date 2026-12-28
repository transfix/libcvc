// cvc::net — the libcurl transport (native builds). Compiled only when CVC_NET_HAVE_CURL is defined
// (the CMake find_package(CURL) path); otherwise this TU is empty and another backend supplies
// make_default_backend(). The curl setup here was lifted verbatim from ariadne/uri_http.cpp when
// the http handler was refactored onto cvc::net, with three deliberate changes for the facade
// contract:
//   - CURLOPT_FAILONERROR is NOT set, so a >= 400 (or a 304) comes back as ok=true with its status.
//     The caller judges status (a cache must SEE a 304; the Ariadne adapter re-imposes >= 400 as an
//     error).
//   - response headers + status are captured into HttpResponse (the cache reads the validators).
//   - the response-size cap and redirect-following are per-request (HttpRequest), not file-global.

#include <cvc/net/http_client.h>

#ifdef CVC_NET_HAVE_CURL

#include "http_backends.h"

#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <curl/curl.h>
#include <memory>
#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
namespace net {
namespace {

// libcurl's global init is not thread-safe on its first call; do it exactly once before any easy
// handle. libcurl's global state is the process's, one whatever the number of apps, so this flag
// is not per app (each app's client is: http_client.cpp). It is libcvc's one flag for it: the
// WebSocket client calls it too (detail::curl_global_init_once). curl_global_cleanup is
// intentionally not called: an app's transfer may still be running on a thread as another app goes.
void ensure_curl_global() {
  static std::once_flag once;
  std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

// The response accumulator plus its per-request cap (write_cb has no other way to see max_bytes).
// libcurl hands it the body decoded (CURLOPT_ACCEPT_ENCODING), so the cap counts what the caller
// gets.
struct WriteCtx {
  std::string *out;
  std::size_t cap;
  bool too_long = false;
};

// Accumulate the body, refusing to grow past the cap (returning < the offered size makes libcurl
// abort the transfer with CURLE_WRITE_ERROR; send() then says the body was too long).
std::size_t write_cb(char *ptr, std::size_t size, std::size_t nmemb, void *userdata) {
  auto *w = static_cast<WriteCtx *>(userdata);
  const std::size_t n = size * nmemb;
  if (w->out->size() + n > w->cap) {
    w->too_long = true;
    return 0;
  }
  w->out->append(ptr, n);
  return n;
}

// Whether `line` starts with `prefix`, ignoring case.
bool starts_ieq(const std::string &line, const char *prefix) {
  for (std::size_t i = 0; prefix[i]; ++i)
    if (i >= line.size() || std::tolower(static_cast<unsigned char>(line[i])) !=
                                std::tolower(static_cast<unsigned char>(prefix[i])))
      return false;
  return true;
}

// The header lines' destination, and what a Content-Length is checked against.
struct HeaderCtx {
  std::vector<std::string> *out;
  std::size_t cap;
  bool head = false;     // a HEAD: its Content-Length promises no body
  long status = 0;       // the response's, from its status line
  bool too_long = false; // its Content-Length passed `cap`
};

// Capture response header lines. libcurl calls this once per header line per hop (including the
// "HTTP/…" status line and the terminating blank line). Clearing on each status line leaves only
// the FINAL response's headers after all redirects; the status/blank lines themselves are dropped,
// so the vector matches parse_response_header_blob's "Name: value" form. A Content-Length past the
// cap, on a response whose body the caller would get, ends the transfer before the body is read
// (a short return: CURLE_WRITE_ERROR).
std::size_t header_cb(char *buf, std::size_t size, std::size_t nitems, void *userdata) {
  auto *h = static_cast<HeaderCtx *>(userdata);
  const std::size_t n = size * nitems;
  std::string line(buf, n);
  while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
    line.pop_back();
  if (line.rfind("HTTP/", 0) == 0) {
    h->out->clear(); // a new (final) response begins — drop the earlier hop's headers
    const std::size_t sp = line.find(' ');
    h->status = sp == std::string::npos ? 0 : std::strtol(line.c_str() + sp + 1, nullptr, 10);
    return n;
  }
  if (line.empty())
    return n;
  const long st = h->status;
  const bool has_body = !h->head && st >= 200 && st != 204 && st != 304 && (st < 300 || st >= 400);
  if (has_body && starts_ieq(line, "Content-Length:")) {
    const unsigned long long length = std::strtoull(line.c_str() + 15, nullptr, 10);
    if (length > h->cap) {
      h->out->push_back(std::move(line));
      h->too_long = true;
      return 0;
    }
  }
  h->out->push_back(std::move(line));
  return n;
}

// RAII owners so the easy handle and the header list are freed on EVERY exit path, including a
// std::bad_alloc thrown while building a std::string between perform and cleanup.
using EasyHandle = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
using HeaderList = std::unique_ptr<struct curl_slist, decltype(&curl_slist_free_all)>;

// Build a libcurl header list into *out (nullptr for an empty list). FAIL-CLOSED: on an allocation
// failure it frees the partial list and returns false, so the caller aborts rather than silently
// sending the request WITHOUT the auth header (curl_slist_append returns NULL without freeing the
// list it was given).
bool build_header_list(const std::vector<std::string> &lines, struct curl_slist **out) {
  struct curl_slist *list = nullptr;
  for (const std::string &line : lines) {
    struct curl_slist *next = curl_slist_append(list, line.c_str());
    if (!next) {
      curl_slist_free_all(list);
      *out = nullptr;
      return false;
    }
    list = next;
  }
  *out = list;
  return true;
}

// Case-insensitive ASCII equality of a method token against a literal (HEAD/GET tests).
bool method_ieq(const std::string &m, const char *lit) {
  std::size_t i = 0;
  for (; i < m.size() && lit[i]; ++i) {
    char a = m[i], b = lit[i];
    if (a >= 'a' && a <= 'z')
      a = static_cast<char>(a - 32);
    if (b >= 'a' && b <= 'z')
      b = static_cast<char>(b - 32);
    if (a != b)
      return false;
  }
  return i == m.size() && lit[i] == '\0';
}

// Is a header named `name` already present (case-insensitive) among the "Name: value" lines?
bool has_header(const std::vector<std::string> &lines, const std::string &name) {
  for (const std::string &line : lines) {
    if (line.size() <= name.size() || line[name.size()] != ':')
      continue;
    bool match = true;
    for (std::size_t i = 0; i < name.size(); ++i) {
      char a = line[i], b = name[i];
      if (a >= 'A' && a <= 'Z')
        a = static_cast<char>(a + 32);
      if (b >= 'A' && b <= 'Z')
        b = static_cast<char>(b + 32);
      if (a != b) {
        match = false;
        break;
      }
    }
    if (match)
      return true;
  }
  return false;
}

// The progress callback: non-zero aborts the transfer (CURLE_ABORTED_BY_CALLBACK) once the request
// is cancelled (HttpRequest::cancelled). libcurl calls it often while data moves, and about once a
// second while it waits. A predicate that throws cancels too: nothing may unwind through libcurl.
int xferinfo_cb(void *clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
  try {
    const HttpRequest &req = *static_cast<const HttpRequest *>(clientp);
    return req.cancelled && req.cancelled() ? 1 : 0;
  } catch (...) {
    return 1;
  }
}

// HttpRequest::address_refusal over libcurl: its open-socket callback, asked with each address
// before a socket is made for it. A refused one gets no socket, so libcurl goes on to the host's
// next address, and the transfer fails once none is left; `why` keeps the last refusal for the
// reply. A refusal that throws refuses too.
struct AddressCheck {
  const HttpRequest *req = nullptr;
  std::string why;
};

curl_socket_t open_checked(void *clientp, curlsocktype, struct curl_sockaddr *a) {
  auto *check = static_cast<AddressCheck *>(clientp);
  char text[INET6_ADDRSTRLEN] = {0};
  const void *bytes = nullptr;
  if (a->family == AF_INET)
    bytes = &reinterpret_cast<const sockaddr_in *>(&a->addr)->sin_addr;
  else if (a->family == AF_INET6)
    bytes = &reinterpret_cast<const sockaddr_in6 *>(&a->addr)->sin6_addr;
  std::string refused;
  try {
    refused = bytes && inet_ntop(a->family, bytes, text, sizeof text)
                  ? check->req->address_refusal(text)
                  : std::string("cvc::net: an address that is not IPv4 or IPv6");
  } catch (...) {
    refused = "cvc::net: the address check failed";
  }
  if (!refused.empty()) {
    check->why = std::move(refused);
    return CURL_SOCKET_BAD;
  }
  return ::socket(a->family, a->socktype, a->protocol);
}

// Whether this libcurl decodes any Content-Encoding (zlib's gzip and deflate, brotli, zstd).
bool curl_decodes() {
  const curl_version_info_data *v = curl_version_info(CURLVERSION_NOW);
  long decoders = CURL_VERSION_LIBZ;
#if defined(CURL_VERSION_BROTLI)
  decoders |= CURL_VERSION_BROTLI;
#endif
#if defined(CURL_VERSION_ZSTD)
  decoders |= CURL_VERSION_ZSTD;
#endif
  return v && (v->features & decoders) != 0;
}

HttpResponse cancelled_response(const HttpRequest &req) {
  HttpResponse resp;
  resp.canonical_url = req.url;
  resp.error = "cvc::net: cancelled";
  return resp;
}

class CurlHttpClient : public HttpClient {
public:
  CurlHttpClient() = default;
  // `ca_pem`: the certificates https servers are verified against, in place of the system's
  // (HttpClientOptions::ca_pem); empty, the system's.
  explicit CurlHttpClient(std::string ca_pem) : ca_pem_(std::move(ca_pem)) {}

  HttpResponse send(const HttpRequest &req) override {
    if (req.cancelled && req.cancelled())
      return cancelled_response(req);
    HttpResponse resp;
    resp.canonical_url = req.url;

    ensure_curl_global();
    EasyHandle h(curl_easy_init(), &curl_easy_cleanup);
    if (!h) {
      resp.error = "cvc::net: could not init libcurl";
      return resp;
    }

    WriteCtx wc{&resp.body, req.max_bytes};
    HeaderCtx hc{&resp.headers, req.max_bytes};
    hc.head = method_ieq(req.method, "HEAD");
    curl_easy_setopt(h.get(), CURLOPT_URL, req.url.c_str());
    curl_easy_setopt(h.get(), CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(h.get(), CURLOPT_WRITEDATA, &wc);
    curl_easy_setopt(h.get(), CURLOPT_HEADERFUNCTION, header_cb);
    curl_easy_setopt(h.get(), CURLOPT_HEADERDATA, &hc);
    // Ask for, and decode, every encoding this libcurl has (gzip, deflate, ...), as a browser
    // does: the body is the same natively and in the browser, and max_bytes counts it decoded. A
    // libcurl with no decoder (one built without zlib) asks for none and passes a body through as
    // it came, rather than fail one a server encoded unasked.
    if (curl_decodes())
      curl_easy_setopt(h.get(), CURLOPT_ACCEPT_ENCODING, "");

    curl_easy_setopt(h.get(), CURLOPT_MAXREDIRS, req.max_redirects);
    curl_easy_setopt(h.get(), CURLOPT_CONNECTTIMEOUT, req.connect_timeout_secs);
    curl_easy_setopt(h.get(), CURLOPT_TIMEOUT, req.timeout_secs);
    // Thread-safe: no SIGALRM-based timeouts. NOTE: with NOSIGNAL the DNS-phase timeout needs an
    // async resolver — the curl recipe must build with the threaded resolver or c-ares
    // (CURL_VERSION_ASYNCHDNS), else a stalled DNS lookup ignores CONNECTTIMEOUT.
    curl_easy_setopt(h.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h.get(), CURLOPT_USERAGENT, req.user_agent.c_str());
    // A cancelled request stops its transfer (HttpRequest::cancelled): a kill or a host's shutdown
    // then waits about a second for its kernel, not for the server.
    curl_easy_setopt(h.get(), CURLOPT_XFERINFOFUNCTION, xferinfo_cb);
    curl_easy_setopt(h.get(), CURLOPT_XFERINFODATA, const_cast<HttpRequest *>(&req));
    curl_easy_setopt(h.get(), CURLOPT_NOPROGRESS, 0L);
#if defined(_WIN32) && LIBCURL_VERSION_NUM >= 0x074700
    // Windows has no CA bundle file for OpenSSL to find: verify against the system's certificate
    // store, as a browser there does (7.71.0+; Schannel builds use it already).
    if (ca_pem_.empty())
      curl_easy_setopt(h.get(), CURLOPT_SSL_OPTIONS, static_cast<long>(CURLSSLOPT_NATIVE_CA));
#endif
#if LIBCURL_VERSION_NUM >= 0x074D00
    // Certificates of the client's own (make_http_client): they alone, the bundle file and
    // directory and the system store left out. CURL_BLOB_COPY: curl keeps its own copy. A TLS
    // backend that can't take them from memory (GnuTLS and others, in some libcurls) refuses the
    // option: the request fails then, rather than verify against the bundle instead.
    if (!ca_pem_.empty()) {
      curl_blob blob{const_cast<char *>(ca_pem_.data()), ca_pem_.size(), CURL_BLOB_COPY};
      if (curl_easy_setopt(h.get(), CURLOPT_CAINFO_BLOB, &blob) != CURLE_OK) {
        const curl_version_info_data *v = curl_version_info(CURLVERSION_NOW);
        resp.error = std::string("cvc::net: this libcurl's TLS (") +
                     (v && v->ssl_version ? v->ssl_version : "unknown") +
                     ") can't verify against the client's own CA certificates";
        return resp;
      }
      curl_easy_setopt(h.get(), CURLOPT_CAINFO, static_cast<char *>(nullptr));
      curl_easy_setopt(h.get(), CURLOPT_CAPATH, static_cast<char *>(nullptr));
    }
#endif
    // NO CURLOPT_FAILONERROR: the facade reports a >= 400 (and a 304) with the status set, and the
    // CALLER decides what is an error — a cache must be able to see a 304.
    // CURLOPT_PROTOCOLS(_STR) are enum values, not macros — key the choice on the libcurl version
    // (the _STR forms arrived in 7.85.0; the LONG bitmask forms are deprecated there). http/https
    // only, for the request AND any redirect — an SSRF / local-file-exfil guard.
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(h.get(), CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(h.get(), CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
#else
    curl_easy_setopt(h.get(), CURLOPT_PROTOCOLS,
                     static_cast<long>(CURLPROTO_HTTP | CURLPROTO_HTTPS));
    curl_easy_setopt(h.get(), CURLOPT_REDIR_PROTOCOLS,
                     static_cast<long>(CURLPROTO_HTTP | CURLPROTO_HTTPS));
#endif
    curl_easy_setopt(h.get(), CURLOPT_FOLLOWLOCATION, req.follow_redirects ? 1L : 0L);

    // Body + method. Order matters: set the size BEFORE COPYPOSTFIELDS so libcurl copies exactly
    // body.size() bytes (it would otherwise strlen() the buffer and truncate an embedded NUL).
    // COPYPOSTFIELDS copies the body (no lifetime worry) and defaults the verb to POST;
    // CUSTOMREQUEST then overrides it to the requested method. (The facade has already dropped a
    // body for GET/HEAD and defaulted an empty method to GET, so req is canonical here.)
    if (!req.body.empty()) {
      curl_easy_setopt(h.get(), CURLOPT_POSTFIELDSIZE_LARGE,
                       static_cast<curl_off_t>(req.body.size()));
      curl_easy_setopt(h.get(), CURLOPT_COPYPOSTFIELDS, req.body.data());
    }
    // HEAD is driven by NOBODY, NOT by the CUSTOMREQUEST string: with CUSTOMREQUEST="HEAD" alone
    // libcurl sends HEAD but still waits for a response body that never comes, hanging until the
    // timeout. NOBODY sends a proper HEAD (fetch/XHR already does). GET is curl's default, so it
    // needs no override; any other verb goes through CUSTOMREQUEST.
    if (method_ieq(req.method, "HEAD")) {
      curl_easy_setopt(h.get(), CURLOPT_NOBODY, 1L);
    } else if (!method_ieq(req.method, "GET") && !req.method.empty()) {
      curl_easy_setopt(h.get(), CURLOPT_CUSTOMREQUEST, req.method.c_str());
    }

    // Keep native and the browser byte-identical on request headers. With a body set via
    // COPYPOSTFIELDS and no caller Content-Type, libcurl would auto-inject
    // "Content-Type: application/x-www-form-urlencoded" (and "Expect: 100-continue" for a >1KB
    // body) that the fetch backend never adds. Neutralize both with removers ("Name:" with no value
    // disables a curl auto-header) unless the caller set Content-Type themselves.
    std::vector<std::string> header_lines = req.headers;
    if (!req.body.empty()) {
      if (!has_header(header_lines, "Content-Type"))
        header_lines.emplace_back("Content-Type:"); // drop curl's default; neither backend adds one
      header_lines.emplace_back("Expect:");         // never use 100-continue (parity + latency)
    }

    struct curl_slist *raw_hdrs = nullptr;
    if (!build_header_list(header_lines, &raw_hdrs)) {
      resp.error = "cvc::net: out of memory building request headers";
      return resp;
    }
    HeaderList hdrs(raw_hdrs, &curl_slist_free_all);
    if (hdrs)
      curl_easy_setopt(h.get(), CURLOPT_HTTPHEADER, hdrs.get());

    // The addresses it may reach (HttpRequest::address_refusal), asked as each socket is made. A
    // proxy would be the address asked about instead of the host's, so such a request goes
    // direct ("" turns off the environment's proxy too).
    AddressCheck check{&req, {}};
    if (req.address_refusal) {
      curl_easy_setopt(h.get(), CURLOPT_OPENSOCKETFUNCTION, open_checked);
      curl_easy_setopt(h.get(), CURLOPT_OPENSOCKETDATA, &check);
      curl_easy_setopt(h.get(), CURLOPT_PROXY, "");
    }

    const CURLcode rc = curl_easy_perform(h.get());
    long status = 0;
    curl_easy_getinfo(h.get(), CURLINFO_RESPONSE_CODE, &status);
    resp.status = status;
    char *eff = nullptr;
    curl_easy_getinfo(h.get(), CURLINFO_EFFECTIVE_URL,
                      &eff); // post-redirect URL = the canonical id
    if (eff)
      resp.canonical_url = eff;
    if (rc == CURLE_ABORTED_BY_CALLBACK)
      return cancelled_response(req);
    if (wc.too_long || hc.too_long) { // status and headers as they came; no partial body
      resp.ok = false;
      resp.body.clear();
      resp.error = detail::body_too_long(req.max_bytes);
      return resp;
    }
    if (rc != CURLE_OK) {
      resp.ok = false;
      resp.error = !check.why.empty() && rc == CURLE_COULDNT_CONNECT
                       ? "cvc::net: refused: " + check.why
                       : std::string("cvc::net: ") + curl_easy_strerror(rc);
      return resp;
    }
    resp.ok = true;
    return resp;
  }

  bool checks_addresses() const override { return true; }

private:
  std::string ca_pem_;
};

} // namespace

namespace detail {
std::unique_ptr<HttpClient> make_default_backend() { return std::make_unique<CurlHttpClient>(); }
std::unique_ptr<HttpClient> make_backend(const HttpClientOptions &options, std::string *error) {
#if LIBCURL_VERSION_NUM < 0x074D00
  if (!options.ca_pem.empty()) {
    if (error)
      *error = "cvc::net: this libcurl (older than 7.77.0) takes no certificate from memory";
    return nullptr;
  }
#else
  (void)error;
#endif
  return std::make_unique<CurlHttpClient>(options.ca_pem);
}
void curl_global_init_once() { ensure_curl_global(); }
} // namespace detail

} // namespace net
} // namespace cvc

#endif // CVC_NET_HAVE_CURL

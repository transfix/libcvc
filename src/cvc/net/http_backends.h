#ifndef CVC_NET_HTTP_BACKENDS_H
#define CVC_NET_HTTP_BACKENDS_H

// cvc::net internal — the compiled-in default-backend factory. NOT a shipped header (lives under
// src/, not inc/): it wires the dispatcher (http_client.cpp) to whichever backend TU is active.
//
// make_default_backend() is defined EXACTLY ONCE across the build by the mutually-exclusive backend
// translation units: http_client_curl.cpp under CVC_NET_HAVE_CURL, http_client_fetch.cpp under
// CVC_NET_HAVE_FETCH, and http_client.cpp itself (a NullHttpClient) when neither is compiled. Each
// of the three TUs is always compiled; the inactive ones #ifdef to empty, so the linker sees one
// definition. It always returns a non-null client.

#include <cvc/net/http_client.h>
#include <memory>

namespace cvc {
namespace net {
namespace detail {

std::unique_ptr<HttpClient> make_default_backend();

// The same backend set up as `options` says (make_http_client), or null with `error` set when it
// cannot be. Defined beside make_default_backend in the same three translation units.
std::unique_ptr<HttpClient> make_backend(const HttpClientOptions &options, std::string *error);

// libcurl's global init, done once for the process before any easy handle, by the HTTP client and
// the WebSocket client (ws_client.cpp) alike. Defined in http_client_curl.cpp, so only under
// CVC_NET_HAVE_CURL, which the WebSocket client's libcurl backend also needs.
void curl_global_init_once();
// The error of a reply whose body passed HttpRequest::max_bytes (every backend's), defined in
// http_client.cpp.
std::string body_too_long(std::size_t max_bytes);

} // namespace detail
} // namespace net
} // namespace cvc

#endif // CVC_NET_HTTP_BACKENDS_H

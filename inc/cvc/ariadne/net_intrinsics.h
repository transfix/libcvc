#ifndef CVC_ARIADNE_NET_INTRINSICS_H
#define CVC_ARIADNE_NET_INTRINSICS_H

// Ariadne — HTTP verbs for the state_exec program lanes (roadmap §13.8; docs/ARIADNE.md §10.2).
//
//   (http-get URL [OPTS])            a GET
//   (http-request METHOD URL [OPTS]) any method
//   (fetch URI [BASE])               any registered scheme (file/state/cvc/http)
//   (http-upload URL FILE [OPTS])    a file the user picked (files.h), as multipart, a body
//                                    or chunks that resume (docs/ARIADNE.md §10.8)
//
// Each is an async function: the call parks the program while the request runs on the app's
// background task pool and resumes it with the reply; its "-async" form returns a future for
// (await f). In a browser build without threads (cvc::net::http_starts_async) the request is
// started instead, a browser fetch, and the fetch's callback posts the reply, so the frame loop
// goes on meanwhile (state_exec's async_work, docs/STATE_EXEC_EXCEPTIONS.md 3.12). The http verbs'
// reply is a dict with every key present:
//
//   ok            the transport worked (a reply came back), whatever its status
//   status        the HTTP status (0 when no reply came)
//   body          the body, as bytes
//   url           the URL the reply came from
//   headers       the reply's header lines ("Name: value"), in order
//   header_map    the same as a dict: lowercased name -> value (repeats joined with ", ")
//   content_type  the Content-Type header ("" when there is none)
//   captured      whether capture_auth: kept a credential from this reply
//   error         why the request failed, or why capture_auth: kept nothing ("" otherwise)
//
// OPTS is a dict: query (dict, appended to the URL), headers (dict, or a list of "Name: value"
// lines), body (string or bytes) or form (dict, sent x-www-form-urlencoded). A host with a
// credential store (NetAccess::credentials) also takes:
//
//   auth          "NAME": the host adds "Authorization: Bearer <token>" for credential NAME as the
//                 request is sent, if NAME is bound to the URL's origin. The program never holds
//                 the token, and any copy of it the reply echoes is blanked.
//   capture_auth  (dict "name" NAME ["field" "token"] ["optional" #f]), or a list of them: from a
//                 2xx JSON reply, the host keeps the string at each FIELD (object keys joined by
//                 '.') as credential NAME, captured from the URL's origin, and the reply's body has
//                 "[redacted]" in each one's place. A missing optional field is no error (a
//                 refresh reply need not rotate the refresh token).
//   a credential value, (dict "credential" NAME), as a form or headers dict value: the host puts
//                 credential NAME's token there as the request is sent (percent-encoded in a
//                 form), on the same terms as auth, and blanks echoes of it. A query refuses one:
//                 a URL is logged. So an RFC 6749 section 6 refresh,
//                 (http-request "POST" url (dict "form" (dict "grant_type" "refresh_token"
//                   "refresh_token" (dict "credential" "svc.refresh")) "capture_auth" (list ...))),
//                 never shows the program either token.
//
// A request with any of them does not follow redirects. With a credential store, programs also get
// (net-auth-has? NAME [URL]), (net-auth-forget NAME) and (net-auth-clear); every program gets
// (net-allowed? URL).
//
// Use the verbs in a program lane (on:, on_tick:, on_key:, on_pointer:): not in init:, where
// nothing resumes a parked call, nor in the reactive read lane, which forbids parking. The http
// verbs are absent without a compiled cvc::net backend; fetch is always there.

#include <atomic>
#include <cvc/net/http_client.h>
#include <functional>
#include <memory>
#include <string>

namespace cvc {
class app;
namespace net {
class NetPolicy;       // cvc/net/net_policy.h
class CredentialStore; // cvc/net/credentials.h
class WsConnector;     // cvc/net/ws_client.h
} // namespace net
namespace ariadne {

// What the verbs may reach and which credentials they may use.
struct NetAccess {
  // The origins requests may go to, redirects included (cvc::net::send(app, req, policy)). Null
  // checks nothing: the embedding program vouches for its documents.
  std::shared_ptr<const cvc::net::NetPolicy> policy;
  // The host's credentials. Null: a request with auth: or capture_auth: fails, and the net-auth
  // verbs are not there.
  std::shared_ptr<cvc::net::CredentialStore> credentials;
  // Turns the verbs off when cleared (disable_net): programs built afterwards do not get them,
  // and a call to one bound earlier raises an error. Null: always on.
  std::shared_ptr<const std::atomic<bool>> live;
  // What ws-open connects through: a test's transport that it answers between frames, or a host's
  // own. Null: the compiled backend (cvc::net::ws_connect, ws_start). With one, the ws-* verbs are
  // there even in a build without a WebSocket backend.
  std::shared_ptr<cvc::net::WsConnector> ws;
  // Whose access this is (principal.h; docs/roadmap/ARIADNE_SHELL.md 4.12): the principal whose
  // view of the store `credentials` is, with a local application's own policy and store when it
  // has them (net_host.cpp writes it). A WebSocket a program opens is its owner's: a program of
  // another owner gets "no WebSocket" for its handle. "" for a host's single access.
  std::string owner;
};

// Which access a program whose scope is `scope` (its intrinsics_context::root_path) gets: the
// network's host's per-principal one (net_host.h). Called as each program's verbs are bound, on
// whatever thread binds them.
using NetAccessFor = std::function<NetAccess(const std::string &scope)>;

// Register the verbs: their kernels run on `app`'s background task pool, and each program calls
// through its own context's async host (intrinsics_context::host). Appends two providers to the
// app's action-intrinsic providers (`any`: the requests, net-allowed? and net-auth-*;
// `host_proxied`: open-url), so call it once at setup, before load_*. The providers go with the
// app; cvc::ariadne::clear_action_intrinsics(app) (or clearing `access.live`) takes the verbs away
// from later programs sooner. A host that hands documents the network uses enable_net
// (net_host.h), which builds the NetAccess from its flags.
void register_net_intrinsics(cvc::app &app, NetAccess access);
// register_net_intrinsics(app, {}): unchecked, and no credentials.
void register_net_intrinsics(cvc::app &app);
// The verbs, each program's bound to `for_scope(<its scope>)`, so a mounted document reaches only
// what its principal may (enable_net). `access` is for what has no scope (none yet) and keeps the
// on/off switch: a program built after `access.live` clears gets no verbs. Null `for_scope`: as
// register_net_intrinsics(app, access).
void register_net_intrinsics(cvc::app &app, NetAccess access, NetAccessFor for_scope);

// A GET the host makes for a document, not a program: an image: widget's picture (media.h). It
// keeps the verbs' terms: `access.policy` checks the URL, and `auth` ("" = none) names a
// credential the host puts in as the Authorization header, only for an origin the credential is
// bound to, never following a redirect, with any echo of the token blanked. Blocking; thread-safe.
// `ok` only for a 2xx reply; otherwise `error` says why ("http 404", the policy's refusal, "no
// credential ..."), and never quotes a token.
struct HostGet {
  bool ok = false;
  long status = 0;
  std::string body;
  std::string content_type;
  std::string error;
};
HostGet host_get(cvc::app &app, const std::string &url, const std::string &auth,
                 const NetAccess &access);

// host_get without blocking where `app`'s transport starts requests (cvc::net::http_starts_async: a
// browser build without threads): `done` gets the result later, from the browser's event loop on
// this thread. Elsewhere it is host_get, and `done` is called before this returns.
void host_get_start(cvc::app &app, const std::string &url, const std::string &auth,
                    const NetAccess &access, std::function<void(HostGet)> done);

// A request the host makes for itself with a method, headers and a body (the media relay's ticket,
// media.h), on host_get's terms for `req.url` and `auth`. Unlike host_get's, the result's `body`
// and `content_type` are the reply's whatever its status, so a caller can read a refusal's words;
// `ok` is still for a 2xx only.
HostGet host_send(cvc::app &app, cvc::net::HttpRequest req, const std::string &auth,
                  const NetAccess &access);
// host_send without blocking where `app`'s transport starts requests, as host_get_start.
void host_send_start(cvc::app &app, cvc::net::HttpRequest req, const std::string &auth,
                     const NetAccess &access, std::function<void(HostGet)> done);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_NET_INTRINSICS_H

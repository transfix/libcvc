#ifndef CVC_NET_NET_POLICY_H
#define CVC_NET_NET_POLICY_H

// cvc::net — which origins a host lets its requests reach (docs/ARIADNE.md §10.3).
//
// An origin is a scheme, a host and a port: https://tx.wtf, http://127.0.0.1:8080, and, for a
// document's TCP sockets (the net-* verbs, docs/roadmap/ARIADNE_NET_ENGINE.md N5),
// tcp://hub.example:411 or tcps://hub.example:4111, whose port is never left out. A NetPolicy is
// an allowlist of them, plus which origins each named credential (credentials.h) may be sent to.
// cvc::net::send(req, policy) (http_client.h) refuses a request to an origin the policy does not
// allow, and checks every redirect it follows the same way. A default-constructed policy allows
// nothing.
//
// Request URLs are parsed strictly, so the origin checked here is the one the transport connects
// to: only http and https, no user info ("user@host"), no backslash, space or control byte, and a
// host of ASCII letters, digits, '-' and '.', or a bracketed IPv6 literal. An internationalized
// name is written in its punycode form. Anything else is refused, not guessed at.
//
// A policy file holds one directive per line; '#' starts a comment:
//
//   allow https://tx.wtf                         # requests may go to this origin
//   allow http://127.0.0.1:8080
//   allow tcp://hub.example:411                  # a socket may go to this host and port
//   allow tcps://*                               # a TLS socket may go to any public address
//   allow https://*                              # a request may go to any public https server
//   credential txwtf https://tx.wtf https://api.tx.wtf   # where credential txwtf may be sent
//   oidc https://id.example/realms/demo          # documents may sign in with this issuer only
//   oidc https://accounts.example https://oauth2.example   # ... whose endpoints are also there
//   oidc-client https://id.example/realms/demo nicotina    # the client the launcher registered
//   user-links allowlist                         # the links a user types keep to the allowlist
//   media-relay https://hub.example/media/ txwtf # the hub that fetches what a page cannot read
//
// A socket's origin is allowed by its own line, or by its scheme's wildcard (tcp://* or tcps://*),
// and then checked again on each address its host resolves to (allows_socket_address), so a name
// cannot lead it somewhere else: a wildcard or a line naming a host reaches public addresses only,
// and a loopback, private, link-local, shared (CGNAT) or cloud-metadata address only through a line
// that names that very address (allow tcp://192.168.1.5:411, allow tcp://[::1]:411).
//
// `allow https://*` does the same for requests: an https URL whose origin has no line of its own
// may be fetched, but only from public addresses, checked by the transport on each address it
// connects to, for the first request and each redirect hop (allows_request,
// request_address_refusal). A line naming a host keeps reaching whatever it resolves to; a
// credential is never bound to the wildcard, so a host's token never goes where only it reaches;
// there is no http://*. In a browser, whose page cannot see the addresses, it admits nothing
// (browser_policy_warning).
//
// Every origin a credential line names must also be allowed (by the file or by the host's own
// flags); the host checks that when it puts the policy together. An oidc or oidc-client line
// allows the issuer's origin and the origins it lists, and pins sign-in (cvc/ariadne/oidc_host.h):
// once a policy names any issuer, documents may sign in with those only.
//
// A link the user types for the Ariadne shell's main window (docs/roadmap/ARIADNE_SHELL.md 4.14) is
// fetched past the allowlist, as an address bar's is, with no credential; `user-links allowlist`
// keeps it to the allowlist as everything else is, and `user-links any` says the default. A line
// saying allowlist holds over one saying any, in any file.
//
// In a browser such a link reaches only servers that send CORS headers. `media-relay URL NAME`
// names a relay on the hub's own origin that fetches the rest for a signed-in user
// (docs/roadmap/ARIADNE_SHELL_SH18b.md 8): the host asks `URL`ticket for a ticket with credential
// NAME, then loads the link it answers, which needs no header. The relay's origin must be allowed
// and NAME bound to it, as for a credential line; the host checks that. One relay per host.

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace cvc {
namespace net {

// The relay a `media-relay` line names: its base URL (ending in '/') and the credential its ticket
// request is sent with. Empty when there is none.
struct MediaRelay {
  std::string url;
  std::string credential;
  bool empty() const { return url.empty(); }
};

struct Origin {
  std::string scheme; // "http", "https", or a socket's "tcp" or "tcps"
  std::string host;   // lowercased; an IPv6 literal keeps its brackets; "*" a wildcard's
  int port = 0;       // always explicit: the scheme's default (80, 443) when the URL gave none;
                      // a socket's is its URL's (0 only for a wildcard)

  // The origin as written in a policy: "https://tx.wtf" (a default port is left out),
  // "http://127.0.0.1:8080", "tcp://hub.example:411", "tcps://*".
  std::string str() const;
  bool socket() const { return scheme == "tcp" || scheme == "tcps"; }
  bool wildcard() const { return host == "*"; }
  bool operator==(const Origin &) const = default;
};

// The origin of an http(s) URL (a path, query and fragment may follow the authority). nullopt,
// with `error` saying why, for anything the strict parse above refuses.
std::optional<Origin> parse_origin(const std::string &url, std::string *error = nullptr);

// An origin as a policy or a flag writes it: scheme://host[:port], with at most a trailing '/'.
// A path is refused, so nobody reads an allow line as allowing only part of a site. A socket's
// (tcp://host:port, tcps://host:port) needs its port; tcp://*, tcps://* and https://* are the
// wildcards (there is no http://*).
std::optional<Origin> parse_origin_spec(const std::string &spec, std::string *error = nullptr);

// The origin of a socket's URL, tcp://host:port or tcps://host:port, with at most a trailing '/'.
// nullopt, with `error` saying why, for anything else (an http(s) URL included).
std::optional<Origin> parse_socket_url(const std::string &url, std::string *error = nullptr);

// Whether `address` (an IPv4 or IPv6 address, an IPv6 one with or without brackets) is a public,
// globally routable one: not unspecified, loopback, private (RFC 1918, fc00::/7), link-local,
// shared (100.64.0.0/10), cloud metadata, documentation, benchmarking, multicast, broadcast or
// reserved, nor any of those mapped into IPv6. False for what is not an address, and in a build
// with no sockets (a browser's).
bool public_address(const std::string &address);

// Why a request to `o` that `allow https://*` alone admits may not reach `address`, one its host
// resolved to: "" when it is public, else a sentence naming the allow line that would reach it.
std::string request_address_refusal(const Origin &o, const std::string &address);

// An OpenID Connect issuer the host lets documents sign in with (docs/ARIADNE.md §10.5).
struct OidcIssuer {
  std::string issuer;                   // exactly as the provider writes it
  std::vector<Origin> endpoint_origins; // origins besides the issuer's its endpoints may be at
  std::string client_id;                // the launcher's client for it ("" = the document's)
};

class NetPolicy {
public:
  // Allow requests to `o` (adding one twice is harmless).
  void allow(const Origin &o);
  bool allows(const Origin &o) const;
  // Whether a request to `url` may be made: its origin parses and is allowed. `why` says what is
  // wrong otherwise.
  bool allows_url(const std::string &url, std::string *why = nullptr) const;
  const std::vector<Origin> &allowed() const { return allowed_; }

  // A request to `url` (an http or https URL): whether it may be made, by its origin's own allow
  // line, or, for an https URL, by `allow https://*`. Then `public_only` (when given) is true: it
  // may reach public addresses only, and its transport checks each address it connects to
  // (request_address_refusal). In a browser build the wildcard admits nothing. `why` says what is
  // wrong. allows_url() is the exact check, for what is not such a request (a WebSocket, a link).
  bool allows_request(const std::string &url, std::string *why = nullptr,
                      bool *public_only = nullptr) const;
  // Whether the policy holds `allow https://*`.
  bool allows_any_https() const;

  // A socket (`o` a tcp or tcps origin): whether it may be tried at all, by its own allow line or
  // its scheme's wildcard; and whether it may then reach `address`, one its host resolved to (or
  // the host itself, an address): a public address when either allows it, any other only when
  // `o` is allowed by its own line and its host is that address. `why` says what is wrong.
  bool allows_socket(const Origin &o) const;
  bool allows_socket_address(const Origin &o, const std::string &address,
                             std::string *why = nullptr) const;

  // Credential `name` may be sent to (and captured from) `o`. A credential no line names is bound
  // to the origin it was captured from.
  void bind_credential(const std::string &name, const Origin &o);
  const std::map<std::string, std::vector<Origin>> &credential_bindings() const {
    return bindings_;
  }

  // Documents may sign in with `issuer` (an issuer URL, oidc::check_issuer), whose endpoints may
  // also be at `endpoint_origins`. Allows the issuer's origin and those. Naming any issuer pins
  // sign-in to the issuers named. "" or why `issuer` cannot be one.
  std::string add_oidc_issuer(const std::string &issuer,
                              const std::vector<Origin> &endpoint_origins = {});
  // The client the launcher registered with `issuer` (adds the issuer as add_oidc_issuer does).
  std::string set_oidc_client(const std::string &issuer, const std::string &client_id);
  const std::vector<OidcIssuer> &oidc_issuers() const { return oidc_; }
  // The issuer's entry, or null when the policy names it not.
  const OidcIssuer *oidc_issuer(const std::string &issuer) const;

  // The links a user types (the shell's main window) keep to the allowlist from now on
  // (`user-links allowlist`); by default they go past it.
  void keep_user_links_to_allowlist() { user_links_allowlist_ = true; }
  bool user_links_kept_to_allowlist() const { return user_links_allowlist_; }

  // The media relay (`media-relay URL NAME`): "" or why `url` cannot be one (not an http(s) URL
  // with a path, a query in it) or `credential` is no credential name; a second relay is refused.
  // `url` is kept ending in '/'.
  std::string set_media_relay(const std::string &url, const std::string &credential);
  const MediaRelay &media_relay() const { return relay_; }

private:
  std::vector<Origin> allowed_;
  std::map<std::string, std::vector<Origin>> bindings_;
  std::vector<OidcIssuer> oidc_;
  bool user_links_allowlist_ = false;
  MediaRelay relay_;
};

// Add a policy file's directives (format above) to `into`. False, with `error` naming the line, on
// the first malformed one; `into` may then hold the lines before it. `source` names the text in
// errors (a file name).
bool parse_net_policy(const std::string &text, NetPolicy &into, std::string *error = nullptr,
                      const std::string &source = "net policy");
// What a browser host warns of in `policy` ("" nothing): `allow https://*`, which admits nothing
// there.
std::string browser_policy_warning(const NetPolicy &policy);

// parse_net_policy over the file at `path`.
bool load_net_policy_file(const std::string &path, NetPolicy &into, std::string *error = nullptr);

// The origin of the page this program runs in, in a browser build ("" natively, or where the page
// has no http(s) origin).
std::string page_origin();

} // namespace net
} // namespace cvc

#endif // CVC_NET_NET_POLICY_H

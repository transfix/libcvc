#ifndef CVC_ARIADNE_NET_HOST_H
#define CVC_ARIADNE_NET_HOST_H

// Ariadne — a host turning the network on for its documents (docs/ARIADNE.md §10.3).
//
// A document reaches the network only when its host says so. ari and arigl do it from their
// command line (host_cli.h): --net, --net-allow ORIGIN, --net-policy FILE and --credential-store
// SPEC. Without any of them a document has no http verbs and no http(s) URIs. With them,
// enable_net:
//   - builds the allowlist: the --net-allow origins, the policy files' allow lines and, in a
//     browser, the page's own origin. Every request, and every redirect it follows, must go to one;
//   - builds the host's credential store (cvc/net/credentials.h): in memory, or in the
//     --credential-store file natively, its names bound as the policy files' credential lines say,
//     holding for this run the tokens --credential-env reads from the environment;
//   - registers the http verbs (net_intrinsics.h) and the http(s) URI handler with both, so
//     (http-get ...), (http-request ...), (fetch "https://...") and an import: of an https URL are
//     all checked. The handler is the app's HTTP cache (uri_http_cache.h), unless the config turns
//     it off: imports, (fetch ...) and the host's own GETs for pictures and native video and audio
//     (media.h) are kept in it, within its budget, and served from it while fresh;
//   - makes the capability tokens net, net.auth and net.auth.persist hold (requires.h), so a
//     document's requires: fails clearly where its launcher did not turn the network on;
//   - turns on sign-in with OAuth 2.0 / OpenID Connect providers (oidc_host.h): the oidc-* verbs
//     and open-url, the --oidc-issuer and --oidc-client pins, and the tokens oidc, oidc.loopback,
//     oidc.device, oidc.redirect and browser;
//   - with --e2ee-store, opens the host's end-to-end encryption keys and registers the e2ee-*
//     verbs (e2ee_intrinsics.h). A store that cannot open leaves them out; (e2ee-status) says
//     why, and the rest still turns on.
//
// All of that is the launcher's, for the `local` principal (principal.h; docs/roadmap/
// ARIADNE_SHELL.md 4.12). A program's verbs are bound to its principal's, from the scope it runs
// in, so a document mounted beside another reaches only what its principal may:
//   - local: the launcher's allowlist and credentials, as above; a local application the shell
//     gives a network of its own (shell.apps.<as>.net_policy, .credential_store, .e2ee_store) has
//     its own policy (the launcher's when it names none), its own credential store (in memory
//     when it names only a policy) and its own end-to-end keys;
//   - remote:<origin>: its own origin and the origins it was granted (ScopePrincipal::net_origins);
//   - file:<dir>: the origins it was granted, none by default;
//   - each principal's credentials are its own (CredentialStore::for_principal, kept in the
//     launcher's credential file under its principal), and so are its sign-ins, its end-to-end keys
//     (in memory) and its WebSockets. A request naming a credential finds only its principal's.
//
// The registrations are process-wide, like the action-intrinsic providers they add to.

#include <cvc/ariadne/net_intrinsics.h>
#include <cvc/ariadne/oidc_host.h> // OidcHostConfig
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

// What the host's flags asked for.
struct NetHostConfig {
  bool enabled = false;                  // --net, or implied by any of the others
  std::vector<std::string> allow;        // --net-allow ORIGIN, in order
  std::vector<std::string> policy_files; // --net-policy FILE, in order
  std::string credential_store;          // --credential-store SPEC ("" = in memory)
  // --credential-env NAME=VAR, in order: credential NAME is the token in environment variable VAR
  // (a policy credential line binds NAME); held for the run, never written.
  std::vector<std::pair<std::string, std::string>> credential_env;
  // --e2ee-store SPEC: keep end-to-end encryption keys in SPEC and give documents the e2ee-*
  // verbs (e2ee_intrinsics.h). "" = none.
  std::string e2ee_store;
  // --oidc-issuer, --oidc-client, --oidc-redirect-uri, --no-browser (oidc_host.h).
  OidcHostConfig oidc;
  // Not a flag: a WebSocket transport the ws-* verbs connect through (NetAccess::ws), a test's or
  // a host's own. Null: the compiled backend.
  std::shared_ptr<cvc::net::WsConnector> ws;
  // Not a flag: read http(s) URIs, pictures and native media through the app's HTTP cache
  // (register_cached_http_uri_handler, uri_http_cache.h; its policy keys under
  // sys.net.http_cache.policy turn it off at run time too). false: the plain handler
  // (register_http_uri_handler), every read a request.
  bool http_cache = true;
  // Not a flag: a write of the credential store's file, and of a store a local application names
  // (shell.apps.<as>.credential_store), waits for it to reach the disk. A test whose stores are
  // temporary files turns it off (CredentialStore's `sync`): a busy machine's disk can hold one
  // sync up for over a minute.
  bool sync_credential_store = true;
};

// Turn the network on for documents run in `app`, as `config` says. Call once at setup, before
// load(); a config that is not enabled does nothing. Returns "" or what is wrong (an origin that
// does not parse, an unreadable policy or credential file, a credential bound to an origin not
// allowed, a credential store or --credential-env in a browser, a --credential-env name no policy
// line binds or whose variable holds no bearer token); nothing is turned on then. A
// --credential-env variable that is unset or empty supplies nothing and is no error, so a launcher
// can always pass the flag. The network is on for `app` only; another app's documents are not
// touched.
std::string enable_net(cvc::app &app, const NetHostConfig &config);

// Turn `app`'s off again: programs built afterwards get no http verbs, a call to one bound earlier
// raises an error, the app's http(s) URI handlers (the cache's or the plain ones) are unregistered
// and the capability tokens stop holding. Credentials kept in a file stay there, and so does what
// the cache holds under sys.net.http_cache (clear_http_cache empties it).
void disable_net(cvc::app &app);

// What enable_net turned on, for (has? "net"), `ari info` and the like.
struct NetHostStatus {
  bool enabled = false;             // the network is on (the token net)
  bool auth = false;                // a credential store is there (net.auth)
  bool persist = false;             // it keeps credentials in a file (net.auth.persist)
  std::vector<std::string> allowed; // the allowlist, as origins
  std::string credential_store;     // the file, or ""
  std::vector<std::string> env_credentials; // names --credential-env supplied a token for
  bool oidc = false;                        // sign-in with an OpenID provider (oidc_host.h)
  OidcFlows oidc_flows;                     // ... and its flows here
  std::vector<std::string> oidc_issuers;    // the issuers sign-in is pinned to (empty: any allowed)
  bool browser = false;                     // open-url can open a browser here
};
NetHostStatus net_host_status(cvc::app &app);

// What enable_net gave `app`'s http verbs (its allowlist, credential store and on/off switch), for
// a host-side request made on the same terms (host_get: an image: widget's picture). Empty when the
// network is off for `app`. This is the launcher's, the `local` principal's.
std::optional<NetAccess> net_host_access(cvc::app &app);
// What a program or widget whose scope is `scope` gets: its principal's (scope_principal,
// principal.h; above). Empty when the network is off for `app`. A principal whose own network
// cannot be built (its policy file stopped loading) gets an access that reaches nothing.
std::optional<NetAccess> net_host_access(cvc::app &app, const std::string &scope);
// docs/roadmap/ARIADNE_SHELL.md 4.14: what a link the user typed (the shell's main window source,
// media::ImageRequest::user_link) is fetched with: past every allowlist, as an address bar's is,
// with no credential, and off with the network (the host's switch). Empty when the network is off
// for `app`, or when the host's policy keeps the user's links to its allowlist
// (`user-links allowlist`): the link is then fetched as any other.
std::optional<NetAccess> net_user_link_access(cvc::app &app);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_NET_HOST_H

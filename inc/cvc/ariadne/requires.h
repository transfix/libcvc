#ifndef CVC_ARIADNE_REQUIRES_H
#define CVC_ARIADNE_REQUIRES_H
// requires: — what a document needs from the host it runs on (roadmap §7.6, §16.3).
//
// A document lists what it needs in a top-level `requires:`. AppRuntime::load checks every entry
// against the host before anything runs: a missing one fails the load with one error that names
// them all, or, for an entry marked `optional: true`, warns. An entry is one of:
//   - a capability token (capability_tokens()): something the backend or host can do, including a
//     script language (`python`) and an importable module of one (`python.numpy`);
//   - a function a program can call: a name that resolves in the env the document's programs run
//     in (a builtin, a stdlib function, a host verb or intrinsic), or a special form;
//   - a registered widget type.
//
// Whether or not a document declares requires:, the load also derives what each program calls (its
// free head symbols, free_heads()) and warns about any name the host does not provide. That moves
// the run-time "undefined symbol" to load. The scan is a lower bound: a name a program builds at
// run time, or hands to apply, is invisible to it. So it only warns; requires: is the authoritative
// list.
//
// A program can ask the same question at run time with (has? "name").
#include <cvc/ariadne/backend.h>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

// What the host can do, beyond its backend's Capabilities.
struct HostFacts {
  // The app whose script engines answer the language tokens (python, wasm, python.<module>);
  // null: none do.
  cvc::app *app = nullptr;
  Capabilities caps;
  bool scene = false;            // a scene adapter realizes `scene:` blocks
  bool scene_shaders = false;    // ... whose renderer runs the document's GLSL (runs_shaders)
  bool net = false;              // the host turned the network on (net_host.h)
  bool net_auth = false;         // ... with a credential store
  bool net_auth_persist = false; // ... that keeps credentials across runs
  bool media = false;            // video: / audio: play here (a player, the policy allows it)
  bool media_player = false;     // ... a player is there at all (it may not play over SSH)
  bool oidc = false;             // ... and signs in with OpenID providers (oidc_host.h)
  bool oidc_loopback = false;    // ... through the system browser and a loopback redirect
  bool oidc_device = false;      // ... with a device code (RFC 8628)
  bool oidc_redirect = false;    // ... by sending a browser page to the provider and back
  bool browser = false;          // open-url can open the user's browser here
  bool relay = false;            // the document is a relay's server document (server_document.h)
  bool saved_mounted = false;    // a mounted application's saved: keys are kept across runs
  bool arena = false;            // an arena: block runs here (AppRuntime; not on a relay yet)
};

// One capability token and what it means.
struct CapabilityToken {
  const char *name;
  const char *meaning;
};

// Every capability token, in documentation order.
std::vector<CapabilityToken> capability_tokens();

// Is `name` a capability token (as opposed to a function or widget name)?
bool is_capability_token(const std::string &name);

// Does this host have capability `name`? False for a name that is not a token.
bool capability_holds(const std::string &name, const HostFacts &facts);

// Whether `app` has a script engine for `language` (its token, `python`) (register_script_engine,
// script_engine.h): arix and ariglx register Python's (src/ariadne_python) once the interpreter
// is up, and unregister it before it goes. The engine's has_module(m) answers `<language>.<m>`.
// Every other host answers false for both tokens.
bool has_script_engine(cvc::app &app, const std::string &language);

// What to tell the author when this host lacks `name`, beyond its name: for a script language's
// token on a host without that language, which hosts run it ("a document's python runs in the
// scripting hosts, arix, ariglx or arisrvx"), and for `relay`, that a server document runs on
// the relay (arisrv --doc). "" when there is nothing to add.
std::string capability_hint(cvc::app &app, const std::string &name);

// The load warning for an optional entry this host lacks: "optional requirement ENTRY is not
// available on this host", ENTRY being its name (with its meaning, for a capability token) and
// the module that listed it.
std::string optional_requirement_warning(const std::string &entry);

// docs/ARIADNE.md §13: whether a load warning says only that this host lacks an entry the
// document (or one of its modules) listed as optional in requires: (optional_requirement_warning;
// a leading "ari: " is allowed). It is a note, not a fault: the document said it copes, and
// (has? NAME) tells its programs. `ari test` and `arigl test` report it as a note and do not fail
// the document on it, and a mount's is not posted to the notification feed (§5.24).
bool is_optional_requirement_warning(std::string_view warning);

// The names a program applies as functions but does not define itself, in first-appearance order,
// each once: the heads of its calls, minus special forms, quoted data, and the names it binds
// (defun / defmacro / defclass / set targets, lambda / let / for / catch variables, defclass
// methods). `program` is the source of one or more forms. A program that does not parse, or a bare
// event name (not an s-expression), yields nothing.
std::vector<std::string> free_heads(const std::string &program);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_REQUIRES_H

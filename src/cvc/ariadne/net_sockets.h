#ifndef CVC_ARIADNE_NET_SOCKETS_H
#define CVC_ARIADNE_NET_SOCKETS_H

// The net-* verbs (docs/ARIADNE.md §10.6; docs/roadmap/ARIADNE_NET_ENGINE.md N5): a document's
// TCP and TLS sockets, on a connection engine of the app's own (cvc/net/net_engine.h). Private to
// net_intrinsics.cpp, which registers them beside the ws-* verbs.

#include <memory>
#include <string>

namespace cvc {
class app;
namespace state_exec {
struct environment;
class async_host;
struct async_options;
} // namespace state_exec
namespace ariadne {

struct NetAccess;
struct SocketTable;

// Whether this build has the verbs: false in a browser or WASI build, which has no sockets.
bool have_socket_verbs();

// The app's sockets (an app slot): get it on the thread that sets the verbs up.
SocketTable &socket_table(cvc::app &app);

// Bind the verbs into `env` for a program whose scope is `scope`, reaching what `access` allows.
void register_socket_verbs(const std::shared_ptr<state_exec::environment> &env,
                           state_exec::async_host &host, SocketTable &table, cvc::app &app,
                           const NetAccess &access, const std::string &scope,
                           const state_exec::async_options &io);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_NET_SOCKETS_H

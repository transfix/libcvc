// Ariadne — a document's TCP and TLS sockets, the net-* verbs (docs/ARIADNE.md §10.6,
// docs/roadmap/ARIADNE_NET_ENGINE.md N5). See src/cvc/ariadne/net_sockets.h.
//
// A socket is a handle string ("tcp:N") in its app's table, as a WebSocket is (net_intrinsics.cpp),
// so a program can keep it in state and use it from later ticks. The app's own connection engine
// (cvc::net::net_engine, one I/O thread) holds the connections; it is made at the first connect.
// A pump thread takes the engine's events as they come and sorts them into each socket's queue,
// with its frames copied out, so a socket the program has stopped reading holds what came for it,
// up to kMaxUnread, and nothing else builds up. (net-poll) takes a socket's queue; (net-recv)
// waits for it on the background pool. The rest only queue an engine command and return.
//
// The host's policy is checked twice: the socket's origin (tcp://host:port, tcps://host:port) when
// it connects, and then each address the host resolves to, on the engine's thread, before it
// connects there (NetPolicy::allows_socket_address): a wildcard reaches public addresses only, and
// a private one only a line that names it.

#include "net_sockets.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cvc/ariadne/net_intrinsics.h>
#include <cvc/ariadne/principal.h>
#include <cvc/ariadne/sandbox.h>
#include <cvc/core/app.h>
#include <cvc/net/net_engine.h>
#include <cvc/net/net_policy.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/types.h>
#include <deque>
#include <map>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace se = cvc::state_exec;

namespace cvc {
namespace ariadne {

namespace {

constexpr std::size_t kMaxSockets = 64;                  // open at once in an app, as WebSockets
constexpr std::size_t kMaxFrameLimit = 16 * 1024 * 1024; // the most max_frame may be
constexpr std::size_t kMaxUnread = 16 * 1024 * 1024;     // a socket's frames not yet taken, at most

// One event of a socket, as the program takes it.
struct SocketEvent {
  enum class kind : std::uint8_t { connected, frames, closed } type = kind::frames;
  cvc::net::conn_info info;
  std::vector<std::string> frames;
  std::string reason, message;
};

struct Socket {
  cvc::net::conn_id conn = 0;
  std::string owner; // NetAccess::owner of the program that connected it
  cvc::net::Origin origin;
  enum class phase : std::uint8_t { connecting, open, closed } state = phase::connecting;
  cvc::net::conn_info info;
  std::deque<SocketEvent> events;
  std::size_t unread = 0; // the bytes of the frames in `events`
  std::uint64_t sent = 0, received = 0;
  std::string reason, message; // once closed
  // Why the policy refused the last address it was asked about: written on the engine's thread
  // before the engine posts the close it leads to, read by the pump after taking that close.
  std::shared_ptr<std::string> refused = std::make_shared<std::string>();
};

const char *phase_name(Socket::phase p) {
  return p == Socket::phase::connecting ? "connecting"
         : p == Socket::phase::open     ? "open"
                                        : "closed";
}

std::string host_port(const std::string &address, std::uint16_t port) {
  if (address.empty())
    return std::string();
  const bool v6 = address.find(':') != std::string::npos;
  return (v6 ? "[" + address + "]" : address) + ":" + std::to_string(port);
}

std::string arg_text(std::span<const se::value_t> args, std::size_t idx) {
  if (args.size() > idx)
    if (const std::string *s = std::get_if<std::string>(&args[idx].v))
      return *s;
  return std::string();
}

bool live(const NetAccess &access) { return !access.live || access.live->load(); }

} // namespace

struct SocketTable {
  static constexpr const char *app_slot = "cvc.ariadne.net-sockets";
  std::mutex mutex;
  std::condition_variable came; // a socket's queue grew, or one closed
  std::unique_ptr<cvc::net::net_engine> engine;
  std::thread pump;
  bool stopping = false;
  std::map<std::string, Socket> open; // by handle
  std::unordered_map<cvc::net::conn_id, std::string> by_conn;
  std::uint64_t next = 1;

  SocketTable() = default;
  SocketTable(const SocketTable &) = delete;
  SocketTable &operator=(const SocketTable &) = delete;
  ~SocketTable() { app_stop(); }

  // ~app calls it first: the engine stops (closing every socket), and the pump with it.
  void app_stop() {
    std::unique_ptr<cvc::net::net_engine> e;
    {
      std::lock_guard<std::mutex> lock(mutex);
      stopping = true;
      e = std::move(engine);
    }
    if (e)
      e->stop(); // the pump's wait() ends, and finds nothing more
    if (pump.joinable())
      pump.join();
    came.notify_all();
  }

  // The engine, made now if it is not yet (mutex held).
  cvc::net::net_engine &engine_now() {
    if (!engine) {
      cvc::net::engine_options o;
      o.io_threads = 1;
      engine = std::make_unique<cvc::net::net_engine>(o);
      pump = std::thread([this, e = engine.get()] { run_pump(*e); });
    }
    return *engine;
  }

  void run_pump(cvc::net::net_engine &e) {
    cvc::net::net_batch b;
    for (;;) {
      if (!e.wait(b, std::chrono::milliseconds(200))) {
        std::lock_guard<std::mutex> lock(mutex);
        if (stopping)
          return;
        continue;
      }
      std::lock_guard<std::mutex> lock(mutex);
      sort(e, b);
      b.clear();
      came.notify_all();
    }
  }

  // Each event of a batch into its socket's queue (mutex held). A socket forgotten (net-close)
  // gets nothing more.
  void sort(cvc::net::net_engine &e, const cvc::net::net_batch &b) {
    using T = cvc::net::net_event::type;
    for (const cvc::net::net_event &ev : b.events) {
      auto h = by_conn.find(ev.conn);
      if (h == by_conn.end())
        continue;
      auto it = open.find(h->second);
      if (it == open.end()) {
        by_conn.erase(h);
        continue;
      }
      Socket &s = it->second;
      if (s.state == Socket::phase::closed)
        continue; // closed here first (too much unread): the engine's own close follows
      SocketEvent out;
      switch (ev.kind) {
      case T::connected:
        s.state = Socket::phase::open;
        s.info = ev.info;
        out.type = SocketEvent::kind::connected;
        out.info = ev.info;
        break;
      case T::frames: {
        std::size_t bytes = 0;
        for (std::string_view f : ev.frames)
          bytes += f.size();
        if (s.unread + bytes > kMaxUnread) {
          e.close(s.conn, false);
          close_here(s, "unread",
                     "more than " + std::to_string(kMaxUnread >> 20) +
                         " MiB came that the program did not take");
          by_conn.erase(h);
          continue;
        }
        out.type = SocketEvent::kind::frames;
        out.frames.reserve(ev.frames.size());
        for (std::string_view f : ev.frames)
          out.frames.emplace_back(f);
        s.unread += bytes;
        s.received += bytes;
        break;
      }
      case T::closed:
        if (ev.reason == cvc::net::close_reason::address_refused && !s.refused->empty())
          close_here(s, cvc::net::to_string(ev.reason), *s.refused);
        else
          close_here(s, cvc::net::to_string(ev.reason), ev.message);
        by_conn.erase(h);
        continue;
      default:
        continue; // writable, and a listener's: not a socket's
      }
      s.events.push_back(std::move(out));
    }
  }

  static void close_here(Socket &s, std::string reason, std::string message) {
    s.state = Socket::phase::closed;
    s.reason = std::move(reason);
    s.message = std::move(message);
    SocketEvent out;
    out.type = SocketEvent::kind::closed;
    out.reason = s.reason;
    out.message = s.message;
    s.events.push_back(std::move(out));
  }

  // The program's socket `handle`, or null when it is not there for it (mutex held).
  Socket *find(const std::string &handle, const std::string &owner) {
    auto it = open.find(handle);
    return it == open.end() || it->second.owner != owner ? nullptr : &it->second;
  }

  // Up to `max` (0: all) of a socket's events, taken (mutex held).
  std::vector<SocketEvent> take(Socket &s, std::size_t max) {
    std::vector<SocketEvent> out;
    while (!s.events.empty() && (max == 0 || out.size() < max)) {
      for (const std::string &f : s.events.front().frames)
        s.unread -= f.size();
      out.push_back(std::move(s.events.front()));
      s.events.pop_front();
    }
    return out;
  }
};

namespace {

se::value_t info_value(const cvc::net::conn_info &i) {
  return se::make_dict({
      {"peer", se::value_t(host_port(i.peer_address, i.peer_port))},
      {"local", se::value_t(host_port(i.local_address, i.local_port))},
      {"tls_version", se::value_t(i.tls_version)},
      {"tls_cipher", se::value_t(i.tls_cipher)},
      {"tls_sni", se::value_t(i.tls_sni)},
      {"tls_peer_sha256", se::value_t(i.tls_peer_sha256)},
      {"tls_peer_keyprint", se::value_t(i.tls_peer_keyprint)},
  });
}

se::value_t events_value(std::vector<SocketEvent> evs) {
  std::vector<se::value_t> out;
  out.reserve(evs.size());
  for (SocketEvent &e : evs) {
    switch (e.type) {
    case SocketEvent::kind::connected:
      out.push_back(se::make_dict(
          {{"type", se::value_t(std::string("connected"))}, {"info", info_value(e.info)}}));
      break;
    case SocketEvent::kind::frames: {
      std::vector<se::value_t> data;
      data.reserve(e.frames.size());
      for (std::string &f : e.frames)
        data.push_back(se::make_bytes(std::move(f)));
      out.push_back(se::make_dict({{"type", se::value_t(std::string("frames"))},
                                   {"data", se::make_list(std::move(data))}}));
      break;
    }
    case SocketEvent::kind::closed:
      out.push_back(se::make_dict({{"type", se::value_t(std::string("closed"))},
                                   {"reason", se::value_t(e.reason)},
                                   {"message", se::value_t(e.message)}}));
      break;
    }
  }
  return se::make_list(std::move(out));
}

std::int64_t int_of(const se::value_t &v, const char *what) {
  if (const std::int64_t *i = std::get_if<std::int64_t>(&v.v))
    return *i;
  if (const double *d = std::get_if<double>(&v.v))
    if (*d == static_cast<double>(static_cast<std::int64_t>(*d)))
      return static_cast<std::int64_t>(*d);
  throw std::runtime_error(std::string(what) + " must be an integer");
}

double seconds_of(const se::value_t &v, const char *what) {
  if (const std::int64_t *i = std::get_if<std::int64_t>(&v.v))
    return static_cast<double>(*i);
  if (const double *d = std::get_if<double>(&v.v))
    return *d;
  throw std::runtime_error(std::string(what) + " must be a number of seconds");
}

// A framing as a program writes it: "raw", (dict "delimiter" "|") (one byte, or its code 0-255),
// or (dict "length" 2) (1, 2 or 4).
cvc::net::framing framing_of(const se::value_t &v, const char *verb) {
  const std::string usage = std::string(verb) +
                            ": a framing is \"raw\", (dict \"delimiter\" \"|\") or "
                            "(dict \"length\" 2)";
  if (const std::string *s = std::get_if<std::string>(&v.v)) {
    if (*s == "raw")
      return cvc::net::framing::raw();
    throw std::runtime_error(usage);
  }
  const se::dict_ptr *dp = std::get_if<se::dict_ptr>(&v.v);
  if (!dp || (*dp)->size() != 1)
    throw std::runtime_error(usage);
  const auto &[key, val] = *(*dp)->begin();
  if (key == "delimiter") {
    if (const std::string *s = std::get_if<std::string>(&val.v)) {
      if (s->size() != 1)
        throw std::runtime_error(std::string(verb) + ": a delimiter is one byte, not \"" + *s +
                                 "\"");
      return cvc::net::framing::delimited(static_cast<std::uint8_t>((*s)[0]));
    }
    const std::int64_t code = int_of(val, (std::string(verb) + ": a delimiter").c_str());
    if (code < 0 || code > 255)
      throw std::runtime_error(std::string(verb) + ": a delimiter's code is 0 to 255");
    return cvc::net::framing::delimited(static_cast<std::uint8_t>(code));
  }
  if (key == "length") {
    const std::int64_t n = int_of(val, (std::string(verb) + ": a length prefix").c_str());
    if (n != 1 && n != 2 && n != 4)
      throw std::runtime_error(std::string(verb) + ": a length prefix is 1, 2 or 4 bytes");
    return cvc::net::framing::length_prefixed(static_cast<std::uint8_t>(n));
  }
  throw std::runtime_error(usage);
}

// What net-connect's options make of a client connection.
struct SocketConnect {
  cvc::net::Origin origin;
  cvc::net::client_options options;
};

// (net-connect URL [OPTS]): checked where it is called, so a misuse is a DSL error. OPTS:
// "framing", "max_frame", "timeout" (seconds to connect), and for tcps:// "tls" (dict "sni" NAME
// "pin" KEYPRINT "verify" "none"|"system"|"ca_file" "ca" PATH).
SocketConnect build_connect(std::span<const se::value_t> args, cvc::app &app,
                            const NetAccess &access, const std::string &scope) {
  SocketConnect c;
  const std::string url = arg_text(args, 0);
  std::string why;
  const std::optional<cvc::net::Origin> origin = cvc::net::parse_socket_url(url, &why);
  if (!origin)
    throw std::runtime_error("net-connect: " + why);
  c.origin = *origin;
  if (access.policy && !access.policy->allows_socket(c.origin))
    throw std::runtime_error("net-connect: refused: " + c.origin.str() +
                             " is not an origin this host allows");
  cvc::net::client_options &o = c.options;
  o.name = url;
  o.tls.enabled = c.origin.scheme == "tcps";
  bool verify_given = false;
  if (args.size() > 1) {
    const se::dict_ptr *dp = std::get_if<se::dict_ptr>(&args[1].v);
    if (!dp && !std::holds_alternative<std::monostate>(args[1].v))
      throw std::runtime_error("net-connect: its options are a dict");
    if (dp)
      for (const auto &[key, val] : **dp) {
        if (key == "framing") {
          o.frames = framing_of(val, "net-connect");
        } else if (key == "max_frame") {
          const std::int64_t n = int_of(val, "net-connect: 'max_frame'");
          if (n < 1 || static_cast<std::uint64_t>(n) > kMaxFrameLimit)
            throw std::runtime_error("net-connect: 'max_frame' is 1 to " +
                                     std::to_string(kMaxFrameLimit) + " bytes");
          o.max_frame = static_cast<std::size_t>(n);
        } else if (key == "timeout") {
          const double s = seconds_of(val, "net-connect: 'timeout'");
          if (!(s > 0) || s > 3600)
            throw std::runtime_error("net-connect: 'timeout' is a positive number of seconds, at "
                                     "most 3600");
          o.connect_timeout = std::chrono::milliseconds(static_cast<std::int64_t>(s * 1000));
        } else if (key == "tls") {
          if (!o.tls.enabled)
            throw std::runtime_error("net-connect: 'tls' is for a tcps:// URL");
          const se::dict_ptr *tp = std::get_if<se::dict_ptr>(&val.v);
          if (!tp)
            throw std::runtime_error("net-connect: 'tls' is a dict (sni pin verify ca)");
          for (const auto &[tk, tv] : **tp) {
            const std::string *text = std::get_if<std::string>(&tv.v);
            if (!text)
              throw std::runtime_error("net-connect: tls '" + tk + "' is a string");
            if (tk == "sni") {
              o.tls.sni = *text;
            } else if (tk == "pin") {
              o.tls.pin = *text;
            } else if (tk == "verify") {
              verify_given = true;
              if (*text == "none")
                o.tls.verify = cvc::net::tls_verify::none;
              else if (*text == "system")
                o.tls.verify = cvc::net::tls_verify::system;
              else if (*text == "ca_file")
                o.tls.verify = cvc::net::tls_verify::ca_file;
              else
                throw std::runtime_error(
                    "net-connect: tls 'verify' is \"none\", \"system\" or \"ca_file\"");
            } else if (tk == "ca") {
              o.tls.ca_file = *text;
            } else {
              throw std::runtime_error("net-connect: tls takes sni, pin, verify and ca, not '" +
                                       tk + "'");
            }
          }
        }
      }
  }
  if (!o.tls.ca_file.empty()) {
    if (!verify_given)
      o.tls.verify = cvc::net::tls_verify::ca_file;
    if (o.tls.verify != cvc::net::tls_verify::ca_file)
      throw std::runtime_error("net-connect: tls 'ca' goes with verify \"ca_file\"");
    const ScopePrincipal who = scope_principal(app, scope);
    if (const std::string no = sandbox_uri_refusal(who, o.tls.ca_file, std::string()); !no.empty())
      throw std::runtime_error("net-connect: tls 'ca': " + no);
  }
  return c;
}

std::string unbracketed(const std::string &host) {
  return host.size() > 2 && host.front() == '[' && host.back() == ']'
             ? host.substr(1, host.size() - 2)
             : host;
}

} // namespace

bool have_socket_verbs() { return cvc::net::net_engine::available(); }

SocketTable &socket_table(cvc::app &app) { return app.slot<SocketTable>(); }

void register_socket_verbs(const std::shared_ptr<se::environment> &env, se::async_host &host,
                           SocketTable &table, cvc::app &app, const NetAccess &access,
                           const std::string &scope, const se::async_options &io) {
  const auto check_live = [access](const char *verb) {
    if (!live(access))
      throw std::runtime_error(std::string(verb) + ": the host has turned the network off");
  };
  const std::string owner = access.owner;
  cvc::app *const app_ptr = &app;

  // (net-connect URL [OPTS]): a handle at once; it connects in the background, and its first
  // event says how that went.
  se::builtins::register_fn(
      env, "net-connect",
      [check_live, access, scope, app_ptr, &table](std::span<const se::value_t> args) {
        check_live("net-connect");
        SocketConnect c = build_connect(args, *app_ptr, access, scope);
        std::lock_guard<std::mutex> lock(table.mutex);
        if (table.stopping)
          throw std::runtime_error("net-connect: the host is closing");
        if (table.open.size() >= kMaxSockets)
          throw std::runtime_error("net-connect: too many open sockets (" +
                                   std::to_string(kMaxSockets) + "); close some first");
        Socket s;
        s.owner = access.owner;
        s.origin = c.origin;
        // Each address the host resolves to, checked again on the engine's thread, before it
        // connects there: why the last one was refused goes in the socket's close.
        if (access.policy) {
          std::shared_ptr<const cvc::net::NetPolicy> policy = access.policy;
          c.options.address_filter = [policy, to = c.origin,
                                      refused = s.refused](const std::string &address) {
            std::string why;
            if (policy->allows_socket_address(to, address, &why))
              return true;
            *refused = std::move(why);
            return false;
          };
        }
        std::string error;
        s.conn = table.engine_now().connect(unbracketed(c.origin.host),
                                            static_cast<std::uint16_t>(c.origin.port), c.options,
                                            &error);
        if (!s.conn)
          throw std::runtime_error("net-connect: " + error);
        const std::string handle = "tcp:" + std::to_string(table.next++);
        table.by_conn.emplace(s.conn, handle);
        table.open.emplace(handle, std::move(s));
        return se::value_t(handle);
      });

  // (net-poll H [MAX]): the events in, at most MAX (all by default), never waiting.
  se::builtins::register_fn(
      env, "net-poll", [check_live, owner, &table](std::span<const se::value_t> args) {
        check_live("net-poll");
        const std::string handle = arg_text(args, 0);
        const std::int64_t max = args.size() > 1 ? int_of(args[1], "net-poll: MAX") : 0;
        if (max < 0)
          throw std::runtime_error("net-poll: MAX is 0 (all) or more");
        std::vector<SocketEvent> evs;
        {
          std::lock_guard<std::mutex> lock(table.mutex);
          Socket *s = table.find(handle, owner);
          if (!s)
            throw std::runtime_error("net-poll: no socket '" + handle +
                                     "' (closed, or not one net-connect returned)");
          evs = table.take(*s, static_cast<std::size_t>(max));
        }
        return events_value(std::move(evs));
      });

  // (net-recv H [SECONDS]) / (net-recv-async ...): the events in, waiting up to SECONDS (30) for
  // one; an empty list when none came, or when H is closed with nothing left to take.
  se::register_async_fn(
      env, host, "net-recv",
      [check_live, owner, &table](std::span<const se::value_t> args) -> se::async_work {
        check_live("net-recv");
        const std::string handle = arg_text(args, 0);
        const double secs = args.size() > 1 ? seconds_of(args[1], "net-recv: SECONDS") : 30;
        {
          std::lock_guard<std::mutex> lock(table.mutex);
          if (!table.find(handle, owner))
            throw std::runtime_error("net-recv: no socket '" + handle +
                                     "' (closed, or not one net-connect returned)");
        }
        se::async_work work;
        work.kernel = [handle, secs, owner, &table](se::async_call &call) -> se::value_t {
          const auto deadline = std::chrono::steady_clock::now() +
                                std::chrono::milliseconds(static_cast<std::int64_t>(
                                    std::max(0.0, std::min(secs, 3600.0)) * 1000));
          std::unique_lock<std::mutex> lock(table.mutex);
          for (;;) {
            Socket *s = table.find(handle, owner);
            if (!s)
              return events_value({});
            if (!s->events.empty())
              return events_value(table.take(*s, 0));
            const auto now = std::chrono::steady_clock::now();
            if (s->state == Socket::phase::closed || now >= deadline || table.stopping ||
                call.cancel_requested())
              return events_value({});
            // A slice at a time, to see a cancel.
            table.came.wait_until(lock, std::min(deadline, now + std::chrono::milliseconds(100)));
          }
        };
        return work;
      },
      io);

  // (net-send H DATA): DATA, bytes or a string (as UTF-8), queued to go out; true. An error once
  // H is closed.
  se::builtins::register_fn(
      env, "net-send", [check_live, owner, &table](std::span<const se::value_t> args) {
        check_live("net-send");
        const std::string handle = arg_text(args, 0);
        std::string_view data;
        if (args.size() > 1) {
          if (const std::string *s = std::get_if<std::string>(&args[1].v))
            data = *s;
          else if (const se::bytes_value *b = std::get_if<se::bytes_value>(&args[1].v))
            data = b->data;
          else
            throw std::runtime_error("net-send: DATA is bytes or a string");
        } else {
          throw std::runtime_error("net-send: (net-send H DATA)");
        }
        std::lock_guard<std::mutex> lock(table.mutex);
        Socket *s = table.find(handle, owner);
        if (!s)
          throw std::runtime_error("net-send: no socket '" + handle +
                                   "' (closed, or not one net-connect returned)");
        if (s->state == Socket::phase::closed)
          throw std::runtime_error("net-send: " + handle + " is closed (" + s->reason + ")");
        if (table.engine)
          table.engine->send(s->conn, data);
        s->sent += data.size();
        return se::value_t(true);
      });

  // (net-set-framing H FRAMING): its framing from the next byte not yet split; true.
  se::builtins::register_fn(
      env, "net-set-framing", [check_live, owner, &table](std::span<const se::value_t> args) {
        check_live("net-set-framing");
        const std::string handle = arg_text(args, 0);
        if (args.size() < 2)
          throw std::runtime_error("net-set-framing: (net-set-framing H FRAMING)");
        cvc::net::framing f = framing_of(args[1], "net-set-framing");
        std::lock_guard<std::mutex> lock(table.mutex);
        Socket *s = table.find(handle, owner);
        if (!s)
          throw std::runtime_error("net-set-framing: no socket '" + handle +
                                   "' (closed, or not one net-connect returned)");
        if (s->state == Socket::phase::closed)
          throw std::runtime_error("net-set-framing: " + handle + " is closed (" + s->reason + ")");
        if (table.engine)
          table.engine->set_framing(s->conn, std::move(f));
        return se::value_t(true);
      });

  // (net-close H [FLUSH]): close and forget H (FLUSH, true by default: what is queued goes out
  // first). True when it was still open; a closed or unknown handle is no error.
  se::builtins::register_fn(env, "net-close", [owner, &table](std::span<const se::value_t> args) {
    const std::string handle = arg_text(args, 0);
    bool flush = true;
    if (args.size() > 1)
      if (const bool *b = std::get_if<bool>(&args[1].v))
        flush = *b;
    std::lock_guard<std::mutex> lock(table.mutex);
    Socket *s = table.find(handle, owner);
    if (!s)
      return se::value_t(false);
    const bool was = s->state != Socket::phase::closed;
    if (was && table.engine)
      table.engine->close(s->conn, flush);
    table.by_conn.erase(s->conn);
    table.open.erase(handle);
    table.came.notify_all(); // a net-recv waiting on it ends
    return se::value_t(was);
  });

  // (net-status H): {state peer local tls_version tls_peer_keyprint sent received reason
  // message}, or nil for a handle not there.
  se::builtins::register_fn(env, "net-status", [owner, &table](std::span<const se::value_t> args) {
    std::lock_guard<std::mutex> lock(table.mutex);
    const Socket *s = table.find(arg_text(args, 0), owner);
    if (!s)
      return se::value_t();
    return se::make_dict({
        {"state", se::value_t(std::string(phase_name(s->state)))},
        {"url", se::value_t(s->origin.str())},
        {"peer", se::value_t(host_port(s->info.peer_address, s->info.peer_port))},
        {"local", se::value_t(host_port(s->info.local_address, s->info.local_port))},
        {"tls_version", se::value_t(s->info.tls_version)},
        {"tls_peer_keyprint", se::value_t(s->info.tls_peer_keyprint)},
        {"sent", se::value_t(static_cast<std::int64_t>(s->sent))},
        {"received", se::value_t(static_cast<std::int64_t>(s->received))},
        {"unread", se::value_t(static_cast<std::int64_t>(s->unread))},
        {"reason", se::value_t(s->reason)},
        {"message", se::value_t(s->message)},
    });
  });

  // (net-open? H): whether H is connected and not closed.
  se::builtins::register_fn(env, "net-open?", [owner, &table](std::span<const se::value_t> args) {
    std::lock_guard<std::mutex> lock(table.mutex);
    const Socket *s = table.find(arg_text(args, 0), owner);
    return se::value_t(s && s->state == Socket::phase::open);
  });
}

} // namespace ariadne
} // namespace cvc

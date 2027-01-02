/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <cstring>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h> // register_action_intrinsics, Runtime::MountEvent
#include <cvc/ariadne/conference/relay_links.h>
#include <cvc/ariadne/conference/relay_session.h>
#include <cvc/ariadne/conference/room_intrinsics.h> // room_participant_path
#include <cvc/ariadne/conference/room_media.h>
#include <cvc/ariadne/loader.h>         // LoadResult
#include <cvc/ariadne/net_host.h>       // net_host_access: a sandbox's network
#include <cvc/ariadne/net_intrinsics.h> // NetAccess
#include <cvc/ariadne/principal.h>      // scope_principal: who calls
#include <cvc/core/app.h>
#include <cvc/net/call_token.h> // call_token_call: a call token's room
#include <cvc/net/net_policy.h> // parse_origin
#include <cvc/net/oidc.h>       // base64url_encode
#include <cvc/state/state.h>
#include <cvc/state/state_call_gate.h>  // kCallBearerPrefix, kCallRoomPrefix
#include <cvc/state/state_device_key.h> // load_device_seed, state_device_signer
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/types.h>
#include <map>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

namespace cvc {
namespace ariadne {
namespace conference {

namespace {

namespace se = cvc::state_exec;

// One link a document opened: the scope that opened it (its document's root, or a mounted
// application's), which alone may use or close it, and what its status leaves last said.
struct link_entry {
  std::shared_ptr<relay_session> session;
  std::string scope;
  std::string base; // <scope>.relays.<handle>
  bool call = false;
  // A world link (relay_links.h): the host's conference holds the connection, not `session`
  // (null); `left` once the user has been handed back (the link ended, or closed).
  bool world = false;
  bool left = false;
  // It serves its scope (calls, subscribe): the scope's room-call goes through it, and its
  // subscriptions are linked under the scope, as an application's relay: block's are.
  bool serves = false;
  std::map<std::string, std::string> shown; // leaf -> value written
};

// Whether SCOPE is at or under OWNER ("" is the app's root, which holds every scope).
bool under(const std::string &scope, const std::string &owner) {
  return owner.empty() || scope == owner ||
         (scope.size() > owner.size() && scope.compare(0, owner.size(), owner) == 0 &&
          scope[owner.size()] == cvc::state::SEPARATOR[0]);
}

// The links of one host's runtime: its hooks hold it, so its links close as the runtime goes.
struct link_table {
  explicit link_table(cvc::app &a) : app(a) {}
  cvc::app &app;
  std::weak_ptr<relay_session> host;
  std::mutex mu;
  std::map<std::string, link_entry> links; // by handle
  // Closed links whose dial is still under way: let go once it is over, so a close never waits
  // for a dial's timeout.
  std::vector<std::shared_ptr<relay_session>> closing;
  std::uint64_t next = 1;
  bool narrowed = false;
  world_link_host world; // the host's hand-over, if it walks a user (set_world_link_host)

  // A world link's status, from the host; the user handed back once it has ended. Under mu.
  void show_world(link_entry &e) {
    world_link_status st{"ended", "the host stopped walking the user"};
    if (world.status)
      st = world.status();
    put(e, "state", st.state);
    put(e, "error", st.error);
    put(e, "pid", st.pid);
    put(e, "room", st.room);
    if (st.state == "ended")
      hand_back(e);
  }
  void hand_back(link_entry &e) {
    if (!e.world || e.left)
      return;
    e.left = true;
    if (world.leave)
      world.leave();
  }

  // Its state, error, pid and room, written where they changed. Under mu.
  void show(link_entry &e) {
    if (e.world) {
      show_world(e);
      return;
    }
    relay_session &s = *e.session;
    std::string state = "connecting", error;
    if (s.ended()) {
      state = "ended";
      error = s.refusal();
      if (error.empty()) {
        const std::string st = s.status(); // "ended (why)"
        const std::size_t open = st.find(" (");
        error =
            open == std::string::npos ? std::string() : st.substr(open + 2, st.size() - open - 3);
      }
    } else if (s.joined()) {
      // A call's link is in its room once the relay has written it there (it joins the member as it
      // admits it, after its device proof): till then it may still be refused.
      // Pinned: the link's own thread may be applying the relay's deletes.
      const cvc::state::state_ptr joined =
          e.call ? app.root().findDescendantShared(room_participant_path(s.room(), s.pid()) +
                                                   cvc::state::SEPARATOR + "presence" +
                                                   cvc::state::SEPARATOR + "joined")
                 : cvc::state::state_ptr();
      state = !e.call || (joined && joined->value() == "1") ? "joined" : "connecting";
    } else if (s.status() != "dialing") {
      error = s.status(); // waiting for a credential, or lost and dialing again
    }
    put(e, "state", state);
    put(e, "error", error);
    put(e, "pid", s.pid());
    put(e, "room", s.room());
  }
  void put(link_entry &e, const std::string &leaf, const std::string &value) {
    auto [it, fresh] = e.shown.try_emplace(leaf);
    if (!fresh && it->second == value)
      return;
    it->second = value;
    cvc::state::instance(app)(e.base + cvc::state::SEPARATOR + leaf).value(value);
  }

  // More than one relay in the app: each session sends only its own participant and takes only
  // its own room (relay_session.h), the document's relay: block's too once it has started.
  void narrow_host() {
    if (narrowed || links.empty())
      return;
    if (const std::shared_ptr<relay_session> h = host.lock(); h && h->started()) {
      h->own_writes_only();
      h->own_room_only();
      narrowed = true;
    }
  }
  // A host that is not a relay: block's session (arigl's conference) is narrowed by its own
  // callback, on the frame's thread (pump): once, as the first link opens.
  std::function<void()> narrow_other;
  bool narrowed_other = false;
  void narrow_other_host() {
    if (narrowed_other || links.empty() || !narrow_other)
      return;
    narrow_other();
    narrowed_other = true;
  }

  // Close link IT (under mu): its state says closed, a scope it served calls through none of
  // its own again, and the session is let go.
  void close(std::map<std::string, link_entry>::iterator it) {
    hand_back(it->second);
    put(it->second, "state", "closed");
    if (it->second.serves)
      it->second.session->remove_scope(it->second.scope);
    if (it->second.session)
      closing.push_back(std::move(it->second.session));
    links.erase(it);
  }
  // The open link serving SCOPE's calls, "" for none. Under mu.
  std::string serving(const std::string &scope) const {
    for (const auto &[h, e] : links)
      if (e.serves && e.scope == scope)
        return h;
    return std::string();
  }
  // Close every link opened under SCOPE (its document loaded again, or its application closed).
  void close_scope(const std::string &scope) {
    std::lock_guard<std::mutex> lk(mu);
    for (auto it = links.begin(); it != links.end();) {
      const auto next_it = std::next(it);
      if (under(it->second.scope, scope))
        close(it);
      it = next_it;
    }
  }

  // Each frame: keep every link (its dial, its writes, a lost one), say where each stands, and let
  // a closed one go once its dial is over.
  void pump() {
    std::vector<std::shared_ptr<relay_session>> done; // they leave their relays after the lock
    std::lock_guard<std::mutex> lk(mu);
    narrow_host();
    narrow_other_host();
    for (auto &[h, e] : links) {
      if (e.session)
        e.session->pump();
      show(e);
    }
    for (auto it = closing.begin(); it != closing.end();) {
      if ((*it)->dialing()) {
        (*it)->pump(); // takes the dial's result once it is over
        ++it;
      } else {
        done.push_back(std::move(*it));
        it = closing.erase(it);
      }
    }
  }
};

// Where the verbs find the runtime's table: an app slot holding it weakly.
struct link_slot {
  static constexpr const char *app_slot = "cvc.ariadne.relay-links";
  std::mutex mu;
  std::weak_ptr<link_table> table;
  std::shared_ptr<link_table> get() {
    std::lock_guard<std::mutex> lk(mu);
    return table.lock();
  }
};

std::string text_arg(std::span<const se::value_t> args, std::size_t i) {
  if (args.size() <= i)
    return std::string();
  const std::string *s = std::get_if<std::string>(&args[i].v);
  return s ? *s : std::string();
}
std::string dict_text(const se::value_t &d, const char *key) {
  const se::value_t *v = se::field(d, key);
  const std::string *s = v ? std::get_if<std::string>(&v->v) : nullptr;
  return s ? *s : std::string();
}

// OPTS' subscribe: a published namespace's name, or a list of them. Each is one state key segment
// that is not one of the keys the link and its calls write under the scope.
std::vector<std::string> subscribe_list(const se::value_t &d) {
  std::vector<std::string> out;
  const se::value_t *v = se::field(d, "subscribe");
  if (!v || v->is_nil())
    return out;
  const auto add = [&out](const se::value_t &item) {
    const std::string *s = std::get_if<std::string>(&item.v);
    if (!s)
      throw se::dsl_error("TypeError", "relay-open: subscribe is a namespace's name or a list of "
                                       "them");
    bool ok = !s->empty() && !(s->front() >= '0' && s->front() <= '9');
    for (const char c : *s)
      ok = ok &&
           ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_');
    if (!ok)
      throw se::dsl_error("ValueError", "relay-open: subscribe: '" + *s +
                                            "' is not a namespace's name (letters, digits and _, "
                                            "not starting with a digit)");
    if (*s == "relay" || *s == "relays" || *s == "calls" || *s == "conf")
      throw se::dsl_error("ValueError", "relay-open: subscribe: '" + *s +
                                            "' is a key the relay writes itself, not a namespace");
    if (std::find(out.begin(), out.end(), *s) == out.end())
      out.push_back(*s);
  };
  if (const se::list_ptr *l = std::get_if<se::list_ptr>(&v->v)) {
    if (*l)
      for (const se::value_t &item : **l)
        add(item);
  } else {
    add(*v);
  }
  return out;
}

// relay_link_refusal, raised.
void check_scope(cvc::app &app, const std::string &scope, const char *verb,
                 const std::string &url) {
  if (const std::string why = relay_link_refusal(app, scope, verb, url); !why.empty())
    throw se::dsl_error("PermissionError", std::string(verb) + ": " + why);
}

// (relay-open URL {world: #t ...}): the host's conference takes the user who walks the document's
// world into J's room (relay_links.h), and the handle stands for it.
se::value_t open_world_link(link_table &t, const std::string &scope, const relay_join &j,
                            bool call) {
  if (call)
    throw se::dsl_error("ValueError", "relay-open: a call's link carries no world (world: #t goes "
                                      "with a room's link)");
  std::lock_guard<std::mutex> lk(t.mu);
  if (!t.world.join)
    throw se::dsl_error("RuntimeError",
                        "relay-open: world: this host walks no user in the document's world to "
                        "hand over (arigl does, where it walks one alone)");
  for (const auto &[h, e] : t.links)
    if (e.world)
      throw se::dsl_error("RuntimeError", "relay-open: world: link " + h +
                                              " already holds the user (relay-close it first)");
  const std::string handle = "rl" + std::to_string(t.next++);
  if (const std::string why = t.world.join(j); !why.empty())
    throw se::dsl_error("RuntimeError", "relay-open: world: " + why);
  link_entry &e = t.links[handle];
  e.scope = scope;
  e.world = true;
  e.base = (scope.empty() ? std::string() : scope + cvc::state::SEPARATOR) + "relays" +
           cvc::state::SEPARATOR + handle;
  t.narrow_host(); // the relay: block's session sends only its own participant from now on
  t.show(e);
  return se::value_t(handle);
}

// (relay-open URL OPTS): the handle.
se::value_t open_link(link_table &t, const std::string &scope, std::span<const se::value_t> args) {
  const std::string url = text_arg(args, 0);
  if (url.empty())
    throw se::dsl_error("ValueError", "relay-open: expected the relay's URL first");
  check_scope(t.app, scope, "relay-open", url);
  relay_join j;
  j.url = url;
  bool call = false, serves = false;
  call_e2ee::options e2ee;
  if (args.size() > 1 && !args[1].is_nil()) {
    if (!std::get_if<se::dict_ptr>(&args[1].v))
      throw se::dsl_error("TypeError", "relay-open: OPTS is a dict (call, call_keys, call_issuer, "
                                       "token, room, name, calls, subscribe, world)");
    j.subscribe = subscribe_list(args[1]);
    if (const se::value_t *c = se::field(args[1], "calls"); c && !c->is_nil()) {
      const bool *b = std::get_if<bool>(&c->v);
      if (!b)
        throw se::dsl_error("TypeError", "relay-open: calls is #t or #f");
      serves = *b;
    }
    serves = serves || !j.subscribe.empty();
    const std::string token = dict_text(args[1], "call");
    const std::string room_token = dict_text(args[1], "token");
    const std::string room = dict_text(args[1], "room");
    const std::string name = dict_text(args[1], "name");
    if (!token.empty() && !room_token.empty())
      throw se::dsl_error("ValueError", "relay-open: a link takes a call token or a room token");
    if (!token.empty() && serves)
      throw se::dsl_error("ValueError", "relay-open: a call's link carries its call alone: calls "
                                        "and subscribe are for a room's link");
    if (serves && scope.empty())
      throw se::dsl_error("ValueError",
                          "relay-open: calls and subscribe serve a document's or an "
                          "application's scope, and this program's is the app's root");
    if (!token.empty()) {
      const std::string id = cvc::net::call_token_call(token);
      if (id.empty())
        throw se::dsl_error("ValueError", "relay-open: `call` is not a call token (it names no "
                                          "call)");
      call = true;
      j.token = std::string(cvc::kCallBearerPrefix) + token;
      j.room = std::string(cvc::kCallRoomPrefix) + id;
      if (!room.empty() && room != j.room)
        throw se::dsl_error("ValueError", "relay-open: a call's room is " + j.room);
      // A call's media is end-to-end encrypted (ARIADNE_CALLS.md §4): each member checks the
      // others' tokens under TX.WTF's keys, which the app has from TX.WTF, never from the relay.
      // Without them it fails closed.
      const std::string keys = dict_text(args[1], "call_keys");
      const std::string issuer = dict_text(args[1], "call_issuer");
      if (keys.empty() || issuer.empty())
        throw se::dsl_error("ValueError",
                            "relay-open: a call's link needs call_keys (TX.WTF's GET /calls/keys) "
                            "and call_issuer (its base URL): its media is end-to-end encrypted, "
                            "and a member checks the others' tokens with them");
      std::string why;
      const std::optional<cvc::net::call_key_set> set = cvc::net::parse_call_keys(keys, &why);
      if (!set)
        throw se::dsl_error("ValueError", "relay-open: call_keys: " + why);
      e2ee.call = id;
      e2ee.room = j.room;
      e2ee.token = token;
      e2ee.issuer = issuer;
      e2ee.keys = *set;
    } else {
      // A call's token, or a call's room, only as a call's link (call:), so its media is end-to-end
      // encrypted: never as a room token's link, which would send it in the clear.
      if (room_token.compare(0, std::strlen(cvc::kCallBearerPrefix), cvc::kCallBearerPrefix) == 0)
        throw se::dsl_error("ValueError", "relay-open: a call's token goes in `call`, with "
                                          "call_keys and call_issuer, not in `token`");
      if (room.compare(0, std::strlen(cvc::kCallRoomPrefix), cvc::kCallRoomPrefix) == 0)
        throw se::dsl_error("ValueError", "relay-open: " + room +
                                              " is a call's room: open it with `call`, call_keys "
                                              "and call_issuer");
      j.token = room_token;
      if (!room.empty())
        j.room = room;
    }
    j.name = name.empty() ? (call ? "call" : "link") : name;
  } else {
    j.name = "link";
  }
  const se::value_t *world =
      args.size() > 1 && !args[1].is_nil() ? se::field(args[1], "world") : nullptr;
  const bool *wants_world = world ? std::get_if<bool>(&world->v) : nullptr;
  if (world && !world->is_nil() && !wants_world)
    throw se::dsl_error("TypeError", "relay-open: `world` is #t or #f");
  if (wants_world && *wants_world) {
    if (serves)
      throw se::dsl_error("ValueError", "relay-open: a world link carries its user alone: calls "
                                        "and subscribe are for a room's link");
    return open_world_link(t, scope, j, call);
  }
  std::string handle;
  {
    std::lock_guard<std::mutex> lk(t.mu);
    if (serves)
      if (const std::string other = t.serving(scope); !other.empty())
        throw se::dsl_error("ValueError", "relay-open: " + other +
                                              " serves this scope's calls already: close it "
                                              "first");
    handle = "rl" + std::to_string(t.next++);
  }
  const std::string base = (scope.empty() ? std::string() : scope + cvc::state::SEPARATOR) +
                           "relays" + cvc::state::SEPARATOR + handle;
  auto s = std::make_shared<relay_session>(t.app);
  s->set_app_wide(false); // room-call's app-wide client stays the document's relay: link's
  s->set_once(call);
  if (call) {
    e2ee.base = base;
    s->set_call_e2ee(std::move(e2ee));
  }
  // More than one relay in the app: this one sends only its own participant and takes only its
  // room, both set before its dial starts.
  s->own_writes_only();
  s->own_room_only();
  if (const std::string e = s->begin(j); !e.empty())
    throw se::dsl_error("ValueError", "relay-open: " + e);
  std::lock_guard<std::mutex> lk(t.mu);
  if (serves) {
    // Another relay-open of this scope's may have won while this one began.
    if (const std::string other = t.serving(scope); !other.empty()) {
      t.closing.push_back(std::move(s));
      throw se::dsl_error("ValueError", "relay-open: " + other +
                                            " serves this scope's calls already: close it first");
    }
    // The scope's room-call and room-run go through it (unavailable until it joins), its
    // relay.status is at <scope>.relay, and its subscriptions are linked under the scope.
    s->add_scope(scope, j.subscribe);
  }
  link_entry &e = t.links[handle];
  e.session = std::move(s);
  e.scope = scope;
  e.call = call;
  e.serves = serves;
  e.base = base;
  t.narrow_host();
  t.show(e);
  return se::value_t(handle);
}

// (relay-close H): whether it was open, and SCOPE's.
se::value_t close_link(link_table &t, const std::string &scope, std::span<const se::value_t> args) {
  std::lock_guard<std::mutex> lk(t.mu);
  const auto it = t.links.find(text_arg(args, 0));
  if (it == t.links.end() || it->second.scope != scope)
    return se::value_t(false);
  t.close(it);
  return se::value_t(true);
}

} // namespace

std::string guest_challenge_message(const std::string &url, const std::string &challenge) {
  std::string m = "txwtf-guest-v1";
  m.push_back('\0');
  m += url;
  m.push_back('\0');
  m += challenge;
  return m;
}

guest_signature sign_guest_challenge(const std::string &seed, const std::string &url,
                                     const std::string &challenge) {
  if (url.empty() || challenge.empty() || url.find('\0') != std::string::npos ||
      challenge.find('\0') != std::string::npos)
    return {};
  const std::shared_ptr<const cvc::state_device_signer> key =
      cvc::state_device_signer::derive(seed, url);
  const std::string sig = key ? key->sign(guest_challenge_message(url, challenge)) : std::string();
  if (sig.empty())
    return {};
  return {cvc::net::oidc::base64url_encode(key->public_key()),
          cvc::net::oidc::base64url_encode(sig)};
}

std::string relay_link_refusal(cvc::app &app, const std::string &scope, const std::string &verb,
                               const std::string &url) {
  const ScopePrincipal who = scope_principal(app, scope);
  if (who.local())
    return std::string();
  // A sandboxed application never signs with this device's keys, nor learns them: a remote:
  // application could otherwise sign another instance's challenge as this device.
  if (verb != "relay-open")
    return "this device's keys are the host's, which " + who.principal + " may not use";
  // It reaches a relay only where its own principal's network does (#1715's rule for a mounted
  // application's relay: block).
  const std::optional<NetAccess> access = net_host_access(app, scope);
  if (!access)
    return who.principal + " runs with this host's network off";
  std::string why;
  const std::optional<cvc::net::Origin> to =
      cvc::net::parse_origin(relay_credential_origin(url), &why);
  if (!to || (access->policy && !access->policy->allows(*to)))
    return who.principal + " may not reach " + url +
           " (a net.origin grant names the origins it may)";
  return std::string();
}

bool set_world_link_host(cvc::app &app, world_link_host host) {
  const std::shared_ptr<link_table> t = app.slot<link_slot>().get();
  if (!t)
    return false;
  std::lock_guard<std::mutex> lk(t->mu);
  t->world = std::move(host);
  return true;
}

void attach_relay_links(cvc::app &app, AppRuntime &rt, std::weak_ptr<relay_session> host,
                        std::function<void()> narrow_host) {
  auto table = std::make_shared<link_table>(app);
  table->host = std::move(host);
  table->narrow_other = std::move(narrow_host);
  {
    link_slot &slot = app.slot<link_slot>();
    std::lock_guard<std::mutex> lk(slot.mu);
    slot.table = table;
  }
  rt.add_frame_hook([table] { table->pump(); });
  // A link goes with the document or application that opened it: the document loading again, or
  // an application closing.
  const std::string prefix = rt.prefix();
  rt.add_load_hook(
      [table, prefix](LoadResult &, const std::string &) { table->close_scope(prefix); });
  rt.add_mount_hook([table](const Runtime::MountEvent &e) {
    if (!e.opened)
      table->close_scope(e.scope);
  });
  register_action_intrinsics(
      app, "cvc.ariadne.relay-links",
      [&app](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        const std::string scope = ictx.root_path;
        se::builtins::register_fn(
            env, "relay-device-key",
            [&app, scope](std::span<const se::value_t> args) -> se::value_t {
              const std::string url = text_arg(args, 0);
              if (url.empty() || url.find('\0') != std::string::npos)
                throw se::dsl_error("ValueError", "relay-device-key: expected a URL");
              check_scope(app, scope, "relay-device-key", url);
              const auto key = cvc::state_device_signer::derive(cvc::load_device_seed(), url);
              if (!key)
                throw se::dsl_error("RuntimeError", "relay-device-key: this host has no device "
                                                    "key (no OpenSSL, or no seed)");
              return se::value_t(cvc::net::oidc::base64url_encode(key->public_key()));
            });
        se::builtins::register_fn(
            env, "device-sign-challenge",
            [&app, scope](std::span<const se::value_t> args) -> se::value_t {
              const std::string url = text_arg(args, 0), challenge = text_arg(args, 1);
              if (url.empty() || challenge.empty() || url.find('\0') != std::string::npos ||
                  challenge.find('\0') != std::string::npos)
                throw se::dsl_error("ValueError", "device-sign-challenge: expected the instance's "
                                                  "URL and its challenge, with no NUL in either");
              check_scope(app, scope, "device-sign-challenge", url);
              const guest_signature g =
                  sign_guest_challenge(cvc::load_device_seed(), url, challenge);
              if (g.key.empty())
                throw se::dsl_error("RuntimeError", "device-sign-challenge: this host has no "
                                                    "device key (no OpenSSL, or no seed)");
              return se::make_dict(
                  {{"key", se::value_t(g.key)}, {"signature", se::value_t(g.signature)}});
            });
        se::builtins::register_fn(
            env, "relay-open", [&app, scope](std::span<const se::value_t> args) -> se::value_t {
              const std::shared_ptr<link_table> t = app.slot<link_slot>().get();
              if (!t)
                throw se::dsl_error("RuntimeError", "relay-open: this host opens no relay links");
              return open_link(*t, scope, args);
            });
        se::builtins::register_fn(
            env, "relay-close", [&app, scope](std::span<const se::value_t> args) -> se::value_t {
              const std::shared_ptr<link_table> t = app.slot<link_slot>().get();
              return t ? close_link(*t, scope, args) : se::value_t(false);
            });
      },
      se::provider_affinity::host_proxied);
}

std::shared_ptr<relay_session> relay_link(cvc::app &app, const std::string &scope,
                                          const std::string &handle) {
  const std::shared_ptr<link_table> t = app.slot<link_slot>().get();
  if (!t)
    return nullptr;
  std::lock_guard<std::mutex> lk(t->mu);
  const auto it = t->links.find(handle);
  return it == t->links.end() || it->second.scope != scope ? nullptr : it->second.session;
}

namespace {
// SCOPE's link H, and where its media's state goes: a handle SCOPE's relay-open returned
// (<scope>.relays.<h>), or "relay", the relay: block SCOPE holds alone (<scope>.relay). Null and
// WHY for neither.
std::shared_ptr<relay_session> held_link(cvc::app &app, const std::string &scope,
                                         const std::string &h, std::string &base,
                                         std::string &why) {
  if (h == kRelayBlockLink) {
    base = scope.empty() ? std::string("relay") : scope + cvc::state::SEPARATOR + "relay";
    if (std::shared_ptr<relay_session> s = relay_held_by(app, scope))
      return s;
    why = "this document holds no relay: link of its own (an application on its host's relay, "
          "or sharing one, sends only on a link it opens: relay-open)";
    return nullptr;
  }
  if (const std::shared_ptr<link_table> t = app.slot<link_slot>().get()) {
    std::lock_guard<std::mutex> lk(t->mu);
    if (const auto it = t->links.find(h); it != t->links.end() && it->second.scope == scope) {
      base = it->second.base;
      return it->second.session;
    }
  }
  why = "'" + h + "' is not a link this document opened (relay-open), nor \"relay\"";
  return nullptr;
}
} // namespace

std::shared_ptr<room_media_client> relay_link_media(cvc::app &app, const std::string &scope,
                                                    const std::string &handle, std::string &why) {
  std::string base;
  const std::shared_ptr<relay_session> s = held_link(app, scope, handle, base, why);
  if (!s)
    return nullptr;
  std::shared_ptr<room_media_client> m = s->media(base);
  if (!m)
    why = "link '" + handle + "' is not ready: its room is not known yet";
  return m;
}

std::string relay_link_media_base(cvc::app &app, const std::string &scope,
                                  const std::string &handle) {
  std::string base, why;
  return held_link(app, scope, handle, base, why) ? base : std::string();
}

} // namespace conference
} // namespace ariadne
} // namespace cvc

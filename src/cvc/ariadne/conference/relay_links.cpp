/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h> // register_action_intrinsics
#include <cvc/ariadne/conference/relay_links.h>
#include <cvc/ariadne/conference/relay_session.h>
#include <cvc/ariadne/conference/room_intrinsics.h> // room_participant_path
#include <cvc/core/app.h>
#include <cvc/net/call_token.h> // call_token_call: a call token's room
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

namespace cvc {
namespace ariadne {
namespace conference {

namespace {

namespace se = cvc::state_exec;

// One link a document opened, and what its status leaves last said.
struct link_entry {
  std::shared_ptr<relay_session> session;
  std::string base; // <document root>.relays.<handle>
  bool call = false;
  std::map<std::string, std::string> shown; // leaf -> value written
};

// The links of one host's runtime: the frame hook holds it, so its links close as the runtime goes.
struct link_table {
  explicit link_table(cvc::app &a) : app(a) {}
  cvc::app &app;
  std::weak_ptr<relay_session> host;
  std::mutex mu;
  std::map<std::string, link_entry> links; // by handle
  std::uint64_t next = 1;
  bool narrowed = false;

  // Its state, error, pid and room, written where they changed. Under mu.
  void show(link_entry &e) {
    relay_session &s = *e.session;
    std::string state = "connecting", error;
    if (s.ended()) {
      state = "ended";
      error = s.refusal();
      if (error.empty()) {
        // "ended (why)" from status()
        const std::string st = s.status();
        const std::size_t open = st.find(" (");
        error =
            open == std::string::npos ? std::string() : st.substr(open + 2, st.size() - open - 3);
      }
    } else if (s.joined()) {
      // A call's link is in its room once the relay has written it there (it joins the member as it
      // admits it, after its device proof): till then it may still be refused.
      cvc::state *joined =
          e.call ? app.root().findDescendant(room_participant_path(s.room(), s.pid()) +
                                             cvc::state::SEPARATOR + "presence" +
                                             cvc::state::SEPARATOR + "joined")
                 : nullptr;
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

  // Each frame: keep every link (its dial, its writes, a lost one), and say where each stands.
  void pump() {
    std::lock_guard<std::mutex> lk(mu);
    for (auto &[h, e] : links) {
      e.session->pump();
      show(e);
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

// This device's key for URL.
std::shared_ptr<const cvc::state_device_signer> device_key_for(const char *verb,
                                                               const std::string &url) {
  if (url.empty())
    throw se::dsl_error("ValueError", std::string(verb) + ": expected a URL first");
  std::shared_ptr<const cvc::state_device_signer> k =
      cvc::state_device_signer::derive(cvc::load_device_seed(), url);
  if (!k)
    throw se::dsl_error("RuntimeError", std::string(verb) +
                                            ": this host has no device key (no OpenSSL, or no "
                                            "seed could be read or made)");
  return k;
}

// (relay-open URL OPTS): the handle.
se::value_t open_link(link_table &t, const std::string &root, std::span<const se::value_t> args) {
  const std::string url = text_arg(args, 0);
  if (url.empty())
    throw se::dsl_error("ValueError", "relay-open: expected the relay's URL first");
  relay_join j;
  j.url = url;
  bool call = false;
  if (args.size() > 1 && !args[1].is_nil()) {
    if (!std::get_if<se::dict_ptr>(&args[1].v))
      throw se::dsl_error("TypeError", "relay-open: OPTS is a dict (call, token, room, name)");
    const std::string token = dict_text(args[1], "call");
    const std::string room_token = dict_text(args[1], "token");
    const std::string room = dict_text(args[1], "room");
    const std::string name = dict_text(args[1], "name");
    if (!token.empty() && !room_token.empty())
      throw se::dsl_error("ValueError", "relay-open: a link takes a call token or a room token");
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
    } else {
      j.token = room_token;
      if (!room.empty())
        j.room = room;
    }
    j.name = name.empty() ? (call ? "call" : "link") : name;
  } else {
    j.name = "link";
  }
  auto s = std::make_shared<relay_session>(t.app);
  s->set_app_wide(false); // room-call's app-wide client stays the document's relay: link's
  s->set_once(call);
  if (const std::string e = s->begin(j); !e.empty())
    throw se::dsl_error("ValueError", "relay-open: " + e);
  std::lock_guard<std::mutex> lk(t.mu);
  // More than one link in the app: each sends only its own participant (relay_session.h).
  s->own_writes_only();
  if (!t.narrowed)
    if (const std::shared_ptr<relay_session> host = t.host.lock(); host && host->started()) {
      host->own_writes_only();
      t.narrowed = true;
    }
  const std::string handle = "rl" + std::to_string(t.next++);
  link_entry &e = t.links[handle];
  e.session = std::move(s);
  e.call = call;
  e.base = (root.empty() ? std::string() : root + cvc::state::SEPARATOR) + "relays" +
           cvc::state::SEPARATOR + handle;
  t.show(e);
  return se::value_t(handle);
}

// (relay-close H): whether it was open.
se::value_t close_link(link_table &t, std::span<const se::value_t> args) {
  const std::string handle = text_arg(args, 0);
  std::shared_ptr<relay_session> gone;
  std::lock_guard<std::mutex> lk(t.mu);
  const auto it = t.links.find(handle);
  if (it == t.links.end())
    return se::value_t(false);
  t.put(it->second, "state", "closed");
  gone = std::move(it->second.session);
  t.links.erase(it);
  return se::value_t(true); // `gone` leaves the relay as it goes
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

void attach_relay_links(cvc::app &app, AppRuntime &rt, std::weak_ptr<relay_session> host) {
  auto table = std::make_shared<link_table>(app);
  table->host = std::move(host);
  {
    link_slot &slot = app.slot<link_slot>();
    std::lock_guard<std::mutex> lk(slot.mu);
    slot.table = table;
  }
  rt.add_frame_hook([table] { table->pump(); });
  register_action_intrinsics(
      app, "cvc.ariadne.relay-links",
      [&app](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        const std::string root = ictx.root_path;
        se::builtins::register_fn(
            env, "relay-device-key", [](std::span<const se::value_t> args) -> se::value_t {
              return se::value_t(cvc::net::oidc::base64url_encode(
                  device_key_for("relay-device-key", text_arg(args, 0))->public_key()));
            });
        se::builtins::register_fn(
            env, "device-sign-challenge", [](std::span<const se::value_t> args) -> se::value_t {
              const std::string url = text_arg(args, 0), challenge = text_arg(args, 1);
              if (challenge.empty())
                throw se::dsl_error("ValueError",
                                    "device-sign-challenge: expected the instance's URL and its "
                                    "challenge");
              const auto key = device_key_for("device-sign-challenge", url);
              const std::string sig = key->sign(guest_challenge_message(url, challenge));
              if (sig.empty())
                throw se::dsl_error("RuntimeError", "device-sign-challenge: signing failed");
              return se::make_dict(
                  {{"key", se::value_t(cvc::net::oidc::base64url_encode(key->public_key()))},
                   {"signature", se::value_t(cvc::net::oidc::base64url_encode(sig))}});
            });
        se::builtins::register_fn(
            env, "relay-open", [&app, root](std::span<const se::value_t> args) -> se::value_t {
              const std::shared_ptr<link_table> t = app.slot<link_slot>().get();
              if (!t)
                throw se::dsl_error("RuntimeError", "relay-open: this host opens no relay links");
              return open_link(*t, root, args);
            });
        se::builtins::register_fn(
            env, "relay-close", [&app](std::span<const se::value_t> args) -> se::value_t {
              const std::shared_ptr<link_table> t = app.slot<link_slot>().get();
              return t ? close_link(*t, args) : se::value_t(false);
            });
      },
      se::provider_affinity::host_proxied);
}

std::shared_ptr<relay_session> relay_link(cvc::app &app, const std::string &handle) {
  const std::shared_ptr<link_table> t = app.slot<link_slot>().get();
  if (!t)
    return nullptr;
  std::lock_guard<std::mutex> lk(t->mu);
  const auto it = t->links.find(handle);
  return it == t->links.end() ? nullptr : it->second.session;
}

} // namespace conference
} // namespace ariadne
} // namespace cvc

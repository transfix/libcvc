/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// A call link's end-to-end encrypted media: see inc/cvc/ariadne/conference/call_e2ee.h.

#include <algorithm>
#include <chrono>
#include <ctime>
#include <cvc/ariadne/conference/call_e2ee.h>
#include <cvc/ariadne/conference/call_frame.h>
#include <cvc/ariadne/conference/room_intrinsics.h> // room_participant_path
#include <cvc/ariadne/conference/room_net.h>        // read_participant_device_key
#include <cvc/ariadne/term_graphics.h>              // gfx::base64_encode / _decode
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_device_key.h>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <vector>
#ifdef CVC_HAVE_SODIUM
#include <sodium.h>
#endif

namespace cvc {
namespace ariadne {
namespace conference {

namespace {

namespace cn = cvc::net;

constexpr double kJoinSwitchS = 1.0; // after a join, send under the new key by then at the latest
constexpr double kOldKeyS = 2.0;     // a peer's previous key opens this long after its next's first
constexpr double kShowS = 1.0;       // the counters and members are shown this often
constexpr unsigned char kHelloVersion = 1;

std::string join(const std::string &base, std::initializer_list<std::string> segs) {
  std::string s = base;
  for (const std::string &seg : segs) {
    if (!s.empty())
      s += cvc::state::SEPARATOR;
    s += seg;
  }
  return s;
}

std::string b64(const std::string &bytes) {
  return gfx::base64_encode(reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size());
}
std::string unb64(const std::string &text) {
  std::string out;
  return gfx::base64_decode(text, out) ? out : std::string();
}

std::string value_at(cvc::app &app, const std::string &path) {
  cvc::state *n = app.root().findDescendant(path);
  return n ? n->value() : std::string();
}

// Changed-only, the first write of a new leaf touched first so the distributed-state adapter
// replicates it (room_net.cpp's set_changed_once, for this member's own subtree).
void set_changed(cvc::app &app, const std::string &path, const std::string &val) {
  cvc::state *n = app.root().findDescendant(path);
  const std::string cur = n ? n->value() : std::string();
  if (n && cur == val)
    return;
  if (!cur.empty()) {
    n->value(val);
    return;
  }
  cvc::state &m = app.root()(path);
  m.touch();
  m.value(val);
}

double steady_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

#ifdef CVC_HAVE_SODIUM
const unsigned char *u8(const std::string &s) {
  return reinterpret_cast<const unsigned char *>(s.data());
}
#endif

void wipe(std::string &s) {
#ifdef CVC_HAVE_SODIUM
  if (!s.empty())
    sodium_memzero(s.data(), s.size());
#endif
  s.clear();
}

} // namespace

struct call_e2ee::impl {
  cvc::app *app = nullptr;
  options opt;
  std::string audience;

  // A key this member sends under.
  struct sending {
    std::uint32_t kid = 0;
    std::string key;
    call_frame_key fk;
    std::uint64_t ctr = 0;
  };
  // A key a peer sends under, as this member holds it.
  struct receiving {
    std::uint32_t kid = 0;
    call_frame_key fk;
    call_replay_window window;
    double first_frame_s = -1.0; // when its first frame opened
  };
  struct peer {
    bool present = false, verified = false;
    std::string token, hello, device_key; // what verified (a change is checked again)
    std::string why;                      // why it did not
    cn::call_claims claims;
    std::string rx, tx;          // the pair's crypto_kx keys: tx seals to it, rx opens from it
    std::vector<receiving> keys; // its keys, newest last (at most two)
    std::string wrap_seen;       // its call.keys.<this pid> as last taken
    std::uint64_t ok = 0, failed = 0, nokey = 0;
  };

  mutable std::mutex mu; // everything below: step(), seal() and open() take it
  bool stopped = false;
  unsigned char eph_pk[32] = {}, eph_sk[32] = {};
  std::string hello;
  bool hello_written = false;
  std::map<std::string, peer> peers;
  std::optional<sending> current, pending;
  double pending_since = 0.0;
  std::uint32_t next_kid = 0;
  bool exhausted = false; // the current key's counter reached its end: rekey
  double next_show = 0.0;
  std::vector<std::string> safety_devices; // what call.safety was made from

  std::string own(std::initializer_list<std::string> segs) const {
    return join(room_participant_path(opt.room, opt.pid), segs);
  }
  std::string of(const std::string &pid, std::initializer_list<std::string> segs) const {
    return join(room_participant_path(opt.room, pid), segs);
  }

  // A fresh key, wrapped for every verified present peer. Under mu.
  sending make_key() {
    sending k;
    k.kid = next_kid++;
    k.key.assign(kCallKeyBytes, '\0');
#ifdef CVC_HAVE_SODIUM
    randombytes_buf(k.key.data(), k.key.size());
#endif
    k.fk = call_frame_key(k.key);
    for (auto &[pid, p] : peers)
      if (p.present && p.verified)
        set_changed(*app, own({"call", "keys", pid}),
                    b64(call_wrap_key(p.tx, k.kid, k.key, opt.call, opt.pid, pid)));
    return k;
  }

  // PID's token, device key and hello: why it is not usable, or "" with P's claims and pair keys
  // made. Under mu.
  std::string verify(const std::string &pid, peer &p, const std::string &token,
                     const std::string &device_key, const std::string &hello_bytes) {
    if (token.empty())
      return "no call token";
    const cn::call_token_check c =
        cn::check_call_token_member(token, opt.keys, opt.issuer, audience, opt.call,
                                    static_cast<std::int64_t>(std::time(nullptr)));
    if (c.status != cn::call_token_status::ok)
      return "its call token: " + c.why;
    if (device_key.size() != 32 || c.claims.dk != device_key)
      return "its token's dk is not the relay's device.key for it";
    if (hello_bytes.size() != kCallHelloBytes ||
        static_cast<unsigned char>(hello_bytes[0]) != kHelloVersion)
      return "no hello";
    const std::string dk = hello_bytes.substr(1, 32), eph = hello_bytes.substr(33, 32),
                      sig = hello_bytes.substr(65, 64);
    if (dk != device_key)
      return "its hello is another device key's";
    if (!cvc::verify_device_proof(device_key, call_hello_message(opt.call, pid, dk, eph), sig))
      return "its hello is not signed by its device key";
#ifdef CVC_HAVE_SODIUM
    unsigned char rx[crypto_kx_SESSIONKEYBYTES], tx[crypto_kx_SESSIONKEYBYTES];
    // The lower pid (bytewise) is the client.
    const int made = opt.pid < pid ? crypto_kx_client_session_keys(rx, tx, eph_pk, eph_sk, u8(eph))
                                   : crypto_kx_server_session_keys(rx, tx, eph_pk, eph_sk, u8(eph));
    if (made != 0) {
      sodium_memzero(rx, sizeof rx);
      sodium_memzero(tx, sizeof tx);
      return "its ephemeral key is not usable";
    }
    wipe(p.rx);
    wipe(p.tx);
    p.rx.assign(reinterpret_cast<const char *>(rx), sizeof rx);
    p.tx.assign(reinterpret_cast<const char *>(tx), sizeof tx);
    sodium_memzero(rx, sizeof rx);
    sodium_memzero(tx, sizeof tx);
#else
    return "this build has no libsodium";
#endif
    p.claims = c.claims;
    return std::string();
  }

  // Who is verified, each step (changed-only); the frame counters each kShowS.
  void show(double now_s) {
    bool any = false;
    for (const auto &[pid, p] : peers) {
      const std::string m = join(opt.base, {"call", "members", pid});
      set_changed(*app, join(m, {"verified"}), p.verified ? "1" : "0");
      if (p.verified) {
        any = true;
        set_changed(*app, join(m, {"name"}), p.claims.name);
        set_changed(*app, join(m, {"sub"}), p.claims.sub);
        set_changed(*app, join(m, {"guest"}), p.claims.guest ? "1" : "0");
      }
    }
    set_changed(*app, join(opt.base, {"call", "e2ee"}), any ? "on" : "waiting");
    // The safety code (§4.5): the devices of every present verified member, this one's included,
    // so it changes only when the set of devices does ("" until another member verifies).
    std::vector<std::string> devices{opt.signer->public_key()};
    for (const auto &[pid, p] : peers)
      if (p.present && p.verified)
        devices.push_back(p.device_key);
    if (devices != safety_devices) {
      safety_devices = devices;
      std::vector<std::string> distinct = devices;
      std::sort(distinct.begin(), distinct.end());
      distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());
      set_changed(*app, join(opt.base, {"call", "safety"}),
                  any ? call_safety_code(opt.call, devices) : std::string());
      set_changed(*app, join(opt.base, {"call", "safety_members"}),
                  std::to_string(any ? distinct.size() : 1));
    }
    if (now_s < next_show)
      return;
    next_show = now_s + kShowS;
    for (const auto &[pid, p] : peers) {
      const std::string e = join(opt.base, {"media", pid, "e2ee"});
      set_changed(*app, join(e, {"ok"}), std::to_string(p.ok));
      set_changed(*app, join(e, {"failed"}), std::to_string(p.failed));
      set_changed(*app, join(e, {"nokey"}), std::to_string(p.nokey));
    }
  }
};

call_e2ee::call_e2ee() : _impl(new impl()) {}
call_e2ee::~call_e2ee() { stop(); }

std::unique_ptr<call_e2ee> call_e2ee::make(cvc::app &app, options opts, std::string &why) {
#ifdef CVC_HAVE_SODIUM
  if (!call_frame_available() || !cvc::device_keys_available()) {
    why = "this build cannot encrypt a call (no libsodium or device keys)";
    return nullptr;
  }
  if (!opts.signer || opts.signer->public_key().size() != 32) {
    why = "no device key for the relay";
    return nullptr;
  }
  const std::string audience = cn::call_token_audience(opts.token);
  const cn::call_token_check own =
      cn::check_call_token_member(opts.token, opts.keys, opts.issuer, audience, opts.call,
                                  static_cast<std::int64_t>(std::time(nullptr)));
  if (own.status != cn::call_token_status::ok) {
    why = "this member's own call token does not verify under call_keys: " + own.why;
    return nullptr;
  }
  if (own.claims.dk != opts.signer->public_key()) {
    why = "this member's call token names another device key";
    return nullptr;
  }
  std::unique_ptr<call_e2ee> e(new call_e2ee());
  impl &m = *e->_impl;
  m.app = &app;
  m.opt = std::move(opts);
  m.audience = audience;
  if (crypto_kx_keypair(m.eph_pk, m.eph_sk) != 0) {
    why = "no ephemeral key";
    return nullptr;
  }
  const std::string dk = m.opt.signer->public_key();
  const std::string eph(reinterpret_cast<const char *>(m.eph_pk), sizeof m.eph_pk);
  const std::string sig = m.opt.signer->sign(call_hello_message(m.opt.call, m.opt.pid, dk, eph));
  if (sig.size() != 64) {
    why = "the hello could not be signed";
    return nullptr;
  }
  m.hello.push_back(static_cast<char>(kHelloVersion));
  m.hello += dk;
  m.hello += eph;
  m.hello += sig;
  return e;
#else
  (void)app;
  (void)opts;
  why = "this build has no libsodium";
  return nullptr;
#endif
}

void call_e2ee::step(double now_s) {
  impl &m = *_impl;
  std::lock_guard<std::mutex> lk(m.mu);
  if (m.stopped)
    return;
  cvc::app &app = *m.app;
  if (!m.hello_written) {
    set_changed(app, m.own({"call", "hello"}), b64(m.hello));
    m.hello_written = true;
  }
  // Who is present, and whether each verifies.
  bool joined = false, left = false;
  std::set<std::string> seen;
  const std::string all = room_participant_path(m.opt.room, m.opt.pid);
  const std::string parent = all.substr(0, all.size() - m.opt.pid.size() - 1);
  if (cvc::state *ps = app.root().findDescendant(parent))
    for (const std::string &pid : ps->childNames()) {
      if (pid == m.opt.pid)
        continue;
      seen.insert(pid);
      impl::peer &p = m.peers[pid];
      const bool present = value_at(app, m.of(pid, {"presence", "joined"})) == "1";
      const std::string token = value_at(app, m.of(pid, {"call", "token"}));
      const std::string device_key = read_participant_device_key(app, m.opt.room, pid);
      const std::string hello = unb64(value_at(app, m.of(pid, {"call", "hello"})));
      if (present &&
          (!p.verified || token != p.token || hello != p.hello || device_key != p.device_key)) {
        const bool was = p.verified;
        const bool new_hello = was && hello != p.hello;
        p.why = m.verify(pid, p, token, device_key, hello);
        p.verified = p.why.empty();
        p.token = token;
        p.hello = hello;
        p.device_key = device_key;
        if (p.verified && (!was || new_hello)) { // a join, or its next connection: a new epoch
          p.keys.clear();
          p.wrap_seen.clear();
          joined = true;
        } else if (!p.verified && was) {
          left = true;
        }
      }
      if (p.present && !present && p.verified)
        left = true;
      p.present = present;
    }
  for (auto it = m.peers.begin(); it != m.peers.end();)
    if (!seen.count(it->first)) { // its subtree was removed
      if (it->second.verified)
        left = true;
      wipe(it->second.rx);
      wipe(it->second.tx);
      it = m.peers.erase(it);
    } else {
      ++it;
    }

  // Rekey: the first key at once; after a leave, a new one at once; after a join, a new one once
  // every member holds it.
  if (!m.current) {
    m.current = m.make_key();
    m.pending.reset();
  } else if (left || m.exhausted) {
    m.current = m.make_key();
    m.pending.reset();
    m.exhausted = false;
  } else if (joined) {
    m.pending = m.make_key();
    m.pending_since = now_s;
  }
  if (m.pending) {
    bool all_hold = true;
    for (const auto &[pid, p] : m.peers)
      if (p.present && p.verified &&
          value_at(app, m.of(pid, {"call", "acks", m.opt.pid})) != std::to_string(m.pending->kid))
        all_hold = false;
    if (all_hold || now_s - m.pending_since >= kJoinSwitchS) {
      m.current = std::move(m.pending);
      m.pending.reset();
    }
  }

  // The peers' keys for this member, and its acks.
  for (auto &[pid, p] : m.peers) {
    if (!p.present || !p.verified)
      continue;
    const std::string wrap = unb64(value_at(app, m.of(pid, {"call", "keys", m.opt.pid})));
    if (!wrap.empty() && wrap != p.wrap_seen) {
      p.wrap_seen = wrap;
      std::uint32_t kid = 0;
      std::string key;
      if (call_unwrap_key(p.rx, wrap, m.opt.call, pid, m.opt.pid, kid, key)) {
        bool have = false;
        for (const impl::receiving &r : p.keys)
          have = have || r.kid == kid;
        if (!have) {
          impl::receiving r;
          r.kid = kid;
          r.fk = call_frame_key(key);
          p.keys.push_back(std::move(r));
          if (p.keys.size() > 2)
            p.keys.erase(p.keys.begin());
        }
        wipe(key);
        set_changed(app, m.own({"call", "acks", pid}), std::to_string(kid));
      }
    }
    // Its previous key goes 2 s after the first frame under its next.
    if (p.keys.size() == 2 && p.keys.back().first_frame_s >= 0.0 &&
        steady_s() - p.keys.back().first_frame_s > kOldKeyS)
      p.keys.erase(p.keys.begin());
  }
  m.show(now_s);
}

bool call_e2ee::seal(cvc::media_frame &f) {
  impl &m = *_impl;
  std::lock_guard<std::mutex> lk(m.mu);
  if (m.stopped || !m.current || f.layer > kCallLayerMax)
    return false;
  if (m.current->ctr == UINT64_MAX) { // never in practice: the key is spent, so a new one
    m.exhausted = true;
    return false;
  }
  return call_frame_seal(m.current->fk, m.current->kid, m.current->ctr++, m.opt.call, f);
}

bool call_e2ee::open(cvc::media_frame &f) {
  impl &m = *_impl;
  std::lock_guard<std::mutex> lk(m.mu);
  if (m.stopped)
    return false;
  const auto it = m.peers.find(f.origin_node_id);
  if (it == m.peers.end() || !it->second.verified)
    return false; // nothing from a member this member has not verified
  impl::peer &p = it->second;
  std::uint64_t kid = 0, ctr = 0;
  std::size_t hb = 0;
  const std::string_view payload(reinterpret_cast<const char *>(f.payload.data()),
                                 f.payload.size());
  if (f.layer > kCallLayerMax || !call_sframe_parse(payload, kid, ctr, hb)) {
    ++p.failed;
    return false;
  }
  impl::receiving *r = nullptr;
  for (impl::receiving &k : p.keys)
    if (k.kid == kid)
      r = &k;
  if (!r) {
    ++p.nokey;
    return false;
  }
  if (!r->window.fresh(ctr) || !call_frame_open(r->fk, m.opt.call, f)) {
    ++p.failed;
    return false;
  }
  r->window.accept(ctr); // only once it authenticated
  if (r->first_frame_s < 0.0)
    r->first_frame_s = steady_s();
  ++p.ok;
  return true;
}

void call_e2ee::stop() {
  impl &m = *_impl;
  std::lock_guard<std::mutex> lk(m.mu);
  if (m.stopped)
    return;
  m.stopped = true;
#ifdef CVC_HAVE_SODIUM
  sodium_memzero(m.eph_sk, sizeof m.eph_sk);
#endif
  for (auto &[pid, p] : m.peers) {
    wipe(p.rx);
    wipe(p.tx);
    p.keys.clear(); // their frame keys wipe as they go
  }
  if (m.current)
    wipe(m.current->key);
  if (m.pending)
    wipe(m.pending->key);
  m.current.reset();
  m.pending.reset();
}

std::int64_t call_e2ee::sending_kid() const {
  std::lock_guard<std::mutex> lk(_impl->mu);
  return _impl->current ? static_cast<std::int64_t>(_impl->current->kid) : -1;
}

} // namespace conference
} // namespace ariadne
} // namespace cvc

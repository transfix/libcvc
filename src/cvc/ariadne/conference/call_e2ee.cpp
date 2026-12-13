/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// A call link's end-to-end encrypted media: see inc/cvc/ariadne/conference/call_e2ee.h.

#include <algorithm>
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
constexpr double kOldKeyUsedS = 2.0; // a peer's older key opens this long after a newer one's first
constexpr double kOldKeyTakenS = 3.0; // ... and this long after a newer one is taken, used or not
constexpr double kLeftGraceS = 2.0;   // a member that left is opened this long after, then not
constexpr double kRecheckS = 1.0;     // a member that did not verify is checked again this often
constexpr double kShowS = 1.0;        // the counters and members are shown this often
constexpr std::size_t kKeysMax = 8;   // a peer's keys held at most (the newest, and the last used)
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

  // A key this member sends under. Its raw bytes go once it is wrapped and its frame key made.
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
    std::map<std::string, call_replay_window> windows; // one per stream (it is in the AD)
    double taken_s = 0.0;                              // when it was unwrapped
    double first_frame_s = -1.0; // when its first frame opened
  };
  struct peer {
    bool present = false, verified = false;
    std::string token, hello, device_key; // the inputs last checked (a change is checked again)
    double checked_s = -1e300;            // when they were last checked
    std::string why;                      // why they did not verify
    cn::call_claims claims;
    std::string rx, tx;          // the pair's crypto_kx keys: tx seals to it, rx opens from it
    std::string eph;             // its current ephemeral key: an epoch
    std::set<std::string> ephs;  // every ephemeral key it used in this call: none comes back
    std::int64_t max_kid = -1;   // the highest kid taken in this epoch: an older never is again
    std::vector<receiving> keys; // its keys this epoch, oldest first
    std::int64_t last_used = -1; // the kid that last opened a frame: never the one evicted
    std::string wrap_seen;       // its call.keys.<this pid> as last read
    double left_s = -1.0;        // when it left (-1: present, or never verified)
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
  double now = 0.0;       // step()'s clock, as last read: open() keeps time by it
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
    wipe(k.key); // wrapped for every member and its frame key made: nothing needs it now
    return k;
  }

  // P can no longer be used: its keys and pair keys go. Under mu.
  static void forget(peer &p) {
    p.verified = false;
    p.keys.clear(); // their frame keys wipe as they go
    p.last_used = -1;
    wipe(p.rx);
    wipe(p.tx);
  }

  // PID's token, device key and hello: why it is not usable, or "" with EPH its ephemeral key and
  // P's claims and pair keys made for it. Under mu.
  std::string verify(const std::string &pid, peer &p, const std::string &token,
                     const std::string &device_key, const std::string &hello_bytes,
                     std::string &eph) {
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
    const std::string dk = hello_bytes.substr(1, 32), sig = hello_bytes.substr(65, 64);
    eph = hello_bytes.substr(33, 32);
    if (dk != device_key)
      return "its hello is another device key's";
    if (!cvc::verify_device_proof(
            device_key, call_hello_message(opt.call, pid, call_token_digest(token), dk, eph), sig))
      return "its hello is not signed by its device key, for its token";
    // An epoch replaced is never taken back: what it sealed, and its keys, would open again.
    if (eph != p.eph && p.ephs.count(eph))
      return "its hello goes back to an ephemeral key it replaced";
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

  // A peer's older keys go once a newer one has been taken a while, or has opened a while; a
  // peer's keys never exceed kKeysMax, the one that last opened a frame kept. Under mu.
  void expire(peer &p) {
    for (std::size_t i = 0; i + 1 < p.keys.size();) {
      bool newer_settled = false;
      for (std::size_t j = i + 1; j < p.keys.size(); ++j) {
        const receiving &n = p.keys[j];
        if (now - n.taken_s >= kOldKeyTakenS ||
            (n.first_frame_s >= 0.0 && now - n.first_frame_s >= kOldKeyUsedS))
          newer_settled = true;
      }
      if (newer_settled)
        p.keys.erase(p.keys.begin() + static_cast<std::ptrdiff_t>(i));
      else
        ++i;
    }
    while (p.keys.size() > kKeysMax) {
      auto victim = p.keys.begin();
      if (static_cast<std::int64_t>(victim->kid) == p.last_used)
        ++victim;
      p.keys.erase(victim);
    }
  }

  // PID has gone: its state under the link goes too. Under mu.
  void unshow(const std::string &pid) {
    if (cvc::state *m = app->root().findDescendant(join(opt.base, {"call", "members"})))
      m->removeChild(pid);
    if (cvc::state *m = app->root().findDescendant(join(opt.base, {"media", pid})))
      m->removeChild("e2ee");
  }

  // Who is verified and present, each step (changed-only); the frame counters each kShowS.
  void show() {
    bool any = false;
    for (const auto &[pid, p] : peers) {
      if (!p.present)
        continue;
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
    if (now < next_show)
      return;
    next_show = now + kShowS;
    for (const auto &[pid, p] : peers) {
      if (!p.present)
        continue;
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
  if (audience.empty()) {
    why = "this member's call token names no audience";
    return nullptr;
  }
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
  const std::string sig = m.opt.signer->sign(
      call_hello_message(m.opt.call, m.opt.pid, call_token_digest(m.opt.token), dk, eph));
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
  m.now = now_s;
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
      const bool changed = token != p.token || hello != p.hello || device_key != p.device_key;
      // Checked when what it shows changes, and a member that did not verify at most each
      // kRecheckS (its token's exp bound moves with the time).
      if (present && (changed || (!p.verified && now_s - p.checked_s >= kRecheckS))) {
        const bool was = p.verified;
        std::string eph;
        p.why = m.verify(pid, p, token, device_key, hello, eph);
        p.token = token;
        p.hello = hello;
        p.device_key = device_key;
        p.checked_s = now_s;
        if (p.why.empty()) {
          p.verified = true;
          if (eph != p.eph) { // a new epoch: its next connection, or its first
            p.eph = eph;
            p.ephs.insert(eph);
            p.keys.clear();
            p.last_used = -1;
            p.max_kid = -1;
            p.wrap_seen.clear();
            joined = true;
          } else if (!was) {
            joined = true;
          }
        } else {
          impl::forget(p);
          if (was)
            left = true;
        }
      }
      if (present && !p.present && p.verified && !joined)
        joined = true; // back, with the hello it had: it holds none of the keys made meanwhile
      if (p.present && !present && p.verified) {
        left = true;
        p.left_s = now_s;
        m.unshow(pid);
      }
      if (present)
        p.left_s = -1.0;
      p.present = present;
    }
  for (auto it = m.peers.begin(); it != m.peers.end();)
    if (!seen.count(it->first)) { // its subtree was removed
      if (it->second.verified && it->second.present)
        left = true;
      impl::forget(it->second);
      m.unshow(it->first);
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
    if (!p.present && p.left_s >= 0.0 && now_s - p.left_s >= kLeftGraceS) {
      p.keys.clear(); // gone past its grace: nothing of its opens
      p.last_used = -1;
    }
    if (!p.present || !p.verified) {
      continue;
    }
    const std::string wrap = unb64(value_at(app, m.of(pid, {"call", "keys", m.opt.pid})));
    if (!wrap.empty() && wrap != p.wrap_seen) {
      p.wrap_seen = wrap;
      std::uint32_t kid = 0;
      std::string key;
      // Only a newer kid than any taken in this epoch: an older wrap shown again (by the relay)
      // would bring back a key, and a fresh window for what was sealed under it.
      if (call_unwrap_key(p.rx, wrap, m.opt.call, pid, m.opt.pid, kid, key) &&
          static_cast<std::int64_t>(kid) > p.max_kid) {
        p.max_kid = kid;
        impl::receiving r;
        r.kid = kid;
        r.fk = call_frame_key(key);
        r.taken_s = now_s;
        p.keys.push_back(std::move(r));
        set_changed(app, m.own({"call", "acks", pid}), std::to_string(kid));
      }
      wipe(key);
    }
    m.expire(p);
  }
  m.show();
}

bool call_e2ee::seal(cvc::media_frame &f) {
  impl &m = *_impl;
  std::lock_guard<std::mutex> lk(m.mu);
  if (m.stopped || !m.current || f.layer > kCallLayerMax)
    return false;                     // (a layer refused uses no counter)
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
  if (!p.present && (p.left_s < 0.0 || m.now - p.left_s >= kLeftGraceS))
    return false; // a member that left: only what was in flight as it went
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
  call_replay_window &window = r->windows[f.stream_id];
  if (!window.fresh(ctr) || !call_frame_open(r->fk, m.opt.call, f)) {
    ++p.failed;
    return false;
  }
  window.accept(ctr); // only once it authenticated
  if (r->first_frame_s < 0.0)
    r->first_frame_s = m.now;
  p.last_used = r->kid;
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
  for (auto &[pid, p] : m.peers)
    impl::forget(p);
  m.current.reset(); // their frame keys wipe as they go (the raw keys went in make_key)
  m.pending.reset();
}

std::size_t call_e2ee::raw_sender_key_bytes() const {
  std::lock_guard<std::mutex> lk(_impl->mu);
  std::size_t n = 0;
  if (_impl->current)
    n += _impl->current->key.size();
  if (_impl->pending)
    n += _impl->pending->key.size();
  return n;
}

void call_e2ee::set_counter_for_test(std::uint64_t ctr) {
  std::lock_guard<std::mutex> lk(_impl->mu);
  if (_impl->current)
    _impl->current->ctr = ctr;
}

std::int64_t call_e2ee::sending_kid() const {
  std::lock_guard<std::mutex> lk(_impl->mu);
  return _impl->current ? static_cast<std::int64_t>(_impl->current->kid) : -1;
}

} // namespace conference
} // namespace ariadne
} // namespace cvc

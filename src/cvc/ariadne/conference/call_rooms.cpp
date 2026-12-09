/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cvc/ariadne/conference/call_rooms.h>
#include <cvc/ariadne/conference/room_intrinsics.h> // room_participant_path, room_remove
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_link_stats.h>
#include <utility>

namespace cvc {
namespace ariadne {
namespace conference {

namespace {

namespace se = cvc::state_exec;

// The jtis kept at once: each lives at most kCallTokenLifeMaxS and a skew, and only a token with a
// good signature gets one, so this is TX.WTF's issuing rate, not an attacker's.
constexpr std::size_t kJtisMax = 1u << 16;

std::string at(const std::string &base, const char *a, const char *b = nullptr) {
  std::string p = base + cvc::state::SEPARATOR + a;
  if (b)
    p += cvc::state::SEPARATOR + std::string(b);
  return p;
}

// PATH's value, written (and so replicated) when it changes.
void put(cvc::app &app, const std::string &path, const std::string &value) {
  cvc::state *n = app.root().findDescendant(path);
  if (n && n->value() == value)
    return;
  cvc::state &w = app.root()(path);
  w.touch(); // attach the distributed observer before the value write
  w.value(value);
}

// The log line's name for a member: its call and its sub.
std::string who_of(const std::string &call, const std::string &sub) {
  return "call " + (call.empty() ? std::string("?") : call) + ": " +
         (sub.empty() ? std::string("?") : sub);
}

// A pid the room tree takes as one segment of a path: an identifier (state names trim and skip
// segments, so "a1." or " a1" would land on a1's keys), not a bridged user's ('_' first), and at
// most 64 bytes.
bool valid_member_pid(const std::string &pid) {
  return pid.size() <= 64 && cvc::state::isValidStateName(pid) && pid[0] != '_';
}

} // namespace

call_rooms::call_rooms(options o) : _opt(std::move(o)) {
  _opt.max_members = std::clamp<std::size_t>(_opt.max_members, 1, kMembersMax);
}

double call_rooms::steady() const {
  if (_opt.steady_now)
    return _opt.steady_now();
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::int64_t call_rooms::unix_now() const {
  if (_opt.unix_now)
    return _opt.unix_now();
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

void call_rooms::say(const std::string &line) const {
  if (_opt.log)
    _opt.log(line);
}

std::size_t call_rooms::present_count(const room_rec &r) {
  return static_cast<std::size_t>(std::count_if(r.members.begin(), r.members.end(),
                                                [](const auto &kv) { return kv.second.present; }));
}

void call_rooms::set_keys(cvc::net::call_key_set keys) {
  std::lock_guard<std::mutex> lk(_mu);
  _keys = std::move(keys);
}

std::size_t call_rooms::key_count() const {
  std::lock_guard<std::mutex> lk(_mu);
  return _keys.keys.size();
}

std::shared_ptr<const state_call_member> call_rooms::check(const std::string &jwt,
                                                           const std::string &transport,
                                                           const std::string &peer,
                                                           std::string &reason) {
  cvc::net::call_key_set keys;
  {
    std::lock_guard<std::mutex> lk(_mu);
    keys = _keys;
  }
  const std::int64_t now = unix_now();
  const cvc::net::call_token_check c =
      cvc::net::check_call_token(jwt, keys, _opt.issuer, _opt.audience, now);
  const auto refuse = [&](cvc::net::call_token_status status, const std::string &why) {
    reason = cvc::net::call_token_status_name(status);
    {
      std::lock_guard<std::mutex> lk(_mu);
      ++(status == cvc::net::call_token_status::expired ? _stats.expired : _stats.refused);
    }
    // Before its signature verified, what it says is anyone's: marked so.
    say(who_of(c.claims.call, c.claims.sub) + (c.verified ? "" : " (unverified)") + " refused (" +
        reason + ") over " + transport + (peer.empty() ? std::string() : " from " + peer) + ": " +
        why);
    return std::shared_ptr<const state_call_member>();
  };
  if (c.status != cvc::net::call_token_status::ok)
    return refuse(c.status, keys.keys.empty() ? "no call keys are loaded" : c.why);
  {
    std::lock_guard<std::mutex> lk(_mu);
    for (auto it = _jtis.begin(); it != _jtis.end();)
      it = it->second < now ? _jtis.erase(it) : std::next(it);
    if (_jtis.count(c.claims.jti)) {
      ++_stats.refused;
      reason = "refused";
    } else if (_jtis.size() >= kJtisMax) {
      ++_stats.refused;
      reason = "refused";
    } else {
      _jtis.emplace(c.claims.jti, c.claims.exp + cvc::net::kCallTokenSkewS);
      reason.clear();
    }
  }
  if (!reason.empty()) {
    say(who_of(c.claims.call, c.claims.sub) + " refused (refused) over " + transport +
        (peer.empty() ? std::string() : " from " + peer) + ": its jti was used, or too many are");
    return nullptr;
  }
  auto m = std::make_shared<state_call_member>();
  m->call = c.claims.call;
  m->room = kCallRoomPrefix + c.claims.call;
  m->sub = c.claims.sub;
  m->name = c.claims.name;
  m->guest = c.claims.guest;
  m->video = c.claims.media == "video";
  m->max = c.claims.max;
  m->device_key = c.claims.dk;
  m->token = jwt;
  m->principal = "call:" + c.claims.call + "/" + c.claims.sub;
  return m;
}

bool call_rooms::join(const state_call_member &m, const std::string &pid, const void *who,
                      std::string &reason) {
  std::string line;
  bool ok = false;
  {
    std::lock_guard<std::mutex> lk(_mu);
    const std::size_t cap =
        std::min<std::size_t>(static_cast<std::size_t>(std::max(m.max, 1)), _opt.max_members);
    auto it = _rooms.find(m.room);
    const bool made = it == _rooms.end();
    if (!valid_member_pid(pid)) {
      reason = "refused";
      line = who_of(m.call, m.sub) +
             " refused (refused): its Hello's pid is not an identifier of at "
             "most 64 bytes";
    } else if (made && _rooms.size() >= _opt.rooms_max) {
      reason = "full";
      line = who_of(m.call, m.sub) + " refused (full) as " + pid + ": the relay has " +
             std::to_string(_rooms.size()) + " call rooms (--call-rooms-max)";
    } else {
      room_rec scratch;
      room_rec &r = made ? scratch : it->second;
      const auto mem = r.members.find(pid);
      // The same member back on its pid, whose silent connection the inbound gate let this one
      // take over (it binds a pid with the member's call and sub): it replaces that one.
      const bool replaces = mem != r.members.end() && mem->second.present && mem->second.who != who;
      if (mem != r.members.end() && mem->second.m->sub != m.sub) {
        // Another member's pid, present or within its grace: what it wrote (its hello, its keys)
        // is still in the tree, and must never pass for this member's.
        reason = "refused";
        line = who_of(m.call, m.sub) + " refused (refused) as " + pid +
               ": the pid is another member's in this call";
      } else if (!replaces && present_count(r) >= cap) {
        reason = "full";
        line = who_of(m.call, m.sub) + " refused (full) as " + pid + ": the call has " +
               std::to_string(present_count(r)) + " members";
      } else {
        if (made) {
          scratch.call = m.call;
          scratch.made_s = steady();
          it = _rooms.emplace(m.room, std::move(scratch)).first;
          ++_stats.rooms_made;
        }
        room_rec &room = it->second;
        member_rec &rec = room.members[pid];
        rec.m = std::make_shared<state_call_member>(m);
        rec.who = who;
        rec.present = true;
        rec.left_s = -1.0;
        room.empty_s = -1.0;
        _room_of[pid] = m.room;
        _events.push_back({true, m.room, pid, rec.m});
        ++_stats.admitted;
        ok = true;
        line = who_of(m.call, m.sub) + " joined as " + pid + (m.guest ? " (a guest)" : "") + ": " +
               std::to_string(present_count(room)) + " of " + std::to_string(cap) +
               (made ? ", the room made" : "");
      }
    }
  }
  say(line);
  return ok;
}

void call_rooms::leave(const state_call_member &m, const std::string &pid, const void *who) {
  std::string line;
  {
    std::lock_guard<std::mutex> lk(_mu);
    const auto it = _rooms.find(m.room);
    if (it == _rooms.end())
      return;
    room_rec &r = it->second;
    const auto mem = r.members.find(pid);
    // A connection the member's next one took over from is not the member leaving.
    if (mem == r.members.end() || !mem->second.present || mem->second.who != who)
      return;
    member_rec &rec = mem->second;
    rec.present = false;
    rec.who = nullptr;
    rec.left_s = steady();
    r.gone_in += rec.bytes_in;
    r.gone_out += rec.bytes_out;
    rec.bytes_in = rec.bytes_out = 0;
    _room_of.erase(pid);
    _events.push_back({false, m.room, pid, rec.m});
    const std::size_t left = present_count(r);
    if (left == 0)
      r.empty_s = rec.left_s;
    line = who_of(m.call, m.sub) + " (" + pid + ") left: " + std::to_string(left) +
           (left == 1 ? " member" : " members") + " present";
  }
  say(line);
}

void call_rooms::refused(const state_call_member &m, const std::string &pid,
                         const std::string &reason, const std::string &why) {
  {
    std::lock_guard<std::mutex> lk(_mu);
    ++(reason == "full" ? _stats.full : _stats.refused);
  }
  if (!why.empty())
    say(who_of(m.call, m.sub) + " refused (" + reason + ")" +
        (valid_member_pid(pid) ? " as " + pid : std::string()) + ": " + why);
}

void call_rooms::step(cvc::app &app) {
  std::vector<event> events;
  std::vector<std::pair<std::string, std::string>> removed; // room, pid
  std::vector<std::string> dropped;
  {
    std::lock_guard<std::mutex> lk(_mu);
    events.swap(_events);
    const double now = steady();
    for (auto it = _rooms.begin(); it != _rooms.end();) {
      room_rec &r = it->second;
      for (auto m = r.members.begin(); m != r.members.end();) {
        if (!m->second.present && now - m->second.left_s >= _opt.grace_s) {
          removed.emplace_back(it->first, m->first);
          m = r.members.erase(m);
        } else {
          ++m;
        }
      }
      if (r.empty_s >= 0.0 && present_count(r) == 0 && now - r.empty_s >= _opt.grace_s) {
        dropped.push_back(it->first);
        ++_stats.rooms_dropped;
        it = _rooms.erase(it);
      } else {
        ++it;
      }
    }
  }
  for (const event &e : events) {
    const std::string base = room_participant_path(e.room, e.pid);
    if (e.join) {
      put(app, at(base, "call", "sub"), e.m->sub);
      put(app, at(base, "call", "guest"), e.m->guest ? "1" : "0");
      put(app, at(base, "profile", "name"), e.m->name);
      put(app, at(base, "call", "token"), e.m->token);
      put(app, at(base, "presence", "joined"), "1");
    } else if (app.root().findDescendant(base)) {
      put(app, at(base, "presence", "joined"), "0");
    }
  }
  for (const auto &[room, pid] : removed)
    if (std::find(dropped.begin(), dropped.end(), room) == dropped.end())
      room_remove(app, room, pid);
  for (const std::string &room : dropped) {
    if (cvc::state *rooms = app.root().findDescendant("conf.rooms"))
      rooms->removeChild(room);
    char grace[32];
    std::snprintf(grace, sizeof grace, "%g", _opt.grace_s);
    say("call room " + room + " dropped: empty for " + grace + " s");
  }
}

std::string call_rooms::room_of(const std::string &pid) const {
  std::lock_guard<std::mutex> lk(_mu);
  const auto it = _room_of.find(pid);
  return it == _room_of.end() ? std::string() : it->second;
}

bool call_rooms::in_room(const std::string &room, const std::string &pid) const {
  std::lock_guard<std::mutex> lk(_mu);
  const auto it = _room_of.find(pid);
  return it != _room_of.end() && it->second == room;
}

bool call_rooms::admit_stream(const cvc::relay_stream_request &r, const std::string &main_room,
                              cvc::relay_stream_code &code, std::string &why) const {
  std::lock_guard<std::mutex> lk(_mu);
  const auto room_of = [this](const std::string &pid) {
    const auto it = _room_of.find(pid);
    return it == _room_of.end() ? std::string() : it->second;
  };
  if (r.room == main_room && room_of(r.from_pid).empty())
    return false;
  if (room_of(r.from_pid) == r.room && room_of(r.to_pid) == r.room) {
    code = cvc::relay_stream_code::none;
    why.clear();
  } else {
    code = cvc::relay_stream_code::refused;
    why = "both ends must be in the call's room";
  }
  return true;
}

std::map<std::string, std::set<std::string>> call_rooms::present() const {
  std::lock_guard<std::mutex> lk(_mu);
  std::map<std::string, std::set<std::string>> out;
  for (const auto &[room, r] : _rooms)
    for (const auto &[pid, m] : r.members)
      if (m.present)
        out[room].insert(pid);
  return out;
}

void call_rooms::note_links(const std::vector<cvc::state_link_report> &links) {
  std::lock_guard<std::mutex> lk(_mu);
  for (const cvc::state_link_report &l : links) {
    if (!l.call || !l.holds_id)
      continue;
    const auto it = _rooms.find(l.call->room);
    if (it == _rooms.end())
      continue;
    const auto mem = it->second.members.find(l.remote_node_id);
    if (mem == it->second.members.end() || !mem->second.present)
      continue;
    mem->second.bytes_in = l.stats.bytes_in;
    mem->second.bytes_out = l.stats.bytes_out;
  }
}

se::value_t call_rooms::list_value() const {
  std::lock_guard<std::mutex> lk(_mu);
  const double now = steady();
  std::vector<se::value_t> rooms;
  for (const auto &[room, r] : _rooms) {
    std::vector<se::value_t> present;
    std::uint64_t in = r.gone_in, out = r.gone_out;
    for (const auto &[pid, m] : r.members) {
      if (!m.present)
        continue;
      in += m.bytes_in;
      out += m.bytes_out;
      present.push_back(se::make_dict({{"pid", se::value_t(pid)},
                                       {"sub", se::value_t(m.m->sub)},
                                       {"name", se::value_t(m.m->name)},
                                       {"guest", se::value_t(m.m->guest)}}));
    }
    rooms.push_back(
        se::make_dict({{"id", se::value_t(r.call)},
                       {"room", se::value_t(room)},
                       {"members", se::value_t(static_cast<std::int64_t>(present.size()))},
                       {"present", se::make_list(std::move(present))},
                       {"age_s", se::value_t(now - r.made_s)},
                       {"bytes_in", se::value_t(static_cast<std::int64_t>(in))},
                       {"bytes_out", se::value_t(static_cast<std::int64_t>(out))}}));
  }
  return se::make_list(std::move(rooms));
}

call_rooms::stats call_rooms::totals() const {
  std::lock_guard<std::mutex> lk(_mu);
  stats s = _stats;
  s.rooms = _rooms.size();
  s.members = _room_of.size();
  return s;
}

} // namespace conference
} // namespace ariadne
} // namespace cvc

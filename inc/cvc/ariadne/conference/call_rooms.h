/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_ARIADNE_CONFERENCE_CALL_ROOMS_H__
#define __CVC_ARIADNE_CONFERENCE_CALL_ROOMS_H__

#include <cstddef>
#include <cstdint>
#include <cvc/net/call_token.h>
#include <cvc/state/relay_streams.h> // relay_stream_request: a stream's admission
#include <cvc/state/state_call_gate.h>
#include <cvc/state/state_exec/types.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace cvc {
class app;
struct state_link_report;
} // namespace cvc

namespace cvc {
namespace ariadne {
namespace conference {

// ----------------
// call_rooms
// ----------------
// A relay's call rooms (docs/roadmap/ARIADNE_CALLS.md §2, CR1): the call gate its transports ask
// (state_call_gate.h), and the rooms it keeps in the tree. TX.WTF signs a call token for each
// member of a call (cvc/net/call_token.h); its holder is admitted into the room call-<call>, beside
// the relay's main room, and into no other.
//   - check(): the token, with the keys (set_keys) and the relay's issuer and audience, then its
//     jti, which is kept until its exp so the token is used once.
//   - join(): the member's room takes it while it has fewer than min(the token's max,
//     max_members) members. A room is made at its first member's join, while there are fewer than
//     rooms_max rooms.
//   - leave(): the member is gone; it is removed from the tree grace_s later unless it is back,
//     and a room with nobody present is dropped grace_s after its last member left
//     (conf.rooms.call-<call> removed), unless someone comes back.
// Each joined member's participant subtree, conf.rooms.call-<call>.participants.<pid>, holds what
// the relay writes there (step()), all relay-owned (room_write_gate): call.sub, call.guest and
// profile.name from the token, call.token (the token itself, which every member can check, and
// which holds no secret: using it takes dk's private key) and presence.joined, "1" while it is
// connected; the relay's net step writes net.relay and the device tag (room_net.h).
//
// Refusals and the rooms made and dropped go to options::log, naming the call, the member's sub
// and why; never the token.
//
// Threading: check(), join(), leave(), room_of(), in_room() and present() are called on the
// transports' threads and the write gate's; step(), note_links(), list_value() and totals() on
// the relay's room loop. One mutex guards it all.
class call_rooms final : public cvc::state_call_gate {
public:
  static constexpr std::size_t kMembersMax = 8;

  struct options {
    std::string issuer;          // --call-issuer: the one iss taken
    std::string audience;        // --call-audience: the one aud taken
    std::size_t max_members = 8; // --call-max-members: at most kMembersMax
    std::size_t rooms_max = 64;  // --call-rooms-max
    double grace_s = 30.0;       // --call-grace-s
    double kbps_max = 1500.0;    // --call-kbps-max: a member's media in, kbit/s (0: no limit)
    // Unix seconds now (the token's times) and a steady clock's seconds (the graces): a test's
    // clocks; null: the system's.
    std::function<std::int64_t()> unix_now;
    std::function<double()> steady_now;
    // A line for the relay's log; null: none.
    std::function<void(const std::string &)> log;
  };

  explicit call_rooms(options o);

  // The call keys (--call-keys), swapped in whole: checks from now on use them.
  void set_keys(cvc::net::call_key_set keys);
  std::size_t key_count() const;

  // state_call_gate.
  std::shared_ptr<const state_call_member> check(const std::string &jwt,
                                                 const std::string &transport,
                                                 const std::string &peer,
                                                 std::string &reason) override;
  bool join(const state_call_member &m, const std::string &pid, const void *who,
            std::string &reason) override;
  void leave(const state_call_member &m, const std::string &pid, const void *who) override;
  void refused(const state_call_member &m, const std::string &pid, const std::string &reason,
               const std::string &why) override;
  double kbps_max() const override { return _opt.kbps_max; }

  // The relay's room loop, each room step: write each join and leave the transports reported
  // since the last step into APP's tree, remove the members gone grace_s, and drop the rooms empty
  // for grace_s.
  void step(cvc::app &app);

  // PID's call room ("call-<call>") while it is a present member of one; "" otherwise.
  std::string room_of(const std::string &pid) const;
  // Whether PID is a present member of ROOM.
  bool in_room(const std::string &room, const std::string &pid) const;
  // Each live room's present members.
  std::map<std::string, std::set<std::string>> present() const;
  // A stream open (X8, relay_streams::set_admit) that is the call rooms' to judge: one naming a
  // room other than MAIN_ROOM, or from a call member. True, with CODE (none: admitted) and WHY,
  // when it is: both its ends must be present members of the room it names. False for the main
  // room's admission to judge.
  bool admit_stream(const cvc::relay_stream_request &r, const std::string &main_room,
                    cvc::relay_stream_code &code, std::string &why) const;
  // Each call link's traffic (state_link_report::call, its stats), for its room's bytes.
  void note_links(const std::vector<cvc::state_link_report> &links);

  // server.calls: the live rooms, a list of {id, room, members, present, age_s, bytes_in,
  // bytes_out}, `present` a list of {pid, sub, name, guest}.
  cvc::state_exec::value_t list_value() const;

  struct stats {
    std::uint64_t admitted = 0, refused = 0, expired = 0, full = 0;
    std::uint64_t rooms_made = 0, rooms_dropped = 0;
    std::size_t rooms = 0, members = 0;
  };
  stats totals() const;

private:
  struct member_rec {
    std::shared_ptr<const state_call_member> m;
    const void *who = nullptr;
    bool present = false;
    double left_s = -1.0;                      // when it left; -1 while present
    std::uint64_t bytes_in = 0, bytes_out = 0; // its link's, as last seen
  };
  struct room_rec {
    std::string call;
    double made_s = 0.0;
    double empty_s = -1.0; // when its last member left; -1 while someone is present
    std::map<std::string, member_rec> members; // by pid
    std::uint64_t gone_in = 0, gone_out = 0;   // bytes of the links that have left
  };
  struct event {
    bool join = false;
    std::string room, pid;
    std::shared_ptr<const state_call_member> m;
  };

  double steady() const;
  std::int64_t unix_now() const;
  void say(const std::string &line) const;
  static std::size_t present_count(const room_rec &r);

  options _opt;
  mutable std::mutex _mu;
  cvc::net::call_key_set _keys;
  std::map<std::string, std::int64_t> _jtis;   // jti -> until (its exp and the skew)
  std::map<std::string, room_rec> _rooms;      // by room
  std::map<std::string, std::string> _room_of; // present member's pid -> its room
  std::vector<event> _events;
  stats _stats;
};

} // namespace conference
} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_CONFERENCE_CALL_ROOMS_H__

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.
*/

#ifndef __CVC_ARIADNE_CONFERENCE_ROOM_NET_H__
#define __CVC_ARIADNE_CONFERENCE_ROOM_NET_H__

#include <cvc/state/state_link_stats.h> // state_link_report
#include <set>
#include <string>
#include <vector>

namespace cvc {
class app;

namespace ariadne {
namespace conference {

// ----------------
// Network quality in the shared room tree
// ----------------
// What each end measures about its links (state_transport::link_reports: the Ping/Pong round trip
// and traffic both ways), published as scalar leaves beside the rest of the room so every
// participant can see everyone's connection quality:
//
//   conf.rooms.<room>.participants.<pid>.net.{rtt_ms, in_kbps, out_kbps}
//       the participant's OWN measurement of its link to the relay -- written by that client (like
//       its .intent), shown next to its name in everyone's roster
//   conf.rooms.<room>.participants.<pid>.net.relay.{rtt_ms, in_kbps, out_kbps}
//       the RELAY's measurement of its link to that participant (in = what the relay receives from
//       it) -- written by the relay, like .pose
//   conf.rooms.<room>.server.net.{in_kbps, out_kbps, links}
//       the relay's totals over all of its links
//
// Values are kilobits/second and milliseconds; negative = not measured yet.
//
// A reading is published only when it has moved off the one in the tree by a tenth of it, or by
// 2 kb/s or 5 ms if that is more (or between measured and not): a steady or idle link writes
// nothing. A published reading has two significant figures, never finer than a tenth ("1200",
// "48", "0.4"), and each change journals ONE mutation (no touch that first re-sends the old
// value). links is written when it changes.
//
// The writers publish rates measured over net_publish_period_s. A meter's own write, and the
// relay's re-broadcast of it, is a few kilobits in one window: over a second that alone would move
// the next reading past its band and back, a write every few seconds on an idle link.
constexpr double net_publish_period_s = 5.0;

struct net_sample {
  double rtt_ms = -1.0;
  double in_kbps = -1.0;
  double out_kbps = -1.0;
};

// A participant's own measurement (client side). FORCE re-sends readings inside the band as they
// stand (one touch each), for a client back on a relay that may have lost them (a reconnect).
void write_participant_net(cvc::app &app, const std::string &room, const std::string &pid,
                           const net_sample &s, bool force = false);
bool read_participant_net(cvc::app &app, const std::string &room, const std::string &pid,
                          net_sample &out);

// The relay's measurement of its link to a participant (server side).
void write_relay_net(cvc::app &app, const std::string &room, const std::string &pid,
                     const net_sample &s);
bool read_relay_net(cvc::app &app, const std::string &room, const std::string &pid,
                    net_sample &out);

// The relay's totals.
struct server_net {
  double in_kbps = 0.0;
  double out_kbps = 0.0;
  int links = 0;
};
void write_server_net(cvc::app &app, const std::string &room, const server_net &s);
bool read_server_net(cvc::app &app, const std::string &room, server_net &out);

// Compact display text for a roster cell: "42 ms" / "--"; "850k" / "1.2M" / "--" (bits/s).
std::string format_rtt(double rtt_ms);
std::string format_rate(double kbps);

// ----------------
// Voice activity in the shared room tree
// ----------------
//   conf.rooms.<room>.participants.<pid>.voice.talking   "1" / "0"
//       whether the participant is talking, as its OWN client measures its mic -- written by that
//       client (like its .net), so a peer whose audio the relay does not send it (out of range in
//       the room) can still light that participant's name. Absent = not talking.
//
// The write is changed-only and journals ONE mutation per change: a repeated value writes nothing,
// and a changed one sets the value without the touch() that would first re-send the old one.
// FORCE is for a writer that tracks its own flips (arigl): the tree may already hold TALKING
// without the relay having it -- a periodic re-broadcast can echo a stale copy of the client's own
// leaf back -- so a forced write of an unchanged value re-sends it (one touch) instead of nothing.
void write_participant_voice(cvc::app &app, const std::string &room, const std::string &pid,
                             bool talking, bool force = false);
// False (TALKING untouched) when the leaf was never written.
bool read_participant_voice(cvc::app &app, const std::string &room, const std::string &pid,
                            bool &talking);

// ----------------
// Video state in the shared room tree
// ----------------
//   conf.rooms.<room>.participants.<pid>.video.off   "1" / "0"
//       whether the participant's camera is off (muted) -- written by that client, changed-only,
//       like voice.talking. A client sends no camera frames while it is off, so a viewer shows
//       "camera off" from this leaf instead of freezing on the last frame it got. Absent = on.
//   conf.rooms.<room>.participants.<pid>.net.relay.video   "full" / "half" / ... (video_rung_name)
//       the size the relay sends that participant every camera at (media_rung_shaper), adapted
//       to its link -- written by the relay (net.relay is the relay's), changed-only.
void write_participant_video_off(cvc::app &app, const std::string &room, const std::string &pid,
                                 bool off, bool force = false);
// False (OFF untouched) when the leaf was never written.
bool read_participant_video_off(cvc::app &app, const std::string &room, const std::string &pid,
                                bool &off);
void write_relay_video_rung(cvc::app &app, const std::string &room, const std::string &pid,
                            const std::string &rung);
// "" when never written.
std::string read_relay_video_rung(cvc::app &app, const std::string &room, const std::string &pid);

// conf.rooms.<room>.participants.<pid>.device -- the participant's device in this room, a
// default identity before usernames (§5f): room_device_tag of the device id its link's Hello
// carried. RELAY-written (room_write_gate refuses a client's write), changed-only, and from the
// link that holds the pid only, once that link proved the device's key (state_device_key.h): a tag
// is a device the relay has checked, not a claimed id. The same device shows the same tag in one
// room across sessions, while the raw id never leaves the relay and a tag in one room says nothing
// about another.
std::string room_device_tag(const std::string &room, const std::string &device_id);
// TAG "" clears the participant's tag.
void write_participant_device(cvc::app &app, const std::string &room, const std::string &pid,
                              const std::string &tag);
// "" when never written.
std::string read_participant_device(cvc::app &app, const std::string &room, const std::string &pid);
// conf.rooms.<room>.participants.<pid>.device.key -- the device key that participant's link proved
// (32 raw Ed25519 bytes, written in base64), RELAY-written beside its tag and under the same rule
// (room_write_gate refuses a client's write). A stream's ends check each other's end-to-end
// handshake against it (RELAY_STREAMS.md §2.2, X9). KEY "" (or not 32 bytes) clears it.
constexpr std::size_t kDeviceKeyBytes = 32;
void write_participant_device_key(cvc::app &app, const std::string &room, const std::string &pid,
                                  const std::string &key);
// The 32 raw bytes, or "" when none is published (or what is there is not a key).
std::string read_participant_device_key(cvc::app &app, const std::string &room,
                                        const std::string &pid);
// A relay's device tags and keys from its LINKS (state_transport::link_reports): each PRESENT
// participant's, written from an accepted link that holds its pid at the inbound gate, carried a
// device id and proved that device's key against its pin (state_link_report::device_verified). A
// present pid whose holding link proved no key has its tag and key cleared, so a takeover does not
// keep the last ones.
void write_link_devices(cvc::app &app, const std::string &room,
                        const std::vector<cvc::state_link_report> &links,
                        const std::set<std::string> &present);

} // namespace conference
} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_CONFERENCE_ROOM_NET_H__

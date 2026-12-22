/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_ARIADNE_CONFERENCE_RELAY_LINKS_H__
#define __CVC_ARIADNE_CONFERENCE_RELAY_LINKS_H__

// Relay links a document opens while it runs (docs/roadmap/ARIADNE_CALLS.md §3.1, CR2). A call's
// relay URL and token come from TX.WTF as the user accepts the call, so the document opens the
// link itself, beside the relay its relay: block joined. Every host that joins relays has them
// (attach_relay): ari, arigl and arigl-web.
//
//   (relay-device-key URL)                this device's public key for the relay at URL, the key
//                                         its device proof shows there, in base64url, without
//                                         connecting. The app sends it to TX.WTF as it accepts a
//                                         call, and TX.WTF names it in the call's token (dk).
//   (relay-open URL OPTS)                 opens a link to the relay at URL and returns its handle,
//                                         "rl1", "rl2", ... OPTS is a dict:
//                                           call   a call token, sent as cvc-call.<jwt>. The room
//                                                  is call-<call>, and the link is one connection:
//                                                  refused or lost, it has ended (a new one needs a
//                                                  new token).
//                                           token  a room token, and room its room (standup).
//                                           name   the start of its participant id (call, link).
//                                           world  #t: the link carries the user who walks the
//                                                  document's world alone into the room, where
//                                                  the relay's world holds them; relay-close
//                                                  hands them back (a world link, below).
//                                           calls  #t: the link serves its opener's scope, as a
//                                                  relay: block does. The scope's room-call and
//                                                  room-run go through it while it is open
//                                                  (unavailable until it joins), and its relay
//                                                  status is at <scope>.relay. One link serves a
//                                                  scope at a time. Not on a call's link or a world
//                                                  link.
//                                           subscribe  published namespaces to mirror (a name or
//                                                  a list), linked read-only under the opener's
//                                                  scope; it implies calls.
//   (relay-close H)                       closes the link; #t when it was open. A scope it served
//                                         calls through its relay: block's again, or none; a
//                                         world link's user is handed back.
//   (device-sign-challenge URL CHALLENGE) signs a TX.WTF instance's guest challenge with this
//                                         device's key for URL, the instance's base URL, and
//                                         returns {key, signature} in base64url. The signed
//                                         bytes are "txwtf-guest-v1", a NUL, URL, a NUL and
//                                         CHALLENGE (the text TX.WTF sent), built here, so a
//                                         document can't sign anything else with the device's
//                                         key (cy-pca/txwtf CALLS_AND_GUESTS.md §1).
//
// A link's status is under the document's root, at relays.<H>:
//   state  connecting, joined (a call's link once the relay has written it into its room), ended
//          or closed
//   error  why it ended or is not joined: the relay's reason (a call's expired, full or refused),
//          or what went wrong
//   pid    its participant id, which the relay binds to it
//   room   its room
// A link is its opener's: the document or the mounted application whose program opened it alone
// uses it (relay-close, and a room verb given its handle), and it closes as that document loads
// again or that application closes. With more than one relay in the app, each link, and the
// relay: block's, sends only its own participant's subtree and takes only its own room's.
//
// A world link (ARIADNE_WORLDS.md section 18.11) is the host's: a host that walks a user in the
// document's world (arigl's local holon) gives its hand-over (set_world_link_host), and a host with
// none refuses world: #t. One link holds the user at a time, and never a call's. Opened, the host
// takes the user out of its local holon and into the relay's room, at the relay's spawn, or
// where they were when the relay runs the same document (spawn_near, holon_sync.h). Closed, or
// ended (refused, or lost past the host's grace), the user walks locally again. Its status leaves
// are the host's conference's.
//
// A sandboxed application (file:, remote:) calls these only where its shell entry grants them by
// name (sandbox.h, SH12). Even then it never signs with this device's keys or learns them
// (device-sign-challenge, relay-device-key), and relay-open reaches only a relay its own network
// does (a net.origin grant), as for its relay: block (#1715).

#include <functional>
#include <memory>
#include <string>

namespace cvc {
class app;
namespace ariadne {
class AppRuntime;
namespace conference {

class relay_session;
class room_media_client;

// The verbs above on `app`, and a frame hook on `rt` that keeps each link and writes its status.
// HOST is the session of the document's relay: block (attach_relay's), narrowed to its own
// participant once a link opens. A host whose relay is not a relay: block's (arigl's
// conference) gives NARROW_HOST instead, called once, on the frame's thread, as the first link
// opens. The links close as `rt` goes.
void attach_relay_links(cvc::app &app, AppRuntime &rt, std::weak_ptr<relay_session> host,
                        std::function<void()> narrow_host = {});

// A host's hand-over of its walking user (a world link, above). All three are called on the
// frame's thread, under the links' lock: they must not call the verbs. JOIN starts the hand-over
// to J's relay (it may finish at a later frame): "" or why not. STATUS is where it stands:
// connecting, joined or ended, the error, the user's pid and the room. LEAVE hands the user back
// to the local holon (once per link).
struct relay_join;
struct world_link_status {
  std::string state, error, pid, room;
};
struct world_link_host {
  std::function<std::string(const relay_join &)> join;
  std::function<world_link_status()> status;
  std::function<void()> leave;
};
// Give APP's links (attach_relay_links) the host's hand-over; false when the app has no links.
bool set_world_link_host(cvc::app &app, world_link_host host);

// What `link:` names for the relay: block a document holds (the media verbs, stream_view).
constexpr const char *kRelayBlockLink = "relay";

// The media of SCOPE's link HANDLE (ARIADNE_CALLS.md §3.2, room_media.h): a handle SCOPE's
// relay-open returned, or "relay" for the relay: block SCOPE holds alone (relay_held_by). A
// document sends only on a link it holds itself: a mounted application can't send on its host's
// link, or on another application's. Made the first time it is asked for, and from then on the
// link takes in the relay's media. Null, with WHY, for no such link, or one whose room is not
// known yet. Its state is at relay_link_media_base.
std::shared_ptr<room_media_client> relay_link_media(cvc::app &app, const std::string &scope,
                                                    const std::string &handle, std::string &why);
// Where that link's media state is: <scope>.relays.<h>, or <scope>.relay; "" for no such link.
std::string relay_link_media_base(cvc::app &app, const std::string &scope,
                                  const std::string &handle);

// The session of run-time link HANDLE on `app`, opened under SCOPE (a program's root); null for
// none (closed, never opened, or another scope's).
std::shared_ptr<relay_session> relay_link(cvc::app &app, const std::string &scope,
                                          const std::string &handle);

// The bytes device-sign-challenge signs for the instance at URL.
std::string guest_challenge_message(const std::string &url, const std::string &challenge);
// device-sign-challenge's answer for the device whose seed is SEED: its key for URL and the
// signature over guest_challenge_message(URL, CHALLENGE), both in base64url. Empty for an empty
// URL or CHALLENGE, a NUL in either, or no device keys in this build.
struct guest_signature {
  std::string key, signature;
};
guest_signature sign_guest_challenge(const std::string &seed, const std::string &url,
                                     const std::string &challenge);

// Why a program under SCOPE may not call VERB (relay-open, relay-device-key,
// device-sign-challenge) with URL; "" when it may. A local one may; a sandboxed one never uses the
// device's keys, and opens a link only to a relay its own principal's network reaches.
std::string relay_link_refusal(cvc::app &app, const std::string &scope, const std::string &verb,
                               const std::string &url);

} // namespace conference
} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_CONFERENCE_RELAY_LINKS_H__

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

#ifndef CVC_GL_ARIADNE_RELAY_ENTITIES_VIEW_H
#define CVC_GL_ARIADNE_RELAY_ENTITIES_VIEW_H

// The room's entities (room_entities.h: the vehicles the relay's document runs) drawn for a
// document that joined a relay as a client (relay_session.h) and asked for them:
//
//   relay: { room: ops, entities: true }
//
// A GL host (arigl's window, its offscreen snapshot, arigl test) attaches one to the session it
// joined from the document's relay: block or --relay. Each frame, after the session's own pump:
//   * once the session's join asks for the entities (relay_session::entities_asked), it tells the
//     session to play them out (relay_session::play_entities): the relay sends this host every
//     entity of the room, and the session keeps them in an entity_playout;
//   * while the session is joined and has that playout, a room_view draws them into the host's
//     SceneGraph with room_view::update_entities alone -- each as its vehicle, at scale past 32 of
//     them, under the node ids room_view gives entities (entity_<id>, room_entities) -- and their
//     names float over them from the overlay's scene-draw callback (room_view::draw_labels, the
//     main view only). No room scene, avatars, LOD or walk: this host is not in the room;
//   * while it is not (the link is lost, the session is dialing again), the view goes with its
//     nodes and labels, and comes back with the next join.
// The first frame that draws any, it says so once on stderr: "relay: drawing N of the room's
// entities".
//
// A document addresses them as it does its own nodes:
//   * by name: each entity_<id> node is also "entity:<name>" (room_view::entity_alias, a
//     SceneGraph alias), so a viewport's `track: "entity:ALPHA 1"` follows that vehicle across the
//     relay's rebuilds of its world, which give it another id;
//   * by tag: each entity_<id> node carries the view tags tags() ("entities") and "team<N>", its
//     team (room_view::set_entity_tags), and is handed to the runtime as a scene extra
//     (AriRuntime::set_scene_extras), so a viewport's show: / hide: and override: reach them:
//     `override: { entities: { transform: { scale: 14 } } }` draws them larger on a map. Past 32
//     entities, all but the nearest few are drawn at scale in one batch (`room_entities`), which
//     is not tagged: a scale override on it would scale the positions in it too.
//
// A host that draws the room itself suspends it (suspend): arigl's world link builds its own
// room_view in the same SceneGraph, with the same node ids and the one label callback, so this
// one gives both up while that link is up. A host in conference mode never attaches one (the
// relay: block is not joined there).
//
// Owner/render thread, like the SceneGraph it draws into.

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace ariadne {
namespace conference {
class relay_session;
} // namespace conference
} // namespace ariadne
namespace gl {
class SceneRenderer;
class ImGuiOverlay;
namespace ariadne {
class AriRuntime;
class room_view;

class relay_entities_view {
public:
  // Draws SESSION's entities into VIEW's SceneGraph, their names through UI, from a frame hook on
  // RT's AppRuntime (added after the session's own, which attach_relay added: it runs after the
  // session's pump). The hook holds the view weakly: the host keeps the returned pointer, and
  // destroying it ends the drawing. VIEW, UI and RT must outlive it; the session need not.
  static std::shared_ptr<relay_entities_view>
  attach(AriRuntime &rt, SceneRenderer &view, ImGuiOverlay &ui,
         std::shared_ptr<cvc::ariadne::conference::relay_session> session);
  // Removes the nodes it drew and its label callback.
  ~relay_entities_view();
  relay_entities_view(const relay_entities_view &) = delete;
  relay_entities_view &operator=(const relay_entities_view &) = delete;

  // While ON, nothing is drawn: the nodes and the label callback go at once (before another view
  // takes the same node ids), and come back at the first frame after it is turned off.
  void suspend(bool on);
  bool suspended() const { return _suspended; }

  // The frame's work (the hook calls it): see the header.
  void step();
  // The entities the last step drew (the playout's shown ones); 0 while nothing is drawn.
  std::size_t drawn() const { return _drawn; }
  // The view tags every entity node it draws carries (beside its "team<N>"): "entities".
  static std::vector<std::string> tags() { return {"entities"}; }

private:
  relay_entities_view(AriRuntime &rt, SceneRenderer &view, ImGuiOverlay &ui,
                      std::weak_ptr<cvc::ariadne::conference::relay_session> session);
  void reset(); // the room_view and its nodes go, and the label callback if this one set it

  AriRuntime &_rt; // its viewports reach the entities' tagged nodes (set_scene_extras)
  cvc::app &_app;
  SceneRenderer &_view;
  ImGuiOverlay &_ui;
  std::weak_ptr<cvc::ariadne::conference::relay_session> _session;
  std::weak_ptr<relay_entities_view> _self; // the label callback's hold on this
  std::unique_ptr<room_view> _room;
  bool _suspended = false;
  bool _playing = false; // play_entities() was called
  bool _labels = false;  // the overlay's scene-draw callback is ours
  bool _told = false;    // "relay: drawing N ..." was said
  std::size_t _drawn = 0;
};

} // namespace ariadne
} // namespace gl
} // namespace cvc

#endif // CVC_GL_ARIADNE_RELAY_ENTITIES_VIEW_H

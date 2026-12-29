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

// A relay: client's view of the room's entities -- see inc/cvc/gl/ariadne/relay_entities_view.h.

#include <cstdio>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/conference/relay_session.h>
#include <cvc/ariadne/holon_sync.h> // entity_playout
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/ariadne/AriRuntime.h>
#include <cvc/gl/ariadne/relay_entities_view.h>
#include <cvc/gl/ariadne/room_view.h>
#include <string>
#include <utility>

namespace cvc {
namespace gl {
namespace ariadne {

std::shared_ptr<relay_entities_view>
relay_entities_view::attach(AriRuntime &rt, SceneRenderer &view, ImGuiOverlay &ui,
                            std::shared_ptr<cvc::ariadne::conference::relay_session> session) {
  std::shared_ptr<relay_entities_view> v(new relay_entities_view(rt, view, ui, std::move(session)));
  v->_self = v;
  // After attach_relay's hook, which pumps the session (hooks run in the order added): the
  // playout this frame draws is the one it pumped this frame. Both run in the drain, before the
  // views' pass and the render.
  rt.app_runtime().add_frame_hook([weak = std::weak_ptr<relay_entities_view>(v)] {
    if (const std::shared_ptr<relay_entities_view> self = weak.lock())
      self->step();
  });
  return v;
}

relay_entities_view::relay_entities_view(
    AriRuntime &rt, SceneRenderer &view, ImGuiOverlay &ui,
    std::weak_ptr<cvc::ariadne::conference::relay_session> session)
    : _rt(rt), _app(rt.app_runtime().app()), _view(view), _ui(ui), _session(std::move(session)) {}

relay_entities_view::~relay_entities_view() { reset(); }

void relay_entities_view::suspend(bool on) {
  if (on == _suspended)
    return;
  _suspended = on;
  if (on)
    reset(); // now, before whoever suspended it draws under the same node ids
}

void relay_entities_view::reset() {
  if (_labels) {
    _ui.setSceneDrawCallback({});
    _labels = false;
  }
  // Its destructor removes the entity_<id> nodes, their entity:<name> aliases and room_entities;
  // the runtime's hold on their tagged list (set_scene_extras) is weak, so it lapses with it.
  _room.reset();
  _drawn = 0;
}

void relay_entities_view::step() {
  const std::shared_ptr<cvc::ariadne::conference::relay_session> s = _session.lock();
  if (!s || _suspended || !s->entities_asked()) {
    reset();
    return;
  }
  if (!_playing) { // from now on the session watches the room's entities, on every join
    s->play_entities();
    _playing = true;
  }
  const cvc::ariadne::entity_playout *entities = s->entities();
  if (!entities) { // not joined (lost, dialing again): no vehicles hang where they were last seen
    reset();
    return;
  }
  if (!_room) {
    _room = std::make_unique<room_view>(_view, _app, s->room(), s->pid(),
                                        _view.scene().getStatePrefix());
    // Their nodes tagged, for the document's viewports to show, hide and restyle (the header).
    _room->set_entity_tags(tags());
    _rt.set_scene_extras(_room->entity_tagged());
    // Their names over them: a scene annotation, so it shows with the panels hidden too and sits
    // under the document's windows.
    _ui.setSceneDrawCallback([weak = _self] {
      if (const std::shared_ptr<relay_entities_view> self = weak.lock())
        if (self->_room)
          self->_room->draw_labels();
    });
    _labels = true;
  }
  _room->update_entities(*entities);
  for (const std::string &w : _room->take_warnings())
    std::fprintf(stderr, "relay: entities: %s\n", w.c_str());
  _drawn = entities->shown().size();
  if (_drawn > 0 && !_told) {
    _told = true;
    std::fprintf(stderr, "relay: drawing %zu of the room's entities\n", _drawn);
  }
}

} // namespace ariadne
} // namespace gl
} // namespace cvc

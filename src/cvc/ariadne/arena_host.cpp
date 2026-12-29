/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <cmath>
#include <cvc/ariadne/arena_host.h>
#include <cvc/ariadne/conference/room_arena.h>
#include <cvc/ariadne/conference/room_intrinsics.h> // room_join, room_roster, room_remove
#include <cvc/ariadne/holon_sync.h>                 // server_pump, write_intent
#include <cvc/core/app.h>
#include <exception>
#include <utility>

namespace cvc::ariadne {

namespace {

constexpr const char *kYou = "you";

// The first of NAME, NAME-2, NAME-3, ... that nobody is in.
std::string empty_room(cvc::app &app, const std::string &name) {
  std::string room = name;
  for (int n = 2; !conference::room_roster(app, room).empty(); ++n)
    room = name + "-" + std::to_string(n);
  return room;
}

// The room of the document at SCOPE: one segment of a path, so with no '.' in it.
std::string room_of_scope(const std::string &scope) {
  std::string name = scope.empty() ? std::string("root") : scope;
  std::replace(name.begin(), name.end(), '.', ':');
  return "local:" + name;
}

// Runs ACT, whatever a listener on the state tree throws out of it.
template <class Act> void quietly(const Act &act) {
  try {
    act();
  } catch (...) {
  }
}

} // namespace

std::unique_ptr<arena_host> arena_host::make(cvc::app &app, std::shared_ptr<const arena_spec> spec,
                                             options opt, std::string *why) {
  if (!spec) {
    if (why)
      *why = "no arena";
    return nullptr;
  }
  std::unique_ptr<arena_host> h(new arena_host(app, std::move(spec), std::move(opt)));

  arena_world::options game = h->_spec->game;
  // Nobody else watches, an intent is written only when it changes, and the picture is drawn from
  // the states.
  game.snapshots = game.stalls = game.events = false;
  if (!h->_opt.levels.empty())
    game.rules.hand_levels = std::move(h->_opt.levels);
  h->_game = arena_world::make(std::move(game), why);
  if (!h->_game)
    return nullptr;
  const arena::rules &r = h->_game->rules();
  for (int q = 1; q <= arena::kSeats; ++q)
    h->_playable = h->_playable || (arena::seat_enabled(r, q) && !arena::seat_is_bots(r, q));
  auto runs = std::make_unique<holon>(holon_role::server, holon_config_at(holon_config(), r.hz));
  if (!runs->attach_arena(h->_game.get(), why))
    return nullptr;

  const std::string &wish = h->_opt.room;
  h->_room = !wish.empty() && conference::room_roster(app, wish).empty()
                 ? wish
                 : empty_room(app, room_of_scope(h->_opt.scope));
  h->_holon = std::move(runs);
  // Whoever was "you" there and left may have left an intent or an ask, which are not this game's.
  conference::room_remove(app, h->_room, kYou);
  conference::clear_room_arena(app, h->_room);
  conference::room_join(app, h->_room, kYou);
  return h;
}

arena_host::arena_host(cvc::app &app, std::shared_ptr<const arena_spec> spec, options opt)
    : _app(app), _spec(std::move(spec)), _opt(std::move(opt)) {
  arena_player::options user;
  user.scope = _opt.scope;
  _player = std::make_unique<arena_player>(_app, std::move(user));
  _picture = std::make_unique<arena_picture>(_app, _opt.scope, _spec->draw);
}

arena_host::~arena_host() { stop(); }

// The room is this host's while it has a holon: once left, another may be in it.
void arena_host::stop() {
  _reads = false;
  if (!_holon)
    return;
  _holon.reset();
  _game.reset();
  quietly([this] { conference::room_remove(_app, _room, kYou); });
  quietly([this] { conference::clear_room_arena(_app, _room); });
}

void arena_host::frame(double dt) {
  if (!_game)
    return;
  std::string failed;
  try {
    play(dt > 0.0 && std::isfinite(dt) ? dt : 0.0);
    return;
  } catch (const std::exception &e) {
    failed = e.what();
  } catch (...) {
    failed = "an unknown error";
  }
  stop();
  if (_opt.warn)
    _opt.warn("arena: the game stopped: " + failed);
}

void arena_host::play(double dt) {
  const double quantum = _holon->clock().fixed_dt();
  const bool first = !_started;
  if (first) {
    _started = true;
    pump(0.0); // the game sees the user come: what is asked after this is new to it
    dt = 0.0;
  }

  const arena::state &s = _game->state();
  const bool in_seat = _game->seat_of(kYou) != 0;
  const bool over = s.ph == arena::phase::game_over;
  if (in_seat)
    _asked = false;
  arena_player::input in;
  if (_playable)
    in = _player->update(dt, !in_seat || over);
  _reads = _playable && in.on;

  if (_playable && !in_seat && !_asked && (in.launch || (first && !_spec->attract))) {
    conference::request_arena_seat(_app, _room, kYou, true);
    _asked = true;
    _player_paused = _pause_asked = false; // the seat starts a new game, which runs
  }
  // From the ask on: a game that starts while the scope takes no input starts paused.
  const bool seated = in_seat || _asked;
  if (seated && in.on && in.pause)
    _player_paused = !_player_paused;
  ask_pause(seated && (_player_paused || !in.on));
  if (in.propose)
    propose(in.intent);

  if (first) {
    pump(quantum);
  } else if (in_seat && over && s.phase_left == 0 && in.launch && !_player_paused &&
             s.pause == arena::pause_mode::running) {
    // The kernel starts again at a tick at which launch is held. It is held for that tick alone,
    // or the next one would launch the new game's ball.
    avatar_intent pressed = in.intent;
    pressed.jump = true;
    propose(pressed);
    pump(quantum);
    propose(in.intent);
    pump(std::max(0.0, dt - quantum));
  } else {
    pump(dt);
  }
  draw(in);
}

void arena_host::pump(double dt) { server_pump(*_holon, _app, _room, dt); }

// Untimed: it takes effect at the next tick, and stays in force until the next one.
void arena_host::propose(const avatar_intent &intent) { write_intent(_app, _room, kYou, intent); }

void arena_host::ask_pause(bool want) {
  if (want == _pause_asked)
    return;
  _pause_asked = want;
  conference::request_arena_pause(_app, _room, kYou, want);
}

void arena_host::draw(const arena_player::input &in) {
  arena_picture::frame f;
  f.rules = &_game->rules();
  f.before = &_game->previous();
  f.now = &_game->state();
  f.alpha = _holon->driver().frame().alpha;
  f.seat = _game->seat_of(kYou);
  f.on = in.on;
  f.player_paused = _player_paused;
  for (int q = 1; q <= arena::kSeats; ++q)
    f.seats[q - 1] = _game->seat_text(q);
  _picture->draw(f);
}

} // namespace cvc::ariadne

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// One local player of an arena: held keys and gamepad readings to an intent (see the header).

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cvc/ariadne/arena_player.h>
#include <cvc/ariadne/bind.h> // read_or, resolve_bind
#include <cvc/core/app.h>
#include <utility>

namespace cvc {
namespace ariadne {

namespace {

constexpr int kMostPlayers = 4;          // on one machine, each with its gamepad's slot
constexpr double kButtonDown = 0.5;      // a trigger or a stick as a button, as control_resolver
constexpr double kHeartbeatSlack = 1e-9; // s: the frame times' sum may fall this short

int player_number(int number) { return std::clamp(number, 1, kMostPlayers); }

// The paddle scheme as local player `number` starts with it. The keyboard is the first player's:
// the others have a gamepad each, and no key until the Controls window gives them one.
control_scheme defaults_of(int number) {
  control_scheme scheme = default_control_scheme("paddle");
  if (number > 1)
    for (control_action &a : scheme.actions)
      a.binding.keys.clear();
  return scheme;
}

// Where player `number`'s bindings are, in the document's scope.
binding_paths paths_of(int number) {
  const std::string at = "arena.controls.l" + std::to_string(number) + ".";
  return {at + "keys.", at + "pad."};
}

bool steers(const control_action &a) { return a.id == "left" || a.id == "right"; }

} // namespace

arena_player::arena_player(cvc::app &app, options opt) : _app(app), _opt(std::move(opt)) {
  _opt.number = player_number(_opt.number);
  _defaults = defaults_of(_opt.number);
  _resolver.set_scheme(_defaults);
  _down.assign(_defaults.actions.size(), false);
  _stale.assign(_defaults.actions.size(), false);
}

arena_player::input arena_player::update(double dt, bool launch_starts) {
  if (!(dt > 0.0))
    dt = 0.0;
  const auto leaf = [&](const std::string &path) {
    return read_or<std::string>(_app, resolve_bind(_opt.scope, path), std::string());
  };
  input out;
  out.on = leaf("ariadne.input.on") == "1";
  double left = 0.0, right = 0.0;
  bool launch = false;
  if (out.on) {
    if (std::string keys = leaf("ariadne.input.keys"); keys != _keys_text) {
      _held = held_keys_of(keys);
      _keys_text = std::move(keys);
    }
    const std::string slot = std::to_string(_opt.number - 1);
    if (std::string pad = leaf("ariadne.input.pads." + slot); pad != _pad_text) {
      _pad = pad_inputs_of(pad);
      _pad_text = std::move(pad);
    }
    const binding_paths at = paths_of(_opt.number);
    load_bindings(_app, _defaults,
                  {resolve_bind(_opt.scope, at.keys), resolve_bind(_opt.scope, at.pad)}, _resolver);
    const auto held = [&](const std::string &key) { return _held.count(canonical_key(key)) != 0; };
    const auto pad = [&](const std::string &name) {
      const auto it = _pad.find(name);
      return it == _pad.end() ? 0.0 : it->second;
    };
    _resolver.update(held, dt, pad);
    const std::vector<control_action> &actions = _resolver.scheme().actions;
    for (std::size_t i = 0; i < actions.size(); ++i) {
      const control_action &a = actions[i];
      const std::vector<std::string> &keys = a.binding.keys;
      const bool was_down = _down[i];
      _down[i] = std::any_of(keys.begin(), keys.end(), held) ||
                 pad_reading(a.binding, pad) > (steers(a) ? 0.0 : kButtonDown);
      // What is down as the scope begins to take input was pressed for something else.
      _stale[i] = _down[i] && (_stale[i] || !_on);
      const bool counts = _down[i] && !_stale[i];
      const bool pressed = counts && !was_down;
      // Not the resolver's value alone: a key let go counts nothing at once, while its value
      // still runs down over the ramp.
      if (a.id == "left") {
        left = counts ? _resolver.value(a.id) : 0.0;
      } else if (a.id == "right") {
        right = counts ? _resolver.value(a.id) : 0.0;
      } else if (a.id == "launch") {
        launch = counts;
        out.launch = pressed;
      } else if (a.id == "pause") {
        out.pause = pressed;
      }
    }
  } else if (_on) {
    // Let go of everything: the keys' ramps start again from nothing.
    _resolver.set_scheme(_defaults);
    _down.assign(_down.size(), false);
    _stale.assign(_stale.size(), false);
  }
  _on = out.on;

  // A press that starts a game is spent on it, and so is one held since the last game.
  _spent = launch && (_spent || launch_starts);
  if (!out.on || launch_starts)
    _latch_left = 0.0;
  else if (out.launch)
    _latch_left = kArenaLaunchLatchS;
  else
    _latch_left = std::max(0.0, _latch_left - dt);

  // Whole 64ths, which the room's text carries exactly (arena_world::axis64).
  out.intent.steer =
      static_cast<double>(std::clamp(std::lround(64.0 * (left - right)), -64L, 64L)) / 64.0;
  out.intent.jump = (launch && !_spent) || _latch_left > 0.0;

  _since_proposed += dt;
  out.propose = !_proposed_any || out.intent.steer != _steer || out.intent.jump != _jump ||
                (_opt.heartbeat_s > 0.0 && _since_proposed >= _opt.heartbeat_s - kHeartbeatSlack);
  if (out.propose) {
    _proposed_any = true;
    _steer = out.intent.steer;
    _jump = out.intent.jump;
    _since_proposed = 0.0;
  }
  return out;
}

std::vector<KeyBinding> arena_key_bindings(int number, const std::string &group) {
  number = player_number(number);
  const binding_paths at = paths_of(number);
  std::vector<KeyBinding> rows;
  for (const control_action &a : defaults_of(number).actions) {
    KeyBinding row;
    row.id = "arena_l" + std::to_string(number) + "_" + a.id;
    row.label = a.label;
    row.group = group;
    row.keys = a.binding.keys;
    row.path = at.keys + a.id;
    row.pad = a.binding.pad;
    row.pad_path = at.pad + a.id;
    row.in_focus = true;
    rows.push_back(std::move(row));
  }
  return rows;
}

} // namespace ariadne
} // namespace cvc

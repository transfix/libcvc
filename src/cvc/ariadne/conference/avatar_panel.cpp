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

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cvc/ariadne/conference/avatar_panel.h>
#include <cvc/ariadne/conference/room_avatar.h>
#include <cvc/ariadne/holon.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <string>
#include <utility>

namespace cvc {
namespace ariadne {
namespace conference {

namespace {

std::string printf_str(const char *fmt, double a, double b = 0.0, double c = 0.0) {
  char buf[96];
  std::snprintf(buf, sizeof(buf), fmt, a, b, c);
  return std::string(buf);
}

// Joules as "12.3 kJ" (or "850 J" under one kJ), signed when SIGNED.
std::string joules(double j, bool signed_ = false) {
  const double a = std::fabs(j);
  const char *sign = !signed_ ? (j < 0.0 ? "-" : "") : (j < 0.0 ? "-" : "+");
  if (a < 999.5)
    return sign + printf_str("%.0f J", a);
  return sign + printf_str("%.1f kJ", a / 1000.0);
}

// Watts as "549 W" or "1.20 kW".
std::string watts(double w) {
  return std::fabs(w) < 999.5 ? printf_str("%.0f W", w) : printf_str("%.2f kW", w / 1000.0);
}

// Seconds as "42 s", "3 min 05 s" or "1 h 02 min".
std::string duration(double s) {
  const long t = static_cast<long>(s + 0.5);
  if (t < 60)
    return std::to_string(t) + " s";
  if (t < 3600)
    return printf_str("%.0f min %02.0f s", static_cast<double>(t / 60),
                      static_cast<double>(t % 60));
  return printf_str("%.0f h %02.0f min", static_cast<double>(t / 3600),
                    static_cast<double>((t % 3600) / 60));
}

std::string series(const std::deque<double> &v, const char *fmt) {
  std::string s;
  char buf[32];
  for (double x : v) {
    std::snprintf(buf, sizeof(buf), fmt, x);
    if (!s.empty())
      s += ',';
    s += buf;
  }
  return s;
}

} // namespace

avatar_panel::avatar_panel(double period, std::size_t capacity)
    : _period(period > 0.0 ? period : 0.25), _capacity(capacity > 0 ? capacity : 1) {}

void avatar_panel::update(const holon &h, cvc::app &app, const std::string &room,
                          const std::string &pid, double wall_dt) {
  _policy = h.energy_policy(pid); // its controller's, over the room's
  _body = h.avatar_body_of(pid); // its own person's (a G1 among people, section 18.12)
  const avatar_controller &ctl = h.controller_of(pid);
  _controller = ctl.id;
  _walk_speed = controller_walk_speed(ctl);
  _run_speed = controller_run_speed(ctl);
  _robot = ctl.kernel == "humanoid" && ctl.version == 1;
  _charged = _robot && avatar_humanoid_of(ctl.params).charge;
  if (!h.motion(pid, _motion))
    _motion = avatar_motion::walking;
  const cvc::physics::vec3 g = h.rules().physics.gravity;
  _gravity = std::sqrt(g.x * g.x + g.y * g.y + g.z * g.z);
  _room_policy = h.rules().shared_reserve;
  _have_room = h.shared_reserve(_room);
  refresh_look(app, room, pid);

  _sampled = false;
  _ready = h.energy(pid, _energy);
  // A robot's draw: our own when this client runs the robot, else the relay's (a box stands in
  // for it here, and books nothing).
  _have_robot = _robot_here = false;
  if (_robot) {
    if (_ready && _energy.robot_mass > 0.0) {
      _robot_energy = avatar_robot_energy_of(_energy);
      _have_robot = _robot_here = true;
    } else {
      _have_robot = read_avatar_robot_energy(app, room, pid, _robot_energy);
    }
    if (_have_robot)
      _energy.power = _robot_energy.power;
  }
  if (!_ready) {
    _since = 0.0, _sampled = true; // nothing to plot yet; the settings still change
    return;
  }
  const cvc::physics::vec3 v = h.state(pid).linear_velocity;
  _speed = std::sqrt(v.x * v.x + v.y * v.y);
  // The history: a sample every period of wall time, the oldest dropped past capacity.
  _since += wall_dt > 0.0 ? wall_dt : 0.0;
  if (_reserve.empty() || _since >= _period) {
    _since = 0.0;
    _sampled = true;
    _reserve.push_back(_energy.reserve / 1000.0);
    _power.push_back(_energy.power);
    while (_reserve.size() > _capacity)
      _reserve.pop_front();
    while (_power.size() > _capacity)
      _power.pop_front();
  }
}

// The look everyone draws: our choice through the room's catalog. Reading the catalog walks every
// option's nodes (a few hundred), which every frame was most of a browser client's room step, so
// it is read again only when its revision moves: write_avatar_catalog bumps that last, so a new
// revision means the options it covers are here. The look is resolved again only when the catalog
// or our choice changed.
void avatar_panel::refresh_look(cvc::app &app, const std::string &room, const std::string &pid) {
  const std::uint64_t rev = avatar_catalog_revision(app, room);
  const bool reread = !_have_catalog || rev != _catalog_rev || room != _look_room;
  if (reread) {
    _catalog = read_avatar_catalog(app, room);
    _have_catalog = true;
    _catalog_rev = rev;
    ++_catalog_reads;
  }
  avatar_choice choice = read_avatar_choice(app, room, pid);
  if (!reread && pid == _look_pid && choice.color == _choice.color &&
      choice.accessory == _choice.accessory)
    return;
  _look_room = room, _look_pid = pid, _choice = std::move(choice);
  const avatar_look look = resolve_avatar_look(_catalog, _choice, pid);
  const avatar_color_option *c = _catalog.find_color(look.color_id);
  const avatar_accessory_option *a = _catalog.find_accessory(look.accessory_id);
  _color = c ? c->label : std::string();
  _accessory = a ? a->label : std::string();
}

void avatar_panel::publish(cvc::app &app, const std::string &prefix) const {
  auto &st = cvc::state::instance(app);
  const std::string base = prefix + ".self.avatar.";
  const auto put = [&](const std::string &key, const std::string &val) {
    st(base + key).value(val);
  };
  put("look.color", _color);
  put("look.accessory", _accessory);
  put("body", printf_str("%.2f x %.2f x %.2f m box, ", _body.width, _body.width, _body.height) +
                  printf_str("%.0f kg", _body.mass));
  put("controller", _controller);
  put("density", printf_str("%.0f kg/m^3", _body.density) +
                     (_body.density < 1000.0 ? ": floats head-out" : ": sinks in fresh water"));
  put("motion", avatar_motion_name(_motion));

  const avatar_energy_policy &p = _policy;
  const double mg = _body.mass * _gravity;
  const double carry = p.transport_cost * mg; // N: what carrying the body costs per m/s, walking
  const avatar_carry_price price = avatar_foot_price(p, _walk_speed, _run_speed);
  const double run_cost = price.at(_run_speed); // running's cost of transport, at run_speed
  // Each policy line is a short value, and what it means as its tip (`policy.<line>_tip`): the
  // window shows the tip on hover, where a sentence beside the value would be cut off.
  const bool stop = p.empty == avatar_energy_policy::when_empty::stop;
  put("policy.budget", p.enabled ? "on" : "off");
  put("policy.budget_tip", p.enabled ? "The relay's, for every avatar on " + _controller + "."
                                     : "The relay sets none: moving costs nothing.");
  put("policy.push", printf_str("%.0f N", p.force_max));
  put("policy.push_tip",
      printf_str("The most you push with: %.1f m/s^2 at this mass.", p.force_max / _body.mass));
  put("policy.power", watts(p.power_max));
  put("policy.power_tip", "The most power you spend.");
  put("policy.reserve", joules(p.reserve_max));
  put("policy.reserve_tip",
      "Your battery: what you can spend beyond its refill before you run out.");
  const std::string from =
      _room_policy.enabled ? "the room's shared reserve" : "nowhere: no shared reserve";
  put("policy.refill",
      watts(p.refill_rest) + " / " + watts(p.refill_walk) + " / " + watts(p.refill_run));
  put("policy.refill_tip", "What refills your battery, from " + from + ": " + watts(p.refill_rest) +
                               " resting, " + watts(p.refill_walk) + " walking, " +
                               watts(p.refill_run) + " running, " + watts(p.refill_exhausted) +
                               " exhausted.");
  put("policy.carrying", watts(carry * 1.0) + " per m/s");
  put("policy.carrying_tip",
      printf_str("Walking, carrying your weight along costs %.2f x m g |v|: %.0f J a metre.",
                 p.transport_cost, carry));
  // Running: what carrying costs at the run's speed, and per metre against walking's.
  const bool runs = _run_speed > _walk_speed;
  put("policy.running",
      runs ? watts(run_cost * mg * _run_speed) + printf_str(" at %.1f m/s", _run_speed)
           : std::string("no faster than a walk"));
  put("policy.running_tip",
      runs ? printf_str("Run held, you ask %.1f m/s for %.1f walking. ", _run_speed, _walk_speed) +
                 printf_str("Above a walk, carrying costs more, up to %.2f x m g |v| at %.1f m/s: ",
                            run_cost, _run_speed) +
                 printf_str("%.0f J a metre against %.0f.", run_cost * mg, carry)
           : printf_str("Run held asks %.1f m/s, no faster than your %.1f m/s walk.", _run_speed,
                        _walk_speed));
  put("policy.empty", stop ? "stop" : "slow down");
  put("policy.empty_tip",
      stop ? printf_str("When the battery runs out you stop until %.0f%% of it refills.",
                        100.0 * p.recover_fraction)
           : "When the battery runs out you slow to what its exhausted refill sustains.");
  // Walking's refill keeps a walk up (no faster than a walk: past that it is a run's refill).
  put("policy.sustains", price.free() || !(mg > 0.0)
                             ? std::string("any speed")
                             : printf_str("%.1f m/s", std::min(price.speed_for(p.refill_walk / mg),
                                                               1.05 * _walk_speed)));
  put("policy.sustains_tip", "The speed walking's refill keeps up for as long as you like.");

  // The room's shared reserve: what every battery refills from.
  put("room.on", _room_policy.enabled ? "1" : "0");
  if (_room_policy.enabled && _have_room) {
    const double cap = _room_policy.capacity > 0.0 ? _room_policy.capacity : 1.0;
    put("room.fraction", printf_str("%.4f", _room.level / cap));
    put("room.text", joules(_room.level) + " of " + joules(_room_policy.capacity));
    put("room.line",
        "regains " + watts(_room_policy.regen) + "; batteries ask " + watts(_room.asked) +
            (_room.share >= 1.0 ? std::string(", each gets all of it")
                                : printf_str(", each gets %.0f%% of it", 100.0 * _room.share)));
  } else {
    put("room.fraction", "0");
    put("room.text", "none");
    put("room.line", "off: each battery refills from nowhere");
  }

  put("ready", _ready ? "1" : "0");
  if (!_ready)
    return;
  const avatar_energy &e = _energy;
  const avatar_ledger &b = e.ledger;
  const double full = p.reserve_max > 0.0 ? p.reserve_max : 1.0;
  put("energy.fraction", printf_str("%.4f", e.reserve / full));
  put("energy.text", joules(e.reserve) + " of " + joules(p.reserve_max));
  put("energy.power", watts(e.power));
  put("energy.speed", printf_str("%.2f m/s", _speed));
  const std::string state = _robot && !_charged       ? "robot, not charged"
                            : !p.enabled              ? "no budget"
                            : e.exhausted             ? "exhausted"
                            : e.power > e.refill      ? "spending"
                            : e.reserve >= full - 0.5 ? "full"
                            : e.refill > 0.0          ? "refilling"
                                                      : "waiting for the room's reserve";
  put("energy.state", state);
  put("energy.line", state + ", " + watts(e.power) + printf_str(" at %.2f m/s", _speed));
  const char *doing = e.state == avatar_refill_state::walk        ? " walking"
                      : e.state == avatar_refill_state::run       ? " running"
                      : e.state == avatar_refill_state::exhausted ? " exhausted"
                                                                  : " resting";
  put("energy.refill", watts(e.refill) + doing + ", from " +
                           (_room_policy.enabled ? "the room's reserve" : "nowhere"));

  put("ledger.start", joules(b.start));
  put("ledger.refilled", joules(b.refilled, true));
  put("ledger.drawn", joules(b.refilled - b.overflow));
  put("ledger.work", joules(-b.work, true));
  put("ledger.carried", joules(-b.carried, true));
  put("ledger.overflow", joules(-b.overflow, true));
  put("ledger.unpaid", joules(b.unpaid, true));
  put("ledger.corrections", joules(b.corrections, true));
  put("ledger.now", joules(e.reserve));
  const double residual = b.residual(e.reserve);
  put("ledger.residual", printf_str("%.3f J", std::fabs(residual) < 5e-4 ? 0.0 : residual));
  put("ledger.distance", printf_str("%.0f m", b.distance));
  put("ledger.time", duration(b.time));
  put("ledger.exhausted", duration(b.exhausted_time));
  put("ledger.peak", watts(b.peak_power));
  put("ledger.balance",
      printf_str("balances (residual %.3f J)", std::fabs(residual) < 5e-4 ? 0.0 : residual));
  const double spent = b.work + b.carried;
  put("ledger.per_km",
      b.distance >= 10.0 ? printf_str("%.1f kJ/km", spent / 1000.0 / (b.distance / 1000.0)) : "--");
  put("ledger.summary",
      printf_str("%.0f m in ", b.distance) + duration(b.time) +
          (b.distance >= 10.0 ? printf_str(", %.1f kJ/km", spent / 1000.0 / (b.distance / 1000.0))
                              : std::string()) +
          "; peak " + watts(b.peak_power) + "; exhausted " + duration(b.exhausted_time));
  put("ledger.swam", b.swam_distance > 0.0 || b.swam > 0.0
                         ? printf_str("%.0f m for ", b.swam_distance) + joules(b.swam)
                         : std::string("none"));
  put("ledger.ran",
      b.ran_distance > 0.0 || b.ran > 0.0
          ? printf_str("%.0f m for ", b.ran_distance) + joules(b.ran) +
                (b.ran_distance >= 1.0 ? printf_str(", %.0f J/m", b.ran / b.ran_distance)
                                       : std::string())
          : std::string("none"));
  const double out = b.work + b.carried + b.overflow;
  put("ledger.share.work", printf_str("%.4f", out > 0.0 ? b.work / out : 0.0));
  put("ledger.share.carried", printf_str("%.4f", out > 0.0 ? b.carried / out : 0.0));
  put("ledger.share.overflow", printf_str("%.4f", out > 0.0 ? b.overflow / out : 0.0));

  // A robot's draw (docs/MUJOCO.md "Energy").
  put("robot.on", _robot ? "1" : "0");
  if (_robot) {
    const avatar_robot_energy &r = _robot_energy;
    const auto mean = [&r](double j) {
      return r.time > 0.0 ? " (" + watts(j / r.time) + ")" : std::string();
    };
    put("robot.source", !_have_robot  ? "waiting for the relay"
                        : _robot_here ? "this client runs the robot"
                                      : "the relay runs the robot");
    put("robot.power", watts(r.power));
    put("robot.peak", watts(r.peak));
    put("robot.motors", joules(r.motors) + mean(r.motors));
    put("robot.copper", joules(r.copper) + mean(r.copper));
    put("robot.idle", joules(r.idle) + mean(r.idle));
    put("robot.drawn", joules(r.drawn()) + mean(r.drawn()));
    put("robot.charged",
        _charged ? joules(r.charged) + " from its battery" : std::string("shown, not charged"));
    put("robot.ran",
        r.ran_distance > 0.0 || r.ran > 0.0
            ? printf_str("%.0f m for ", r.ran_distance) + joules(r.ran) +
                  (r.ran_distance >= 1.0 ? printf_str(", %.0f J/m", r.ran / r.ran_distance)
                                         : std::string())
            : std::string("none"));
    put("robot.mass", printf_str("%.1f kg (its model's)", r.mass));
    put("robot.cost", r.distance >= 10.0 && r.mass > 0.0
                          ? printf_str("%.2f over %.0f m",
                                       r.drawn() / (r.mass * _gravity * r.distance), r.distance)
                          : std::string("--"));
    // A G1's battery: 9000 mAh at 46.8 V (Unitree), 421.2 Wh.
    put("robot.battery",
        r.time > 0.0 && r.drawn() > 0.0
            ? printf_str("%.1f h on a G1's 421 Wh at this mean", 421.2 / (r.drawn() / r.time))
            : std::string("--"));
  }

  put("history.reserve", series(_reserve, "%.2f"));
  put("history.power", series(_power, "%.0f"));
  put("history.window", "the last " + duration(_period * static_cast<double>(_reserve.size())));
}

} // namespace conference
} // namespace ariadne
} // namespace cvc

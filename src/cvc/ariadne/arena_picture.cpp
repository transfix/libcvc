/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <cmath>
#include <cvc/ariadne/arena_picture.h>
#include <cvc/ariadne/bind.h> // write
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <utility>

namespace cvc::ariadne {

namespace {

constexpr double kFlashS = 0.1; // how long a paddle shows that it was just hit
// A paddle's alpha: one that no player drives, and a player's.
constexpr const char *kDriven = "0.6";
constexpr const char *kPlayed = "1";
constexpr const char *kLaunch = "Press launch";
constexpr const char *kClick = "Click to play";

// The key REST under BASE. (Not resolve_bind: a name that starts with '/' is no way out of BASE.)
std::string joined(const std::string &base, const std::string &rest) {
  return base.empty() ? rest : base + cvc::state::SEPARATOR + rest;
}

bool valid_seat(int q) { return q >= 1 && q <= arena::kSeats; }

// V to 1e-4, as a plain decimal: no exponent, no trailing zero, no locale.
std::string number(double v) {
  constexpr unsigned long long kUnit = 10000;
  const long long n = std::llround(v * static_cast<double>(kUnit));
  const auto size = static_cast<unsigned long long>(n < 0 ? -n : n);
  std::string out = n < 0 ? "-" : "";
  out += std::to_string(size / kUnit);
  if (size % kUnit != 0) {
    std::string digits = std::to_string(kUnit + size % kUnit); // "1" and the four digits
    digits.erase(digits.find_last_not_of('0') + 1);
    digits[0] = '.';
    out += digits;
  }
  return out;
}

double between(double a, double b, double alpha) { return a + (b - a) * alpha; }

void append(std::string &list, const std::string &entry) {
  if (!list.empty())
    list += ',';
  list += entry;
}

// A batch's instances, as its number lists.
struct batch_lists {
  std::string at, frames, alphas;
};

// The frame of a cell: a brick that lost hits shows its cracks, a whole one its strength in one of
// two tones. An empty cell is hidden, so any frame does.
int brick_frame(const arena_draw_spec::frame_numbers &n, std::uint8_t code, std::uint8_t tone) {
  if (code == static_cast<std::uint8_t>(arena::cell::steel))
    return n.steel;
  if (code == static_cast<std::uint8_t>(arena::cell::split))
    return n.split;
  const int left = arena::cell_hits_left(code);
  if (left == 0)
    return n.brick[0];
  const int lost = arena::cell_start_hits(code) - left;
  if (lost > 0)
    return n.cracked[lost - 1];
  return n.brick[(left - 1) * 2 + (tone & 1)];
}

// Whether a player can have a seat: bots: does not hold every enabled one.
bool player_can_sit(const arena::rules &r) {
  for (int q = 1; q <= arena::kSeats; ++q)
    if (arena::seat_enabled(r, q) && !arena::seat_is_bots(r, q))
      return true;
  return false;
}

bool holds_ball(const arena::state &s, int seat) {
  for (int i = 0; i < s.ball_count; ++i)
    if (seat != 0 && s.balls[i].held_by == seat)
      return true;
  return false;
}

// The line across the field: what the user should know or do now.
std::string banner_text(const arena_picture::frame &f) {
  const arena::state &s = *f.now;
  const std::string launch = !player_can_sit(*f.rules) ? "" : f.on ? kLaunch : kClick;
  if (f.seat != 0 && !f.on)
    return kClick;
  if (f.player_paused)
    return "Paused";
  if (s.pause != arena::pause_mode::running) // asked to go on, or counting down
    return "Get ready";
  if (s.ph == arena::phase::level_clear)
    return "Level " + std::to_string(static_cast<std::uint64_t>(s.level) + 1);
  if (s.ph == arena::phase::game_over)
    return s.phase_left > 0 ? std::string("Game over") : launch;
  return s.attract || holds_ball(s, f.seat) ? launch : std::string();
}

// The label of lane slot K: whose it is, and the goalie's saves.
std::string tag_text(const arena::state &s, int k) {
  const int q = s.lane_seat[k];
  if (!valid_seat(q))
    return {};
  const arena::seat &t = s.seats[q - 1];
  std::string out = k == 0 ? std::string("Goalie") : "Lane " + std::to_string(k + 1);
  if (t.mode == arena::seat_mode::held)
    out += ", held";
  else if (t.mode != arena::seat_mode::player)
    out += ", bot";
  if (k == 0 && t.saves > 0)
    out += ", saves " + std::to_string(t.saves);
  return out;
}

} // namespace

arena_picture::arena_picture(cvc::app &app, std::string scope, arena_draw_spec draw)
    : _app(app), _scope(std::move(scope)), _draw(std::move(draw)) {
  if (!_draw.bind.empty())
    _shapes = joined(joined(_scope, _draw.bind), "shapes");
}

void arena_picture::put(const std::string &path, std::string text) {
  const auto [it, fresh] = _written.try_emplace(path);
  if (!fresh && it->second == text)
    return;
  it->second = std::move(text);
  ++_writes;
  write(_app, path, it->second);
}

void arena_picture::draw(const frame &f) {
  const arena::state &s = *f.now;
  if (_level_drawn != s.level) {
    _level = arena::level_for(*f.rules, s.level);
    _level_drawn = s.level;
  }
  const std::uint64_t ran = s.tick > _tick ? s.tick - _tick : 0;
  const auto flash = static_cast<std::uint64_t>(std::max(1LL, std::llround(kFlashS * f.rules->hz)));
  _tick = s.tick;
  for (int i = 0; i < arena::kSeats; ++i) {
    std::uint64_t &left = _flash_left[i];
    const std::uint32_t returns = s.seats[i].returns;
    if (s.pause != arena::pause_mode::paused)
      left -= std::min(left, ran);
    if (returns > _returns[i])
      left = flash;
    else if (returns < _returns[i]) // another game, or somebody else in the seat
      left = 0;
    _returns[i] = returns;
  }
  if (!_shapes.empty()) {
    draw_bricks(f);
    draw_paddles(f);
    draw_balls(f);
    draw_text(f);
  }
  draw_status(f);
}

void arena_picture::draw_bricks(const frame &f) {
  if (_draw.bricks.empty())
    return;
  const arena::rules &r = *f.rules;
  const std::string base = joined(_shapes, _draw.bricks);
  put(joined(base, "w"), number(r.brick_w));
  put(joined(base, "h"), number(r.brick_h));
  const std::string at = joined(base, "at");
  if (!_written.count(at)) { // where the cells are is the rules' alone
    std::string centres;
    for (int i = 0; i < arena::kCells; ++i) {
      const arena::detail::box b = arena::detail::cell_box(r, i);
      append(centres, number((b.x0 + b.x1) / 2.0));
      append(centres, number((b.y0 + b.y1) / 2.0));
    }
    put(at, std::move(centres));
  }
  std::string frames, alphas;
  for (int i = 0; i < arena::kCells; ++i) {
    const std::uint8_t code = f.now->cells[i];
    append(frames, std::to_string(brick_frame(_draw.frames, code, _level.tones[i])));
    append(alphas, code == 0 ? "0" : "1");
  }
  put(joined(base, "frames"), std::move(frames));
  put(joined(base, "alphas"), std::move(alphas));
}

void arena_picture::draw_paddles(const frame &f) {
  const arena::rules &r = *f.rules;
  const arena::state &a = *f.before, &b = *f.now;
  const arena_draw_spec::frame_numbers &n = _draw.frames;
  batch_lists goalie, upper;
  for (int k = 0; k < arena::kLanes; ++k) {
    const int q = b.lane_seat[k];
    if (!_draw.lanes.empty())
      put(joined(joined(_shapes, _draw.lanes + std::to_string(k + 1)), "visible"),
          valid_seat(q) ? "1" : "0");
    if (!valid_seat(q))
      continue;
    const arena::seat &was = a.seats[q - 1], &is = b.seats[q - 1];
    // A paddle that changed lanes or hands did not move there: it was put there.
    const bool same = arena::lane_of(a, q) == k && was.mode == is.mode;
    batch_lists &to = k == 0 ? goalie : upper;
    append(to.at, number(same ? between(was.x, is.x, f.alpha) : is.x));
    append(to.at, number(r.lane_y[k] - r.paddle_h / 2.0)); // lane_y is its top face
    int seat_1 = _flash_left[q - 1] > 0 ? n.flash : n.paddle;
    if (k == 0) // the goalie shows its rescue in place of the flash
      seat_1 = b.charge > 0 ? n.rescue : n.goalie;
    append(to.frames, std::to_string(seat_1 + q - 1));
    append(to.alphas, is.mode == arena::seat_mode::player ? kPlayed : kDriven);
  }
  const auto write_batch = [&](const std::string &name, int slot, batch_lists &l) {
    if (name.empty())
      return;
    const std::string base = joined(_shapes, name);
    put(joined(base, "at"), std::move(l.at));
    put(joined(base, "frames"), std::move(l.frames));
    put(joined(base, "alphas"), std::move(l.alphas));
    put(joined(base, "w"), number(2.0 * arena::detail::half_width(r, slot)));
    put(joined(base, "h"), number(r.paddle_h));
  };
  write_batch(_draw.goalie, 0, goalie);
  write_batch(_draw.paddles, 1, upper);
}

void arena_picture::draw_balls(const frame &f) {
  if (_draw.balls.empty())
    return;
  const arena::rules &r = *f.rules;
  const arena::state &a = *f.before, &b = *f.now;
  const arena_draw_spec::frame_numbers &n = _draw.frames;
  const double fast = (r.ball_speed + r.ball_max) / 2.0;
  batch_lists l;
  for (int i = 0; i < b.ball_count; ++i) {
    const arena::ball &is = b.balls[i];
    double x = is.x, y = is.y;
    for (int j = 0; j < a.ball_count; ++j)
      if (a.balls[j].id == is.id) { // one that has just been served or split off is where it is
        x = between(a.balls[j].x, is.x, f.alpha);
        y = between(a.balls[j].y, is.y, f.alpha);
        break;
      }
    append(l.at, number(x));
    append(l.at, number(y));
    append(l.frames, std::to_string((valid_seat(is.toucher) ? n.ball + is.toucher - 1 : n.neutral) +
                                    (is.speed >= fast ? n.fast : 0)));
  }
  const std::string base = joined(_shapes, _draw.balls);
  put(joined(base, "at"), std::move(l.at));
  put(joined(base, "frames"), std::move(l.frames));
  put(joined(base, "w"), number(2.0 * r.ball_r));
  put(joined(base, "h"), number(2.0 * r.ball_r));
}

void arena_picture::draw_text(const frame &f) {
  const arena::state &s = *f.now;
  const auto text = [&](const std::string &name, std::string value) {
    if (!name.empty())
      put(joined(joined(_shapes, name), "text"), std::move(value));
  };
  text(_draw.score, std::to_string(s.score));
  text(_draw.lives, std::to_string(s.lives));
  text(_draw.level, std::to_string(s.level));
  text(_draw.banner, banner_text(f));
  if (!_draw.tags.empty())
    for (int k = 0; k < arena::kLanes; ++k)
      text(_draw.tags + std::to_string(k + 1), tag_text(s, k));
}

void arena_picture::draw_status(const frame &f) {
  const arena::state &s = *f.now;
  const std::string base = joined(_scope, "arena.status");
  put(joined(base, "score"), std::to_string(s.score));
  put(joined(base, "lives"), std::to_string(s.lives));
  put(joined(base, "level"), std::to_string(s.level));
  put(joined(base, "phase"), arena::status_phase(s));
  put(joined(base, "digest"), _level.digest);
  for (int q = 1; q <= arena::kSeats; ++q)
    put(joined(base, "seats.s" + std::to_string(q)), f.seats[q - 1]);
}

} // namespace cvc::ariadne

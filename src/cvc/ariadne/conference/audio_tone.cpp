/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// (audio-tone KEY [OPTS]) and (audio-tone-stop KEY): see audio_tone.h.

#include <algorithm>
#include <charconv> // from_chars: ariadne.limits.audio_tones
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cvc/ariadne/ariadne.h> // register_action_intrinsics
#include <cvc/ariadne/conference/audio_tone.h>
#include <cvc/ariadne/conference/room_media.h> // media_output
#include <cvc/core/app.h>
#include <cvc/media/voice_mixer.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/builtins.h>   // register_fn
#include <cvc/state/state_exec/exceptions.h> // dsl_error
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/types.h>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace se = cvc::state_exec;

namespace cvc {
namespace ariadne {
namespace conference {

namespace {

constexpr double kLeadS = 0.12;   // how far past now a tone is kept: a frame's gap and some
constexpr double kMaxFeedS = 0.5; // the most one call adds (a call after a stall restarts it)
constexpr double kRampS = 0.01;   // an on part's ramp in and out
constexpr double kStaleS = 1.0; // a tone not fed this long gives up its place (it ran dry long ago)
constexpr double kPi = 3.14159265358979323846;

std::string mixer_key(const std::string &key) { return "tone/" + key; }

// The app's tones: where each is in its cadence.
struct tone_registry {
  static constexpr const char *app_slot = "cvc.ariadne.audio-tone";
  struct tone {
    double start_s = 0.0;   // when it began, on its caller's clock
    double fed_s = 0.0;     // when it was last fed
    std::uint64_t made = 0; // frames pushed since then
  };
  std::mutex mu;
  std::map<std::string, tone> tones;
};

const se::value_t *dict_get(const std::vector<std::pair<std::string, se::value_t>> &d,
                            const std::string &k) {
  for (const auto &kv : d)
    if (kv.first == k)
      return &kv.second;
  return nullptr;
}

bool number(const se::value_t &v, double &out) {
  if (const double *d = std::get_if<double>(&v.v)) {
    out = *d;
    return true;
  }
  if (const std::int64_t *i = std::get_if<std::int64_t>(&v.v)) {
    out = static_cast<double>(*i);
    return true;
  }
  return false;
}

se::value_t fail(const std::string &msg) {
  return se::make_dict({{"ok", se::value_t(false)}, {"error", se::value_t(msg)}});
}

std::string key_arg(std::span<const se::value_t> args, const char *verb) {
  const std::string *k = args.empty() ? nullptr : std::get_if<std::string>(&args[0].v);
  if (!k)
    throw se::dsl_error("TypeError", std::string(verb) + ": KEY is a string");
  if (const std::string why = tone_key_problem(*k); !why.empty())
    throw se::dsl_error("ValueError", std::string(verb) + ": " + why);
  return *k;
}

// OPTS into SPEC; a TypeError or ValueError for one that is not a tone.
tone_spec parse_opts(std::span<const se::value_t> args) {
  tone_spec spec;
  if (args.size() < 2 || args[1].is_nil())
    return spec;
  const se::dict_ptr *dp = std::get_if<se::dict_ptr>(&args[1].v);
  if (!dp || !*dp)
    throw se::dsl_error("TypeError", "audio-tone: OPTS is a dict");
  const auto &opts = **dp;
  if (const se::value_t *hz = dict_get(opts, "hz")) {
    spec.hz.clear();
    double one = 0.0;
    if (number(*hz, one))
      spec.hz.push_back(one);
    else if (const se::list_ptr *lp = std::get_if<se::list_ptr>(&hz->v); lp && *lp)
      for (const se::value_t &v : **lp) {
        if (!number(v, one))
          throw se::dsl_error("TypeError", "audio-tone: hz is a number or a list of them");
        spec.hz.push_back(one);
      }
    else
      throw se::dsl_error("TypeError", "audio-tone: hz is a number or a list of them");
    if (spec.hz.empty() || spec.hz.size() > 4)
      throw se::dsl_error("ValueError", "audio-tone: hz is 1 to 4 frequencies");
    for (double f : spec.hz)
      if (!(f >= 20.0 && f <= 20000.0))
        throw se::dsl_error("ValueError", "audio-tone: each hz is from 20 to 20000");
  }
  const auto field = [&](const char *name, double lo, double hi, double scale, double &out) {
    if (const se::value_t *v = dict_get(opts, name)) {
      double x = 0.0;
      if (!number(*v, x))
        throw se::dsl_error("TypeError", std::string("audio-tone: ") + name + " is a number");
      if (!(x >= lo && x <= hi))
        throw se::dsl_error("ValueError", std::string("audio-tone: ") + name + " is from " +
                                              std::to_string(static_cast<int>(lo)) + " to " +
                                              std::to_string(static_cast<int>(hi)));
      out = x * scale;
    }
  };
  field("amp", 0.0, 1.0, 1.0, spec.amp);
  field("on_ms", 1.0, 60000.0, 0.001, spec.on_s);
  field("off_ms", 0.0, 60000.0, 0.001, spec.off_s);
  return spec;
}

// The tones an app plays at once: the tree setting ariadne.limits.audio_tones, 1 to
// kTonesSettingMax (anything else, 0 and unreadable values included, keeps kTonesMax), read on
// every new tone, as the action caps are. It is app-wide, outside
// any document's prefix: the host sets it, or a document's state: block (a leading / is the app
// root there), a local mount's too. A program's writes stay in its own subtree, and a sandboxed
// document seeds nothing at the app root, so neither can raise it. There is no "no limit": dead
// tones are reaped as a new one starts, but a bounded registry is what keeps a runaway document
// from growing the mixer.
std::size_t tones_max(cvc::app &app) {
  cvc::state *node = app.root().findDescendant("ariadne.limits.audio_tones");
  if (!node)
    return kTonesMax;
  const std::string v = node->value();
  std::size_t n = 0;
  const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
  if (v.empty() || ec != std::errc() || end != v.data() + v.size() || n < 1 || n > kTonesSettingMax)
    return kTonesMax;
  return n;
}

double steady_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

std::string tone_key_problem(const std::string &key) {
  if (key.empty())
    return "KEY is empty";
  if (key.size() > kToneKeyMax)
    return "KEY is at most " + std::to_string(kToneKeyMax) + " bytes";
  return std::string();
}

void render_tone(const tone_spec &spec, int rate, int channels, std::uint64_t start, std::size_t n,
                 float *out) {
  const double cycle = spec.on_s + spec.off_s;
  for (std::size_t i = 0; i < n; ++i) {
    const double t = static_cast<double>(start + i) / rate;
    const double pos = cycle > 0.0 ? std::fmod(t, cycle) : t;
    double env = 0.0;
    if (pos < spec.on_s) {
      env = 1.0;
      if (pos < kRampS)
        env = pos / kRampS;
      else if (spec.on_s - pos < kRampS)
        env = (spec.on_s - pos) / kRampS;
    }
    double s = 0.0;
    if (env > 0.0 && !spec.hz.empty()) {
      for (double f : spec.hz)
        s += std::sin(2.0 * kPi * f * t);
      s *= spec.amp * env / static_cast<double>(spec.hz.size());
    }
    for (int c = 0; c < channels; ++c)
      out[i * static_cast<std::size_t>(channels) + static_cast<std::size_t>(c)] =
          static_cast<float>(s);
  }
}

bool feed_tone(cvc::app &app, const std::string &key, const tone_spec &spec, double now_s,
               std::string &why) {
  const std::shared_ptr<media_output> out = media_output::for_app(app);
  if (!out->open()) {
    why = "no audio output here";
    return false;
  }
  tone_registry &reg = app.slot<tone_registry>();
  std::lock_guard<std::mutex> lk(reg.mu);
  cvc::voice_mixer &mixer = out->mixer();
  if (!reg.tones.count(key)) {
    // A new tone: first every tone not fed for a second gives up its place (the registry is the
    // app's, and a document that closed, a mounted application's, leaves its tones behind), so
    // no cap holds dead ones; then the cap.
    for (auto i = reg.tones.begin(); i != reg.tones.end();)
      if (i->second.fed_s < now_s - kStaleS) {
        mixer.remove(mixer_key(i->first));
        i = reg.tones.erase(i);
      } else {
        ++i;
      }
    if (reg.tones.size() >= tones_max(app)) {
      why = "too many tones playing";
      return false;
    }
  }
  auto [it, fresh] = reg.tones.try_emplace(key);
  tone_registry::tone &t = it->second;
  if (fresh)
    t.start_s = now_s;
  t.fed_s = now_s;
  const int rate = mixer.rate(), channels = mixer.channels();
  const double elapsed = now_s - t.start_s;
  // Behind now (its calls stopped a while, or a stall): on from now, in its cadence, after the
  // gap, which played as the buffer running dry.
  const auto now_frame = static_cast<std::uint64_t>(std::max(0.0, elapsed) * rate);
  if (t.made < now_frame)
    t.made = now_frame;
  const auto due = static_cast<std::uint64_t>(std::max(0.0, elapsed + kLeadS) * rate);
  if (due <= t.made)
    return true;
  const std::size_t n = static_cast<std::size_t>(
      std::min<std::uint64_t>(due - t.made, static_cast<std::uint64_t>(kMaxFeedS * rate)));
  std::vector<float> buf(n * static_cast<std::size_t>(channels));
  render_tone(spec, rate, channels, t.made, n, buf.data());
  mixer.push(mixer_key(key), buf.data(), buf.size(), now_s);
  t.made += n;
  return true;
}

std::size_t tones_playing(cvc::app &app) {
  tone_registry &reg = app.slot<tone_registry>();
  std::lock_guard<std::mutex> lk(reg.mu);
  return reg.tones.size();
}

void stop_tone(cvc::app &app, const std::string &key) {
  tone_registry &reg = app.slot<tone_registry>();
  {
    std::lock_guard<std::mutex> lk(reg.mu);
    if (reg.tones.erase(key) == 0)
      return;
  }
  media_output::for_app(app)->mixer().remove(mixer_key(key));
}

void register_audio_tone_intrinsics(cvc::app &app) {
  register_action_intrinsics(
      app, "cvc.ariadne.audio-tone",
      [&app](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(env, "audio-tone",
                                  [&app](std::span<const se::value_t> args) -> se::value_t {
                                    const std::string key = key_arg(args, "audio-tone");
                                    const tone_spec spec = parse_opts(args);
                                    std::string why;
                                    if (!feed_tone(app, key, spec, steady_s(), why))
                                      return fail("audio-tone: " + why);
                                    return se::make_dict({{"ok", se::value_t(true)}});
                                  });
        se::builtins::register_fn(env, "audio-tone-stop",
                                  [&app](std::span<const se::value_t> args) -> se::value_t {
                                    stop_tone(app, key_arg(args, "audio-tone-stop"));
                                    return se::make_dict({{"ok", se::value_t(true)}});
                                  });
      });
}

} // namespace conference
} // namespace ariadne
} // namespace cvc

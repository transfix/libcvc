/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <cstdint>
#include <cvc/ariadne/ariadne.h>              // register_action_intrinsics
#include <cvc/ariadne/conference/relay_links.h> // relay_link_media: OPTS' link:
#include <cvc/ariadne/conference/room_media.h>  // what a link sends
#include <cvc/ariadne/stream/audio_sources.h> // tone_source / gain_source / mix_source (the pure graph)
#include <cvc/ariadne/stream/muted_source.h> // muted_source (mic/cam on-off blanks frames at source)
#include <cvc/ariadne/stream/stream.h>
#include <cvc/ariadne/stream/synthetic_source.h>
#include <cvc/ariadne/stream_intrinsics.h> // cvc::ariadne::document_stream (the doc stream table)
#include <cvc/gl/ariadne/media_verbs.h>
#include <cvc/gl/playback/audio_output.h> // audio_output_spec (the owning player's sink spec)
#include <cvc/gl/playback/audio_stream_player.h> // the C++ core behind (stream-play-audio)
#include <cvc/state/state_exec/builtins.h>       // register_fn, environment
#include <cvc/state/state_exec/intrinsics.h>     // intrinsics_context, document_scope
#include <cvc/state/state_exec/types.h>          // value_t, make_dict, dict_ptr
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// jpeg_encode_source is turbojpeg-based, NOT SDL — the synthetic (hardware-free) camera path
// compresses with it too, so it must be visible without CVC_ENABLE_SDL (e.g. the no-SDL Windows
// build). Only the actual SDL device sources below are guarded.
#include <cvc/gl/capture/jpeg_encode_source.h> // jpeg (codec "mjpeg") video compression
#ifdef CVC_ENABLE_SDL
#include <cvc/gl/capture/audio_source.h>  // open_audio_capture (SDL3; the mic device path)
#include <cvc/gl/capture/camera_source.h> // open_camera (SDL3; the camera device path)
#endif

namespace se = cvc::state_exec;
namespace sx = cvc::ariadne::stream;

namespace cvc {
namespace gl {
namespace ariadne {

namespace {

// -------- small value_t helpers (local; the stream_intrinsics.cpp copies are in another TU's
// anonymous namespace and are not reachable here, exactly as stream_verbs.cpp notes) --------
se::value_t err(const std::string &msg) {
  return se::make_dict({{"ok", se::value_t(false)}, {"error", se::value_t(msg)}});
}
std::string as_str(const se::value_t &v) {
  if (const std::string *s = std::get_if<std::string>(&v.v))
    return *s;
  return std::string();
}
// A stream handle is EITHER the bare token string OR the (stream-open) dict (read its "token").
std::string handle_token(const se::value_t &v) {
  if (const std::string *s = std::get_if<std::string>(&v.v))
    return *s;
  if (const se::dict_ptr *dp = std::get_if<se::dict_ptr>(&v.v))
    if (*dp)
      for (const auto &kv : **dp)
        if (kv.first == "token")
          return as_str(kv.second);
  return std::string();
}
// Look up key `k` in a value_t that is a dict; null if `v` is not a dict or has no such key.
const se::value_t *dict_get(const se::value_t &v, const std::string &k) {
  if (const se::dict_ptr *dp = std::get_if<se::dict_ptr>(&v.v))
    if (*dp)
      for (const auto &kv : **dp)
        if (kv.first == k)
          return &kv.second;
  return nullptr;
}
long as_int(const se::value_t *v, long def) {
  if (v) {
    if (const std::int64_t *i = std::get_if<std::int64_t>(&v->v))
      return static_cast<long>(*i);
    if (const double *d = std::get_if<double>(&v->v))
      return static_cast<long>(*d);
  }
  return def;
}
double as_num(const se::value_t *v, double def) {
  if (v) {
    if (const double *d = std::get_if<double>(&v->v))
      return *d;
    if (const std::int64_t *i = std::get_if<std::int64_t>(&v->v))
      return static_cast<double>(*i);
  }
  return def;
}
// OPTS' `link:` H (ARIADNE_CALLS.md §3.2): a handle SCOPE's relay-open returned, or "relay" for
// its relay: block. Its media, which the verb sends or mutes on; null, with WHY, for a link SCOPE
// does not hold. With no `link:`, LINK is "" and the media null: the verb works as it always has,
// and sends nothing.
std::shared_ptr<cvc::ariadne::conference::room_media_client>
link_media(cvc::app &app, const std::string &scope, const se::value_t *opts, std::string &link,
           std::string &why) {
  const se::value_t *l = opts ? dict_get(*opts, "link") : nullptr;
  link = l ? as_str(*l) : std::string();
  if (link.empty())
    return nullptr;
  return cvc::ariadne::conference::relay_link_media(app, scope, link, why);
}
bool as_bool(const se::value_t *v, bool def) {
  if (v)
    if (const bool *b = std::get_if<bool>(&v->v))
      return *b;
  return def;
}

// Recursively build a PURE (SDL-free) audio frame_source from a graph SPEC dict — the composable
// audio family (roadmap §4a "a composable graph (mix/gain/tone)"):
//   { "mix"  [ SUB … ] }               -> mix_source  (sum of sub-graphs, clamped to [-1,1])
//   { "gain" { "gain" G "in" SUB } }   -> gain_source (scale a sub-graph by G)
//   { "tone" { "hz" F "amp" A } }      -> tone_source (a sine; the hardware-free reference)
//   anything else / nil                -> a default 440 Hz tone
// rate/ch/frames come from the caller (matched to the stream's open); every source here produces
// frames*ch*4 bytes. A device microphone is NOT built here — it is SDL/cvcGL and is handled at the
// top level of stream-capture-audio.
//
// A built graph pulls each chunk through one native call per mix/gain level on the producer
// thread (fill() calls its inputs' fill()), and frees itself the same way, so at most
// kMaxAudioGraphDepth mix/gain levels may nest. A deeper SPEC builds nothing and sets `too_deep`.
// `depth` is how many mix/gain levels are above `spec`.
constexpr int kMaxAudioGraphDepth = 64;
std::unique_ptr<sx::frame_source> build_audio_source(const se::value_t &spec, int rate, int ch,
                                                     int frames, bool &too_deep, int depth = 0) {
  if (depth > kMaxAudioGraphDepth) {
    too_deep = true;
    return nullptr;
  }
  if (const se::value_t *m = dict_get(spec, "mix")) {
    std::vector<std::unique_ptr<sx::frame_source>> ins;
    if (const se::list_ptr *lp = std::get_if<se::list_ptr>(&m->v))
      if (*lp)
        for (const se::value_t &e : **lp)
          if (std::unique_ptr<sx::frame_source> in =
                  build_audio_source(e, rate, ch, frames, too_deep, depth + 1))
            ins.push_back(std::move(in));
    if (ins.empty() || too_deep)
      return nullptr;
    return std::make_unique<sx::mix_source>(std::move(ins), rate, ch, frames);
  }
  if (const se::value_t *g = dict_get(spec, "gain")) {
    const se::value_t *in = dict_get(*g, "in");
    std::unique_ptr<sx::frame_source> inner =
        in ? build_audio_source(*in, rate, ch, frames, too_deep, depth + 1) : nullptr;
    if (!inner)
      return nullptr;
    return std::make_unique<sx::gain_source>(std::move(inner), ch, frames,
                                             static_cast<float>(as_num(dict_get(*g, "gain"), 1.0)));
  }
  // {tone {hz amp}}, or any other / nil spec -> a sine (the hardware-free default).
  const se::value_t *t = dict_get(spec, "tone");
  const double hz = as_num(t ? dict_get(*t, "hz") : nullptr, 440.0);
  const double amp = as_num(t ? dict_get(*t, "amp") : nullptr, 0.25);
  return std::make_unique<sx::tone_source>(rate, ch, frames, hz, amp);
}

// Per-document OWNED audio-player table (model B, like the core stream table): each
// (stream-play-audio) player lives in the calling document's se::document_scope and is torn down
// with it. Its slot is created on the first (stream-play-audio) — necessarily AFTER the stream
// table's slot, since a stream must be open first — so document_scope's LIFO teardown destroys the
// players BEFORE the streams: each player's dtor stops+joins its pump thread before the
// stream/channel it drains is closed, the one ordering audio_stream_player's threading needs.
constexpr const char *kAudioPlayerSlot = "cvc.gl.ariadne.audio-players";
struct audio_player_table {
  std::unordered_map<std::string, std::unique_ptr<cvc::gl::playback::audio_stream_player>> by_token;
};

} // namespace

double camera_capture_hz(double asked, double device_fps) {
  if (asked > 0.0)
    return asked;
  return device_fps > 0.0 ? device_fps : 30.0;
}

void register_media_intrinsics(cvc::app &app) {
  // A STATELESS provider under a key (see stream_verbs.cpp): it captures only each lane's
  // ictx.document and routes to that document's own stream table.
  const cvc::ariadne::ActionIntrinsicProvider provider = [&app](
                                                             std::shared_ptr<se::environment> env,
                                                             se::intrinsics_context &ictx) {
    se::document_scope *doc = ictx.document; // per-document owner; null on the init: lane
    const std::string scope = ictx.root_path; // whose links `link:` names
    se::builtins::register_fn(
        env, "stream-capture-camera",
        [doc, &app, scope](std::span<const se::value_t> args) -> se::value_t {
          if (!doc)
            return err("stream-capture-camera: no document scope (call from an action or resident "
                       "lane, not the load-time init: lane)");
          if (args.empty())
            return err("stream-capture-camera: expects (stream-capture-camera TOKEN [OPTS])");
          const std::string token = handle_token(args[0]);
          if (token.empty())
            return err("stream-capture-camera: TOKEN (a stream handle dict or token string) is "
                       "required");
          sx::stream *s = cvc::ariadne::document_stream(doc, token);
          if (!s)
            return err("stream-capture-camera: no open stream named '" + token +
                       "' in this document — call (stream-open) first");
          // `link: H`: the capture is sent on H as this member's camera (and nowhere without it).
          std::string link, why;
          const auto media =
              link_media(app, scope, args.size() >= 2 ? &args[1] : nullptr, link, why);
          if (!link.empty() && !media)
            return err("stream-capture-camera: link " + link + ": " + why);

          // OPTS (all optional): device index (<0 or absent -> synthetic), synthetic frame size
          // w/h, cadence hz, an explicit synthetic:#t override (used by headless tests), and the
          // JPEG quality (1-100, default 70) when jpeg:#t.
          long device = -1, w = 640, h = 480, quality = 70;
          double hz = 0.0; // none asked: a camera's own rate, else 30 (camera_capture_hz)
          bool synthetic = false, jpeg = false;
          if (args.size() >= 2) {
            device = as_int(dict_get(args[1], "device"), -1);
            w = as_int(dict_get(args[1], "w"), 640);
            h = as_int(dict_get(args[1], "h"), 480);
            hz = as_num(dict_get(args[1], "hz"), 0.0);
            synthetic = as_bool(dict_get(args[1], "synthetic"), false);
            jpeg =
                as_bool(dict_get(args[1], "jpeg"), false); // encode to JPEG (stream codec "mjpeg")
            quality = as_int(dict_get(args[1], "quality"), 70);
          }
          if (quality < 1 || quality > 100)
            return err("stream-capture-camera: 'quality' must be 1 to 100");
          if (w <= 0 || h <= 0)
            return err("stream-capture-camera: 'w' and 'h' must be positive");
          double used_hz = camera_capture_hz(hz, 0.0);

          std::unique_ptr<sx::frame_source> source;
          bool is_synth = true;
          if (device >= 0 && !synthetic) {
#ifdef CVC_ENABLE_SDL
            // Device path: open the camera and adopt its frame_source. open_camera() and the
            // resulting stream's teardown touch the SDL camera subsystem on this (owner/action)
            // thread — the same thread stream::close() runs on, so the contract holds.
            // Request the stream's own w/h/hz as a size budget. For the JPEG path (conference
            // video), native_aspect=true so the camera's frames keep the device's native aspect
            // ratio within that budget (a portrait phone camera stays portrait, not stretched to w
            // x h) and the MJPEG self-describes the real size; for a raw rgba stream the frames are
            // stretched to exactly w x h to match the fixed-size slab. getUserMedia's delivered
            // size is unknown up front (it resolves asynchronously), so the fit is computed per
            // frame.
            cvc::gl::capture::camera_open cam =
                cvc::gl::capture::open_camera(static_cast<int>(device), static_cast<int>(w),
                                              static_cast<int>(h), hz, /*native_aspect=*/jpeg);
            if (!cam.source)
              return err("stream-capture-camera: could not open camera device " +
                         std::to_string(device) + " (no such device, or permission not granted)");
            source = std::move(cam.source);
            used_hz = camera_capture_hz(hz, cam.fps);
            is_synth = false;
#else
            return err("stream-capture-camera: device capture needs CVC_ENABLE_SDL in this build — "
                       "pass synthetic:#t for a hardware-free source");
#endif
          } else {
            // Synthetic path (hardware-free, the headless/CI source): a moving rgba8 test pattern
            // sized w x h. It MUST match the stream's open w/h, or start_producer rejects it below.
            source = std::make_unique<sx::synthetic_source>(static_cast<int>(w),
                                                            static_cast<int>(h), used_hz);
          }

          // Mute gate (stream-set-muted): blank the rgba8 frames while this stream is muted.
          // Wrapped BEFORE the JPEG encoder so a muted frame is zeroed rgba that encodes to a black
          // JPEG.
          source = std::make_unique<sx::muted_source>(std::move(source), s->mute_flag());

          // Compress to JPEG when requested — the publisher side of conference video compression
          // (see jpeg_encode_source). The stream must be opened with codec "mjpeg" and a byte slab
          // >= the inner rgba8 size; the subscriber's stream_view decodes it.
          if (jpeg)
            source = std::make_unique<cvc::gl::capture::jpeg_encode_source>(
                std::move(source), static_cast<int>(w), static_cast<int>(h),
                static_cast<int>(quality));

          // Sent on the link first: a stream that takes no more subscribers is refused before it
          // starts.
          if (media && !media->publish("camera", token, &why))
            return err("stream-capture-camera: link " + link + ": " + why);
          // Attach + start the producer thread on this (owner) thread. start_producer replaces any
          // existing producer (old stopped+joined first) and is a no-op if the source is unsized or
          // its frame_bytes exceed the stream's slab (a w/h mismatch with the open) — a bad source
          // then simply produces nothing rather than corrupting the pool.
          s->start_producer(std::move(source), used_hz);
          return se::make_dict({{"ok", se::value_t(true)},
                                {"token", se::value_t(token)},
                                {"synthetic", se::value_t(is_synth)},
                                {"hz", se::value_t(used_hz)},
                                {"link", se::value_t(link)}});
        });

    se::builtins::register_fn(
        env, "stream-capture-audio",
        [doc, &app, scope](std::span<const se::value_t> args) -> se::value_t {
          if (!doc)
            return err("stream-capture-audio: no document scope (call from an action or resident "
                       "lane, not the load-time init: lane)");
          if (args.empty())
            return err("stream-capture-audio: expects (stream-capture-audio TOKEN [SPEC])");
          const std::string token = handle_token(args[0]);
          if (token.empty())
            return err("stream-capture-audio: TOKEN (a stream handle dict or token string) is "
                       "required");
          sx::stream *s = cvc::ariadne::document_stream(doc, token);
          if (!s)
            return err("stream-capture-audio: no open stream named '" + token +
                       "' in this document — call (stream-open) first");
          // `link: H`: the capture is sent on H as this member's mic (and nowhere without it).
          std::string link, why;
          const auto media =
              link_media(app, scope, args.size() >= 2 ? &args[1] : nullptr, link, why);
          if (!link.empty() && !media)
            return err("stream-capture-audio: link " + link + ": " + why);

          // SPEC (optional dict): the audio format rate/ch/frames (match the stream's open) plus a
          // SOURCE selector — a top-level device index (an SDL mic), else a pure tone/gain/mix
          // graph (build_audio_source). A nil / sourceless SPEC yields a 440 Hz tone (headless
          // default).
          const se::value_t *spec = args.size() >= 2 ? &args[1] : nullptr;
          long rate = 48000, chn = 1, frames = 1024, device = -1;
          if (spec) {
            rate = as_int(dict_get(*spec, "rate"), 48000);
            chn = as_int(dict_get(*spec, "ch"), 1);
            frames = as_int(dict_get(*spec, "frames"), 1024);
            device = as_int(dict_get(*spec, "device"), -1);
          }
          if (rate < 1 || chn < 1 || frames < 1)
            return err("stream-capture-audio: 'rate', 'ch' and 'frames' must be positive");

          std::unique_ptr<sx::frame_source> source;
          bool is_device = false;
          if (device >= 0) {
#ifdef CVC_ENABLE_SDL
            // Device path: an SDL recording device. open_audio_capture()/teardown touch the SDL
            // audio subsystem on this (owner/action) thread — the thread stream::close() runs on.
            cvc::gl::capture::audio_capture_spec req;
            req.sample_rate = static_cast<int>(rate);
            req.channels = static_cast<int>(chn);
            req.frames_per_chunk = static_cast<int>(frames);
            req.device_index = static_cast<int>(device);
            cvc::gl::capture::audio_capture_open mic = cvc::gl::capture::open_audio_capture(req);
            if (!mic.source)
              return err("stream-capture-audio: could not open audio device " +
                         std::to_string(device) + " (no such device, or open failed)");
            source = std::move(mic.source);
            rate = mic.sample_rate; // adopt the device's actual format for the cadence
            chn = mic.channels;
            frames = mic.frames_per_chunk;
            is_device = true;
#else
            return err("stream-capture-audio: device capture needs CVC_ENABLE_SDL in this build — "
                       "pass a tone/gain/mix graph for a hardware-free source");
#endif
          } else {
            bool too_deep = false;
            source = build_audio_source(spec ? *spec : se::value_t(), static_cast<int>(rate),
                                        static_cast<int>(chn), static_cast<int>(frames), too_deep);
            if (too_deep)
              return err("stream-capture-audio: the audio graph nests mix/gain more than " +
                         std::to_string(kMaxAudioGraphDepth) + " levels deep");
          }
          if (!source)
            return err("stream-capture-audio: empty or invalid audio graph");

          // Chunk cadence: sample_rate / frames_per_chunk pulls per second (the natural audio
          // rate). The source's frame_bytes (frames*ch*4) MUST match the stream's open bytes, else
          // start_producer rejects it (the frames then never flow).
          // Mute gate (stream-set-muted): blank the f32 chunks while muted = silence.
          source = std::make_unique<sx::muted_source>(std::move(source), s->mute_flag());
          const double hz = static_cast<double>(rate) / static_cast<double>(frames);
          // Sent on the link first, as the camera is.
          if (media && !media->publish("mic", token, &why))
            return err("stream-capture-audio: link " + link + ": " + why);
          s->start_producer(std::move(source), hz);
          return se::make_dict({{"ok", se::value_t(true)},
                                {"token", se::value_t(token)},
                                {"link", se::value_t(link)},
                                {"device", se::value_t(is_device)},
                                {"rate", se::value_t(static_cast<std::int64_t>(rate))},
                                {"ch", se::value_t(static_cast<std::int64_t>(chn))},
                                {"frames", se::value_t(static_cast<std::int64_t>(frames))}});
        });

    se::builtins::register_fn(
        env, "stream-play-audio", [doc](std::span<const se::value_t> args) -> se::value_t {
          if (!doc)
            return err(
                "stream-play-audio: no document scope (call from an action or resident lane, "
                "not the load-time init: lane)");
          if (args.empty())
            return err("stream-play-audio: expects (stream-play-audio TOKEN [OPTS])");
          const std::string token = handle_token(args[0]);
          if (token.empty())
            return err(
                "stream-play-audio: TOKEN (a stream handle dict or token string) is required");
          sx::stream *s = cvc::ariadne::document_stream(doc, token);
          if (!s)
            return err("stream-play-audio: no open stream named '" + token +
                       "' in this document — call (stream-open) first");

          // OPTS (optional dict): the playback device format. Defaults 48 kHz stereo; SDL converts
          // the stream's f32 chunks to the device. `device` selects a non-default output endpoint.
          // (The player subscribes a depth-8 ring, so the stream wants subscriber_depth >= 8 for
          // playback to attach — otherwise the pool cannot cover it and nothing is pumped.)
          cvc::gl::playback::audio_output_spec spec;
          if (args.size() >= 2) {
            spec.sample_rate =
                static_cast<int>(as_int(dict_get(args[1], "rate"), spec.sample_rate));
            spec.channels = static_cast<int>(as_int(dict_get(args[1], "ch"), spec.channels));
            spec.device_index = static_cast<int>(as_int(dict_get(args[1], "device"), -1));
          }

          // Own the player in THIS document's player table. Stop+drop any existing player for this
          // token FIRST so the new one never briefly double-subscribes the stream.
          audio_player_table *pt = doc->slot<audio_player_table>(kAudioPlayerSlot);
          if (!pt)
            return err("stream-play-audio: internal: audio-player slot unavailable");
          pt->by_token.erase(token);
          auto player = std::make_unique<cvc::gl::playback::audio_stream_player>(*s, spec);
          const bool playing = player->playing(); // false with no SDL / no device (drains silently)
          pt->by_token[token] = std::move(player);
          return se::make_dict({{"ok", se::value_t(true)},
                                {"token", se::value_t(token)},
                                {"playing", se::value_t(playing)}});
        });

    // (stream-set-muted TOKEN BOOL) -> { ok token muted }. Mute/unmute a captured stream in place:
    // the attached source is a muted_source bound to the stream's mute_flag(), so this just flips
    // the atomic. A muted producer keeps publishing but its frames are blanked (silence for f32
    // audio, a black JPEG for mjpeg video) — peers stay subscribed and the cadence is unchanged.
    // The UX mic/cam on-off toggles call this; unknown/closed tokens return { ok #f error }.
    se::builtins::register_fn(
        env, "stream-set-muted",
        [doc, &app, scope](std::span<const se::value_t> args) -> se::value_t {
          if (!doc)
            return err(
                "stream-set-muted: no document scope (call from an action or resident lane)");
          if (args.size() < 2)
            return err("stream-set-muted: expects (stream-set-muted TOKEN BOOL [OPTS])");
          const std::string token = handle_token(args[0]);
          if (token.empty())
            return err(
                "stream-set-muted: TOKEN (a stream handle dict or token string) is required");
          sx::stream *s = cvc::ariadne::document_stream(doc, token);
          if (!s)
            return err("stream-set-muted: no open stream named '" + token +
                       "' in this document — call (stream-open) first");
          const bool m = as_bool(&args[1], false);
          // `link: H`: on H too, the camera's video.off, or the mic's chunks not sent.
          std::string link, why;
          const auto media =
              link_media(app, scope, args.size() >= 3 ? &args[2] : nullptr, link, why);
          if (!link.empty() && !media)
            return err("stream-set-muted: link " + link + ": " + why);
          if (media && !media->mute(token, m))
            return err("stream-set-muted: '" + token + "' is not sent on link " + link);
          s->set_muted(m);
          return se::make_dict({{"ok", se::value_t(true)},
                                {"token", se::value_t(token)},
                                {"muted", se::value_t(m)},
                                {"link", se::value_t(link)}});
        });
  };
  cvc::ariadne::register_action_intrinsics(app, "cvc.gl.media-verbs", provider);
  // ARIADNE_SHELL_SH17.md SH17d-7c: the streams of an application that quit, whose process stopped
  // or whose mount closed, go (close_scope_streams); each one's player first, its pump joined and
  // its sound device closed, before the stream it drains. The host thread, as these verbs run.
  cvc::ariadne::add_stream_closer(
      app, kAudioPlayerSlot, [](se::document_scope *doc, const std::vector<std::string> &tokens) {
        if (audio_player_table *pt =
                doc ? doc->slot<audio_player_table>(kAudioPlayerSlot) : nullptr)
          for (const std::string &token : tokens)
            pt->by_token.erase(token);
      });
}

} // namespace ariadne
} // namespace gl
} // namespace cvc

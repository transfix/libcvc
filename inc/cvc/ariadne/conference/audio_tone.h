/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_ARIADNE_CONFERENCE_AUDIO_TONE_H__
#define __CVC_ARIADNE_CONFERENCE_AUDIO_TONE_H__

// A cadenced tone played through the app's one output (room_media.h's media_output), as a voice
// is: a call's ring (call.ari's call_incoming, ARIADNE_CALLS.md §5). It only plays: nothing of it
// is captured or sent.
//
//   (audio-tone KEY [OPTS])  plays KEY's tone on, from its first call, topping it up to just ahead
//                            of now: call it from on_tick while it should sound, and it runs dry
//                            (fades out) by itself soon after the calls stop. OPTS: hz (440, or a
//                            list of them, mixed), amp (0.15), on_ms (1000) and off_ms (2000), the
//                            cadence. Returns { ok #t }, or { ok #f error } where the host has no
//                            audio output (ari in a terminal), or where the app's cap of tones is
//                            already playing (an existing KEY always tops up; a tone not fed for a
//                            second gives up its place). The cap is the tree setting
//                            ariadne.limits.audio_tones, 1 to kTonesSettingMax (anything else keeps
//                            kTonesMax): the host sets it, or a document's state: block
//                            (/ariadne.limits.audio_tones: 8), a local mount's too; a sandboxed
//                            document seeds nothing at the app root, so it can't. KEY is at most
//                            kToneKeyMax bytes (a ValueError past it): a document cannot grow the
//                            app's tones, or the mixer, without bound.
//   (audio-tone-stop KEY)    stops it at once. Returns { ok #t }.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace ariadne {
namespace conference {

constexpr std::size_t kToneKeyMax = 64; // a tone's KEY, in bytes
constexpr std::size_t kTonesMax = 4;    // the tones an app plays at once, by default
constexpr std::size_t kTonesSettingMax = 64; // ... and at most, whatever its setting

// Why KEY can't name a tone ("" when it can): empty, or longer than kToneKeyMax.
std::string tone_key_problem(const std::string &key);

struct tone_spec {
  std::vector<double> hz{440.0};
  double amp = 0.15;
  double on_s = 1.0;
  double off_s = 2.0;
};

// N frames of SPEC from frame START (counted from the tone's start) at RATE, each frame CHANNELS
// equal samples, into OUT (N * CHANNELS floats). Its on parts ramp in and out over 10 ms.
void render_tone(const tone_spec &spec, int rate, int channels, std::uint64_t start, std::size_t n,
                 float *out);

// Play KEY's tone in APP's output up to NOW_S (seconds, steady_clock's) and a little past it,
// starting it if it is new; false, with WHY, where the output has no device, or where KEY is new
// and the app's cap of tones (ariadne.limits.audio_tones, kTonesMax by default) are playing. A new
// KEY first reaps every tone not fed for a second: it leaves the registry and the mix.
bool feed_tone(cvc::app &app, const std::string &key, const tone_spec &spec, double now_s,
               std::string &why);
// How many tones APP holds (for tests).
std::size_t tones_playing(cvc::app &app);
// Stop KEY's tone: it leaves the mix at once.
void stop_tone(cvc::app &app, const std::string &key);

// (audio-tone ...) and (audio-tone-stop ...) for APP's documents.
void register_audio_tone_intrinsics(cvc::app &app);

} // namespace conference
} // namespace ariadne
} // namespace cvc

#endif

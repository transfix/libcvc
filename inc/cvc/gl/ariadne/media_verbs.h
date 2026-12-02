/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_GL_ARIADNE_MEDIA_VERBS_H__
#define __CVC_GL_ARIADNE_MEDIA_VERBS_H__

// Conference roadmap §4a — the cvcGL MEDIA DSL verbs: local capture/playback that attach a
// producer (or, later, a playback sink) to an ALREADY-OPEN cvc::ariadne::stream. They wrap
// already-merged C++ (SDL camera/mic capture, the audio playback sink), so they live in cvcGL, and
// are registered like (gl-bind-stream): one KEYED, STATELESS register_action_intrinsics provider
// per app that resolves the calling document from ictx.document and attaches to that
// document's streams (opened via the CORE (stream-open) verb, cvc::ariadne::register_stream_
// intrinsics). Registering is opt-in; a conference host calls register_stream_intrinsics +
// register_gl_stream_intrinsics + register_media_intrinsics together.
//
//   (stream-capture-camera TOKEN [OPTS]) -> { "ok" #t "token" "synthetic" "hz" }
//                                           (or { "ok" #f "error" })
//       OPTS = dict { "device" int, "w" int, "h" int, "hz" num, "synthetic" bool }
//     Attach a frame producer to TOKEN's open VIDEO stream. A real camera (SDL3, CVC_ENABLE_SDL)
//     when `device` >= 0; a hardware-free moving-test-pattern synthetic_source otherwise —
//     `synthetic:#t`, a negative/absent `device`, or an SDL-less build. `w`/`h` size the SYNTHETIC
//     frames and MUST match the stream's open w/h (a camera dictates its own; the stream was sized
//     to it) — a mismatch is rejected by stream::start_producer (the frame then never flows). `hz`
//     is the producer cadence (default 30; a camera's own fps is used when `hz` is omitted).
//
//   (stream-capture-audio TOKEN [SPEC]) -> { "ok" #t "token" "device" "rate" "ch" "frames" }
//       SPEC = dict { "rate" "ch" "frames" (match the stream's open) + a SOURCE: "device" int (an
//       SDL recording device / mic, CVC_ENABLE_SDL), OR a pure, hardware-free graph of
//       "tone" {hz amp} / "gain" {gain in} / "mix" [SUB …]; a nil / sourceless SPEC = a 440 Hz
//       tone (the headless/CI default) }
//     Attach an audio producer to TOKEN's open AUDIO stream (codec "f32"). The chunk cadence is the
//     stream's rate/frames; rate/ch/frames MUST match the open or start_producer rejects it.
//
//   (stream-play-audio TOKEN [OPTS]) -> { "ok" #t "token" "playing" }
//       OPTS = dict { "rate" "ch" (the playback device format, default 48 kHz stereo), "device" int
//       }
//     Subscribe TOKEN's open AUDIO stream and pump its f32 chunks to a speaker sink on a pump
//     thread (audio_stream_player, #634). With no SDL / no device the player is a graceful no-op —
//     it still DRAINS the stream so it never backs up, and "playing" is #f. The player subscribes a
//     depth-8 ring, so open the stream with subscriber_depth >= 8 for playback to attach. Owned by
//     the document and torn down (pump stopped + joined) before the stream, via document_scope's
//     LIFO.
//
// TOKEN is the handle (stream-open) returned (a dict carrying "token", or the bare token string).
// The verb NEVER opens a stream ((stream-open) does) and owns no producer beyond the stream's own
// (start_producer's thread is joined by stream::close()/teardown). It runs on the action/resident
// lane (it needs ictx.document); the load-time init: lane fails cleanly. Calling it again on the
// same stream REPLACES the producer (start_producer stops+joins the old one first).

namespace cvc {
class app;
namespace gl {
namespace ariadne {

// Register the media verb provider on `app`, under a key (like register_gl_stream_intrinsics): a
// second host on the same app replaces it rather than adding a duplicate, and it registers again
// after a clear_action_intrinsics(app). The provider is STATELESS (captures only each lane's
// ictx.document) and needs no teardown.
void register_media_intrinsics(cvc::app &app);

// The cadence (stream-capture-camera) runs its producer at: `asked`, its `hz` option, when above 0;
// else the camera's own rate, `device_fps`, when it reports one; else 30. A synthetic source has no
// rate of its own (`device_fps` 0).
double camera_capture_hz(double asked, double device_fps);

} // namespace ariadne
} // namespace gl
} // namespace cvc

#endif // __CVC_GL_ARIADNE_MEDIA_VERBS_H__

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_MEDIA_PLAYER_H__
#define __CVC_MEDIA_PLAYER_H__

// cvcMedia's player for Ariadne's video: and audio: widgets (docs/ARIADNE.md §5.13): FFmpeg demuxes
// and decodes (libavformat, libavcodec), frames are scaled to the widget's box (libswscale) and
// sound is resampled to 48 kHz stereo f32 (libswresample) and played through SDL3's audio
// subsystem (cvc::media::playback::audio_output). Sound is the clock; with no sound (no audio
// stream, no device, muted is still sound) the wall clock is.
//
// It is two parts (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6, SH17d-7): a presenter, which keeps the
// clock on the device, queues the pictures and shows the one due, and a feed, which decodes
// (cvc/ariadne/media_feed.h). make_ffmpeg_player's feed is cvcMedia's FFmpeg decoder in this
// process (cvc/media/decoder.h); make_feed_player takes any, so a sandbox process can decode and
// this process present. A source whose widget's application runs in a process of its own carries
// that process's route (PlayerSource::feed, SH17d-7b): its player presents what the process decodes
// (ari-sandbox-media's FFmpeg) and never decodes it here.
//
// FFmpeg is linked as shared libraries (cvcpkg's ffmpeg-lgpl: LGPL-2.1, the decoders only), so
// the LGPL's terms are kept by dynamic linking; cvcMedia itself is LGPL-2.1 like libcvc. Without
// FFmpeg in the build, have_ffmpeg_player() is false and register_ariadne_player() registers
// nothing (the widgets then say `unsupported`).
//
// The source is fetched whole first (ariadne::media::fetch_bytes: the host's network policy and
// credentials, file://, cvc://, state://), at most 64 MiB, and read from memory.

#include <cvc/ariadne/media_feed.h>
#include <cvc/ariadne/media_player.h>
#include <memory>

namespace cvc {
namespace media {

// Whether this cvcMedia was built with FFmpeg.
bool have_ffmpeg_player();

// Make cvcMedia's player the one `app`'s Ariadne video: and audio: widgets use
// (ariadne::media::register_player_factory). Returns false, registering nothing, without FFmpeg.
// ari-media and arigl call it at setup.
bool register_ariadne_player(cvc::app &app);

struct PlayerOptions {
  bool audio = true; // play sound through SDL3 (false: decode and time it, play nothing: tests)
};

// A player for `src` (null without FFmpeg, unless src.feed routes it elsewhere: then its feed's).
// Construct and use it on one thread (the frame thread): SDL's audio device is opened and closed
// there, as SDL wants.
std::unique_ptr<cvc::ariadne::media::Player>
make_ffmpeg_player(const cvc::ariadne::media::PlayerSource &src, const PlayerOptions &opt = {});

// A player for `src` that plays what `feed` decodes: it fetches the source as `src` says, hands
// the feed the bytes, and presents what comes back on this process's sound device and clock. On
// one thread, as make_ffmpeg_player's. A null feed fails, saying there is no decoder.
std::unique_ptr<cvc::ariadne::media::Player>
make_feed_player(const cvc::ariadne::media::PlayerSource &src, const PlayerOptions &opt,
                 std::unique_ptr<cvc::ariadne::media::MediaFeed> feed);

} // namespace media
} // namespace cvc

#endif // __CVC_MEDIA_PLAYER_H__

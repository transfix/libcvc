/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_MEDIA_DECODER_H__
#define __CVC_MEDIA_DECODER_H__

// cvcMedia's FFmpeg decoder (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6, SH17d-7): a whole media file
// in memory, demuxed and decoded (libavformat, libavcodec), its pictures scaled to fit a box as
// RGBA (libswscale) and its sound resampled to 48 kHz stereo float (libswresample), each with its
// time. No sound device, no SDL, no thread of its own: the presenter that plays what it decodes
// (cvc/media/player.h) keeps the clock and the device. So a process with no audio device (a
// sandbox process, which decodes for the shell) can link it alone: the cvcMediaDecode library is
// this file, cvc and FFmpeg.
//
// Without FFmpeg in the build have_media_decoder() is false and open() fails, saying so.

#include <cvc/ariadne/media_feed.h>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
namespace media {

// Whether this build decodes with FFmpeg.
bool have_media_decoder();

// Load what decoding needs now, not at the first open (SH17e): FFmpeg's libraries, which Windows
// builds load on first use, and its log level. ari-sandbox-media calls it before it is confined,
// when it can no longer load a library. Nothing without FFmpeg.
void warm_up_media_decoder();

// One media file being decoded. Use it on one thread.
class media_decoder {
public:
  // Opens `bytes`, a whole media file, for what `opt` asks: video, audio or both, the pictures
  // fit to its box. Null, with `why` in a few words for the widget, when it cannot.
  static std::unique_ptr<media_decoder>
  open(std::string bytes, const cvc::ariadne::media::FeedOptions &opt, std::string &why);
  ~media_decoder();
  media_decoder(const media_decoder &) = delete;
  media_decoder &operator=(const media_decoder &) = delete;

  double duration() const; // seconds; 0 when the file does not say
  bool has_video() const;  // pictures will come
  bool has_audio() const;  // sound will come (an audio stream this build decodes and resamples)

  // The pictures from now on fit this box (never scaled up; 0: as decoded).
  void set_box(int w, int h);
  // Decodes the next packet; its pictures and sound are appended. `drop_before` > 0: what comes
  // before it is dropped. False at the end of the file, both decoders drained.
  bool step(std::vector<cvc::ariadne::media::FeedPicture> &pictures,
            std::vector<cvc::ariadne::media::FeedSound> &sound, double drop_before = 0.0);
  // Goes to the key frame at or before `seconds`, the decoders flushed.
  void seek(double seconds);

private:
  struct impl;
  explicit media_decoder(std::unique_ptr<impl> m);
  std::unique_ptr<impl> m_;
};

// The feed a player in this process plays from (cvc/ariadne/media_feed.h): a media_decoder here.
// Without FFmpeg, one whose open() fails, saying so.
std::unique_ptr<cvc::ariadne::media::MediaFeed> make_decoder_feed();

} // namespace media
} // namespace cvc

#endif // __CVC_MEDIA_DECODER_H__

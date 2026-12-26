/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc/media/speech_decoder.h: the speech service's audio_decoder over media_decoder.

#include <cvc/ariadne/media_feed.h>
#include <cvc/ariadne/speech/speech.h>
#include <cvc/media/decoder.h>
#include <cvc/media/speech_decoder.h>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
namespace media {

namespace {

namespace am = cvc::ariadne::media;
namespace sp = cvc::ariadne::speech;

class ffmpeg_audio_decoder : public sp::audio_decoder {
public:
  explicit ffmpeg_audio_decoder(std::unique_ptr<media_decoder> d) : _d(std::move(d)) {}

  bool step(std::vector<float> &out) override {
    std::vector<am::FeedPicture> pictures; // none: opened for sound only
    std::vector<am::FeedSound> sound;
    const bool more = _d->step(pictures, sound);
    for (const am::FeedSound &s : sound) {
      const std::size_t frames = s.samples.size() / am::kFeedChannels;
      const std::vector<float> mono = sp::to_mono(s.samples.data(), frames, am::kFeedChannels);
      out.insert(out.end(), mono.begin(), mono.end());
    }
    return more;
  }
  int rate() const override { return am::kFeedRate; }
  double duration() const override { return _d->duration(); }

private:
  std::unique_ptr<media_decoder> _d;
};

} // namespace

bool register_speech_decoder(cvc::app &app) {
  if (!have_media_decoder())
    return false;
  sp::speech_service::for_app(app).set_decoder(
      [](std::string bytes, std::string &why) -> std::unique_ptr<sp::audio_decoder> {
        am::FeedOptions opt;
        opt.video = false; // the sound alone: a video's pictures are not decoded
        opt.audio = true;
        std::unique_ptr<media_decoder> d = media_decoder::open(std::move(bytes), opt, why);
        if (!d)
          return nullptr;
        if (!d->has_audio()) {
          why = "it has no sound this host can decode";
          return nullptr;
        }
        return std::make_unique<ffmpeg_audio_decoder>(std::move(d));
      });
  return true;
}

} // namespace media
} // namespace cvc

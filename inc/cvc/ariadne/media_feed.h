/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// media_feed.h — what a player shows and plays, decoded somewhere: timed pictures and timed sound
// (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6, SH17d-7: decode there, present here).
//
// A player (media_player.h) is a presenter and a feed. The presenter keeps the clock on the
// host's own sound device, queues the pictures and shows the one due, and answers the Player's
// calls; the feed demuxes and decodes. cvcMedia's FFmpeg decoder is a feed in the same process
// (cvc/media/decoder.h); a sandbox process's decoder is one across its pipe (sandbox_players.h,
// SH17d-7b). The presenter
// fetches the source as the widget's principal (media.h fetch_bytes) and hands the feed its
// bytes, so a feed reads no file and no network of its own.
//
// A feed is driven from one thread, the presenter's own: open, then steps, seeks and new boxes
// in any order, then destruction. cancel() is the exception: any thread, while a call may be
// waiting, so a player that is going does not wait on a feed that is.

#ifndef CVC_ARIADNE_MEDIA_FEED_H
#define CVC_ARIADNE_MEDIA_FEED_H

#include <cvc/image/image.h>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {
namespace media {

// The sound a feed gives: interleaved float PCM at this rate and channel count.
inline constexpr int kFeedRate = 48000;
inline constexpr int kFeedChannels = 2;

// What the presenter asks a feed for.
struct FeedOptions {
  bool video = true; // pictures (false: an audio: widget, sound only)
  bool audio = true; // sound (false: a silent picture, no sound stream at all)
  int box_w = 0;     // the pictures are scaled to fit this box, never up (0: as decoded)
  int box_h = 0;
};

// What an opened feed has.
struct FeedOpened {
  double duration = 0.0; // seconds; 0 when not known
  bool video = false;    // pictures will come
  bool audio = false;    // sound will come
};

// A picture (RGBA8) and when it shows, in the media's seconds.
struct FeedPicture {
  cvc::image image;
  double pts = 0.0;
};

// Sound and when its first sample plays (negative: right after the last sound given).
struct FeedSound {
  std::vector<float> samples; // kFeedChannels interleaved, at kFeedRate
  double pts = -1.0;
};

class MediaFeed {
public:
  virtual ~MediaFeed() = default;
  // Opens a whole media file. False, with `why` in a few words for the widget, when it cannot.
  virtual bool open(std::string bytes, const FeedOptions &opt, FeedOpened &opened,
                    std::string &why) = 0;
  // Decodes on: what it makes is appended to `pictures` and `sound`. `drop_before` > 0: what
  // comes before it is dropped (after a seek). False at the end of the media, all of it given, or
  // once it has failed (failure()). True with nothing given: nothing came yet (a feed across a
  // pipe waits a moment for it, then returns, so the presenter can see a seek or a pause).
  virtual bool step(std::vector<FeedPicture> &pictures, std::vector<FeedSound> &sound,
                    double drop_before) = 0;
  // Goes to `seconds`: the next step decodes from the key frame at or before it.
  virtual void seek(double seconds) = 0;
  // The pictures from now on fit this box.
  virtual void set_box(int w, int h) = 0;
  // The player is going: a call waiting returns as soon as it can. Any thread.
  virtual void cancel() {}
  // Why it can give no more though the media may have more, once a step returned false for it
  // (its process stopped, what it sent was refused); "" while it has not failed.
  virtual std::string failure() const { return std::string(); }
};

} // namespace media
} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_MEDIA_FEED_H

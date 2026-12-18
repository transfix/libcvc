/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvcMedia's player: a presenter (the clock on SDL3's sound device, the pictures queued and the
// one due shown) that plays what a feed decodes. See inc/cvc/media/player.h.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <cvc/ariadne/media.h> // fetch_bytes: the host's network policy, credentials and cache
#include <cvc/media/decoder.h>
#include <cvc/media/playback/audio_output.h>
#include <cvc/media/player.h>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace cvc {
namespace media {

namespace am = cvc::ariadne::media;

bool have_ffmpeg_player() { return have_media_decoder(); }

namespace {

using clock_type = std::chrono::steady_clock;

constexpr int kOutRate = am::kFeedRate;
constexpr int kOutChannels = am::kFeedChannels;
constexpr double kAudioAhead = 0.25; // seconds of sound queued ahead of the device
constexpr std::size_t kFramesAhead = 6;

// What the presenting thread and the frame thread share, under `mu`.
struct Shared {
  std::mutex mu;
  std::condition_variable cv;
  am::PlayerState state = am::PlayerState::Loading;
  std::string error;
  double duration = 0.0;
  bool want_play = false;
  bool muted = false;
  bool loop = false;     // at the end: start again (set_loop)
  double seek_to = -1.0; // a seek asked for, not yet done
  bool quit = false;
  // Pictures decoded ahead, by time; the one on screen.
  struct Pic {
    cvc::image img;
    double pts = 0.0;
  };
  std::deque<Pic> pics;
  cvc::image shown;
  long shown_gen = 0;
  double shown_pts = -1.0;
  // The clock: `base_pts` at `base_time` while running; frozen at `base_pts` while not.
  bool clock_running = false;
  double base_pts = 0.0;
  clock_type::time_point base_time;
  // Sound: the presenting thread asks for a device; the frame thread opens it (SDL wants that) and
  // hands it over; the frame thread closes it too, after the presenting thread has stopped.
  bool need_sink = false;
  bool sink_tried = false;
  std::shared_ptr<playback::audio_output> sink;
  double audio_end_pts = -1.0; // the time just after the last sample handed to the sink

  double clock() const { // under mu
    if (!clock_running)
      return base_pts;
    if (sink && audio_end_pts >= 0.0) {
      const double queued =
          static_cast<double>(sink->queued_bytes()) / (sizeof(float) * kOutChannels * kOutRate);
      return std::max(0.0, audio_end_pts - queued);
    }
    return base_pts + std::chrono::duration<double>(clock_type::now() - base_time).count();
  }
  void run_clock(double at) { // under mu
    base_pts = at;
    base_time = clock_type::now();
    clock_running = true;
  }
  void stop_clock() { // under mu
    base_pts = clock();
    clock_running = false;
  }
};

class FeedPlayer : public am::Player {
public:
  FeedPlayer(const am::PlayerSource &src, const PlayerOptions &opt,
             std::unique_ptr<am::MediaFeed> feed)
      : src_(src), box_w_(src.frame_w), box_h_(src.frame_h), opt_(opt), feed_(std::move(feed)) {
    sh_.muted = src.muted;
    sh_.loop = src.loop;
    worker_ = std::thread([this] { run(); });
  }
  ~FeedPlayer() override {
    {
      std::lock_guard<std::mutex> lock(sh_.mu);
      sh_.quit = true;
    }
    sh_.cv.notify_all();
    if (feed_)
      feed_->cancel(); // a feed waiting (one across a pipe) returns
    if (worker_.joinable())
      worker_.join();
    feed_.reset(); // on this thread, after the presenting thread is done with it
    std::lock_guard<std::mutex> lock(sh_.mu);
    sh_.sink.reset(); // on this, the frame, thread, as SDL wants
  }

  void play() override {
    service();
    std::lock_guard<std::mutex> lock(sh_.mu);
    if (sh_.state == am::PlayerState::Failed || sh_.state == am::PlayerState::Loading) {
      sh_.want_play = sh_.state == am::PlayerState::Loading; // play once it has opened
      return;
    }
    if (sh_.state == am::PlayerState::Ended)
      sh_.seek_to = 0.0;
    sh_.want_play = true;
    sh_.cv.notify_all();
  }
  void pause() override {
    std::lock_guard<std::mutex> lock(sh_.mu);
    sh_.want_play = false;
    sh_.cv.notify_all();
  }
  void seek(double seconds) override {
    std::lock_guard<std::mutex> lock(sh_.mu);
    sh_.seek_to = std::max(0.0, sh_.duration > 0 ? std::min(seconds, sh_.duration) : seconds);
    sh_.cv.notify_all();
  }
  void set_muted(bool muted) override {
    std::lock_guard<std::mutex> lock(sh_.mu);
    sh_.muted = muted;
  }
  void set_loop(bool loop) override {
    std::lock_guard<std::mutex> lock(sh_.mu);
    sh_.loop = loop;
  }
  am::PlayerState state() const override {
    const_cast<FeedPlayer *>(this)->service();
    std::lock_guard<std::mutex> lock(sh_.mu);
    return sh_.state;
  }
  double position() const override {
    std::lock_guard<std::mutex> lock(sh_.mu);
    const double t = sh_.clock();
    return sh_.duration > 0 ? std::min(t, sh_.duration) : t;
  }
  double duration() const override {
    std::lock_guard<std::mutex> lock(sh_.mu);
    return sh_.duration;
  }
  std::string error() const override {
    std::lock_guard<std::mutex> lock(sh_.mu);
    return sh_.error;
  }
  // The feed scales the pictures it makes from now on to the new box.
  void set_frame_box(int w, int h) override {
    box_w_ = w;
    box_h_ = h;
  }
  bool frame(cvc::image &out, long &gen) override {
    service();
    std::lock_guard<std::mutex> lock(sh_.mu);
    // The newest decoded picture whose time has come.
    const double now = sh_.clock();
    bool moved = false;
    while (!sh_.pics.empty() && (sh_.pics.front().pts <= now + 0.01 || sh_.shown.empty())) {
      sh_.shown = std::move(sh_.pics.front().img);
      sh_.shown_pts = sh_.pics.front().pts;
      sh_.pics.pop_front();
      moved = true;
    }
    if (moved) {
      ++sh_.shown_gen;
      sh_.cv.notify_all(); // room for more ahead
    }
    if (sh_.shown.empty() || sh_.shown_gen == gen)
      return false;
    out = sh_.shown;
    gen = sh_.shown_gen;
    return true;
  }

private:
  // On the frame thread: open the sound device the presenting thread asked for.
  void service() {
    std::unique_lock<std::mutex> lock(sh_.mu);
    if (!sh_.need_sink || sh_.sink_tried)
      return;
    sh_.sink_tried = true;
    lock.unlock();
    playback::audio_output_open o = playback::open_audio_output({kOutRate, kOutChannels});
    lock.lock();
    if (o.sink)
      sh_.sink = std::shared_ptr<playback::audio_output>(std::move(o.sink));
    sh_.cv.notify_all();
  }

  void fail(const std::string &why) {
    std::lock_guard<std::mutex> lock(sh_.mu);
    sh_.state = am::PlayerState::Failed;
    sh_.error = why;
    sh_.want_play = false;
    sh_.clock_running = false;
  }

  bool quitting() {
    std::lock_guard<std::mutex> lock(sh_.mu);
    return sh_.quit;
  }

  // The presenting thread. The whole file is fetched first: an http(s) one without auth: through
  // the app's HTTP cache (fetch_bytes), so playing it again does not download it again while it is
  // fresh. Then the feed opens it.
  void run() {
    am::FetchResult fetched;
    if (src_.app)
      fetched =
          am::fetch_bytes(*src_.app, src_.uri, src_.auth, src_.base, src_.scope, src_.user_link);
    else
      fetched.error = "no app to fetch the media with";
    if (quitting())
      return;
    if (!fetched.ok) {
      fail(fetched.error.empty() ? std::string("could not fetch the media") : fetched.error);
      return;
    }
    if (!feed_) {
      fail("no decoder for it");
      return;
    }
    am::FeedOptions o;
    o.video = src_.video;
    o.audio = src_.audio;
    o.box_w = fed_w_ = box_w_;
    o.box_h = fed_h_ = box_h_;
    am::FeedOpened opened;
    std::string why;
    if (!feed_->open(std::move(fetched.bytes), o, opened, why)) {
      if (!quitting())
        fail(why.empty() ? std::string("could not open the media") : why);
      return;
    }
    video_ = opened.video;
    audio_ = opened.audio;
    {
      std::lock_guard<std::mutex> lock(sh_.mu);
      sh_.duration = opened.duration;
      if (audio_ && opt_.audio)
        sh_.need_sink = true; // the frame thread opens it (service), at its next call
    }
    loop();
  }

  // Sound to the sink (silence when muted, so the clock still runs on it).
  void play_audio(am::FeedSound &s) {
    std::shared_ptr<playback::audio_output> sink;
    bool muted = false;
    {
      std::lock_guard<std::mutex> lock(sh_.mu);
      sink = sh_.sink;
      muted = sh_.muted;
    }
    const std::size_t frames = s.samples.size() / kOutChannels;
    if (!sink || frames == 0)
      return;
    if (muted)
      std::fill(s.samples.begin(), s.samples.end(), 0.0f);
    sink->play(s.samples.data(), frames * kOutChannels * sizeof(float));
    std::lock_guard<std::mutex> lock(sh_.mu);
    if (s.pts >= 0.0)
      sh_.audio_end_pts = s.pts + static_cast<double>(frames) / kOutRate;
    else if (sh_.audio_end_pts >= 0.0)
      sh_.audio_end_pts += static_cast<double>(frames) / kOutRate;
  }

  // One step of the feed: its pictures to the queue, its sound to the sink. `target` > 0: what
  // comes before it is dropped (after a seek). Returns false at the end of the media.
  bool step(double target) {
    const int w = box_w_, h = box_h_;
    if (w != fed_w_ || h != fed_h_) {
      fed_w_ = w;
      fed_h_ = h;
      feed_->set_box(w, h);
    }
    pictures_.clear();
    sound_.clear();
    const bool more = feed_->step(pictures_, sound_, target);
    if (!more && !failed_) // SH17d-7b a feed that can give no more (its process stopped)
      if (std::string why = feed_->failure(); !why.empty()) {
        failed_ = true;
        fail(why);
        return false;
      }
    if (!pictures_.empty()) {
      std::lock_guard<std::mutex> lock(sh_.mu);
      for (am::FeedPicture &p : pictures_) {
        if (p.image.empty())
          continue;
        sh_.pics.push_back({std::move(p.image), p.pts});
        if (sh_.shown.empty() && sh_.state == am::PlayerState::Loading)
          sh_.state = am::PlayerState::Ready; // the first picture: the poster
      }
    }
    for (am::FeedSound &s : sound_)
      play_audio(s);
    return more;
  }

  void do_seek(double to) {
    feed_->seek(to);
    std::shared_ptr<playback::audio_output> sink;
    {
      std::lock_guard<std::mutex> lock(sh_.mu);
      sh_.pics.clear();
      sh_.shown = cvc::image(); // the next picture decoded is the one to show
      sh_.audio_end_pts = -1.0;
      sh_.base_pts = to;
      sh_.base_time = clock_type::now();
      sink = sh_.sink;
    }
    if (sink)
      sink->flush();
    eof_ = false;
    // Decode up to the target, so the picture shows the new place even while paused.
    for (int i = 0; i < 400 && !quitting(); ++i) {
      if (!step(to)) {
        eof_ = true;
        break;
      }
      std::lock_guard<std::mutex> lock(sh_.mu);
      if (!sh_.pics.empty() || (!video_ && sh_.audio_end_pts >= 0.0))
        break;
    }
  }

  void loop() {
    // Up to the first picture (or, sound only, opened): Ready.
    for (int i = 0; i < 400 && video_; ++i) {
      {
        std::lock_guard<std::mutex> lock(sh_.mu);
        if (sh_.quit || !sh_.pics.empty())
          break;
      }
      if (!step(0.0)) {
        eof_ = true;
        break;
      }
    }
    if (failed_)
      return;
    {
      std::lock_guard<std::mutex> lock(sh_.mu);
      if (sh_.state == am::PlayerState::Loading)
        sh_.state = am::PlayerState::Ready;
      sh_.base_pts = 0.0;
    }
    for (;;) {
      std::unique_lock<std::mutex> lock(sh_.mu);
      if (sh_.quit || failed_)
        return;
      if (sh_.seek_to >= 0.0) {
        const double to = sh_.seek_to;
        sh_.seek_to = -1.0;
        const bool was_running = sh_.clock_running;
        if (sh_.state == am::PlayerState::Ended)
          sh_.state = am::PlayerState::Paused;
        lock.unlock();
        do_seek(to);
        lock.lock();
        if (was_running)
          sh_.run_clock(to);
        continue;
      }
      if (!sh_.want_play) {
        if (sh_.clock_running) {
          sh_.stop_clock();
          if (sh_.sink)
            sh_.sink->flush(); // the queued tail would play on
          sh_.audio_end_pts = -1.0;
        }
        if (sh_.state == am::PlayerState::Playing)
          sh_.state = am::PlayerState::Paused;
        sh_.cv.wait(lock);
        continue;
      }
      // Playing.
      if (audio_ && opt_.audio && !sh_.sink_tried) { // wait for the frame thread's device
        sh_.cv.wait_for(lock, std::chrono::milliseconds(20));
        continue;
      }
      if (!sh_.clock_running) {
        sh_.run_clock(sh_.base_pts);
        // Sound restarts the clock where it stopped.
        if (sh_.sink)
          sh_.audio_end_pts = -1.0;
      }
      sh_.state = am::PlayerState::Playing;
      // Enough ahead? Then wait for the picture or the sound to use some.
      const bool pics_full = !video_ || sh_.pics.size() >= kFramesAhead;
      const bool sound_full = !sh_.sink || !audio_ ||
                              static_cast<double>(sh_.sink->queued_bytes()) /
                                      (sizeof(float) * kOutChannels * kOutRate) >=
                                  kAudioAhead;
      if (eof_ || (pics_full && sound_full)) {
        // At the end, pictures whose time has passed and no one took (frame() not called: the
        // widget not drawn) are stale.
        if (eof_)
          while (!sh_.pics.empty() && sh_.pics.front().pts < sh_.clock() - 0.1)
            sh_.pics.pop_front();
        if (eof_ && sh_.pics.empty() && (!sh_.sink || sh_.sink->queued_bytes() == 0 || !audio_) &&
            (sh_.duration <= 0 || sh_.clock() >= sh_.shown_pts)) {
          if (sh_.loop) {
            sh_.seek_to = 0.0;
            continue;
          }
          sh_.stop_clock();
          sh_.want_play = false;
          sh_.state = am::PlayerState::Ended;
          continue;
        }
        sh_.cv.wait_for(lock, std::chrono::milliseconds(10));
        continue;
      }
      lock.unlock();
      if (!step(0.0))
        eof_ = true;
    }
  }

  am::PlayerSource src_;
  std::atomic<int> box_w_, box_h_; // the picture's box (set_frame_box), read by the presenter
  PlayerOptions opt_;
  std::unique_ptr<am::MediaFeed> feed_;
  mutable Shared sh_;
  std::thread worker_;
  // The presenting thread's own.
  int fed_w_ = 0, fed_h_ = 0; // the box the feed was last given
  bool video_ = false, audio_ = false;
  std::vector<am::FeedPicture> pictures_;
  std::vector<am::FeedSound> sound_;
  bool eof_ = false;
  bool failed_ = false; // its feed failed: the player has, saying why
};

} // namespace

std::unique_ptr<am::Player> make_feed_player(const am::PlayerSource &src, const PlayerOptions &opt,
                                             std::unique_ptr<am::MediaFeed> feed) {
  return std::make_unique<FeedPlayer>(src, opt, std::move(feed));
}

std::unique_ptr<am::Player> make_ffmpeg_player(const am::PlayerSource &src,
                                               const PlayerOptions &opt) {
  if (src.feed) // SH17d-7b decoded in its application's process, never here
    return make_feed_player(src, opt, src.feed());
  if (!have_media_decoder())
    return nullptr;
  return make_feed_player(src, opt, make_decoder_feed());
}

bool register_ariadne_player(cvc::app &app) {
  if (!have_ffmpeg_player())
    return false;
  am::register_player_factory(
      app, [](const am::PlayerSource &src) { return make_ffmpeg_player(src, PlayerOptions{}); });
  return true;
}

} // namespace media
} // namespace cvc

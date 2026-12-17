/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// sandbox_players.cpp — a sandboxed application's players: decoded in its process, presented in
// the shell (sandbox_players.h; docs/roadmap/ARIADNE_SHELL_SH17.md 4.6, SH17d-7b).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <cvc/ariadne/sandbox_players.h>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/ariadne/sandbox_readers.h>  // SandboxDecodeRoute::buffers
#include <cvc/state/state_volume_codec.h> // buffer_caps, sandbox_buffer_caps
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace se = cvc::state_exec;
namespace am = cvc::ariadne::media;

namespace cvc::ariadne {

namespace {

using sclock = std::chrono::steady_clock;

// Two pictures closer than this in the media's time: past 60 a second. The process keeps a picture
// at least kMinGap - kKeepSlack after the last; the shell refuses one before kMinGap - kTakeSlack,
// which allows for times rounded on their way.
constexpr double kMinGap = 1.0 / kSandboxPlayerFps;
constexpr double kKeepSlack = 0.002;
constexpr double kTakeSlack = 0.004;
// How long a step waits for what has not come yet before it returns with nothing, so that the
// presenter sees a seek, a pause or its end.
constexpr auto kStepWait = std::chrono::milliseconds(20);
// The longest error the shell keeps from a process's player.opened.
constexpr std::size_t kErrorMax = 512;
// A time no media has: past it, a time is refused.
constexpr double kTimeMax = 1e7;

const std::string *string_of(const se::value_t &v) { return std::get_if<std::string>(&v.v); }
const std::string *string_of(const se::value_t &&) = delete;
const se::bytes_value *bytes_of(const se::value_t &v) { return std::get_if<se::bytes_value>(&v.v); }
const se::bytes_value *bytes_of(const se::value_t &&) = delete;

bool int_of(const se::value_t &v, std::int64_t &out) {
  if (const auto *i = std::get_if<std::int64_t>(&v.v)) {
    out = *i;
    return true;
  }
  return false;
}

bool number_of(const se::value_t &v, double &out) {
  if (const auto *i = std::get_if<std::int64_t>(&v.v))
    out = static_cast<double>(*i);
  else if (const auto *d = std::get_if<double>(&v.v))
    out = *d;
  else
    return false;
  return std::isfinite(out) && std::abs(out) <= kTimeMax;
}

bool bool_of(const se::value_t &v, bool &out) {
  if (const auto *b = std::get_if<bool>(&v.v)) {
    out = *b;
    return true;
  }
  return false;
}

se::value_t message(const char *kind, std::uint64_t id,
                    std::vector<std::pair<std::string, se::value_t>> fields = {}) {
  fields.insert(fields.begin(), {"id", se::value_t(static_cast<std::int64_t>(id))});
  fields.insert(fields.begin(), {"k", se::value_t(std::string(kind))});
  return se::make_dict(std::move(fields));
}

// Float32 samples as little-endian bytes, and back (a sample that is not finite made silent).
std::string sound_bytes(const float *samples, std::size_t n) {
  std::string out(n * 4, '\0');
  for (std::size_t i = 0; i < n; ++i) {
    std::uint32_t u = 0;
    std::memcpy(&u, &samples[i], 4);
    for (int b = 0; b < 4; ++b)
      out[i * 4 + b] = static_cast<char>((u >> (8 * b)) & 0xffu);
  }
  return out;
}

std::vector<float> sound_samples(const std::string &bytes) {
  std::vector<float> out(bytes.size() / 4);
  for (std::size_t i = 0; i < out.size(); ++i) {
    std::uint32_t u = 0;
    for (int b = 0; b < 4; ++b)
      u |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i * 4 + b])) << (8 * b);
    float f = 0.0f;
    std::memcpy(&f, &u, 4);
    out[i] = std::isfinite(f) ? f : 0.0f;
  }
  return out;
}

} // namespace

bool sandbox_players_kind(const std::string &kind) {
  return kind == "player.open" || kind == "player.credit" || kind == "player.seek" ||
         kind == "player.box" || kind == "player.close";
}

bool sandbox_shell_takes_player_kind(const std::string &kind) {
  return kind == "player.opened" || kind == "player.picture" || kind == "player.sound" ||
         kind == "player.end";
}

// ── The shell's end ──────────────────────────────────────────────────────────────────────────────

namespace {

// One player's state at the shell's end, under its route's mutex.
struct Remote {
  std::uint64_t id = 0;
  bool opened = false;  // its player.opened came
  bool playing = false; // and said it opened, well formed: open() succeeds
  std::string open_error;
  am::FeedOpened info;
  std::string failure; // once it failed
  bool cancelled = false;
  std::uint64_t epoch = 0;                               // its last seek's
  bool ended = false;                                    // the epoch's player.end came
  int box_w = 0, box_h = 0, max_w = 0, max_h = 0;        // its box, the largest since the last seek
  std::uint64_t granted_pictures = 0, granted_sound = 0; // the epoch's credit so far
  std::uint64_t got_pictures = 0, got_sound = 0;         // what came of it
  std::deque<am::FeedPicture> pictures;
  std::deque<am::FeedSound> sound;
  std::uint64_t sound_waiting = 0; // frames in `sound`
  double last_pts = -std::numeric_limits<double>::infinity();
  // A picture coming in parts.
  bool partial = false;
  std::string part;
  std::int64_t part_w = 0, part_h = 0;
  double part_pts = 0.0;

  void new_epoch() {
    pictures.clear();
    sound.clear();
    sound_waiting = 0;
    ended = false;
    partial = false;
    part.clear();
    granted_pictures = kSandboxPlayerPictures;
    granted_sound = kSandboxPlayerSound;
    got_pictures = got_sound = 0;
    last_pts = -std::numeric_limits<double>::infinity();
    max_w = box_w;
    max_h = box_h;
  }
};

} // namespace

struct SandboxPlayerRoute::Impl {
  explicit Impl(std::shared_ptr<SandboxDecodeRoute> d) : decodes(std::move(d)) {}
  const std::shared_ptr<SandboxDecodeRoute> decodes;
  mutable std::mutex mu;
  std::condition_variable cv;
  std::weak_ptr<SandboxProcess> process;
  std::uint64_t next_id = 0;
  std::map<std::uint64_t, std::shared_ptr<Remote>> remotes;
  SandboxPlayerStats stats;

  // Under mu.
  void fail(Remote &r, const std::string &why) {
    if (!r.failure.empty())
      return;
    r.failure = why;
    ++stats.failed;
    cv.notify_all();
  }

  // What the process sent for `r` refused: it fails, and (the caller, unlocked) closes it there.
  void refuse(Remote &r, const std::string &why) {
    ++stats.refused;
    stats.last_refusal = why;
    fail(r, "its sandbox process sent " + why);
  }

  bool take(const std::string &kind, const se::value_t &msg, std::string &why);
};

namespace {

// A player's feed at the shell's end: it asks the process (sandbox_players.h).
class SandboxFeed : public am::MediaFeed {
public:
  explicit SandboxFeed(std::shared_ptr<SandboxPlayerRoute::Impl> route)
      : route_(std::move(route)) {}

  ~SandboxFeed() override { forget(true); }

  bool open(std::string bytes, const am::FeedOptions &opt, am::FeedOpened &opened,
            std::string &why) override {
    if (!route_) {
      why = "its sandbox process is not running";
      return false;
    }
    SandboxPlayerRoute::Impl &R = *route_;
    std::shared_ptr<SandboxProcess> p;
    {
      std::lock_guard<std::mutex> l(R.mu);
      p = R.process.lock();
    }
    if (!p || p->state() != SandboxState::running) {
      why = "its sandbox process is not running";
      return false;
    }
    {
      const std::vector<std::string> caps = p->hello().capabilities;
      if (std::find(caps.begin(), caps.end(), kSandboxPlayersCapability) == caps.end()) {
        why = "its sandbox process plays no media (its Hello names no players)";
        return false;
      }
    }
    const std::shared_ptr<SandboxBuffers> b = R.decodes ? R.decodes->buffers() : nullptr;
    if (!b) {
      why = "its sandbox process is not running";
      return false;
    }
    {
      std::lock_guard<std::mutex> l(R.mu);
      if (R.remotes.size() >= kSandboxPlayersMax) {
        why = "more than " + std::to_string(kSandboxPlayersMax) + " players in its sandbox process";
        return false;
      }
      r_ = std::make_shared<Remote>();
      r_->id = ++R.next_id;
      r_->box_w = opt.box_w;
      r_->box_h = opt.box_h;
      r_->new_epoch();
      R.remotes[r_->id] = r_;
    }
    process_ = p;
    SandboxBufferRef ref;
    std::string offer_why;
    if (!b->offer(kSandboxBytes, std::make_shared<const std::string>(std::move(bytes)), ref,
                  offer_why)) {
      forget(false);
      why = "its media was not offered (" + offer_why + ")";
      return false;
    }
    struct Release {
      SandboxBuffers &b;
      std::uint64_t id;
      ~Release() { b.release(id); }
    } release{*b, ref.id};
    if (!p->send(message("player.open", r_->id,
                         {{"buffer", ref.to_value()},
                          {"video", se::value_t(opt.video)},
                          {"audio", se::value_t(opt.audio)},
                          {"box_w", se::value_t(static_cast<std::int64_t>(opt.box_w))},
                          {"box_h", se::value_t(static_cast<std::int64_t>(opt.box_h))}}))) {
      forget(false);
      why = "its sandbox process is not running";
      return false;
    }
    const sclock::time_point deadline =
        sclock::now() + std::chrono::duration_cast<sclock::duration>(
                            std::chrono::duration<double>(kSandboxPlayerOpenWait));
    std::unique_lock<std::mutex> l(R.mu);
    while (!r_->opened && r_->failure.empty() && !r_->cancelled && sclock::now() < deadline) {
      R.cv.wait_for(l, std::chrono::milliseconds(100));
      if (p->state() != SandboxState::running)
        R.fail(*r_, stopped_words(*p));
    }
    // Its player.opened decides: a picture refused once it opened (taken on the pipe's reader
    // thread, maybe before this wakes) fails it at play, where step() and failure() say so.
    std::string result;
    if (r_->cancelled) {
      result = "the player went";
    } else if (!r_->playing) {
      if (!r_->failure.empty())
        result = r_->failure;
      else if (!r_->opened)
        result = "its sandbox process did not open it in " +
                 std::to_string(static_cast<int>(kSandboxPlayerOpenWait)) + " s";
      else
        result = r_->open_error; // the decoder's own words
    }
    if (!result.empty()) {
      const bool answered = r_->opened;
      l.unlock();
      forget(!answered); // one that answered with an error has gone there already
      why = result;
      return false;
    }
    opened = r_->info;
    ++R.stats.opened;
    return true;
  }

  bool step(std::vector<am::FeedPicture> &pictures, std::vector<am::FeedSound> &sound,
            double drop_before) override {
    if (!r_)
      return false;
    SandboxPlayerRoute::Impl &R = *route_;
    const std::shared_ptr<SandboxProcess> p = process_.lock();
    std::uint64_t took_pictures = 0, took_sound = 0, epoch = 0;
    {
      std::unique_lock<std::mutex> l(R.mu);
      const sclock::time_point until = sclock::now() + kStepWait;
      while (r_->pictures.empty() && r_->sound.empty() && !r_->ended && r_->failure.empty() &&
             !r_->cancelled)
        if (R.cv.wait_until(l, until) == std::cv_status::timeout)
          break;
      if (!p)
        R.fail(*r_, "its sandbox process stopped");
      else if (p->state() != SandboxState::running)
        R.fail(*r_, stopped_words(*p));
      if (!r_->failure.empty() || r_->cancelled)
        return false;
      for (am::FeedPicture &pic : r_->pictures) {
        ++took_pictures;
        if (drop_before > 0.0 && pic.pts + 0.05 < drop_before)
          continue; // before a seek's target, as the decoder here drops it
        pictures.push_back(std::move(pic));
      }
      r_->pictures.clear();
      for (am::FeedSound &s : r_->sound)
        sound.push_back(std::move(s));
      r_->sound.clear();
      took_sound = r_->sound_waiting;
      r_->sound_waiting = 0;
      r_->granted_pictures += took_pictures;
      r_->granted_sound += took_sound;
      epoch = r_->epoch;
      if (took_pictures == 0 && took_sound == 0 && r_->ended)
        return false;
    }
    if (took_pictures > 0 || took_sound > 0)
      p->send(message("player.credit", r_->id,
                      {{"epoch", se::value_t(static_cast<std::int64_t>(epoch))},
                       {"pictures", se::value_t(static_cast<std::int64_t>(took_pictures))},
                       {"sound", se::value_t(static_cast<std::int64_t>(took_sound))}}));
    return true;
  }

  void seek(double seconds) override {
    if (!r_)
      return;
    std::uint64_t epoch = 0;
    {
      std::lock_guard<std::mutex> l(route_->mu);
      epoch = ++r_->epoch;
      r_->new_epoch();
    }
    if (const std::shared_ptr<SandboxProcess> p = process_.lock())
      p->send(message("player.seek", r_->id,
                      {{"epoch", se::value_t(static_cast<std::int64_t>(epoch))},
                       {"to", se::value_t(seconds)}}));
  }

  void set_box(int w, int h) override {
    if (!r_)
      return;
    {
      std::lock_guard<std::mutex> l(route_->mu);
      r_->box_w = w;
      r_->box_h = h;
      // Pictures of the box before it may still be on their way.
      r_->max_w = (w <= 0 || r_->max_w <= 0) ? 0 : std::max(r_->max_w, w);
      r_->max_h = (h <= 0 || r_->max_h <= 0) ? 0 : std::max(r_->max_h, h);
    }
    if (const std::shared_ptr<SandboxProcess> p = process_.lock())
      p->send(message("player.box", r_->id,
                      {{"w", se::value_t(static_cast<std::int64_t>(w))},
                       {"h", se::value_t(static_cast<std::int64_t>(h))}}));
  }

  void cancel() override {
    if (!route_)
      return;
    std::lock_guard<std::mutex> l(route_->mu);
    if (r_) {
      r_->cancelled = true;
      route_->cv.notify_all();
    }
  }

  std::string failure() const override {
    if (!r_)
      return std::string();
    std::lock_guard<std::mutex> l(route_->mu);
    return r_->failure;
  }

private:
  static std::string stopped_words(const SandboxProcess &p) {
    const std::string why = p.reason();
    return why.empty() ? std::string("its sandbox process stopped")
                       : "its sandbox process stopped (" + why + ")";
  }

  // The route forgets it; `close`: the process is told it went.
  void forget(bool close) {
    if (!r_)
      return;
    {
      std::lock_guard<std::mutex> l(route_->mu);
      route_->remotes.erase(r_->id);
    }
    if (close)
      if (const std::shared_ptr<SandboxProcess> p = process_.lock();
          p && p->state() == SandboxState::running)
        p->send(message("player.close", r_->id));
    r_.reset();
  }

  std::shared_ptr<SandboxPlayerRoute::Impl> route_;
  std::weak_ptr<SandboxProcess> process_;
  std::shared_ptr<Remote> r_; // null until open, and once forgotten
};

} // namespace

bool SandboxPlayerRoute::Impl::take(const std::string &kind, const se::value_t &msg,
                                    std::string &why) {
  std::int64_t id = 0;
  if (!int_of(sandbox_field(msg, "id"), id) || id < 1) {
    why = "a " + kind + " that names no player";
    return false;
  }
  std::shared_ptr<SandboxProcess> close_in; // a refused player, closed there once unlocked
  {
    std::lock_guard<std::mutex> l(mu);
    const auto it = remotes.find(static_cast<std::uint64_t>(id));
    if (it == remotes.end())
      return true; // one that went: what was on its way is dropped
    Remote &r = *it->second;
    if (!r.failure.empty() || r.cancelled)
      return true;
    std::string refusal;
    const auto refused = [&](std::string w) {
      refusal = std::move(w);
      return true;
    };
    [&] {
      if (kind == "player.opened") {
        if (r.opened)
          return refused("a second player.opened");
        r.opened = true;
        const se::value_t error = sandbox_field(msg, "error");
        if (const std::string *e = string_of(error)) {
          r.open_error = e->substr(0, kErrorMax);
          if (r.open_error.empty())
            r.open_error = "it could not open it";
        } else {
          double duration = 0.0;
          bool video = false, audio = false;
          if (!number_of(sandbox_field(msg, "duration"), duration) || duration < 0.0 ||
              !bool_of(sandbox_field(msg, "video"), video) ||
              !bool_of(sandbox_field(msg, "audio"), audio))
            return refused("a malformed player.opened");
          r.info.duration = duration;
          r.info.video = video;
          r.info.audio = audio;
          r.playing = true;
        }
        cv.notify_all();
        return true;
      }
      if (!r.opened || !r.open_error.empty())
        return refused("a " + kind + " before it opened");
      std::int64_t epoch = 0;
      if (!int_of(sandbox_field(msg, "epoch"), epoch) || epoch < 0)
        return refused("a " + kind + " with no epoch");
      if (static_cast<std::uint64_t>(epoch) < r.epoch)
        return true; // from before the last seek: dropped
      if (static_cast<std::uint64_t>(epoch) > r.epoch)
        return refused("a " + kind + " of an epoch the shell did not start");
      if (r.ended)
        return refused("a " + kind + " after its end");
      if (kind == "player.end") {
        if (r.partial)
          return refused("its end in the middle of a picture");
        r.ended = true;
        cv.notify_all();
        return true;
      }
      double pts = 0.0;
      if (!number_of(sandbox_field(msg, "pts"), pts))
        return refused("a " + kind + " with no time");
      const se::value_t bytes_v = sandbox_field(msg, "bytes");
      const se::bytes_value *bytes = bytes_of(bytes_v);
      if (!bytes)
        return refused("a " + kind + " with no bytes");
      if (kind == "player.sound") {
        if (r.partial)
          return refused("sound in the middle of a picture");
        const std::size_t frame_bytes = 4 * am::kFeedChannels;
        if (bytes->data.empty() || bytes->data.size() % frame_bytes != 0)
          return refused("sound of " + std::to_string(bytes->data.size()) +
                         " bytes, not whole frames");
        const std::uint64_t frames = bytes->data.size() / frame_bytes;
        if (frames > kSandboxPlayerSoundPiece)
          return refused("sound of " + std::to_string(frames) + " frames in one message");
        if (r.got_sound + frames > r.granted_sound)
          return refused("sound past its credit of " + std::to_string(r.granted_sound) + " frames");
        am::FeedSound s;
        s.samples = sound_samples(bytes->data);
        s.pts = pts;
        r.sound.push_back(std::move(s));
        r.got_sound += frames;
        r.sound_waiting += frames;
        ++stats.sounds;
        stats.most_sound = std::max(stats.most_sound, r.sound_waiting);
        cv.notify_all();
        return true;
      }
      // player.picture, perhaps in parts.
      std::int64_t w = 0, h = 0;
      bool more = false;
      if (!int_of(sandbox_field(msg, "w"), w) || !int_of(sandbox_field(msg, "h"), h) ||
          !bool_of(sandbox_field(msg, "more"), more))
        return refused("a malformed player.picture");
      if (!r.partial) {
        const cvc::buffer_caps caps = cvc::sandbox_buffer_caps();
        const std::int64_t side = static_cast<std::int64_t>(caps.max_side);
        const std::int64_t max_w = r.max_w > 0 ? std::min<std::int64_t>(r.max_w, side) : side;
        const std::int64_t max_h = r.max_h > 0 ? std::min<std::int64_t>(r.max_h, side) : side;
        if (w < 1 || h < 1 || w > max_w || h > max_h ||
            static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h) > caps.max_pixels)
          return refused("a " + std::to_string(w) + "x" + std::to_string(h) +
                         " picture for a box of " + std::to_string(max_w) + "x" +
                         std::to_string(max_h));
        if (r.got_pictures + 1 > r.granted_pictures)
          return refused("a picture past its credit of " + std::to_string(r.granted_pictures));
        if (pts < r.last_pts + kMinGap - kTakeSlack)
          return refused("pictures more than " + std::to_string(kSandboxPlayerFps) + " a second");
        r.partial = true;
        r.part.clear();
        r.part_w = w;
        r.part_h = h;
        r.part_pts = pts;
      } else if (w != r.part_w || h != r.part_h || pts != r.part_pts) {
        return refused("a picture's parts that disagree");
      }
      const std::uint64_t total = static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h) * 4;
      if (bytes->data.size() > kSandboxPlayerPart || r.part.size() + bytes->data.size() > total ||
          (bytes->data.empty() && more))
        return refused("a picture's part of " + std::to_string(bytes->data.size()) + " bytes");
      r.part += bytes->data;
      if (more)
        return true;
      if (r.part.size() != total)
        return refused("a picture of " + std::to_string(r.part.size()) + " bytes, not " +
                       std::to_string(w) + "x" + std::to_string(h) + "x4");
      am::FeedPicture pic;
      pic.image = cvc::image(static_cast<int>(w), static_cast<int>(h),
                             cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
      std::memcpy(pic.image.data(), r.part.data(), r.part.size());
      pic.pts = pts;
      r.partial = false;
      r.part = std::string();
      r.pictures.push_back(std::move(pic));
      ++r.got_pictures;
      r.last_pts = pts;
      ++stats.pictures;
      stats.most_pictures = std::max<std::uint64_t>(stats.most_pictures, r.pictures.size());
      cv.notify_all();
      return true;
    }();
    if (!refusal.empty()) {
      refuse(r, refusal);
      close_in = process.lock();
    }
  }
  if (close_in && close_in->state() == SandboxState::running)
    close_in->send(message("player.close", static_cast<std::uint64_t>(id)));
  return true;
}

SandboxPlayerRoute::SandboxPlayerRoute(std::shared_ptr<SandboxDecodeRoute> decodes)
    : m_(std::make_shared<Impl>(std::move(decodes))) {}

SandboxPlayerRoute::~SandboxPlayerRoute() { set_process(nullptr); }

void SandboxPlayerRoute::set_process(const std::shared_ptr<SandboxProcess> &process) {
  std::shared_ptr<SandboxProcess> last;
  {
    std::lock_guard<std::mutex> l(m_->mu);
    last = m_->process.lock();
    if (last == process)
      return;
    m_->process = process;
    for (auto &[id, r] : m_->remotes) // the last one's players
      m_->fail(*r, last ? "its sandbox process stopped" : "its sandbox process is not running");
  }
  if (last)
    last->set_player_sink(nullptr);
  if (process) {
    std::weak_ptr<Impl> weak = m_;
    process->set_player_sink(
        [weak](const std::string &kind, const se::value_t &msg, std::string &why) {
          const std::shared_ptr<Impl> m = weak.lock();
          return !m || m->take(kind, msg, why);
        });
  }
}

std::unique_ptr<am::MediaFeed> SandboxPlayerRoute::feed() {
  return std::make_unique<SandboxFeed>(m_);
}

am::FeedRoute SandboxPlayerRoute::route_of(const std::shared_ptr<SandboxPlayerRoute> &route) {
  std::weak_ptr<SandboxPlayerRoute> weak = route;
  return [weak]() -> std::unique_ptr<am::MediaFeed> {
    if (const std::shared_ptr<SandboxPlayerRoute> r = weak.lock())
      return r->feed();
    return std::make_unique<SandboxFeed>(nullptr); // its open fails: no process
  };
}

bool SandboxPlayerRoute::take(const std::string &kind, const se::value_t &msg, std::string &why) {
  return m_->take(kind, msg, why);
}

std::size_t SandboxPlayerRoute::players() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return m_->remotes.size();
}

SandboxPlayerStats SandboxPlayerRoute::stats() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return m_->stats;
}

// ── The sandbox process's end ────────────────────────────────────────────────────────────────────

namespace {

// One player in the process. Its thread owns its feed; the main thread's messages reach it here.
struct Local {
  std::uint64_t id = 0;
  std::mutex mu;
  std::condition_variable cv;
  bool closed = false;
  bool done = false;             // its thread has ended
  am::MediaFeed *feed = nullptr; // its thread's, while it has one (cancel)
  std::uint64_t epoch = 0;
  bool seek_pending = false;
  double seek_to = 0.0;
  bool box_pending = false;
  int box_w = 0, box_h = 0;
  std::uint64_t credit_pictures = kSandboxPlayerPictures, credit_sound = kSandboxPlayerSound;
  std::thread thread;
};

// What its thread decoded and holds until its credit lets it go.
struct Held {
  enum class Kind { picture, sound, end } kind = Kind::end;
  am::FeedPicture picture;
  am::FeedSound sound;
  std::uint64_t frames = 0;
};

} // namespace

struct SandboxPlayers::Impl {
  Impl(Send s, SandboxBuffers::Fetch fetch, MakeFeed make)
      : send(std::move(s)), buffers(std::move(fetch)), make_feed(std::move(make)) {}
  const Send send;
  SandboxBuffers buffers; // what it pulls of the shell's offers
  const MakeFeed make_feed;
  mutable std::mutex mu;
  std::map<std::uint64_t, std::shared_ptr<Local>> players;

  // The players whose threads have ended, joined. Never while a thread might wait on the caller.
  void reap() {
    std::vector<std::shared_ptr<Local>> gone;
    {
      std::lock_guard<std::mutex> l(mu);
      for (auto it = players.begin(); it != players.end();) {
        bool done = false;
        {
          std::lock_guard<std::mutex> ll(it->second->mu);
          done = it->second->done;
        }
        if (done) {
          gone.push_back(it->second);
          it = players.erase(it);
        } else {
          ++it;
        }
      }
    }
    for (const std::shared_ptr<Local> &p : gone)
      if (p->thread.joinable())
        p->thread.join();
  }

  void run(const std::shared_ptr<Local> &L, const SandboxBufferRef &ref,
           const am::FeedOptions &opt);
};

void SandboxPlayers::Impl::run(const std::shared_ptr<Local> &L, const SandboxBufferRef &ref,
                               const am::FeedOptions &opt) {
  const auto finish = [&] {
    std::lock_guard<std::mutex> l(L->mu);
    L->feed = nullptr;
    L->done = true;
  };
  // Its bytes, pulled at its own pace; then its feed opens them.
  std::string bytes, why;
  std::unique_ptr<am::MediaFeed> feed;
  am::FeedOpened opened;
  bool ok = buffers.pull(ref, kSandboxPlayerFileMax, cvc::buffer_caps{}, bytes, why);
  if (!ok)
    why = "its media did not come (" + why + ")";
  if (ok) {
    feed = make_feed ? make_feed() : nullptr;
    if (!feed) {
      ok = false;
      why = "no decoder for it";
    }
  }
  if (ok) {
    {
      std::lock_guard<std::mutex> l(L->mu);
      L->feed = feed.get();
      if (L->closed)
        feed->cancel();
    }
    ok = feed->open(std::move(bytes), opt, opened, why);
    if (!ok && why.empty())
      why = "could not open the media";
  }
  {
    std::lock_guard<std::mutex> l(L->mu);
    if (L->closed) {
      L->feed = nullptr;
      L->done = true;
      return;
    }
  }
  if (!ok) {
    send(message("player.opened", L->id, {{"error", se::value_t(why)}}));
    finish();
    return;
  }
  send(message("player.opened", L->id,
               {{"duration", se::value_t(opened.duration)},
                {"video", se::value_t(opened.video)},
                {"audio", se::value_t(opened.audio)}}));

  std::deque<Held> held;
  bool ended = false;
  double drop_before = 0.0;
  double last_kept = -std::numeric_limits<double>::infinity();
  std::vector<am::FeedPicture> pictures;
  std::vector<am::FeedSound> sound;
  std::unique_lock<std::mutex> l(L->mu);
  for (;;) {
    const auto fits = [&](const Held &h) {
      return h.kind == Held::Kind::end ||
             (h.kind == Held::Kind::picture ? L->credit_pictures >= 1
                                            : L->credit_sound >= h.frames);
    };
    L->cv.wait(l, [&] {
      return L->closed || L->seek_pending || L->box_pending ||
             (!held.empty() && fits(held.front())) || (held.empty() && !ended);
    });
    if (L->closed)
      break;
    if (L->seek_pending) { // what it held goes; the new epoch starts from `to`
      L->seek_pending = false;
      const double to = L->seek_to;
      l.unlock();
      feed->seek(to);
      held.clear();
      ended = false;
      drop_before = to;
      last_kept = -std::numeric_limits<double>::infinity();
      l.lock();
      continue;
    }
    if (L->box_pending) {
      L->box_pending = false;
      const int w = L->box_w, h = L->box_h;
      l.unlock();
      feed->set_box(w, h);
      l.lock();
      continue;
    }
    if (!held.empty()) { // what it holds goes, as its credit allows
      Held h = std::move(held.front());
      held.pop_front();
      if (h.kind == Held::Kind::picture)
        --L->credit_pictures;
      else if (h.kind == Held::Kind::sound)
        L->credit_sound -= h.frames;
      const std::int64_t epoch = static_cast<std::int64_t>(L->epoch);
      l.unlock();
      if (h.kind == Held::Kind::end) {
        send(message("player.end", L->id, {{"epoch", se::value_t(epoch)}}));
      } else if (h.kind == Held::Kind::sound) {
        send(message("player.sound", L->id,
                     {{"epoch", se::value_t(epoch)},
                      {"pts", se::value_t(h.sound.pts)},
                      {"bytes", se::value_t(se::bytes_value{sound_bytes(
                                    h.sound.samples.data(), h.sound.samples.size())})}}));
      } else {
        const cvc::image &img = h.picture.image;
        const std::size_t total =
            static_cast<std::size_t>(img.width()) * static_cast<std::size_t>(img.height()) * 4;
        const char *px = reinterpret_cast<const char *>(img.data());
        for (std::size_t at = 0; at < total || at == 0; at += kSandboxPlayerPart) {
          const std::size_t n = std::min(kSandboxPlayerPart, total - at);
          send(message("player.picture", L->id,
                       {{"epoch", se::value_t(epoch)},
                        {"pts", se::value_t(h.picture.pts)},
                        {"w", se::value_t(static_cast<std::int64_t>(img.width()))},
                        {"h", se::value_t(static_cast<std::int64_t>(img.height()))},
                        {"bytes", se::value_t(se::bytes_value{std::string(px + at, n)})},
                        {"more", se::value_t(at + n < total)}}));
          if (at + n >= total)
            break;
        }
      }
      l.lock();
      continue;
    }
    // Nothing held: it decodes on.
    l.unlock();
    pictures.clear();
    sound.clear();
    const bool more = feed->step(pictures, sound, drop_before);
    for (am::FeedPicture &p : pictures) {
      if (p.image.empty() || p.image.format() != cvc::image::pixel_format::RGBA ||
          p.pts < last_kept + kMinGap - kKeepSlack)
        continue; // past 60 a second
      last_kept = p.pts;
      Held h;
      h.kind = Held::Kind::picture;
      h.picture = std::move(p);
      held.push_back(std::move(h));
    }
    for (am::FeedSound &s : sound) {
      const std::size_t frames = s.samples.size() / am::kFeedChannels;
      for (std::size_t at = 0; at < frames; at += kSandboxPlayerSoundPiece) {
        const std::size_t n = std::min<std::size_t>(kSandboxPlayerSoundPiece, frames - at);
        Held h;
        h.kind = Held::Kind::sound;
        h.frames = n;
        h.sound.samples.assign(s.samples.begin() + at * am::kFeedChannels,
                               s.samples.begin() + (at + n) * am::kFeedChannels);
        if (at == 0) // the decoder's own time (negative too: Opus' pre-skip)
          h.sound.pts = s.pts;
        else // the rest follow it, or follow on where it had none
          h.sound.pts = s.pts >= 0.0 ? s.pts + static_cast<double>(at) / am::kFeedRate : -1.0;
        held.push_back(std::move(h));
      }
    }
    if (!more) {
      ended = true;
      held.push_back(Held{});
    }
    l.lock();
  }
  l.unlock();
  feed->cancel();
  finish();
}

SandboxPlayers::SandboxPlayers(Send send, SandboxBuffers::Fetch fetch, MakeFeed make_feed)
    : m_(std::make_shared<Impl>(std::move(send), std::move(fetch), std::move(make_feed))) {}

SandboxPlayers::~SandboxPlayers() {
  m_->buffers.stop(); // a pull in progress ends
  std::map<std::uint64_t, std::shared_ptr<Local>> players;
  {
    std::lock_guard<std::mutex> l(m_->mu);
    players.swap(m_->players);
  }
  for (auto &[id, L] : players) {
    {
      std::lock_guard<std::mutex> l(L->mu);
      L->closed = true;
      if (L->feed)
        L->feed->cancel();
    }
    L->cv.notify_all();
  }
  for (auto &[id, L] : players)
    if (L->thread.joinable())
      L->thread.join();
}

bool SandboxPlayers::on_control(const std::string &kind, const se::value_t &msg, std::string &why) {
  m_->reap();
  std::int64_t id = 0;
  if (!int_of(sandbox_field(msg, "id"), id) || id < 1) {
    why = "a " + kind + " that names no player";
    return false;
  }
  const std::uint64_t uid = static_cast<std::uint64_t>(id);
  if (kind == "player.open") {
    SandboxBufferRef ref;
    if (!SandboxBufferRef::from_value(sandbox_field(msg, "buffer"), ref, why))
      return false;
    am::FeedOptions opt;
    std::int64_t w = 0, h = 0;
    if (!bool_of(sandbox_field(msg, "video"), opt.video) ||
        !bool_of(sandbox_field(msg, "audio"), opt.audio) ||
        !int_of(sandbox_field(msg, "box_w"), w) || !int_of(sandbox_field(msg, "box_h"), h) ||
        w < 0 || h < 0 || w > std::numeric_limits<int>::max() ||
        h > std::numeric_limits<int>::max()) {
      why = "a malformed player.open";
      return false;
    }
    opt.box_w = static_cast<int>(w);
    opt.box_h = static_cast<int>(h);
    std::lock_guard<std::mutex> l(m_->mu);
    if (m_->players.count(uid)) {
      why = "a second player.open of player " + std::to_string(uid);
      return false;
    }
    std::size_t open = 0; // a closed one's thread may not have ended yet: it is not counted
    for (const auto &[other, P] : m_->players) {
      std::lock_guard<std::mutex> ll(P->mu);
      open += P->closed || P->done ? 0 : 1;
    }
    if (open >= kSandboxPlayersMax) {
      m_->send(message("player.opened", uid,
                       {{"error", se::value_t("more than " + std::to_string(kSandboxPlayersMax) +
                                              " players in its sandbox process")}}));
      return true;
    }
    auto L = std::make_shared<Local>();
    L->id = uid;
    m_->players[uid] = L;
    L->thread = std::thread([impl = m_, L, ref, opt] { impl->run(L, ref, opt); });
    return true;
  }
  std::shared_ptr<Local> L;
  {
    std::lock_guard<std::mutex> l(m_->mu);
    if (const auto it = m_->players.find(uid); it != m_->players.end())
      L = it->second;
  }
  if (kind == "player.close") {
    if (L) {
      {
        std::lock_guard<std::mutex> l(L->mu);
        L->closed = true;
        if (L->feed)
          L->feed->cancel();
      }
      L->cv.notify_all();
    }
    return true;
  }
  std::int64_t epoch = 0, a = 0, b = 0;
  double to = 0.0;
  if (kind == "player.credit") {
    if (!int_of(sandbox_field(msg, "epoch"), epoch) || !int_of(sandbox_field(msg, "pictures"), a) ||
        !int_of(sandbox_field(msg, "sound"), b) || epoch < 0 || a < 0 || b < 0) {
      why = "a malformed player.credit";
      return false;
    }
  } else if (kind == "player.seek") {
    if (!int_of(sandbox_field(msg, "epoch"), epoch) || epoch < 0 ||
        !number_of(sandbox_field(msg, "to"), to)) {
      why = "a malformed player.seek";
      return false;
    }
  } else if (kind == "player.box") {
    if (!int_of(sandbox_field(msg, "w"), a) || !int_of(sandbox_field(msg, "h"), b) || a < 0 ||
        b < 0 || a > std::numeric_limits<int>::max() || b > std::numeric_limits<int>::max()) {
      why = "a malformed player.box";
      return false;
    }
  } else {
    why = "a control message the players do not take (" + kind + ")";
    return false;
  }
  if (!L)
    return true; // one that went (or never opened here)
  {
    std::lock_guard<std::mutex> l(L->mu);
    if (kind == "player.credit") {
      if (static_cast<std::uint64_t>(epoch) == L->epoch) { // a credit of an earlier epoch is spent
        L->credit_pictures =
            std::min<std::uint64_t>(L->credit_pictures + a, kSandboxPlayerPictures);
        L->credit_sound = std::min<std::uint64_t>(L->credit_sound + b, kSandboxPlayerSound);
      }
    } else if (kind == "player.seek") {
      L->epoch = static_cast<std::uint64_t>(epoch);
      L->seek_pending = true;
      L->seek_to = std::max(0.0, to);
      L->credit_pictures = kSandboxPlayerPictures;
      L->credit_sound = kSandboxPlayerSound;
    } else {
      L->box_pending = true;
      L->box_w = static_cast<int>(a);
      L->box_h = static_cast<int>(b);
    }
  }
  L->cv.notify_all();
  return true;
}

std::size_t SandboxPlayers::running() const {
  std::lock_guard<std::mutex> l(m_->mu);
  std::size_t n = 0;
  for (const auto &[id, L] : m_->players) {
    std::lock_guard<std::mutex> ll(L->mu);
    if (!L->done)
      ++n;
  }
  return n;
}

} // namespace cvc::ariadne

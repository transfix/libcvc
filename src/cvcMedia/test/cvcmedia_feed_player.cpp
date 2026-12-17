// cvcMedia's presenter (make_feed_player, cvc/media/player.h; SH17d-7) on a feed the test
// scripts: 2 s of 25 pictures a second and sound, made up, so no FFmpeg and no sound device are
// needed (PlayerOptions::audio false: the wall clock). The presenter fetches the source and hands
// the feed its bytes and the box; it opens to Ready with the first picture, plays with the clock
// moving and new pictures coming, gives the feed a new box, seeks, pauses, ends, loops, and plays
// again from the start. A feed that cannot open fails the player in its words; no feed fails it,
// saying so; a player whose feed is waiting goes at once, the feed cancelled.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cvc/core/app.h>
#include <cvc/media/player.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace am = cvc::ariadne::media;
namespace fs = std::filesystem;

namespace {

int failures = 0;

void chk(bool ok, const std::string &what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok)
    ++failures;
}

bool wait_for(const std::function<bool()> &cond, double seconds = 5.0) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
  while (std::chrono::steady_clock::now() < end) {
    if (cond())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return cond();
}

constexpr double kStep = 0.04; // 25 pictures a second
constexpr int kCount = 50;     // 2 s

// What the scripted feed was asked, read by the test.
struct Seen {
  std::mutex mu;
  std::string bytes;
  am::FeedOptions opt;
  std::vector<std::pair<int, int>> boxes;
  std::vector<double> seeks;
  std::atomic<bool> cancelled{false};
};

class ScriptedFeed : public am::MediaFeed {
public:
  ScriptedFeed(std::shared_ptr<Seen> seen, std::string fail = std::string(), bool block = false)
      : seen_(std::move(seen)), fail_(std::move(fail)), block_(block) {}
  bool open(std::string bytes, const am::FeedOptions &opt, am::FeedOpened &opened,
            std::string &why) override {
    {
      std::lock_guard<std::mutex> lock(seen_->mu);
      seen_->bytes = bytes;
      seen_->opt = opt;
    }
    if (!fail_.empty()) {
      why = fail_;
      return false;
    }
    box_w_ = opt.box_w;
    box_h_ = opt.box_h;
    opened.duration = kCount * kStep;
    opened.video = opt.video;
    opened.audio = opt.audio;
    return true;
  }
  bool step(std::vector<am::FeedPicture> &pictures, std::vector<am::FeedSound> &sound,
            double drop_before) override {
    if (block_) { // a feed across a pipe that is waiting: until cancelled
      std::unique_lock<std::mutex> lock(mu_);
      cv_.wait(lock, [&] { return seen_->cancelled.load(); });
      return false;
    }
    for (; next_ < kCount; ++next_) {
      const double pts = next_ * kStep;
      if (drop_before > 0.0 && pts + 0.05 < drop_before)
        continue;
      const int w = std::min(80, box_w_ > 0 ? box_w_ : 80);
      const int h = std::min(45, box_h_ > 0 ? box_h_ : 45);
      cvc::image img(w, h, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
      pictures.push_back({std::move(img), pts});
      am::FeedSound s;
      s.samples.assign(static_cast<std::size_t>(kStep * am::kFeedRate) * am::kFeedChannels, 0.1f);
      s.pts = pts;
      sound.push_back(std::move(s));
      ++next_;
      return true;
    }
    return false;
  }
  void seek(double seconds) override {
    next_ = static_cast<int>(std::floor(seconds / kStep));
    std::lock_guard<std::mutex> lock(seen_->mu);
    seen_->seeks.push_back(seconds);
  }
  void set_box(int w, int h) override {
    box_w_ = w;
    box_h_ = h;
    std::lock_guard<std::mutex> lock(seen_->mu);
    seen_->boxes.push_back({w, h});
  }
  void cancel() override {
    seen_->cancelled = true;
    std::lock_guard<std::mutex> lock(mu_);
    cv_.notify_all();
  }

private:
  std::shared_ptr<Seen> seen_;
  std::string fail_;
  bool block_ = false;
  int next_ = 0;
  int box_w_ = 0, box_h_ = 0;
  std::mutex mu_;
  std::condition_variable cv_;
};

std::unique_ptr<am::Player> open(cvc::app &app, const fs::path &file,
                                 std::unique_ptr<am::MediaFeed> feed, bool video = true) {
  am::PlayerSource src;
  src.app = &app;
  src.uri = "file://" + file.generic_string();
  src.video = video;
  src.frame_w = 64;
  src.frame_h = 36;
  cvc::media::PlayerOptions opt;
  opt.audio = false;
  return cvc::media::make_feed_player(src, opt, std::move(feed));
}

} // namespace

int main() {
  cvc::app fetcher; // the players fetch their sources with it
  const fs::path dir = fs::temp_directory_path() /
                       ("cvcmedia_feed_player_" + std::to_string(std::random_device{}()));
  fs::create_directories(dir);
  const fs::path file = dir / "made-up.bin";
  std::ofstream(file, std::ios::binary) << "the source's bytes";
  { // open, first picture, play, a new box, seek, pause, end, again
    auto seen = std::make_shared<Seen>();
    std::unique_ptr<am::Player> p = open(fetcher, file, std::make_unique<ScriptedFeed>(seen));
    chk(wait_for([&] { return p->state() == am::PlayerState::Ready; }), "it opens to ready");
    {
      std::lock_guard<std::mutex> lock(seen->mu);
      chk(seen->bytes == "the source's bytes", "the feed was given the fetched bytes");
      chk(seen->opt.video && seen->opt.audio && seen->opt.box_w == 64 && seen->opt.box_h == 36,
          "and what the widget asks: pictures, sound, its 64x36 box");
    }
    chk(std::abs(p->duration() - 2.0) < 1e-9, "its duration is the feed's");
    cvc::image f;
    long gen = 0;
    chk(wait_for([&] { return p->frame(f, gen); }), "its first picture shows before playing");
    chk(f.width() == 64 && f.height() == 36, "the picture the feed made for the box");
    p->play();
    chk(wait_for([&] { return p->state() == am::PlayerState::Playing; }), "it plays");
    const long first = gen;
    bool ok = wait_for([&] {
      p->frame(f, gen);
      return gen > first + 2 && p->position() > 0.2;
    });
    chk(ok, "the clock moves and new pictures come (" + std::to_string(p->position()) + " s)");
    p->set_frame_box(32, 18);
    ok = wait_for([&] {
      p->frame(f, gen);
      return f.width() == 32 && f.height() == 18;
    });
    chk(ok, "a new box reaches the feed, and its pictures show");
    {
      std::lock_guard<std::mutex> lock(seen->mu);
      chk(!seen->boxes.empty() && seen->boxes.back() == std::make_pair(32, 18),
          "the feed was told the new box");
    }
    p->seek(1.5);
    ok = wait_for([&] { return p->position() >= 1.45; });
    chk(ok, "a seek moves the clock (" + std::to_string(p->position()) + " s)");
    {
      std::lock_guard<std::mutex> lock(seen->mu);
      chk(!seen->seeks.empty() && std::abs(seen->seeks.back() - 1.5) < 1e-9,
          "and the feed was asked to seek there");
    }
    p->pause();
    chk(wait_for([&] { return p->state() == am::PlayerState::Paused; }), "it pauses");
    const double at = p->position();
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    chk(std::abs(p->position() - at) < 0.02, "and the clock stops while paused");
    p->play();
    ok = wait_for(
        [&] {
          p->frame(f, gen);
          return p->state() == am::PlayerState::Ended;
        },
        4.0);
    chk(ok, "it plays to the end");
    p->play();
    ok = wait_for([&] { return p->state() == am::PlayerState::Playing && p->position() < 1.0; });
    chk(ok, "play after the end starts it over");
    p->seek(1.8);
    p->set_loop(true);
    bool passed_end = false;
    ok = wait_for(
        [&] {
          p->frame(f, gen);
          passed_end = passed_end || p->position() > 1.9;
          return passed_end && p->state() == am::PlayerState::Playing && p->position() < 1.0;
        },
        4.0);
    chk(ok, "looping, it starts again at the end and plays on");
  }
  { // sound only: an audio: widget
    auto seen = std::make_shared<Seen>();
    std::unique_ptr<am::Player> p =
        open(fetcher, file, std::make_unique<ScriptedFeed>(seen), false);
    chk(wait_for([&] { return p->state() == am::PlayerState::Ready; }), "an audio: widget opens");
    {
      std::lock_guard<std::mutex> lock(seen->mu);
      chk(!seen->opt.video, "asking the feed for no pictures");
    }
    p->play();
    chk(wait_for([&] { return p->position() > 0.2; }), "and its clock runs");
    cvc::image f;
    long gen = 0;
    chk(!p->frame(f, gen), "with no picture");
  }
  { // failures
    auto seen = std::make_shared<Seen>();
    std::unique_ptr<am::Player> p =
        open(fetcher, file, std::make_unique<ScriptedFeed>(seen, "its process is not running"));
    chk(wait_for([&] { return p->state() == am::PlayerState::Failed; }),
        "a feed that cannot open fails the player");
    chk(p->error() == "its process is not running", "in the feed's words (" + p->error() + ")");
    std::unique_ptr<am::Player> q = open(fetcher, file, nullptr);
    chk(wait_for([&] { return q->state() == am::PlayerState::Failed; }), "no feed fails it");
    chk(q->error().find("no decoder") != std::string::npos, "saying so (" + q->error() + ")");
    auto unasked = std::make_shared<Seen>();
    std::unique_ptr<am::Player> r =
        open(fetcher, dir / "no-such-file.bin", std::make_unique<ScriptedFeed>(unasked));
    const bool unfetched = wait_for([&] { return r->state() == am::PlayerState::Failed; });
    chk(unfetched, "a source it cannot fetch fails (" + r->error() + ")");
    {
      std::lock_guard<std::mutex> lock(unasked->mu);
      chk(unasked->bytes.empty(), "the feed never asked");
    }
  }
  { // a feed that is waiting: the player goes at once
    auto seen = std::make_shared<Seen>();
    std::unique_ptr<am::Player> p =
        open(fetcher, file, std::make_unique<ScriptedFeed>(seen, std::string(), true));
    std::this_thread::sleep_for(std::chrono::milliseconds(100)); // into its first step
    const auto t0 = std::chrono::steady_clock::now();
    p.reset();
    const double took =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    chk(seen->cancelled && took < 1.0,
        "a player whose feed waits goes at once, the feed cancelled (" + std::to_string(took) +
            " s)");
  }
  std::error_code ec;
  fs::remove_all(dir, ec);
  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
}

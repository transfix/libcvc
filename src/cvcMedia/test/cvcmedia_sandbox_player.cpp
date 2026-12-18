// A sandboxed application's media decoded in ari-sandbox-media and presented here
// (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6, SH17d-7b): what its FFmpeg decodes there equals what the
// same decoder gives here, picture for picture and sample for sample, and a player made with its
// route (PlayerSource::feed) opens, plays, seeks and ends on it. On Windows the process runs with
// SH17e's token, job and mitigations, but not the win32k lockdown (its FFmpeg imports user32 and
// gdi32), so it is not confined(): cvcpkg's ffmpeg-lgpl fix flips that in a follow-up. It loads
// FFmpeg in its warm-up, before the rest applies: after that it can load no library
// (src/cvcMedia/CMakeLists.txt).
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cvc/ariadne/media_feed.h>
#include <cvc/ariadne/sandbox_players.h>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/ariadne/sandbox_readers.h>
#include <cvc/core/app.h>
#include <cvc/media/decoder.h>
#include <cvc/media/player.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace ca = cvc::ariadne;
namespace am = cvc::ariadne::media;

namespace {

int failures = 0;

void chk(bool ok, const std::string &what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok)
    ++failures;
}

bool wait_for(const std::function<bool()> &cond, double seconds = 10.0) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
  while (std::chrono::steady_clock::now() < end) {
    if (cond())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return cond();
}

std::string read_file(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct Decoded {
  bool opened = false;
  std::string why;
  am::FeedOpened info;
  std::vector<am::FeedPicture> pictures;
  std::vector<float> samples;
  double first_sound = -1.0;
};

// `bytes` decoded to the end by `f`, into a 64x36 box.
Decoded decode(am::MediaFeed &f, const std::string &bytes, bool video = true) {
  Decoded d;
  am::FeedOptions o;
  o.video = video;
  o.box_w = 64;
  o.box_h = 36;
  d.opened = f.open(bytes, o, d.info, d.why);
  if (!d.opened)
    return d;
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (std::chrono::steady_clock::now() < end) {
    std::vector<am::FeedPicture> pictures;
    std::vector<am::FeedSound> sound;
    const bool more = f.step(pictures, sound, 0.0);
    for (am::FeedPicture &p : pictures)
      d.pictures.push_back(std::move(p));
    for (const am::FeedSound &s : sound) {
      if (d.first_sound < 0.0 && d.samples.empty())
        d.first_sound = s.pts;
      d.samples.insert(d.samples.end(), s.samples.begin(), s.samples.end());
    }
    if (!more)
      break;
  }
  d.why = f.failure();
  return d;
}

} // namespace

int main() {
  if (!cvc::media::have_media_decoder()) {
    std::printf("skip: cvcMedia built without FFmpeg\n");
    return 0;
  }
  const std::filesystem::path bin = ca::sandbox_binary("ari-sandbox-media");
  chk(!bin.empty(), "ari-sandbox-media is beside libcvc");
  if (bin.empty())
    return 1;
  ca::SandboxOptions opt;
  opt.binary = bin;
  ca::SandboxLauncher launcher(opt);
  const std::shared_ptr<ca::SandboxProcess> p = launcher.start("media");
  const bool started = p && p->wait(ca::SandboxState::running, 60.0);
  chk(started, "it starts (" + (p ? p->reason() : std::string("none")) + ")");
  if (!p || p->state() != ca::SandboxState::running)
    return 1;
  const std::vector<std::string> caps = p->hello().capabilities;
  chk(std::find(caps.begin(), caps.end(), ca::kSandboxPlayersCapability) != caps.end(),
      "its Hello names players");
#if defined(_WIN32)
  chk(!p->confined(), "without the win32k lockdown it is not confined (until ffmpeg-lgpl's fix)");
  const std::vector<std::string> mods = p->modules();
  std::string ff;
  for (const std::string &m : mods)
    if (m.compare(0, 2, "av") == 0 || m.compare(0, 2, "sw") == 0)
      ff += " " + m;
  chk(!ff.empty(), "it loaded FFmpeg in its warm-up, before its token and mitigations held");
#endif
  const auto decodes = std::make_shared<ca::SandboxDecodeRoute>();
  decodes->set_process(p);
  const auto players = std::make_shared<ca::SandboxPlayerRoute>(decodes);
  players->set_process(p);

  const std::string clip = read_file(std::string(CVC_MEDIA_TEST_DATA) + "/clip.webm");
  const std::string tone = read_file(std::string(CVC_MEDIA_TEST_DATA) + "/tone.opus");
  chk(!clip.empty() && !tone.empty(), "the clip and the tone read");
  { // the same, there and here
    std::unique_ptr<am::MediaFeed> there_feed = players->feed();
    std::unique_ptr<am::MediaFeed> here_feed = cvc::media::make_decoder_feed();
    const Decoded there = decode(*there_feed, clip);
    const Decoded here = decode(*here_feed, clip);
    chk(there.opened, "it opens the clip there (" + there.why + ")");
    chk(there.why.empty(), "and decodes it to the end (" + there.why + ")");
    chk(there.info.duration == here.info.duration && there.info.video && there.info.audio,
        "with the clip's duration (" + std::to_string(there.info.duration) + " s), video, sound");
    chk(there.pictures.size() == here.pictures.size() && !here.pictures.empty(),
        "the same pictures (" + std::to_string(there.pictures.size()) + " there, " +
            std::to_string(here.pictures.size()) + " here)");
    bool same = there.pictures.size() == here.pictures.size();
    for (std::size_t i = 0; same && i < here.pictures.size(); ++i) {
      const cvc::image &a = there.pictures[i].image, &b = here.pictures[i].image;
      same = a.width() == b.width() && a.height() == b.height() &&
             there.pictures[i].pts == here.pictures[i].pts &&
             std::memcmp(a.data(), b.data(),
                         static_cast<std::size_t>(a.width()) * a.height() * 4) == 0;
    }
    chk(same, "picture for picture, pixel for pixel, at the same times");
    chk(there.samples.size() == here.samples.size() && there.first_sound == here.first_sound,
        "the same sound (" + std::to_string(there.samples.size() / am::kFeedChannels) +
            " frames there from " + std::to_string(there.first_sound) + " s, " +
            std::to_string(here.samples.size() / am::kFeedChannels) + " here from " +
            std::to_string(here.first_sound) + " s)");
    chk(there.samples == here.samples, "sample for sample");
    const Decoded tone_there = decode(*players->feed(), tone, false);
    chk(tone_there.opened && tone_there.pictures.empty() &&
            tone_there.samples.size() / am::kFeedChannels > am::kFeedRate,
        "the tone there: sound only, 1.5 s");
    const Decoded bad = decode(*players->feed(), "not media at all");
    chk(!bad.opened && !bad.why.empty(), "bytes that are no media fail there (" + bad.why + ")");
    chk(players->stats().refused == 0, "nothing it sent was refused");
  }
  { // a player made with its route
    cvc::app app;
    am::PlayerSource src;
    src.app = &app;
    src.uri = "file://clip.webm";
    src.base = CVC_MEDIA_TEST_DATA;
    src.video = true;
    src.frame_w = 64;
    src.frame_h = 36;
    src.feed = ca::SandboxPlayerRoute::route_of(players);
    cvc::media::PlayerOptions po;
    po.audio = false;
    const std::uint64_t before = players->stats().opened;
    std::unique_ptr<am::Player> pl = cvc::media::make_ffmpeg_player(src, po);
    chk(pl != nullptr, "a player for the clip");
    chk(wait_for([&] { return pl->state() == am::PlayerState::Ready; }), "it opens to ready");
    chk(players->stats().opened == before + 1, "decoded in the process");
    cvc::image f;
    long gen = 0;
    chk(wait_for([&] { return pl->frame(f, gen); }), "its first picture shows");
    pl->play();
    bool ok = wait_for([&] {
      pl->frame(f, gen);
      return pl->position() > 0.2;
    });
    chk(ok, "it plays (" + std::to_string(pl->position()) + " s)");
    pl->seek(1.5);
    ok = wait_for([&] { return pl->position() >= 1.45; });
    chk(ok, "a seek moves the clock (" + std::to_string(pl->position()) + " s)");
    ok = wait_for([&] {
      pl->frame(f, gen);
      return pl->state() == am::PlayerState::Ended;
    });
    chk(ok, "it plays to the end");
    // The process going: the player fails, saying so, and is never decoded here instead.
    pl->play();
    p->close();
    ok = wait_for([&] {
      pl->frame(f, gen);
      return pl->state() == am::PlayerState::Failed;
    });
    chk(ok, "when its process goes the player fails (" + pl->error() + ")");
    chk(pl->error().find("its sandbox process stopped") != std::string::npos,
        "saying its process stopped");
  }
  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
}

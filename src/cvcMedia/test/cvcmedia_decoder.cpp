// cvcMedia's decoder alone (cvc/media/decoder.h, SH17d-7), linked without cvcMedia, so without
// SDL3: a 2 s VP8 + Opus clip decodes to pictures fitted into the box, in time order, and to about
// 2 s of 48 kHz stereo sound; a new box takes effect; a seek drops what comes before its target; a
// sound-only file has no pictures; an audio: widget's ask takes no pictures; bytes that are no
// media fail, saying why. As a feed (make_decoder_feed) it opens to the same. Without FFmpeg in
// the build it checks the decoder is reported absent and fails to open, saying so.
#include <cmath>
#include <cstdio>
#include <cvc/media/decoder.h>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace am = cvc::ariadne::media;

namespace {

int failures = 0;

void chk(bool ok, const std::string &what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok)
    ++failures;
}

std::string read_file(const std::string &name) {
  std::ifstream in(std::string(CVC_MEDIA_TEST_DATA) + "/" + name, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct Decoded {
  std::vector<am::FeedPicture> pictures;
  std::vector<am::FeedSound> sound;
  std::size_t frames = 0; // sound frames (a sample for each channel)
  int steps = 0;
};

// Steps `d` to the end, at most `limit` steps.
Decoded drain(cvc::media::media_decoder &d, double drop_before = 0.0, int limit = 20000) {
  Decoded out;
  while (out.steps < limit) {
    ++out.steps;
    const std::size_t before = out.sound.size();
    const bool more = d.step(out.pictures, out.sound, drop_before);
    for (std::size_t i = before; i < out.sound.size(); ++i)
      out.frames += out.sound[i].samples.size() / am::kFeedChannels;
    if (!more)
      break;
  }
  return out;
}

} // namespace

int main() {
  const std::string clip = read_file("clip.webm"), tone = read_file("tone.opus");
  chk(!clip.empty() && !tone.empty(), "the test media are there");
  am::FeedOptions both;
  both.box_w = 64;
  both.box_h = 36;
  if (!cvc::media::have_media_decoder()) {
    std::string why;
    chk(!cvc::media::media_decoder::open(clip, both, why), "without FFmpeg it opens nothing");
    chk(why.find("no media decoder") != std::string::npos, "saying so (" + why + ")");
    std::printf("skip: built without FFmpeg\n");
    std::printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
  }
  { // the clip: pictures and sound, in order
    std::string why;
    auto d = cvc::media::media_decoder::open(clip, both, why);
    chk(d != nullptr, "the clip opens (" + why + ")");
    if (!d)
      return 1;
    chk(d->has_video() && d->has_audio(), "with pictures and sound");
    chk(d->duration() > 1.9 && d->duration() < 2.1,
        "its duration is the clip's 2 s (" + std::to_string(d->duration()) + ")");
    const Decoded all = drain(*d);
    chk(all.pictures.size() >= 20, "it decodes its pictures (" +
                                       std::to_string(all.pictures.size()) + " in " +
                                       std::to_string(all.steps) + " steps)");
    bool fit = true, rgba = true, ordered = true;
    double last = -1.0;
    for (const am::FeedPicture &p : all.pictures) {
      fit = fit && p.image.width() <= 64 && p.image.height() <= 36 && p.image.width() >= 60;
      rgba = rgba && p.image.format() == cvc::image::pixel_format::RGBA;
      ordered = ordered && p.pts >= last;
      last = p.pts;
    }
    chk(fit, "each fits the 64x36 box");
    chk(rgba, "as RGBA");
    chk(ordered, "in time order, the last at " + std::to_string(last) + " s");
    const double seconds = static_cast<double>(all.frames) / am::kFeedRate;
    chk(seconds > 1.8 && seconds < 2.2,
        "and about 2 s of 48 kHz stereo sound (" + std::to_string(seconds) + " s)");
    // Opus starts a little before 0 (its pre-skip), as FFmpeg times it.
    const double first_sound = all.sound.empty() ? 99.0 : all.sound.front().pts;
    chk(std::abs(first_sound) < 0.1,
        "its sound timed from the start (" + std::to_string(first_sound) + " s)");

    // Again, from the start, into a smaller box: the box takes effect.
    d->seek(0.0);
    d->set_box(32, 18);
    const Decoded small = drain(*d);
    bool smaller = !small.pictures.empty();
    for (const am::FeedPicture &p : small.pictures)
      smaller = smaller && p.image.width() <= 32 && p.image.height() <= 18;
    chk(smaller, "a new box fits the pictures after it (" + std::to_string(small.pictures.size()) +
                     " pictures)");

    // A seek: what comes before its target is dropped.
    d->seek(1.5);
    const Decoded late = drain(*d, 1.5);
    bool after = !late.pictures.empty();
    for (const am::FeedPicture &p : late.pictures)
      after = after && p.pts + 0.05 >= 1.5;
    chk(after, "after a seek to 1.5 s, nothing before it (" + std::to_string(late.pictures.size()) +
                   " pictures)");
    const double late_seconds = static_cast<double>(late.frames) / am::kFeedRate;
    chk(late_seconds > 0.3 && late_seconds < 0.7,
        "and about 0.5 s of sound (" + std::to_string(late_seconds) + " s)");
  }
  { // an audio: widget's ask: no pictures
    am::FeedOptions sound_only;
    sound_only.video = false;
    std::string why;
    auto d = cvc::media::media_decoder::open(clip, sound_only, why);
    chk(d && !d->has_video() && d->has_audio(), "an audio: widget's ask takes no pictures");
    if (d)
      chk(drain(*d).pictures.empty(), "and none come");
  }
  { // sound only
    std::string why;
    auto d = cvc::media::media_decoder::open(tone, both, why);
    chk(d && !d->has_video() && d->has_audio(), "the tone opens, sound only (" + why + ")");
    if (d) {
      const Decoded all = drain(*d);
      const double seconds = static_cast<double>(all.frames) / am::kFeedRate;
      chk(all.pictures.empty() && seconds > 1.3 && seconds < 1.7,
          "1.5 s of sound and no picture (" + std::to_string(seconds) + " s)");
    }
  }
  { // no media
    std::string why;
    chk(!cvc::media::media_decoder::open("no media at all", both, why), "bytes that are no media");
    chk(!why.empty(), "fail, saying why (" + why + ")");
    am::FeedOptions silent;
    silent.audio = false;
    silent.video = false;
    why.clear();
    const bool neither = !cvc::media::media_decoder::open(tone, silent, why);
    chk(neither && !why.empty(), "an ask for neither fails (" + why + ")");
  }
  { // as a feed
    std::unique_ptr<am::MediaFeed> f = cvc::media::make_decoder_feed();
    am::FeedOpened opened;
    std::string why;
    chk(f->open(clip, both, opened, why), "as a feed, the clip opens");
    chk(opened.video && opened.audio && opened.duration > 1.9,
        "with what it has (" + std::to_string(opened.duration) + " s)");
    std::vector<am::FeedPicture> pictures;
    std::vector<am::FeedSound> sound;
    for (int i = 0; i < 400 && pictures.empty(); ++i)
      if (!f->step(pictures, sound, 0.0))
        break;
    chk(!pictures.empty(), "and steps to its first picture");
  }
  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
}

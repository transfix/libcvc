// The speech service's decoder (cvc/media/speech_decoder.h): registered on an app, it opens a
// sound file (an Opus tone) and a video file (a 2 s VP8 + Opus clip) for their sound alone, mixed
// to one channel at 48 kHz, as long as the file; a video with no sound, and bytes that are no
// media, are refused, saying why. Without FFmpeg in the build it registers nothing.
#include <cmath>
#include <cstdio>
#include <cvc/ariadne/speech/speech.h>
#include <cvc/core/app.h>
#include <cvc/media/decoder.h>
#include <cvc/media/speech_decoder.h>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace sp = cvc::ariadne::speech;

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

struct Heard {
  std::vector<float> mono;
  double duration = 0.0;
  int rate = 0;
  int steps = 0;
  double rms() const {
    double sum = 0.0;
    for (float v : mono)
      sum += double(v) * v;
    return mono.empty() ? 0.0 : std::sqrt(sum / double(mono.size()));
  }
};

Heard drain(sp::audio_decoder &d, int limit = 20000) {
  Heard h;
  h.rate = d.rate();
  h.duration = d.duration();
  while (h.steps < limit) {
    ++h.steps;
    if (!d.step(h.mono))
      break;
  }
  return h;
}

} // namespace

int main() {
  cvc::app app;
  const bool registered = cvc::media::register_speech_decoder(app);
  const sp::audio_decoder_factory f = sp::speech_service::for_app(app).decoder();
  if (!cvc::media::have_media_decoder()) {
    chk(!registered && !f, "without FFmpeg nothing is registered");
    return failures ? 1 : 0;
  }
  chk(registered && bool(f), "registered on the app's speech service");
  if (!f)
    return 1;
  const std::string tone = read_file("tone.opus"), clip = read_file("clip.webm"),
                    silent = read_file("clip.mp4");
  chk(!tone.empty() && !clip.empty() && !silent.empty(), "the test media are there");

  std::string why;
  std::unique_ptr<sp::audio_decoder> d = f(tone, why);
  chk(bool(d), "the Opus tone opens (" + why + ")");
  if (d) {
    const Heard h = drain(*d);
    chk(h.rate == 48000, "at 48 kHz (" + std::to_string(h.rate) + ")");
    const double secs = double(h.mono.size()) / 48000.0;
    chk(h.duration > 0.0 && std::fabs(secs - h.duration) < 0.1,
        "as long as the file: " + std::to_string(secs) + " s of " + std::to_string(h.duration));
    chk(h.rms() > 0.01, "with sound in it (rms " + std::to_string(h.rms()) + ")");
  }

  why.clear();
  d = f(clip, why);
  chk(bool(d), "a video's sound opens (" + why + ")");
  if (d) {
    const Heard h = drain(*d);
    const double secs = double(h.mono.size()) / 48000.0;
    chk(std::fabs(secs - 2.0) < 0.15,
        "about 2 s of it, one channel: " + std::to_string(secs) + " s");
    chk(h.rms() > 0.001, "with sound in it (rms " + std::to_string(h.rms()) + ")");
  }

  why.clear();
  d = f(silent, why);
  chk(!d && !why.empty(), "a video with no sound is refused: " + why);

  why.clear();
  d = f("these bytes are no media at all", why);
  chk(!d && !why.empty(), "bytes that are no media are refused: " + why);

  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
}

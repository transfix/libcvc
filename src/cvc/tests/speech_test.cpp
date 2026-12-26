/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Ariadne speech, phase SP0 (docs/roadmap/ARIADNE_SPEECH.md; cvc/ariadne/speech/speech.h): the
// audio and text helpers, the choice of provider under the policy, the service's clips and the
// user's choices, the fake provider, and the documents' forms run as programs on the app's
// scheduler: a recording transcribed, text spoken to the speakers, a clip and a stream, a picked
// file's text, live listening on a mic stream, and the lists, capabilities and choices.

#include "local_http_server.h"

#include <atomic>
#include <boost/any.hpp>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/conference/room_media.h>
#include <cvc/ariadne/files.h>
#include <cvc/ariadne/saved_settings.h>
#include <cvc/ariadne/speech/speech.h>
#include <cvc/ariadne/stream/stream.h>
#include <cvc/ariadne/stream/stream_channel.h>
#include <cvc/ariadne/uri.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/media/voice_mixer.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/process.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace se = cvc::state_exec;
namespace sp = cvc::ariadne::speech;
namespace sx = cvc::ariadne::stream;
namespace cf = cvc::ariadne::conference;
using steady = std::chrono::steady_clock;

constexpr double kPi = 3.14159265358979323846;

// SECONDS of a tone at HZ and AMP (0: quiet), appended to OUT at RATE.
void tone(std::vector<float> &out, int rate, double seconds, double hz, float amp) {
  const auto n = static_cast<std::size_t>(seconds * rate);
  for (std::size_t i = 0; i < n; ++i)
    out.push_back(amp * static_cast<float>(std::sin(2.0 * kPi * hz * i / rate)));
}

double rms(const std::vector<float> &v, std::size_t from, std::size_t n) {
  double s = 0.0;
  for (std::size_t i = from; i < from + n && i < v.size(); ++i)
    s += static_cast<double>(v[i]) * v[i];
  return n ? std::sqrt(s / static_cast<double>(n)) : 0.0;
}

// A recording of two sounds: 0.5 s, 0.5 s of quiet, 0.3 s, 0.3 s of quiet, at 16 kHz.
sp::pcm two_sounds() {
  sp::pcm p;
  p.rate = 16000;
  tone(p.samples, p.rate, 0.5, 300.0, 0.5f);
  tone(p.samples, p.rate, 0.5, 0.0, 0.0f);
  tone(p.samples, p.rate, 0.3, 300.0, 0.5f);
  tone(p.samples, p.rate, 0.3, 0.0, 0.0f);
  return p;
}

// ---- helpers ----

void set_env(const char *name, const char *value) {
#ifdef _WIN32
  _putenv_s(name, value);
#else
  setenv(name, value, 1);
#endif
}

// The engines a developer has installed are not this test's: its providers are the fake and the
// stand-ins below.
class NoNativeEngines : public ::testing::Environment {
public:
  void SetUp() override { set_env("CVC_SPEECH_NATIVE", "0"); }
};
::testing::Environment *const kNoNativeEngines =
    ::testing::AddGlobalTestEnvironment(new NoNativeEngines);

TEST(SpeechAudio, ResamplingKeepsLengthAndLoudness) {
  std::vector<float> in;
  tone(in, 48000, 1.0, 440.0, 0.5f);
  const std::vector<float> down = sp::resample(in, 48000, 16000);
  EXPECT_NEAR(static_cast<double>(down.size()), 16000.0, 2.0);
  EXPECT_NEAR(rms(down, 100, 15000), 0.5 / std::sqrt(2.0), 0.02);
  const std::vector<float> up = sp::resample(down, 16000, 24000);
  EXPECT_NEAR(static_cast<double>(up.size()), 24000.0, 3.0);
  // In pieces, as a stream comes: the same samples as whole.
  sp::resampler r(48000, 16000);
  std::vector<float> pieces;
  for (std::size_t at = 0; at < in.size(); at += 1024)
    r.push(in.data() + at, std::min<std::size_t>(1024, in.size() - at), pieces);
  ASSERT_EQ(pieces.size(), down.size());
  for (std::size_t i = 0; i < down.size(); i += 997)
    EXPECT_NEAR(pieces[i], down[i], 1e-5);
  // Stereo to mono averages the channels.
  const float lr[4] = {1.0f, 0.0f, 0.5f, 0.5f};
  const std::vector<float> m = sp::to_mono(lr, 2, 2);
  EXPECT_FLOAT_EQ(m[0], 0.5f);
  EXPECT_FLOAT_EQ(m[1], 0.5f);
}

TEST(SpeechAudio, WavRoundTripsAndOtherWavsRead) {
  const sp::pcm p = two_sounds();
  const std::string wav = sp::wav_bytes(p);
  EXPECT_TRUE(sp::looks_like_wav(wav));
  EXPECT_EQ(wav.size(), 44 + p.samples.size() * 2);
  sp::pcm back;
  std::string why;
  ASSERT_TRUE(sp::read_wav(wav, back, &why)) << why;
  EXPECT_EQ(back.rate, 16000);
  ASSERT_EQ(back.samples.size(), p.samples.size());
  for (std::size_t i = 0; i < p.samples.size(); i += 101)
    EXPECT_NEAR(back.samples[i], p.samples[i], 1.0 / 16000.0);

  // 32-bit float stereo, its channels averaged.
  std::string f;
  const auto u32 = [&](std::uint32_t v) {
    for (int i = 0; i < 4; ++i)
      f.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
  };
  const auto u16 = [&](std::uint16_t v) {
    f.push_back(static_cast<char>(v & 0xff));
    f.push_back(static_cast<char>(v >> 8));
  };
  f += "RIFF";
  u32(36 + 16);
  f += "WAVEfmt ";
  u32(16);
  u16(3);
  u16(2);
  u32(8000);
  u32(8000 * 8);
  u16(8);
  u16(32);
  f += "data";
  u32(16);
  for (float x : {0.25f, 0.75f, -1.0f, 0.0f}) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &x, 4);
    u32(bits);
  }
  sp::pcm st;
  ASSERT_TRUE(sp::read_wav(f, st, &why)) << why;
  EXPECT_EQ(st.rate, 8000);
  ASSERT_EQ(st.samples.size(), 2u);
  EXPECT_FLOAT_EQ(st.samples[0], 0.5f);
  EXPECT_FLOAT_EQ(st.samples[1], -0.5f);

  EXPECT_FALSE(sp::read_wav("ID3\x04 an mp3", st, &why));
  EXPECT_NE(why.find("not a WAV file"), std::string::npos) << why;
}

TEST(SpeechText, PlainTextIsUtf8Or16WithItsLinesMadeNewlines) {
  std::string out, why;
  ASSERT_TRUE(sp::plain_text("\xEF\xBB\xBFHello.\r\nWorld\rend", out, &why)) << why;
  EXPECT_EQ(out, "Hello.\nWorld\nend");
  // UTF-16 LE and BE, with a character past the BMP.
  const std::string le("\xFF\xFE"
                       "h\0i\0=\0\x3D\xD8\x00\xDE",
                       12);
  ASSERT_TRUE(sp::plain_text(le, out, &why)) << why;
  EXPECT_EQ(out, "hi=\xF0\x9F\x98\x80");
  const std::string be("\xFE\xFF\0o\0k", 6);
  ASSERT_TRUE(sp::plain_text(be, out, &why)) << why;
  EXPECT_EQ(out, "ok");
  EXPECT_FALSE(sp::plain_text("bad \xC0\xAF", out, &why));
  EXPECT_NE(why.find("not UTF-8"), std::string::npos);
  EXPECT_FALSE(sp::plain_text(std::string("a\0b", 3), out, &why));

  EXPECT_EQ(sp::text_type_of("text/plain; charset=utf-8", "x"), "text/plain");
  EXPECT_EQ(sp::text_type_of("application/octet-stream", "Notes.MD"), "text/markdown");
  EXPECT_EQ(sp::text_type_of("", "a.txt"), "text/plain");
  EXPECT_EQ(sp::text_type_of("application/pdf", "a.pdf"), "");
  EXPECT_EQ(sp::text_type_of("", "a.docx"), "");
}

TEST(SpeechText, TextIsSplitIntoSentencesAndLines) {
  const auto p = sp::split_for_speech(
      "One. Two!  \"Three?\" she asked\n\nFive (six.) Seven, e.g. eight.\nNine");
  ASSERT_EQ(p.size(), 6u) << p.size();
  EXPECT_EQ(p[0], "One.");
  EXPECT_EQ(p[1], "Two!");
  EXPECT_EQ(p[2], "\"Three?\" she asked");
  EXPECT_EQ(p[3], "Five (six.)");
  EXPECT_EQ(p[4], "Seven, e.g. eight.");
  EXPECT_EQ(p[5], "Nine");
  // A piece longer than the cap is cut at a space.
  const std::string longer(30, 'a');
  const auto cut = sp::split_for_speech(longer + " " + longer + " " + longer, 64);
  ASSERT_EQ(cut.size(), 2u);
  EXPECT_EQ(cut[0], longer + " " + longer);
  EXPECT_TRUE(sp::split_for_speech(" \n \n").empty());
}

// ---- choosing ----

// The fake provider with another name, as if it ran on the room's server, with its own model too.
class remote_provider : public sp::provider {
public:
  std::string name() const override { return "server"; }
  std::string where() const override { return "the server"; }
  bool local() const override { return false; }
  std::vector<sp::model_info> models(const std::string &task) override {
    std::vector<sp::model_info> ms = _inner->models(task);
    if (task.empty() || task == "asr") {
      sp::model_info big = ms.front();
      big.id = "big-asr";
      ms.push_back(big);
    }
    return ms;
  }
  std::vector<sp::voice_info> voices(const std::string &m) override { return _inner->voices(m); }
  se::value_t caps() override { return se::make_dict(); }
  std::unique_ptr<sp::session> transcribe(sp::transcribe_request r) override {
    if (r.model == "big-asr")
      r.model = "fake-asr";
    return _inner->transcribe(std::move(r));
  }
  std::unique_ptr<sp::live_session> listen(sp::listen_request r) override {
    return _inner->listen(std::move(r));
  }
  std::unique_ptr<sp::session> speak(sp::say_request r) override {
    return _inner->speak(std::move(r));
  }

private:
  std::shared_ptr<sp::provider> _inner = sp::make_fake_provider();
};

TEST(SpeechChoice, LocalFirstThenThePolicyDecidesTheServer) {
  const auto fake = sp::make_fake_provider();
  const auto server = std::make_shared<remote_provider>();
  sp::policy p;
  EXPECT_NE(sp::choose({}, "asr", "", true, p).why.find("no speech provider"), std::string::npos);

  // The server first in the list, the local one is still chosen first.
  sp::choice c = sp::choose({server, fake}, "asr", "auto", true, p);
  ASSERT_TRUE(c.ok()) << c.why;
  EXPECT_EQ(c.chosen->name(), "fake");
  EXPECT_EQ(c.model.id, "fake-asr");
  EXPECT_EQ(c.model.where, "this device");
  EXPECT_NE(c.why.find("local first"), std::string::npos) << c.why;

  // A model only the server has: refused until the room offers it and the user allows uploads.
  c = sp::choose({fake, server}, "asr", "big-asr", true, p);
  EXPECT_FALSE(c.ok());
  EXPECT_NE(c.why.find("speech.room.server"), std::string::npos) << c.why;
  p.room_server = true;
  c = sp::choose({fake, server}, "asr", "big-asr", true, p);
  EXPECT_FALSE(c.ok());
  EXPECT_NE(c.why.find("needs your OK"), std::string::npos) << c.why;
  p.server_audio = "deny";
  EXPECT_NE(sp::choose({fake, server}, "asr", "big-asr", true, p).why.find("off the server"),
            std::string::npos);
  p.server_audio = "allow";
  c = sp::choose({fake, server}, "asr", "big-asr", true, p);
  ASSERT_TRUE(c.ok()) << c.why;
  EXPECT_EQ(c.chosen->name(), "server");
  // In a call room, audio stays here, whatever the user allows; text may still go.
  p.call_room = true;
  EXPECT_NE(sp::choose({fake, server}, "asr", "big-asr", true, p).why.find("call room"),
            std::string::npos);
  p.placement = "server";
  c = sp::choose({fake, server}, "tts", "", false, p);
  ASSERT_TRUE(c.ok()) << c.why;
  EXPECT_EQ(c.chosen->name(), "server");
  // Placement local never takes the server.
  p.placement = "local";
  p.call_room = false;
  EXPECT_FALSE(sp::choose({fake, server}, "asr", "big-asr", true, p).ok());
  // A model nobody has says how to get one, and is never swapped for another.
  p.placement = "auto";
  c = sp::choose({fake, server}, "tts", "kokoro-82m", false, p);
  EXPECT_FALSE(c.ok());
  EXPECT_NE(c.why.find("no provider here has kokoro-82m"), std::string::npos) << c.why;
  EXPECT_NE(c.why.find("cvcpkg install"), std::string::npos) << c.why;
}

// ---- the service ----

TEST(SpeechService, ClipsAreKeptAndForgotten) {
  cvc::app app;
  sp::speech_service &svc = sp::speech_service::for_app(app);
  sp::register_speech_intrinsics(app); // the speech:// scheme
  const std::string uri = svc.keep_clip(two_sounds());
  EXPECT_EQ(uri, "speech://clip/1");
  ASSERT_TRUE(svc.clip(uri));
  EXPECT_EQ(svc.clip(uri)->rate, 16000);
  const cvc::ariadne::UriResult r = cvc::ariadne::resolve(app, uri);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.content.compare(0, 4, "RIFF"), 0);
  EXPECT_TRUE(svc.forget_clip(uri));
  EXPECT_FALSE(svc.forget_clip(uri));
  EXPECT_FALSE(cvc::ariadne::resolve(app, uri).ok);
  for (std::size_t i = 0; i < sp::kClipsMax; ++i)
    ASSERT_FALSE(svc.keep_clip(sp::pcm{16000, {0.0f}}).empty());
  std::string why;
  EXPECT_TRUE(svc.keep_clip(sp::pcm{16000, {0.0f}}, &why).empty());
  EXPECT_NE(why.find("too many clips"), std::string::npos);
}

TEST(SpeechService, TheUsersChoicesAreKeptInTheStore) {
  const auto store = cvc::ariadne::memory_settings_store();
  {
    cvc::app app;
    sp::speech_service &svc = sp::speech_service::for_app(app);
    svc.set_prefs_store(store);
    sp::prefs p;
    p.tts_model = "fake-tts";
    p.voice = "low";
    p.server_audio = "deny";
    std::string why;
    ASSERT_TRUE(svc.set_prefs(p, &why)) << why;
    p.server_audio = "maybe";
    EXPECT_FALSE(svc.set_prefs(p, &why));
    EXPECT_NE(why.find("allow, ask or deny"), std::string::npos);
    EXPECT_EQ(svc.get_prefs().server_audio, "deny") << "a refused set changes nothing";
  }
  cvc::app again;
  sp::speech_service &svc = sp::speech_service::for_app(again);
  EXPECT_EQ(svc.get_prefs(), sp::prefs()) << "nothing before the store is set";
  svc.set_prefs_store(store);
  EXPECT_EQ(svc.get_prefs().voice, "low");
  EXPECT_EQ(svc.get_prefs().tts_model, "fake-tts");
  EXPECT_EQ(svc.get_prefs().server_audio, "deny");
}

// ---- the fake provider ----

TEST(SpeechFake, ItHearsSoundsAndSpeaksTones) {
  const auto fake = sp::make_fake_provider();
  sp::transcribe_request r;
  r.model = "fake-asr";
  r.audio = two_sounds();
  auto s = fake->transcribe(r);
  std::vector<sp::event> evs;
  while (!s->pump(4, evs)) {
  }
  std::vector<sp::segment> segs;
  for (const sp::event &e : evs)
    if (e.kind == sp::event::type::final)
      segs.insert(segs.end(), e.segments.begin(), e.segments.end());
  ASSERT_EQ(segs.size(), 2u);
  EXPECT_EQ(segs[0].text, "sound 1");
  EXPECT_NEAR(segs[0].start, 0.0, 0.021);
  EXPECT_NEAR(segs[0].end, 0.5, 0.021);
  EXPECT_EQ(segs[1].text, "sound 2");
  EXPECT_NEAR(segs[1].start, 1.0, 0.021);
  EXPECT_NEAR(segs[1].end, 1.3, 0.021);
  EXPECT_EQ(evs.back().kind, sp::event::type::done);
  EXPECT_EQ(evs.back().language, "en");

  sp::say_request say;
  say.model = "fake-tts";
  say.voice = "low";
  say.text = "Hello."; // 6 characters: 0.36 s of tone, then 0.2 s of quiet
  auto t = fake->speak(say);
  std::vector<sp::event> audio;
  while (!t->pump(3, audio)) {
  }
  std::vector<float> spoken;
  for (const sp::event &e : audio)
    if (e.kind == sp::event::type::audio) {
      EXPECT_EQ(e.rate, 24000);
      spoken.insert(spoken.end(), e.audio.begin(), e.audio.end());
    }
  EXPECT_NEAR(static_cast<double>(spoken.size()) / 24000.0, 0.56, 0.001);
  EXPECT_GT(rms(spoken, 2400, 2400), 0.15);
  EXPECT_LT(rms(spoken, 24000 * 36 / 100 + 100, 2400), 1e-6);

  say.voice = "alto";
  EXPECT_THROW(fake->speak(say), std::invalid_argument);
  say.voice = "";
  say.options = se::make_dict({{"speed", se::value_t(2)}});
  EXPECT_THROW(fake->speak(say), std::invalid_argument);
  say.options = se::make_dict({{"fail", se::value_t("engine on fire")}});
  auto f = fake->speak(say);
  std::vector<sp::event> err;
  EXPECT_TRUE(f->pump(1, err));
  ASSERT_EQ(err.size(), 1u);
  EXPECT_EQ(err[0].kind, sp::event::type::error);
  EXPECT_EQ(err[0].text, "engine on fire");
}

// ---- the forms ----

// Runs programs on the app's scheduler with the speech forms bound, as a host's action lane does.
class SpeechForms : public ::testing::Test {
protected:
  void SetUp() override {
    svc().add_provider(sp::make_fake_provider());
    se::async_scheduler &sched = app.exec_scheduler();
    ictx.sched = &sched;
    ictx.root = &cvc::state::instance(app);
    ictx.tracker = &tracker;
    ictx.host = &app.exec_async_host();
    ictx.proc = se::make_process();
    ictx.proc->status = se::process_status::ready;
    env = se::builtins::make_default_environment();
    se::register_intrinsics(env, &ictx);
    sp::register_speech_intrinsics(app); // the speech:// scheme
    sp::bind_speech_intrinsics(app, env, ictx);
  }

  sp::speech_service &svc() { return sp::speech_service::for_app(app); }

  int run(const std::string &program) {
    se::execute_options eo;
    eo.env = env;
    return app.exec_scheduler().execute(program, eo);
  }
  // One frame, as a Runtime pumps it.
  void frame() {
    se::async_scheduler &sched = app.exec_scheduler();
    sched.drain_ingress();
    sched.wake_awaiting();
    sched.sync_step();
    sched.sync_run(200000, 0.1);
  }
  template <class Pred> bool pump_until(Pred pred, double seconds = 30.0) {
    const auto t0 = steady::now();
    while (!pred()) {
      if (std::chrono::duration<double>(steady::now() - t0).count() > seconds)
        return false;
      frame();
      std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    return true;
  }
  bool finished(int pid) {
    const auto info = app.exec_scheduler().get_process_info(pid);
    return !info || se::is_finished(info->status);
  }
  // Run PROGRAM to its end; its exit error ("" when none).
  std::string run_to_end(const std::string &program) {
    const int pid = run(program);
    EXPECT_TRUE(pump_until([&] { return finished(pid); })) << program;
    const auto info = app.exec_scheduler().get_process_info(pid);
    return info ? info->exit_error.value_or(std::string()) : std::string();
  }
  std::string key(const std::string &k) { return app.root()(k).value(); }
  const se::value_t *data(const std::string &k) {
    _held = app.root()(k).data();
    return boost::any_cast<se::value_t>(&_held);
  }
  std::string add_file(const std::string &name, const std::string &bytes,
                       const std::string &type = std::string()) {
    return cvc::ariadne::picked_files(app).add(cvc::ariadne::memory_file_source(name, bytes, type));
  }
  void with_output() {
    out = std::make_shared<cf::media_output>(48000, 1);
    cf::media_output::device d;
    d.open = [](cvc::voice_mixer &, double &period, std::string &name) {
      period = 0.01;
      name = "test";
      return true;
    };
    out->set_device(std::move(d));
    cf::media_output::install(app, out);
  }

  cvc::app app;
  se::memory_tracker tracker;
  se::intrinsics_context ictx;
  se::environment_ptr env;
  std::shared_ptr<cf::media_output> out;
  boost::any _held;
};

TEST_F(SpeechForms, TheListsCapabilitiesAndChoicesShowWhatCanRun) {
  EXPECT_EQ(run_to_end("(state-set \"r.n\" (length (speech.models \"asr\")))"
                       "(state-set \"r.id\" (get-attr (nth (speech.models \"tts\") 0) \"id\"))"
                       "(state-set \"r.all\" (length (speech.models)))"
                       "(state-set \"r.voice\" (get-attr (nth (speech.voices \"fake-tts\") 1) "
                       "\"id\"))"
                       "(state-set \"r.caps\" (get-attr (speech.caps) \"tts\"))"),
            "");
  EXPECT_EQ(key("r.n"), "1");
  EXPECT_EQ(key("r.id"), "fake-tts");
  EXPECT_EQ(key("r.all"), "2");
  EXPECT_EQ(key("r.voice"), "low");
  EXPECT_EQ(key("r.caps"), "true");
  // Mirrored for widgets.
  EXPECT_EQ(key("speech.models.asr.count"), "1");
  ASSERT_NE(data("speech.models.tts"), nullptr);
  EXPECT_EQ(key("speech.caps.providers"), "fake");
  EXPECT_EQ(key("speech.caps.asr"), "1");
  EXPECT_EQ(key("speech.caps.output"), "0") << "no audio output in a test";
  EXPECT_EQ(key("speech.caps.fake.engine"), "fake");

  // The user's choices: set, mirrored, and refused when wrong.
  svc().set_prefs_store(cvc::ariadne::memory_settings_store());
  EXPECT_EQ(run_to_end("(speech.prefs-set (dict \"tts_model\" \"fake-tts\" \"voice\" \"low\"))"
                       "(state-set \"r.err\" (try (speech.prefs-set (dict \"colour\" \"red\"))"
                       "  (catch (ValueError e) (get-attr e \"message\"))))"
                       "(state-set \"r.v\" (get-attr (speech.prefs) \"voice\"))"),
            "");
  EXPECT_EQ(key("r.v"), "low");
  EXPECT_EQ(key("speech.prefs.voice"), "low");
  EXPECT_EQ(key("speech.prefs.tts_model"), "fake-tts");
  EXPECT_NE(key("r.err").find("unknown parameter 'colour'"), std::string::npos) << key("r.err");
  EXPECT_EQ(svc().get_prefs().voice, "low");

  EXPECT_EQ(run_to_end("(state-set \"r.err\" (try (speech.voices \"kokoro\")"
                       "  (catch (ValueError e) (get-attr e \"message\"))))"),
            "");
  EXPECT_NE(key("r.err").find("no provider here has"), std::string::npos) << key("r.err");
}

TEST_F(SpeechForms, ARecordingIsTranscribedFromAPickedFile) {
  const std::string h = add_file("talk.wav", sp::wav_bytes(two_sounds()), "audio/wav");
  EXPECT_EQ(run_to_end("(let ((r (speech.transcribe (dict \"file\" \"" + h +
                       "\"))))"
                       "  (state-set \"r.text\" (get-attr r \"text\"))"
                       "  (state-set \"r.n\" (length (get-attr r \"segments\")))"
                       "  (state-set \"r.end\" (get-attr (nth (get-attr r \"segments\") 1) "
                       "\"end\"))"
                       "  (state-set \"r.provider\" (get-attr r \"provider\"))"
                       "  (state-set \"r.duration\" (get-attr r \"duration\"))"
                       "  (state-set \"r.language\" (get-attr r \"language\")))"),
            "");
  EXPECT_EQ(key("r.text"), "sound 1 sound 2");
  EXPECT_EQ(key("r.n"), "2");
  EXPECT_NEAR(std::stod(key("r.end")), 1.3, 0.021);
  EXPECT_EQ(key("r.provider"), "fake");
  EXPECT_NEAR(std::stod(key("r.duration")), 1.6, 0.001);
  EXPECT_EQ(key("r.language"), "en");
  // The choice, for the component to show.
  EXPECT_EQ(key("speech.provider"), "fake");
  EXPECT_EQ(key("speech.where"), "this device");
  EXPECT_EQ(key("speech.model"), "fake-asr");

  // A file-pick entry is a source too, and the -start form publishes its keys and result.
  EXPECT_EQ(run_to_end("(speech.transcribe-start (dict \"handle\" \"" + h + "\") \"job\")"), "");
  ASSERT_TRUE(pump_until([&] { return key("job.busy") == "0"; }));
  EXPECT_EQ(key("job.status"), "done");
  const se::value_t *r = data("job.result");
  ASSERT_NE(r, nullptr);
  const se::value_t *text = se::field(*r, "text");
  ASSERT_NE(text, nullptr);
  EXPECT_EQ(std::get<std::string>(text->v), "sound 1 sound 2");
}

TEST_F(SpeechForms, WhatCantBeTranscribedSaysWhy) {
  const std::string mp3 = add_file("song.mp3", "ID3\x04 not really", "audio/mpeg");
  const std::string wav = add_file("talk.wav", sp::wav_bytes(two_sounds()), "audio/wav");
  EXPECT_EQ(
      run_to_end(
          "(defun msg (thunk) (try (thunk) (catch (Exception e) (get-attr e \"message\"))))"
          "(state-set \"r.mp3\" (msg (lambda () (speech.transcribe (dict \"file\" \"" +
          mp3 +
          "\")))))"
          "(state-set \"r.stream\" (msg (lambda () (speech.transcribe (dict \"stream\" \"s\")))))"
          "(state-set \"r.gone\" (msg (lambda () (speech.transcribe (dict \"file\" \"file:99\")))))"
          "(state-set \"r.param\" (msg (lambda () (speech.transcribe (dict \"file\" \"" +
          wav +
          "\") (dict \"modle\" \"x\")))))"
          "(state-set \"r.model\" (msg (lambda () (speech.transcribe (dict \"file\" \"" +
          wav +
          "\") (dict \"model\" \"whisper-large-v3\")))))"
          "(state-set \"r.fail\" (msg (lambda () (speech.transcribe (dict \"file\" \"" +
          wav +
          "\") (dict \"options\" (dict \"fail\" \"no GPU\"))))))"
          "(state-set \"r.http\" (msg (lambda () (speech.transcribe (dict \"uri\" "
          "\"https://example.org/a.wav\")))))"),
      "");
  EXPECT_NE(key("r.mp3").find("is not a WAV file"), std::string::npos) << key("r.mp3");
  EXPECT_NE(key("r.mp3").find("no decoder for other formats"), std::string::npos) << key("r.mp3");
  EXPECT_NE(key("r.stream").find("speech-listen"), std::string::npos) << key("r.stream");
  EXPECT_NE(key("r.gone").find("no picked file file:99"), std::string::npos) << key("r.gone");
  EXPECT_NE(key("r.param").find("unknown parameter 'modle'"), std::string::npos) << key("r.param");
  EXPECT_NE(key("r.model").find("no provider here has whisper-large-v3"), std::string::npos)
      << key("r.model");
  EXPECT_NE(key("r.fail").find("no GPU"), std::string::npos) << key("r.fail");
  EXPECT_NE(key("r.http").find("http-request"), std::string::npos) << key("r.http");

  // With no provider at all, the form says so.
  svc().remove_provider("fake");
  EXPECT_EQ(run_to_end("(state-set \"r.none\" (try (speech.transcribe (dict \"file\" \"" + wav +
                       "\")) (catch (ValueError e) (get-attr e \"message\"))))"),
            "");
  EXPECT_NE(key("r.none").find("no speech provider in this host"), std::string::npos)
      << key("r.none");
  EXPECT_EQ(key("speech.provider"), "");
}

// A stand-in for the host's decoder: "FAKE" files hold two_sounds(), given 0.1 s a step.
class fake_decoder : public sp::audio_decoder {
public:
  bool step(std::vector<float> &out) override {
    const std::size_t n = std::min<std::size_t>(1600, _all.samples.size() - _at);
    out.insert(out.end(), _all.samples.begin() + _at, _all.samples.begin() + _at + n);
    _at += n;
    ++steps;
    return _at < _all.samples.size();
  }
  int rate() const override { return 16000; }
  double duration() const override { return _all.seconds(); }
  int steps = 0;

private:
  sp::pcm _all = two_sounds();
  std::size_t _at = 0;
};

TEST_F(SpeechForms, AnotherFormatIsDecodedByTheHostsDecoder) {
  svc().set_decoder([](std::string bytes, std::string &why) -> std::unique_ptr<sp::audio_decoder> {
    if (bytes.rfind("FAKE", 0) != 0) {
      why = "not FAKE audio";
      return nullptr;
    }
    return std::make_unique<fake_decoder>();
  });
  const std::string fake = add_file("talk.fake", "FAKE sound", "audio/x-fake");
  const std::string mp3 = add_file("song.mp3", "ID3\x04 not really", "audio/mpeg");
  EXPECT_EQ(run_to_end("(let ((r (speech.transcribe (dict \"file\" \"" + fake +
                       "\"))))"
                       "  (state-set \"r.text\" (get-attr r \"text\"))"
                       "  (state-set \"r.duration\" (get-attr r \"duration\")))"
                       "(state-set \"r.mp3\" (try (speech.transcribe (dict \"file\" \"" +
                       mp3 + "\")) (catch (Exception e) (get-attr e \"message\"))))"),
            "");
  EXPECT_EQ(key("r.text"), "sound 1 sound 2");
  EXPECT_NEAR(std::stod(key("r.duration")), 1.6, 0.001);
  EXPECT_NE(key("r.mp3").find("song.mp3 (audio/mpeg) could not be read as sound: not FAKE audio"),
            std::string::npos)
      << key("r.mp3");
}

TEST_F(SpeechForms, APickedFileIsAlsoAUri) {
  const std::string h = add_file("talk & notes.wav", sp::wav_bytes(two_sounds()), "audio/wav");
  cvc::ariadne::register_picked_uri_handler(app);
  const std::string uri = cvc::ariadne::picked_uri(h, "talk & notes.wav");
  EXPECT_EQ(uri, "picked://" + h.substr(5) + "/talk%20%26%20notes.wav");
  const cvc::ariadne::UriResult r = cvc::ariadne::resolve(app, uri);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.content, sp::wav_bytes(two_sounds()));
  EXPECT_EQ(run_to_end("(state-set \"r.text\" (get-attr (speech.transcribe (dict \"uri\" \"" + uri +
                       "\")) \"text\"))"),
            "");
  EXPECT_EQ(key("r.text"), "sound 1 sound 2");
  cvc::ariadne::picked_files(app).forget(h);
  const cvc::ariadne::UriResult gone = cvc::ariadne::resolve(app, uri);
  EXPECT_FALSE(gone.ok);
  EXPECT_NE(gone.error.find("forgotten"), std::string::npos) << gone.error;
  EXPECT_FALSE(cvc::ariadne::resolve(app, "picked://x/y").ok);
}

TEST_F(SpeechForms, TextIsSpokenToAClipAndHeardBack) {
  EXPECT_EQ(run_to_end("(let ((s (speech.say \"Hello there. How are you?\" "
                       "                      (dict \"to\" \"clip\" \"voice\" \"low\"))))"
                       "  (state-set \"r.uri\" (get-attr s \"uri\"))"
                       "  (state-set \"r.pieces\" (get-attr s \"pieces\"))"
                       "  (state-set \"r.voice\" (get-attr s \"voice\"))"
                       "  (state-set \"r.text\" (get-attr (speech.transcribe (dict \"uri\" "
                       "                                   (get-attr s \"uri\"))) \"text\")))"),
            "");
  EXPECT_EQ(key("r.uri"), "speech://clip/1");
  EXPECT_EQ(key("r.pieces"), "2");
  EXPECT_EQ(key("r.voice"), "low");
  EXPECT_EQ(key("r.text"), "sound 1 sound 2");
  ASSERT_TRUE(svc().clip("speech://clip/1"));
  EXPECT_EQ(svc().clip("speech://clip/1")->rate, 24000);
  EXPECT_EQ(run_to_end("(state-set \"r.forgot\" (speech.forget \"speech://clip/1\"))"), "");
  EXPECT_EQ(key("r.forgot"), "true");
  EXPECT_EQ(svc().clips(), 0u);

  // The user's voice goes with the user's model; a voice the model lacks is refused at the call.
  svc().set_prefs(sp::prefs{"", "fake-tts", "low", "", "", ""});
  EXPECT_EQ(run_to_end("(state-set \"r.v\" (get-attr (speech.say \"Hi.\" (dict \"to\" \"clip\")) "
                       "\"voice\"))"
                       "(state-set \"r.bad\" (try (speech.say \"Hi.\" (dict \"to\" \"clip\" "
                       "\"voice\" \"alto\")) (catch (ValueError e) (get-attr e \"message\"))))"
                       "(state-set \"r.nothing\" (try (speech.say \"  \" (dict \"to\" \"clip\")) "
                       "(catch (ValueError e) (get-attr e \"message\"))))"
                       "(state-set \"r.local\" (try (speech.say \"Hi.\") "
                       "(catch (ValueError e) (get-attr e \"message\"))))"),
            "");
  EXPECT_EQ(key("r.v"), "low");
  EXPECT_NE(key("r.bad").find("has the voices high, low, not alto"), std::string::npos)
      << key("r.bad");
  EXPECT_NE(key("r.nothing").find("nothing to say"), std::string::npos) << key("r.nothing");
  EXPECT_NE(key("r.local").find("no audio output here"), std::string::npos) << key("r.local");
}

TEST_F(SpeechForms, SpeechPlaysThroughTheMixerAsItIsSpoken) {
  with_output();
  const auto t0 = steady::now();
  EXPECT_EQ(run_to_end("(state-set \"r.d\" (get-attr (speech.say \"Hi.\") \"duration\"))"), "");
  const double took = std::chrono::duration<double>(steady::now() - t0).count();
  // "Hi.": 0.18 s of tone and 0.2 s of quiet, fed in time: the call lasts about as long.
  EXPECT_NEAR(std::stod(key("r.d")), 0.38, 0.001);
  EXPECT_GT(took, 0.25) << "the call returned before the speech had played";
  const std::vector<std::string> peers = out->mixer().peers();
  ASSERT_EQ(peers.size(), 1u);
  EXPECT_EQ(peers[0], "speech:1");

  // Cancelled while it speaks: it goes quiet at once.
  EXPECT_EQ(run_to_end("(state-set \"r.pid\" (speech.say-start \"This one goes on for a good "
                       "while, then some more.\" \"talk\"))"),
            "");
  ASSERT_TRUE(pump_until([&] {
    for (const std::string &p : out->mixer().peers())
      if (p == "speech:2")
        return true;
    return false;
  }));
  EXPECT_EQ(key("talk.busy"), "1");
  EXPECT_EQ(run_to_end("(job.cancel (int (state-get \"r.pid\")))"), "");
  ASSERT_TRUE(pump_until([&] { return key("talk.busy") == "0"; }));
  EXPECT_EQ(key("talk.status"), "cancelled");
  for (const std::string &p : out->mixer().peers())
    EXPECT_NE(p, "speech:2") << "a cancelled voice leaves the mix";
}

TEST_F(SpeechForms, SpeechGoesIntoADocumentStream) {
  sx::stream_params p;
  p.id = "voice";
  p.format.kind = sx::frame_kind::audio_pcm;
  p.format.codec = "f32";
  p.format.sample_rate = 48000;
  p.format.channels = 1;
  p.format.bytes = 1024 * sizeof(float);
  p.subscriber_depth = 64;
  p.expected_subscribers = 1;
  std::unique_ptr<sx::stream> s = sx::stream::open(app, p);
  ASSERT_TRUE(s);
  std::shared_ptr<sx::subscription> sub = s->channel().subscribe(sx::deliver_mode::ring, 64);
  ASSERT_TRUE(sub);
  EXPECT_EQ(
      run_to_end("(speech.say \"Hi.\" (dict \"to\" (dict \"stream\" \"" + s->token() + "\")))"),
      "");
  std::vector<float> got;
  sx::frame_ptr f;
  while (sub->try_pop(f)) {
    ASSERT_EQ(f->size, 1024 * sizeof(float));
    const auto *x = reinterpret_cast<const float *>(f->data);
    got.insert(got.end(), x, x + 1024);
  }
  // 0.38 s at 48 kHz, in whole chunks.
  EXPECT_EQ(got.size() % 1024, 0u);
  EXPECT_NEAR(static_cast<double>(got.size()) / 48000.0, 0.38, 1024.0 / 48000.0 + 0.001);
  EXPECT_GT(rms(got, 4800, 2400), 0.15);
  EXPECT_LT(rms(got, 48000 * 30 / 100, 2400), 1e-3);

  // A stream that is not audio, or not open, is refused at the call.
  EXPECT_EQ(run_to_end("(state-set \"r.err\" (try (speech.say \"Hi.\" (dict \"to\" (dict "
                       "\"stream\" \"nope\"))) (catch (ValueError e) (get-attr e \"message\"))))"),
            "");
  EXPECT_NE(key("r.err").find("no open stream nope"), std::string::npos) << key("r.err");
}

TEST_F(SpeechForms, LiveAudioIsHeardAsItComesAndStopped) {
  sx::stream_params p;
  p.id = "mic";
  p.format.kind = sx::frame_kind::audio_pcm;
  p.format.codec = "f32";
  p.format.sample_rate = 48000;
  p.format.channels = 1;
  p.format.bytes = 1024 * sizeof(float);
  p.subscriber_depth = 8;
  p.expected_subscribers = 1;
  std::unique_ptr<sx::stream> mic = sx::stream::open(app, p);
  ASSERT_TRUE(mic);
  EXPECT_EQ(run_to_end("(state-set \"r.pid\" (speech-listen (dict \"stream\" \"" + mic->token() +
                       "\") \"cap\"))"),
            "");
  EXPECT_EQ(key("cap.busy"), "1");
  EXPECT_EQ(key("cap.provider"), "fake");
  EXPECT_EQ(key("cap.model"), "fake-asr");
  EXPECT_EQ(mic->channel().subscriber_count(), 1u);

  // The stream's one subscriber is taken: another listener is refused, and says why.
  EXPECT_EQ(run_to_end("(state-set \"r.full\" (try (speech-listen (dict \"stream\" \"" +
                       mic->token() +
                       "\") \"cap2\") (catch (Exception e) (get-attr e "
                       "\"message\"))))"),
            "");
  EXPECT_NE(key("r.full").find("takes no more subscribers"), std::string::npos) << key("r.full");

  // 0.5 s of sound, then quiet: a chunk a frame, as a mic gives them.
  double pts = 0.0;
  const auto chunk = [&](float amp) {
    auto pcm = std::make_shared<std::vector<float>>(1024);
    for (int i = 0; i < 1024; ++i)
      (*pcm)[i] = amp * static_cast<float>(std::sin(2.0 * kPi * 440.0 * (pts * 48000 + i) / 48000));
    mic->channel().publish_external(reinterpret_cast<const std::uint8_t *>(pcm->data()),
                                    pcm->size() * sizeof(float), pts, pcm);
    pts += 1024.0 / 48000.0;
    frame();
  };
  for (int i = 0; i < 24; ++i)
    chunk(0.5f);
  ASSERT_TRUE(pump_until([&] { return key("cap.partial") == "sound 1..."; }, 5.0))
      << key("cap.partial");
  for (int i = 0; i < 12; ++i)
    chunk(0.0f);
  ASSERT_TRUE(pump_until([&] { return key("cap.final") == "sound 1"; }, 5.0)) << key("cap.final");
  EXPECT_EQ(key("cap.partial"), "");
  EXPECT_EQ(key("cap.finals"), "1");
  ASSERT_NE(data("cap.segments"), nullptr);

  // Stopped with a sound half heard: it is kept as final.
  for (int i = 0; i < 6; ++i)
    chunk(0.5f);
  EXPECT_EQ(run_to_end("(state-set \"r.stopped\" (speech-stop \"cap\"))"
                       "(state-set \"r.again\" (speech-stop \"nobody\"))"),
            "");
  EXPECT_EQ(key("r.stopped"), "true");
  EXPECT_EQ(key("r.again"), "false");
  ASSERT_TRUE(pump_until([&] { return key("cap.busy") == "0"; }));
  EXPECT_EQ(key("cap.final"), "sound 1\nsound 2");
  EXPECT_EQ(key("cap.status"), "stopped: 2 heard");
  EXPECT_EQ(mic->channel().subscriber_count(), 0u) << "the slot goes back to the stream";
  const se::value_t *r = data("cap.result");
  ASSERT_NE(r, nullptr);
  EXPECT_EQ(std::get<std::string>(se::field(*r, "text")->v), "sound 1\nsound 2");
}

TEST_F(SpeechForms, AFilesTextFillsThePrompt) {
  const std::string txt = add_file("note.txt", "\xEF\xBB\xBFOne.\r\nTwo.");
  const std::string md = add_file("readme.md", "# Title\n\nSome *words*.");
  const std::string pdf = add_file("paper.pdf", "%PDF-1.7", "application/pdf");
  const std::string bin = add_file("blob.txt", std::string("a\0b", 3));
  EXPECT_EQ(
      run_to_end("(defun msg (thunk) (try (thunk) (catch (Exception e) (get-attr e \"message\"))))"
                 "(let ((doc (speech.text-of \"" +
                 txt +
                 "\")))"
                 "  (state-set \"r.text\" (get-attr doc \"text\"))"
                 "  (state-set \"r.type\" (get-attr doc \"type\"))"
                 "  (state-set \"r.chars\" (get-attr doc \"chars\")))"
                 "(state-set \"r.md\" (get-attr (speech.text-of (dict \"handle\" \"" +
                 md +
                 "\")) "
                 "\"type\"))"
                 "(state-set \"r.bytes\" (get-attr (speech.text-of (dict \"bytes\" (string.encode "
                 "\"held\") \"type\" \"text/plain\")) \"text\"))"
                 "(state-set \"r.pdf\" (msg (lambda () (speech.text-of \"" +
                 pdf +
                 "\"))))"
                 "(state-set \"r.bin\" (msg (lambda () (speech.text-of \"" +
                 bin +
                 "\"))))"
                 "(state-set \"r.big\" (msg (lambda () (speech.text-of \"" +
                 txt + "\" (dict \"max_bytes\" 4)))))"),
      "");
  EXPECT_EQ(key("r.text"), "One.\nTwo.");
  EXPECT_EQ(key("r.type"), "text/plain");
  EXPECT_EQ(key("r.chars"), "9");
  EXPECT_EQ(key("r.md"), "text/markdown");
  EXPECT_EQ(key("r.bytes"), "held");
  EXPECT_NE(key("r.pdf").find("SP11"), std::string::npos) << key("r.pdf");
  EXPECT_NE(key("r.bin").find("NUL"), std::string::npos) << key("r.bin");
  EXPECT_NE(key("r.big").find("larger than"), std::string::npos) << key("r.big");
}

// ---- as a host registers them ----

// A headless backend: draws nothing, and reports a click on `click` once.
struct ClickBackend : cvc::ariadne::Backend {
  std::string click;
  cvc::ariadne::Capabilities capabilities() const override {
    cvc::ariadne::Capabilities c;
    c.windows = true;
    return c;
  }
  bool begin_main_menu_bar() override { return false; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return false; }
  void end_menu() override {}
  bool begin_window(const char *, const char *, const cvc::ariadne::Size &, float,
                    bool *) override {
    return true;
  }
  void end_window() override {}
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const cvc::ariadne::Layout &, const char *) override { return true; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *) override {}
  void text_value(const char *, const std::string &) override {}
  void separator() override {}
  bool button(const char *l) override {
    if (click == l) {
      click.clear();
      return true;
    }
    return false;
  }
  bool menu_item_action(const char *) override { return false; }
  cvc::ariadne::BoolEdit menu_item_toggle(const char *, bool) override { return {}; }
  cvc::ariadne::BoolEdit checkbox(const char *, bool) override { return {}; }
  cvc::ariadne::IntEdit slider_int(const char *, const char *, int, int, int) override {
    return {};
  }
  cvc::ariadne::DoubleEdit slider_double(const char *, const char *, double, double, double,
                                         const char *) override {
    return {};
  }
  cvc::ariadne::IndexEdit combo(const char *, int, const std::vector<std::string> &) override {
    return {};
  }
  cvc::ariadne::StringEdit input_text(const char *, const char *, const std::string &,
                                      bool) override {
    return {};
  }
};

// The app's providers, cleared on the way out.
struct ProviderGuard {
  cvc::app &app;
  ~ProviderGuard() { cvc::ariadne::clear_action_intrinsics(app); }
};

TEST(SpeechHost, ADocumentsActionsGetTheFormsUnderItsOwnRoot) {
  cvc::app app;
  ProviderGuard guard{app};
  sp::speech_service::for_app(app).add_provider(sp::make_fake_provider());
  sp::register_speech_intrinsics(app);
  sp::register_speech_intrinsics(app); // idempotent, as a host starting twice calls it

  cvc::ariadne::Runtime rt(app, "demo"); // the document's root
  ClickBackend be;
  rt.set_backend(&be);
  rt.set_root(cvc::ariadne::group({cvc::ariadne::button(
      "Go", "(begin (speech.caps)"
            "  (state-set \"t.pid\" (speech.say-start \"Hello there. How are you?\" "
            "                          (dict \"to\" \"clip\") \"talk\")))")}));
  be.click = "Go";
  const auto t0 = steady::now();
  while (std::chrono::duration<double>(steady::now() - t0).count() < 30.0) {
    rt.render();
    rt.drain();
    if (!app.root()("demo.t.pid").value().empty() && app.root()("demo.talk.busy").value() == "0")
      break;
  }
  ASSERT_FALSE(app.root()("demo.t.pid").value().empty()) << "the action never ran";
  EXPECT_EQ(app.root()("demo.talk.status").value(), "done");
  EXPECT_EQ(app.root()("demo.speech.caps.asr").value(), "1");
  EXPECT_EQ(app.root()("demo.speech.caps.providers").value(), "fake");
  EXPECT_EQ(app.root()("demo.speech.provider").value(), "fake");
  EXPECT_TRUE(app.root()("speech.provider").value().empty()) << "nothing outside the document";
  const boost::any r = app.root()("demo.talk.result").data();
  const se::value_t *v = boost::any_cast<se::value_t>(&r);
  ASSERT_NE(v, nullptr);
  EXPECT_EQ(std::get<std::string>(se::field(*v, "uri")->v), "speech://clip/1");
  EXPECT_EQ(std::get<std::int64_t>(se::field(*v, "pieces")->v), 2);
}

// ---- the native provider, against stand-ins for its engines ----

namespace fs = std::filesystem;

// A prefix holding the files the native provider looks for (empty: the stand-ins never read them).
struct ModelPrefix {
  fs::path root;
  ModelPrefix() {
    root = fs::temp_directory_path() /
           ("cvc-speech-test-" + std::to_string(steady::now().time_since_epoch().count()));
    // Sizes in the order "auto" should take them (smallest first, with no GPU).
    const std::pair<const char *, std::size_t> files[] = {
        {"share/whisper-cpp/models/ggml-base.en.bin", 10},
        {"share/whisper-cpp/models/ggml-small.bin", 20},
        {"share/whisper-cpp/models/ggml-silero-v6.2.0.bin", 1},
        {"share/whisper-cpp/models/ggml-parakeet-tdt-0.6b-v3-q8_0.bin", 1},
        {"share/audio-cpp/models/Kokoro-82M-GGUF/kokoro-82m-q8_0.gguf", 1}};
    for (const auto &[rel, bytes] : files) {
      const fs::path f = root / rel;
      fs::create_directories(f.parent_path());
      std::ofstream(f, std::ios::binary) << std::string(bytes, 'm');
    }
  }
  ~ModelPrefix() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
};

// whisper-server's answers: it heard "Hello there." and then only a marker for silence.
cvc_test::LocalHttpServer::Reply whisper_reply(const cvc_test::LocalHttpServer::Request &q) {
  cvc_test::LocalHttpServer::Reply r;
  if (q.method == "GET" && q.target == "/health") {
    r.body = "{\"status\":\"ok\"}";
  } else if (q.method == "POST" && q.target == "/load") {
    r.body = "Load was successful!";
  } else if (q.method == "POST" && q.target == "/inference") {
    if (q.body.find("RIFF") == std::string::npos ||
        q.body.find("verbose_json") == std::string::npos) {
      r.status = 400;
      r.body = "Invalid request";
      return r;
    }
    r.headers = {"Content-Type: application/json"};
    r.body = R"({"task":"transcribe","language":"english","duration":2.0,)"
             R"("text":" Hello there. [BLANK_AUDIO]","segments":[)"
             R"({"id":0,"start":0.25,"end":1.25,"text":" Hello there.","no_speech_prob":0.01},)"
             R"({"id":1,"start":1.25,"end":2.0,"text":" [BLANK_AUDIO]","no_speech_prob":0.4}]})";
  } else {
    r.status = 404;
    r.body = "File Not Found";
  }
  return r;
}

// audiocpp_server's: a WAV at 24 kHz for each piece, or its error for one it refuses.
cvc_test::LocalHttpServer::Reply tts_reply(const cvc_test::LocalHttpServer::Request &q) {
  cvc_test::LocalHttpServer::Reply r;
  if (q.method == "GET" && q.target == "/health") {
    r.body = "{\"status\":\"ok\",\"backend\":\"cpu\"}";
  } else if (q.method == "POST" && q.target == "/v1/audio/speech") {
    if (q.body.find("\"input\":\"fail\"") != std::string::npos) {
      r.status = 500;
      r.headers = {"Content-Type: application/json"};
      r.body = R"({"error":{"message":"engine on fire","type":"server_error"}})";
      return r;
    }
    sp::pcm a;
    a.rate = 24000;
    tone(a.samples, a.rate, 0.5, 200.0, 0.3f);
    r.headers = {"Content-Type: audio/wav"};
    r.body = sp::wav_bytes(a);
  } else {
    r.status = 404;
  }
  return r;
}

template <class S> std::vector<sp::event> run(S &s, double limit_s = 20.0) {
  std::vector<sp::event> evs;
  const auto t0 = steady::now();
  while (!s.pump(4, evs)) {
    if (std::chrono::duration<double>(steady::now() - t0).count() > limit_s) {
      ADD_FAILURE() << "the session never ended";
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return evs;
}

TEST(SpeechNative, NothingInstalledIsNoProvider) {
  ModelPrefix empty;
  fs::remove_all(empty.root / "share");
  sp::native_options o;
  o.roots = {empty.root.string()};
  EXPECT_EQ(sp::make_native_provider(o), nullptr);
  // Models without an engine to run them are not enough either.
  ModelPrefix models;
  o.roots = {models.root.string()};
  EXPECT_EQ(sp::make_native_provider(o), nullptr);
}

TEST(SpeechNative, ItListsTheInstalledModelsByTheirPackagesNames) {
  ModelPrefix prefix;
  cvc_test::LocalHttpServer asr(whisper_reply), tts(tts_reply);
  sp::native_options o;
  o.roots = {prefix.root.string()};
  o.asr_url = asr.origin();
  o.tts_url = tts.origin();
  const auto p = sp::make_native_provider(o);
  ASSERT_NE(p, nullptr);
  EXPECT_EQ(p->name(), "native");
  EXPECT_TRUE(p->local());
  const std::vector<sp::model_info> asr_models = p->models("asr");
  ASSERT_EQ(asr_models.size(), 2u) << "no VAD or Parakeet file is a transcription model";
  EXPECT_EQ(asr_models[0].id, "base-en"); // the smaller first
  EXPECT_EQ(asr_models[0].languages, std::vector<std::string>{"en"});
  EXPECT_EQ(asr_models[1].id, "small");
  EXPECT_TRUE(asr_models[1].languages.empty()) << "any language";
  EXPECT_EQ(asr_models[1].tier, "medium");
  const std::vector<sp::model_info> tts_models = p->models("tts");
  ASSERT_EQ(tts_models.size(), 1u);
  EXPECT_EQ(tts_models[0].id, "kokoro-82m-q8-0");
  EXPECT_EQ(tts_models[0].voices.size(), 28u) << "English voices only, in the English model";
  const std::vector<sp::voice_info> voices = p->voices("kokoro-82m-q8-0");
  ASSERT_FALSE(voices.empty());
  EXPECT_EQ(voices[0].id, "af_heart");
  EXPECT_EQ(voices[0].name, "Heart (American English, female)");
  EXPECT_EQ(voices[0].language, "en-us");
  const se::value_t caps = p->caps();
  EXPECT_EQ(std::get<std::string>(se::field(caps, "asr-engine")->v), "whisper.cpp");
  EXPECT_TRUE(std::get<bool>(se::field(caps, "live")->v));
}

TEST(SpeechNative, ARecordingIsSentWholeAndItsSegmentsCome) {
  ModelPrefix prefix;
  cvc_test::LocalHttpServer asr(whisper_reply);
  sp::native_options o;
  o.roots = {prefix.root.string()};
  o.asr_url = asr.origin();
  const auto p = sp::make_native_provider(o);
  ASSERT_NE(p, nullptr);
  EXPECT_TRUE(p->models("tts").empty()) << "no speech engine: no speech models";
  sp::transcribe_request r;
  r.model = "small";
  r.audio = two_sounds();
  auto s = p->transcribe(r);
  const std::vector<sp::event> evs = run(*s);
  std::vector<sp::segment> segs;
  for (const sp::event &e : evs) {
    ASSERT_NE(e.kind, sp::event::type::error) << e.text;
    if (e.kind == sp::event::type::final)
      segs.insert(segs.end(), e.segments.begin(), e.segments.end());
  }
  ASSERT_EQ(segs.size(), 1u) << "the silence marker is not speech";
  EXPECT_EQ(segs[0].text, "Hello there.");
  EXPECT_DOUBLE_EQ(segs[0].start, 0.25);
  ASSERT_FALSE(evs.empty());
  EXPECT_EQ(evs.back().kind, sp::event::type::done);
  EXPECT_EQ(evs.back().language, "en") << "the engine's language name, as a code";
  // The model was switched to the one asked for, and the form fields went with the audio.
  const auto reqs = asr.requests();
  ASSERT_GE(reqs.size(), 2u);
  EXPECT_EQ(reqs[0].target, "/load");
  EXPECT_NE(reqs[0].body.find("ggml-small.bin"), std::string::npos);
  EXPECT_EQ(reqs[1].target, "/inference");
  EXPECT_NE(reqs[1].body.find("name=\"language\""), std::string::npos);

  r.options = se::make_dict({{"beam-size", se::value_t(3)}, {"prompt", se::value_t("Ariadne")}});
  auto s2 = p->transcribe(r);
  run(*s2);
  EXPECT_NE(asr.requests().back().body.find("name=\"beam_size\""), std::string::npos);
  r.options = se::make_dict({{"loud", se::value_t(true)}});
  EXPECT_THROW(p->transcribe(r), std::invalid_argument);
  r.options = se::value_t();
  r.model = "large-v3";
  EXPECT_THROW(p->transcribe(r), std::invalid_argument) << "not installed";
}

TEST(SpeechNative, LiveAudioIsSentAsUtterancesWithTheirTimes) {
  ModelPrefix prefix;
  cvc_test::LocalHttpServer asr(whisper_reply);
  sp::native_options o;
  o.roots = {prefix.root.string()};
  o.asr_url = asr.origin();
  const auto p = sp::make_native_provider(o);
  ASSERT_NE(p, nullptr);
  sp::listen_request r;
  r.model = "base-en";
  auto s = p->listen(r);
  std::vector<float> audio;
  tone(audio, 16000, 1.0, 0.0, 0.0f);   // quiet
  tone(audio, 16000, 2.5, 300.0, 0.3f); // an utterance: partials while it is heard
  tone(audio, 16000, 1.0, 0.0, 0.0f);   // its end
  std::vector<sp::event> evs;
  for (std::size_t at = 0; at < audio.size(); at += 1600) { // 100 ms a feed
    s->feed(audio.data() + at, std::min<std::size_t>(1600, audio.size() - at));
    s->pump(4, evs);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  s->finish();
  const std::vector<sp::event> rest = run(*s);
  evs.insert(evs.end(), rest.begin(), rest.end());
  std::size_t finals = 0;
  for (const sp::event &e : evs) {
    ASSERT_NE(e.kind, sp::event::type::error) << e.text;
    if (e.kind == sp::event::type::final) {
      ++finals;
      EXPECT_EQ(e.text, "Hello there.");
      ASSERT_EQ(e.segments.size(), 1u);
      // The utterance began at 1.0 s, sent with 0.3 s from before it; the engine's 0.25 s is
      // from the start of what it was sent.
      EXPECT_NEAR(e.segments[0].start, 1.0 - 0.3 + 0.25, 0.03);
    }
  }
  EXPECT_EQ(finals, 1u);
  EXPECT_EQ(evs.back().kind, sp::event::type::done);
  // The .en model is not told a language, and nothing was sent for the quiet alone.
  for (const auto &q : asr.requests())
    if (q.target == "/inference")
      EXPECT_EQ(q.body.find("name=\"language\""), std::string::npos);
}

TEST(SpeechNative, TextIsSpokenWithTheVoicesLanguage) {
  ModelPrefix prefix;
  cvc_test::LocalHttpServer tts(tts_reply);
  sp::native_options o;
  o.roots = {prefix.root.string()};
  o.tts_url = tts.origin();
  const auto p = sp::make_native_provider(o);
  ASSERT_NE(p, nullptr);
  EXPECT_TRUE(p->models("asr").empty());
  sp::say_request r;
  r.model = "kokoro-82m-q8-0";
  r.voice = "bf_emma";
  r.text = "Good \"morning\".";
  auto s = p->speak(r);
  const std::vector<sp::event> evs = run(*s);
  std::size_t samples = 0;
  for (const sp::event &e : evs) {
    ASSERT_NE(e.kind, sp::event::type::error) << e.text;
    if (e.kind == sp::event::type::audio) {
      EXPECT_EQ(e.rate, 24000) << "the rate the WAV says";
      samples += e.audio.size();
    }
  }
  EXPECT_EQ(samples, 12000u);
  const std::string body = tts.requests().back().body;
  EXPECT_NE(body.find(R"("voice":"bf_emma")"), std::string::npos) << body;
  EXPECT_NE(body.find(R"("language":"en-gb")"), std::string::npos) << body;
  const std::string input = "\"input\":\"Good \\\"morning\\\".\""; // the quotes escaped
  EXPECT_NE(body.find(input), std::string::npos) << body;

  r.voice = "zz_nobody";
  EXPECT_THROW(p->speak(r), std::invalid_argument);
  r.voice.clear();
  r.text = "fail";
  auto f = p->speak(r);
  const std::vector<sp::event> err = run(*f);
  ASSERT_FALSE(err.empty());
  EXPECT_EQ(err.back().kind, sp::event::type::error);
  EXPECT_EQ(err.back().text, "kokoro-82m-q8-0: engine on fire");
}

// The real engines, where CVC_SPEECH_TEST_PREFIX names cvcpkg prefixes (';' between them on
// Windows, ':' elsewhere) with whisper-cpp, audio-cpp and a model of each: a sentence the first
// voice model speaks is transcribed whole by the first transcription model, then fed to it live,
// 20 ms at a time, as a microphone gives it, with 2 s of quiet before and 1.5 s after; it is heard
// as partial lines, then one final line with the sentence's words. The whole one comes first so the
// engine is running: a large model's first load can outlast the sentence, and a partial is not sent
// once its utterance has ended. Skipped without it: no engine is in a build tree.
TEST(SpeechNative, RealEnginesHearSpeechLive) {
  const char *roots = std::getenv("CVC_SPEECH_TEST_PREFIX");
  if (!roots || !*roots)
    GTEST_SKIP() << "CVC_SPEECH_TEST_PREFIX names no prefix with the engines";
  sp::native_options o;
#ifdef _WIN32
  const char sep = ';';
#else
  const char sep = ':';
#endif
  for (std::string rest = roots; !rest.empty();) {
    const std::size_t at = rest.find(sep);
    o.roots.push_back(rest.substr(0, at));
    rest = at == std::string::npos ? std::string() : rest.substr(at + 1);
  }
  const auto p = sp::make_native_provider(o);
  ASSERT_NE(p, nullptr) << "no engine with a model in " << roots;
  ASSERT_FALSE(p->models("tts").empty());
  ASSERT_FALSE(p->models("asr").empty());

  sp::say_request say;
  say.model = p->models("tts").front().id;
  say.text = "The quick brown fox jumps over the lazy dog.";
  auto spoken = p->speak(say);
  std::vector<float> speech;
  int rate = 0;
  for (const sp::event &e : run(*spoken, 120.0)) {
    ASSERT_NE(e.kind, sp::event::type::error) << e.text;
    if (e.kind == sp::event::type::audio) {
      rate = e.rate;
      speech.insert(speech.end(), e.audio.begin(), e.audio.end());
    }
  }
  ASSERT_GT(rate, 0);
  speech = sp::resample(speech, rate, sp::kEngineRate);

  sp::transcribe_request whole;
  whole.model = p->models("asr").front().id;
  whole.audio.rate = sp::kEngineRate;
  whole.audio.samples = speech;
  auto file = p->transcribe(whole);
  for (const sp::event &e : run(*file, 120.0))
    ASSERT_NE(e.kind, sp::event::type::error) << e.text;

  std::vector<float> audio(sp::kEngineRate * 2, 0.0f); // 2 s of quiet, the sentence, 1.5 s more
  audio.insert(audio.end(), speech.begin(), speech.end());
  audio.insert(audio.end(), sp::kEngineRate * 3 / 2, 0.0f);

  sp::listen_request r;
  r.model = whole.model;
  auto s = p->listen(r);
  std::vector<sp::event> evs;
  for (std::size_t at = 0; at < audio.size(); at += 320) {
    s->feed(audio.data() + at, std::min<std::size_t>(320, audio.size() - at));
    s->pump(4, evs);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  s->finish();
  const std::vector<sp::event> rest = run(*s, 120.0);
  evs.insert(evs.end(), rest.begin(), rest.end());
  std::string heard;
  std::size_t finals = 0, partials = 0;
  for (const sp::event &e : evs) {
    ASSERT_NE(e.kind, sp::event::type::error) << e.text;
    if (e.kind == sp::event::type::partial)
      ++partials;
    if (e.kind == sp::event::type::final) {
      ++finals;
      heard += e.text;
      ASSERT_FALSE(e.segments.empty());
      EXPECT_NEAR(e.segments.front().start, 2.0, 0.6) << "where the sentence began";
    }
  }
  std::string lower = heard;
  for (char &c : lower)
    c = char(std::tolower(static_cast<unsigned char>(c)));
  for (const char *w : {"quick", "brown", "fox", "lazy", "dog"})
    EXPECT_NE(lower.find(w), std::string::npos) << "'" << w << "' in: " << heard;
  EXPECT_EQ(finals, 1u) << heard;
  EXPECT_GE(partials, 1u) << "a partial line while it was heard";
  std::printf("heard live (%s, %s; %zu partials): %s\n", say.model.c_str(), r.model.c_str(),
              partials, heard.c_str());
}

TEST(SpeechNative, AnEngineThatCannotBeReachedSaysWhy) {
  ModelPrefix prefix;
  sp::native_options o;
  o.roots = {prefix.root.string()};
  {
    cvc_test::LocalHttpServer gone(whisper_reply);
    o.asr_url = gone.origin(); // closed when the request is made
  }
  const auto p = sp::make_native_provider(o);
  ASSERT_NE(p, nullptr);
  sp::transcribe_request r;
  r.model = "base-en";
  r.audio = two_sounds();
  auto s = p->transcribe(r);
  const std::vector<sp::event> evs = run(*s, 30.0);
  ASSERT_FALSE(evs.empty());
  EXPECT_EQ(evs.back().kind, sp::event::type::error);
  EXPECT_NE(evs.back().text.find("whisper-server"), std::string::npos) << evs.back().text;
  // A cancelled request ends at once, whatever the engine is doing.
  auto c = p->transcribe(r);
  c->cancel();
  std::vector<sp::event> none;
  EXPECT_TRUE(c->pump(1, none));
  EXPECT_TRUE(none.empty());
}

} // namespace

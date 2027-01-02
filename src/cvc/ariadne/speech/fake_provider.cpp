/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The fake speech provider (speech.h, make_fake_provider): deterministic stand-ins for an engine,
// so the service, the forms and the components above them can be tested with no model.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cvc/ariadne/speech/speech.h>
#include <cvc/state/state_exec/exceptions.h>
#include <deque>
#include <mutex>
#include <stdexcept>

namespace se = cvc::state_exec;

namespace cvc {
namespace ariadne {
namespace speech {

namespace {

constexpr double kBlockS = 0.02; // what the fake hears at a time, and its unit of work
constexpr float kLoud = 0.01f;   // a block's RMS above this is sound (-40 dBFS)
constexpr double kQuietS = 0.2;  // a sound ends after this much quiet
constexpr int kTtsRate = 24000;  // what fake-tts speaks at
constexpr double kCharS = 0.06;  // seconds a character, at speed 1
constexpr double kGapS = 0.2;    // quiet after each piece
constexpr double kPi = 3.14159265358979323846;

const char *const kAsr = "fake-asr";
const char *const kTts = "fake-tts";

// The fail option of OPTIONS (a dict or nil): "" when none. Any other key is refused.
std::string fail_option(const std::string &model, const se::value_t &options) {
  if (options.is_nil())
    return std::string();
  const se::dict_ptr *d = std::get_if<se::dict_ptr>(&options.v);
  if (!d || !*d)
    throw std::invalid_argument(model + ": options is a dict");
  std::string fail;
  for (const auto &[k, v] : **d) {
    if (k != "fail")
      throw std::invalid_argument(model + ": unknown option '" + k + "'; valid: fail");
    const std::string *s = std::get_if<std::string>(&v.v);
    if (!s)
      throw std::invalid_argument(model + ": option fail is a string");
    fail = *s;
  }
  return fail;
}

// Hears sounds in mono audio fed a piece at a time.
class detector {
public:
  explicit detector(int rate)
      : _rate(rate), _block(std::max<std::size_t>(1, static_cast<std::size_t>(rate * kBlockS))) {}

  // Hear up to BLOCKS whole blocks of what is pending; true when a block was heard.
  std::size_t hear(std::deque<float> &pending, std::size_t blocks, bool live,
                   std::vector<event> &out) {
    std::size_t heard = 0;
    while (heard < blocks && pending.size() >= _block) {
      double sum = 0.0;
      for (std::size_t i = 0; i < _block; ++i) {
        const double x = pending.front();
        pending.pop_front();
        sum += x * x;
      }
      const double rms = std::sqrt(sum / static_cast<double>(_block));
      const double t0 = _t;
      _t += static_cast<double>(_block) / _rate;
      ++heard;
      if (rms > kLoud) {
        if (!_in) {
          _in = true;
          _start = t0;
          ++_count;
          if (live) {
            event e;
            e.kind = event::type::partial;
            e.text = "sound " + std::to_string(_count) + "...";
            out.push_back(std::move(e));
          }
        }
        _last = _t;
      } else if (_in && _t - _last >= kQuietS - 1e-9) {
        end(out);
      }
    }
    return heard;
  }

  // The end of the audio: a sound still being heard is finished.
  void flush(std::vector<event> &out) {
    if (_in)
      end(out);
  }

  double seconds() const { return _t; }
  std::size_t block() const { return _block; }

private:
  void end(std::vector<event> &out) {
    _in = false;
    event e;
    e.kind = event::type::final;
    e.text = "sound " + std::to_string(_count);
    segment s;
    s.start = _start;
    s.end = _last;
    s.text = e.text;
    e.segments.push_back(std::move(s));
    out.push_back(std::move(e));
  }

  int _rate;
  std::size_t _block;
  double _t = 0.0;
  bool _in = false;
  double _start = 0.0, _last = 0.0;
  int _count = 0;
};

event error_event(const std::string &why) {
  event e;
  e.kind = event::type::error;
  e.text = why;
  return e;
}

event done_event(const std::string &language) {
  event e;
  e.kind = event::type::done;
  e.language = language;
  return e;
}

// A recording, heard a block at a time.
class batch_session : public session {
public:
  batch_session(transcribe_request r, std::string fail)
      : _det(r.audio.rate), _language(r.language.empty() ? "en" : r.language),
        _fail(std::move(fail)), _total(r.audio.samples.size()) {
    _pending.assign(r.audio.samples.begin(), r.audio.samples.end());
  }
  bool pump(std::size_t budget, std::vector<event> &out) override {
    if (_over)
      return true;
    if (_cancel.load()) {
      _over = true;
      return true;
    }
    if (!_fail.empty()) {
      out.push_back(error_event(_fail));
      return _over = true;
    }
    _det.hear(_pending, std::max<std::size_t>(1, budget), false, out);
    if (_pending.size() < _det.block()) {
      _det.flush(out);
      out.push_back(done_event(_language));
      _over = true;
    }
    return _over;
  }
  double progress() const override {
    return _total ? 1.0 - static_cast<double>(_pending.size()) / static_cast<double>(_total) : 1.0;
  }
  void cancel() override { _cancel.store(true); }

private:
  detector _det;
  std::string _language, _fail;
  std::size_t _total;
  std::deque<float> _pending;
  std::atomic<bool> _cancel{false};
  bool _over = false;
};

// Live audio, heard as it is fed.
class live_fake_session : public live_session {
public:
  live_fake_session(listen_request r, std::string fail)
      : _det(r.rate), _language(r.language.empty() ? "en" : r.language), _fail(std::move(fail)) {}
  void feed(const float *samples, std::size_t n) override {
    std::lock_guard<std::mutex> lk(_mu);
    _pending.insert(_pending.end(), samples, samples + n);
  }
  void finish() override { _finished.store(true); }
  bool pump(std::size_t budget, std::vector<event> &out) override {
    if (_over)
      return true;
    if (_cancel.load())
      return _over = true;
    if (!_fail.empty()) {
      out.push_back(error_event(_fail));
      return _over = true;
    }
    const bool finished = _finished.load();
    std::lock_guard<std::mutex> lk(_mu);
    _det.hear(_pending, std::max<std::size_t>(1, budget), true, out);
    if (finished && _pending.size() < _det.block()) {
      _det.flush(out);
      out.push_back(done_event(_language));
      _over = true;
    }
    return _over;
  }
  void cancel() override { _cancel.store(true); }

private:
  detector _det;
  std::string _language, _fail;
  std::mutex _mu;
  std::deque<float> _pending;
  std::atomic<bool> _finished{false}, _cancel{false};
  bool _over = false;
};

std::size_t codepoints(const std::string &s) {
  std::size_t n = 0;
  for (char c : s)
    if ((static_cast<unsigned char>(c) & 0xc0) != 0x80)
      ++n;
  return n;
}

// A piece spoken as a tone, 20 ms at a time.
class tts_session : public session {
public:
  tts_session(const say_request &r, double hz, std::string fail) : _hz(hz), _fail(std::move(fail)) {
    const double speed = r.speed > 0 ? r.speed : 1.0;
    const double tone_s = kCharS * static_cast<double>(codepoints(r.text)) / speed;
    _tone = static_cast<std::size_t>(tone_s * kTtsRate);
    _total = _tone + static_cast<std::size_t>(kGapS * kTtsRate);
  }
  bool pump(std::size_t budget, std::vector<event> &out) override {
    if (_over)
      return true;
    if (_cancel.load())
      return _over = true;
    if (!_fail.empty()) {
      out.push_back(error_event(_fail));
      return _over = true;
    }
    const auto block = static_cast<std::size_t>(kBlockS * kTtsRate);
    const std::size_t n = std::min(_total - _made, std::max<std::size_t>(1, budget) * block);
    event e;
    e.kind = event::type::audio;
    e.rate = kTtsRate;
    e.audio.resize(n);
    const std::size_t ramp = static_cast<std::size_t>(0.01 * kTtsRate);
    for (std::size_t i = 0; i < n; ++i) {
      const std::size_t k = _made + i;
      float v = 0.0f;
      if (k < _tone) {
        const double env =
            std::min({1.0, static_cast<double>(k) / ramp, static_cast<double>(_tone - k) / ramp});
        v = static_cast<float>(0.3 * env * std::sin(2.0 * kPi * _hz * k / kTtsRate));
      }
      e.audio[i] = v;
    }
    _made += n;
    if (n)
      out.push_back(std::move(e));
    if (_made >= _total) {
      out.push_back(done_event(std::string()));
      _over = true;
    }
    return _over;
  }
  double progress() const override {
    return _total ? static_cast<double>(_made) / static_cast<double>(_total) : 1.0;
  }
  void cancel() override { _cancel.store(true); }

private:
  double _hz;
  std::string _fail;
  std::size_t _tone = 0, _total = 0, _made = 0;
  std::atomic<bool> _cancel{false};
  bool _over = false;
};

class fake_provider : public provider {
public:
  std::string name() const override { return "fake"; }
  std::string where() const override { return "this device"; }
  bool local() const override { return true; }

  std::vector<model_info> models(const std::string &task) override {
    std::vector<model_info> out;
    const se::value_t params = se::make_list({se::make_dict({{"name", se::value_t("fail")},
                                                             {"type", se::value_t("string")},
                                                             {"default", se::value_t("")}})});
    if (task.empty() || task == "asr") {
      model_info m;
      m.id = kAsr;
      m.task = "asr";
      m.family = "fake";
      m.tier = "small";
      m.licence = "LGPL-2.1-only";
      m.languages = {"en"};
      m.streams = true;
      m.params = params;
      out.push_back(std::move(m));
    }
    if (task.empty() || task == "tts") {
      model_info m;
      m.id = kTts;
      m.task = "tts";
      m.family = "fake";
      m.tier = "small";
      m.licence = "LGPL-2.1-only";
      m.languages = {"en"};
      m.voices = {"high", "low"};
      m.streams = true;
      m.params = params;
      out.push_back(std::move(m));
    }
    return out;
  }

  std::vector<voice_info> voices(const std::string &model) override {
    if (model != kTts)
      return {};
    return {{"high", "High tone (440 Hz)", ""}, {"low", "Low tone (220 Hz)", ""}};
  }

  se::value_t caps() override {
    return se::make_dict({{"engine", se::value_t("fake")},
                          {"asr", se::value_t(true)},
                          {"tts", se::value_t(true)},
                          {"live", se::value_t(true)}});
  }

  std::unique_ptr<session> transcribe(transcribe_request r) override {
    if (r.model != kAsr)
      throw std::invalid_argument("the fake provider has no transcription model " + r.model);
    std::string fail = fail_option(r.model, r.options);
    return std::make_unique<batch_session>(std::move(r), std::move(fail));
  }

  std::unique_ptr<live_session> listen(listen_request r) override {
    if (r.model != kAsr)
      throw std::invalid_argument("the fake provider has no transcription model " + r.model);
    std::string fail = fail_option(r.model, r.options);
    return std::make_unique<live_fake_session>(std::move(r), std::move(fail));
  }

  std::unique_ptr<session> speak(say_request r) override {
    if (r.model != kTts)
      throw std::invalid_argument("the fake provider has no text-to-speech model " + r.model);
    double hz = 440.0;
    if (r.voice == "low")
      hz = 220.0;
    else if (!r.voice.empty() && r.voice != "high")
      throw std::invalid_argument("fake-tts has the voices high and low, not " + r.voice);
    std::string fail = fail_option(r.model, r.options);
    return std::make_unique<tts_session>(r, hz, std::move(fail));
  }
};

} // namespace

std::shared_ptr<provider> make_fake_provider() { return std::make_shared<fake_provider>(); }

} // namespace speech
} // namespace ariadne
} // namespace cvc

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The speech service, its audio and text helpers, and the choice of provider: see speech.h.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cvc/ariadne/saved_settings.h>
#include <cvc/ariadne/speech/speech.h>
#include <cvc/core/app.h>
#include <limits>

namespace se = cvc::state_exec;

namespace cvc {
namespace ariadne {
namespace speech {

namespace {

se::value_t string_list(const std::vector<std::string> &v) {
  std::vector<se::value_t> out;
  out.reserve(v.size());
  for (const std::string &s : v)
    out.emplace_back(s);
  return se::make_list(std::move(out));
}

std::uint32_t le32(const unsigned char *p) {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}
std::uint16_t le16(const unsigned char *p) {
  return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}
void put32(std::string &s, std::uint32_t v) {
  for (int i = 0; i < 4; ++i)
    s.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}
void put16(std::string &s, std::uint16_t v) {
  s.push_back(static_cast<char>(v & 0xff));
  s.push_back(static_cast<char>((v >> 8) & 0xff));
}

void append_utf8(std::string &out, std::uint32_t cp) {
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xc0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xe0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
  } else {
    out.push_back(static_cast<char>(0xf0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
  }
}

// Whether S is valid UTF-8 with no NUL; where it is not, the byte offset in *at.
bool valid_utf8(std::string_view s, std::size_t *at) {
  std::size_t i = 0;
  while (i < s.size()) {
    const auto c = static_cast<unsigned char>(s[i]);
    std::size_t n = 0;
    std::uint32_t cp = 0;
    if (c == 0) {
      *at = i;
      return false;
    } else if (c < 0x80) {
      ++i;
      continue;
    } else if ((c & 0xe0) == 0xc0) {
      n = 1;
      cp = c & 0x1f;
    } else if ((c & 0xf0) == 0xe0) {
      n = 2;
      cp = c & 0x0f;
    } else if ((c & 0xf8) == 0xf0) {
      n = 3;
      cp = c & 0x07;
    } else {
      *at = i;
      return false;
    }
    if (i + n >= s.size()) { // cut short
      *at = i;
      return false;
    }
    for (std::size_t k = 1; k <= n; ++k) {
      const auto d = static_cast<unsigned char>(s[i + k]);
      if ((d & 0xc0) != 0x80) {
        *at = i;
        return false;
      }
      cp = (cp << 6) | (d & 0x3f);
    }
    const std::uint32_t min = n == 1 ? 0x80 : n == 2 ? 0x800 : 0x10000;
    if (cp < min || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) {
      *at = i;
      return false;
    }
    i += n + 1;
  }
  return true;
}

std::string lower(std::string s) {
  for (char &c : s)
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c - 'A' + 'a');
  return s;
}

std::string trim(const std::string &s) {
  std::size_t b = 0, e = s.size();
  while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n'))
    ++b;
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n'))
    --e;
  return s.substr(b, e - b);
}

// The longest prefix of S at most MAX bytes that ends on a character boundary, cut at its last
// space when it has one.
std::size_t cut_at(const std::string &s, std::size_t max) {
  if (s.size() <= max)
    return s.size();
  std::size_t end = max;
  while (end > 0 && (static_cast<unsigned char>(s[end]) & 0xc0) == 0x80)
    --end;
  const std::size_t space = s.rfind(' ', end);
  if (space != std::string::npos && space > 0)
    return space;
  return end > 0 ? end : max;
}

} // namespace

// ---- audio ----

std::vector<float> to_mono(const float *interleaved, std::size_t frames, int channels) {
  std::vector<float> out(frames);
  if (channels <= 1) {
    std::copy(interleaved, interleaved + frames, out.begin());
    return out;
  }
  for (std::size_t f = 0; f < frames; ++f) {
    float sum = 0.0f;
    for (int c = 0; c < channels; ++c)
      sum += interleaved[f * static_cast<std::size_t>(channels) + static_cast<std::size_t>(c)];
    out[f] = sum / static_cast<float>(channels);
  }
  return out;
}

resampler::resampler(int from_rate, int to_rate)
    : _from(std::max(1, from_rate)), _to(std::max(1, to_rate)) {}

void resampler::push(const float *in, std::size_t n, std::vector<float> &out) {
  if (_from == _to) {
    out.insert(out.end(), in, in + n);
    return;
  }
  if (_from > _to) {
    // Down: each output sample is the mean of the input it spans, R input samples.
    const double r = static_cast<double>(_from) / _to;
    for (std::size_t i = 0; i < n; ++i) {
      double left = 1.0;
      while (left > 1e-12) {
        const double take = std::min(left, r - _pos);
        _acc += in[i] * take;
        _acc_n += take;
        _pos += take;
        left -= take;
        if (_pos >= r - 1e-9) {
          out.push_back(static_cast<float>(_acc / _acc_n));
          _acc = _acc_n = 0.0;
          _pos = 0.0;
        }
      }
    }
    return;
  }
  // Up: the output samples between each input sample and the next, linearly.
  const double step = static_cast<double>(_from) / _to;
  for (std::size_t i = 0; i < n; ++i) {
    if (!_primed) {
      _prev = in[i];
      _primed = true;
      _pos = 0.0;
      continue;
    }
    while (_pos < 1.0) {
      out.push_back(static_cast<float>(_prev + (in[i] - _prev) * _pos));
      _pos += step;
    }
    _pos -= 1.0;
    _prev = in[i];
  }
}

std::vector<float> resample(const std::vector<float> &mono, int from_rate, int to_rate) {
  std::vector<float> out;
  resampler r(from_rate, to_rate);
  r.push(mono.data(), mono.size(), out);
  return out;
}

std::string wav_bytes(const pcm &audio) {
  const std::size_t n = audio.samples.size();
  const auto data_bytes = static_cast<std::uint32_t>(n * 2);
  std::string s;
  s.reserve(44 + n * 2);
  s += "RIFF";
  put32(s, 36 + data_bytes);
  s += "WAVEfmt ";
  put32(s, 16);
  put16(s, 1); // PCM
  put16(s, 1); // one channel
  put32(s, static_cast<std::uint32_t>(audio.rate));
  put32(s, static_cast<std::uint32_t>(audio.rate) * 2);
  put16(s, 2);
  put16(s, 16);
  s += "data";
  put32(s, data_bytes);
  for (float x : audio.samples) {
    const float c = std::clamp(x, -1.0f, 1.0f);
    const auto v = static_cast<std::int16_t>(std::lround(c * 32767.0f));
    put16(s, static_cast<std::uint16_t>(v));
  }
  return s;
}

bool looks_like_wav(std::string_view b) {
  return b.size() >= 12 && b.compare(0, 4, "RIFF") == 0 && b.compare(8, 4, "WAVE") == 0;
}

bool read_wav(std::string_view bytes, pcm &out, std::string *why) {
  const auto fail = [why](const std::string &w) {
    if (why)
      *why = w;
    return false;
  };
  if (!looks_like_wav(bytes))
    return fail("not a WAV file (no RIFF WAVE header)");
  const auto *p = reinterpret_cast<const unsigned char *>(bytes.data());
  const std::size_t size = bytes.size();
  std::size_t at = 12;
  int format = 0, channels = 0, bits = 0;
  std::uint32_t rate = 0;
  const unsigned char *data = nullptr;
  std::size_t data_size = 0;
  while (at + 8 <= size) {
    const std::string_view id(bytes.data() + at, 4);
    const std::uint32_t len = le32(p + at + 4);
    const std::size_t body = at + 8;
    const std::size_t avail = size - body;
    if (id == "fmt ") {
      if (len < 16 || len > avail)
        return fail("a WAV file with a short fmt chunk");
      format = le16(p + body);
      channels = le16(p + body + 2);
      rate = le32(p + body + 4);
      bits = le16(p + body + 14);
      if (format == 0xfffe && len >= 26)
        format = le16(p + body + 24); // WAVE_FORMAT_EXTENSIBLE: its sub-format's first two bytes
    } else if (id == "data") {
      data = p + body;
      data_size = std::min<std::size_t>(len, avail); // a file cut short keeps what it has
      break;
    }
    if (len > avail)
      break;
    at = body + len + (len & 1);
  }
  if (!format)
    return fail("a WAV file with no fmt chunk");
  if (!data)
    return fail("a WAV file with no data chunk");
  if (channels < 1 || channels > 64 || rate < 1000 || rate > 768000)
    return fail("a WAV file of " + std::to_string(channels) + " channels at " +
                std::to_string(rate) + " Hz");
  const bool is_float = format == 3 && bits == 32;
  const bool is_int = format == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32);
  if (!is_float && !is_int)
    return fail("a WAV file of format " + std::to_string(format) + " at " + std::to_string(bits) +
                " bits (PCM of 8, 16, 24 or 32 bits, or 32-bit float, are read)");
  const std::size_t width = static_cast<std::size_t>(bits / 8);
  const std::size_t frame = width * static_cast<std::size_t>(channels);
  const std::size_t frames = data_size / frame;
  out.rate = static_cast<int>(rate);
  out.samples.assign(frames, 0.0f);
  for (std::size_t f = 0; f < frames; ++f) {
    float sum = 0.0f;
    for (int c = 0; c < channels; ++c) {
      const unsigned char *q = data + f * frame + static_cast<std::size_t>(c) * width;
      float v = 0.0f;
      if (is_float) {
        std::uint32_t u = le32(q);
        std::memcpy(&v, &u, 4);
      } else if (bits == 8) {
        v = (static_cast<float>(q[0]) - 128.0f) / 128.0f;
      } else if (bits == 16) {
        v = static_cast<float>(static_cast<std::int16_t>(le16(q))) / 32768.0f;
      } else if (bits == 24) {
        std::int32_t i = static_cast<std::int32_t>(q[0] | (q[1] << 8) | (q[2] << 16));
        if (i & 0x800000)
          i -= 0x1000000;
        v = static_cast<float>(i) / 8388608.0f;
      } else {
        v = static_cast<float>(static_cast<std::int32_t>(le32(q))) / 2147483648.0f;
      }
      sum += v;
    }
    out.samples[f] = sum / static_cast<float>(channels);
  }
  return true;
}

// ---- text ----

std::string text_type_of(const std::string &mime, const std::string &name) {
  const std::string m = lower(mime.substr(0, mime.find(';')));
  if (m == "text/plain")
    return "text/plain";
  if (m == "text/markdown" || m == "text/x-markdown")
    return "text/markdown";
  if (!m.empty() && m != "application/octet-stream")
    return std::string();
  const std::string n = lower(name);
  const std::size_t dot = n.rfind('.');
  const std::string ext = dot == std::string::npos ? std::string() : n.substr(dot + 1);
  if (ext == "txt" || ext == "text")
    return "text/plain";
  if (ext == "md" || ext == "markdown")
    return "text/markdown";
  return std::string();
}

bool plain_text(std::string_view bytes, std::string &out, std::string *why) {
  const auto fail = [why](const std::string &w) {
    if (why)
      *why = w;
    return false;
  };
  std::string text;
  const auto *b = reinterpret_cast<const unsigned char *>(bytes.data());
  if (bytes.size() >= 2 && ((b[0] == 0xff && b[1] == 0xfe) || (b[0] == 0xfe && b[1] == 0xff))) {
    const bool le = b[0] == 0xff;
    if (bytes.size() % 2)
      return fail("UTF-16 text of an odd number of bytes");
    text.reserve(bytes.size());
    for (std::size_t i = 2; i + 1 < bytes.size(); i += 2) {
      std::uint32_t u = le ? (b[i] | (b[i + 1] << 8)) : ((b[i] << 8) | b[i + 1]);
      if (u >= 0xd800 && u <= 0xdbff) {
        if (i + 3 >= bytes.size())
          return fail("UTF-16 text cut in the middle of a character");
        const std::uint32_t lo = le ? (b[i + 2] | (b[i + 3] << 8)) : ((b[i + 2] << 8) | b[i + 3]);
        if (lo < 0xdc00 || lo > 0xdfff)
          return fail("UTF-16 text with an unpaired surrogate");
        u = 0x10000 + ((u - 0xd800) << 10) + (lo - 0xdc00);
        i += 2;
      } else if (u >= 0xdc00 && u <= 0xdfff) {
        return fail("UTF-16 text with an unpaired surrogate");
      }
      if (u == 0)
        return fail("not text: it holds a NUL");
      append_utf8(text, u);
    }
  } else {
    std::string_view v = bytes;
    if (v.size() >= 3 && b[0] == 0xef && b[1] == 0xbb && b[2] == 0xbf)
      v.remove_prefix(3);
    std::size_t at = 0;
    if (!valid_utf8(v, &at))
      return fail((v[at] == '\0' ? "not text: it holds a NUL (byte " : "not UTF-8 text (byte ") +
                  std::to_string(at) + ")");
    text.assign(v);
  }
  out.clear();
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r') {
      out.push_back('\n');
      if (i + 1 < text.size() && text[i + 1] == '\n')
        ++i;
    } else {
      out.push_back(text[i]);
    }
  }
  return true;
}

std::vector<std::string> split_for_speech(const std::string &text, std::size_t max_chars) {
  max_chars = std::max<std::size_t>(max_chars, 16);
  std::vector<std::string> pieces;
  const auto add = [&](std::string s) {
    s = trim(s);
    while (!s.empty()) {
      const std::size_t cut = cut_at(s, max_chars);
      pieces.push_back(trim(s.substr(0, cut)));
      s = trim(s.substr(cut));
    }
  };
  std::string cur;
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '\n') {
      add(cur);
      cur.clear();
      continue;
    }
    cur.push_back(c);
    if (c == '.' || c == '!' || c == '?') {
      // What closes the sentence stays with it: quotes and brackets, then it ends at a space.
      while (i + 1 < text.size() && (text[i + 1] == '"' || text[i + 1] == '\'' ||
                                     text[i + 1] == ')' || text[i + 1] == ']'))
        cur.push_back(text[++i]);
      // It ends at the end of the text or of a line, or at a space before a word that does not
      // start in lower case: "Why?" she asked, and e.g. this, go on.
      bool ends = i + 1 >= text.size() || text[i + 1] == '\n';
      if (!ends && (text[i + 1] == ' ' || text[i + 1] == '\t')) {
        std::size_t j = i + 1;
        while (j < text.size() && (text[j] == ' ' || text[j] == '\t'))
          ++j;
        ends = !(j < text.size() && text[j] >= 'a' && text[j] <= 'z');
      }
      if (ends) {
        add(cur);
        cur.clear();
      }
    }
  }
  add(cur);
  pieces.erase(std::remove(pieces.begin(), pieces.end(), std::string()), pieces.end());
  return pieces;
}

// ---- models, voices, segments ----

se::value_t model_info::to_value() const {
  return se::make_dict({{"id", se::value_t(id)},
                        {"task", se::value_t(task)},
                        {"family", se::value_t(family)},
                        {"provider", se::value_t(provider)},
                        {"where", se::value_t(where)},
                        {"tier", se::value_t(tier)},
                        {"licence", se::value_t(licence)},
                        {"bytes", se::value_t(static_cast<std::int64_t>(bytes))},
                        {"languages", string_list(languages)},
                        {"voices", string_list(voices)},
                        {"streams", se::value_t(streams)},
                        {"installed", se::value_t(installed)},
                        {"params", params.is_nil() ? se::make_list() : params}});
}

se::value_t voice_info::to_value() const {
  return se::make_dict(
      {{"id", se::value_t(id)}, {"name", se::value_t(name)}, {"language", se::value_t(language)}});
}

se::value_t segment::to_value() const {
  return se::make_dict(
      {{"start", se::value_t(start)}, {"end", se::value_t(end)}, {"text", se::value_t(text)}});
}

// ---- choosing ----

choice choose(const std::vector<std::shared_ptr<provider>> &providers, const std::string &task,
              const std::string &model, bool audio, const policy &p) {
  choice c;
  if (providers.empty()) {
    c.why = "no speech provider in this host (this device's engine comes with ARIADNE_SPEECH "
            "SP1; CVC_SPEECH_FAKE=1 adds the fake one)";
    return c;
  }
  const std::string place = p.placement.empty() ? "auto" : p.placement;
  // Why a provider may not take this request ("" when it may).
  const auto refused = [&](const provider &pr) -> std::string {
    if (place == "local" && !pr.local())
      return pr.name() + " is not on this device, and the placement is local";
    if (place == "server" && pr.local())
      return pr.name() + " is on this device, and the placement is server";
    if (place != "auto" && place != "local" && place != "server" && pr.name() != place)
      return pr.name() + " is not the placement asked for (" + place + ")";
    if (!pr.local()) {
      if (!p.room_server)
        return "the room doesn't offer the server's speech (speech.room.server)";
      if (audio && p.call_room)
        return "in a call room your audio stays on this device";
      if (audio && p.server_audio == "deny")
        return "your settings keep your audio off the server (server_audio deny)";
      if (audio && p.server_audio != "allow")
        return "sending your audio to the server needs your OK (speech.prefs server_audio)";
    }
    return std::string();
  };
  // Local first, keeping the providers' own order within each.
  std::vector<std::shared_ptr<provider>> order;
  for (const auto &pr : providers)
    if (pr && pr->local())
      order.push_back(pr);
  for (const auto &pr : providers)
    if (pr && !pr->local())
      order.push_back(pr);
  const bool any = model.empty() || model == "auto";
  // Why the providers that have the model may not take it: the policy's reason before the
  // placement's, which the caller chose.
  std::string policy_refusal, placement_refusal;
  for (const auto &pr : order) {
    const std::vector<model_info> ms = pr->models(task);
    const auto it = any ? ms.begin() : std::find_if(ms.begin(), ms.end(), [&](const model_info &m) {
      return m.id == model;
    });
    if (it == ms.end())
      continue;
    const std::string no = refused(*pr);
    if (!no.empty()) {
      std::string &slot =
          no.find("placement") == std::string::npos ? policy_refusal : placement_refusal;
      if (slot.empty())
        slot = no;
      continue;
    }
    c.chosen = pr;
    c.model = *it;
    c.model.provider = pr->name();
    c.model.where = pr->where();
    c.why =
        c.model.id + " on " + pr->where() + " (" + pr->name() + ")" +
        (any ? (pr->local() ? ": the first model here, local first" : ": the first model allowed")
             : ": the model asked for");
    return c;
  }
  const std::string what = task == "tts" ? "text-to-speech" : "transcription";
  const std::string first_refusal = !policy_refusal.empty() ? policy_refusal : placement_refusal;
  if (!first_refusal.empty()) {
    c.why = (any ? "no " + what + " model may run: " : model + " can't run here: ") + first_refusal;
    return c;
  }
  if (any) {
    c.why = "no provider here has a " + what + " model";
    return c;
  }
  c.why = "no provider here has " + model + ": install it (cvcpkg install " +
          (task == "tts" ? "audio-cpp-model-..." : "whisper-cpp-model-...") +
          "), or pick one (speech.models " + task + ")";
  return c;
}

// ---- prefs ----

// Made each call: libcvc keeps no process-wide state, a function-local static table included
// (tools/singleton_scan).
std::vector<std::string> prefs_keys() {
  return {"asr_model", "tts_model", "voice", "language", "placement", "server_audio"};
}

namespace {
std::string *pref_field(prefs &p, const std::string &k) {
  if (k == "asr_model")
    return &p.asr_model;
  if (k == "tts_model")
    return &p.tts_model;
  if (k == "voice")
    return &p.voice;
  if (k == "language")
    return &p.language;
  if (k == "placement")
    return &p.placement;
  if (k == "server_audio")
    return &p.server_audio;
  return nullptr;
}
const std::string *pref_field(const prefs &p, const std::string &k) {
  return pref_field(const_cast<prefs &>(p), k);
}
constexpr std::size_t kPrefMax = 256;
constexpr const char *kPrefsName = "speech";
} // namespace

se::value_t prefs::to_value() const {
  std::vector<std::pair<std::string, se::value_t>> d;
  for (const std::string &k : prefs_keys())
    d.emplace_back(k, se::value_t(*pref_field(*this, k)));
  return se::make_dict(std::move(d));
}

// ---- the service ----

speech_service &speech_service::for_app(cvc::app &app) { return app.slot<speech_service>(); }

void speech_service::add_provider(std::shared_ptr<provider> p) {
  if (!p)
    return;
  std::lock_guard<std::mutex> lk(_mu);
  for (auto &q : _providers)
    if (q->name() == p->name()) {
      q = std::move(p);
      return;
    }
  _providers.push_back(std::move(p));
}

bool speech_service::remove_provider(const std::string &name) {
  std::lock_guard<std::mutex> lk(_mu);
  const auto it = std::find_if(_providers.begin(), _providers.end(),
                               [&](const auto &p) { return p->name() == name; });
  if (it == _providers.end())
    return false;
  _providers.erase(it);
  return true;
}

std::vector<std::shared_ptr<provider>> speech_service::providers() const {
  std::lock_guard<std::mutex> lk(_mu);
  return _providers;
}

std::shared_ptr<provider> speech_service::find_provider(const std::string &name) const {
  std::lock_guard<std::mutex> lk(_mu);
  for (const auto &p : _providers)
    if (p->name() == name)
      return p;
  return nullptr;
}

void speech_service::set_decoder(audio_decoder_factory f) {
  std::lock_guard<std::mutex> lk(_mu);
  _decoder = std::move(f);
}

audio_decoder_factory speech_service::decoder() const {
  std::lock_guard<std::mutex> lk(_mu);
  return _decoder;
}

std::vector<model_info> speech_service::models(const std::string &task) const {
  std::vector<model_info> out;
  for (const auto &p : providers())
    for (model_info m : p->models(task)) {
      m.provider = p->name();
      m.where = p->where();
      out.push_back(std::move(m));
    }
  return out;
}

std::string speech_service::keep_clip(pcm audio, std::string *why) {
  std::lock_guard<std::mutex> lk(_mu);
  const std::size_t bytes = audio.samples.size() * sizeof(float);
  if (_clips.size() >= kClipsMax) {
    if (why)
      *why = "too many clips kept (" + std::to_string(kClipsMax) + "): forget one first";
    return std::string();
  }
  if (_clip_bytes + bytes > kClipBytesMax) {
    if (why)
      *why = "the clips kept are too large: forget one first";
    return std::string();
  }
  const std::string uri = "speech://clip/" + std::to_string(_next_clip++);
  _clip_bytes += bytes;
  _clips.emplace(uri, std::move(audio));
  return uri;
}

std::optional<pcm> speech_service::clip(const std::string &uri) const {
  std::lock_guard<std::mutex> lk(_mu);
  const auto it = _clips.find(uri);
  if (it == _clips.end())
    return std::nullopt;
  return it->second;
}

bool speech_service::forget_clip(const std::string &uri) {
  std::lock_guard<std::mutex> lk(_mu);
  const auto it = _clips.find(uri);
  if (it == _clips.end())
    return false;
  _clip_bytes -= it->second.samples.size() * sizeof(float);
  _clips.erase(it);
  return true;
}

std::size_t speech_service::clips() const {
  std::lock_guard<std::mutex> lk(_mu);
  return _clips.size();
}

void speech_service::set_prefs_store(std::shared_ptr<SettingsStore> store) {
  prefs read;
  if (store) {
    std::string error;
    if (const std::optional<std::string> text = store->read(kPrefsName, &error)) {
      SavedSettings s;
      if (parse_saved_settings(*text, s, nullptr))
        for (const auto &[k, v] : s.leaves)
          if (std::string *f = pref_field(read, k))
            if (v.size() <= kPrefMax)
              *f = v;
    }
  }
  std::lock_guard<std::mutex> lk(_mu);
  _store = std::move(store);
  if (_store)
    _prefs = read;
}

prefs speech_service::get_prefs() const {
  std::lock_guard<std::mutex> lk(_mu);
  return _prefs;
}

bool speech_service::set_prefs(const prefs &p, std::string *why) {
  const auto fail = [why](const std::string &w) {
    if (why)
      *why = w;
    return false;
  };
  for (const std::string &k : prefs_keys()) {
    const std::string &v = *pref_field(p, k);
    if (v.size() > kPrefMax)
      return fail(k + " is at most " + std::to_string(kPrefMax) + " bytes");
    for (char c : v)
      if (static_cast<unsigned char>(c) < 0x20)
        return fail(k + " holds a control character");
  }
  if (!p.server_audio.empty() && p.server_audio != "allow" && p.server_audio != "ask" &&
      p.server_audio != "deny")
    return fail("server_audio is allow, ask or deny, not " + p.server_audio);
  if (!p.placement.empty())
    for (char c : p.placement)
      if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
        return fail("placement is auto, local, server or a provider's name, not " + p.placement);
  std::shared_ptr<SettingsStore> store;
  {
    std::lock_guard<std::mutex> lk(_mu);
    _prefs = p;
    store = _store;
  }
  if (store) {
    SavedSettings s;
    for (const std::string &k : prefs_keys())
      if (!pref_field(p, k)->empty())
        s.leaves[k] = *pref_field(p, k);
    std::string error;
    if (!store->write(kPrefsName, write_saved_settings(s), &error))
      return fail("kept for this run, but not saved: " + error);
  }
  return true;
}

std::string speech_service::next_voice_key() {
  std::lock_guard<std::mutex> lk(_mu);
  return "speech:" + std::to_string(_next_voice++);
}

void speech_service::voice_ended(const std::string &key, double now_s) {
  std::lock_guard<std::mutex> lk(_mu);
  _ended_voices.emplace_back(key, now_s);
}

std::vector<std::string> speech_service::take_played_voices(double now_s) {
  std::lock_guard<std::mutex> lk(_mu);
  std::vector<std::string> out;
  for (auto it = _ended_voices.begin(); it != _ended_voices.end();)
    if (it->second + 2.0 <= now_s) {
      out.push_back(it->first);
      it = _ended_voices.erase(it);
    } else {
      ++it;
    }
  return out;
}

void speech_service::listening(const std::string &target, int pid) {
  std::lock_guard<std::mutex> lk(_mu);
  _listening[target] = pid;
  _stops.erase(target);
}

void speech_service::not_listening(const std::string &target, int pid) {
  std::lock_guard<std::mutex> lk(_mu);
  const auto it = _listening.find(target);
  if (it != _listening.end() && it->second == pid) {
    _listening.erase(it);
    _stops.erase(target);
  }
}

int speech_service::listener(const std::string &target) const {
  std::lock_guard<std::mutex> lk(_mu);
  const auto it = _listening.find(target);
  return it == _listening.end() ? -1 : it->second;
}

void speech_service::ask_stop(const std::string &target) {
  std::lock_guard<std::mutex> lk(_mu);
  if (_listening.count(target))
    _stops[target] = true;
}

bool speech_service::stop_asked(const std::string &target) const {
  std::lock_guard<std::mutex> lk(_mu);
  const auto it = _stops.find(target);
  return it != _stops.end() && it->second;
}

} // namespace speech
} // namespace ariadne
} // namespace cvc

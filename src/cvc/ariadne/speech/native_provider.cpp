/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The native speech provider (docs/roadmap/ARIADNE_SPEECH.md §3, SP1): speech on this device with
// the engines cvcpkg installs, each run as a program of its own that answers on loopback.
//
//   speech to text: whisper.cpp's whisper-server (whisper-cpp or whisper-cpp-cuda) and the
//                   whisper-cpp-model-* packages (share/whisper-cpp/models/ggml-*.bin);
//   text to speech: audio.cpp's audiocpp_server (audio-cpp or audio-cpp-cuda) and the
//                   audio-cpp-model-* packages this file knows (share/audio-cpp/models/...).
//
// A model's id is its package's name after the "whisper-cpp-model-" or "audio-cpp-model-" prefix,
// so the install line for a missing one names it. The engines are found in the prefixes on
// CVC_SPEECH_PREFIX (a path list) and the host's own prefix; each starts at its first request,
// stops after a while unused, and dies with the host. One thread per engine sends it requests in
// order; the sessions' pump() only collects what that thread posted, so the scheduler thread never
// waits on an engine.
//
// Live listening: whisper.cpp has no streaming route, so the session finds utterances in what is
// fed (a level gate with a floor that follows the room), sends the one being heard every second or
// so while the engine is free (partials) and the whole of it when it ends (a final).

#include "native_engine.h"

#include <cvc/ariadne/speech/speech.h>

#if defined(CVC_SPEECH_NATIVE_ENGINES) && defined(CVC_NET_HAVE_CURL)

#include "../../net/json_lite.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/process.h>
#include <cvc/state/state_exec/exceptions.h>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <locale>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <thread>

namespace cvc {
namespace ariadne {
namespace speech {

namespace {

namespace fs = std::filesystem;
namespace se = cvc::state_exec;
namespace jl = cvc::net::json_lite;
using namespace native;
using steady = std::chrono::steady_clock;

#ifdef _WIN32
constexpr const char *kExe = ".exe";
constexpr char kPathSep = ';';
#else
constexpr const char *kExe = "";
constexpr char kPathSep = ':';
#endif

double seconds_since(steady::time_point t) {
  return std::chrono::duration<double>(steady::now() - t).count();
}

// ---- small text helpers ----

std::string json_quote(const std::string &s) {
  std::string o = "\"";
  for (unsigned char c : s) {
    switch (c) {
    case '"':
      o += "\\\"";
      break;
    case '\\':
      o += "\\\\";
      break;
    case '\n':
      o += "\\n";
      break;
    case '\r':
      o += "\\r";
      break;
    case '\t':
      o += "\\t";
      break;
    default:
      if (c < 0x20) {
        char buf[8];
        std::snprintf(buf, sizeof(buf), "\\u%04x", c);
        o += buf;
      } else {
        o += static_cast<char>(c);
      }
    }
  }
  return o + "\"";
}

std::string json_number(double d) {
  if (!std::isfinite(d))
    return "0";
  std::ostringstream os;
  os.imbue(std::locale::classic());
  os.precision(12);
  os << d;
  return os.str();
}

// A DSL value as JSON: what a model's options may hold (strings, numbers, truth, lists, dicts).
std::string value_json(const se::value_t &v) {
  if (v.is_nil())
    return "null";
  if (const bool *b = std::get_if<bool>(&v.v))
    return *b ? "true" : "false";
  if (const std::int64_t *i = std::get_if<std::int64_t>(&v.v))
    return std::to_string(*i);
  if (const double *d = std::get_if<double>(&v.v))
    return json_number(*d);
  if (const std::string *s = std::get_if<std::string>(&v.v))
    return json_quote(*s);
  if (const se::list_ptr *l = std::get_if<se::list_ptr>(&v.v)) {
    std::string o = "[";
    if (*l)
      for (std::size_t k = 0; k < (*l)->size(); ++k)
        o += (k ? "," : "") + value_json((**l)[k]);
    return o + "]";
  }
  if (const se::dict_ptr *d = std::get_if<se::dict_ptr>(&v.v)) {
    std::string o = "{";
    bool first = true;
    if (*d)
      for (const auto &[k, x] : **d) {
        o += (first ? "" : ",") + json_quote(k) + ":" + value_json(x);
        first = false;
      }
    return o + "}";
  }
  throw std::invalid_argument("an option is a string, a number, #t/#f, a list or a dict");
}

std::string trim(std::string s) {
  const auto sp = [](unsigned char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; };
  while (!s.empty() && sp(static_cast<unsigned char>(s.back())))
    s.pop_back();
  std::size_t i = 0;
  while (i < s.size() && sp(static_cast<unsigned char>(s[i])))
    ++i;
  return s.substr(i);
}

std::string lower(std::string s) {
  for (char &c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// Whether TEXT is only a marker the engine writes for what is not speech: "[BLANK_AUDIO]",
// "(music)", "[ Silence ]", "*cough*", or nothing at all.
bool not_speech(const std::string &text) {
  const std::string t = trim(text);
  if (t.empty())
    return true;
  std::size_t i = 0;
  bool any = false;
  while (i < t.size()) {
    while (i < t.size() && (t[i] == ' ' || t[i] == '.'))
      ++i;
    if (i >= t.size())
      break;
    const char open = t[i];
    const char close = open == '[' ? ']' : open == '(' ? ')' : open == '*' ? '*' : 0;
    if (!close)
      return false;
    const std::size_t end = t.find(close, i + 1);
    if (end == std::string::npos)
      return false;
    any = true;
    i = end + 1;
  }
  return any;
}

// whisper.cpp names the language it heard ("english"); the forms use codes ("en").
std::string language_code(const std::string &name) {
  const std::string n = lower(trim(name));
  if (n.size() <= 3)
    return n;
  // whisper.cpp's g_lang table, name -> code.
  static constexpr const char *const kNames[][2] = {
      {"english", "en"},     {"chinese", "zh"},    {"german", "de"},
      {"spanish", "es"},     {"russian", "ru"},    {"korean", "ko"},
      {"french", "fr"},      {"japanese", "ja"},   {"portuguese", "pt"},
      {"turkish", "tr"},     {"polish", "pl"},     {"catalan", "ca"},
      {"dutch", "nl"},       {"arabic", "ar"},     {"swedish", "sv"},
      {"italian", "it"},     {"indonesian", "id"}, {"hindi", "hi"},
      {"finnish", "fi"},     {"vietnamese", "vi"}, {"hebrew", "he"},
      {"ukrainian", "uk"},   {"greek", "el"},      {"malay", "ms"},
      {"czech", "cs"},       {"romanian", "ro"},   {"danish", "da"},
      {"hungarian", "hu"},   {"tamil", "ta"},      {"norwegian", "no"},
      {"thai", "th"},        {"urdu", "ur"},       {"croatian", "hr"},
      {"bulgarian", "bg"},   {"lithuanian", "lt"}, {"latin", "la"},
      {"maori", "mi"},       {"malayalam", "ml"},  {"welsh", "cy"},
      {"slovak", "sk"},      {"telugu", "te"},     {"persian", "fa"},
      {"latvian", "lv"},     {"bengali", "bn"},    {"serbian", "sr"},
      {"azerbaijani", "az"}, {"slovenian", "sl"},  {"kannada", "kn"},
      {"estonian", "et"},    {"macedonian", "mk"}, {"breton", "br"},
      {"basque", "eu"},      {"icelandic", "is"},  {"armenian", "hy"},
      {"nepali", "ne"},      {"mongolian", "mn"},  {"bosnian", "bs"},
      {"kazakh", "kk"},      {"albanian", "sq"},   {"swahili", "sw"},
      {"galician", "gl"},    {"marathi", "mr"},    {"punjabi", "pa"},
      {"sinhala", "si"},     {"khmer", "km"},      {"shona", "sn"},
      {"yoruba", "yo"},      {"somali", "so"},     {"afrikaans", "af"},
      {"occitan", "oc"},     {"georgian", "ka"},   {"belarusian", "be"},
      {"tajik", "tg"},       {"sindhi", "sd"},     {"gujarati", "gu"},
      {"amharic", "am"},     {"yiddish", "yi"},    {"lao", "lo"},
      {"uzbek", "uz"},       {"faroese", "fo"},    {"haitian creole", "ht"},
      {"pashto", "ps"},      {"turkmen", "tk"},    {"nynorsk", "nn"},
      {"maltese", "mt"},     {"sanskrit", "sa"},   {"luxembourgish", "lb"},
      {"myanmar", "my"},     {"tibetan", "bo"},    {"tagalog", "tl"},
      {"malagasy", "mg"},    {"assamese", "as"},   {"tatar", "tt"},
      {"hawaiian", "haw"},   {"lingala", "ln"},    {"hausa", "ha"},
      {"bashkir", "ba"},     {"javanese", "jw"},   {"sundanese", "su"},
      {"cantonese", "yue"}};
  for (const auto &row : kNames)
    if (n == row[0])
      return row[1];
  return n;
}

// ---- what is installed ----

struct asr_model {
  std::string id;
  fs::path file;
  std::uint64_t bytes = 0;
  bool english_only = false;
};

// One audio.cpp model this provider can speak with: a TTS model that needs no reference voice.
struct tts_model {
  std::string id, family, tier, licence;
  std::string rel; // its file under the prefix
  std::vector<std::string> languages, voices;
  std::string default_voice;
  fs::path file;
  std::uint64_t bytes = 0;
};

// Kokoro's voices: the first letter is the language, the second the gender.
constexpr const char *const kKokoroVoices[] = {
    "af_heart",    "af_alloy",  "af_aoede",   "af_bella",      "af_jessica",  "af_kore",
    "af_nicole",   "af_nova",   "af_river",   "af_sarah",      "af_sky",      "am_adam",
    "am_echo",     "am_eric",   "am_fenrir",  "am_liam",       "am_michael",  "am_onyx",
    "am_puck",     "am_santa",  "bf_alice",   "bf_emma",       "bf_isabella", "bf_lily",
    "bm_daniel",   "bm_fable",  "bm_george",  "bm_lewis",      "ef_dora",     "em_alex",
    "em_santa",    "ff_siwis",  "hf_alpha",   "hf_beta",       "hm_omega",    "hm_psi",
    "if_sara",     "im_nicola", "jf_alpha",   "jf_gongitsune", "jf_nezumi",   "jf_tebukuro",
    "jm_kumo",     "pf_dora",   "pm_alex",    "pm_santa",      "zf_xiaobei",  "zf_xiaoni",
    "zf_xiaoxiao", "zf_xiaoyi", "zm_yunjian", "zm_yunxi",      "zm_yunxia",   "zm_yunyang"};

// A Kokoro voice's language, as audio.cpp names it ("" for an unknown prefix).
std::string kokoro_language(const std::string &voice) {
  if (voice.size() < 3)
    return std::string();
  switch (voice[0]) {
  case 'a':
    return "en-us";
  case 'b':
    return "en-gb";
  case 'e':
    return "es";
  case 'f':
    return "fr-fr";
  case 'h':
    return "hi";
  case 'i':
    return "it";
  case 'j':
    return "ja";
  case 'p':
    return "pt-br";
  case 'z':
    return "zh";
  default:
    return std::string();
  }
}

std::string kokoro_language_name(char c) {
  switch (c) {
  case 'a':
    return "American English";
  case 'b':
    return "British English";
  case 'e':
    return "Spanish";
  case 'f':
    return "French";
  case 'h':
    return "Hindi";
  case 'i':
    return "Italian";
  case 'j':
    return "Japanese";
  case 'p':
    return "Brazilian Portuguese";
  case 'z':
    return "Mandarin Chinese";
  default:
    return "unknown";
  }
}

bool is_kokoro(const std::string &family) { return family == "kokoro_tts"; }

// The audio.cpp models this provider offers, in the order "auto" tries them. Built per call: no
// table outlives it (tools/singleton_scan).
std::vector<tts_model> tts_table() {
  std::vector<std::string> kokoro_all(std::begin(kKokoroVoices), std::end(kKokoroVoices));
  std::vector<std::string> kokoro_en;
  for (const std::string &v : kokoro_all)
    if (v[0] == 'a' || v[0] == 'b')
      kokoro_en.push_back(v);
  std::vector<tts_model> t;
  const auto add = [&t](std::string id, std::string family, std::string tier, std::string licence,
                        std::string rel, std::vector<std::string> languages,
                        std::vector<std::string> voices, std::string default_voice) {
    tts_model m;
    m.id = std::move(id);
    m.family = std::move(family);
    m.tier = std::move(tier);
    m.licence = std::move(licence);
    m.rel = std::move(rel);
    m.languages = std::move(languages);
    m.voices = std::move(voices);
    m.default_voice = std::move(default_voice);
    t.push_back(std::move(m));
  };
  add("kokoro-82m-q8-0", "kokoro_tts", "small", "Apache-2.0 AND MIT",
      "share/audio-cpp/models/Kokoro-82M-GGUF/kokoro-82m-q8_0.gguf", {"en"}, kokoro_en, "af_heart");
  add("kokoro-82m-multilingual-q8-0", "kokoro_tts", "small",
      "Apache-2.0 AND MIT AND GPL-3.0-or-later AND BSD-3-Clause",
      "share/audio-cpp/models/Kokoro-82M-GGUF/kokoro-82m-multilingual-q8_0.gguf",
      {"en", "es", "fr", "hi", "it", "ja", "pt", "zh"}, kokoro_all, "af_heart");
  add("kitten-tts-mini-0-8", "kitten_tts", "small", "Apache-2.0",
      "share/audio-cpp/models/KittenTTS-GGUF/kitten-tts-mini-0.8-orig.gguf", {"en"},
      {"Leo", "Bella", "Jasper", "Luna", "Bruno", "Rosie", "Hugo", "Kiki"}, "Leo");
  add("supertonic-3-f16", "supertonic", "small", "OpenRAIL-M",
      "share/audio-cpp/models/Supertonic-3-GGUF/supertonic-3-f16.gguf",
      {"en", "ko", "ja", "ar", "bg", "cs", "da", "de", "el", "es", "et",
       "fi", "fr", "hi", "hr", "hu", "id", "it", "lt", "lv", "nl", "pl",
       "pt", "ro", "ru", "sk", "sl", "sv", "tr", "uk", "vi"},
      {"M1", "M2", "M3", "M4", "M5", "F1", "F2", "F3", "F4", "F5"}, "M1");
  add("pocket-tts-english-q8-0", "pocket_tts", "small", "CC-BY-4.0",
      "share/audio-cpp/models/PocketTTS-GGUF/english/pocket-tts-english-q8_0.gguf", {"en"},
      {"alba"}, "alba");
  add("chatterbox-turbo-q8-0", "chatterbox_turbo", "medium", "MIT",
      "share/audio-cpp/models/Chatterbox-Turbo-GGUF/chatterbox-turbo-q8_0.gguf", {"en"}, {}, "");
  add("qwen3-tts-12hz-1-7b-customvoice-q8-0", "qwen3_tts", "large", "Apache-2.0",
      "share/audio-cpp/models/Qwen3-TTS-12Hz-1.7B-CustomVoice-GGUF/"
      "qwen3-tts-12hz-1.7b-customvoice-q8_0.gguf",
      {"zh", "en", "ja", "ko", "de", "fr", "ru", "pt", "es", "it"},
      {"vivian", "serena", "uncle_fu", "ryan", "aiden", "ono_anna", "sohee", "eric", "dylan"},
      "vivian");
  add("voxcpm2-q8-0", "voxcpm2", "large", "Apache-2.0",
      "share/audio-cpp/models/VoxCPM2-GGUF/voxcpm2-q8_0.gguf",
      {"ar", "my", "zh", "da", "nl", "en", "fi", "fr", "de", "el", "he", "hi", "id", "it", "ja",
       "km", "ko", "lo", "ms", "no", "pl", "pt", "ru", "es", "sw", "sv", "tl", "th", "tr", "vi"},
      {}, "");
  return t;
}

std::uint64_t file_bytes(const fs::path &p) {
  std::error_code ec;
  const auto n = fs::file_size(p, ec);
  return ec ? 0 : static_cast<std::uint64_t>(n);
}

bool is_file(const fs::path &p) {
  std::error_code ec;
  return fs::is_regular_file(p, ec);
}

// A whisper model file's id: "ggml-base.en.bin" -> "base-en", as its package names it.
std::string whisper_id(const std::string &filename) {
  std::string s = filename.substr(5, filename.size() - 5 - 4); // drop "ggml-" and ".bin"
  for (char &c : s)
    if (c == '.' || c == '_')
      c = '-';
  return s;
}

// A whisper model's size class, from its name.
std::string whisper_tier(const std::string &id) {
  if (id.rfind("large", 0) == 0)
    return "large";
  if (id.rfind("medium", 0) == 0 || id.rfind("small", 0) == 0)
    return "medium";
  return "small";
}

// Whether a ggml library for CUDA sits in DIR (the engine was built for it).
bool has_cuda(const fs::path &dir) {
#ifdef _WIN32
  return is_file(dir / "ggml-cuda.dll");
#else
  return is_file(dir / "libggml-cuda.so") || is_file(dir / "libggml-cuda.dylib");
#endif
}

struct installed {
  std::vector<fs::path> roots;
  // speech to text
  fs::path whisper_exe;
  std::vector<fs::path> whisper_dll_dirs;
  bool whisper_cuda = false;
  std::vector<asr_model> asr;
  // text to speech
  fs::path tts_exe;
  std::vector<fs::path> tts_dll_dirs;
  bool tts_cuda = false;
  std::vector<tts_model> tts;
};

std::vector<fs::path> split_paths(const std::string &list) {
  std::vector<fs::path> out;
  std::string cur;
  for (char c : list) {
    if (c == kPathSep) {
      if (!cur.empty())
        out.emplace_back(cur);
      cur.clear();
    } else {
      cur += c;
    }
  }
  if (!cur.empty())
    out.emplace_back(cur);
  return out;
}

installed find_installed(const native_options &o) {
  installed in;
  std::vector<fs::path> roots;
  for (const std::string &r : o.roots)
    roots.emplace_back(r);
  if (roots.empty()) {
    if (const char *env = std::getenv("CVC_SPEECH_PREFIX"))
      roots = split_paths(env);
    const fs::path self = cvc::process::self_path();
    if (!self.empty())
      roots.push_back(self.parent_path().parent_path()); // <prefix>/bin/<host>
  }
  for (const fs::path &r : roots) {
    std::error_code ec;
    if (fs::is_directory(r, ec) && std::find(in.roots.begin(), in.roots.end(), r) == in.roots.end())
      in.roots.push_back(r);
  }

  for (const fs::path &r : in.roots) {
    // whisper.cpp: the first prefix with the server; models from every prefix.
    const fs::path ws = r / "bin" / (std::string("whisper-server") + kExe);
    if (in.whisper_exe.empty() && is_file(ws)) {
      in.whisper_exe = ws;
      in.whisper_dll_dirs = {r / "bin", r / "lib"};
      in.whisper_cuda = has_cuda(r / "bin") || has_cuda(r / "lib");
    }
    const fs::path dir = r / "share" / "whisper-cpp" / "models";
    std::error_code ec;
    if (fs::is_directory(dir, ec)) {
      for (const auto &e : fs::directory_iterator(dir, ec)) {
        const std::string f = e.path().filename().string();
        if (f.size() <= 9 || f.rfind("ggml-", 0) != 0 || f.compare(f.size() - 4, 4, ".bin") != 0)
          continue;
        // VAD models and Parakeet (parakeet-cli's, not whisper-server's) are not transcribers.
        if (f.find("silero") != std::string::npos || f.find("parakeet") != std::string::npos)
          continue;
        asr_model m;
        m.id = whisper_id(f);
        if (std::any_of(in.asr.begin(), in.asr.end(),
                        [&](const asr_model &x) { return x.id == m.id; }))
          continue;
        m.file = e.path();
        m.bytes = file_bytes(e.path());
        m.english_only = f.find(".en") != std::string::npos;
        in.asr.push_back(std::move(m));
      }
    }

    // audio.cpp: the server sits in libexec (bin has a script that sets PATH for it).
    for (const fs::path &cand :
         {r / "libexec" / "audio-cpp" / (std::string("audiocpp_server") + kExe),
          r / "bin" / (std::string("audiocpp_server") + kExe)}) {
      if (in.tts_exe.empty() && is_file(cand)) {
        in.tts_exe = cand;
        in.tts_dll_dirs = {r / "bin", r / "lib"};
        in.tts_cuda = has_cuda(cand.parent_path()) || has_cuda(r / "bin") || has_cuda(r / "lib");
      }
    }
  }
  for (tts_model &m : tts_table()) {
    for (const fs::path &r : in.roots) {
      const fs::path f = r / m.rel;
      if (is_file(f)) {
        m.file = f;
        m.bytes = file_bytes(f);
        in.tts.push_back(m);
        break;
      }
    }
  }
  // "auto" takes the first: on a GPU large-v3-turbo (as good as large-v3, fast there), then the
  // rest smallest first.
  std::stable_sort(in.asr.begin(), in.asr.end(), [&](const asr_model &a, const asr_model &b) {
    const bool ta = in.whisper_cuda && a.id.rfind("large-v3-turbo", 0) == 0;
    const bool tb = in.whisper_cuda && b.id.rfind("large-v3-turbo", 0) == 0;
    if (ta != tb)
      return ta;
    return a.bytes < b.bytes;
  });
  return in;
}

// ---- an engine: a server program and the thread that talks to it ----

struct engine_spec {
  std::string name; // "whisper-server", for messages and its log's name
  fs::path exe;
  std::vector<fs::path> dll_dirs;
  // Its arguments for a start on PORT with MODEL (its model file, or "" for one that loads its
  // own). False, with why, when it cannot be started.
  std::function<bool(int port, const std::string &model, std::vector<std::string> &args,
                     std::string &why)>
      args;
  // Switches a running engine to MODEL; false (it is restarted with MODEL) when it cannot.
  std::function<bool(const std::string &url, const std::string &model,
                     const std::function<bool()> &cancelled, std::string &why)>
      load;
  std::string health = "/health";
  double start_s = 120.0; // the longest it may take to answer (a large model on a CPU)
};

class engine {
public:
  engine(engine_spec spec, fs::path log_dir, double idle_s, std::string fixed_url)
      : _spec(std::move(spec)), _log_dir(std::move(log_dir)), _idle_s(idle_s),
        _fixed(std::move(fixed_url)), _worker([this] { idle(); }) {}
  ~engine() { _closing.store(true); } // the worker (the last member) goes first and joins

  engine(const engine &) = delete;
  engine &operator=(const engine &) = delete;

  void post(std::function<void()> task) { _worker.post(std::move(task)); }
  bool closing() const { return _closing.load(); }
  const std::string &name() const { return _spec.name; }

  // On the engine's thread: its base URL, the engine running MODEL ("" = whatever it runs), started
  // or switched now if it must be; "" with why when it cannot be.
  std::string ready(const std::string &model, const std::function<bool()> &cancelled,
                    std::string &why) {
    _last = steady::now();
    if (!_fixed.empty()) { // a test's engine, already running
      if (!model.empty() && model != _loaded && _spec.load) {
        if (!_spec.load(_fixed, model, cancelled, why))
          return std::string();
        _loaded = model;
      }
      return _fixed;
    }
    if (!_url.empty() && _proc.alive()) {
      if (model.empty() || model == _loaded)
        return _url;
      std::string load_why;
      if (_spec.load && _spec.load(_url, model, cancelled, load_why)) {
        _loaded = model;
        return _url;
      }
      if (cancelled()) {
        why = "cancelled";
        return std::string();
      }
      // it may have died loading: start it again with the model
    }
    if (!_url.empty() && !_proc.alive())
      _url.clear(); // it stopped: start it again
    return start(model, cancelled, why);
  }

  // The tail of its log, for a failure's message.
  std::string log_tail() const { return file_tail(_log, 600); }

private:
  std::string start(const std::string &model, const std::function<bool()> &cancelled,
                    std::string &why) {
    _proc.kill();
    _url.clear();
    _loaded.clear();
    const int port = free_loopback_port();
    if (!port) {
      why = "no free port on 127.0.0.1 for " + _spec.name;
      return std::string();
    }
    std::vector<std::string> args;
    if (!_spec.args(port, model, args, why))
      return std::string();
    std::error_code ec;
    fs::create_directories(_log_dir, ec);
    _log = _log_dir / (_spec.name + ".log");
    std::string start_why;
    if (!_proc.start(_spec.exe, args, _spec.dll_dirs, _log, start_why)) {
      why = _spec.name + " could not be started: " + start_why;
      return std::string();
    }
    const std::string url = "http://127.0.0.1:" + std::to_string(port);
    const steady::time_point t0 = steady::now();
    http_options o;
    o.connect_ms = 150; // a closed port on loopback can take seconds to refuse (Windows)
    o.timeout_ms = 2000;
    for (;;) {
      if (cancelled()) {
        _proc.kill();
        why = "cancelled";
        return std::string();
      }
      if (!_proc.alive()) {
        why = _spec.name + " stopped as it started (exit code " +
              std::to_string(_proc.exit_code()) + ")";
        const std::string tail = log_tail();
        if (!tail.empty())
          why += ": " + tail;
        return std::string();
      }
      const http_reply r = http_get(url + _spec.health, o);
      if (r.status == 200) {
        _url = url;
        _loaded = model;
        _last = steady::now();
        return _url;
      }
      if (seconds_since(t0) > _spec.start_s) {
        _proc.kill();
        why = _spec.name + " did not answer within " +
              std::to_string(static_cast<int>(_spec.start_s)) + " s";
        const std::string tail = log_tail();
        if (!tail.empty())
          why += ": " + tail;
        return std::string();
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }

  // On the engine's thread, about once a second with nothing to do: stop it once it has been idle
  // a while (it gives its memory, the GPU's too, back).
  void idle() {
    if (_url.empty() || _idle_s <= 0)
      return;
    if (seconds_since(_last) >= _idle_s) {
      _proc.kill();
      _url.clear();
      _loaded.clear();
    }
  }

  engine_spec _spec;
  fs::path _log_dir, _log;
  double _idle_s;
  std::string _fixed;
  // The engine's thread's alone:
  child_process _proc;
  std::string _url, _loaded;
  steady::time_point _last = steady::now();
  std::atomic<bool> _closing{false};
  worker _worker; // last: destroyed first, so its thread is gone before the rest
};

// ---- what a session and the engine's thread share ----

struct job_state {
  std::mutex mu;
  std::deque<event> events;
  bool over = false;
  std::atomic<bool> cancel{false};
  std::atomic<double> progress{0.0};

  void post(event e) {
    std::lock_guard<std::mutex> lk(mu);
    events.push_back(std::move(e));
  }
  void end() {
    std::lock_guard<std::mutex> lk(mu);
    over = true;
  }
  // Moves what was posted to OUT; true once it is over and all of it was given.
  bool drain(std::vector<event> &out) {
    std::lock_guard<std::mutex> lk(mu);
    while (!events.empty()) {
      out.push_back(std::move(events.front()));
      events.pop_front();
    }
    return over;
  }
};

event error_event(std::string why) {
  event e;
  e.kind = event::type::error;
  e.text = std::move(why);
  return e;
}

event done_event(std::string language) {
  event e;
  e.kind = event::type::done;
  e.language = std::move(language);
  return e;
}

// A session whose work the engine's thread does: pump() only hands on what it posted.
class engine_session : public session {
public:
  engine_session(std::shared_ptr<engine> eng, std::shared_ptr<job_state> st)
      : _eng(std::move(eng)), _st(std::move(st)) {}
  bool pump(std::size_t, std::vector<event> &out) override {
    if (_over)
      return true;
    if (_st->cancel.load())
      return _over = true;
    return _over = _st->drain(out);
  }
  double progress() const override { return _st->progress.load(); }
  void cancel() override { _st->cancel.store(true); }

private:
  std::shared_ptr<engine> _eng; // keeps the engine (and its thread) while the job may run
  std::shared_ptr<job_state> _st;
  bool _over = false;
};

// ---- whisper.cpp ----

// The extra form fields OPTIONS (a dict or nil) gives an /inference request. Any other key is
// refused, naming the valid ones.
std::vector<form_part> whisper_options(const std::string &model, const se::value_t &options) {
  std::vector<form_part> out;
  if (options.is_nil())
    return out;
  const se::dict_ptr *d = std::get_if<se::dict_ptr>(&options.v);
  if (!d || !*d)
    throw std::invalid_argument(model + ": options is a dict");
  for (const auto &[k, v] : **d) {
    form_part p;
    p.name = k;
    if (k == "prompt") {
      const std::string *s = std::get_if<std::string>(&v.v);
      if (!s)
        throw std::invalid_argument(model + ": option prompt is a string");
      p.value = *s;
    } else if (k == "beam-size") {
      const std::int64_t *i = std::get_if<std::int64_t>(&v.v);
      if (!i || *i < 1 || *i > 16)
        throw std::invalid_argument(model + ": option beam-size is a whole number from 1 to 16");
      p.name = "beam_size";
      p.value = std::to_string(*i);
    } else if (k == "temperature") {
      const double *x = std::get_if<double>(&v.v);
      const std::int64_t *i = std::get_if<std::int64_t>(&v.v);
      const double t = x ? *x : i ? static_cast<double>(*i) : -1.0;
      if (t < 0.0 || t > 1.0)
        throw std::invalid_argument(model + ": option temperature is a number from 0 to 1");
      p.value = json_number(t);
    } else if (k == "translate") {
      const bool *b = std::get_if<bool>(&v.v);
      if (!b)
        throw std::invalid_argument(model + ": option translate is #t or #f");
      p.value = *b ? "true" : "false";
    } else {
      throw std::invalid_argument(model + ": unknown option '" + k +
                                  "'; valid: prompt, beam-size, temperature, translate");
    }
    out.push_back(std::move(p));
  }
  return out;
}

se::value_t whisper_params() {
  const auto param = [](const char *name, const char *type, se::value_t def, const char *doc) {
    return se::make_dict({{"name", se::value_t(name)},
                          {"type", se::value_t(type)},
                          {"default", std::move(def)},
                          {"doc", se::value_t(doc)}});
  };
  return se::make_list(
      {param("prompt", "string", se::value_t(""), "words to expect: names, terms, a style"),
       param("beam-size", "int", se::value_t(5), "beams searched (more: slower, a little better)"),
       param("temperature", "number", se::value_t(0.0), "0 = the likeliest words"),
       param("translate", "bool", se::value_t(false), "write English whatever is heard")});
}

struct heard {
  std::string text, language;
  std::vector<segment> segments;
};

// Sends AUDIO (16 kHz mono) to the engine and reads what it heard: its segments, their times
// offset by AT seconds. False, with why, when it could not.
bool whisper_inference(engine &eng, const asr_model &m, const pcm &audio,
                       const std::string &language, const std::vector<form_part> &extra, double at,
                       const std::function<bool()> &cancelled, heard &out, std::string &why) {
  const std::string url = eng.ready(m.file.string(), cancelled, why);
  if (url.empty())
    return false;
  std::vector<form_part> parts;
  form_part file;
  file.name = "file";
  file.value = wav_bytes(audio);
  file.filename = "audio.wav";
  file.type = "audio/wav";
  parts.push_back(std::move(file));
  parts.push_back({"response_format", "verbose_json", "", ""});
  parts.push_back({"no_language_probabilities", "true", "", ""});
  bool has_temperature = false;
  for (const form_part &p : extra)
    has_temperature = has_temperature || p.name == "temperature";
  if (!has_temperature)
    parts.push_back({"temperature", "0.0", "", ""});
  if (!m.english_only)
    parts.push_back({"language", language.empty() ? std::string("auto") : language, "", ""});
  parts.insert(parts.end(), extra.begin(), extra.end());
  http_options o;
  o.connect_ms = 2000;
  o.cancelled = cancelled;
  const http_reply r = http_post_form(url + "/inference", parts, o);
  if (r.cancelled || cancelled()) {
    why = "cancelled";
    return false;
  }
  if (!r.error.empty()) {
    why = eng.name() + ": " + r.error;
    return false;
  }
  if (!r.ok()) {
    why = eng.name() + " answered " + std::to_string(r.status);
    const std::string body = trim(r.body);
    if (!body.empty() && body.size() < 300)
      why += ": " + body;
    if (r.status == 400)
      why += " (it could not read the audio)";
    return false;
  }
  std::string perr;
  const std::optional<jl::Value> doc = jl::parse(r.body, &perr);
  if (!doc || !doc->is_object()) {
    why = eng.name() + " answered what is not JSON (" + perr + ")";
    return false;
  }
  out.language = m.english_only ? std::string("en")
                                : language_code(doc->string_at("language").value_or(language));
  if (const jl::Value *segs = doc->get("segments")) {
    for (const jl::Value &s : segs->items) {
      if (!s.is_object())
        continue;
      segment g;
      g.text = trim(s.string_at("text").value_or(""));
      if (not_speech(g.text))
        continue;
      if (const jl::Value *nsp = s.get("no_speech_prob"); nsp && nsp->num > 0.8)
        continue;
      if (const jl::Value *a = s.get("start"))
        g.start = at + a->num;
      if (const jl::Value *b = s.get("end"))
        g.end = at + b->num;
      if (!out.text.empty())
        out.text += " ";
      out.text += g.text;
      out.segments.push_back(std::move(g));
    }
  } else {
    out.text = trim(doc->string_at("text").value_or(""));
    if (not_speech(out.text))
      out.text.clear();
  }
  return true;
}

// The whisper-server program, its arguments and its model switch.
engine_spec whisper_spec(const installed &in) {
  engine_spec s;
  s.name = "whisper-server";
  s.exe = in.whisper_exe;
  s.dll_dirs = in.whisper_dll_dirs;
  const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
  const unsigned threads = std::clamp(hw / 2, 1u, 8u);
  s.args = [threads](int port, const std::string &model, std::vector<std::string> &args,
                     std::string &why) {
    if (model.empty()) {
      why = "no model to start whisper-server with";
      return false;
    }
    args = {"-m",     model,
            "--host", "127.0.0.1",
            "--port", std::to_string(port),
            "-t",     std::to_string(threads),
            "-l",     "auto"};
    return true;
  };
  s.load = [](const std::string &url, const std::string &model,
              const std::function<bool()> &cancelled, std::string &why) {
    http_options o;
    o.connect_ms = 2000;
    o.cancelled = cancelled;
    const http_reply r = http_post_form(url + "/load", {{"model", model, "", ""}}, o);
    if (r.ok())
      return true;
    why = "whisper-server could not load " + fs::path(model).filename().string() + ": " +
          (r.error.empty() ? "it answered " + std::to_string(r.status) : r.error);
    return false;
  };
  return s;
}

// A recording, sent whole.
std::unique_ptr<session> whisper_batch(const std::shared_ptr<engine> &eng, const asr_model &m,
                                       transcribe_request r, bool cuda) {
  std::vector<form_part> extra = whisper_options(r.model, r.options);
  auto st = std::make_shared<job_state>();
  engine *e = eng.get();
  const double audio_s = r.audio.seconds();
  // whisper-server says nothing until it is done: progress is a guess from its usual pace.
  const double expect_s = 2.0 + audio_s * (cuda ? 0.03 : 0.3);
  auto audio = std::make_shared<pcm>(std::move(r.audio));
  e->post([e, m, st, audio, language = r.language, extra = std::move(extra), expect_s] {
    if (st->cancel.load())
      return st->end();
    const steady::time_point t0 = steady::now();
    const auto cancelled = [st, e, t0, expect_s] {
      st->progress.store(std::min(0.95, seconds_since(t0) / expect_s));
      return st->cancel.load() || e->closing();
    };
    heard h;
    std::string why;
    if (!whisper_inference(*e, m, *audio, language, extra, 0.0, cancelled, h, why)) {
      if (!st->cancel.load())
        st->post(error_event(why));
      return st->end();
    }
    for (const segment &g : h.segments) {
      event f;
      f.kind = event::type::final;
      f.text = g.text;
      f.segments = {g};
      st->post(std::move(f));
    }
    if (h.segments.empty() && !h.text.empty()) {
      event f;
      f.kind = event::type::final;
      f.text = h.text;
      st->post(std::move(f));
    }
    st->progress.store(1.0);
    st->post(done_event(h.language));
    st->end();
  });
  return std::make_unique<engine_session>(eng, st);
}

// What a live session and its jobs on the engine's thread share: the session may go while they
// are queued.
struct live_state : job_state {
  std::atomic<std::uint64_t> closed{0}; // the last utterance sent whole
  std::atomic<int> jobs{0};             // sent and not yet answered
  std::mutex language_mu;
  std::string language; // what the engine heard last
};

// Live audio: utterances found by level, sent as they grow (partials) and when they end (finals).
class whisper_live : public live_session {
public:
  whisper_live(std::shared_ptr<engine> eng, asr_model m, listen_request r,
               std::vector<form_part> extra)
      : _eng(std::move(eng)), _m(std::move(m)), _language(r.language), _extra(std::move(extra)),
        _st(std::make_shared<live_state>()),
        _rs(r.rate != kEngineRate ? std::make_unique<resampler>(r.rate, kEngineRate) : nullptr) {
    // The engine is started, with the model, as listening starts, not at the first words: on a
    // CPU that takes seconds, and the first partial would wait for it. An engine that can't be
    // had ends the listen at once, saying why.
    engine *e = _eng.get();
    std::shared_ptr<live_state> st = _st;
    e->post([e, st, file = _m.file.string()] {
      if (st->cancel.load())
        return;
      std::string why;
      if (e->ready(
               file, [st, e] { return st->cancel.load() || e->closing(); }, why)
              .empty() &&
          !st->cancel.load())
        st->post(error_event(why));
    });
  }

  void feed(const float *samples, std::size_t n) override {
    std::lock_guard<std::mutex> lk(_mu);
    if (_rs) {
      std::vector<float> out;
      _rs->push(samples, n, out);
      _pending.insert(_pending.end(), out.begin(), out.end());
    } else {
      _pending.insert(_pending.end(), samples, samples + n);
    }
  }
  void finish() override { _finished.store(true); }
  void cancel() override { _st->cancel.store(true); }

  bool pump(std::size_t, std::vector<event> &out) override {
    if (_over)
      return true;
    if (_st->cancel.load())
      return _over = true;
    const bool finished = _finished.load();
    {
      std::lock_guard<std::mutex> lk(_mu);
      hear(finished);
    }
    const std::size_t from = out.size();
    _st->drain(out);
    for (std::size_t k = from; k < out.size(); ++k)
      if (out[k].kind == event::type::error)
        return _over = true; // the engine could not be had: the listen ends, saying why
    if (finished && !_in && _st->jobs.load() == 0) {
      _st->drain(out); // what the last job posted before it was counted out
      std::string language;
      {
        std::lock_guard<std::mutex> lk(_st->language_mu);
        language = _st->language;
      }
      out.push_back(done_event(language.empty() ? _language : language));
      return _over = true;
    }
    return false;
  }

private:
  static constexpr std::size_t kBlock = kEngineRate / 50; // 20 ms
  static constexpr double kQuietEndS = 0.6;               // this long quiet ends an utterance
  static constexpr double kMaxS = 20.0;                   // a longer one is sent in parts
  static constexpr double kPreS = 0.3;                    // kept from before the first loud block
  static constexpr double kPartialEveryS = 1.0;
  static constexpr double kMinPartialS = 0.6;

  // Hear the whole blocks of what is pending (the lock held).
  void hear(bool finished) {
    while (_pending.size() >= kBlock) {
      std::vector<float> b(_pending.begin(), _pending.begin() + kBlock);
      _pending.erase(_pending.begin(), _pending.begin() + kBlock);
      double sum = 0.0;
      for (float x : b)
        sum += static_cast<double>(x) * x;
      const double rms = std::sqrt(sum / kBlock);
      // The room's floor: down at once, up slowly (so speech does not raise it).
      _floor = rms < _floor ? rms : _floor + (rms - _floor) * 0.002;
      const bool loud = rms > std::max(0.006, _floor * 3.0);
      _t += static_cast<double>(kBlock) / kEngineRate;
      if (!_in) {
        _pre.insert(_pre.end(), b.begin(), b.end());
        const std::size_t keep = static_cast<std::size_t>(kPreS * kEngineRate);
        if (_pre.size() > keep)
          _pre.erase(_pre.begin(), _pre.begin() + static_cast<std::ptrdiff_t>(_pre.size() - keep));
        if (loud) {
          _in = true;
          _utt.assign(_pre.begin(), _pre.end());
          _start = _t - static_cast<double>(_utt.size()) / kEngineRate;
          _last_loud = _t;
          _last_partial = _t;
          _pre.clear();
          ++_serial;
        }
        continue;
      }
      _utt.insert(_utt.end(), b.begin(), b.end());
      if (loud)
        _last_loud = _t;
      const double len = static_cast<double>(_utt.size()) / kEngineRate;
      if (_t - _last_loud >= kQuietEndS || len >= kMaxS) {
        send(true);
      } else if (_t - _last_partial >= kPartialEveryS && len >= kMinPartialS &&
                 _st->jobs.load() == 0) {
        _last_partial = _t;
        send(false);
      }
    }
    if (finished && _in)
      send(true);
  }

  // Send the utterance so far: a partial, or (FINAL) the whole of it, which ends it.
  void send(bool final) {
    auto audio = std::make_shared<pcm>();
    audio->rate = kEngineRate;
    audio->samples.assign(_utt.begin(), _utt.end());
    const std::uint64_t serial = _serial;
    const double at = _start;
    if (final) {
      _in = false;
      _utt.clear();
      _st->closed.store(serial);
    }
    ++_st->jobs;
    engine *e = _eng.get();
    std::shared_ptr<live_state> st = _st;
    e->post([e, st, audio, serial, at, final, m = _m, language = _language, extra = _extra] {
      struct counted {
        std::atomic<int> &n;
        ~counted() { --n; }
      } guard{st->jobs};
      if (st->cancel.load())
        return;
      // A partial of an utterance that has since ended is not worth the engine's time.
      if (!final && st->closed.load() >= serial)
        return;
      const auto cancelled = [st, e] { return st->cancel.load() || e->closing(); };
      heard h;
      std::string why;
      if (!whisper_inference(*e, m, *audio, language, extra, at, cancelled, h, why)) {
        if (!st->cancel.load())
          st->post(error_event(why));
        return;
      }
      if (!h.language.empty()) {
        std::lock_guard<std::mutex> lk(st->language_mu);
        st->language = h.language;
      }
      if (h.text.empty())
        return;
      // A partial is shown even when its utterance ended while it was heard (a slow engine): the
      // engine's thread takes one request at a time, in order, so it still comes before the
      // utterance's final, which replaces it.
      event ev;
      if (final) {
        ev.kind = event::type::final;
        ev.segments = h.segments;
      } else {
        ev.kind = event::type::partial;
      }
      ev.text = h.text;
      st->post(std::move(ev));
    });
  }

  std::shared_ptr<engine> _eng;
  asr_model _m;
  std::string _language;
  std::vector<form_part> _extra;
  std::shared_ptr<live_state> _st;
  std::unique_ptr<resampler> _rs;
  std::mutex _mu; // _pending: fed from the mic's side, heard on the scheduler's
  std::deque<float> _pending;
  std::atomic<bool> _finished{false};
  bool _over = false;
  // The scheduler thread's:
  std::vector<float> _pre, _utt;
  bool _in = false;
  double _t = 0.0, _start = 0.0, _last_loud = 0.0, _last_partial = 0.0, _floor = 0.01;
  std::uint64_t _serial = 0;
};

// ---- audio.cpp ----

// The audiocpp_server program: a config naming every model found, loaded at its first request.
engine_spec tts_spec(const installed &in, const fs::path &log_dir) {
  engine_spec s;
  s.name = "audiocpp_server";
  s.exe = in.tts_exe;
  s.dll_dirs = in.tts_dll_dirs;
  s.start_s = 60.0;
  const std::string backend = in.tts_cuda ? "cuda" : "cpu";
  const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
  const unsigned threads = std::clamp(hw / 2, 1u, 8u);
  std::vector<tts_model> models = in.tts;
  s.args = [backend, threads, models, log_dir](int port, const std::string &,
                                               std::vector<std::string> &args, std::string &why) {
    std::string cfg = "{\"host\":\"127.0.0.1\",\"port\":" + std::to_string(port) +
                      ",\"backend\":" + json_quote(backend) +
                      ",\"threads\":" + std::to_string(threads) +
                      ",\"ui\":false,\"lazy_load\":true,\"max_loaded_models\":1,"
                      "\"idle_unload_ms\":600000,\"models\":[";
    for (std::size_t k = 0; k < models.size(); ++k) {
      const tts_model &m = models[k];
      cfg += (k ? "," : "") + std::string("{\"id\":") + json_quote(m.id) +
             ",\"family\":" + json_quote(m.family) +
             ",\"path\":" + json_quote(m.file.generic_string()) +
             ",\"task\":\"tts\",\"mode\":\"offline\"";
      if (!m.default_voice.empty())
        cfg += ",\"default_voice_preset\":{\"voice_id\":" + json_quote(m.default_voice) + "}";
      cfg += "}";
    }
    cfg += "]}";
    std::error_code ec;
    fs::create_directories(log_dir, ec);
    const fs::path file = log_dir / "audiocpp_server.json";
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    f << cfg;
    f.close();
    if (!f) {
      why = "could not write " + file.string();
      return false;
    }
    args = {"--config", file.string(), "--no-ui", "--backend",         backend,
            "--host",   "127.0.0.1",   "--port",  std::to_string(port)};
    return true;
  };
  return s;
}

// The language to send with a piece, and the voice, for model M.
void tts_voice(const tts_model &m, const say_request &r, std::string &voice,
               std::string &language) {
  voice = r.voice;
  language.clear();
  if (is_kokoro(m.family)) {
    if (voice.empty() && !r.language.empty()) // the first voice of that language
      for (const std::string &v : m.voices)
        if (kokoro_language(v).rfind(lower(r.language), 0) == 0) {
          voice = v;
          break;
        }
    if (voice.empty())
      voice = m.default_voice;
    language = kokoro_language(voice); // the voice says it; another is refused
    return;
  }
  if (voice.empty())
    voice = m.default_voice;
  if (m.family == "supertonic") {
    const std::string want = lower(r.language.substr(0, r.language.find('-')));
    language = std::find(m.languages.begin(), m.languages.end(), want) != m.languages.end()
                   ? want
                   : std::string("en");
  }
}

std::unique_ptr<session> tts_say(const std::shared_ptr<engine> &eng, const tts_model &m,
                                 say_request r) {
  std::string voice, language;
  tts_voice(m, r, voice, language);
  if (!voice.empty() && !m.voices.empty() &&
      std::find(m.voices.begin(), m.voices.end(), voice) == m.voices.end())
    throw std::invalid_argument(m.id + " has no voice '" + voice + "'");
  std::string body = "{\"model\":" + json_quote(m.id) + ",\"input\":" + json_quote(r.text) +
                     ",\"response_format\":\"wav\"";
  if (!voice.empty())
    body += ",\"voice\":" + json_quote(voice);
  if (!language.empty())
    body += ",\"language\":" + json_quote(language);
  if (r.speed > 0 && std::abs(r.speed - 1.0) > 1e-6)
    body += ",\"speed\":" + json_number(r.speed);
  if (!r.options.is_nil()) {
    if (!std::get_if<se::dict_ptr>(&r.options.v))
      throw std::invalid_argument(m.id + ": options is a dict");
    body += ",\"options\":" + value_json(r.options);
  }
  body += "}";
  auto st = std::make_shared<job_state>();
  engine *e = eng.get();
  e->post([e, st, body = std::move(body), id = m.id] {
    if (st->cancel.load())
      return st->end();
    const auto cancelled = [st, e] { return st->cancel.load() || e->closing(); };
    std::string why;
    const std::string url = e->ready(std::string(), cancelled, why);
    if (url.empty()) {
      if (!st->cancel.load())
        st->post(error_event(why));
      return st->end();
    }
    http_options o;
    o.connect_ms = 2000;
    o.cancelled = cancelled;
    const http_reply rep = http_post(url + "/v1/audio/speech", body, "application/json", o);
    if (rep.cancelled || st->cancel.load())
      return st->end();
    if (!rep.ok()) {
      std::string msg = rep.error;
      if (msg.empty()) {
        msg = e->name() + " answered " + std::to_string(rep.status);
        if (const std::optional<jl::Value> doc = jl::parse(rep.body); doc && doc->is_object())
          if (const jl::Value *err = doc->get("error"))
            if (const std::optional<std::string> said = err->string_at("message"))
              msg = id + ": " + *said;
      }
      st->post(error_event(msg));
      return st->end();
    }
    pcm audio;
    std::string wav_why;
    if (!read_wav(rep.body, audio, &wav_why)) {
      st->post(error_event(e->name() + " sent audio that is not WAV (" + wav_why + ")"));
      return st->end();
    }
    event a;
    a.kind = event::type::audio;
    a.rate = audio.rate;
    a.audio = std::move(audio.samples);
    st->post(std::move(a));
    st->progress.store(1.0);
    st->post(done_event(std::string()));
    st->end();
  });
  return std::make_unique<engine_session>(eng, st);
}

// ---- the provider ----

fs::path default_log_dir() {
  std::error_code ec;
  fs::path t = fs::temp_directory_path(ec);
  if (ec)
    t = fs::current_path(ec);
  return t / "cvc-speech";
}

class native_provider : public provider {
public:
  native_provider(installed in, const native_options &o)
      : _in(std::move(in)), _log_dir(o.log_dir.empty() ? default_log_dir() : fs::path(o.log_dir)) {
    if (!_in.asr.empty() && (!_in.whisper_exe.empty() || !o.asr_url.empty()))
      _asr = std::make_shared<engine>(whisper_spec(_in), _log_dir, o.idle_s, o.asr_url);
    if (!_in.tts.empty() && (!_in.tts_exe.empty() || !o.tts_url.empty()))
      _tts = std::make_shared<engine>(tts_spec(_in, _log_dir), _log_dir, o.idle_s, o.tts_url);
  }

  bool usable() const { return _asr || _tts; }

  std::string name() const override { return "native"; }
  std::string where() const override { return "this device"; }
  bool local() const override { return true; }

  std::vector<model_info> models(const std::string &task) override {
    std::vector<model_info> out;
    if (_asr && (task.empty() || task == "asr"))
      for (const asr_model &a : _in.asr) {
        model_info m;
        m.id = a.id;
        m.task = "asr";
        m.family = "whisper";
        m.tier = whisper_tier(a.id);
        m.licence = "MIT";
        m.bytes = a.bytes;
        if (a.english_only)
          m.languages = {"en"};
        m.streams = true; // partials as it hears (the utterance sent again as it grows)
        m.params = whisper_params();
        out.push_back(std::move(m));
      }
    if (_tts && (task.empty() || task == "tts"))
      for (const tts_model &t : _in.tts) {
        model_info m;
        m.id = t.id;
        m.task = "tts";
        m.family = t.family;
        m.tier = t.tier;
        m.licence = t.licence;
        m.bytes = t.bytes;
        m.languages = t.languages;
        m.voices = t.voices;
        m.streams = false;
        out.push_back(std::move(m));
      }
    return out;
  }

  std::vector<voice_info> voices(const std::string &model) override {
    std::vector<voice_info> out;
    const tts_model *t = find_tts(model);
    if (!t)
      return out;
    for (const std::string &v : t->voices) {
      voice_info i;
      i.id = v;
      if (is_kokoro(t->family) && v.size() > 3) {
        std::string first = v.substr(3);
        first[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(first[0])));
        i.name = first + " (" + kokoro_language_name(v[0]) + ", " +
                 (v[1] == 'f' ? "female" : "male") + ")";
        i.language = kokoro_language(v);
      } else {
        i.name = v;
        i.language = t->languages.size() == 1 ? t->languages[0] : std::string();
      }
      out.push_back(std::move(i));
    }
    return out;
  }

  se::value_t caps() override {
    std::vector<se::value_t> roots;
    for (const fs::path &r : _in.roots)
      roots.push_back(se::value_t(r.string()));
    return se::make_dict(
        {{"engine", se::value_t("native")},
         {"asr", se::value_t(_asr != nullptr)},
         {"tts", se::value_t(_tts != nullptr)},
         {"live", se::value_t(_asr != nullptr)},
         {"asr-engine", se::value_t(_asr ? std::string("whisper.cpp") : std::string())},
         {"tts-engine", se::value_t(_tts ? std::string("audio.cpp") : std::string())},
         {"asr-gpu", se::value_t(_asr && _in.whisper_cuda)},
         {"tts-gpu", se::value_t(_tts && _in.tts_cuda)},
         {"prefixes", se::make_list(std::move(roots))},
         {"logs", se::value_t(_log_dir.string())}});
  }

  std::unique_ptr<session> transcribe(transcribe_request r) override {
    const asr_model *m = find_asr(r.model);
    if (!m)
      throw std::invalid_argument("the native provider has no transcription model " + r.model);
    if (r.audio.rate != kEngineRate) {
      r.audio.samples = resample(r.audio.samples, r.audio.rate, kEngineRate);
      r.audio.rate = kEngineRate;
    }
    return whisper_batch(_asr, *m, std::move(r), _in.whisper_cuda);
  }

  std::unique_ptr<live_session> listen(listen_request r) override {
    const asr_model *m = find_asr(r.model);
    if (!m)
      throw std::invalid_argument("the native provider has no transcription model " + r.model);
    std::vector<form_part> extra = whisper_options(r.model, r.options);
    return std::make_unique<whisper_live>(_asr, *m, std::move(r), std::move(extra));
  }

  std::unique_ptr<session> speak(say_request r) override {
    const tts_model *m = find_tts(r.model);
    if (!m)
      throw std::invalid_argument("the native provider has no speech model " + r.model);
    return tts_say(_tts, *m, std::move(r));
  }

private:
  const asr_model *find_asr(const std::string &id) const {
    if (!_asr)
      return nullptr;
    for (const asr_model &m : _in.asr)
      if (m.id == id)
        return &m;
    return nullptr;
  }
  const tts_model *find_tts(const std::string &id) const {
    if (!_tts)
      return nullptr;
    for (const tts_model &m : _in.tts)
      if (m.id == id)
        return &m;
    return nullptr;
  }

  installed _in;
  fs::path _log_dir;
  std::shared_ptr<engine> _asr, _tts;
};

} // namespace

std::shared_ptr<provider> make_native_provider(const native_options &o) {
  auto p = std::make_shared<native_provider>(find_installed(o), o);
  if (!p->usable())
    return nullptr;
  return p;
}

} // namespace speech
} // namespace ariadne
} // namespace cvc

#else // no engines in this build (a browser, WASI, or no HTTP client)

namespace cvc {
namespace ariadne {
namespace speech {
std::shared_ptr<provider> make_native_provider(const native_options &) { return nullptr; }
} // namespace speech
} // namespace ariadne
} // namespace cvc

#endif

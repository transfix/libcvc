/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_ARIADNE_SPEECH_SPEECH_H__
#define __CVC_ARIADNE_SPEECH_SPEECH_H__

// Ariadne speech: transcription and text-to-speech for documents, wherever they run
// (docs/roadmap/ARIADNE_SPEECH.md; this is its phase SP0, the contract and the surface).
//
// A speech_service (one per app) holds providers. A provider does the work in one place: an engine
// on this device (native, SP1), in the page (browser, SP4), on the room's server (SP2), or the fake
// provider here, for tests. Each request is given to one provider, chosen by choose(): the policy
// first (where audio may go), then the model asked for, then local first. Every provider speaks
// the same requests and events (the subset of audio.cpp's server API in ARIADNE_SPEECH.md §2), so
// what is above them never knows where the work ran, except from the choice it is told.
//
// The documents' forms (register_speech_intrinsics, speech_intrinsics.cpp):
//
//   (speech.transcribe SOURCE [PARAMS])   a recording to text, a native job: also -async and
//                                         -start ... TARGET (cvc/core/job_intrinsics.h). SOURCE is
//                                         (dict "file" HANDLE), (dict "uri" URI) or
//                                         (dict "bytes" B ["type" MIME]); a WAV recording here
//                                         (other formats are decoded by the host's decoder, SP1).
//                                         Returns {text segments language duration model provider
//                                         where why}.
//   (speech-listen SOURCE TARGET [PARAMS]) live audio to text: SOURCE is (dict "stream" TOKEN), an
//                                         f32 audio stream (the conference's mic_token); the text
//                                         lands under TARGET as it is heard (partial, final,
//                                         segments, heard, provider), with the job keys (busy,
//                                         status, pid). Returns the task's pid.
//   (speech-stop TARGET)                  stops TARGET's listening, its last words kept.
//   (speech.say TEXT [PARAMS])            text to speech, a native job (-async, -start): PARAMS'
//                                         `to` is "local" (this member's speakers, the default),
//                                         "clip" (kept: result.uri, a speech:// URI) or
//                                         (dict "stream" TOKEN) (an f32 stream the document
//                                         opened).
//   (speech.text-of FILE [PARAMS])        a picked or dropped file's text, for the prompt: plain
//                                         text and Markdown here (documents, SP11). A native job.
//   (speech.models [TASK])                what can run here: a list of model dicts.
//   (speech.voices MODEL)                 a TTS model's voices.
//   (speech.caps)                         what this host can do: a dict, also at speech.caps.*.
//   (speech.prefs), (speech.prefs-set D)  the user's choices (models, voice, placement, uploads),
//                                         kept in the host's settings store.
//   (speech.forget URI)                   lets a clip go.
//
// Threads. The service and its providers are thread-safe; a session is used by one job at a time.
// The forms run their jobs cooperatively (on the scheduler thread, a slice a frame), so a session's
// pump must not block: it does a bounded piece of work, or looks for what its engine has sent.

#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/types.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cvc {
class app;
namespace state_exec {
struct environment;
struct intrinsics_context;
} // namespace state_exec
namespace ariadne {
class SettingsStore;
namespace speech {

// ---- audio ----

// The rate the engines take recordings and live audio at.
constexpr int kEngineRate = 16000;

// Mono float samples at a rate.
struct pcm {
  int rate = 0;
  std::vector<float> samples;
  double seconds() const { return rate > 0 ? static_cast<double>(samples.size()) / rate : 0.0; }
};

// FRAMES frames of interleaved CHANNELS-channel samples, averaged to one channel.
std::vector<float> to_mono(const float *interleaved, std::size_t frames, int channels);

// A rate converter for one stream of mono samples, its phase kept between pushes so a stream cut
// into chunks converts as if it were whole. Down: each output sample averages the input it spans
// (a box filter, enough for speech into an engine); up: linear interpolation.
class resampler {
public:
  resampler(int from_rate, int to_rate);
  // Append the converted samples of IN to OUT.
  void push(const float *in, std::size_t n, std::vector<float> &out);
  int from_rate() const { return _from; }
  int to_rate() const { return _to; }

private:
  int _from, _to;
  double _pos = 0.0;  // where the next output sample falls, in input samples from _prev
  float _prev = 0.0f; // the last input sample (up)
  bool _primed = false;
  double _acc = 0.0, _acc_n = 0.0; // a partial output sample's sum and weight (down)
};
std::vector<float> resample(const std::vector<float> &mono, int from_rate, int to_rate);

// A WAV file of AUDIO: RIFF, 16-bit PCM, one channel.
std::string wav_bytes(const pcm &audio);
// A WAV file's sound, as one channel (channels averaged): PCM of 8, 16, 24 or 32 bits, or 32-bit
// float. False, with why, for anything else.
bool read_wav(std::string_view bytes, pcm &out, std::string *why = nullptr);
// Whether BYTES start as a WAV file does.
bool looks_like_wav(std::string_view bytes);

// A recording in another format (MP3, Ogg, FLAC, M4A, or a video's sound), decoded a piece at a
// time so a long one doesn't hold the scheduler thread. The host's decoder makes these: cvcMedia's,
// with FFmpeg (cvc/media/speech_decoder.h), which ari and arigl register.
class audio_decoder {
public:
  virtual ~audio_decoder() = default;
  // Decode on: mono samples at rate() are appended to OUT. False once all of it was given.
  virtual bool step(std::vector<float> &out) = 0;
  virtual int rate() const = 0;
  virtual double duration() const { return 0.0; } // seconds; 0 when the file does not say
};
// Opens BYTES (a whole file): a decoder, or null with WHY in a few words ("no sound in it").
using audio_decoder_factory =
    std::function<std::unique_ptr<audio_decoder>(std::string bytes, std::string &why)>;

// ---- text ----

// The types speech.text-of reads in this phase, by MIME type or file name: "text/plain" or
// "text/markdown"; "" for one it doesn't.
std::string text_type_of(const std::string &mime, const std::string &name);
// BYTES as text: UTF-8 (its BOM dropped), or UTF-16 by its BOM, line ends made "\n". False, with
// why, for bytes that are not text (invalid UTF-8, a NUL).
bool plain_text(std::string_view bytes, std::string &out, std::string *why = nullptr);
// TEXT in pieces to speak in order: sentences and lines, blank ones dropped, each at most
// MAX_CHARS (a longer one is cut at a space). A sentence ends at . ! or ?, with the quotes and
// brackets that close it, before a space and a word that does not start in lower case (so
// "Why?" she asked, and e.g. this, stay whole).
std::vector<std::string> split_for_speech(const std::string &text, std::size_t max_chars = 400);

// ---- models and voices ----

struct model_info {
  std::string id;
  std::string task;     // "asr" (speech to text) or "tts" (text to speech)
  std::string family;   // the engine's name for its kind ("kokoro", "qwen3-asr", "fake")
  std::string provider; // the provider's name; set by the service
  std::string where;    // "this device", "this browser", "the server"; set by the service
  std::string tier;     // "small", "medium", "large"
  std::string licence;  // an SPDX expression, or the model's own licence's name
  std::uint64_t bytes = 0;
  std::vector<std::string> languages; // empty: any
  std::vector<std::string> voices;    // a TTS model's built-in voices
  bool streams = false;               // gives partial text as it hears (asr), or audio as it goes
  bool installed = true;              // here now, not to be fetched first
  cvc::state_exec::value_t params;    // its own options: a list of {name type default ...}, or nil
  cvc::state_exec::value_t to_value() const;
};

struct voice_info {
  std::string id;
  std::string name;
  std::string language; // "" when any
  cvc::state_exec::value_t to_value() const;
};

// ---- requests and what comes back ----

struct transcribe_request {
  std::string model;                // its id, as models() gives it
  std::string language;             // "" = the engine detects it
  pcm audio;                        // kEngineRate, one channel
  cvc::state_exec::value_t options; // the model's own: a dict, or nil
};

struct listen_request {
  std::string model;
  std::string language;
  int rate = kEngineRate; // what feed() is given
  cvc::state_exec::value_t options;
};

struct say_request {
  std::string model;
  std::string voice;    // "" = the model's first
  std::string language; // "" = the voice's
  double speed = 1.0;
  std::string text; // one piece (split_for_speech's)
  cvc::state_exec::value_t options;
};

struct segment {
  double start = 0.0, end = 0.0; // seconds from the audio's start
  std::string text;
  cvc::state_exec::value_t to_value() const;
};

// One thing a session reports.
struct event {
  enum class type {
    partial, // text: the utterance heard so far (live; replaces the last partial)
    final,   // text: a finished utterance, segments its times
    audio,   // audio: synthesized samples, mono at rate
    done,    // the request is over; language: what was heard, if the engine says
    error    // the request failed; text: why
  };
  type kind = type::done;
  std::string text;
  std::vector<segment> segments;
  std::string language;
  std::vector<float> audio;
  int rate = 0;
};

// One request in flight.
class session {
public:
  virtual ~session() = default;
  // Advance by about BUDGET units without blocking (a provider's own unit: the fake's is 20 ms of
  // audio, or 20 ms of speech), and append what happened to OUT. True once it is over: its last
  // event was done or error.
  virtual bool pump(std::size_t budget, std::vector<event> &out) = 0;
  // 0..1 of the work, where the provider knows it.
  virtual double progress() const { return 0.0; }
  // Thread-safe: stop; the next pump ends it with nothing more.
  virtual void cancel() = 0;
};

// A live transcription: audio is fed as it arrives.
class live_session : public session {
public:
  // Mono samples at the request's rate.
  virtual void feed(const float *samples, std::size_t n) = 0;
  // No more audio: what is pending becomes final, then done.
  virtual void finish() = 0;
};

class provider {
public:
  virtual ~provider() = default;
  virtual std::string name() const = 0;  // "native", "browser", "server", "fake"
  virtual std::string where() const = 0; // "this device", "this browser", "the server"
  virtual bool local() const = 0;        // the audio stays on this device
  // Its models for TASK ("asr", "tts"; "" for all).
  virtual std::vector<model_info> models(const std::string &task) = 0;
  virtual std::vector<voice_info> voices(const std::string &model) = 0;
  // What it can do here, as a dict of plain values (mirrored at speech.caps.<name>.*).
  virtual cvc::state_exec::value_t caps() = 0;
  // A request's session; throws std::invalid_argument for one it can't take (a bad option).
  virtual std::unique_ptr<session> transcribe(transcribe_request r) = 0;
  virtual std::unique_ptr<live_session> listen(listen_request r) = 0;
  virtual std::unique_ptr<session> speak(say_request r) = 0;
};

// The fake provider: deterministic, needing no engine, for tests and for components' tests in CI
// (CVC_SPEECH_FAKE=1 in the environment adds it in register_speech_intrinsics). Its models are
// fake-asr and fake-tts (voices "high" and "low").
//   - fake-asr hears sounds, not words: each stretch of sound (20 ms blocks louder than -40 dBFS,
//     ended by 200 ms of quiet) is one utterance, "sound 1", "sound 2", ... with its times; while
//     one is heard live its partial is "sound N...".
//   - fake-tts speaks a tone for each piece: 60 ms a character at speed 1, then 200 ms of quiet, at
//     24 kHz; voice "high" at 440 Hz, "low" at 220 Hz. So fake-asr hears one sound per piece.
//   - The option "fail" (a string) makes a request fail with it, at its first pump.
std::shared_ptr<provider> make_fake_provider();

// The native provider (SP1): speech on this device with the engines cvcpkg installs, each run as a
// program of its own on loopback (native_provider.cpp).
//   - speech to text: whisper.cpp's whisper-server (the whisper-cpp or whisper-cpp-cuda package)
//     with the whisper-cpp-model-* packages; text to speech: audio.cpp's audiocpp_server
//     (audio-cpp or audio-cpp-cuda) with the audio-cpp-model-* packages that need no reference
//     voice. A model's id is its package's name without that prefix ("large-v3-turbo-q5-0",
//     "kokoro-82m-q8-0").
//   - It looks in the prefixes ROOTS names, or else on CVC_SPEECH_PREFIX (a path list, ';' on
//     Windows and ':' elsewhere) and then the host's own prefix.
//   - An engine starts at its first request, stops after IDLE_S unused, and dies with the host. Its
//     output goes to LOG_DIR (default: <temp>/cvc-speech).
//   - Live listening sends each utterance (found by its level) as it grows and when it ends.
// Null when it found no engine with a model, and in a build that runs none (a browser, WASI, no
// HTTP client). register_speech_intrinsics adds it unless CVC_SPEECH_NATIVE=0.
struct native_options {
  std::vector<std::string> roots;
  std::string log_dir;
  double idle_s = 300.0;
  // Tests: an engine already answering at this base URL ("http://127.0.0.1:PORT") is used and no
  // program is started; its models are still found under the roots.
  std::string asr_url, tts_url;
};
std::shared_ptr<provider> make_native_provider(const native_options &o = {});

// ---- choosing where a request runs ----

// What the policy allows (ARIADNE_SPEECH.md §8): the user's choices and the room's.
struct policy {
  std::string placement = "auto";   // auto | local | server | a provider's name
  std::string server_audio = "ask"; // allow | ask | deny: the user's word on uploading audio
  bool room_server = false;         // the room offers the server provider (speech.room.server)
  bool call_room = false;           // an end-to-end encrypted call: audio stays on the device
};

struct choice {
  std::shared_ptr<provider> chosen;
  model_info model;
  std::string why; // why this one, or why none
  bool ok() const { return chosen != nullptr; }
};

// A provider and model for TASK ("asr", "tts"). MODEL "" or "auto" takes the first model any
// allowed provider has, local first; an id takes the provider that has it, or none (an explicit
// model is never swapped for another). AUDIO: the request sends the user's audio (asr), which the
// policy keeps off the server unless allowed.
choice choose(const std::vector<std::shared_ptr<provider>> &providers, const std::string &task,
              const std::string &model, bool audio, const policy &p);

// ---- the user's choices ----

// What speech.prefs holds. Each is "" until chosen.
struct prefs {
  std::string asr_model, tts_model, voice, language;
  std::string placement;    // "" = auto
  std::string server_audio; // "" = ask
  cvc::state_exec::value_t to_value() const;
  bool operator==(const prefs &) const = default;
};
// The keys prefs has, in order.
std::vector<std::string> prefs_keys();

// ---- the service ----

// A clip a say kept: its audio, under a speech: URI.
constexpr std::size_t kClipsMax = 64;                     // clips an app keeps at once
constexpr std::size_t kClipBytesMax = 256u * 1024 * 1024; // their samples, in bytes, at most

class speech_service {
public:
  static constexpr const char *app_slot = "cvc.ariadne.speech";
  // The app's (made on first use, gone with the app).
  static speech_service &for_app(cvc::app &app);

  // Providers, in order of preference (local ones first by convention). Adding one with a name
  // already held replaces it in its place.
  void add_provider(std::shared_ptr<provider> p);
  bool remove_provider(const std::string &name);
  std::vector<std::shared_ptr<provider>> providers() const;
  std::shared_ptr<provider> find_provider(const std::string &name) const;
  // Every provider's models for TASK, each with its provider and where.
  std::vector<model_info> models(const std::string &task) const;

  // The host's decoder for recordings that are not WAV (null: WAV only).
  void set_decoder(audio_decoder_factory f);
  audio_decoder_factory decoder() const;

  // Keep AUDIO as a clip: its URI, "speech://clip/<n>"; "" when the clips are full (kClipsMax, or
  // kClipBytesMax of samples), with why.
  std::string keep_clip(pcm audio, std::string *why = nullptr);
  std::optional<pcm> clip(const std::string &uri) const;
  bool forget_clip(const std::string &uri);
  std::size_t clips() const;

  // The user's choices, read from the store once one is set ("speech", in the host's settings
  // store, the one AppRuntime::set_settings_store gives), and written back on each set.
  void set_prefs_store(std::shared_ptr<SettingsStore> store);
  prefs get_prefs() const;
  // Set the prefs; false (nothing changed), with why, for a value that isn't allowed.
  bool set_prefs(const prefs &p, std::string *why = nullptr);

  // A mixer key for a say's local playback, and those that ended, to be let go of once they have
  // played out (two seconds after).
  std::string next_voice_key();
  void voice_ended(const std::string &key, double now_s);
  std::vector<std::string> take_played_voices(double now_s);

  // Live listening, by target path (absolute): the task's pid, and a stop asked for.
  void listening(const std::string &target, int pid);
  void not_listening(const std::string &target, int pid);
  int listener(const std::string &target) const; // -1 for none
  void ask_stop(const std::string &target);
  bool stop_asked(const std::string &target) const;

  speech_service() = default;
  speech_service(const speech_service &) = delete;
  speech_service &operator=(const speech_service &) = delete;

private:
  mutable std::mutex _mu;
  std::vector<std::shared_ptr<provider>> _providers;
  audio_decoder_factory _decoder;
  std::map<std::string, pcm> _clips;
  std::size_t _clip_bytes = 0;
  std::uint64_t _next_clip = 1;
  std::shared_ptr<SettingsStore> _store;
  prefs _prefs;
  std::uint64_t _next_voice = 1;
  std::vector<std::pair<std::string, double>> _ended_voices;
  std::map<std::string, int> _listening;
  std::map<std::string, bool> _stops;
};

// The forms above, for APP's documents, and the speech:// scheme (a clip as a WAV file).
// Idempotent. With CVC_SPEECH_FAKE=1 in the environment, the fake provider is added too.
void register_speech_intrinsics(cvc::app &app);
// The forms alone, bound into ENV for a program whose context is ICTX (its root is the calling
// document's: where speech.caps, speech.models, the choice and a listener's keys are written), as
// register_speech_intrinsics's provider binds them. For tests and hosts with their own lanes.
void bind_speech_intrinsics(cvc::app &app, const std::shared_ptr<cvc::state_exec::environment> &env,
                            cvc::state_exec::intrinsics_context &ictx);

} // namespace speech
} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_SPEECH_SPEECH_H__

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The documents' speech forms (speech.h, register_speech_intrinsics): the jobs that transcribe a
// recording, speak text and read a file's text, live listening on a document stream, and the
// lists, capabilities and choices the components' pickers show.
//
// Every job runs cooperatively (on the scheduler thread, a slice a frame): a picked file in a
// browser answers its reads there, a document stream is published to and closed there, and the
// mixer is fed there, so none of them is touched from a worker. A session's pump never blocks.

#include <algorithm>
#include <atomic>
#include <boost/any.hpp>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cvc/ariadne/ariadne.h>               // register_action_intrinsics
#include <cvc/ariadne/conference/room_media.h> // media_output
#include <cvc/ariadne/files.h>                 // picked_files
#include <cvc/ariadne/speech/speech.h>
#include <cvc/ariadne/stream/frame.h>
#include <cvc/ariadne/stream/stream_channel.h>
#include <cvc/ariadne/stream/stream_registry.h>
#include <cvc/ariadne/uri.h>
#include <cvc/core/app.h>
#include <cvc/core/job_intrinsics.h>
#include <cvc/core/job_keys.h>
#include <cvc/core/result_job.h>
#include <cvc/core/sliced_task.h>
#include <cvc/media/voice_mixer.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/scheduler_base.h>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace se = cvc::state_exec;
namespace sx = cvc::ariadne::stream;

namespace cvc {
namespace ariadne {
namespace speech {

namespace {

constexpr double kLeadS = 0.12;   // how far past now speech is fed (the mixer's, as a tone's)
constexpr double kMaxFeedS = 0.5; // the most one step feeds (a step after a stall restarts)
constexpr std::size_t kReadChunk = 1u << 20;          // a file is read a MiB at a time
constexpr std::uint64_t kRecordingMax = 512ull << 20; // the largest recording read
constexpr std::uint64_t kTextDefault = 8ull << 20;    // text-of reads this much by default
constexpr std::uint64_t kTextMax = 64ull << 20;       // ... and at most
constexpr std::size_t kSayTextMax = 4u << 20;         // the longest text spoken at once

double steady_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

[[noreturn]] void bad(const std::string &message) { throw std::invalid_argument(message); }

// "8 MiB", or "4 bytes" for less than a MiB.
std::string size_text(std::uint64_t bytes) {
  if (bytes >= (1u << 20) && bytes % (1u << 20) == 0)
    return std::to_string(bytes >> 20) + " MiB";
  return std::to_string(bytes) + (bytes == 1 ? " byte" : " bytes");
}

std::string kind_of(const se::value_t &v) {
  if (v.is_nil())
    return "nil";
  if (std::holds_alternative<std::string>(v.v))
    return "a string";
  if (std::holds_alternative<se::bytes_value>(v.v))
    return "bytes";
  if (std::holds_alternative<se::dict_ptr>(v.v))
    return "a dict";
  if (std::holds_alternative<se::list_ptr>(v.v))
    return "a list";
  if (std::holds_alternative<std::int64_t>(v.v) || std::holds_alternative<double>(v.v))
    return "a number";
  return "a " + se::to_string(v);
}

// A form's PARAMS: nil, or a dict of the keys ALLOWED (any other key is a ValueError naming them).
std::vector<std::pair<std::string, se::value_t>>
params_of(const std::string &form, const se::value_t &params,
          const std::vector<std::string> &allowed) {
  if (params.is_nil())
    return {};
  const se::dict_ptr *d = std::get_if<se::dict_ptr>(&params.v);
  if (!d || !*d)
    bad(form + ": PARAMS is a dict, not " + kind_of(params));
  for (const auto &kv : **d)
    if (std::find(allowed.begin(), allowed.end(), kv.first) == allowed.end()) {
      std::string valid;
      for (const std::string &a : allowed)
        valid += (valid.empty() ? "" : ", ") + a;
      bad(form + ": unknown parameter '" + kv.first + "'; valid: " + valid);
    }
  return **d;
}

const se::value_t *param(const std::vector<std::pair<std::string, se::value_t>> &ps,
                         const std::string &key) {
  for (const auto &kv : ps)
    if (kv.first == key)
      return &kv.second;
  return nullptr;
}

std::string string_param(const std::string &form,
                         const std::vector<std::pair<std::string, se::value_t>> &ps,
                         const std::string &key) {
  const se::value_t *v = param(ps, key);
  if (!v || v->is_nil())
    return std::string();
  const std::string *s = std::get_if<std::string>(&v->v);
  if (!s)
    bad(form + ": " + key + " is a string, not " + kind_of(*v));
  return *s;
}

double number_param(const std::string &form,
                    const std::vector<std::pair<std::string, se::value_t>> &ps,
                    const std::string &key, double fallback, double lo, double hi) {
  const se::value_t *v = param(ps, key);
  if (!v || v->is_nil())
    return fallback;
  double x = 0.0;
  if (const std::int64_t *i = std::get_if<std::int64_t>(&v->v))
    x = static_cast<double>(*i);
  else if (const double *d = std::get_if<double>(&v->v))
    x = *d;
  else
    bad(form + ": " + key + " is a number, not " + kind_of(*v));
  if (!(x >= lo && x <= hi))
    bad(form + ": " + key + " is from " + se::format_number_shortest(lo) + " to " +
        se::format_number_shortest(hi) + ", not " + se::format_number_shortest(x));
  return x;
}

se::value_t options_param(const std::string &form,
                          const std::vector<std::pair<std::string, se::value_t>> &ps) {
  const se::value_t *v = param(ps, "options");
  if (!v || v->is_nil())
    return se::nil_value();
  if (!std::holds_alternative<se::dict_ptr>(v->v))
    bad(form + ": options is a dict, not " + kind_of(*v));
  return *v;
}

// ---- the calling document's tree ----

cvc::state &doc_root(se::intrinsics_context &ictx) { return se::pinned_root(&ictx); }

template <class T> void put(cvc::state &root, const std::string &path, const T &v) {
  try {
    root.childThroughLinks(path).value(v);
  } catch (const std::exception &) {
  }
}
void put(cvc::state &root, const std::string &path, const std::string &v) {
  try {
    root.childThroughLinks(path).value(v);
  } catch (const std::exception &) {
  }
}
void put_data(cvc::state &root, const std::string &path, const se::value_t &v) {
  try {
    root.childThroughLinks(path).data(boost::any(v));
  } catch (const std::exception &) {
  }
}

bool flag_at(cvc::state &root, const std::string &path) {
  cvc::state *n = root.findThroughLinks(path);
  if (!n)
    return false;
  const std::string v = n->value();
  return !v.empty() && v != "0" && v != "false" && v != "no" && v != "off";
}

std::string caller_owner(se::intrinsics_context &ictx) {
  if (ictx.sched) {
    const se::process_ptr &p = ictx.sched->current_process();
    if (p)
      return p->owner;
  }
  return ictx.proc ? ictx.proc->owner : std::string();
}

// ---- choosing ----

// The provider and model for a request of TASK by a document: its params' model and placement,
// else the user's choices, under the policy its room sets. Written to the document's
// speech.provider, speech.where, speech.model and speech.why. A ValueError when none may take it.
choice choose_for(cvc::app &app, se::intrinsics_context &ictx, const std::string &form,
                  const std::string &task, bool audio, const std::string &model_param,
                  const std::string &placement_param) {
  speech_service &svc = speech_service::for_app(app);
  const prefs pr = svc.get_prefs();
  cvc::state &root = doc_root(ictx);
  policy pol;
  pol.placement = !placement_param.empty() ? placement_param
                  : !pr.placement.empty()  ? pr.placement
                                           : std::string("auto");
  pol.server_audio = pr.server_audio.empty() ? std::string("ask") : pr.server_audio;
  pol.room_server = flag_at(root, "speech.room.server");
  pol.call_room = flag_at(root, "speech.room.call");
  const std::string &chosen_pref = task == "tts" ? pr.tts_model : pr.asr_model;
  const std::string model = !model_param.empty() ? model_param : chosen_pref;
  choice c = choose(svc.providers(), task, model, audio, pol);
  if (!c.ok()) {
    put(root, "speech.provider", std::string());
    put(root, "speech.why", c.why);
    bad(form + ": " + c.why +
        (model_param.empty() && !chosen_pref.empty() ? " (your choice in speech.prefs)" : ""));
  }
  put(root, "speech.provider", c.chosen->name());
  put(root, "speech.where", c.chosen->where());
  put(root, "speech.model", c.model.id);
  put(root, "speech.why", c.why);
  return c;
}

se::value_t choice_fields(const choice &c, std::vector<std::pair<std::string, se::value_t>> d) {
  d.emplace_back("model", se::value_t(c.model.id));
  d.emplace_back("provider", se::value_t(c.chosen ? c.chosen->name() : std::string()));
  d.emplace_back("where", se::value_t(c.chosen ? c.chosen->where() : std::string()));
  d.emplace_back("why", se::value_t(c.why));
  return se::make_dict(std::move(d));
}

// ---- sources: a picked file, bytes, a URI ----

// What a recording or a document is read from.
struct input {
  std::shared_ptr<FileSource> file; // read a slice at a time
  std::string bytes;                // or held already
  bool have_bytes = false;
  std::optional<pcm> clip; // a speech:// clip: its samples
  std::string name, type;
};

std::string handle_of(const se::value_t &v) {
  if (const std::string *s = std::get_if<std::string>(&v.v))
    return *s;
  if (const se::value_t *h = se::field(v, "handle"))
    if (const std::string *s = std::get_if<std::string>(&h->v))
      return *s;
  return std::string();
}

input picked(cvc::app &app, const std::string &form, const se::value_t &v) {
  const std::string h = handle_of(v);
  if (h.empty())
    bad(form + ": a file is a handle from file-pick (\"file:N\", or its dict), not " + kind_of(v));
  input in;
  in.file = picked_files(app).find(h);
  if (!in.file)
    bad(form + ": no picked file " + h + " (it was let go of, or never picked here)");
  in.name = in.file->name();
  in.type = in.file->type();
  return in;
}

input bytes_input(const std::string &form, const se::value_t &src) {
  const se::value_t *b = se::field(src, "bytes");
  const se::bytes_value *bv = b ? std::get_if<se::bytes_value>(&b->v) : nullptr;
  if (!bv)
    bad(form + ": \"bytes\" is bytes (an http-request body, (bytes.from-list ...)), not " +
        (b ? kind_of(*b) : std::string("missing")));
  input in;
  in.bytes = bv->data;
  in.have_bytes = true;
  if (const se::value_t *t = se::field(src, "type"))
    if (const std::string *s = std::get_if<std::string>(&t->v))
      in.type = *s;
  if (const se::value_t *n = se::field(src, "name"))
    if (const std::string *s = std::get_if<std::string>(&n->v))
      in.name = *s;
  return in;
}

input uri_input(cvc::app &app, const std::string &form, const std::string &uri) {
  input in;
  in.name = uri;
  const Uri u = parse_uri(uri);
  if (u.scheme == "speech") {
    in.clip = speech_service::for_app(app).clip(uri);
    if (!in.clip)
      bad(form + ": no clip " + uri + " (it was forgotten, or made by another app)");
    return in;
  }
  if (u.scheme == "http" || u.scheme == "https")
    bad(form + ": fetch " + uri +
        " with http-request, and pass its body: (dict \"bytes\" body \"type\" type)");
  const UriResult r = resolve(app, uri);
  if (!r.ok)
    bad(form + ": " + uri + ": " + r.error);
  in.bytes = r.content;
  in.have_bytes = true;
  return in;
}

// SOURCE of a recording: (dict "file" H), (dict "bytes" B ["type" T]), (dict "uri" U), or a
// file-pick entry ({handle ...}).
input recording_source(cvc::app &app, const std::string &form, const se::value_t &src) {
  if (!std::holds_alternative<se::dict_ptr>(src.v))
    bad(form + ": SOURCE is (dict \"file\" H), (dict \"uri\" U) or (dict \"bytes\" B), not " +
        kind_of(src));
  if (se::field(src, "stream"))
    bad(form + ": a stream is live audio: listen to it with (speech-listen SOURCE TARGET)");
  if (const se::value_t *f = se::field(src, "file"))
    return picked(app, form, *f);
  if (se::field(src, "handle"))
    return picked(app, form, src);
  if (se::field(src, "bytes"))
    return bytes_input(form, src);
  if (const se::value_t *u = se::field(src, "uri")) {
    const std::string *s = std::get_if<std::string>(&u->v);
    if (!s)
      bad(form + ": \"uri\" is a string, not " + kind_of(*u));
    return uri_input(app, form, *s);
  }
  bad(form + ": SOURCE names \"file\", \"uri\" or \"bytes\"");
}

// Reads an input's bytes a slice at a time: natively each read answers at once; a browser's
// File answers later, on this thread, from its event loop.
class reader {
public:
  reader(input in, std::uint64_t max, std::string form)
      : _in(std::move(in)), _max(max), _form(std::move(form)) {
    if (_in.file && _in.file->size() > _max)
      throw std::runtime_error(_form + ": " + _in.name + " is larger than " + size_text(_max));
    if (_in.have_bytes && _in.bytes.size() > _max)
      throw std::runtime_error(_form + ": the bytes are more than " + size_text(_max));
  }
  // True once every byte is read (or the input needed no reading).
  bool step() {
    if (!_in.file)
      return true;
    const std::uint64_t size = _in.file->size();
    while (_got.size() < size) {
      if (!_slot) {
        auto slot = std::make_shared<read_slot>();
        _slot = slot;
        _in.file->read(
            _got.size(),
            static_cast<std::size_t>(std::min<std::uint64_t>(kReadChunk, size - _got.size())),
            [slot](std::string bytes, std::string error) {
              slot->bytes = std::move(bytes);
              slot->error = std::move(error);
              slot->done = true;
            });
      }
      if (!_slot->done)
        return false; // a browser's read: its answer comes in a later frame
      if (!_slot->error.empty())
        throw std::runtime_error(_form + ": " + _in.name + ": " + _slot->error);
      if (_slot->bytes.empty())
        break; // shorter than its size said
      _got += _slot->bytes;
      _slot.reset();
      if (!_in.file->reads_async())
        return _got.size() >= size; // a MiB a step
    }
    return true;
  }
  double progress() const {
    if (!_in.file || _in.file->size() == 0)
      return 1.0;
    return static_cast<double>(_got.size()) / static_cast<double>(_in.file->size());
  }
  std::string take() { return _in.file ? std::move(_got) : std::move(_in.bytes); }
  input &in() { return _in; }

private:
  struct read_slot {
    bool done = false;
    std::string bytes, error;
  };
  input _in;
  std::uint64_t _max;
  std::string _form;
  std::string _got;
  std::shared_ptr<read_slot> _slot;
};

// ---- speech.transcribe ----

class transcribe_stepper {
public:
  transcribe_stepper(input in, choice c, transcribe_request req, audio_decoder_factory decoder)
      : _reader(std::move(in), kRecordingMax, "speech.transcribe"), _choice(std::move(c)),
        _req(std::move(req)), _decoder(std::move(decoder)) {}

  bool step(std::size_t budget) {
    if (_phase == kReading) {
      if (!_reader.step())
        return false;
      _phase = kDecoding;
      return false;
    }
    if (_phase == kDecoding) {
      if (!decode(budget))
        return false;
      _sess = _choice.chosen->transcribe(std::move(_req));
      _phase = kTranscribing;
      return false;
    }
    std::vector<event> evs;
    const bool over = _sess->pump(std::max<std::size_t>(1, budget / 64), evs);
    for (event &e : evs) {
      if (e.kind == event::type::error)
        throw std::runtime_error("speech.transcribe: " + e.text);
      if (e.kind == event::type::final) {
        _texts.push_back(e.text);
        for (segment &s : e.segments)
          _segments.push_back(std::move(s));
      } else if (e.kind == event::type::done && !e.language.empty()) {
        _language = e.language;
      }
    }
    if (over && !_cancel.load() && _language.empty())
      _language = _req_language;
    return over;
  }
  double progress() const {
    switch (_phase) {
    case kReading:
      return 0.2 * _reader.progress();
    case kDecoding:
      return 0.2 + (_dec && _dec->duration() > 0
                        ? 0.1 * std::min(1.0, static_cast<double>(_req.audio.samples.size()) /
                                                  kEngineRate / _dec->duration())
                        : 0.0);
    default:
      return 0.2 + 0.8 * (_sess ? _sess->progress() : 0.0);
    }
  }
  const char *phase() const {
    return _phase == kReading ? "reading" : _phase == kDecoding ? "decoding" : "transcribing";
  }
  void cancel() {
    _cancel.store(true);
    if (_sess)
      _sess->cancel();
  }
  se::value_t take() {
    std::string text;
    for (const std::string &t : _texts)
      text += (text.empty() ? "" : " ") + t;
    std::vector<se::value_t> segs;
    for (const segment &s : _segments)
      segs.push_back(s.to_value());
    return choice_fields(_choice, {{"text", se::value_t(text)},
                                   {"segments", se::make_list(std::move(segs))},
                                   {"language", se::value_t(_language)},
                                   {"duration", se::value_t(_duration)}});
  }

private:
  // The recording as 16 kHz mono in _req.audio: a clip or a WAV file at once, another format a
  // number of packets a step through the host's decoder. True once it is all there.
  bool decode(std::size_t budget) {
    if (_dec) {
      std::vector<float> mono, out;
      const std::size_t n = std::max<std::size_t>(1, budget / 16);
      for (std::size_t i = 0; i < n; ++i) {
        mono.clear();
        const bool more = _dec->step(mono);
        out.clear();
        _rs->push(mono.data(), mono.size(), out);
        _req.audio.samples.insert(_req.audio.samples.end(), out.begin(), out.end());
        if (_req.audio.samples.size() > kDecodedMax)
          throw std::runtime_error("speech.transcribe: " + recording_name() +
                                   " is longer than this host transcribes at once (" +
                                   std::to_string(kDecodedMax / kEngineRate / 3600) + " hours)");
        if (!more) {
          _duration = static_cast<double>(_req.audio.samples.size()) / kEngineRate;
          if (_req.audio.samples.empty())
            throw std::runtime_error("speech.transcribe: " + recording_name() +
                                     " has no sound in it");
          _dec.reset();
          return true;
        }
      }
      return false;
    }
    input &in = _reader.in();
    pcm audio;
    _req_language = _req.language;
    if (in.clip) {
      audio = std::move(*in.clip);
    } else {
      std::string bytes = _reader.take();
      if (!looks_like_wav(bytes)) {
        if (!_decoder)
          throw std::runtime_error("speech.transcribe: " + recording_name() +
                                   " is not a WAV file; this host reads WAV recordings only (it "
                                   "has no decoder for other formats)");
        std::string why;
        _dec = _decoder(std::move(bytes), why);
        if (!_dec)
          throw std::runtime_error("speech.transcribe: " + recording_name() +
                                   " could not be read as sound: " + why);
        _rs = std::make_unique<resampler>(_dec->rate(), kEngineRate);
        _req.audio.rate = kEngineRate;
        _req.audio.samples.clear();
        return false;
      }
      std::string why;
      if (!read_wav(bytes, audio, &why))
        throw std::runtime_error("speech.transcribe: " + why);
    }
    _duration = audio.seconds();
    _req.audio.rate = kEngineRate;
    _req.audio.samples = resample(audio.samples, audio.rate, kEngineRate);
    return true;
  }

  std::string recording_name() {
    const input &in = _reader.in();
    return (in.name.empty() ? std::string("the recording") : in.name) +
           (in.type.empty() ? std::string() : " (" + in.type + ")");
  }

  // The most decoded sound kept (16 kHz mono floats): 4 hours, 900 MiB.
  static constexpr std::size_t kDecodedMax = static_cast<std::size_t>(4) * 3600 * kEngineRate;
  enum phase_t { kReading, kDecoding, kTranscribing };
  reader _reader;
  choice _choice;
  transcribe_request _req;
  audio_decoder_factory _decoder;
  std::unique_ptr<audio_decoder> _dec;
  std::unique_ptr<resampler> _rs;
  std::string _req_language;
  phase_t _phase = kReading;
  std::unique_ptr<session> _sess;
  std::vector<std::string> _texts;
  std::vector<segment> _segments;
  std::string _language;
  double _duration = 0.0;
  std::atomic<bool> _cancel{false};
};

job_start transcribe_make(const job_call &c) {
  const std::string form = "speech.transcribe";
  const auto ps = params_of(form, c.params(), {"model", "language", "placement", "options"});
  input in = recording_source(c.app(), form, c.input(0));
  choice ch = choose_for(c.app(), c.context(), form, "asr", true, string_param(form, ps, "model"),
                         string_param(form, ps, "placement"));
  transcribe_request req;
  req.model = ch.model.id;
  req.language = string_param(form, ps, "language");
  req.options = options_param(form, ps);
  const std::string subject = in.name.empty() ? std::string("audio") : in.name;
  std::shared_ptr<result_job<se::value_t>> job(make_result_job(std::make_unique<transcribe_stepper>(
      std::move(in), std::move(ch), std::move(req), speech_service::for_app(c.app()).decoder())));
  job_start js;
  js.job = job;
  js.result = [job] { return job->take_result(); };
  js.subject = subject;
  return js;
}

// ---- speech.say ----

class say_stepper {
public:
  enum class to { local, clip, stream };

  say_stepper(cvc::app &app, choice c, say_request base, std::vector<std::string> pieces, to t,
              std::string token)
      : _app(&app), _choice(std::move(c)), _base(std::move(base)), _pieces(std::move(pieces)),
        _to(t), _token(std::move(token)), _voice_used(_base.voice) {
    for (const std::string &p : _pieces)
      _chars_total += p.size();
    speech_service &svc = speech_service::for_app(app);
    if (_to == to::local) {
      _out = conference::media_output::for_app(app);
      // Voices that ended a while ago have played out: let them go.
      for (const std::string &k : svc.take_played_voices(steady_s()))
        _out->mixer().remove(k);
      _key = svc.next_voice_key();
      _rate = _out->mixer().rate();
      _channels = _out->mixer().channels();
    } else if (_to == to::stream) {
      const sx::stream_registry::live l = sx::stream_registry::for_app(app).find(_token);
      _install = l.install;
      const sx::format_desc &f = l.channel->format();
      _rate = f.sample_rate;
      _channels = f.channels;
      _chunk = f.frame_bytes() / (sizeof(float) * static_cast<std::size_t>(_channels));
    }
  }
  ~say_stepper() {
    if (_to != to::local || !_out)
      return;
    if (_played)
      speech_service::for_app(*_app).voice_ended(_key, steady_s()); // it plays out, then goes
    else
      _out->mixer().remove(_key); // stopped: silent at once
  }

  bool step(std::size_t budget) {
    const double now = steady_s();
    if (!_synth_done)
      synthesize(std::max<std::size_t>(1, budget / 64));
    if (_to == to::clip)
      return _synth_done;
    deliver(now);
    if (!_synth_done || !_queue.empty())
      return false;
    // Everything is fed: done once it has played (so busy is true while it speaks).
    if (_t0 < 0.0 || now >= _t0 + static_cast<double>(_delivered) / _rate) {
      _played = true;
      return true;
    }
    return false;
  }
  double progress() const {
    const double synth =
        _chars_total ? static_cast<double>(_chars_done) / static_cast<double>(_chars_total) : 1.0;
    if (_to == to::clip)
      return synth;
    const double total = static_cast<double>(_delivered + _queue.size());
    const double played = total > 0 ? static_cast<double>(_delivered) / total : 0.0;
    return 0.5 * synth + 0.5 * (_synth_done ? played : 0.0);
  }
  const char *phase() const { return _synth_done ? "speaking" : "synthesizing"; }
  void cancel() {
    if (_sess)
      _sess->cancel();
  }
  se::value_t take() {
    std::vector<std::pair<std::string, se::value_t>> d{
        {"voice", se::value_t(_voice_used)},
        {"pieces", se::value_t(static_cast<std::int64_t>(_pieces.size()))},
        {"duration", se::value_t(_seconds)},
        {"to", se::value_t(_to == to::local  ? std::string("local")
                           : _to == to::clip ? std::string("clip")
                                             : std::string("stream"))}};
    if (_to == to::clip) {
      std::string why;
      const std::string uri = speech_service::for_app(*_app).keep_clip(std::move(_clip), &why);
      if (uri.empty())
        throw std::runtime_error("speech.say: " + why);
      d.emplace_back("uri", se::value_t(uri));
    }
    return choice_fields(_choice, std::move(d));
  }

private:
  void synthesize(std::size_t budget) {
    if (!_sess) {
      if (_next >= _pieces.size()) {
        _synth_done = true;
        return;
      }
      say_request r = _base;
      r.text = _pieces[_next];
      _sess = _choice.chosen->speak(std::move(r));
    }
    std::vector<event> evs;
    const bool over = _sess->pump(budget, evs);
    for (event &e : evs) {
      if (e.kind == event::type::error)
        throw std::runtime_error("speech.say: " + e.text);
      if (e.kind == event::type::audio && e.rate > 0 && !e.audio.empty())
        take_audio(e.audio, e.rate);
    }
    if (over) {
      _chars_done += _pieces[_next].size();
      ++_next;
      _sess.reset();
      if (_next >= _pieces.size())
        _synth_done = true;
    }
  }

  void take_audio(const std::vector<float> &audio, int rate) {
    _seconds += static_cast<double>(audio.size()) / rate;
    if (_to == to::clip) {
      if (_clip.rate == 0)
        _clip.rate = rate;
      if (rate == _clip.rate)
        _clip.samples.insert(_clip.samples.end(), audio.begin(), audio.end());
      else
        for (float x : resample(audio, rate, _clip.rate))
          _clip.samples.push_back(x);
      return;
    }
    if (!_rs || _rs->from_rate() != rate)
      _rs = std::make_unique<resampler>(rate, _rate);
    _rs->push(audio.data(), audio.size(), _queue);
  }

  // Feed what is due by now (and kLeadS past it) to the mixer or the stream.
  void deliver(double now) {
    if (_queue.empty())
      return;
    if (_t0 < 0.0)
      _t0 = now;
    // Behind now (synthesis slower than speech, or a stall): on from now, the gap played as quiet.
    const double played_s = static_cast<double>(_delivered) / _rate;
    if (now - _t0 > played_s + kLeadS)
      _t0 = now - played_s;
    const auto due = static_cast<std::uint64_t>((now - _t0 + kLeadS) * _rate);
    if (due <= _delivered)
      return;
    std::size_t n = static_cast<std::size_t>(
        std::min<std::uint64_t>(due - _delivered, static_cast<std::uint64_t>(kMaxFeedS * _rate)));
    n = std::min(n, _queue.size());
    if (_to == to::stream) {
      // Whole chunks; the last one padded with quiet once nothing more is coming.
      if (n < _chunk && !(_synth_done && _queue.size() < _chunk))
        return;
      n = _synth_done && _queue.size() < _chunk ? _queue.size() : (n / _chunk) * _chunk;
      if (n == 0)
        return;
      publish(n);
    } else {
      std::vector<float> buf(n * static_cast<std::size_t>(_channels));
      for (std::size_t i = 0; i < n; ++i)
        for (int ch = 0; ch < _channels; ++ch)
          buf[i * static_cast<std::size_t>(_channels) + static_cast<std::size_t>(ch)] = _queue[i];
      _out->mixer().push(_key, buf.data(), buf.size(), now);
    }
    _queue.erase(_queue.begin(), _queue.begin() + static_cast<std::ptrdiff_t>(n));
    _delivered += n;
  }

  void publish(std::size_t n) {
    const sx::stream_registry::live l = sx::stream_registry::for_app(*_app).find(_token);
    if (!l.channel || l.install != _install)
      throw std::runtime_error("speech.say: the stream " + _token + " closed");
    const std::size_t frame_floats = _chunk * static_cast<std::size_t>(_channels);
    for (std::size_t at = 0; at < n; at += _chunk) {
      auto buf = std::make_shared<std::vector<float>>(frame_floats, 0.0f);
      const std::size_t m = std::min(_chunk, n - at);
      for (std::size_t i = 0; i < m; ++i)
        for (int ch = 0; ch < _channels; ++ch)
          (*buf)[i * static_cast<std::size_t>(_channels) + static_cast<std::size_t>(ch)] =
              _queue[at + i];
      const double pts = static_cast<double>(_delivered + at) / _rate;
      l.channel->publish_external(reinterpret_cast<const std::uint8_t *>(buf->data()),
                                  frame_floats * sizeof(float), pts, buf);
    }
  }

  cvc::app *_app;
  choice _choice;
  say_request _base;
  std::vector<std::string> _pieces;
  to _to;
  std::string _token;
  std::uint64_t _install = 0;
  std::size_t _chunk = 0;
  std::shared_ptr<conference::media_output> _out;
  std::string _key;
  int _rate = 0, _channels = 1;
  std::size_t _next = 0, _chars_total = 0, _chars_done = 0;
  std::unique_ptr<session> _sess;
  std::unique_ptr<resampler> _rs;
  std::vector<float> _queue; // at _rate, not yet fed
  std::uint64_t _delivered = 0;
  double _t0 = -1.0;
  bool _synth_done = false, _played = false;
  double _seconds = 0.0;
  pcm _clip;
  std::string _voice_used;
};

std::string stream_token(const se::value_t &v) {
  if (const std::string *s = std::get_if<std::string>(&v.v))
    return *s;
  if (const se::value_t *t = se::field(v, "stream"))
    if (const std::string *s = std::get_if<std::string>(&t->v))
      return *s;
  if (const se::value_t *t = se::field(v, "token"))
    if (const std::string *s = std::get_if<std::string>(&t->v))
      return *s;
  return std::string();
}

// The f32 audio stream TOKEN names, or a ValueError.
sx::stream_registry::live audio_stream(cvc::app &app, const std::string &form,
                                       const std::string &token) {
  if (token.empty())
    bad(form + ": a stream is (dict \"stream\" TOKEN), TOKEN as stream-open gave it");
  const sx::stream_registry::live l = sx::stream_registry::for_app(app).find(token);
  if (!l.channel)
    bad(form + ": no open stream " + token);
  const sx::format_desc &f = l.channel->format();
  if (f.kind != sx::frame_kind::audio_pcm || f.codec != "f32" || f.channels < 1 ||
      f.sample_rate < 1000)
    bad(form + ": the stream " + token + " is not f32 audio (codec " + f.codec + ")");
  return l;
}

job_start say_make(const job_call &c) {
  const std::string form = "speech.say";
  const std::string *text = std::get_if<std::string>(&c.input(0).v);
  if (!text)
    bad(form + ": TEXT is a string, not " + kind_of(c.input(0)));
  if (text->size() > kSayTextMax)
    bad(form + ": TEXT is at most " + size_text(kSayTextMax));
  const auto ps = params_of(form, c.params(),
                            {"model", "voice", "language", "speed", "placement", "to", "options"});
  // Where it goes.
  say_stepper::to t = say_stepper::to::local;
  std::string token;
  if (const se::value_t *v = param(ps, "to"); v && !v->is_nil()) {
    const std::string *s = std::get_if<std::string>(&v->v);
    if (s && *s == "local") {
      t = say_stepper::to::local;
    } else if (s && *s == "clip") {
      t = say_stepper::to::clip;
    } else if (std::holds_alternative<se::dict_ptr>(v->v)) {
      t = say_stepper::to::stream;
      token = stream_token(*v);
      audio_stream(c.app(), form, token);
    } else {
      bad(form + ": to is \"local\", \"clip\" or (dict \"stream\" TOKEN), not " +
          (s ? *s : kind_of(*v)));
    }
  }
  if (t == say_stepper::to::local && !conference::media_output::for_app(c.app())->open())
    bad(form + ": no audio output here: speak to a clip, (dict \"to\" \"clip\")");
  const std::vector<std::string> pieces = split_for_speech(*text);
  if (pieces.empty())
    bad(form + ": TEXT has nothing to say");
  choice ch = choose_for(c.app(), c.context(), form, "tts", false, string_param(form, ps, "model"),
                         string_param(form, ps, "placement"));
  const prefs pr = speech_service::for_app(c.app()).get_prefs();
  say_request base;
  base.model = ch.model.id;
  base.voice = string_param(form, ps, "voice");
  if (base.voice.empty() && string_param(form, ps, "model").empty())
    base.voice = pr.voice; // the user's voice goes with the user's model
  if (base.voice.empty() && !ch.model.voices.empty())
    base.voice = ch.model.voices.front();
  base.language = string_param(form, ps, "language");
  if (base.language.empty())
    base.language = pr.language;
  base.speed = number_param(form, ps, "speed", 1.0, 0.25, 4.0);
  base.options = options_param(form, ps);
  if (!ch.model.voices.empty() && !base.voice.empty() &&
      std::find(ch.model.voices.begin(), ch.model.voices.end(), base.voice) ==
          ch.model.voices.end()) {
    std::string have;
    for (const std::string &v : ch.model.voices)
      have += (have.empty() ? "" : ", ") + v;
    bad(form + ": " + ch.model.id + " has the voices " + have + ", not " + base.voice);
  }
  std::shared_ptr<result_job<se::value_t>> job(make_result_job(
      std::make_unique<say_stepper>(c.app(), std::move(ch), std::move(base), pieces, t, token)));
  job_start js;
  js.job = job;
  js.result = [job] { return job->take_result(); };
  js.subject = std::to_string(pieces.size()) + (pieces.size() == 1 ? " piece" : " pieces");
  return js;
}

// ---- speech.text-of ----

class text_stepper {
public:
  text_stepper(input in, std::uint64_t max, std::string type)
      : _reader(std::move(in), max, "speech.text-of"), _type(std::move(type)) {}
  bool step(std::size_t) {
    if (!_reader.step())
      return false;
    std::string why;
    if (!plain_text(_reader.take(), _text, &why))
      throw std::runtime_error("speech.text-of: " + _reader.in().name + ": " + why);
    return true;
  }
  double progress() const { return _reader.progress(); }
  const char *phase() const { return "reading"; }
  se::value_t take() {
    std::size_t chars = 0;
    for (char ch : _text)
      if ((static_cast<unsigned char>(ch) & 0xc0) != 0x80)
        ++chars;
    return se::make_dict({{"text", se::value_t(std::move(_text))},
                          {"type", se::value_t(_type)},
                          {"name", se::value_t(_reader.in().name)},
                          {"chars", se::value_t(static_cast<std::int64_t>(chars))},
                          {"pages", se::value_t(static_cast<std::int64_t>(1))},
                          {"title", se::nil_value()}});
  }

private:
  reader _reader;
  std::string _type;
  std::string _text;
};

job_start text_of_make(const job_call &c) {
  const std::string form = "speech.text-of";
  const auto ps = params_of(form, c.params(), {"max_bytes"});
  const auto max = static_cast<std::uint64_t>(number_param(
      form, ps, "max_bytes", static_cast<double>(kTextDefault), 1, static_cast<double>(kTextMax)));
  const se::value_t &f = c.input(0);
  input in;
  if (std::holds_alternative<se::dict_ptr>(f.v) && se::field(f, "bytes"))
    in = bytes_input(form, f);
  else if (std::holds_alternative<se::dict_ptr>(f.v) && se::field(f, "uri"))
    bad(form + ": FILE is a picked file or (dict \"bytes\" B \"type\" T \"name\" N)");
  else if (std::holds_alternative<se::dict_ptr>(f.v) && se::field(f, "file"))
    in = picked(c.app(), form, *se::field(f, "file"));
  else
    in = picked(c.app(), form, f);
  const std::string type = text_type_of(in.type, in.name);
  if (type.empty())
    bad(form + ": " + (in.name.empty() ? std::string("this file") : in.name) +
        (in.type.empty() ? std::string() : " (" + in.type + ")") +
        " is not one it reads: plain text and Markdown here (PDF, HTML, DOCX, ODT and EPUB "
        "come with ARIADNE_SPEECH SP11)");
  const std::string subject = in.name;
  std::shared_ptr<result_job<se::value_t>> job(
      make_result_job(std::make_unique<text_stepper>(std::move(in), max, type)));
  job_start js;
  js.job = job;
  js.result = [job] { return job->take_result(); };
  js.subject = subject;
  return js;
}

// ---- speech-listen ----

// What a listening task has heard, for the keys its hooks write (on the scheduler thread).
struct heard {
  std::mutex mu;
  std::string partial;
  std::vector<std::string> finals;
  std::vector<segment> segments;
  double seconds = 0.0;
  bool stopped = false;
  std::string ended; // why it ended early ("the stream closed")
};

class listen_stepper {
public:
  listen_stepper(cvc::app &app, std::string token, sx::stream_registry::live l,
                 std::shared_ptr<sx::subscription> sub, std::unique_ptr<live_session> sess,
                 std::string target, std::shared_ptr<heard> h)
      : _app(&app), _token(std::move(token)), _install(l.install), _sub(std::move(sub)),
        _sess(std::move(sess)), _target(std::move(target)), _heard(std::move(h)) {
    const sx::format_desc &f = l.channel->format();
    _rate = f.sample_rate;
    _channels = f.channels;
    _rs = std::make_unique<resampler>(_rate, kEngineRate);
  }
  ~listen_stepper() { release(); }

  bool step(std::size_t budget) {
    if (!_finishing) {
      if (speech_service::for_app(*_app).stop_asked(_target)) {
        drain(budget); // what the stream gave before the stop (its ring holds 8 frames)
        finish("");
      } else {
        const sx::stream_registry::live l = sx::stream_registry::for_app(*_app).find(_token);
        if (!l.channel || l.install != _install)
          finish("the stream closed");
        else
          drain(budget);
      }
    }
    std::vector<event> evs;
    const bool over = _sess->pump(std::max<std::size_t>(4, budget / 16), evs);
    std::lock_guard<std::mutex> lk(_heard->mu);
    for (event &e : evs) {
      if (e.kind == event::type::error)
        throw std::runtime_error("speech-listen: " + e.text);
      if (e.kind == event::type::partial) {
        _heard->partial = e.text;
      } else if (e.kind == event::type::final) {
        _heard->partial.clear();
        _heard->finals.push_back(e.text);
        for (segment &s : e.segments)
          _heard->segments.push_back(std::move(s));
      }
    }
    return over;
  }
  double progress() const { return 0.0; }
  const char *phase() const { return _finishing ? "finishing" : "listening"; }
  std::string status() const {
    std::lock_guard<std::mutex> lk(_heard->mu);
    const std::string n = std::to_string(_heard->finals.size());
    if (!_heard->ended.empty())
      return _heard->ended + ": " + n + " heard";
    return (_finishing ? "stopped: " : "listening: ") + n + " heard";
  }
  void cancel() { _sess->cancel(); }
  se::value_t take() {
    std::lock_guard<std::mutex> lk(_heard->mu);
    std::string text;
    for (const std::string &t : _heard->finals)
      text += (text.empty() ? "" : "\n") + t;
    std::vector<se::value_t> segs;
    for (const segment &s : _heard->segments)
      segs.push_back(s.to_value());
    return se::make_dict({{"text", se::value_t(text)},
                          {"segments", se::make_list(std::move(segs))},
                          {"heard", se::value_t(_heard->seconds)}});
  }

private:
  void drain(std::size_t budget) {
    sx::frame_ptr f;
    std::size_t taken = 0;
    std::vector<float> mono16;
    while (taken < std::max<std::size_t>(8, budget) && _sub->try_pop(f)) {
      ++taken;
      if (!f || !f->data)
        continue;
      const std::size_t frames =
          f->size / (sizeof(float) * static_cast<std::size_t>(std::max(1, _channels)));
      const std::vector<float> mono =
          to_mono(reinterpret_cast<const float *>(f->data), frames, _channels);
      _rs->push(mono.data(), mono.size(), mono16);
      std::lock_guard<std::mutex> lk(_heard->mu);
      _heard->seconds += static_cast<double>(frames) / _rate;
    }
    if (!mono16.empty())
      _sess->feed(mono16.data(), mono16.size());
  }
  void finish(const std::string &why) {
    _finishing = true;
    release();
    _sess->finish();
    std::lock_guard<std::mutex> lk(_heard->mu);
    _heard->stopped = why.empty();
    _heard->ended = why;
  }
  // Give the stream its subscriber slot back, while it is still the one subscribed to.
  void release() {
    if (!_sub)
      return;
    const sx::stream_registry::live l = sx::stream_registry::for_app(*_app).find(_token);
    if (l.channel && l.install == _install)
      l.channel->unsubscribe(_sub);
    _sub.reset();
  }

  cvc::app *_app;
  std::string _token;
  std::uint64_t _install;
  std::shared_ptr<sx::subscription> _sub;
  std::unique_ptr<live_session> _sess;
  std::string _target;
  std::shared_ptr<heard> _heard;
  int _rate = kEngineRate, _channels = 1;
  std::unique_ptr<resampler> _rs;
  bool _finishing = false;
};

// Write what H holds under KEYS' base.
void write_heard(job_keys &keys, heard &h) {
  std::lock_guard<std::mutex> lk(h.mu);
  std::string text;
  for (const std::string &t : h.finals)
    text += (text.empty() ? "" : "\n") + t;
  keys.write("partial", h.partial);
  keys.write("final", text);
  keys.write("finals", static_cast<int>(h.finals.size()));
  keys.write("heard", se::format_number_shortest(std::round(h.seconds * 10.0) / 10.0));
  std::vector<se::value_t> segs;
  for (const segment &s : h.segments)
    segs.push_back(s.to_value());
  keys.write_data("segments", boost::any(se::make_list(std::move(segs))));
}

se::value_t listen_form(cvc::app &app, se::intrinsics_context &ictx,
                        std::span<const se::value_t> args) {
  const std::string form = "speech-listen";
  if (args.size() < 2 || args.size() > 3)
    throw se::dsl_error("TypeError",
                        form + ": takes SOURCE, TARGET and an optional dict of " +
                            "parameters, not " + std::to_string(args.size()) + " arguments",
                        "native");
  const std::string *target = std::get_if<std::string>(&args[1].v);
  if (!target || target->empty())
    throw se::dsl_error("TypeError", form + ": TARGET is a state path (a string)", "native");
  const auto ps = params_of(form, args.size() > 2 ? args[2] : se::nil_value(),
                            {"model", "language", "placement", "options"});
  const std::string token = stream_token(args[0]);
  const sx::stream_registry::live l = audio_stream(app, form, token);
  choice ch = choose_for(app, ictx, form, "asr", true, string_param(form, ps, "model"),
                         string_param(form, ps, "placement"));
  listen_request req;
  req.model = ch.model.id;
  req.language = string_param(form, ps, "language");
  req.rate = kEngineRate;
  req.options = options_param(form, ps);
  std::unique_ptr<live_session> sess = ch.chosen->listen(std::move(req));

  cvc::state &root = doc_root(ictx);
  auto keys = std::make_shared<job_keys>(root, *target, ictx.root_pins);
  const std::string full = keys->full_path();
  speech_service &svc = speech_service::for_app(app);
  // One listener a target: a new one replaces it.
  if (const int old = svc.listener(full); old >= 0)
    stop_sliced_job(app, old);

  std::shared_ptr<sx::subscription> sub = l.channel->subscribe(sx::deliver_mode::ring, 8);
  if (!sub)
    throw std::runtime_error(form + ": the stream " + token +
                             " takes no more subscribers: open it with one more "
                             "expected_subscribers for speech-listen (the conference "
                             "component's mic has one, ARIADNE_SPEECH D13)");
  auto h = std::make_shared<heard>();
  keys->write("partial", std::string());
  keys->write("final", std::string());
  keys->write("finals", 0);
  keys->write("heard", std::string("0"));
  keys->write_data("segments", boost::any(se::make_list()));
  keys->write("provider", ch.chosen->name());
  keys->write("where", ch.chosen->where());
  keys->write("model", ch.model.id);
  keys->write("why", ch.why);
  keys->write_data("result", boost::any());

  std::shared_ptr<result_job<se::value_t>> job(make_result_job(
      std::make_unique<listen_stepper>(app, token, l, std::move(sub), std::move(sess), full, h)));
  sliced_task_options o;
  o.kind = form;
  o.subject = *target;
  o.owner = caller_owner(ictx);
  o.threading = sliced_threading::cooperative;
  o.slice_ms = 0.25; // little to do a frame: what the mic gave since the last
  auto pid_box = std::make_shared<int>(-1);
  o.on_progress = [keys, h](const sliced_job &) { write_heard(*keys, *h); };
  cvc::app *a = &app;
  const auto ended = [keys, h, a, full, pid_box](sliced_job &) {
    write_heard(*keys, *h);
    speech_service::for_app(*a).not_listening(full, *pid_box);
  };
  o.on_done = ended;
  o.on_cancelled = ended;
  auto on_result = [keys, job](sliced_job &) {
    keys->write_data("result", boost::any(job->take_result()));
  };
  std::string why;
  const int pid = schedule_published_job(app, job, o, keys, "listening...", on_result, &why);
  if (pid < 0)
    throw std::runtime_error(form + ": the job could not start: " + why);
  *pid_box = pid;
  svc.listening(full, pid);
  return se::value_t(static_cast<std::int64_t>(pid));
}

se::value_t stop_form(cvc::app &app, se::intrinsics_context &ictx,
                      std::span<const se::value_t> args) {
  const std::string *target = args.size() == 1 ? std::get_if<std::string>(&args[0].v) : nullptr;
  if (!target || target->empty())
    throw se::dsl_error("TypeError",
                        "speech-stop: takes TARGET, the state path speech-listen "
                        "wrote to",
                        "native");
  job_keys keys(doc_root(ictx), *target);
  const std::string full = keys.full_path();
  speech_service &svc = speech_service::for_app(app);
  const int pid = svc.listener(full);
  if (pid < 0)
    return se::value_t(false);
  if (!sliced_job_running(app, pid)) {
    svc.not_listening(full, pid);
    return se::value_t(false);
  }
  svc.ask_stop(full);
  return se::value_t(true);
}

// ---- lists, capabilities, choices ----

std::string task_arg(const std::string &form, std::span<const se::value_t> args) {
  if (args.empty() || args[0].is_nil())
    return std::string();
  const std::string *t = std::get_if<std::string>(&args[0].v);
  if (!t || (*t != "asr" && *t != "tts" && !t->empty()))
    bad(form + ": TASK is \"asr\" or \"tts\"");
  return *t;
}

se::value_t models_form(cvc::app &app, se::intrinsics_context &ictx,
                        std::span<const se::value_t> args) {
  if (args.size() > 1)
    throw se::dsl_error("TypeError", "speech.models: takes an optional TASK", "native");
  const std::string task = task_arg("speech.models", args);
  std::vector<se::value_t> out;
  for (const model_info &m : speech_service::for_app(app).models(task))
    out.push_back(m.to_value());
  const se::value_t list = se::make_list(std::move(out));
  cvc::state &root = doc_root(ictx);
  const std::string key = "speech.models." + (task.empty() ? std::string("all") : task);
  put_data(root, key, list);
  put(root, key + ".count", static_cast<int>(std::get<se::list_ptr>(list.v)->size()));
  return list;
}

se::value_t voices_form(cvc::app &app, std::span<const se::value_t> args) {
  const std::string *model = args.size() == 1 ? std::get_if<std::string>(&args[0].v) : nullptr;
  if (!model)
    throw se::dsl_error("TypeError", "speech.voices: takes MODEL, a model's id", "native");
  for (const auto &p : speech_service::for_app(app).providers())
    for (const model_info &m : p->models("tts"))
      if (m.id == *model) {
        std::vector<se::value_t> out;
        std::vector<voice_info> vs = p->voices(m.id);
        if (vs.empty())
          for (const std::string &v : m.voices)
            vs.push_back({v, v, ""});
        for (const voice_info &v : vs)
          out.push_back(v.to_value());
        return se::make_list(std::move(out));
      }
  bad("speech.voices: no provider here has the text-to-speech model " + *model);
}

void mirror_scalars(cvc::state &root, const std::string &base, const se::value_t &dict) {
  const se::dict_ptr *d = std::get_if<se::dict_ptr>(&dict.v);
  if (!d || !*d)
    return;
  for (const auto &[k, v] : **d) {
    const std::string path = base + "." + k;
    if (const bool *b = std::get_if<bool>(&v.v))
      put(root, path, *b ? 1 : 0);
    else if (const std::string *s = std::get_if<std::string>(&v.v))
      put(root, path, *s);
    else if (std::holds_alternative<std::int64_t>(v.v) || std::holds_alternative<double>(v.v))
      put(root, path, se::to_string(v));
  }
}

se::value_t caps_form(cvc::app &app, se::intrinsics_context &ictx) {
  speech_service &svc = speech_service::for_app(app);
  std::vector<se::value_t> names;
  std::string joined;
  std::vector<std::pair<std::string, se::value_t>> d;
  bool asr = false, tts = false, live = false;
  std::vector<std::pair<std::string, se::value_t>> each;
  for (const auto &p : svc.providers()) {
    names.emplace_back(p->name());
    joined += (joined.empty() ? "" : ",") + p->name();
    asr = asr || !p->models("asr").empty();
    tts = tts || !p->models("tts").empty();
    const se::value_t c = p->caps();
    if (const se::value_t *l = se::field(c, "live"))
      live = live || l->is_truthy();
    each.emplace_back(p->name(), c);
  }
  d.emplace_back("providers", se::make_list(names));
  d.emplace_back("asr", se::value_t(asr));
  d.emplace_back("tts", se::value_t(tts));
  d.emplace_back("live", se::value_t(live));
  // Whether the host has a device to play to; asking does not open it.
  d.emplace_back("output", se::value_t(conference::media_output::app_has_device(app)));
  for (auto &kv : each)
    d.push_back(kv);
  const se::value_t caps = se::make_dict(std::move(d));
  cvc::state &root = doc_root(ictx);
  put(root, "speech.caps.providers", joined);
  mirror_scalars(root, "speech.caps", caps);
  for (const auto &kv : each)
    mirror_scalars(root, "speech.caps." + kv.first, kv.second);
  return caps;
}

void mirror_prefs(se::intrinsics_context &ictx, const prefs &p) {
  mirror_scalars(doc_root(ictx), "speech.prefs", p.to_value());
}

se::value_t prefs_set_form(cvc::app &app, se::intrinsics_context &ictx,
                           std::span<const se::value_t> args) {
  const std::string form = "speech.prefs-set";
  if (args.size() != 1)
    throw se::dsl_error("TypeError", form + ": takes a dict of choices", "native");
  const auto ps = params_of(form, args[0], prefs_keys());
  speech_service &svc = speech_service::for_app(app);
  prefs p = svc.get_prefs();
  for (const auto &kv : ps) {
    const std::string &k = kv.first;
    const std::string s = string_param(form, ps, k);
    if (k == "asr_model")
      p.asr_model = s;
    else if (k == "tts_model")
      p.tts_model = s;
    else if (k == "voice")
      p.voice = s;
    else if (k == "language")
      p.language = s;
    else if (k == "placement")
      p.placement = s == "auto" ? std::string() : s;
    else if (k == "server_audio")
      p.server_audio = s;
  }
  std::string why;
  if (!svc.set_prefs(p, &why)) {
    if (why.rfind("kept for this run", 0) != 0)
      bad(form + ": " + why);
    // Kept, but the store refused it: said in the tree, not raised.
    put(doc_root(ictx), "speech.prefs.saved", why);
  }
  mirror_prefs(ictx, p);
  return p.to_value();
}

void register_ops(cvc::app &app, const std::shared_ptr<se::environment> &env,
                  se::intrinsics_context &ictx) {
  job_op transcribe;
  transcribe.name = "speech.transcribe";
  transcribe.inputs = 1;
  transcribe.make = transcribe_make;
  transcribe.threading = sliced_threading::cooperative;
  register_job_op(env, ictx, app, transcribe);

  job_op say;
  say.name = "speech.say";
  say.inputs = 1;
  say.make = say_make;
  say.threading = sliced_threading::cooperative;
  register_job_op(env, ictx, app, say);

  job_op text_of;
  text_of.name = "speech.text-of";
  text_of.inputs = 1;
  text_of.make = text_of_make;
  text_of.threading = sliced_threading::cooperative;
  register_job_op(env, ictx, app, text_of);

  register_job_intrinsics(env, app); // job.cancel
}

} // namespace

void register_speech_intrinsics(cvc::app &app) {
  speech_service &svc = speech_service::for_app(app);
  if (const char *fake = std::getenv("CVC_SPEECH_FAKE"); fake && std::string(fake) == "1")
    if (!svc.find_provider("fake"))
      svc.add_provider(make_fake_provider());
  // The engines installed beside the host or on CVC_SPEECH_PREFIX (SP1); CVC_SPEECH_NATIVE=0 leaves
  // them out (tests that want the fake provider alone).
  if (const char *native = std::getenv("CVC_SPEECH_NATIVE"); !native || std::string(native) != "0")
    if (!svc.find_provider("native"))
      if (std::shared_ptr<provider> p = make_native_provider())
        svc.add_provider(std::move(p));
  register_uri_handler(app, "speech", [&app](const Uri &u, const std::string &) {
    UriResult r;
    const std::optional<pcm> clip = speech_service::for_app(app).clip(u.raw);
    if (!clip) {
      r.error = "no clip " + u.raw;
      return r;
    }
    r.ok = true;
    r.content = wav_bytes(*clip);
    r.canonical = u.raw;
    return r;
  });
  register_action_intrinsics(
      app, "cvc.ariadne.speech",
      [&app](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        bind_speech_intrinsics(app, env, ictx);
      });
}

void bind_speech_intrinsics(cvc::app &app, const std::shared_ptr<se::environment> &env,
                            se::intrinsics_context &ictx) {
  register_ops(app, env, ictx);
  se::intrinsics_context *ctx = &ictx;
  se::builtins::register_fn(env, "speech-listen", [&app, ctx](std::span<const se::value_t> args) {
    return listen_form(app, *ctx, args);
  });
  se::builtins::register_fn(env, "speech-stop", [&app, ctx](std::span<const se::value_t> args) {
    return stop_form(app, *ctx, args);
  });
  se::builtins::register_fn(env, "speech.models", [&app, ctx](std::span<const se::value_t> args) {
    return models_form(app, *ctx, args);
  });
  se::builtins::register_fn(env, "speech.voices", [&app](std::span<const se::value_t> args) {
    return voices_form(app, args);
  });
  se::builtins::register_fn(env, "speech.caps", [&app, ctx](std::span<const se::value_t> args) {
    if (!args.empty())
      throw se::dsl_error("TypeError", "speech.caps: takes no arguments", "native");
    return caps_form(app, *ctx);
  });
  se::builtins::register_fn(env, "speech.prefs", [&app, ctx](std::span<const se::value_t> args) {
    if (!args.empty())
      throw se::dsl_error("TypeError", "speech.prefs: takes no arguments", "native");
    const prefs p = speech_service::for_app(app).get_prefs();
    mirror_prefs(*ctx, p);
    return p.to_value();
  });
  se::builtins::register_fn(
      env, "speech.prefs-set",
      [&app, ctx](std::span<const se::value_t> args) { return prefs_set_form(app, *ctx, args); });
  se::builtins::register_fn(
      env, "speech.forget", [&app](std::span<const se::value_t> args) -> se::value_t {
        const std::string *uri = args.size() == 1 ? std::get_if<std::string>(&args[0].v) : nullptr;
        if (!uri)
          throw se::dsl_error("TypeError", "speech.forget: takes a clip's URI", "native");
        return se::value_t(speech_service::for_app(app).forget_clip(*uri));
      });
}

} // namespace speech
} // namespace ariadne
} // namespace cvc

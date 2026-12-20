/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <cvc/ariadne/conference/room_media.h>
#include <cvc/ariadne/conference/room_net.h> // voice.talking and video.off in the room
#include <cvc/ariadne/conference/voice_monitor.h>
#include <cvc/ariadne/stream/frame.h>
#include <cvc/ariadne/stream/stream.h>
#include <cvc/ariadne/stream/stream_channel.h>
#include <cvc/ariadne/stream/stream_registry.h>
#include <cvc/core/app.h>
#include <cvc/media/media_opus.h>
#include <cvc/media/voice_mixer.h>
#include <cvc/state/state.h>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

namespace cvc {
namespace ariadne {
namespace conference {

namespace sx = cvc::ariadne::stream;

namespace {

double steady_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Voice activity: RMS of an interleaved f32 chunk (~0..1), smoothed and thresholded for the
// "talking" name highlight.
double chunk_rms(const float *s, std::size_t n) {
  double sumsq = 0.0;
  for (std::size_t i = 0; i < n; ++i)
    sumsq += static_cast<double>(s[i]) * static_cast<double>(s[i]);
  return n ? std::sqrt(sumsq / static_cast<double>(n)) : 0.0;
}
constexpr double kTalkThreshold = 0.02; // RMS above this = "talking"
// Keep "talking" lit this long (s) after the last loud chunk: it bridges brief pauses between words
// and jittery delivery (wall time, so independent of the frame rate).
constexpr double kTalkHold = 0.60;
// Uplink: a mic chunk is sent while its RMS is above kSendThreshold (about -48 dBFS, below quiet
// speech and above a quiet room) or within kSendHold after one was; a camera that is off sends
// nothing.
constexpr double kSendThreshold = 0.004;
constexpr double kSendHold = 0.8;
// The mic in Opus, 32 kbit/s against f32's 1.5 Mbit/s, whenever the build has libopus.
constexpr int kOpusBitrate = 32000;
// A peer's audio is FRESH while its last mic chunk is younger than this (wall s; about 23 chunks
// of 21 ms). Only fresh audio paces its video and says whether it is talking: once the chunks
// stop (its mic muted or cut, or the relay sending us none of it, out of range in the room) its
// video runs free and its name follows the peer's own voice.talking leaf.
constexpr double kAudioFreshS = 0.5;
constexpr double kVoiceLogS = 10.0; // a line per peer heard on how its jitter buffer is doing
// At most this many of a peer's video frames wait for their audio (about a second; it bounds a
// stalled or absent audio clock).
constexpr std::size_t kVideoBuffered = 60;

} // namespace

// ── media_output ──

media_output::media_output(int rate, int channels, std::string log_prefix)
    : _mixer(std::make_unique<cvc::voice_mixer>(rate, channels)),
      _log_prefix(std::move(log_prefix)) {}

media_output::~media_output() { close(); }

void media_output::set_device(device d) { _device = std::move(d); }

cvc::voice_mixer &media_output::mixer() { return *_mixer; }

bool media_output::open() {
  if (_open)
    return true;
  if (!_device.open)
    return false;
  double period = 0.0;
  std::string name;
  bool ok = false;
  try {
    ok = _device.open(*_mixer, period, name);
  } catch (...) {
    ok = false;
  }
  if (!ok)
    return false;
  _open = true;
  _period_s = period;
  // A device that takes its audio in large blocks (a browser's 43 ms) gets jitter buffers that
  // hold a block and then some.
  if (period > 0.0)
    _mixer->set_delay_floor(period + 0.02, 2.0 * period);
  const cvc::voice_mixer::params vp = _mixer->parameters();
  std::fprintf(stderr,
               "%s: audio out %s at %d Hz x %d, device %.1f ms, jitter buffers start at %.0f ms "
               "(least %.0f)\n",
               _log_prefix.c_str(), name.c_str(), _mixer->rate(), _mixer->channels(),
               period * 1000.0, vp.start_delay_s * 1000.0, vp.min_delay_s * 1000.0);
  return true;
}

double media_output::queued_s() const {
  return _open && _device.queued_s ? _device.queued_s() : 0.0;
}

void media_output::close() {
  if (!_open)
    return;
  _open = false;
  if (_device.close)
    _device.close();
}

std::uint64_t media_output::add_tick(tick_fn fn) {
  std::lock_guard<std::mutex> lk(_tick_mu);
  const std::uint64_t id = _next_tick++;
  _ticks.emplace_back(id, std::move(fn));
  return id;
}

void media_output::remove_tick(std::uint64_t id) {
  std::lock_guard<std::mutex> lk(_tick_mu);
  for (auto it = _ticks.begin(); it != _ticks.end(); ++it)
    if (it->first == id) {
      _ticks.erase(it);
      return;
    }
}

std::size_t media_output::ticks() const {
  std::lock_guard<std::mutex> lk(_tick_mu);
  return _ticks.size();
}

void media_output::tick() {
  if (_in_frame)
    return;
  std::vector<std::uint64_t> ids;
  {
    std::lock_guard<std::mutex> lk(_tick_mu);
    for (const auto &t : _ticks)
      ids.push_back(t.first);
  }
  // Each by its id, so a step that one before it removed (its link closed) is not run.
  for (const std::uint64_t id : ids) {
    tick_fn fn;
    {
      std::lock_guard<std::mutex> lk(_tick_mu);
      for (const auto &t : _ticks)
        if (t.first == id)
          fn = t.second;
    }
    if (fn)
      fn();
  }
}

namespace {
// The app's installed output (media_output::install / for_app).
struct installed_output {
  static constexpr const char *app_slot = "cvc.ariadne.media-output";
  std::mutex mu;
  std::shared_ptr<media_output> out;
};
} // namespace

void media_output::install(cvc::app &app, std::shared_ptr<media_output> out) {
  installed_output &slot = app.slot<installed_output>();
  std::lock_guard<std::mutex> lk(slot.mu);
  slot.out = std::move(out);
}

bool media_output::app_has_device(cvc::app &app) {
  installed_output &slot = app.slot<installed_output>();
  std::lock_guard<std::mutex> lk(slot.mu);
  return slot.out && slot.out->has_device();
}

std::shared_ptr<media_output> media_output::for_app(cvc::app &app) {
  installed_output &slot = app.slot<installed_output>();
  std::lock_guard<std::mutex> lk(slot.mu);
  if (!slot.out)
    slot.out = std::make_shared<media_output>(48000, 1);
  return slot.out;
}

// ── room_media_client ──

struct room_media_client::impl {
  cvc::app &app;
  std::shared_ptr<media_output> out;
  options opt;

  std::string key(const std::string &rel) const {
    return opt.base.empty() ? rel : opt.base + "." + rel;
  }
  static std::string media_key(const std::string &pid, const char *leaf) {
    return "media." + pid + "." + leaf;
  }
  // PID's voice in the shared mixer: a link's begin with "<base>/" (options::link).
  std::string mixer_prefix() const { return opt.link ? opt.base + "/" : std::string(); }
  std::string mkey(const std::string &pid) const { return mixer_prefix() + pid; }

  // ── sending ──
  std::mutex send_mu; // covers send: a send in progress finishes before detach() returns
  send_fn send;
  void send_frame_out(const cvc::media_frame &m) {
    std::lock_guard<std::mutex> lk(send_mu);
    if (send)
      send(m);
  }

  // The streams sent: the camera (latest, its newest frame) and the mic (ring: every chunk in
  // order, since a dropped one is a glitch). Every frame is stamped with one clock, so a receiver
  // can line them up: the sources' own pts are on unrelated clocks (a camera's, an audio
  // device's, a test pattern's).
  struct publisher {
    std::string kind;
    bool ring = false;
    std::string token;
    std::shared_ptr<sx::subscription> sub;
    std::uint64_t bound = 0; // the stream's install SUB was made against (stream_registry::find)
    std::int64_t last_seq = -1;
    std::string refused; // the token whose stream took no more subscribers (said once)
  };
  // pub_mu covers pubs: publish() is a document verb's (any thread), forward() the frame's.
  std::mutex pub_mu;
  publisher pubs[2] = {{"camera", false, {}, {}, 0, -1, {}}, {"mic", true, {}, {}, 0, -1, {}}};
  publisher *pub(const std::string &kind) {
    for (publisher &p : pubs)
      if (p.kind == kind)
        return &p;
    return nullptr;
  }
  std::atomic<bool> camera_off{false};
  std::atomic<bool> mic_off{false};
  std::atomic<bool> camera_gone{false}; // a link's camera stream closed: nothing to send, as off
  bool video_off_written = false;       // our video.off leaf's value
  std::atomic<bool> taking{true};       // the relay's frames are taken in (until stop())

  // Natively (audio_threads) our mic goes out on a thread of its own (mic_send_loop) as the
  // producer delivers each chunk. The frame still binds the stream (forward) and hands the
  // subscription over (hand_mic). The sender stamps a chunk with the clock: the last frame's time
  // moved on by the steady clock since (clock_time, clock_wall).
  std::thread mic_sender;
  std::mutex mic_mu; // covers mic_sub through mic_stamp
  std::condition_variable mic_cv;
  std::shared_ptr<sx::subscription> mic_sub;
  bool mic_run = false;
  double clock_time = 0.0, clock_wall = -1.0;
  double mic_stamp = -1e300; // the last stamp the sender gave (never steps back)
  // The uplink's own state, touched by one thread either way: the mic's sender, or the frame.
  double mic_send_until = 0.0;
  std::unique_ptr<cvc::opus_encoder> mic_opus;
  std::int64_t mic_opus_seq = 0;

  std::atomic<double> self_talk_until{0.0}; // wall time until which WE count as "talking"
  bool voice_talking = false;               // our voice.talking leaf's value
  double now_wall = 0.0;                    // steady seconds, refreshed each frame

  // ── receiving ──
  // Peers' frames arrive on the transport's reader: a voice goes to its jitter buffer there
  // (audio_threads); the rest waits here for the frame (the stream registry and the app's tree
  // are the frame's).
  std::mutex media_mu;
  std::vector<cvc::media_frame> inbox;
  struct vframe {
    double pts = 0.0;
    std::shared_ptr<std::vector<std::uint8_t>> bytes;
  };
  struct peer_media {
    std::unique_ptr<sx::stream> video_proxy; // what the peer's stream_view renders
    std::deque<vframe> vbuf;                 // its video frames, waiting for their audio
    double shown_pts = -1.0;                 // the pts of the frame in video_proxy
    // From its voice_rx (take_voice), once a frame:
    double last_audio_pts = -1.0;   // the stamp of its last audio chunk
    double last_audio_wall = -1.0;  // steady_s() when that chunk arrived (-1: none yet)
    std::uint64_t audio_chunks = 0; // its chunks received
    bool has_audio = false;         // its video follows its audio while that is fresh
    // This host's controls for it (set_peer_controls): never sent, never change its capture.
    float volume = 1.0f;
    bool audio_muted = false;
    bool video_muted = false;
    double talk_until = 0.0;                   // wall time until which it counts as "talking"
    cvc::voice_mixer::peer_stats voice_logged; // its jitter buffer's counters at the last log
  };
  std::map<std::string, peer_media> peers; // by origin pid
  bool audio_fresh(const peer_media &pm) const {
    return pm.has_audio && now_wall - pm.last_audio_wall < kAudioFreshS;
  }

  // Peers' voices as they arrive (receive_voice): a decoder and counters each. voice_rx_mu covers
  // them: the connection and a lane can both deliver one peer's packets, and its decodes and
  // pushes must stay in order. The frame takes the counters into peers (take_voice).
  struct voice_rx {
    std::unique_ptr<cvc::opus_decoder> opus; // its Opus mic (a decoder per peer: stateful)
    std::int64_t opus_seq = -1;              // the last Opus packet's seq, for loss concealment
    double last_pts = -1.0;
    double last_wall = -1.0;
    double talk_until = 0.0;
    std::uint64_t chunks = 0;
  };
  mutable std::mutex voice_rx_mu;
  std::map<std::string, voice_rx> voice_rx_by_pid;
  bool opus_warned = false;         // said that this build cannot decode a peer's Opus mic
  bool voice_format_warned = false; // said that a peer's mic is in a format the mix is not

  std::unique_ptr<voice_monitor> monitor; // the jitter buffers' state, and their tuning
  double next_voice_log_s = 0.0;
  bool stopped = false;
  std::uint64_t tick_id = 0; // its step on the output's clock (no audio threads), 0 for none

  impl(cvc::app &a, std::shared_ptr<media_output> o, options op)
      : app(a), out(std::move(o)), opt(std::move(op)) {}

  void say(const char *line) const {
    std::fprintf(stderr, "%s: %s\n", opt.log_prefix.c_str(), line);
  }

  // ── sending ──

  // Give back P's subscriber slot: to its stream while its token still names the install it was
  // bound to (a closed or reopened stream needs none). Under pub_mu.
  void release(publisher &p) {
    const sx::stream_registry::live l = sx::stream_registry::for_app(app).find(p.token);
    if (p.sub && p.bound && l.install == p.bound)
      l.channel->unsubscribe(p.sub);
    p.sub.reset();
    p.bound = 0;
    p.last_seq = -1;
  }

  // Subscribe P to its open stream L; false (said once a token) when it takes no more
  // subscribers, with the reason in WHY. Under pub_mu.
  bool bind(publisher &p, const sx::stream_registry::live &l, std::string *why) {
    p.sub = l.channel->subscribe(p.ring ? sx::deliver_mode::ring : sx::deliver_mode::latest,
                                 p.ring ? 8 : 1);
    if (p.sub) {
      p.bound = l.install;
      p.refused.clear();
      if (p.ring && opt.audio_threads)
        hand_mic(p.sub);
      return true;
    }
    const std::string w = "stream " + p.token +
                          " takes no more subscribers: open it with expected_subscribers for " +
                          "each link and conference it is sent on" +
                          (p.ring ? std::string(", and subscriber_depth 8") : std::string());
    if (p.refused != p.token) // once a token: forward() retries it each frame
      say(w.c_str());
    p.refused = p.token;
    if (why)
      *why = w;
    return false;
  }

  void forward(double stamp, bool audio_only) {
    std::lock_guard<std::mutex> lk(pub_mu);
    auto &reg = sx::stream_registry::for_app(app);
    for (publisher &p : pubs) {
      if (audio_only && !p.ring)
        continue;
      if (p.token.empty())
        continue;
      // The mic off the frame: bound here, drained by its sender (mic_send_loop).
      const bool sender = p.ring && opt.audio_threads;
      // Its stream closed, or was opened again under its token: bound afresh, a link's only once
      // the document sends it again.
      const sx::stream_registry::live l = reg.find(p.token);
      if (p.sub && l.install != p.bound) {
        release(p);
        if (sender)
          hand_mic(nullptr);
        if (opt.link) { // a link's publishing stops with its capture
          unpublished(p);
          continue;
        }
      }
      if (!p.sub && (!l.channel || !bind(p, l, nullptr)))
        continue; // not open yet, or full
      if (sender)
        continue;
      if (p.ring) { // audio: every new chunk in order
        sx::frame_ptr f;
        while (p.sub->try_pop(f))
          if (f)
            forward_frame(p, *f, stamp);
      } else { // video: the newest frame, if it is new
        sx::frame_ptr f = p.sub->latest();
        if (f && f->seq > p.last_seq)
          forward_frame(p, *f, stamp);
      }
    }
  }

  // A link's <base>.publish.<kind>: the token it sends as KIND ("" none).
  void show_published(const publisher &p) {
    if (opt.link)
      cvc::state::instance(app)(key("publish." + p.kind)).value(p.token);
  }
  // P's stream closed: nothing more of it goes, and a camera shows as off.
  void unpublished(publisher &p) {
    p.token.clear();
    show_published(p);
    if (p.kind == "camera")
      camera_gone = true;
  }

  void forward_frame(publisher &p, const sx::frame &f, double stamp) {
    p.last_seq = f.seq;
    if (p.kind == "mic") {
      send_mic(f, now_wall, stamp);
      return;
    }
    // A camera that is off sends nothing: viewers show "camera off" from our video.off leaf.
    if (!camera_off && !camera_gone)
      send_frame(p.kind, f, stamp);
  }

  // Send our mic chunk F, captured by NOW (steady_s), stamped STAMP: in Opus where the build has
  // it, else as it is; nothing through a silence.
  void send_mic(const sx::frame &f, double now, double stamp) {
    if (mic_off.load()) { // turned off: nothing goes, and the next talk spurt starts afresh
      if (mic_opus)
        mic_opus->reset();
      return;
    }
    if (f.format.codec == "f32" && f.data && f.size >= sizeof(float)) {
      const double rms = chunk_rms(reinterpret_cast<const float *>(f.data), f.size / sizeof(float));
      // Our own voice activity, so our name lights up in the list too.
      if (rms > kTalkThreshold)
        self_talk_until.store(now + kTalkHold);
      // Silence is not sent: a chunk goes out while the voice is on or within kSendHold after it,
      // so a quiet or muted mic costs nothing (receivers mix silence for a peer with no chunks).
      if (rms > kSendThreshold)
        mic_send_until = now + kSendHold;
      if (now > mic_send_until) {
        if (mic_opus)
          mic_opus->reset(); // the next talk spurt starts afresh
        return;
      }
      if (send_opus(f, stamp))
        return;
    }
    send_frame("mic", f, stamp);
  }

  // Send F as it is, as our stream KIND, stamped STAMP.
  void send_frame(const std::string &kind, const sx::frame &f, double stamp) {
    cvc::media_frame mf;
    mf.origin_node_id = opt.pid;
    mf.stream_id = kind;
    mf.codec = f.format.codec;
    mf.width = static_cast<std::uint32_t>(f.format.w);
    mf.height = static_cast<std::uint32_t>(f.format.h);
    mf.sample_rate = static_cast<std::uint32_t>(f.format.sample_rate);
    mf.channels = static_cast<std::uint32_t>(f.format.channels);
    mf.seq = f.seq;
    mf.pts_seconds = stamp; // the common clock, not the source's pts
    mf.payload.assign(f.data, f.data + f.size);
    send_frame_out(mf);
  }

  // Send mic chunk F as Opus packets, when the build has libopus and the encoder opens at the
  // mic's rate (Opus has 8, 12, 16, 24 and 48 kHz). False: send it as f32.
  bool send_opus(const sx::frame &f, double stamp) {
    if (!cvc::opus_available() || f.format.channels <= 0)
      return false;
    if (!mic_opus || mic_opus->rate() != f.format.sample_rate ||
        mic_opus->channels() != f.format.channels)
      mic_opus = std::make_unique<cvc::opus_encoder>(f.format.sample_rate, f.format.channels,
                                                     kOpusBitrate);
    if (!mic_opus->valid())
      return false;
    const int frames = static_cast<int>(f.size / sizeof(float)) / f.format.channels;
    for (cvc::opus_packet &pk : mic_opus->encode(reinterpret_cast<const float *>(f.data), frames)) {
      cvc::media_frame mf;
      mf.origin_node_id = opt.pid;
      mf.stream_id = "mic";
      mf.codec = "opus";
      mf.sample_rate = static_cast<std::uint32_t>(f.format.sample_rate);
      mf.channels = static_cast<std::uint32_t>(f.format.channels);
      mf.seq = mic_opus_seq++; // packets, not chunks: a receiver reads a gap as a lost packet
      mf.pts_seconds = stamp;
      mf.payload = std::move(pk.bytes);
      send_frame_out(mf);
    }
    return true;
  }

  // Give the mic's sender SUB to drain (null: none). The one it had is closed, which returns its
  // pop().
  void hand_mic(std::shared_ptr<sx::subscription> sub) {
    std::shared_ptr<sx::subscription> old;
    {
      std::lock_guard<std::mutex> lk(mic_mu);
      old = std::exchange(mic_sub, sub);
    }
    mic_cv.notify_all();
    if (old && old != sub)
      old->close();
  }

  // The mic's sender: each chunk out as the producer delivers it, stamped with the clock moved on
  // from the last frame's reading (stamps never step back).
  void mic_send_loop() {
    std::unique_lock<std::mutex> lk(mic_mu);
    while (mic_run) {
      const std::shared_ptr<sx::subscription> sub = mic_sub;
      if (!sub) {
        mic_cv.wait(lk);
        continue;
      }
      lk.unlock();
      sx::frame_ptr f;
      const bool got = sub->pop(f); // until a chunk comes, or the subscription is closed
      lk.lock();
      if (!got) {
        if (mic_sub == sub)
          mic_sub.reset(); // its stream closed: wait for the next one
        continue;
      }
      if (!f || mic_sub != sub)
        continue; // handed another meanwhile: this chunk is the old stream's
      const double now = steady_s();
      const double stamp = (std::max)(mic_stamp, clock_time + (now - clock_wall));
      mic_stamp = stamp;
      lk.unlock();
      send_mic(*f, now, stamp);
      lk.lock();
    }
  }

  // Stop and join the mic's sender (idempotent): a pop() it is parked in returns once its
  // subscription is closed.
  void stop_mic_sender() {
    if (!mic_sender.joinable())
      return;
    std::shared_ptr<sx::subscription> sub;
    {
      std::lock_guard<std::mutex> lk(mic_mu);
      mic_run = false;
      sub = std::move(mic_sub);
    }
    mic_cv.notify_all();
    if (sub)
      sub->close();
    mic_sender.join();
  }

  // ── receiving ──

  // Peer PM's Opus packet M as f32, after concealment for a packet or two lost before it.
  // voice_rx_mu held.
  std::vector<float> decode_opus(voice_rx &pm, const cvc::media_frame &m) {
    const int rate = m.sample_rate > 0 ? static_cast<int>(m.sample_rate) : 48000;
    const int ch = m.channels > 0 ? static_cast<int>(m.channels) : 1;
    if (!pm.opus || pm.opus->rate() != rate || pm.opus->channels() != ch) {
      pm.opus = std::make_unique<cvc::opus_decoder>(rate, ch);
      pm.opus_seq = -1;
    }
    std::vector<float> decoded;
    if (!pm.opus->valid()) {
      if (!opus_warned)
        say("a peer's mic is Opus, and this build has no libopus to decode it: that mic is "
            "silent here");
      opus_warned = true;
      return decoded;
    }
    // A packet at or behind the last one (a duplicate, or one overtaken on an unordered lane) is
    // dropped; far behind, the sender started over (it reloaded), and its decoder does too.
    if (pm.opus_seq >= 0 && m.seq <= pm.opus_seq) {
      if (pm.opus_seq - m.seq < 50)
        return decoded;
      pm.opus = std::make_unique<cvc::opus_decoder>(rate, ch);
      pm.opus_seq = -1;
    }
    if (pm.opus_seq >= 0 && m.seq > pm.opus_seq + 1 && m.seq <= pm.opus_seq + 3)
      for (std::int64_t lost = pm.opus_seq + 1; lost < m.seq; ++lost) {
        const std::vector<float> c = pm.opus->conceal(rate / 50); // a 20 ms packet
        decoded.insert(decoded.end(), c.begin(), c.end());
      }
    pm.opus_seq = m.seq;
    const std::vector<float> d = pm.opus->decode(m.payload.data(), m.payload.size());
    decoded.insert(decoded.end(), d.begin(), d.end());
    return decoded;
  }

  // Peer M.origin_node_id's mic chunk M, arriving at NOW (steady_s): decode it and push it to that
  // peer's jitter buffer, which the device drains on its own thread. On the thread it arrives on
  // where the audio is off the frame, else from drain().
  void receive_voice(const cvc::media_frame &m, double now) {
    std::lock_guard<std::mutex> lk(voice_rx_mu);
    if (!taking.load())
      return; // stopped: stop() takes the voices out under this lock, after any push in progress
    voice_rx &rx = voice_rx_by_pid[m.origin_node_id];
    std::vector<float> pcm;
    if (m.codec == "opus") {
      pcm = decode_opus(rx, m);
    } else if (!m.payload.empty() && (m.payload.size() % sizeof(float)) == 0) {
      pcm.resize(m.payload.size() / sizeof(float));
      std::memcpy(pcm.data(), m.payload.data(), m.payload.size());
    }
    if (!pcm.empty()) {
      // A loud chunk holds the peer "talking" for kTalkHold seconds, whether or not the output
      // could open (talking works where playback does not).
      if (chunk_rms(pcm.data(), pcm.size()) > kTalkThreshold)
        rx.talk_until = now + kTalkHold;
      const int rate = m.sample_rate > 0 ? static_cast<int>(m.sample_rate) : 48000;
      const int ch = m.channels > 0 ? static_cast<int>(m.channels) : 1;
      cvc::voice_mixer &mx = out->mixer();
      if (rate == mx.rate() && ch == mx.channels()) {
        mx.push(mkey(m.origin_node_id), pcm.data(), pcm.size(), now);
      } else if (!voice_format_warned) {
        std::fprintf(stderr, "%s: a peer's mic is %d Hz x %d, the mix %d Hz x %d: not mixed\n",
                     opt.log_prefix.c_str(), rate, ch, mx.rate(), mx.channels());
        voice_format_warned = true;
      }
    }
    rx.last_pts = m.pts_seconds;
    rx.last_wall = now;
    ++rx.chunks;
  }

  // What each peer's audio did since the last frame, into peers: its talk highlight and its A/V
  // clock. The first frame with audio to play opens the output.
  void take_voice() {
    bool more = false;
    {
      std::lock_guard<std::mutex> lk(voice_rx_mu);
      for (const auto &kv : voice_rx_by_pid) {
        const voice_rx &rx = kv.second;
        peer_media &pm = peers[kv.first];
        if (rx.chunks == pm.audio_chunks)
          continue;
        more = true;
        pm.audio_chunks = rx.chunks;
        pm.last_audio_pts = rx.last_pts;
        pm.last_audio_wall = rx.last_wall;
        pm.talk_until = rx.talk_until;
        pm.has_audio = true;
      }
    }
    if (more && !out->is_open())
      out->open();
  }

  // Route each waiting peer frame: a camera frame to a pts-ordered buffer and a stream opened for
  // it, which its tile renders; a mic chunk (where the audio is on the frame) to receive_voice.
  // Then take in what each peer's audio did. AUDIO_ONLY (a browser's audio step): the mic chunks;
  // the rest wait, in order, for the frame.
  void drain(bool audio_only) {
    std::vector<cvc::media_frame> batch;
    {
      std::lock_guard<std::mutex> lk(media_mu);
      batch.swap(inbox);
    }
    std::vector<cvc::media_frame> later; // not the audio step's
    for (cvc::media_frame &m : batch) {
      if (audio_only && m.stream_id != "mic") {
        later.push_back(std::move(m));
        continue;
      }
      if (m.origin_node_id.empty() || m.origin_node_id == opt.pid)
        continue; // never play or show ourselves as a peer
      if (m.stream_id == "mic") {
        receive_voice(m, now_wall);
        continue;
      }
      peer_media &pm = peers[m.origin_node_id]; // "camera" (video)
      if (!pm.video_proxy && m.width > 0 && m.height > 0) {
        sx::stream_params p;
        p.id = "peer_" + m.origin_node_id + "_camera"; // the origin is already a safe node id
        p.format.kind = sx::frame_kind::video_raw;
        p.format.codec = m.codec.empty() ? std::string("mjpeg") : m.codec;
        p.format.w = static_cast<int>(m.width);
        p.format.h = static_cast<int>(m.height);
        p.format.stride = static_cast<int>(m.width) * 4; // a descriptor only: bytes alias on inject
        p.expected_subscribers = 1;
        pm.video_proxy = sx::stream::open(app, p);
        if (pm.video_proxy)
          cvc::state::instance(app)(key(media_key(m.origin_node_id, "camera")))
              .value(pm.video_proxy->token());
      }
      if (pm.video_proxy && m.width > 0 && m.height > 0) {
        vframe vf;
        vf.pts = m.pts_seconds;
        vf.bytes = std::make_shared<std::vector<std::uint8_t>>(std::move(m.payload));
        pm.vbuf.push_back(std::move(vf));
        while (pm.vbuf.size() > kVideoBuffered)
          pm.vbuf.pop_front();
      }
    }
    if (!later.empty()) { // ahead of what has come since
      std::lock_guard<std::mutex> lk(media_mu);
      inbox.insert(inbox.begin(), std::make_move_iterator(later.begin()),
                   std::make_move_iterator(later.end()));
    }
    take_voice();
  }

  // A link's local controls for each member, from <base>.peer.<pid>.{vol,muted} (unset: as
  // they were). arigl's conference takes its own (set_peer_controls).
  void read_link_controls() {
    for (auto &kv : peers) {
      if (cvc::state *vol = app.root().findDescendant(key("peer." + kv.first + ".vol"))) {
        try {
          const std::string v = vol->value();
          if (!v.empty())
            kv.second.volume = (std::max)(0.0f, std::stof(v));
        } catch (...) {
        }
      }
      if (cvc::state *muted = app.root().findDescendant(key("peer." + kv.first + ".muted")))
        kv.second.audio_muted = muted->value() == "1" || muted->value() == "true";
    }
  }

  void mix(const gain_fn &room_gain) {
    cvc::voice_mixer &mx = out->mixer();
    if (opt.link)
      read_link_controls();
    for (const auto &kv : peers)
      mx.set_gain(mkey(kv.first),
                  kv.second.audio_muted
                      ? 0.0f
                      : kv.second.volume * (room_gain ? room_gain(kv.first) : 1.0f));
    if (monitor) // each voice's buffer sampled, and the tuning applied
      monitor->step(mx, steady_s(), out->period_s(), out->queued_s());
    if (now_wall < next_voice_log_s)
      return;
    next_voice_log_s = now_wall + kVoiceLogS;
    for (auto &kv : peers) {
      cvc::voice_mixer::peer_stats st;
      if (!mx.stats(mkey(kv.first), st))
        continue;
      cvc::voice_mixer::peer_stats &was = kv.second.voice_logged;
      if (st.played_frames == was.played_frames)
        continue; // not heard since the last log
      const double ms_per_frame = 1000.0 / static_cast<double>(mx.rate());
      std::fprintf(
          stderr,
          "%s: voice %s: target %.0f ms, buffered %.0f ms, ran dry %llu (late %llu), "
          "trimmed %.0f ms, overflow %.0f ms in %.0f s; device %.0f ms\n",
          opt.log_prefix.c_str(), kv.first.c_str(), st.target_s * 1000.0, st.buffered_s * 1000.0,
          static_cast<unsigned long long>(st.underruns - was.underruns),
          static_cast<unsigned long long>(st.late_underruns - was.late_underruns),
          static_cast<double>(st.trimmed_frames - was.trimmed_frames) * ms_per_frame,
          static_cast<double>(st.overflow_frames - was.overflow_frames) * ms_per_frame,
          static_cast<double>(st.played_frames - was.played_frames) * ms_per_frame / 1000.0,
          out->period_s() * 1000.0);
      was = st;
    }
  }

  // A/V sync: show the newest buffered video frame the peer's audio has reached. The audio at the
  // speaker has pts (the last chunk's pts - what is queued after it); both streams were stamped
  // with the sender's one clock, so showing the frame at that pts lines the lips up with the
  // sound. With no fresh audio from a peer (none yet, or none for kAudioFreshS: a muted or cut
  // mic) the target is +inf, so the newest frame shows at once instead of waiting on an audio
  // clock that has stopped.
  void show() {
    cvc::voice_mixer &mx = out->mixer();
    const double out_s = out->period_s() + out->queued_s();
    for (auto &kv : peers) {
      peer_media &pm = kv.second;
      if (!pm.video_proxy)
        continue;
      if (pm.video_muted) { // hidden here: the tile freezes, and the backlog goes
        pm.vbuf.clear();
        continue;
      }
      // Its audio's latency: what its jitter buffer holds, and the output's (the device's buffer,
      // and what it holds queued). With no output open nothing drains the buffers, and they say
      // nothing of what is heard.
      double target = 1e18;
      if (audio_fresh(pm) && out->is_open())
        target = pm.last_audio_pts - out_s - mx.buffered_s(mkey(kv.first));
      std::shared_ptr<std::vector<std::uint8_t>> shown;
      double show_pts = pm.shown_pts;
      while (!pm.vbuf.empty() && pm.vbuf.front().pts <= target) { // every due frame; the last
        shown = pm.vbuf.front().bytes;
        show_pts = pm.vbuf.front().pts;
        pm.vbuf.pop_front();
      }
      if (shown && show_pts > pm.shown_pts) {
        pm.video_proxy->channel().publish_external(shown->data(), shown->size(), show_pts, shown);
        pm.shown_pts = show_pts;
      }
    }
  }

  // media.<pid>.talking for every participant (us too): "1" while its talk-hold lasts. Ours also
  // goes to the room as our voice.talking leaf, on change only; a peer whose audio is not fresh
  // here (the relay sends us none of it, or its mic is off) is lit by that leaf of its own
  // instead, so a peer out of earshot still lights up while it talks.
  void publish_activity(const participants_fn &others) {
    auto &st = cvc::state::instance(app);
    auto set_talk = [&](const std::string &pid, bool on) {
      st(key(media_key(pid, "talking"))).value(on ? "1" : "0");
    };
    const bool self_on = self_talk_until.load() > now_wall;
    set_talk(opt.pid, self_on);
    if (self_on != voice_talking) {
      // Forced: our tree may hold self_on already, echoed back stale by the relay's re-broadcast.
      write_participant_voice(app, opt.room, opt.pid, self_on, /*force=*/true);
      voice_talking = self_on;
    }
    // Our camera on or off, for viewers: no frames go while it is off (forward_frame), so they show
    // "camera off" from this leaf rather than our last frame.
    const bool video_off = camera_off || camera_gone;
    if (video_off != video_off_written) {
      write_participant_video_off(app, opt.room, opt.pid, video_off, /*force=*/true);
      video_off_written = video_off;
    }
    const auto lit = [&](const std::string &pid, const peer_media *pm) {
      if (pm && pm->talk_until > now_wall)
        return true;
      if (pm && audio_fresh(*pm))
        return false; // its own audio says it is quiet
      bool leaf = false;
      return read_participant_voice(app, opt.room, pid, leaf) && leaf;
    };
    for (auto &kv : peers)
      set_talk(kv.first, lit(kv.first, &kv.second));
    // Participants that have sent us no media at all (out of range since they joined).
    if (others)
      for (const std::string &pid : others())
        if (pid != opt.pid && peers.find(pid) == peers.end())
          set_talk(pid, lit(pid, nullptr));
  }
};

room_media_client::room_media_client(cvc::app &app, std::shared_ptr<media_output> out, options o)
    : _impl(std::make_unique<impl>(
          app, out ? std::move(out) : std::make_shared<media_output>(48000, 1), std::move(o))) {
  // Its data and tuning are there before the first audio.
  _impl->monitor = std::make_unique<voice_monitor>(app, _impl->opt.base);
  _impl->monitor->set_peer_prefix(_impl->mixer_prefix());
  _impl->monitor->describe();
  if (_impl->opt.audio_threads) {
    _impl->mic_run = true;
    _impl->mic_sender = std::thread([i = _impl.get()] { i->mic_send_loop(); });
  } else {
    // The audio on the page's thread: the host's one clock steps it between frames
    // (media_output::tick), as each of the page's worklet messages comes, hidden or not.
    _impl->tick_id = _impl->out->add_tick([this] { audio_tick(); });
  }
}

room_media_client::~room_media_client() { stop(); }

void room_media_client::attach(send_fn send) {
  std::lock_guard<std::mutex> lk(_impl->send_mu);
  _impl->send = std::move(send);
}

void room_media_client::detach() {
  std::lock_guard<std::mutex> lk(_impl->send_mu);
  _impl->send = nullptr;
}

void room_media_client::on_frame(const cvc::media_frame &m) {
  if (!_impl->taking.load())
    return;
  if (_impl->opt.audio_threads && m.stream_id == "mic" && !m.origin_node_id.empty() &&
      m.origin_node_id != _impl->opt.pid) {
    _impl->receive_voice(m, steady_s());
    return;
  }
  std::lock_guard<std::mutex> lk(_impl->media_mu);
  _impl->inbox.push_back(m);
}

bool room_media_client::publish(const std::string &kind, const std::string &token,
                                std::string *why) {
  std::lock_guard<std::mutex> lk(_impl->pub_mu);
  impl::publisher *p = _impl->pub(kind);
  if (!p) {
    if (why)
      *why = "a stream is sent as camera or mic";
    return false;
  }
  // The same token is left as it is while it is bound to its stream's live install, or its stream
  // is not open yet. It is bound afresh when its stream was opened again since (a capture run anew
  // on a reopened stream), or has opened and is not bound. A refused token was cleared, so it is
  // tried again.
  auto &reg = sx::stream_registry::for_app(_impl->app);
  if (token == p->token) {
    const sx::stream_registry::live l = reg.find(token);
    if (p->sub ? l.install == p->bound : !l.channel)
      return true;
  }
  // A new token, or the same one's stream to bind: bound afresh.
  if (p->ring && _impl->opt.audio_threads)
    _impl->hand_mic(nullptr);
  _impl->release(*p);
  p->token = token;
  if (p->kind == "camera")
    _impl->camera_gone = false;
  // Bound now where the stream is open, so the document learns at once when it is full; else on a
  // later forward().
  bool ok = true;
  if (!token.empty())
    if (const sx::stream_registry::live l = reg.find(token); l.channel)
      if (!_impl->bind(*p, l, why)) {
        p->token.clear(); // nothing is sent
        ok = false;
      }
  _impl->show_published(*p);
  return ok;
}

void room_media_client::set_camera_off(bool off) { _impl->camera_off = off; }

void room_media_client::set_mic_off(bool off) { _impl->mic_off = off; }

bool room_media_client::mute(const std::string &token, bool muted) {
  std::string kind;
  {
    std::lock_guard<std::mutex> lk(_impl->pub_mu);
    for (const impl::publisher &p : _impl->pubs)
      if (!token.empty() && p.token == token)
        kind = p.kind;
  }
  if (kind == "camera")
    set_camera_off(muted);
  else if (kind == "mic")
    set_mic_off(muted);
  return !kind.empty();
}

const std::string &room_media_client::base() const { return _impl->opt.base; }

void room_media_client::set_peer_controls(const std::string &pid, float volume, bool audio_muted,
                                          bool video_muted) {
  auto it = _impl->peers.find(pid);
  if (pid == _impl->opt.pid || it == _impl->peers.end())
    return;
  if (volume >= 0.0f)
    it->second.volume = volume;
  it->second.audio_muted = audio_muted;
  it->second.video_muted = video_muted;
}

void room_media_client::set_clock(double t, double wall) {
  _impl->now_wall = wall;
  std::lock_guard<std::mutex> lk(_impl->mic_mu); // the mic's sender reads them
  _impl->clock_time = t;
  _impl->clock_wall = wall;
}

void room_media_client::forward(double stamp, bool audio_only) {
  _impl->forward(stamp, audio_only);
}

void room_media_client::drain(bool audio_only) { _impl->drain(audio_only); }

void room_media_client::mix(const gain_fn &room_gain) { _impl->mix(room_gain); }

void room_media_client::show() { _impl->show(); }

void room_media_client::publish_activity(const participants_fn &others) {
  _impl->publish_activity(others);
}

void room_media_client::audio_tick() {
  impl &i = *_impl;
  i.now_wall = steady_s();
  bool stamped = false;
  double stamp = 0.0;
  {
    std::lock_guard<std::mutex> lk(i.mic_mu);
    if (i.clock_wall >= 0.0) { // a frame has stamped: the mic's stamps go on from it
      stamp = (std::max)(i.mic_stamp, i.clock_time + (i.now_wall - i.clock_wall));
      i.mic_stamp = stamp;
      stamped = true;
    }
  }
  if (stamped)
    i.forward(stamp, /*audio_only=*/true);
  i.drain(/*audio_only=*/true);
}

void room_media_client::stop() {
  impl &i = *_impl;
  if (i.stopped)
    return;
  i.stopped = true;
  if (i.tick_id) { // the clock steps it no more
    i.out->remove_tick(i.tick_id);
    i.tick_id = 0;
  }
  i.taking = false;    // the relay's frames from here on are dropped
  i.stop_mic_sender(); // it sends through the link: joined before the link goes
  {
    std::lock_guard<std::mutex> lk(i.pub_mu);
    for (impl::publisher &p : i.pubs)
      i.release(p); // its slots go back: a link opened again on the same capture takes them
  }
  detach();
  if (i.opt.link) { // its voices leave the mix, and its state goes
    cvc::voice_mixer &mx = i.out->mixer();
    {
      std::lock_guard<std::mutex> lk(i.voice_rx_mu);
      for (const auto &kv : i.voice_rx_by_pid)
        mx.remove(i.mkey(kv.first));
    }
    for (const auto &kv : i.peers)
      mx.remove(i.mkey(kv.first));
    if (cvc::state *base = i.app.root().findDescendant(i.opt.base))
      for (const char *leaf : {"media", "publish", "audio"})
        base->removeChild(leaf);
  }
  i.peers.clear(); // close the peers' camera streams
}

std::size_t room_media_client::peer_count() const { return _impl->peers.size(); }

std::uint64_t room_media_client::voice_chunks(const std::string &pid) const {
  std::lock_guard<std::mutex> lk(_impl->voice_rx_mu);
  auto it = _impl->voice_rx_by_pid.find(pid);
  return it == _impl->voice_rx_by_pid.end() ? 0 : it->second.chunks;
}

} // namespace conference
} // namespace ariadne
} // namespace cvc

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_ARIADNE_CONFERENCE_ROOM_MEDIA_H__
#define __CVC_ARIADNE_CONFERENCE_ROOM_MEDIA_H__

// A participant's audio and video on one relay link (docs/roadmap/ARIADNE_CALLS.md §3.2, CR2b),
// beside its byte streams (room_streams.h): the mic and camera it sends, and each peer's voice and
// camera it takes in. arigl's conference session keeps one for its relay.
//
//   SENDING    publish() names the local stream (stream.h, by its token) to send as this
//              participant's "camera" or "mic". Each frame, forward() sends the camera's newest
//              frame and the mic's chunks, all stamped with one clock (set_clock), so a receiver
//              can line the two up. A mic chunk goes out while its level is above a quiet room's
//              or shortly after (the send gate), in Opus where the build has libopus. Natively the
//              mic is sent from a thread of its own as it is captured (options::audio_threads), so
//              a long frame neither delays nor drops it. A camera that is off (set_camera_off)
//              sends nothing, and the room is told (video.off).
//   RECEIVING  on_frame() takes the relay's media frames, on whatever thread delivers them. A
//              peer's voice is decoded and pushed to its jitter buffer in the output's mixer
//              there (natively); its camera frames wait for the frame. drain() makes a local
//              stream for each peer's camera, named in <base>.media.<pid>.camera for a
//              stream_view, and show() puts in it the frame the peer's audio has reached.
//   STATE      under options::base: media.<pid>.camera (the peer's camera stream), media.<pid>.
//              talking ("1" while it talks; ours too), and voice_monitor's media.<pid>.jb.* and
//              audio.*. In the room's tree: our voice.talking and video.off.
//   OUTPUT     every voice plays through one media_output (below), which the host gives it: the
//              mixer, and the device the host opens on it.
//
// The host calls the per-frame steps on its frame's thread in the order they are declared here,
// and stop() before the transport whose reader calls on_frame() goes; on_frame() is safe until
// the client is destroyed.

#include <cstdint>
#include <cvc/media/media_frame.h>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
class app;
class voice_mixer;
namespace ariadne {
namespace conference {

// The one output every voice plays through: a voice_mixer, holding a jitter buffer for each peer,
// and the device the host opens on it, which pulls from the mixer at its own pace. The device is
// opened on the frame's thread once there is a voice to play; where that fails (no device) it is
// tried again with more audio. Talk and the roster do not need it.
class media_output {
public:
  struct device {
    // Open the device, pulling from MIXER on its own thread; false when there is none. PERIOD_S:
    // the device's buffer (s), the least delay its audio has; NAME: the device's, for the log.
    std::function<bool(cvc::voice_mixer &mixer, double &period_s, std::string &name)> open;
    // What the device holds queued past the mixer (s); null: nothing.
    std::function<double()> queued_s;
    // Close it: once this returns, nothing pulls from the mixer.
    std::function<void()> close;
  };
  // LOG_PREFIX begins the line it prints when the device opens.
  media_output(int rate, int channels, std::string log_prefix = "room media");
  ~media_output(); // closes the device before the mixer goes
  media_output(const media_output &) = delete;
  media_output &operator=(const media_output &) = delete;

  void set_device(device d);
  cvc::voice_mixer &mixer();
  // Open the device unless it is open; true when it is. The frame's thread.
  bool open();
  bool is_open() const { return _open; }
  double period_s() const { return _open ? _period_s : 0.0; }
  double queued_s() const;
  void close();

  // ── the audio's own clock (a browser page; ARIADNE_CALLS.md §3.2) ──
  // Where a client's audio runs on the page's thread (options::audio_threads false), it registers
  // its audio step here, and the host's one clock (arigl's web_audio::audio_clock, on every
  // worklet message) runs them all with tick(), between frames and in a hidden tab, which draws
  // almost none. On the clock's thread, a tick removed is never run after remove_tick returns.
  using tick_fn = std::function<void()>;
  std::uint64_t add_tick(tick_fn fn);
  void remove_tick(std::uint64_t id);
  // Every registered step, unless the host is inside its frame (set_in_frame): the frame runs the
  // clients' own steps, and a tick there (a page's JSPI re-entry) would interleave with them.
  void tick();
  void set_in_frame(bool in) { _in_frame = in; }
  bool in_frame() const { return _in_frame; }
  std::size_t ticks() const;
  // The host's frame as a scope: in_frame() until it ends, nested ones included.
  class frame_scope {
  public:
    explicit frame_scope(media_output *o) : _o(o), _was(o && o->in_frame()) {
      if (_o)
        _o->set_in_frame(true);
    }
    ~frame_scope() {
      if (_o)
        _o->set_in_frame(_was);
    }
    frame_scope(const frame_scope &) = delete;
    frame_scope &operator=(const frame_scope &) = delete;

  private:
    media_output *_o;
    bool _was;
  };

  // The app's one output, which every client of the app plays through: what the host installed
  // (arigl opens its device on it), or, the first time one is asked for, one with no device (ari
  // in a terminal: voices are taken in and never played).
  static void install(cvc::app &app, std::shared_ptr<media_output> out);
  static std::shared_ptr<media_output> for_app(cvc::app &app);
  // Whether APP's output has a device to play through (one the host installed with set_device):
  // the `audio.out` capability (requires.h). Asks without making the device-less one.
  static bool app_has_device(cvc::app &app);
  bool has_device() const { return static_cast<bool>(_device.open); }

private:
  std::unique_ptr<cvc::voice_mixer> _mixer;
  std::string _log_prefix;
  device _device;
  bool _open = false;
  double _period_s = 0.0;
  mutable std::mutex _tick_mu;
  std::vector<std::pair<std::uint64_t, tick_fn>> _ticks;
  std::uint64_t _next_tick = 1;
  bool _in_frame = false;
};

class room_media_client {
public:
  struct options {
    std::string base; // the state path it writes under (arigl's conference: the document's prefix)
    std::string room; // the room it is joined to, for voice.talking and video.off
    std::string pid;  // this participant: its frames' origin, and never a peer
    // The mic out and peers' voices in off the frame, as they come (natively). False: both on the
    // frame (a browser, whose transport, audio and frames share the page's thread).
    bool audio_threads = true;
    std::string log_prefix = "room media"; // what its lines on stderr begin with
    // A relay link's media (ARIADNE_CALLS.md §3.2), not arigl's conference session's:
    //   - its voices' keys in the shared mixer begin with "<base>/", so one mixer holds every
    //     link's (arigl's conference keys them by pid alone);
    //   - <base>.publish.<kind> holds the token it sends as KIND, and a stream that closes stops
    //     being sent: its key is cleared, and a camera's video.off set;
    //   - stop() takes its voices out of the mixer, and clears <base>.media, .publish and .audio.
    bool link = false;
  };
  room_media_client(cvc::app &app, std::shared_ptr<media_output> out, options o);
  ~room_media_client();
  room_media_client(const room_media_client &) = delete;
  room_media_client &operator=(const room_media_client &) = delete;

  // ── the relay link ──
  // How a frame goes out: the transport's publish_media_frame (or a lane in front of it). Until
  // attach(), and after detach(), nothing is sent.
  using send_fn = std::function<void(const cvc::media_frame &frame)>;
  void attach(send_fn send);
  // No more sends; waits for one in progress, so the transport may go once this returns.
  void detach();
  // A media frame from the relay: the transport's set_on_media callback, on any thread.
  void on_frame(const cvc::media_frame &frame);

  // ── what this participant sends ──
  // Send the local stream TOKEN as KIND ("camera" or "mic"); "" sends none. A token that changes
  // (the document opened the stream again) is bound afresh, at once where the stream is open.
  // False, with WHY, when the stream takes no more subscribers (it was opened with too few
  // expected_subscribers for every link and conference it is sent on): then nothing is sent.
  // Any thread (a document's verb).
  bool publish(const std::string &kind, const std::string &token, std::string *why = nullptr);
  // The camera turned off by its user: none of its frames are sent, and the room is told.
  void set_camera_off(bool off);
  // The mic turned off: none of its chunks are sent.
  void set_mic_off(bool off);
  // Whichever of our streams is TOKEN, off (MUTED) or on again: the camera's video.off, or the
  // mic's sending. False when TOKEN is not one it sends. Any thread.
  bool mute(const std::string &token, bool muted);
  // options::base, where its state is.
  const std::string &base() const;
  // A peer's local controls (this host's mix only): VOLUME (below 0 keeps it), whether its audio
  // is skipped, whether its video stops. A pid that has sent nothing yet is ignored.
  void set_peer_controls(const std::string &pid, float volume, bool audio_muted, bool video_muted);

  // ── each frame, on the frame's thread, in this order ──
  // The frame's time T on the clock both our streams are stamped with, read at WALL (steady
  // seconds). The mic's sender stamps from it too.
  void set_clock(double t, double wall);
  // Send our camera and mic, stamped STAMP (off the frame the mic is only bound here, and its
  // sender sends it). AUDIO_ONLY: the mic alone (a browser's audio step).
  void forward(double stamp, bool audio_only = false);
  // Peers' frames into their buffers, and what their audio did since the last frame. AUDIO_ONLY:
  // their voices alone.
  void drain(bool audio_only = false);
  // Each peer's gain in the mix: its volume times ROOM_GAIN(pid) (null: 1), 0 when muted; the
  // jitter buffers' state sampled to <base>.
  using gain_fn = std::function<float(const std::string &pid)>;
  void mix(const gain_fn &room_gain);
  // Each peer's camera advanced to the frame its audio has reached.
  void show();
  // media.<pid>.talking for us and each peer, our voice.talking and video.off to the room. OTHERS
  // (null: none) lists participants that may have sent nothing, so their own voice.talking lights
  // them.
  using participants_fn = std::function<std::vector<std::string>()>;
  void publish_activity(const participants_fn &others);
  // A browser's audio step between frames: the mic sent, and peers' voices taken in.
  void audio_tick();

  // Close every peer's camera stream, stop the mic's sender, and detach; from then on the relay's
  // frames are dropped. A link's voices leave the mixer, and its state goes. Idempotent.
  void stop();

  // Unit tests: the number of peers it has heard from, and peer PID's voice chunks taken in.
  std::size_t peer_count() const;
  std::uint64_t voice_chunks(const std::string &pid) const;

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

} // namespace conference
} // namespace ariadne
} // namespace cvc

#endif

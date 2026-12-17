/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// sandbox_players.h — a sandboxed application's players: their media decoded in its own process
// and presented in the shell (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6, SH17d-7b).
//
// A video: or audio: widget of an application that runs in a process of its own plays as any
// other does in the shell: the presenter (cvc/media/player.h make_feed_player) runs the clock on
// the shell's sound device and shows the picture due. But its feed (media_feed.h) is a SandboxFeed,
// which asks the application's process, where SandboxPlayers runs the real decoder's feed
// (ari-sandbox-media's, with FFmpeg: SH17-Q17). The shell fetches the file, as the widget's
// principal, and offers its bytes (sandbox_buffers.h); the process pulls them and decodes.
//
// The protocol: control messages on the pipe's @sandbox.<kind> paths. The shell sends:
//   player.open   {id, buffer, video, audio, box_w, box_h}   a file's bytes, opened as asked;
//   player.credit {id, epoch, pictures, sound}   the pictures and sound frames the shell took of
//                 `epoch`'s: that many more may come;
//   player.seek   {id, epoch, to}   a seek: what the process holds goes; what comes next is the new
//                 epoch's, from `to`, its credit the whole window again;
//   player.box    {id, w, h}        a new box for the pictures;
//   player.close  {id}              the player went: its decoder goes.
// The process sends:
//   player.opened  {id, duration, video, audio} or {id, error}
//   player.picture {id, epoch, pts, w, h, bytes, more}   an RGBA8 picture, in parts of at most
//                  kSandboxPlayerPart bytes, `more` while another part of it follows;
//   player.sound   {id, epoch, pts, bytes}   sound, float32 little-endian, 2 channels at 48 kHz, at
//                  most kSandboxPlayerSoundPiece frames, timed as media_feed.h's FeedSound;
//   player.end     {id, epoch}      the epoch's media ended: nothing more comes before a seek.
//
// Credit (4.6's caps): at most kSandboxPlayerPictures pictures and kSandboxPlayerSound sound frames
// of an epoch are on their way or waiting in the shell at once, and at most kSandboxPlayerFps
// pictures a second of the media's time: the process holds what it decoded past that, and decodes
// no further, until the shell takes some.
//
// The shell takes each message as if it came from the network (4's rule 2), on the pipe's reader
// thread: a picture fits the largest box it asked for since the last seek (and
// sandbox_buffer_caps()), its parts add up to its w x h x 4 bytes, it comes within the credit and
// no sooner than 1/60 s of the media's time after the last; sound comes within the credit in whole
// frames, a non-finite sample made silent; a time is finite. A message refused fails that player,
// saying why (its feed's failure(), which the presenter shows), and closes it in the process; the
// process's other players go on. A message for a player the shell does not have, or of an epoch
// before its last seek, is dropped.
//
// No state is static.
#ifndef CVC_ARIADNE_SANDBOX_PLAYERS_H
#define CVC_ARIADNE_SANDBOX_PLAYERS_H

#include <cstddef>
#include <cstdint>
#include <cvc/ariadne/media_feed.h>
#include <cvc/ariadne/media_player.h>
#include <cvc/ariadne/sandbox_buffers.h>
#include <cvc/state/state_exec/types.h>
#include <functional>
#include <memory>
#include <string>

namespace cvc::ariadne {

class SandboxProcess;
class SandboxDecodeRoute;

// The capability a sandbox process names in its Hello when it has players (ari-sandbox-media).
inline constexpr const char *kSandboxPlayersCapability = "players";
// 4.6's caps: what may wait at once of one player's pictures and sound frames, and its pictures a
// second; and the players one process may have open at once.
inline constexpr int kSandboxPlayerPictures = 6;
inline constexpr std::uint64_t kSandboxPlayerSound = media::kFeedRate; // 1 s
inline constexpr int kSandboxPlayerFps = 60;
inline constexpr std::size_t kSandboxPlayersMax = 16;
// A picture's part, and the most frames of sound one message carries (0.1 s).
inline constexpr std::size_t kSandboxPlayerPart = std::size_t{1} << 20;
inline constexpr std::uint64_t kSandboxPlayerSoundPiece = media::kFeedRate / 10;
// The most bytes of one media file the process pulls, and how long the shell waits for its open.
inline constexpr std::uint64_t kSandboxPlayerFileMax = std::uint64_t{2} << 30;
inline constexpr double kSandboxPlayerOpenWait = 120.0;

// The kinds the sandbox process takes from the shell (player.open, .credit, .seek, .box, .close),
// and those the shell takes from it (player.opened, .picture, .sound, .end).
bool sandbox_players_kind(const std::string &kind);
bool sandbox_shell_takes_player_kind(const std::string &kind);

// What a route has done.
struct SandboxPlayerStats {
  std::uint64_t opened = 0, failed = 0, pictures = 0, sounds = 0, refused = 0;
  // The most pictures, and sound frames, one player had on their way or waiting at once.
  std::uint64_t most_pictures = 0, most_sound = 0;
  std::string last_refusal;
};

// The shell's end, one per application that runs in a process of its own. Thread-safe.
class SandboxPlayerRoute {
public:
  // Its files are offered with `decodes`'s buffers, which serve its process's chunk requests.
  explicit SandboxPlayerRoute(std::shared_ptr<SandboxDecodeRoute> decodes);
  ~SandboxPlayerRoute();
  SandboxPlayerRoute(const SandboxPlayerRoute &) = delete;
  SandboxPlayerRoute &operator=(const SandboxPlayerRoute &) = delete;

  // The application's process now (null: it stopped). Its players' messages come to this route;
  // the players of the last one fail ("its sandbox process stopped").
  void set_process(const std::shared_ptr<SandboxProcess> &process);
  // A feed for a player of the application: it decodes in the process. Its open fails, saying why,
  // when no process runs or it has no players (its Hello names none), or past kSandboxPlayersMax.
  std::unique_ptr<media::MediaFeed> feed();
  // As make_player takes it (media::set_player_route), holding the route weakly: once it has gone,
  // a feed's open fails as for no process.
  static media::FeedRoute route_of(const std::shared_ptr<SandboxPlayerRoute> &route);

  // A player message from the process (sandbox_shell_takes_player_kind), on the pipe's reader
  // thread. False only for one that names no player: what it refuses of one fails that player.
  bool take(const std::string &kind, const cvc::state_exec::value_t &msg, std::string &why);

  std::size_t players() const; // feeds open now
  SandboxPlayerStats stats() const;

  struct Impl;

private:
  std::shared_ptr<Impl> m_;
};

// The sandbox process's end: each player the shell opens, its feed on a thread of its own.
// Thread-safe.
class SandboxPlayers {
public:
  using Send = std::function<bool(const cvc::state_exec::value_t &msg)>;
  using MakeFeed = std::function<std::unique_ptr<media::MediaFeed>()>;
  // `send` sends a control message to the shell; `fetch` pulls a chunk of what the shell offers;
  // `make_feed` makes the feed that decodes (make_decoder_feed in ari-sandbox-media).
  SandboxPlayers(Send send, SandboxBuffers::Fetch fetch, MakeFeed make_feed);
  // Its players stop: their feeds are cancelled and their threads joined.
  ~SandboxPlayers();
  SandboxPlayers(const SandboxPlayers &) = delete;
  SandboxPlayers &operator=(const SandboxPlayers &) = delete;

  // player.open, .credit, .seek, .box and .close: false, with why, for a malformed one (the pipe
  // then closes). An open past kSandboxPlayersMax, or one whose bytes or feed fail, is answered
  // with player.opened's error.
  bool on_control(const std::string &kind, const cvc::state_exec::value_t &msg, std::string &why);
  std::size_t running() const; // players open now

  struct Impl;

private:
  std::shared_ptr<Impl> m_;
};

} // namespace cvc::ariadne

#endif // CVC_ARIADNE_SANDBOX_PLAYERS_H

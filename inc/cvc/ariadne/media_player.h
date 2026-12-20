#ifndef CVC_ARIADNE_MEDIA_PLAYER_H
#define CVC_ARIADNE_MEDIA_PLAYER_H

// Ariadne media players (docs/ARIADNE.md §5.13; design: docs/roadmap/ARIADNE_MEDIA.md §4) — what
// plays a `video:` or `audio:` widget's source. The core (here, no dependencies) owns the widget,
// its controls, its state machine and its state keys; a HOST registers the thing that decodes and
// plays, behind the Player interface:
//   - cvcMedia's FFmpeg + SDL3 player (cvc/media/player.h: register_ariadne_player), which
//   ari-media
//     and arigl register;
//   - the browser's own <video> / <audio> elements in a wasm page.
// A host with neither (the lean ari) has no factory, and its players say `unsupported`, with an
// "Open" action that hands the URL to the user's browser where the host can.
//
// Over SSH, sound would come out of the REMOTE machine's speakers. So when the process runs in an
// SSH session (SSH_CONNECTION, SSH_CLIENT or SSH_TTY set) the default policy plays nothing: players
// say `remote` and offer "Open" instead. A host flag (`--media-play always|never|auto`) sets it.

#include <cvc/ariadne/media_feed.h>
#include <cvc/image/image.h>
#include <functional>
#include <memory>
#include <string>

namespace cvc {
class app;
namespace ariadne {
namespace media {

// A player's states, as the widget's state key shows them.
enum class PlayerState {
  Idle,       // nothing to play (no src)
  Loading,    // fetching / opening the source
  Ready,      // opened, not started (its first frame, or the poster, shows)
  Playing,    //
  Paused,     //
  Ended,      // played to the end (not looping)
  Failed,     // could not fetch, open or decode (error says why)
  Remote,     // not played here: an SSH session, or the host's policy (`--media-play never`)
  Unsupported // this host has no player (the lean ari)
};
const char *player_state_name(PlayerState s); // "idle", "loading", ... "unsupported"

// SH17d-7b: what makes the feed (media_feed.h) for a player whose widget's application runs in a
// sandbox process of its own: one that decodes there (sandbox_players.h SandboxPlayerRoute).
using FeedRoute = std::function<std::unique_ptr<MediaFeed>()>;

// What a player is asked to play.
struct PlayerSource {
  // The app whose network and resolver fetch the source (fetch_bytes). make_player sets it.
  cvc::app *app = nullptr;
  std::string uri;
  std::string auth;  // a host credential NAME for an http(s) source ("" = none)
  std::string base;  // the directory a relative file:// URI resolves against
  bool video = true; // a video: widget (false: audio:, no picture wanted)
  int frame_w = 0;   // the picture's box in px (frames are scaled to fit it)
  int frame_h = 0;
  bool loop = false;
  bool muted = false;
  bool audio = true; // false: a silent picture (a decorative video): open no sound device at all
  // The scope of the widget that plays it: an http(s) source is fetched as its principal
  // (media.h fetch_bytes; docs/roadmap/ARIADNE_SHELL.md 4.12). "" = the launcher's.
  std::string scope;
  // A link the user typed (the shell's main window, ARIADNE_SHELL.md 4.14): fetched past the
  // allowlists with no credential, as media.h's ImageRequest::user_link.
  bool user_link = false;
  // SH17d-7b: where the widget's application runs in a process of its own, what makes the feed
  // that decodes there (make_player sets it from the scope's route, set_player_route). A factory
  // given one presents that feed, or fails the player: it never decodes the media here instead.
  FeedRoute feed;
};

// One source being played. Created by a PlayerFactory, driven from the frame thread: every method
// is called there and returns at once (a player decodes on its own thread, or the browser does).
class Player {
public:
  virtual ~Player() = default;
  virtual void play() = 0;
  virtual void pause() = 0;
  virtual void seek(double seconds) = 0;
  virtual void set_muted(bool muted) = 0;
  virtual PlayerState state() const = 0; // Loading, Ready, Playing, Paused, Ended or Failed
  virtual double position() const = 0;   // seconds
  virtual double duration() const = 0;   // seconds; 0 when not known (yet)
  virtual std::string error() const = 0; // why it Failed; never a token
  // What keeps its picture from showing though it hasn't Failed, in a few words for its box: a
  // browser waiting for a tap to start it, frames that read back blank. "" when nothing does.
  virtual std::string notice() const { return std::string(); }
  // The picture to show now (RGBA), when it is a newer one than `gen` (then `gen` moves to it);
  // false when there is none or it has not changed.
  virtual bool frame(cvc::image &out, long &gen) = 0;
  // A new box for the picture, in px (the fullscreen view's, and back): the frames from now on fit
  // it. Default: the box it was made with stays.
  virtual void set_frame_box(int w, int h) {
    (void)w;
    (void)h;
  }
  // Start again at the end, or stop there (the Loop box, <bind>.loop). Default: as it was made.
  virtual void set_loop(bool loop) { (void)loop; }
};

using PlayerFactory = std::function<std::unique_ptr<Player>(const PlayerSource &src)>;

// Register `app`'s player (replacing any). Null removes it. Call at setup; another app's
// documents don't use it.
void register_player_factory(cvc::app &app, PlayerFactory factory);
bool have_player_factory(cvc::app &app);
// A new player for `src` from `app`'s factory; null when there is none. Its source's `feed` is the
// route of the innermost scope with one (set_player_route) that src.scope is or is under.
std::unique_ptr<Player> make_player(cvc::app &app, const PlayerSource &src);
// SH17d-7b the players of widgets at `scope`, or under it, decode where `route` says (a sandbox
// process's, SandboxPlayerRoute::route_of). The Runtime sets one as a mount's process starts,
// beside its decode routes; an empty route forgets it. Thread-safe, per app.
void set_player_route(cvc::app &app, const std::string &scope, FeedRoute route);
// The route for a widget at `scope` (empty: none, it decodes here).
FeedRoute player_route(cvc::app &app, const std::string &scope);

// In a browser build (ari.html, arigl-web): register the page's own <video> / <audio> elements as
// `app`'s player (media_browser.cpp), the policy and credentials decided in C++ before the element
// sees a URL, a token or bytes. Returns false, registering nothing, off the browser.
bool register_browser_player(cvc::app &app);
// The player register_browser_player registers, for `src`. A sandboxed widget's source (its scope
// runs as file: or remote:, ARIADNE_SHELL.md 4.12) must be a URI it may read in a format on the
// list, and its local bytes an MP4's by their signature; else the player fails, saying why. Off the
// browser it makes the same checks and then fails, "not a browser" (what a test sees).
std::unique_ptr<Player> make_browser_player(const PlayerSource &src);

// Whether `app`'s players may play here. Auto: yes, except in an SSH session (the sound would play
// on the remote machine); Always: yes; Never: no. Each app has its own (Auto to start).
enum class PlayPolicy { Auto, Always, Never };
void set_play_policy(cvc::app &app, PlayPolicy policy);
PlayPolicy play_policy(cvc::app &app);
bool parse_play_policy(const std::string &s, PlayPolicy &out); // "auto" | "always" | "never"
// Whether this process runs in an SSH session (SSH_CONNECTION, SSH_CLIENT or SSH_TTY is set).
bool in_ssh_session();
// Whether `app`'s player may play now, by its policy and the session.
bool may_play_here(cvc::app &app);

// "m:ss" (or "h:mm:ss"), for the controls' time line. Negative or unknown: "-:--".
std::string format_time(double seconds);

} // namespace media
} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_MEDIA_PLAYER_H

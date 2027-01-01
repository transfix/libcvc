#ifndef CVC_ARIADNE_ARENA_HOST_H
#define CVC_ARIADNE_ARENA_HOST_H

// A document's arena, played alone (docs/roadmap/ARIADNE_CANVAS_CV10.md 6.10): one arena_world
// under a server holon of this host's own, with the user as participant "you" of a room of one on
// the app. The same path as a room on a relay (intents, seat and pause requests, server_pump),
// with no network and no prediction.
//
// It knows an app and a document's scope, and no Runtime: AppRuntime runs one for the outermost
// document and for each mounted document with an arena, and a sandboxed application's process runs
// the same class (sandbox_programs.h). What it reads of the user is what its scope has
// (arena_player.h); the Runtime decides whose scope gets it.
//
// - It plays only while the scope takes input: when that ends it proposes a zero intent at once
//   and pauses the game, and resumes it (a 1 s countdown) when it comes back, unless the player
//   had paused it. With nobody seated (bots) nothing pauses.
// - One game: a document that starts again gets a new host. What it needs is there when it is
//   made: the document's `state:` seeds, and its hand-made levels (read_arena_levels).
// - One thread: the one that calls frame(). No statics; two apps play their own games.

#include <cvc/ariadne/arena_picture.h>
#include <cvc/ariadne/arena_player.h>
#include <cvc/ariadne/arena_spec.h>
#include <cvc/ariadne/holon.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

class arena_host {
public:
  struct options {
    std::string scope; // the document's state prefix; empty at the root
    // The room it would like: "local" for the outermost document, unless the host keeps that one
    // (AppRuntime::keep_local_room). Empty, or somebody is in it: one named after the scope.
    std::string room;
    std::vector<arena::level> levels;              // the hand-made ones; empty: the generator's
    std::function<void(const std::string &)> warn; // a line for the user; may be empty
  };
  // Null, saying why, when the kernel refuses the spec's rules.
  static std::unique_ptr<arena_host> make(cvc::app &app, std::shared_ptr<const arena_spec> spec,
                                          options opt, std::string *why = nullptr);
  // Leaves the room and removes what it kept there. The document's leaves stay as they are.
  ~arena_host();
  arena_host(const arena_host &) = delete;
  arena_host &operator=(const arena_host &) = delete;

  // One frame, `dt` seconds after the last (0 or more): reads the input, steps the game by the
  // whole quanta due, at most half a second of them (the rest is dropped), and draws. The first
  // one starts the game, one quantum of it, whatever `dt` is. A game that throws stops for good,
  // with one warning.
  void frame(double dt);

  // Whether the user's keys are the game's: the scope takes input, the game runs, and a player can
  // have a seat (bots: does not hold them all), in attract too, where launch starts it. A host's
  // own keys (a camera's) rest while it is so.
  bool reads_input() const { return _reads; }
  const std::string &room() const { return _room; }
  const std::string &scope() const { return _opt.scope; }
  // The game; null once it has stopped.
  const arena_world *game() const { return _game.get(); }
  const arena_picture &picture() const { return *_picture; }

private:
  arena_host(cvc::app &app, std::shared_ptr<const arena_spec> spec, options opt);
  void stop(); // the game is over for good: leaves the room, once
  void play(double dt);
  void pump(double dt);
  void propose(const avatar_intent &intent);
  void ask_pause(bool want); // when it is not what was asked last
  void draw(const arena_player::input &in);

  cvc::app &_app;
  std::shared_ptr<const arena_spec> _spec;
  options _opt;
  std::string _room;
  // In this order: the holon steps the game, so it goes first.
  std::unique_ptr<arena_world> _game;
  std::unique_ptr<holon> _holon;
  std::unique_ptr<arena_player> _player;
  std::unique_ptr<arena_picture> _picture;
  bool _playable = false;      // a player can have a seat: bots: does not hold every one
  bool _started = false;       // the first frame was
  bool _asked = false;         // for a seat, not yet given
  bool _player_paused = false; // the player wants it paused, whatever the scope takes
  bool _pause_asked = false;   // what the game was last asked
  bool _reads = false;
};

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_ARENA_HOST_H

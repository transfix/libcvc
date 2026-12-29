#ifndef CVC_ARIADNE_ARENA_PLAYER_H
#define CVC_ARIADNE_ARENA_PLAYER_H

// One local player of an arena (docs/roadmap/ARIADNE_CANVAS_CV10.md 5.1, 5.4, 5.7): the held keys
// and gamepad readings a document's scope has, through the `paddle` scheme as the user bound it,
// to an avatar_intent for the room: `steer` in whole 64ths, positive to the left, and `jump` for
// launch, held. It reads state and proposes nothing itself; arena_host writes what it returns.
//
// The leaves, in the scope: ariadne.input.on, ariadne.input.keys, ariadne.input.pads.<n-1>,
// arena.controls.l<n>.keys.<action> and arena.controls.l<n>.pad.<action>.

#include <cvc/ariadne/avatar_sim.h> // avatar_intent
#include <cvc/ariadne/control_bindings.h>
#include <cvc/ariadne/keys.h> // KeyBinding
#include <map>
#include <set>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

// Launch is proposed held for at least this long after a press, so that a press and its release
// between two pumps of a room are not lost (design 5.7).
inline constexpr double kArenaLaunchLatchS = 0.1;

class arena_player {
public:
  struct options {
    std::string scope;        // the document's state prefix
    int number = 1;           // local player 1 to 4: its bindings and its gamepad's slot
    double heartbeat_s = 0.0; // a room on a relay: propose at least this often (0.5); 0: never
  };
  arena_player(cvc::app &app, options opt);

  struct input {
    avatar_intent intent; // steer (a whole number of 64ths) and jump; nothing else set
    bool propose = false; // it differs from the last one proposed, or the heartbeat is due
    bool on = false;      // the scope takes the user's input (ariadne.input.on is "1")
    bool launch = false;  // launch went down this frame
    bool pause = false;   // pause went down this frame
  };
  // One frame, `dt` seconds after the last. While the scope does not take input the intent is
  // zero, and an action that is down when it does again counts only once it has been let go.
  //
  // `launch_starts`: launch starts a game now, and launches nothing (nobody is seated yet, or the
  // game is over). Its press shows in `launch`, `intent.jump` stays false, and while it is held it
  // does nothing more, in the new game too.
  input update(double dt, bool launch_starts = false);

private:
  cvc::app &_app;
  options _opt;
  control_scheme _defaults;
  control_resolver _resolver;
  std::string _keys_text;      // the list as last parsed
  std::set<std::string> _held; // canonical names
  std::string _pad_text;
  std::map<std::string, double> _pad;
  bool _on = false;
  // By the scheme's order. An action is down while one of its own keys is held, or its gamepad
  // reading past the binding's dead zone is above 0 (left and right: a share of the speed) or
  // above a half (launch and pause: a button, which a trigger or a stick at rest does not press).
  std::vector<bool> _down;
  std::vector<bool> _stale; // down when the scope began to take input: not ours until let go
  bool _spent = false;      // the press now held started a game
  double _latch_left = 0.0;
  bool _proposed_any = false;
  double _steer = 0.0; // as last proposed
  bool _jump = false;
  double _since_proposed = 0.0;
};

// The Controls window's rows for local player `number`: left, right, launch, pause, with the
// scheme's defaults (players 2 to 4 start with the gamepad's alone: the keyboard is the first
// player's), kept in the document's scope (design 5.5). `group` is their heading.
std::vector<KeyBinding> arena_key_bindings(int number, const std::string &group);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_ARENA_PLAYER_H

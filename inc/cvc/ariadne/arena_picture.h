#ifndef CVC_ARIADNE_ARENA_PICTURE_H
#define CVC_ARIADNE_ARENA_PICTURE_H

// An arena's game as a canvas document's leaves (docs/roadmap/ARIADNE_CANVAS_CV10.md 8.2, 8.7,
// 10.2): the shapes `arena: draw:` names, and arena.status.*. Only geometry, sizes, frames,
// alphas, visibility and text: how a shape looks is the document's. Each leaf is written as text,
// free of the locale, only when it changes, so a still or a paused game writes nothing. One
// picture is one game's: a host that starts another makes a new one, which writes everything.

#include <cstdint>
#include <cvc/ariadne/arena.h>
#include <cvc/ariadne/arena_spec.h>
#include <map>
#include <string>

namespace cvc {
class app;
namespace ariadne {

class arena_picture {
public:
  // Draws what `draw` names under `scope`.
  arena_picture(cvc::app &app, std::string scope, arena_draw_spec draw);

  struct frame {
    const arena::rules *rules = nullptr;                  // built
    const arena::state *before = nullptr, *now = nullptr; // drawn between, at `alpha`
    double alpha = 1.0;
    int seat = 0;                     // the user's, 0 for none
    bool on = false;                  // the document takes the user's input
    bool player_paused = false;       // the user paused it (not the host, for want of input)
    std::string seats[arena::kSeats]; // arena.status.seats.s1.. (arena_world::seat_text)
  };
  void draw(const frame &f);
  // Leaf writes since it was made: what the tests bound (design 10.2).
  std::uint64_t writes() const { return _writes; }

private:
  void put(const std::string &path, std::string text);
  void draw_bricks(const frame &f);
  void draw_paddles(const frame &f);
  void draw_balls(const frame &f);
  void draw_text(const frame &f);
  void draw_status(const frame &f);

  cvc::app &_app;
  std::string _scope, _shapes; // <scope>, <scope>.<bind>.shapes (empty: not drawn)
  arena_draw_spec _draw;
  std::map<std::string, std::string> _written; // by whole path
  std::uint32_t _level_drawn = 0;              // whose tones and digest these are
  arena::level _level;
  // The hit flash: a rise of a seat's returns starts it, and it runs down in game ticks, so it
  // stands still while the game is paused.
  std::uint64_t _tick = 0;
  std::uint32_t _returns[arena::kSeats] = {};
  std::uint64_t _flash_left[arena::kSeats] = {};
  std::uint64_t _writes = 0;
};

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_ARENA_PICTURE_H

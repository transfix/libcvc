// TermEvent: one terminal input event, toolkit-neutral (FtxuiBackend, scripted input).
#pragma once

#include <string>

namespace cvc {
namespace ariadne {

// One terminal input event, toolkit-neutral. run() translates FTXUI's events into these; a test or
// a non-FTXUI driver builds them directly and hands them to FtxuiBackend::feed().
struct TermEvent {
  enum class Kind {
    Key,   // a named key ("Tab", "Return", ...) or a Ctrl / Alt chord on a letter
    Text,  // one printable UTF-8 character
    Mouse, // a pointer event at a cell
  };
  enum class Mouse { Press, Release, Move, WheelUp, WheelDown };

  Kind kind = Kind::Key;
  // Key: the key name, in the vocabulary SDL uses so a forwarded key reads the same in an on_key
  // handler under either backend — "Tab", "Return", "Escape", "Space", "Backspace", "Delete",
  // "Left", "Right", "Up", "Down", "Home", "End", "PageUp", "PageDown", "F1".."F12", or an
  // upper-case letter / digit for a chord. Text: the key the character came from ("A" for 'a',
  // "Space" for ' ').
  std::string key;
  std::string text; // Text: the character itself
  bool shift = false, ctrl = false, alt = false;

  Mouse mouse = Mouse::Press;
  int button = 1;   // Mouse: 1 left, 2 middle, 3 right; 0 for a move with no button held
  int x = 0, y = 0; // Mouse: 0-based cell column / row from the screen's top-left

  static TermEvent key_event(std::string name, bool shift = false, bool ctrl = false,
                             bool alt = false);
  static TermEvent text_event(std::string utf8);
  static TermEvent mouse_event(Mouse m, int x, int y, int button = 1);
};

} // namespace ariadne
} // namespace cvc

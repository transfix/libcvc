// Scripted input for a headless Ariadne run (docs/ARIADNE.md §13, "Scripted input"): a list of
// steps that press keys, type text, click, hover or turn the wheel over a widget (by its id:), over
// drawn text or at a cell, wait for a condition or a number of frames, and run programs. `ari test`
// plays one for a tests: case written as a list, and `ari snapshot --input FILE` plays one after
// its frames. A step's events go where a terminal's go (FtxuiBackend::deliver): to the UI first,
// then what it does not use to the document's on_key / on_pointer.
#pragma once

#include <chrono>
#include <cstddef>
#include <cvc/ariadne/term_event.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace YAML {
class Node;
}

namespace cvc {
namespace ariadne {

// Where a pointer step lands, or what a wait looks for.
struct InputTarget {
  enum class By {
    Id,   // the widget whose id: is `what` (FtxuiBackend::find_widget)
    Text, // the first place `what` is drawn, row by row (FtxuiBackend::find_text)
    Cell, // the cell at x, y
  };
  By by = By::Id;
  std::string what;
  int x = 0, y = 0; // Cell: 0-based column and row from the screen's top-left
};

// One step of a script.
struct InputStep {
  enum class Kind {
    Key,   // `events`: the keys, one a frame (a `key:` list is one step)
    Type,  // `events`: one per character, all delivered in the step's frame
    Click, // the button pressed and released at `target`
    Hover, // the pointer moved to `target`, no button held
    Wheel, // `wheel` notches of the wheel at `target`: up when > 0, down when < 0
    Wait,  // until `until` holds, checked on each frame drawn
    Run,   // `source` run as a tests: program; the next step waits until it ends
  };
  enum class Until {
    Frames, // `frames` more frames have been drawn
    Expr,   // the read-lane expression `source` is truthy (as a visible_when: is)
    Text,   // `target`'s text is drawn
    Gone,   // `target`'s text is not drawn
    Widget, // the widget `target` names is drawn, on the screen
  };
  Kind kind = Kind::Key;
  std::vector<TermEvent> events;
  InputTarget target;
  int button = 1; // Click: 1 left, 2 middle, 3 right
  int wheel = 0;
  Until until = Until::Frames;
  int frames = 0;
  std::string source;
  // Seconds a wait (but a frame count), or a pointer step looking for its target, may take: 0 for
  // kDefaultInputWaitSeconds.
  double timeout = 0;
  std::string text; // the step as written, for a report: `wait: {text: Open card}`
};

struct InputScript {
  std::vector<InputStep> steps;
};

// How long a wait, or a pointer step looking for its target, waits when its step gives no
// timeout:.
inline constexpr double kDefaultInputWaitSeconds = 10.0;

// A script from YAML: a sequence of steps (docs/ARIADNE.md §13). False, with `error` naming the
// step (1-based) and what is wrong, when one is malformed; `out` is then unchanged. Without
// yaml-cpp, always false.
bool parse_input_script(const std::string &yaml, InputScript &out, std::string &error);
bool parse_input_script(const YAML::Node &steps, InputScript &out, std::string &error);

// How a report names `step`, a map of one key (InputStep::text): its key and its value in YAML's
// flow style, `wait: {text: Open card}`, but `run` for a run: step, whose program may be long.
// Without yaml-cpp, "".
std::string input_step_text(const YAML::Node &step);

// The event a terminal reports for the key a script names: a key name ("Tab", "Return" or
// "Enter", "Escape" or "Esc", "Space", "Backspace", "Delete", "Insert", "Left", "Right", "Up",
// "Down", "Home", "End", "PageUp", "PageDown", "F1".."F12", "Menu"), or one character, after any
// of "Shift+", "Ctrl+" and "Alt+". A character alone (`o`, `A`, `?`) and "Space" come as typed
// text, as a terminal sends them; with Ctrl or Alt a letter or digit is a chord on its upper-case
// name. False for a name it does not know.
bool parse_key(const std::string &name, TermEvent &out);

// What an InputPlayer needs from the host running the document. `run` may be empty when no step
// is a run:, `predicate` when no wait is an expression.
struct InputHost {
  // One event, as the host's own loop delivers what it reads (FtxuiBackend::deliver).
  std::function<void(const TermEvent &)> deliver;
  // Where an Id or Text target is in the frame drawn last; false when it is not drawn.
  std::function<bool(const InputTarget &, int &x, int &y)> locate;
  // A read-lane predicate against the document (Runtime::eval_predicate).
  std::function<bool(const std::string &)> predicate;
  // Run a program as a tests: case runs; `done` gets "" when it finished, else why not.
  std::function<void(const std::string &, std::function<void(const std::string &)>)> run;
};

// Plays a script a step a frame. The host draws a frame (its drain, then its layout) and calls
// advance(), which looks at that frame and either delivers the next step's events (the next
// frame's drain and walk act on them) or keeps waiting. Waits that already hold, and a run: that
// has ended, let the step after them go in the same frame.
class InputPlayer {
public:
  enum class State { Running, Done, Failed };

  InputPlayer(InputScript script, InputHost host);
  State advance();
  State state() const { return state_; }
  // The step running (0-based); the script's size once done.
  std::size_t step() const { return at_; }
  const InputScript &script() const { return script_; }
  // Failed: which step and why: "step 3, wait: {text: Open card}: not drawn after 10 s".
  const std::string &failure() const { return failure_; }
  // "step 3, wait: {text: Open card}": the step running, for a timeout's report.
  std::string where() const;

private:
  State fail(const std::string &why);
  void next();
  bool find(const InputTarget &t, int &x, int &y) const;

  InputScript script_;
  InputHost host_;
  State state_ = State::Running;
  std::size_t at_ = 0;
  bool started_ = false; // the step at_ has begun
  std::size_t sub_ = 0;  // Key: its next key
  std::chrono::steady_clock::time_point since_;
  int frames_ = 0;
  struct Ran { // a run: step's program, shared with its done callback
    bool ended = false;
    std::string how;
  };
  std::shared_ptr<Ran> ran_;
  std::string failure_;
};

} // namespace ariadne
} // namespace cvc

// Scripted input for a headless Ariadne run — see inc/cvc/ariadne/input_script.h.

#include <cvc/ariadne/input_script.h>

#ifdef CVC_ARIADNE_HAVE_YAML
#include <yaml-cpp/yaml.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <initializer_list>
#include <utility>

namespace cvc {
namespace ariadne {

namespace {

std::string lower(std::string s) {
  for (char &c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// The length of the UTF-8 sequence a lead byte starts.
std::size_t utf8_len(unsigned char c) {
  return c < 0x80             ? 1
         : (c & 0xE0) == 0xC0 ? 2
         : (c & 0xF0) == 0xE0 ? 3
         : (c & 0xF8) == 0xF0 ? 4
                              : 1;
}

// The key names a terminal reports (TermEvent::key), by the name a script may give them.
struct Named {
  const char *name;
  const char *key;
};
constexpr Named kKeys[] = {
    {"tab", "Tab"},           {"return", "Return"}, {"enter", "Return"},
    {"escape", "Escape"},     {"esc", "Escape"},    {"backspace", "Backspace"},
    {"delete", "Delete"},     {"insert", "Insert"}, {"left", "Left"},
    {"right", "Right"},       {"up", "Up"},         {"down", "Down"},
    {"home", "Home"},         {"end", "End"},       {"pageup", "PageUp"},
    {"pagedown", "PageDown"}, {"menu", "Menu"},
};

} // namespace

bool parse_key(const std::string &name, TermEvent &out) {
  bool shift = false, ctrl = false, alt = false;
  std::string rest = name;
  for (;;) { // the modifiers in front, each ending in '+' ("+" alone is the key itself)
    const std::size_t plus = rest.find('+');
    if (plus == std::string::npos || plus == 0 || plus + 1 >= rest.size())
      break;
    const std::string mod = lower(rest.substr(0, plus));
    if (mod == "shift")
      shift = true;
    else if (mod == "ctrl" || mod == "control")
      ctrl = true;
    else if (mod == "alt" || mod == "meta")
      alt = true;
    else
      return false;
    rest.erase(0, plus + 1);
  }
  if (rest.empty())
    return false;
  const std::string l = lower(rest);
  if (l == "space") {
    out =
        ctrl || alt ? TermEvent::key_event("Space", shift, ctrl, alt) : TermEvent::text_event(" ");
    return true;
  }
  for (const Named &k : kKeys)
    if (l == k.name) {
      out = TermEvent::key_event(k.key, shift, ctrl, alt);
      return true;
    }
  if (l.size() >= 2 && l.size() <= 3 && l[0] == 'f' &&
      std::all_of(l.begin() + 1, l.end(), [](char c) { return c >= '0' && c <= '9'; })) {
    const int n = std::atoi(l.c_str() + 1);
    if (n < 1 || n > 12)
      return false;
    out = TermEvent::key_event("F" + std::to_string(n), shift, ctrl, alt);
    return true;
  }
  if (utf8_len(static_cast<unsigned char>(rest[0])) != rest.size())
    return false; // not one character
  if (ctrl || alt) {
    // A chord: Ctrl on a letter (the terminal's Ctrl-A .. Ctrl-Z), Alt on a printable ASCII
    // character, named upper-case as translate() names them.
    const char c = rest[0];
    if (rest.size() != 1 || c <= 32 || c >= 127 ||
        (ctrl && !std::isalpha(static_cast<unsigned char>(c))))
      return false;
    out = TermEvent::key_event(
        std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(c)))), shift, ctrl,
        alt);
    return true;
  }
  out = TermEvent::text_event(rest); // the character says its case: `A`, not Shift+a
  return true;
}

#ifdef CVC_ARIADNE_HAVE_YAML

namespace {

// A step's value as written, on one line, for a report.
std::string flow(const YAML::Node &n) {
  YAML::Emitter e;
  e << YAML::Flow << n;
  return e.good() ? std::string(e.c_str()) : std::string("...");
}

bool scalar(const YAML::Node &n, std::string &out) {
  if (!n || !n.IsScalar())
    return false;
  out = n.Scalar();
  return true;
}

bool integer(const YAML::Node &n, int &out) {
  std::string s;
  if (!scalar(n, s) || s.empty())
    return false;
  char *end = nullptr;
  const long v = std::strtol(s.c_str(), &end, 10);
  if (*end != '\0')
    return false;
  out = static_cast<int>(v);
  return true;
}

bool seconds(const YAML::Node &n, double &out) {
  std::string s;
  if (!scalar(n, s) || s.empty())
    return false;
  char *end = nullptr;
  const double v = std::strtod(s.c_str(), &end);
  if (*end != '\0' || !(v > 0))
    return false;
  out = v;
  return true;
}

// The keys a map may hold, else `why` names the first it may not.
bool only(const YAML::Node &m, std::initializer_list<const char *> keys, std::string &why) {
  for (const auto &kv : m) {
    const std::string k = kv.first.IsScalar() ? kv.first.Scalar() : std::string("?");
    if (std::none_of(keys.begin(), keys.end(), [&](const char *a) { return k == a; })) {
      why = "'" + k + "' is not one of its keys";
      return false;
    }
  }
  return true;
}

// A target: a widget's id (a string), a cell ([column, row]), or a map with one of id:, text:,
// cell:. `options` names the other keys the map may hold.
bool parse_target(const YAML::Node &n, InputTarget &t, std::string &why) {
  std::string s;
  if (scalar(n, s)) {
    if (s.empty()) {
      why = "the widget's id is empty";
      return false;
    }
    t.by = InputTarget::By::Id;
    t.what = s;
    return true;
  }
  const auto cell = [&](const YAML::Node &c) {
    if (!c.IsSequence() || c.size() != 2 || !integer(c[0], t.x) || !integer(c[1], t.y) || t.x < 0 ||
        t.y < 0) {
      why = "a cell is [column, row], two whole numbers from 0";
      return false;
    }
    t.by = InputTarget::By::Cell;
    return true;
  };
  if (n.IsSequence())
    return cell(n);
  if (!n.IsMap()) {
    why = "a target is a widget's id, [column, row], or {id:}, {text:} or {cell:}";
    return false;
  }
  int given = 0;
  if (const YAML::Node id = n["id"]) {
    ++given;
    if (!scalar(id, t.what) || t.what.empty()) {
      why = "id: is a widget's id";
      return false;
    }
    t.by = InputTarget::By::Id;
  }
  if (const YAML::Node text = n["text"]) {
    ++given;
    if (!scalar(text, t.what) || t.what.empty()) {
      why = "text: is the text to find on the screen";
      return false;
    }
    t.by = InputTarget::By::Text;
  }
  if (const YAML::Node c = n["cell"]) {
    ++given;
    if (!cell(c))
      return false;
  }
  if (given != 1) {
    why = "a target has one of id:, text: or cell:";
    return false;
  }
  return true;
}

bool parse_timeout(const YAML::Node &n, double &out, std::string &why) {
  if (!n.IsMap() || !n["timeout"])
    return true;
  if (!seconds(n["timeout"], out)) {
    why = "timeout: is seconds, more than 0";
    return false;
  }
  return true;
}

constexpr const char *kKinds = "key, type, click, hover, wheel, wait or run";

// One step of the script (a map of one key) into `out`.
bool parse_step(const YAML::Node &n, std::vector<InputStep> &out, std::string &why) {
  if (!n.IsMap() || n.size() != 1) {
    why = std::string("a step is a map of one key: ") + kKinds;
    return false;
  }
  const std::string kind = n.begin()->first.IsScalar() ? n.begin()->first.Scalar() : "";
  const YAML::Node v = n.begin()->second;
  InputStep s;
  s.text = input_step_text(n);
  if (kind == "key") {
    std::vector<std::string> names;
    std::string one;
    if (scalar(v, one)) {
      names.push_back(one);
    } else if (v.IsSequence() && v.size() > 0) {
      for (const YAML::Node &k : v) {
        if (!scalar(k, one)) {
          why = "key: is a key's name, or a list of them";
          return false;
        }
        names.push_back(one);
      }
    } else {
      why = "key: is a key's name, or a list of them";
      return false;
    }
    s.kind = InputStep::Kind::Key;
    for (const std::string &name : names) {
      TermEvent ev;
      if (!parse_key(name, ev)) {
        why = "'" + name + "' is not a key (Tab, Return, Escape, Shift+F10, Ctrl+S, a, ...)";
        return false;
      }
      s.events.push_back(std::move(ev));
    }
    out.push_back(std::move(s));
    return true;
  }
  if (kind == "type") {
    std::string text;
    if (!scalar(v, text) || text.empty()) {
      why = "type: is the text to type";
      return false;
    }
    s.kind = InputStep::Kind::Type;
    for (std::size_t i = 0; i < text.size();) {
      const std::size_t len =
          std::min(utf8_len(static_cast<unsigned char>(text[i])), text.size() - i);
      const std::string ch = text.substr(i, len);
      s.events.push_back(ch == "\n"   ? TermEvent::key_event("Return")
                         : ch == "\t" ? TermEvent::key_event("Tab")
                                      : TermEvent::text_event(ch));
      i += len;
    }
    out.push_back(std::move(s));
    return true;
  }
  if (kind == "click" || kind == "hover") {
    s.kind = kind == "click" ? InputStep::Kind::Click : InputStep::Kind::Hover;
    if (v.IsMap()) {
      if (!only(v,
                kind == "click"
                    ? std::initializer_list<const char *>{"id", "text", "cell", "button", "timeout"}
                    : std::initializer_list<const char *>{"id", "text", "cell", "timeout"},
                why))
        return false;
      if (const YAML::Node b = v["button"]) {
        std::string name;
        scalar(b, name);
        name = lower(name);
        s.button = name == "left" ? 1 : name == "middle" ? 2 : name == "right" ? 3 : 0;
        if (s.button == 0) {
          why = "button: is left, middle or right";
          return false;
        }
      }
      if (!parse_timeout(v, s.timeout, why))
        return false;
    }
    if (!parse_target(v, s.target, why))
      return false;
    out.push_back(std::move(s));
    return true;
  }
  if (kind == "wheel") {
    s.kind = InputStep::Kind::Wheel;
    if (!v.IsMap() || !v["at"] || !only(v, {"at", "up", "down", "timeout"}, why)) {
      if (why.empty())
        why = "wheel: is {at: <target>, down: N} or {at: <target>, up: N}";
      return false;
    }
    int up = 0, down = 0;
    if ((v["up"] && (!integer(v["up"], up) || up < 1)) ||
        (v["down"] && (!integer(v["down"], down) || down < 1)) || (v["up"] && v["down"])) {
      why = "wheel: turns up: N or down: N notches, N from 1";
      return false;
    }
    s.wheel = up > 0 ? up : down > 0 ? -down : -1; // one notch down when it says neither
    if (!parse_timeout(v, s.timeout, why) || !parse_target(v["at"], s.target, why))
      return false;
    out.push_back(std::move(s));
    return true;
  }
  if (kind == "wait") {
    s.kind = InputStep::Kind::Wait;
    std::string one;
    if (scalar(v, one)) {
      if (integer(v, s.frames) && s.frames >= 0) {
        s.until = InputStep::Until::Frames;
      } else if (!one.empty() && (one.front() == '(' || one.front() == '@')) {
        // An expression in ( ), or a state reference: what (ref "p") prints as, and what a clew
        // wait: on a path reads into (docs/CLEW.md).
        s.until = InputStep::Until::Expr;
        s.source = one;
      } else {
        why = "wait: is a frame count, an expression in ( ) or @path, or a map: {frames:}, "
              "{until:}, {text:}, {gone:} or {id:}";
        return false;
      }
      out.push_back(std::move(s));
      return true;
    }
    if (!v.IsMap() || !only(v, {"frames", "until", "text", "gone", "id", "timeout"}, why)) {
      if (why.empty())
        why = "wait: is a frame count, an expression in ( ) or @path, or a map: {frames:}, "
              "{until:}, {text:}, {gone:} or {id:}";
      return false;
    }
    int given = 0;
    if (v["frames"]) {
      ++given;
      s.until = InputStep::Until::Frames;
      if (!integer(v["frames"], s.frames) || s.frames < 0) {
        why = "frames: is a whole number from 0";
        return false;
      }
    }
    if (v["until"]) {
      ++given;
      s.until = InputStep::Until::Expr;
      if (!scalar(v["until"], s.source) || s.source.empty()) {
        why = "until: is a read-lane expression";
        return false;
      }
    }
    for (const char *k : {"text", "gone", "id"})
      if (v[k]) {
        ++given;
        s.until = std::string(k) == "text"   ? InputStep::Until::Text
                  : std::string(k) == "gone" ? InputStep::Until::Gone
                                             : InputStep::Until::Widget;
        s.target.by = std::string(k) == "id" ? InputTarget::By::Id : InputTarget::By::Text;
        if (!scalar(v[k], s.target.what) || s.target.what.empty()) {
          why = std::string(k) + ": is " + (std::string(k) == "id" ? "a widget's id" : "the text");
          return false;
        }
      }
    if (given != 1) {
      why = "a wait has one of frames:, until:, text:, gone: or id:";
      return false;
    }
    if (!parse_timeout(v, s.timeout, why))
      return false;
    out.push_back(std::move(s));
    return true;
  }
  if (kind == "run") {
    s.kind = InputStep::Kind::Run;
    if (!scalar(v, s.source) || s.source.empty()) {
      why = "run: is a program";
      return false;
    }
    out.push_back(std::move(s));
    return true;
  }
  why = "'" + kind + "' is not a step: " + kKinds;
  return false;
}

} // namespace

std::string input_step_text(const YAML::Node &step) {
  if (!step.IsMap() || step.size() != 1)
    return flow(step);
  const std::string kind = step.begin()->first.IsScalar() ? step.begin()->first.Scalar() : "";
  if (kind == "run")
    return "run"; // the program may be long: its failure says where
  return kind + ": " + flow(step.begin()->second);
}

bool parse_input_script(const YAML::Node &steps, InputScript &out, std::string &error) {
  if (!steps || steps.IsNull()) {
    out = InputScript{};
    return true;
  }
  if (!steps.IsSequence()) {
    error = "a script is a list of steps";
    return false;
  }
  InputScript s;
  std::size_t n = 0;
  for (const YAML::Node &step : steps) {
    ++n;
    std::string why;
    if (!parse_step(step, s.steps, why)) {
      error = "step " + std::to_string(n) + ": " + why;
      return false;
    }
  }
  out = std::move(s);
  return true;
}

bool parse_input_script(const std::string &yaml, InputScript &out, std::string &error) {
  YAML::Node n;
  try {
    n = YAML::Load(yaml);
  } catch (const std::exception &e) {
    error = e.what();
    return false;
  }
  return parse_input_script(n, out, error);
}

#else // no yaml-cpp

std::string input_step_text(const YAML::Node &) { return std::string(); }

bool parse_input_script(const YAML::Node &, InputScript &, std::string &error) {
  error = "libcvc was built without yaml-cpp";
  return false;
}

bool parse_input_script(const std::string &, InputScript &, std::string &error) {
  error = "libcvc was built without yaml-cpp";
  return false;
}

#endif

// ---- the player -------------------------------------------------------------------------------

InputPlayer::InputPlayer(InputScript script, InputHost host)
    : script_(std::move(script)), host_(std::move(host)) {}

std::string InputPlayer::where() const {
  if (at_ >= script_.steps.size())
    return "after the last step";
  return "step " + std::to_string(at_ + 1) + ", " + script_.steps[at_].text;
}

InputPlayer::State InputPlayer::fail(const std::string &why) {
  failure_ = where() + ": " + why;
  state_ = State::Failed;
  return state_;
}

void InputPlayer::next() {
  ++at_;
  started_ = false;
  sub_ = 0;
  ran_.reset();
}

bool InputPlayer::find(const InputTarget &t, int &x, int &y) const {
  if (t.by == InputTarget::By::Cell) {
    x = t.x;
    y = t.y;
    return true;
  }
  return host_.locate && host_.locate(t, x, y);
}

InputPlayer::State InputPlayer::advance() {
  using clock = std::chrono::steady_clock;
  while (state_ == State::Running) {
    if (at_ >= script_.steps.size()) {
      state_ = State::Done;
      break;
    }
    const InputStep &s = script_.steps[at_];
    const clock::time_point now = clock::now();
    if (!started_) {
      started_ = true;
      since_ = now;
      frames_ = 0;
    }
    const double limit = s.timeout > 0 ? s.timeout : kDefaultInputWaitSeconds;
    const bool late = std::chrono::duration<double>(now - since_).count() >= limit;
    char after[48];
    std::snprintf(after, sizeof after, "%g s", limit);
    switch (s.kind) {
    case InputStep::Kind::Key: // a key a frame, as a person presses them
      if (!host_.deliver)
        return fail("this host takes no scripted input");
      if (sub_ < s.events.size())
        host_.deliver(s.events[sub_++]);
      if (sub_ >= s.events.size())
        next();
      return state_;            // the next frame shows what it did
    case InputStep::Kind::Type: // the whole text in one frame, as a burst or a paste comes
      if (!host_.deliver)
        return fail("this host takes no scripted input");
      for (const TermEvent &ev : s.events)
        host_.deliver(ev);
      next();
      return state_;
    case InputStep::Kind::Click:
    case InputStep::Kind::Hover:
    case InputStep::Kind::Wheel: {
      if (!host_.deliver)
        return fail("this host takes no scripted input");
      int x = 0, y = 0;
      if (!find(s.target, x, y)) {
        if (late)
          return fail(std::string(s.target.by == InputTarget::By::Id ? "no widget with that id"
                                                                     : "that text is not") +
                      " on the screen after " + after);
        return state_; // look again on the next frame
      }
      // Text: its second cell when it has more than one character, inside a link's or a button's
      // label rather than on its edge (as snapshot --click does).
      if (s.target.by == InputTarget::By::Text && s.target.what.size() > 1)
        ++x;
      using M = TermEvent::Mouse;
      if (s.kind == InputStep::Kind::Click) {
        host_.deliver(TermEvent::mouse_event(M::Press, x, y, s.button));
        host_.deliver(TermEvent::mouse_event(M::Release, x, y, s.button));
      } else if (s.kind == InputStep::Kind::Hover) {
        host_.deliver(TermEvent::mouse_event(M::Move, x, y, 0));
      } else {
        for (int i = 0; i < std::abs(s.wheel); ++i)
          host_.deliver(TermEvent::mouse_event(s.wheel > 0 ? M::WheelUp : M::WheelDown, x, y, 0));
      }
      next();
      return state_;
    }
    case InputStep::Kind::Wait: {
      bool met = false;
      int x = 0, y = 0;
      switch (s.until) {
      case InputStep::Until::Frames:
        met = frames_++ >= s.frames;
        break;
      case InputStep::Until::Expr:
        met = host_.predicate && host_.predicate(s.source);
        break;
      case InputStep::Until::Text:
      case InputStep::Until::Widget:
        met = find(s.target, x, y);
        break;
      case InputStep::Until::Gone:
        met = !find(s.target, x, y);
        break;
      }
      if (met) {
        next();
        continue; // the next step goes in this frame
      }
      if (s.until != InputStep::Until::Frames && late) {
        const char *what = s.until == InputStep::Until::Expr   ? "still false"
                           : s.until == InputStep::Until::Text ? "not on the screen"
                           : s.until == InputStep::Until::Gone
                               ? "still on the screen"
                               : "no widget with that id on the screen";
        return fail(std::string(what) + " after " + after);
      }
      return state_;
    }
    case InputStep::Kind::Run:
      if (!ran_) {
        if (!host_.run)
          return fail("this host runs no programs");
        ran_ = std::make_shared<Ran>();
        std::weak_ptr<Ran> r = ran_;
        host_.run(s.source, [r](const std::string &how) {
          if (const std::shared_ptr<Ran> p = r.lock()) {
            p->how = how;
            p->ended = true;
          }
        });
        return state_; // it starts in the next frame's drain
      }
      if (!ran_->ended)
        return state_;        // its own limits and the run's timeout bound it
      if (!ran_->how.empty()) // "failed: <the exception>", or "did not complete: <why>"
        return fail(ran_->how.rfind("failed: ", 0) == 0 ? ran_->how.substr(8) : ran_->how);
      next();
      continue;
    }
  }
  return state_;
}

} // namespace ariadne
} // namespace cvc

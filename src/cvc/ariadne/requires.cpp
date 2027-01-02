// requires: — see the header. The capability-token table and the free-head scan that derives what a
// program calls; AppRuntime::load applies both.

#include <cvc/ariadne/conference/room_media.h> // audio.out: an output with a device
#include <cvc/ariadne/requires.h>
#include <cvc/ariadne/script_engine.h> // the engines a scripting host registered
#include <cvc/physics/backend.h>       // scene.physics: is there an engine
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <cvc/state/state_exec/types.h>
#ifdef CVC_ENABLE_WS
#include <cvc/state/state_transport_ws.h> // relay.wss: does this build dial wss://
#endif
#include <map>
#include <mutex>
#include <set>
#include <span>
#include <unordered_set>
#include <vector>

namespace cvc {
namespace ariadne {

namespace {

// The token table: name, meaning, and how the host answers it.
struct TokenRule {
  CapabilityToken token;
  bool (*holds)(const HostFacts &);
};

// Constant-initialised (the lambdas convert to function pointers at compile time): read-only data.
std::span<const TokenRule> rules() {
  static constexpr TokenRule kRules[] = {
      // GLSL runs in two places, and a host can have one without the other: arigl --terminal
      // renders the scene offscreen through GL (its shaders run) but draws the UI as text cells.
      {{"gl.scene", "scene: blocks are realized (a scene adapter is present)"},
       [](const HostFacts &f) { return f.scene; }},
      {{"gl.scene.shaders", "the scene runs the document's GLSL (a node's shader: block)"},
       [](const HostFacts &f) { return f.scene_shaders; }},
      // The world half of a scene runs on every host, headless ones included (scene_world.h):
      // what this asks is whether its bodies move.
      {{"scene.physics", "a scene's physics: and its nodes' body:s run, drawn or not (headless "
                         "too): this build has a physics engine (Jolt)"},
       [](const HostFacts &) {
         return cvc::physics::backend_available(cvc::physics::backend::jolt);
       }},
      // The viewer's camera is the scene adapter's (cvcGL's CameraController): with no scene there
      // is no camera for the key to size.
      {{"camera.zoom_step", "the viewer camera takes settings.zoom_step, what a wheel notch "
                            "scales its zoom by (0.5 to 1 - 1e-9, default 0.9)"},
       [](const HostFacts &f) { return f.scene; }},
      {{"gl.ui.shaders", "the UI itself draws GLSL (shader_canvas): a GL window, not a terminal"},
       [](const HostFacts &f) { return f.caps.glsl; }},
      {{"gl.shaders", "both gl.scene.shaders and gl.ui.shaders (name the one you need)"},
       [](const HostFacts &f) { return f.scene_shaders && f.caps.glsl; }},
      {{"gl.view", "a live render view can be embedded in a widget"},
       [](const HostFacts &f) { return f.caps.view_embed; }},
      {{"ui.windows", "real movable windows (free layout)"},
       [](const HostFacts &f) { return f.caps.windows; }},
      {{"ui.menubar", "a menu bar"}, [](const HostFacts &f) { return f.caps.menubar; }},
      {{"ui.color", "coloured styling"}, [](const HostFacts &f) { return f.caps.color; }},
      {{"input.mouse", "pointer input"}, [](const HostFacts &f) { return f.caps.mouse; }},
      {{"input.keyboard", "key and text input"},
       [](const HostFacts &f) { return f.caps.keyboard; }},
      {{"ui.group_click", "a group with on_click: is one item over its whole area (a feed's "
                          "card): a click, a tap or Enter fires it, hover: highlight lights it, "
                          "and in a terminal Tab reaches it"},
       [](const HostFacts &f) { return f.caps.item_groups; }},
      {{"ui.fullscreen", "(fullscreen ON) makes the window cover the screen: a GL window, or the "
                         "canvas in a browser; never a terminal"},
       [](const HostFacts &f) { return f.caps.fullscreen; }},
      {{"ui.maximize", "a window's title bar has a maximize button that fills it to the screen "
                       "under the menu bar, and back (tree.<id>.maximized)"},
       [](const HostFacts &f) { return f.caps.maximize; }},
      {{"ui.context_menu", "context_menu: on a window, a group, a viewport or the document opens "
                           "a menu: a right-click or a long press in a window, the Menu key or "
                           "Shift+F10 in a terminal"},
       [](const HostFacts &f) { return f.caps.context_menu; }},
      {{"raster.bitmap", "images in real pixels (a GL window, or a kitty or Sixel terminal)"},
       [](const HostFacts &f) { return f.caps.bitmap; }},
      {{"input.on_change", "message_input: takes live: true and on_change: (event.text, as it is "
                           "typed), and takes a draft the document writes to its bind: while it is "
                           "being edited"},
       [](const HostFacts &) { return true; }},
      {{"term", "the document is drawn in a text terminal"},
       [](const HostFacts &f) { return f.caps.terminal; }},
      {{"term.kitty", "the terminal speaks the kitty graphics protocol"},
       [](const HostFacts &f) { return f.caps.kitty; }},
      {{"term.sixel", "the terminal draws DEC Sixel"},
       [](const HostFacts &f) { return f.caps.sixel; }},
      {{"net", "the host turned the network on: http-get, http-request and http(s) URIs reach "
               "the origins it allows"},
       [](const HostFacts &f) { return f.net; }},
      {{"net.auth", "the host keeps credentials for requests (auth:, capture_auth:)"},
       [](const HostFacts &f) { return f.net_auth; }},
      {{"net.auth.persist", "the host keeps credentials across runs"},
       [](const HostFacts &f) { return f.net_auth_persist; }},
      {{"image.url", "image: shows a picture by URI (§5.11): http(s) where the network is on, "
                     "file://, cvc://, state://"},
       [](const HostFacts &) { return true; }},
      {{"image.background", "a window, overlay or group draws a background: picture (§5.12)"},
       [](const HostFacts &) { return true; }},
      {{"image.animated", "image: and background: animate a GIF or WebP (APNG: its first frame)"},
       [](const HostFacts &) { return true; }},
      {{"image.fill", "image: and video: take size: \"N%\" (that share of the line's width, as "
                      "wide as the window where the backend can measure it) and max_height:"},
       [](const HostFacts &) { return true; }},
      {{"image.max_aspect", "image: takes max_aspect: (a picture whose shape is past it is drawn "
                            "in the box it allows, fitted by fit:)"},
       [](const HostFacts &) { return true; }},
      {{"group.max_width", "a group takes max_width: (its children's line at most that wide, the "
                           "column centred; where the backend measures the line)"},
       [](const HostFacts &) { return true; }},
      {{"group.scroll", "a group takes scroll: true (its children in a region as tall as the room "
                        "left below it, scrolled on their own; inline where the backend has none)"},
       [](const HostFacts &) { return true; }},
      {{"image.fullscreen", "image: and video: take fullscreen: true: a click on the picture (a "
                            "video's Full screen button) shows it alone, filling the window or the "
                            "terminal, until Esc (not on the tvision desktop)"},
       [](const HostFacts &f) { return f.caps.fullscreen_view; }},
      {{"image.badge", "image: and video: take badge: (a text, or an expression giving one), "
                       "drawn over the picture with it dimmed, a media grid's \"+3\" (a terminal "
                       "puts it on the line under the picture)"},
       [](const HostFacts &f) { return f.caps.badge; }},
      {{"button.icon", "button: takes icon: (a picture URI or a published image), drawn on the "
                       "button in place of its label"},
       [](const HostFacts &f) { return f.caps.button_icon; }},
      {{"button.selected", "button: takes selected: (true, or an expression): the chosen button "
                           "of a row is drawn pressed in"},
       [](const HostFacts &f) { return f.caps.button_selected; }},
      {{"button.default", "button: takes default: true: Enter in a one-line text field of its "
                          "form (§5.10) presses it, as a click would"},
       [](const HostFacts &) { return true; }},
      {{"menu.icon", "a menu_item: takes icon: (a picture, or an application's icon at several "
                     "sizes), drawn before its label at the size that fits the line; elsewhere "
                     "the label alone"},
       [](const HostFacts &f) { return f.caps.menu_icon; }},
      {{"text.emoji", "text: takes emoji: (a map of :shortcode: names to picture URIs), drawn "
                      "in the line where the backend can put a picture there"},
       [](const HostFacts &) { return true; }},
      {{"text.runs", "text: takes runs: (bold, italic and code runs, and links that on_link: or "
                     "a run's on_click: handles), wrapped to its width; a terminal's Tab reaches "
                     "each link and Enter activates it"},
       [](const HostFacts &f) { return f.caps.rich_text; }},
      {{"video.decorative", "video: takes controls: false, and a video URL in image: or "
                            "background: plays as a decorative video (with a player; else its "
                            "poster or placeholder)"},
       [](const HostFacts &) { return true; }},
      {{"media", "video: and audio: play here (a player, and not an SSH session it would play "
                 "remotely from, unless --media-play always)"},
       [](const HostFacts &f) { return f.media; }},
      {{"media.player",
        "the host has a player for video: and audio: (ari-media, arigl, a browser)"},
       [](const HostFacts &f) { return f.media_player; }},
      {{"audio.out", "the host plays sound: a call's voices and its ring go to a speaker (arigl's "
                     "window, a browser; not ari or arigl --terminal)"},
       [](const HostFacts &f) {
         return f.app && cvc::ariadne::conference::media_output::app_has_device(*f.app);
       }},
      {{"oidc", "the host signs in with OAuth 2.0 / OpenID Connect providers (oidc-sign-in)"},
       [](const HostFacts &f) { return f.oidc; }},
      {{"oidc.loopback", "sign-in through the system browser and a loopback redirect (RFC 8252)"},
       [](const HostFacts &f) { return f.oidc_loopback; }},
      {{"oidc.device", "sign-in with a code entered on another device (RFC 8628)"},
       [](const HostFacts &f) { return f.oidc_device; }},
      {{"oidc.redirect", "sign-in by sending the browser page to the provider and back"},
       [](const HostFacts &f) { return f.oidc_redirect; }},
      {{"browser", "open-url opens the user's web browser here (not over SSH or --no-browser)"},
       [](const HostFacts &f) { return f.browser; }},
      {{"relay", "the document is a relay's server document (arisrv --doc): server: publish:, "
                 "the room at `room`, the world clock at sim.tick"},
       [](const HostFacts &f) { return f.relay; }},
      // A fact of the build, the same on every host it makes: a launcher reads it from
      // `ari host-info --json` to pick a relay URL before it starts a host.
      {{"relay.wss", "the host joins a relay at a wss:// URL (--relay, a relay: block's url:, "
                     "relay-open), its certificate verified as https:// verifies one: the "
                     "page's WebSocket in a browser, libcurl's TLS natively"},
       [](const HostFacts &) {
#ifdef CVC_ENABLE_WS
         return cvc::state_transport_ws::dials_wss();
#else
         return false;
#endif
       }},
      {{"saved.mounted", "a mounted application's own saved: keys are kept across runs, in its "
                         "record beside its answers (ari run, arigl, a browser page, under an "
                         "outermost document with a saved: block)"},
       [](const HostFacts &f) { return f.saved_mounted; }},
      // A script language's tokens answer from the engine a scripting host registered
      // (register_script_engine), not from HostFacts; the language name stands for itself here.
      {{"python", "an embedded Python runs the document's python: block"},
       [](const HostFacts &f) { return f.app && has_script_engine(*f.app, "python"); }},
      {{"python.<module>", "<module> is importable in the embedded Python (python.numpy, ...)"},
       [](const HostFacts &) { return false; }},
      {{"wasm", "an embedded WebAssembly runtime runs the document's wasm: block (guests)"},
       [](const HostFacts &f) { return f.app && has_script_engine(*f.app, "wasm"); }},
  };
  return kRules;
}

// The script languages a document can ask for, and the hosts that run each.
struct ScriptLanguage {
  const char *name;
  const char *hosts;
};
constexpr ScriptLanguage kScriptLanguages[] = {{"python", "arix, ariglx or arisrvx"},
                                               {"wasm", "arix or ariglx"}};

// `name`'s language when it is "<language>.<module>" with a module, else nullptr.
const ScriptLanguage *module_token_language(const std::string &name, std::string *module) {
  for (const ScriptLanguage &l : kScriptLanguages) {
    const std::string prefix = std::string(l.name) + ".";
    if (name.size() > prefix.size() && name.compare(0, prefix.size(), prefix) == 0) {
      if (module)
        *module = name.substr(prefix.size());
      return &l;
    }
  }
  return nullptr;
}

const TokenRule *find_rule(const std::string &name) {
  for (const TokenRule &r : rules())
    if (name == r.token.name)
      return &r;
  return nullptr;
}

namespace se = cvc::state_exec;

// The free-head walk. `bound` holds the names visible as bindings where an expression sits;
// `defined` collects names the program binds anywhere at top level (defun, set, defclass,
// defmacro), which are subtracted at the end because a call may precede its definition in source
// order.
class HeadScan {
public:
  void scan(const se::value_t &v, const std::set<std::string> &bound, int depth) {
    if (depth > kMaxDepth)
      return; // a pathological nesting: stop (the scan only ever warns)
    const auto *lp = std::get_if<se::list_ptr>(&v.v);
    if (!lp || !*lp || (*lp)->empty())
      return;
    const std::vector<se::value_t> &l = **lp;
    const auto *head = std::get_if<se::symbol>(&l[0].v);
    if (!head) { // ((lambda ...) args), or a list of data
      for (const se::value_t &e : l)
        scan(e, bound, depth + 1);
      return;
    }
    const std::string &h = head->name;
    if (h == "quote")
      return; // data, never called
    if (h == "lambda") {
      std::set<std::string> b = bound;
      bind_params(l, 1, b);
      scan_from(l, 2, b, depth);
      return;
    }
    if (h == "defun" || h == "defmacro") {
      std::set<std::string> b = bound;
      if (const std::string *n = symbol_at(l, 1)) {
        defined_.insert(*n);
        b.insert(*n);
      }
      bind_params(l, 2, b);
      scan_from(l, 3, b, depth);
      return;
    }
    if (h == "let") {
      std::set<std::string> b = bound;
      if (l.size() > 1)
        if (const auto *bl = std::get_if<se::list_ptr>(&l[1].v); bl && *bl)
          for (const se::value_t &binding : **bl)
            if (const auto *bp = std::get_if<se::list_ptr>(&binding.v);
                bp && *bp && !(*bp)->empty()) {
              if ((*bp)->size() > 1)
                scan((**bp)[1], b, depth + 1); // each value sees the bindings before it
              if (const auto *n = std::get_if<se::symbol>(&(**bp)[0].v))
                b.insert(n->name);
            }
      scan_from(l, 2, b, depth);
      return;
    }
    if (h == "for") {
      if (l.size() > 2)
        scan(l[2], bound, depth + 1); // the collection
      std::set<std::string> b = bound;
      if (const std::string *n = symbol_at(l, 1))
        b.insert(*n);
      scan_from(l, 3, b, depth);
      return;
    }
    if (h == "set") {
      if (const std::string *n = symbol_at(l, 1))
        defined_.insert(*n);
      scan_from(l, 2, bound, depth);
      return;
    }
    if (h == "defclass") { // (defclass Name [Parent] (method (self args...) body...)...)
      std::set<std::string> b = bound;
      if (const std::string *n = symbol_at(l, 1)) {
        defined_.insert(*n);
        b.insert(*n);
      }
      for (std::size_t i = 2; i < l.size(); ++i) {
        const auto *mp = std::get_if<se::list_ptr>(&l[i].v);
        if (!mp || !*mp || (*mp)->empty())
          continue; // the parent class: a value, not a call
        std::set<std::string> mb = b;
        bind_params(**mp, 1, mb);
        scan_from(**mp, 2, mb, depth + 1);
      }
      return;
    }
    if (h == "try") { // (try body... (catch (Type var) handler...)... (finally cleanup...))
      for (std::size_t i = 1; i < l.size(); ++i) {
        const auto *cp = std::get_if<se::list_ptr>(&l[i].v);
        const se::symbol *ch =
            cp && *cp && !(*cp)->empty() ? std::get_if<se::symbol>(&(**cp)[0].v) : nullptr;
        if (ch && ch->name == "catch") {
          // (Type var), (Type) or (var): bind every name in the spec. A lone symbol may be a class
          // or a variable; binding it can only hide a call, never invent one.
          std::set<std::string> b = bound;
          bind_params(**cp, 1, b);
          scan_from(**cp, 2, b, depth + 1);
        } else if (ch && ch->name == "finally") {
          scan_from(**cp, 1, bound, depth + 1);
        } else {
          scan(l[i], bound, depth + 1);
        }
      }
      return;
    }
    if (!se::stackless_evaluator::is_special_form(h) && !bound.count(h) && seen_.insert(h).second)
      heads_.push_back(h);
    scan_from(l, 1, bound, depth);
  }

  std::vector<std::string> result() const {
    std::vector<std::string> out;
    for (const std::string &h : heads_)
      if (!defined_.count(h))
        out.push_back(h);
    return out;
  }

private:
  static constexpr int kMaxDepth = 4096;

  static const std::string *symbol_at(const std::vector<se::value_t> &l, std::size_t i) {
    if (i >= l.size())
      return nullptr;
    const auto *s = std::get_if<se::symbol>(&l[i].v);
    return s ? &s->name : nullptr;
  }
  // Bind the symbols of the parameter list at l[i] ((a b &rest c) — &rest is not a name).
  static void bind_params(const std::vector<se::value_t> &l, std::size_t i,
                          std::set<std::string> &b) {
    if (i >= l.size())
      return;
    if (const auto *pl = std::get_if<se::list_ptr>(&l[i].v); pl && *pl)
      for (const se::value_t &p : **pl)
        if (const auto *ps = std::get_if<se::symbol>(&p.v); ps && ps->name != "&rest")
          b.insert(ps->name);
  }
  void scan_from(const std::vector<se::value_t> &l, std::size_t from,
                 const std::set<std::string> &bound, int depth) {
    for (std::size_t i = from; i < l.size(); ++i)
      scan(l[i], bound, depth + 1);
  }

  std::vector<std::string> heads_;
  std::unordered_set<std::string> seen_;
  std::unordered_set<std::string> defined_;
};

} // namespace

std::vector<CapabilityToken> capability_tokens() {
  std::vector<CapabilityToken> t;
  for (const TokenRule &r : rules())
    t.push_back(r.token);
  return t;
}

bool is_capability_token(const std::string &name) {
  return find_rule(name) != nullptr || module_token_language(name, nullptr) != nullptr;
}

bool capability_holds(const std::string &name, const HostFacts &facts) {
  std::string module;
  if (const ScriptLanguage *l = module_token_language(name, &module)) {
    const std::shared_ptr<ScriptEngine> engine =
        facts.app ? find_script_engine(*facts.app, l->name) : nullptr;
    return engine && engine->has_module(module); // outside the registry's lock: it may take its own
  }
  const TokenRule *r = find_rule(name);
  return r && r->holds(facts);
}

bool has_script_engine(cvc::app &app, const std::string &language) {
  return find_script_engine(app, language) != nullptr;
}

std::string capability_hint(cvc::app &app, const std::string &name) {
  for (const ScriptLanguage &l : kScriptLanguages)
    if ((name == l.name || module_token_language(name, nullptr) == &l) &&
        !has_script_engine(app, l.name))
      return std::string("a document's ") + l.name + " runs in the scripting hosts, " + l.hosts;
  if (name == "relay") // asked only of a token that does not hold
    return "a server document runs on the relay: arisrv --doc";
  return {};
}

namespace {

// optional_requirement_warning's head and tail, with the entry between them, which
// is_optional_requirement_warning reads back.
constexpr std::string_view kOptionalHead = "optional requirement ";
constexpr std::string_view kOptionalTail = " is not available on this host";

} // namespace

std::string optional_requirement_warning(const std::string &entry) {
  return std::string(kOptionalHead) + entry + std::string(kOptionalTail);
}

bool is_optional_requirement_warning(std::string_view warning) {
  if (warning.substr(0, 5) == "ari: ")
    warning.remove_prefix(5);
  return warning.size() > kOptionalHead.size() + kOptionalTail.size() &&
         warning.substr(0, kOptionalHead.size()) == kOptionalHead &&
         warning.substr(warning.size() - kOptionalTail.size()) == kOptionalTail;
}

std::vector<std::string> free_heads(const std::string &program) {
  const std::size_t i = program.find_first_not_of(" \t\r\n");
  if (i == std::string::npos || program[i] != '(')
    return {}; // a bare event name or an empty program calls nothing
  std::vector<se::value_t> forms;
  try {
    forms = se::parse_all(program);
  } catch (...) {
    return {}; // its parse error surfaces when it runs
  }
  HeadScan scan;
  const std::set<std::string> none;
  for (const se::value_t &f : forms)
    scan.scan(f, none, 0);
  return scan.result();
}

} // namespace ariadne
} // namespace cvc

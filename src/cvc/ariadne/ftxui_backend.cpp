// FtxuiBackend — the pure-terminal Ariadne backend (see the header).
//
// The bridge. FTXUI is a functional DOM (build an Element tree, render it); the Ariadne Backend
// interface is immediate-mode (the core walk calls begin_* / checkbox / ... every frame). So each
// walk accumulates an Element tree on a stack of containers — begin_frame opens the root list,
// leaves append to the top container, and begin/end of a window, menu, or grid push/pop one — and
// end_frame composes the result into one screen: the menu bar over the root content, then every
// floating window as its own z-ordered layer, then any open popup (a menu dropdown, a combo list)
// and the tooltip line on top.
//
// Interaction is ImGui-style. Every leaf gets an id (the push_id path plus a per-kind base) and its
// Element is wrapped in fx::reflect, so FTXUI records the leaf's on-screen Box when it lays the
// frame out. An input event is then handled in two steps (feed):
//   1. route: things that need no widget — Tab focus moves, menu / combo popups, window drag and
//      raise, and the mouse hit-test against the boxes of the last frame DRAWN — update the
//      cross-frame state (focused / pressed / active ids, open popup, window placement);
//   2. a walk: rt.render() runs the tree, and the widget the event landed on reads it (a key on the
//      focused widget, a press on the pressed one) and returns its edit, which the core commits.
// Commit policy follows the ImGui backend: discrete widgets commit on the edit; a slider dragged
// with the mouse reports changes while held and commits on release (arrow-key steps commit at
// once); a text field commits on Enter or when focus leaves it.
//
// NB: fx:: is an alias for ftxui. It is NOT `using namespace ftxui`, on purpose: cvc::ariadne
// already has widget builders named text()/window()/separator()/checkbox()/... (widget.h), which
// would shadow FTXUI's same-named free functions inside this namespace. Every FTXUI call is
// qualified fx:: to pick the terminal DOM function, never the Widget builder.

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib> // getenv: TERM
#include <cstring>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/appearance.h> // UiLookSupport (ARIADNE_THEMES.md 5.1)
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/input.h> // InputEvent::Kind, for forwarding pointer events
#include <cvc/ariadne/media.h> // §5.12 fit a backdrop to its cells
#include <cvc/image/image.h>
#include <functional> // ftxui_cells' search
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef CVC_ARIADNE_FTXUI
#include <cvc/ariadne/canvas.h>          // CV3 a canvas's raster and texts
#include <cvc/ariadne/rich_text.h>       // §5.20 layout_rich_text
#include <cvc/ariadne/ui_theme.h>        // ARIADNE_THEMES.md 5.4 the look in a terminal
#include <cvc/core/text.h>               // §5.20 a rich text's cells, by grapheme cluster
#include <ftxui/component/component.hpp> // Renderer, CatchEvent
#include <ftxui/component/event.hpp>
#include <ftxui/component/loop.hpp>
#include <ftxui/component/screen_interactive.hpp> // ScreenInteractive (owns_loop)
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/string.hpp> // string_width
#include <ftxui/screen/terminal.hpp>
#ifdef __EMSCRIPTEN__
#include <emscripten.h> // emscripten_sleep: the run loop yields to the browser (Asyncify)
// clang-format off
// docs/roadmap/ARIADNE_THEMES.md 5.3 the page around the terminal (ari.html, ari_tvision.html;
// src/ari/web/ari-web.js): its xterm.js theme and its CSS variables, as JSON, to the page's
// Module.ariadneLook; under node, to a global ariadneLook when one is defined (the CI check's
// stand-in for the page, src/ari/tests/look-shim.cjs).
EM_JS(void, ari_page_look, (const char *json), {
  var hook = typeof Module !== 'undefined' && Module.ariadneLook;
  if (typeof hook !== 'function' && typeof globalThis !== 'undefined')
    hook = globalThis.ariadneLook;
  if (typeof hook === 'function')
    hook(UTF8ToString(json));
});
// clang-format on
#endif
#endif

namespace cvc {
namespace ariadne {

// ---- TermEvent ---------------------------------------------------------------------------------

TermEvent TermEvent::key_event(std::string name, bool shift, bool ctrl, bool alt) {
  TermEvent e;
  e.kind = Kind::Key;
  e.key = std::move(name);
  e.shift = shift;
  e.ctrl = ctrl;
  e.alt = alt;
  return e;
}

TermEvent TermEvent::text_event(std::string utf8) {
  TermEvent e;
  e.kind = Kind::Text;
  if (utf8 == " ")
    e.key = "Space";
  else if (utf8.size() == 1 && utf8[0] >= 'a' && utf8[0] <= 'z')
    e.key = std::string(1, static_cast<char>(utf8[0] - 'a' + 'A'));
  else if (utf8.size() == 1 && static_cast<unsigned char>(utf8[0]) < 0x80)
    e.key = utf8;
  e.text = std::move(utf8);
  return e;
}

TermEvent TermEvent::mouse_event(Mouse m, int x, int y, int button) {
  TermEvent e;
  e.kind = Kind::Mouse;
  e.mouse = m;
  e.x = x;
  e.y = y;
  e.button = button;
  return e;
}

#ifdef CVC_ARIADNE_FTXUI

namespace fx = ftxui;

namespace {

// What a one-line field takes of typed text: all of it but line breaks, as a browser's <input>
// does. A paste can carry them, and tvision reads keys that come in a burst (three or more at
// once) as a paste, its Enter as a "\n".
std::string one_line(const std::string &text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text)
    if (c != '\n' && c != '\r')
      out += c;
  return out;
}

std::size_t utf8_prev(const std::string &s, std::size_t i) {
  if (i == 0)
    return 0;
  --i;
  while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80)
    --i;
  return i;
}

std::size_t utf8_next(const std::string &s, std::size_t i) {
  if (i >= s.size())
    return s.size();
  ++i;
  while (i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80)
    ++i;
  return i;
}

// A caption that may span lines: one text row per line.
fx::Element text_block(const std::string &s) {
  if (s.find('\n') == std::string::npos)
    return fx::text(s);
  fx::Elements rows;
  std::size_t start = 0;
  while (start <= s.size()) {
    const std::size_t nl = s.find('\n', start);
    rows.push_back(fx::text(s.substr(start, nl == std::string::npos ? nl : nl - start)));
    if (nl == std::string::npos)
      break;
    start = nl + 1;
  }
  return fx::vbox(std::move(rows));
}

std::uint8_t to_u8(float v) {
  return static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}

fx::Color rgb_color(const float rgb[3]) {
  return fx::Color::RGB(to_u8(rgb[0]), to_u8(rgb[1]), to_u8(rgb[2]));
}

// ---- the look (docs/roadmap/ARIADNE_THEMES.md 5.4) ----------------------------------------------

// The depth FTXUI draws at now: what the terminal has, or what a headless draw set
// (Options::palette).
TermDepth term_depth() {
  switch (fx::Terminal::ColorSupport()) {
  case fx::Terminal::Color::Palette1:
    return TermDepth::mono;
  case fx::Terminal::Color::Palette16:
    return TermDepth::c16;
  case fx::Terminal::Color::Palette256:
    return TermDepth::c256;
  case fx::Terminal::Color::TrueColor:
    break;
  }
  return TermDepth::truecolor;
}

// A terminal colour as FTXUI draws it: an index made as the fixed colours always were (FTXUI takes
// one past 15 to its nearest of the 16 on a 16-colour terminal, as it did for them), RGB as itself,
// the terminal's own as Default.
fx::Color fx_color(const TermColor &c) {
  switch (c.kind) {
  case TermColor::Kind::index:
    return c.index < 16 ? fx::Color(static_cast<fx::Color::Palette16>(c.index))
                        : fx::Color(static_cast<fx::Color::Palette256>(c.index));
  case TermColor::Kind::rgb:
    return fx::Color::RGB(c.rgb.r, c.rgb.g, c.rgb.b);
  case TermColor::Kind::terminal:
    break;
  }
  return fx::Color::Default;
}

// 3.8 a frame style by name; `fallback` for "" (the theme gives none) and anything else.
fx::BorderStyle frame_style(const std::string &s, fx::BorderStyle fallback) {
  return s == "rounded"  ? fx::ROUNDED
         : s == "light"  ? fx::LIGHT
         : s == "heavy"  ? fx::HEAVY
         : s == "double" ? fx::DOUBLE
                         : fallback;
}

// The look as this terminal draws it, at one depth. Under `terminal: own` (the default) the
// terminal's own colours, focus and selection inverse, and the few fixed colours (links, code
// runs, the tray's tones, the failure notice, a lit card) the variant's `ansi`; `default`'s are
// the colours this backend always drew, so its output is what it was, byte for byte. Under
// `terminal: theme` it paints with the roles at the depth (ui_term_color): a window's body
// `surface` behind `text`, menus and the bar `raised`, the focused item `focus` behind `on_accent`
// in place of inverse, selection `selection`, frames `border`, a title `title` or `title_active`;
// a pair whose two colours become one at the depth is the terminal's own, inverse (ui_term_pair).
// Mono colours nothing either way. The frame styles are the theme's under both.
struct TermLook {
  UiLook look;
  TermDepth depth = TermDepth::truecolor;
  bool theme = false; // painting: terminal: theme, at a depth with colour
  // Frames and seams in `border`: only where a body's text is a set colour. FTXUI blends a
  // decorator's colour over what is beneath, and the terminal's own (Default) blends to nothing,
  // so a body whose text is the terminal's own (a theme whose 16 leave `text` to the terminal)
  // would show its frame's colour in all its text.
  bool framed = false;
  fx::BorderStyle frame = fx::ROUNDED, frame_focused = fx::HEAVY;

  TermLook() : TermLook(resolve_ui_look(default_ui_theme(), UiMode::dark, {}, {}), term_depth()) {}
  TermLook(const UiLook &l, TermDepth d)
      : look(l), depth(d), theme(l.terminal_theme && d != TermDepth::mono),
        framed(theme && ui_term_pair(l, UiRole::text, UiRole::surface, d).fg.kind !=
                            TermColor::Kind::terminal),
        frame(frame_style(l.terminal.frame, fx::ROUNDED)),
        frame_focused(frame_style(l.terminal.frame_focused, fx::HEAVY)) {}

  // A role's `ansi` colour, as `own` draws the fixed colours.
  fx::Color own(UiRole r) const { return fx_color(look.ansi[static_cast<std::size_t>(r)]); }
  // A role at this depth, as `theme` paints.
  fx::Color role(UiRole r) const { return fx_color(ui_term_color(look, r, depth)); }
  // A fixed colour: the role under `theme`, its `ansi` under `own`.
  fx::Color fixed(UiRole r) const { return theme ? role(r) : own(r); }
  // A code run inside a code run's grey (a lit card's, once): a step lighter. Under `own` an index
  // of xterm's greys a step up, grey 37 for `default`'s grey 23 as always.
  fx::Color code_inner() const {
    const TermColor &c = look.ansi[static_cast<std::size_t>(UiRole::code)];
    if (!theme) {
      if (c.kind != TermColor::Kind::index || c.index == 237)
        return fx::Color(fx::Color::Palette256::Grey37);
      return fx_color(TermColor{
          TermColor::Kind::index,
          nearest_xterm(ui_mix(xterm_color(c.index), UiColor{255, 255, 255, 255}, 0.2), 256),
          {}});
    }
    UiLook l = look;
    l.roles[static_cast<std::size_t>(UiRole::code)] =
        ui_mix(look.role(UiRole::code), look.role(UiRole::text), 0.25);
    return fx_color(ui_term_color(l, UiRole::code, depth));
  }
  // `fg` over `bg` under `theme`, inverse where the two become one at this depth.
  fx::Decorator pair(UiRole fg, UiRole bg) const {
    const TermPair p = ui_term_pair(look, fg, bg, depth);
    if (p.inverse)
      return fx::inverted;
    return fx::color(fx_color(p.fg)) | fx::bgcolor(fx_color(p.bg));
  }
  fx::Decorator painted(UiRole fg, UiRole bg, fx::Decorator own) const {
    return theme ? pair(fg, bg) : own;
  }
  // The focused item, and a selected one (text, a row, a node): inverse under `own`.
  fx::Decorator focused() const { return painted(UiRole::on_accent, UiRole::focus, fx::inverted); }
  fx::Decorator selected() const { return painted(UiRole::text, UiRole::selection, fx::inverted); }
  // The menu bar (inverse under `own`), and the open menu's title in it (not inverse).
  fx::Decorator bar() const { return painted(UiRole::text, UiRole::raised, fx::inverted); }
  fx::Decorator bar_open() const { return painted(UiRole::on_accent, UiRole::focus, fx::nothing); }
  // The tooltip line (inverse under `own`), a menu's items, a window's body, an input's field.
  fx::Decorator tip() const { return painted(UiRole::text, UiRole::raised, fx::inverted); }
  // Whether tip() is two colours, not inverse video: a tooltip's own colour is drawn over them.
  bool tip_painted() const {
    return theme && !ui_term_pair(look, UiRole::text, UiRole::raised, depth).inverse;
  }
  fx::Decorator menu() const { return painted(UiRole::text, UiRole::raised, fx::nothing); }
  fx::Decorator body() const { return painted(UiRole::text, UiRole::surface, fx::nothing); }
  // A frame's lines and seams, and a window's title.
  fx::Decorator edge() const {
    return framed ? fx::Decorator(fx::color(role(UiRole::border))) : fx::Decorator(fx::nothing);
  }
  fx::Decorator title(bool active) const {
    return painted(UiRole::text, active ? UiRole::title_active : UiRole::title, fx::nothing);
  }
  // Text on a frame (a window's buttons): `text` under `theme`, not the frame's `border`.
  fx::Decorator on_frame() const {
    return framed ? fx::Decorator(fx::color(role(UiRole::text))) : fx::Decorator(fx::nothing);
  }
  // The colour a canvas's picture and texts have for a role under `theme`, over a window's body:
  // what the role shows at this depth. None under `own`, and where the role is the terminal's own
  // colour at this depth, which no RGB names.
  std::optional<UiColor> canvas_role(UiRole r) const {
    if (!theme)
      return std::nullopt;
    const TermColor c = ui_term_pair(look, r, UiRole::surface, depth).fg;
    if (c.kind == TermColor::Kind::terminal)
      return std::nullopt;
    return ui_term_shown(c, true, look.variant == UiVariant::dark);
  }
  // Dim text (a disabled item, a hint): `muted` under `theme`.
  fx::Decorator dim() const {
    return theme ? fx::Decorator(fx::color(role(UiRole::muted))) : fx::Decorator(fx::dim);
  }
};

// Place `e` with its top-left at cell (x, y) of a dbox layer.
fx::Element place(fx::Element e, int x, int y) {
  return fx::vbox({fx::emptyElement() | fx::size(fx::HEIGHT, fx::EQUAL, std::max(0, y)),
                   fx::hbox({fx::emptyElement() | fx::size(fx::WIDTH, fx::EQUAL, std::max(0, x)),
                             std::move(e)})});
}

bool inside(const fx::Box &b, int x, int y) {
  return x >= b.x_min && x <= b.x_max && y >= b.y_min && y <= b.y_max;
}

// A layer (a floating window, a menu dropdown, a combo list) drawn over the rest of the screen.
// FTXUI joins adjacent box-drawing characters across the whole screen when it finishes a frame, so
// a window overlapping another would fuse its border into the one beneath ("│" + "─" -> "├"). This
// renders the child into a scratch screen, joins ITS lines there (a window's own separators still
// meet its frame), and copies the result into its box with joining switched off.
class Isolated : public fx::Node {
public:
  explicit Isolated(fx::Element child) : fx::Node(fx::Elements{std::move(child)}) {}

  void ComputeRequirement() override {
    children_[0]->ComputeRequirement();
    requirement_ = children_[0]->requirement();
  }

  void SetBox(fx::Box box) override {
    fx::Node::SetBox(box);
    children_[0]->SetBox(box);
  }

  void Render(fx::Screen &screen) override {
    fx::Screen scratch(screen.dimx(), screen.dimy());
    children_[0]->Render(scratch);
    scratch.ApplyShader();
    const int x1 = std::min(box_.x_max, screen.dimx() - 1);
    const int y1 = std::min(box_.y_max, screen.dimy() - 1);
    for (int y = std::max(0, box_.y_min); y <= y1; ++y)
      for (int x = std::max(0, box_.x_min); x <= x1; ++x) {
        fx::Cell &out = screen.CellAt(x, y);
        out = scratch.CellAt(x, y);
        out.automerge = false;
      }
  }
};

fx::Element isolated(fx::Element e) { return std::make_shared<Isolated>(std::move(e)); }

// Records the box its child is laid out in. Inside a frame that scrolls, a window's body is laid
// out past the frame's edges and moved by the frame's scroll, so this box's top-left against the
// frame's is where the body shows from. (fx::reflect can't tell: it keeps only what shows.)
class LayoutBox : public fx::Node {
public:
  LayoutBox(fx::Element child, fx::Box &box)
      : fx::Node(fx::Elements{std::move(child)}), layout_(box) {}

  void ComputeRequirement() override {
    children_[0]->ComputeRequirement();
    requirement_ = children_[0]->requirement();
  }

  void SetBox(fx::Box box) override {
    layout_ = box;
    fx::Node::SetBox(box);
    children_[0]->SetBox(box);
  }

private:
  fx::Box &layout_;
};

fx::Decorator layout_box(fx::Box &box) {
  return [&box](fx::Element e) { return std::make_shared<LayoutBox>(std::move(e), box); };
}

// A cell of a table that fills its window (Layout::fill): `least` cells wide whatever its content
// (what runs past its column is cut, as fx::size(WIDTH, EQUAL) cuts it), and growing by `grow`
// with the table's room. FTXUI's gridbox gives a column the least grow of its cells, and shares
// the width past the columns' out in proportion to it.
class FillCell : public fx::Node {
public:
  FillCell(fx::Element child, int least, int grow)
      : fx::Node(fx::Elements{std::move(child)}), least_(least), grow_(grow) {}

  void ComputeRequirement() override {
    children_[0]->ComputeRequirement();
    requirement_ = children_[0]->requirement();
    requirement_.min_x = least_;
    requirement_.flex_grow_x = grow_;
    requirement_.flex_shrink_x = 0;
  }

  void SetBox(fx::Box box) override {
    fx::Node::SetBox(box);
    children_[0]->SetBox(box);
  }

private:
  int least_, grow_;
};

fx::Element fill_cell(fx::Element e, int least, int grow) {
  return std::make_shared<FillCell>(std::move(e), least, grow);
}

// §5.20 where a rich text's links are on the screen, as of the frame last drawn: each piece of a
// link (one a line, for a link that wraps) and its cells. The hit-test reads it (Impl::link_at).
struct RichHits {
  std::vector<std::pair<int, fx::Box>> pieces; // the link, and its cells
};

// §5.20 how many cells `t` takes in a rich text's line, whatever its style: layout_rich_text's
// measure in a terminal. By grapheme cluster (cvc::text::grapheme_width): e and its accent are
// one cell, an emoji sequence joined by ZWJ two, a tab one, a control none.
float rich_cells(const std::string &t, unsigned) {
  int n = 0;
  for (std::size_t i = 0; i < t.size();) {
    const std::size_t j = cvc::text::next_grapheme(t, i);
    n += t.compare(i, j - i, "\t") == 0 ? 1 : cvc::text::grapheme_width(t.substr(i, j - i));
    i = j;
  }
  return static_cast<float>(n);
}

// The cells a grapheme cluster `g`, `w` cells wide (grapheme_width), is put in, from its first
// ("" for a cell left empty), so that FTXUI prints g's bytes and nothing else for them.
// Screen::ToString, what a terminal is sent and `ari snapshot` prints, writes each cell's text,
// a space for an empty cell, and skips the cell after one its own tables make exactly 2 wide.
// Those tables know no clusters and are older than ours: a family joined by ZWJ is 8 to them,
// a heart with its emoji selector 1, and "a" with a ZWJ after it 2. Put whole in one cell, such a
// cluster would print a space for each cell it spills into, or hide the cell after it. So its
// code points are spread over its cells: a piece FTXUI takes as 2 wide covers its cell and the
// empty one after it, any other piece one cell.
std::vector<std::string> ftxui_cells(const std::string &g, int w) {
  std::vector<std::string> out;
  if (w <= 0)
    return out;
  const auto cover = [](const std::string &s) { return fx::string_width(s) == 2 ? 2 : 1; };
  if (g.size() == 1 || cover(g) == w) { // one cell, or a glyph FTXUI also takes as wide
    out.push_back(g);
    out.resize(static_cast<std::size_t>(w));
    return out;
  }
  std::vector<std::size_t> at; // where each code point starts, and the end
  for (std::size_t i = 0; i < g.size();) {
    at.push_back(i);
    cvc::text::decode(g, i);
  }
  at.push_back(g.size());
  const std::size_t n = at.size() - 1;
  const std::size_t cols = static_cast<std::size_t>(w) + 1;
  if (n <= 16 && static_cast<std::size_t>(w) <= 2 * n) {
    // fit(i, left): code points i.. fill `left` cells exactly; cut[i, left] where its piece ends.
    std::vector<signed char> memo((n + 1) * cols, -1);
    std::vector<std::size_t> cut((n + 1) * cols, 0);
    const std::function<bool(std::size_t, int)> fit = [&](std::size_t i, int left) -> bool {
      if (i == n || left <= 0)
        return i == n && left == 0;
      signed char &m = memo[i * cols + static_cast<std::size_t>(left)];
      if (m < 0) {
        m = 0;
        for (std::size_t j = i + 1; j <= n && m == 0; ++j) {
          const int c = cover(g.substr(at[i], at[j] - at[i]));
          if (c <= left && fit(j, left - c)) {
            cut[i * cols + static_cast<std::size_t>(left)] = j;
            m = 1;
          }
        }
      }
      return m == 1;
    };
    if (fit(0, w)) {
      int left = w;
      for (std::size_t i = 0; i < n;) {
        const std::size_t j = cut[i * cols + static_cast<std::size_t>(left)];
        std::string piece = g.substr(at[i], at[j] - at[i]);
        const int c = cover(piece);
        out.push_back(std::move(piece));
        if (c == 2)
          out.emplace_back();
        left -= c;
        i = j;
      }
      return out;
    }
  }
  // No such spread: a lone code point FTXUI takes as narrower or wider than we do, or a cluster of
  // more than 16. The code points FTXUI counts and we don't (a ZWJ, a zero-width space) are left
  // out, as a terminal draws nothing for them; and what is still wider to FTXUI than its cells is
  // U+FFFD, since it would hide the cell after it.
  std::string s;
  for (std::size_t k = 0; k < n; ++k) {
    std::size_t pos = at[k];
    const char32_t cp = cvc::text::decode(g, pos);
    const std::string one = g.substr(at[k], at[k + 1] - at[k]);
    if (k == 0 || cvc::text::codepoint_width(cp) != 0 || fx::string_width(one) == 0)
      s += one;
  }
  if (cover(s) > w)
    s = "\xEF\xBF\xBD";
  out.push_back(s);
  if (cover(s) == 2)
    out.emplace_back();
  out.resize(static_cast<std::size_t>(w));
  return out;
}

// How a rich text's cells look, from the walk's focus and pointer.
struct RichLook {
  std::vector<int> links; // per link: 0 as it is, 1 under the pointer, 2 with keyboard focus
  bool colour = true;     // the terminal has colour: links and code runs in the look's
  fx::Color link = fx::Color::Cyan;                          // the look's link (TermLook::fixed)
  fx::Color code = fx::Color(fx::Color::Palette256::Grey23); // a code run's box
  fx::Color code_inner = fx::Color(fx::Color::Palette256::Grey37); // one inside a grey cell
  bool tint = false;      // the text's colour: (not its links')
  fx::Color tint_color;
  bool wrap = true;
  int max_lines = 0;
  int max_cols = 0; // size:: no wider than this (0: no bound)
  std::string ellipsis;
};

// A rich text (§5.20): its runs laid out (layout_rich_text, in cells) at the width its box gives.
// It asks for room at the width it last had, so a box of another width lays it out again, with
// another layout pass (Check), until the two agree: a window that fits its content gets the
// paragraph at its longest line, up to the width the walk guessed for it.
class RichTextNode : public fx::Node {
public:
  RichTextNode(std::vector<TextRun> runs, RichLook look, int width, std::shared_ptr<RichHits> hits)
      : runs_(std::move(runs)), look_(std::move(look)), hits_(std::move(hits)) {
    width_ = cap(width);
  }

  void ComputeRequirement() override {
    lay();
    requirement_ = fx::Requirement{};
    requirement_.min_x = std::max(1, static_cast<int>(std::ceil(layout_.width)));
    requirement_.min_y = std::max(1, static_cast<int>(layout_.lines.size()));
    if (look_.wrap)
      requirement_.flex_shrink_x = 1; // a narrower box: it wraps there
  }

  void SetBox(fx::Box box) override {
    fx::Node::SetBox(box);
    const int w = cap(box.x_max - box.x_min + 1);
    if (look_.wrap && w != width_) {
      width_ = w;
      again_ = true;
    }
  }

  void Check(Status *status) override {
    fx::Node::Check(status);
    if (again_) {
      again_ = false;
      status->need_iteration = true;
    }
  }

  void Render(fx::Screen &screen) override {
    lay();
    hits_->pieces.clear();
    const int right = std::min(box_.x_max, screen.dimx() - 1);
    int y = box_.y_min;
    for (const RichLine &line : layout_.lines) {
      if (y > box_.y_max || y >= screen.dimy())
        break;
      int last = -1; // the cell the line's last cluster went in
      for (const RichPiece &p : line.pieces) {
        const TextRun *run = p.run < runs_.size() ? &runs_[p.run] : nullptr;
        const int x0 = box_.x_min + static_cast<int>(std::lround(p.x));
        int x = x0;
        // A cell a grapheme cluster: its code points together, as many cells wide as it measures
        // (rich_cells), and the cells a wide one spills into cleared.
        for (std::size_t i = 0; i < p.text.size();) {
          const std::size_t j = cvc::text::next_grapheme(p.text, i);
          std::string g = p.text.substr(i, j - i);
          i = j;
          if (g == "\t")
            g = " ";
          const int gw = cvc::text::grapheme_width(g);
          if (gw <= 0) { // a lone mark: with the cluster before it; a control or format: nothing
            if (last >= 0 && last < screen.dimx() && cvc::text::joins_previous(g)) {
              std::string &prev = screen.CellAt(last, y).character;
              // Unless it makes that cell wide to FTXUI, which would hide the next (ftxui_cells).
              if ((fx::string_width(prev + g) == 2) == (fx::string_width(prev) == 2))
                prev += g;
            }
            continue;
          }
          if (x + gw - 1 > right || x < 0)
            break;
          const std::vector<std::string> cells = ftxui_cells(g, gw);
          for (int k = 0; k < gw; ++k) { // its first cell, and the cells it spills into
            fx::Cell &c = screen.CellAt(x + k, y);
            c.character = cells[static_cast<std::size_t>(k)];
            style(c, run);
            if (!c.character.empty())
              last = x + k;
          }
          x += gw;
        }
        if (run && run->link >= 0 && x > x0) {
          fx::Box b;
          b.x_min = x0;
          b.x_max = x - 1;
          b.y_min = b.y_max = y;
          hits_->pieces.emplace_back(run->link, b);
        }
      }
      ++y;
    }
  }

private:
  int cap(int w) const {
    if (look_.max_cols > 0)
      w = std::min(w, look_.max_cols);
    return std::max(1, w);
  }
  // Lay the runs out at width_, unless they already are.
  void lay() {
    if (laid_ == width_)
      return;
    laid_ = width_;
    // A terminal has no picture in a line: a picture run is its text (the core sends none).
    const auto picture = [](const TextRun &r) { return rich_cells(r.text, 0u); };
    layout_ = layout_rich_text(runs_, look_.wrap ? static_cast<float>(width_) : 0.0f,
                               look_.max_lines, rich_cells, picture, look_.ellipsis);
  }
  void style(fx::Cell &c, const TextRun *run) const {
    if (look_.tint && (!run || run->link < 0))
      c.foreground_color = look_.tint_color;
    if (!run)
      return;
    if (run->style & text_style::bold)
      c.bold = true;
    if (run->style & text_style::italic)
      c.italic = true;
    if ((run->style & text_style::code) && look_.colour) {
      // The look's code box, a lighter one where the cell already is it.
      c.background_color = c.background_color == look_.code ? look_.code_inner : look_.code;
    }
    if (run->link >= 0) {
      const std::size_t k = static_cast<std::size_t>(run->link);
      const int st = k < look_.links.size() ? look_.links[k] : 0;
      c.underlined = true;
      if (look_.colour)
        c.foreground_color = look_.link;
      if (st == 1)
        c.bold = true;
      if (st == 2)
        c.inverted = true;
    }
  }

  std::vector<TextRun> runs_;
  RichLook look_;
  std::shared_ptr<RichHits> hits_;
  int width_ = 1; // the width it lays out at: the walk's guess, then its box's
  int laid_ = -1; // the width layout_ was made at
  bool again_ = false;
  RichLayout layout_;
};

// `src` cut to a box `box_w` x `box_h` wide (any unit: only the shape counts), about its centre.
// A picture's box is whole cells (draw_image's picture_cells), which can't always hold its shape: a
// square four columns wide on a 7 x 17 cell is 28 x 34 px. So it loses a sliver off two sides
// instead of being stretched. `src` itself when it already has the box's shape.
cvc::image cut_to_shape(const cvc::image &src, double box_w, double box_h) {
  const int sw = src.width(), sh = src.height();
  if (src.empty() || !(box_w > 0.0) || !(box_h > 0.0))
    return src;
  int cw = sw, ch = sh;
  if (sw * box_h > sh * box_w) // wider than the box: its sides go
    cw = std::clamp(static_cast<int>(std::lround(sh * box_w / box_h)), 1, sw);
  else // taller: its top and bottom go
    ch = std::clamp(static_cast<int>(std::lround(sw * box_h / box_w)), 1, sh);
  if (cw == sw && ch == sh)
    return src;
  const std::size_t bpp = src.bytes_per_pixel(), row = static_cast<std::size_t>(cw) * bpp;
  const std::size_t stride = src.row_stride_bytes();
  const unsigned char *at = src.data() + static_cast<std::size_t>((sh - ch) / 2) * stride +
                            static_cast<std::size_t>((sw - cw) / 2) * bpp;
  std::vector<unsigned char> out(row * static_cast<std::size_t>(ch));
  for (int y = 0; y < ch; ++y)
    std::copy_n(at + static_cast<std::size_t>(y) * stride, row,
                out.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(y) * row));
  return cvc::image(cw, ch, src.format(), src.type(), out.data());
}

// An RGB image drawn as half-block cells: each cell is two vertically stacked pixels, the upper
// one the glyph's foreground and the lower one its background ('▀'). On a terminal with no colour
// it falls back to a luminance ramp, one glyph per cell. `pixels` is cols x (2 * rows) RGB8.
// ARIADNE_SHELL.md 4.14, §5.31 the main window composed for the screen's raster (w x h RGB8): its
// colour, each pixel's blend for a gradient, or the picture (`rgb`, its `alpha` or none) placed for
// its fit over the colour, `ppw` x `pph` being the picture's own size in raster pixels (tile and
// center draw it at that size).
cvc::image compose_main_window(const cvc::ariadne::MainWindow &look, const cvc::image &rgb,
                               const cvc::image &alpha, float ppw, float pph, int w, int h) {
  namespace ari = cvc::ariadne;
  cvc::image out(w, h, cvc::image::pixel_format::RGB, cvc::image::data_type::u8);
  unsigned char *d = out.data();
  const auto byte = [](float v) {
    return static_cast<unsigned char>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
  };
  for (int i = 0; i < w * h; ++i)
    for (int k = 0; k < 3; ++k)
      d[3 * i + k] = byte(look.color[k]);
  if (look.show == ari::MainWindowShow::Gradient) {
    const ari::GradientStops stops = ari::gradient_stops(look);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        const std::array<float, 3> c = ari::gradient_color(
            stops, ari::gradient_param(look.gradient_angle, static_cast<float>(w),
                                       static_cast<float>(h), x + 0.5f, y + 0.5f));
        for (int k = 0; k < 3; ++k)
          d[3 * (y * w + x) + k] = byte(c[k]);
      }
    return out;
  }
  if (rgb.empty() ||
      (look.show != ari::MainWindowShow::Image && look.show != ari::MainWindowShow::Video))
    return out;
  const ari::MainWindowFit fit =
      look.show == ari::MainWindowShow::Video ? look.video_fit : look.image_fit;
  // Each quad shows part of the whole picture at one scale: the picture is resampled once to the
  // size it has at that scale, and the part copied over.
  cvc::image scaled, scaled_alpha;
  for (const ari::ImageQuad &q :
       ari::image_quads(fit, static_cast<float>(w), static_cast<float>(h), ppw, pph)) {
    const int fw = std::max(1, static_cast<int>(std::lround((q.x1 - q.x0) / (q.u1 - q.u0))));
    const int fh = std::max(1, static_cast<int>(std::lround((q.y1 - q.y0) / (q.v1 - q.v0))));
    if (scaled.width() != fw || scaled.height() != fh) {
      scaled = rgb.resized(fw, fh, cvc::image::resize_filter::box);
      scaled_alpha =
          alpha.empty() ? cvc::image() : alpha.resized(fw, fh, cvc::image::resize_filter::box);
    }
    const int x0 = static_cast<int>(std::lround(q.x0)), x1 = static_cast<int>(std::lround(q.x1));
    const int y0 = static_cast<int>(std::lround(q.y0)), y1 = static_cast<int>(std::lround(q.y1));
    const int sx0 = static_cast<int>(std::lround(q.u0 * fw));
    const int sy0 = static_cast<int>(std::lround(q.v0 * fh));
    const unsigned char *s = scaled.data();
    const unsigned char *a = scaled_alpha.empty() ? nullptr : scaled_alpha.data();
    for (int y = std::max(0, y0); y < std::min(h, y1); ++y)
      for (int x = std::max(0, x0); x < std::min(w, x1); ++x) {
        const int sx = std::clamp(sx0 + (x - x0), 0, fw - 1);
        const int sy = std::clamp(sy0 + (y - y0), 0, fh - 1);
        const std::size_t si = static_cast<std::size_t>(sy) * fw + sx;
        const float k = a ? a[si] / 255.0f : 1.0f;
        unsigned char *p = d + 3 * (static_cast<std::size_t>(y) * w + x);
        for (int c = 0; c < 3; ++c)
          p[c] = static_cast<unsigned char>(k * s[3 * si + c] + (1.0f - k) * p[c] + 0.5f);
      }
  }
  return out;
}

// ARIADNE_CANVAS.md 5.1 the main window's canvas: its picture's key among the canvases.
constexpr const char *kMainCanvas = "mw|canvas";
// The published name the composed main window goes by: not a name a document can publish.
constexpr const char *kMainWindowImage = "\x1F"
                                         "main_window";

class HalfBlockImage : public fx::Node {
public:
  // `alpha` (GRAY u8, the size of `pixels`, or empty: all opaque): a pixel under half opacity is
  // transparent, and that half of the cell keeps the terminal's own background (a round avatar on
  // a light or a dark terminal alike); a cell both of whose pixels are transparent is not drawn.
  HalfBlockImage(cvc::image pixels, int cols, int rows, FtxuiBackend::Options::ImageColor mode,
                 cvc::image alpha = cvc::image())
      : pixels_(std::move(pixels)), alpha_(std::move(alpha)), cols_(cols), rows_(rows),
        mode_(mode) {}

  void ComputeRequirement() override {
    requirement_.min_x = cols_;
    requirement_.min_y = rows_;
  }

  void Render(fx::Screen &screen) override {
    using Mode = FtxuiBackend::Options::ImageColor;
    const bool mono =
        mode_ == Mode::Mono ||
        (mode_ == Mode::Auto && fx::Terminal::ColorSupport() == fx::Terminal::Color::Palette1);
    const unsigned char *px = std::as_const(pixels_).data(); // const: no copy-on-write fork
    const unsigned char *al = alpha_.empty() ? nullptr : std::as_const(alpha_).data();
    const int w = pixels_.width();
    auto at = [&](int x, int y) { return px + (static_cast<std::size_t>(y) * w + x) * 3; };
    auto solid = [&](int x, int y) {
      return !al || al[static_cast<std::size_t>(y) * w + x] >= 128;
    };
    static const char *kRamp[] = {" ", ".", ":", "-", "=", "+", "*", "#", "%", "@"};
    for (int r = 0; r < rows_; ++r) {
      const int y = box_.y_min + r;
      if (y > box_.y_max)
        break;
      for (int c = 0; c < cols_; ++c) {
        const int x = box_.x_min + c;
        if (x > box_.x_max)
          break;
        const int ty = 2 * r, by = std::min(2 * r + 1, pixels_.height() - 1);
        const unsigned char *top = at(c, ty);
        const unsigned char *bot = at(c, by);
        const bool top_on = solid(c, ty), bot_on = solid(c, by);
        if (!top_on && !bot_on)
          continue; // all transparent: whatever is under it shows
        fx::Cell &cell = screen.CellAt(x, y);
        if (mono) {
          const unsigned char *a = top_on ? top : bot, *b = bot_on ? bot : top;
          const int lum = (a[0] * 3 + a[1] * 6 + a[2] + b[0] * 3 + b[1] * 6 + b[2]) / 20;
          cell.character = kRamp[std::clamp(lum * 10 / 256, 0, 9)];
        } else if (top_on && bot_on) {
          cell.character = "▀"; // ▀
          cell.foreground_color = fx::Color::RGB(top[0], top[1], top[2]);
          cell.background_color = fx::Color::RGB(bot[0], bot[1], bot[2]);
        } else { // one half: drawn in the foreground, the other keeps the terminal's background
          const unsigned char *p = top_on ? top : bot;
          cell.character = top_on ? "▀" : "▄"; // ▀ ▄
          cell.foreground_color = fx::Color::RGB(p[0], p[1], p[2]);
          cell.background_color = fx::Color::Default;
        }
      }
    }
  }

private:
  cvc::image pixels_;
  cvc::image alpha_;
  int cols_, rows_;
  FtxuiBackend::Options::ImageColor mode_;
};

using ImageMode = FtxuiBackend::Options::ImageColor;

// The UTF-8 encoding of U+10EEEE, the kitty placeholder's base character.
constexpr char kPlaceholderBase[] = "\xF4\x8E\xBB\xAE";

// §5.12 a container's background picture, fitted to the cells its box covers (two pixels a cell)
// at render time, when the box is known; kept by the backend across frames and fitted again only
// when the box or the picture changes. Shared by the nodes drawing one backdrop.
struct BackdropPaint {
  cvc::image rgba; // the published picture as RGBA8
  long gen = -1;   // its generation
  ImageFit fit = ImageFit::Cover;
  float opacity = 1.0f;
  cvc::image cells; // fitted to cols x 2*rows, RGBA8
  int cols = 0, rows = 0;
  long fitted = -2;

  void fit_to(int c, int r) {
    if (c == cols && r == rows && fitted == gen)
      return;
    cols = c;
    rows = r;
    fitted = gen;
    cells = cvc::image();
    if (rgba.empty() || c <= 0 || r <= 0)
      return;
    cvc::image out = media::fit_image(rgba, c, 2 * r, fit, ImageShape::Rect, 1.0);
    if (!out.empty() && (out.width() != c || out.height() != 2 * r))
      out = out.resized(c, 2 * r, cvc::image::resize_filter::box);
    cells = out;
  }
  // Pixel (x, y) of the fitted cells, dimmed by `k`; false where it is transparent.
  bool at(int x, int y, float k, unsigned char out[3]) const {
    const unsigned char *p =
        std::as_const(cells).data() + (static_cast<std::size_t>(y) * cells.width() + x) * 4;
    if (p[3] < 128)
      return false;
    for (int i = 0; i < 3; ++i)
      out[i] = static_cast<unsigned char>(std::lround(p[i] * k));
    return true;
  }
};

// The backdrop under the content: half-blocks, dimmed by the backdrop's opacity. It asks for no
// room of its own (the content's size is the box's), except a banner's `rows`.
class BackdropCells : public fx::Node {
public:
  BackdropCells(std::shared_ptr<BackdropPaint> p, int rows = 0) : p_(std::move(p)), rows_(rows) {}
  void ComputeRequirement() override {
    requirement_.min_x = 0;
    requirement_.min_y = rows_;
  }
  void Render(fx::Screen &screen) override {
    const int cols = box_.x_max - box_.x_min + 1, rows = box_.y_max - box_.y_min + 1;
    p_->fit_to(cols, rows);
    if (p_->cells.empty())
      return;
    const float k = p_->opacity;
    for (int r = 0; r < rows; ++r)
      for (int c = 0; c < cols; ++c) {
        unsigned char top[3], bot[3];
        const bool t = p_->at(c, 2 * r, k, top), b = p_->at(c, 2 * r + 1, k, bot);
        if (!t && !b)
          continue;
        fx::Cell &cell = screen.CellAt(box_.x_min + c, box_.y_min + r);
        cell.character = t ? "▀" : "▄"; // ▀ ▄
        const unsigned char *fg = t ? top : bot;
        cell.foreground_color = fx::Color::RGB(fg[0], fg[1], fg[2]);
        cell.background_color =
            t && b ? fx::Color::RGB(bot[0], bot[1], bot[2]) : fx::Color::Default;
      }
  }

private:
  std::shared_ptr<BackdropPaint> p_;
  int rows_;
};

// Over the content, after it: each cell the content wrote text into (anything but a half-block or
// a Kitty placeholder, which are pictures) keeps the backdrop as its background, one colour, dimmed
// to at most 40% so text stays readable, and the text the backdrop's foreground left in it is put
// back in the terminal's own colour. Text the content coloured itself keeps its colour.
class BackdropText : public fx::Node {
public:
  explicit BackdropText(std::shared_ptr<BackdropPaint> p) : p_(std::move(p)) {}
  void ComputeRequirement() override {
    requirement_.min_x = 0;
    requirement_.min_y = 0;
  }
  void Render(fx::Screen &screen) override {
    if (p_->cells.empty())
      return;
    const int cols = std::min(box_.x_max - box_.x_min + 1, p_->cols);
    const int rows = std::min(box_.y_max - box_.y_min + 1, p_->rows);
    const float k = std::min(p_->opacity, 0.4f);
    for (int r = 0; r < rows; ++r)
      for (int c = 0; c < cols; ++c) {
        fx::Cell &cell = screen.CellAt(box_.x_min + c, box_.y_min + r);
        const std::string &ch = cell.character;
        if (ch == "▀" || ch == "▄") {
          // Still the backdrop's own half-block (its character and background), but a colour
          // decorator over the row (a coloured text: line) recoloured its foreground: put the
          // picture's back. A picture the content drew has backgrounds of its own.
          unsigned char t[3], u[3];
          const bool tt = p_->at(c, 2 * r, p_->opacity, t);
          const bool uu = p_->at(c, 2 * r + 1, p_->opacity, u);
          if ((tt || uu) && ch == (tt ? "▀" : "▄") &&
              cell.background_color ==
                  (tt && uu ? fx::Color::RGB(u[0], u[1], u[2]) : fx::Color(fx::Color::Default))) {
            const unsigned char *f = tt ? t : u;
            cell.foreground_color = fx::Color::RGB(f[0], f[1], f[2]);
          }
          continue;
        }
        if (ch.empty() || ch.rfind(kPlaceholderBase, 0) == 0)
          continue;
        // The foreground BackdropCells gave this cell: its top pixel, else its bottom one.
        unsigned char top[3], bot[3], fg[3];
        if (p_->at(c, 2 * r, p_->opacity, fg) || p_->at(c, 2 * r + 1, p_->opacity, fg))
          if (cell.foreground_color == fx::Color::RGB(fg[0], fg[1], fg[2]))
            cell.foreground_color = fx::Color::Default;
        const bool a = p_->at(c, 2 * r, k, top), b = p_->at(c, 2 * r + 1, k, bot);
        if (!a && !b)
          continue;
        const unsigned char *x = a ? top : bot, *y = b ? bot : top;
        cell.background_color =
            fx::Color::RGB((x[0] + y[0]) / 2, (x[1] + y[1]) / 2, (x[2] + y[2]) / 2);
      }
  }

private:
  std::shared_ptr<BackdropPaint> p_;
};

// A block of a Kitty image's cells shown by one placement. A placement addresses at most
// gfx::kKittyMaxCells rows and columns (one diacritic each), so a bigger image goes as tiles.
struct KittyTile {
  std::string key;                        // what the backend records it sent under
  std::uint32_t id = 0;                   // the image id the placeholders' colour names
  int c0 = 0, r0 = 0, cols = 0, rows = 0; // its cells within the image
  int px = 0, py = 0, pw = 0, ph = 0;     // its pixels within the raster
};

// An image drawn with pixel graphics in one walk: what its node draws and, once the frame is laid
// out, where it went (and, for Sixel, which of its cells still show it).
struct PixelGfx {
  std::string key; // stable across frames: the leaf id, or "bg|" for the backdrop
  ImageMode mode = ImageMode::Kitty;
  cvc::image raster; // the pixels to send, RGB8
  cvc::image cells;  // Kitty: one pixel per cell (the cells' colour); Sixel: two (the underlay)
  long gen = 0;      // the published picture's generation, for "unchanged since it was sent"
  int cols = 0, rows = 0;
  int cell_w = 0, cell_h = 0; // the raster's pixels per cell (Sixel)
  std::vector<KittyTile> tiles;
  int tile_cells = gfx::kKittyMaxCells; // a Kitty tile's columns and rows, at most
  bool drawn = false;
  fx::Box box{};                      // where its node was laid out (may reach past the screen)
  std::vector<unsigned char> visible; // Sixel: cols x rows, the cells nothing covers
  int screen_h = 0;

  const KittyTile &tile(int c, int r) const {
    const int k = tile_cells, across = (cols + k - 1) / k;
    return tiles[static_cast<std::size_t>((r / k) * across + c / k)];
  }
  const unsigned char *cell_rgb(int c, int r) const { // Kitty: cell (c, r); Sixel: half-row r
    return std::as_const(cells).data() + (static_cast<std::size_t>(r) * cells.width() + c) * 3;
  }
};

fx::Color id_color(std::uint32_t id) {
  return fx::Color::RGB((id >> 16) & 0xFF, (id >> 8) & 0xFF, id & 0xFF);
}

// An image in pixel graphics. Kitty: placeholder cells, which the terminal covers with the image
// the backend sends out of band, each cell's background its average colour (what shows until the
// image arrives). Sixel: the half-block picture, which the bitmap is drawn over after the frame.
class PixelImage : public fx::Node {
public:
  explicit PixelImage(std::shared_ptr<PixelGfx> g) : g_(std::move(g)) {}

  void ComputeRequirement() override {
    requirement_.min_x = g_->cols;
    requirement_.min_y = g_->rows;
  }

  void Render(fx::Screen &screen) override {
    PixelGfx &g = *g_;
    g.drawn = true;
    g.box = box_;
    for (int r = 0; r < g.rows && box_.y_min + r <= box_.y_max; ++r)
      for (int c = 0; c < g.cols && box_.x_min + c <= box_.x_max; ++c) {
        fx::Cell &cell = screen.CellAt(box_.x_min + c, box_.y_min + r); // clipped by the stencil
        cell = fx::Cell();
        if (g.mode == ImageMode::Kitty) {
          const KittyTile &t = g.tile(c, r);
          const unsigned char *p = g.cell_rgb(c, r);
          cell.character = gfx::kitty_placeholder(r - t.r0, c - t.c0);
          cell.foreground_color = id_color(t.id);
          cell.background_color = fx::Color::RGB(p[0], p[1], p[2]);
        } else {
          const unsigned char *top = g.cell_rgb(c, 2 * r), *bot = g.cell_rgb(c, 2 * r + 1);
          cell.character = "\xe2\x96\x80"; // ▀
          cell.foreground_color = fx::Color::RGB(top[0], top[1], top[2]);
          cell.background_color = fx::Color::RGB(bot[0], bot[1], bot[2]);
        }
      }
  }

private:
  std::shared_ptr<PixelGfx> g_;
};

// Drawn last, over the whole frame: settles what the layers above each pixel image did to it.
//   - Kitty: text drawn over placeholder cells keeps their foreground, the colour that names the
//     image, so it gets a readable one; and an inverted placeholder (a menu bar's filler) would
//     still show the image, so it becomes a blank.
//   - Sixel: records which cells still show the underlay, so the bitmap skips covered cells; text
//     and inverted cells over the underlay are settled as for Kitty.
class PixelFinish : public fx::Node {
public:
  explicit PixelFinish(std::vector<std::shared_ptr<PixelGfx>> list) : list_(std::move(list)) {}

  void ComputeRequirement() override { requirement_ = fx::Requirement{}; }

  void Render(fx::Screen &screen) override {
    for (const std::shared_ptr<PixelGfx> &gp : list_) {
      PixelGfx &g = *gp;
      if (!g.drawn)
        continue;
      g.screen_h = screen.dimy();
      if (g.mode != ImageMode::Kitty) // Sixel / Iterm: a bitmap, drawn where nothing covers it
        g.visible.assign(static_cast<std::size_t>(g.cols) * g.rows, 0);
      for (int r = 0; r < g.rows; ++r) {
        const int y = g.box.y_min + r;
        if (y < 0 || y > g.box.y_max || y >= screen.dimy())
          continue;
        for (int c = 0; c < g.cols; ++c) {
          const int x = g.box.x_min + c;
          if (x < 0 || x > g.box.x_max || x >= screen.dimx())
            continue;
          fx::Cell &cell = screen.CellAt(x, y);
          if (g.mode == ImageMode::Kitty) {
            const bool placeholder = cell.character.compare(0, 4, kPlaceholderBase) == 0;
            if (placeholder && !cell.inverted)
              continue;
            const fx::Color id = id_color(g.tile(c, r).id);
            if (placeholder)
              cell.character = " ";
            if (cell.foreground_color == id) {
              const unsigned char *p = g.cell_rgb(c, r);
              const int lum = (p[0] * 3 + p[1] * 6 + p[2]) / 10;
              cell.foreground_color = lum > 140 ? fx::Color::Black : fx::Color::White;
            }
          } else {
            const unsigned char *top = g.cell_rgb(c, 2 * r), *bot = g.cell_rgb(c, 2 * r + 1);
            const fx::Color top_c = fx::Color::RGB(top[0], top[1], top[2]);
            const bool half = cell.character == "\xe2\x96\x80";
            g.visible[static_cast<std::size_t>(r) * g.cols + c] =
                half && !cell.inverted && cell.foreground_color == top_c &&
                cell.background_color == fx::Color::RGB(bot[0], bot[1], bot[2]);
            // Text over the underlay, and an inverted underlay cell (a menu bar's filler), as for
            // Kitty.
            if (cell.foreground_color == top_c && (!half || cell.inverted)) {
              if (half)
                cell.character = " ";
              const int lum = (bot[0] * 3 + bot[1] * 6 + bot[2]) / 10;
              cell.foreground_color = lum > 140 ? fx::Color::Black : fx::Color::White;
            }
          }
        }
      }
    }
  }

private:
  std::vector<std::shared_ptr<PixelGfx>> list_;
};

// A hash of a pixel block, for "the frame published again is the frame already sent".
std::uint64_t hash_pixels(const unsigned char *p, int w, int h, std::size_t stride) {
  std::uint64_t x = 0x9E3779B97F4A7C15ull ^ ((std::uint64_t(w) << 32) | std::uint32_t(h));
  const std::size_t row = static_cast<std::size_t>(w) * 3;
  for (int y = 0; y < h; ++y) {
    const unsigned char *s = p + static_cast<std::size_t>(y) * stride;
    std::size_t i = 0;
    for (; i + 8 <= row; i += 8) {
      std::uint64_t v;
      std::memcpy(&v, s + i, 8);
      x = (x ^ v) * 0x100000001B3ull;
      x ^= x >> 29;
    }
    for (; i < row; ++i)
      x = (x ^ s[i]) * 0x100000001B3ull;
  }
  return x;
}

// CV3 the colour a canvas's text has when it gives none (FtxuiBackend::text_rgb, canvas_pack's
// 254 grey) where it is the terminal's own colour, which no RGB names. Under `terminal: theme` it
// is the look's `text` instead (TermLook::canvas_role).
constexpr std::uint32_t kCanvasDefaultText = 0xFEFEFEu;
// The most columns and rows a canvas takes: its cells' sums and texts are made for each, and int
// products of a cell and a raster side stay small. A solid canvas's (CanvasSpec::solid_cells, a
// heatmap's: always half-blocks, one raster px a column) may be four times as wide and tall, so
// the widest heatmap fits.
constexpr int kCanvasMaxCells = 1024, kCanvasMaxSolidCells = 4096;

// CV3 a canvas as the terminal draws it (FtxuiBackend::canvas): made when what it shows changed,
// drawn by CanvasNode each frame until then.
struct CanvasDraw {
  int cols = 0, rows = 0;
  // Half-blocks: each cell's glyph (null: nothing of the canvas there, what is under it shows) and
  // colours.
  struct Half {
    const char *glyph = nullptr;
    fx::Color fg, bg;
  };
  std::vector<Half> half;
  // Kitty / Sixel / iTerm2 (the walk's PixelGfx draws the pixels): the cells nothing was drawn in,
  // left as they are (no placeholder, no bitmap), so the terminal's background shows.
  std::vector<unsigned char> clear;
  // A text's cell, upright: a grapheme cluster ("" for a cell a wide one spills into).
  struct Text {
    int col = 0, row = 0;
    std::string glyph;
    // Its colour, or (own_fg false: a text in the default colour over no picture) the colour of
    // what it is drawn in (a filled group's black or white, the terminal's own).
    bool own_fg = false;
    fx::Color fg = fx::Color::Default;
    bool has_bg = false; // over the picture: its colour there
    fx::Color bg;
    unsigned style = 0; // text_style bits
    bool link = false;
    float hit_x = 0.0f, hit_y = 0.0f; // where it is hit, the box's px: its own line's middle
  };
  std::vector<Text> texts;
  std::vector<int> text_at; // cols x rows: the index in texts of the cell's text, -1 none
  fx::Color code = fx::Color(fx::Color::Palette256::Grey23); // a code run's box
};

class CanvasNode : public fx::Node {
public:
  // `min_cols`: the width it asks the layout for, its cells' unless fill: set them from the room
  // the layout gave it (then size:'s, so that room is never last frame's width fed back).
  CanvasNode(std::shared_ptr<const CanvasDraw> d, std::shared_ptr<PixelGfx> g, int min_cols)
      : d_(std::move(d)), g_(std::move(g)), min_cols_(min_cols) {}

  void ComputeRequirement() override {
    requirement_ = fx::Requirement{};
    requirement_.min_x = min_cols_;
    requirement_.min_y = d_->rows;
  }

  void Render(fx::Screen &screen) override {
    const CanvasDraw &d = *d_;
    if (g_) {
      g_->drawn = true;
      g_->box = box_;
    }
    for (int r = 0; r < d.rows && box_.y_min + r <= box_.y_max; ++r)
      for (int c = 0; c < d.cols && box_.x_min + c <= box_.x_max; ++c) {
        const std::size_t i = static_cast<std::size_t>(r) * d.cols + c;
        if (g_) {
          if (d.clear[i])
            continue;
          fx::Cell &cell = screen.CellAt(box_.x_min + c, box_.y_min + r);
          cell = fx::Cell();
          const PixelGfx &g = *g_;
          if (g.mode == ImageMode::Kitty) {
            const KittyTile &t = g.tile(c, r);
            const unsigned char *p = g.cell_rgb(c, r);
            cell.character = gfx::kitty_placeholder(r - t.r0, c - t.c0);
            cell.foreground_color = id_color(t.id);
            cell.background_color = fx::Color::RGB(p[0], p[1], p[2]);
          } else {
            const unsigned char *top = g.cell_rgb(c, 2 * r), *bot = g.cell_rgb(c, 2 * r + 1);
            cell.character = "\xe2\x96\x80"; // ▀
            cell.foreground_color = fx::Color::RGB(top[0], top[1], top[2]);
            cell.background_color = fx::Color::RGB(bot[0], bot[1], bot[2]);
          }
          continue;
        }
        const CanvasDraw::Half &h = d.half[i];
        if (!h.glyph)
          continue;
        fx::Cell &cell = screen.CellAt(box_.x_min + c, box_.y_min + r);
        cell.character = h.glyph;
        cell.foreground_color = h.fg;
        cell.background_color = h.bg;
      }
    for (const CanvasDraw::Text &t : d.texts) {
      const int x = box_.x_min + t.col, y = box_.y_min + t.row;
      if (x > box_.x_max || y > box_.y_max)
        continue;
      fx::Cell &cell = screen.CellAt(x, y);
      cell.character = t.glyph;
      if (t.own_fg)
        cell.foreground_color = t.fg;
      if (t.has_bg)
        cell.background_color = t.bg;
      cell.bold = (t.style & text_style::bold) != 0;
      cell.italic = (t.style & text_style::italic) != 0;
      cell.underlined = t.link || (t.style & text_style::underline) != 0;
      cell.dim = (t.style & text_style::dim) != 0;
      cell.inverted = (t.style & text_style::inverse) != 0;
      if (t.style & text_style::code)
        cell.background_color = d.code;
    }
  }

private:
  std::shared_ptr<const CanvasDraw> d_;
  std::shared_ptr<PixelGfx> g_;
  int min_cols_ = 1;
};

} // namespace

struct FtxuiBackend::Impl {
  Options opt;

  // ARIADNE_THEMES.md 5.4 the look applied (apply_ui_look; default's dark until one is), as drawn
  // at the depth of the draw under way: built again when either changes.
  UiLook ui_look = TermLook().look;
  TermLook term_look_{ui_look, TermDepth::truecolor};
  bool term_look_stale = true;
  std::uint64_t ui_look_serial = 0; // apply_ui_look's calls: a canvas drawn in the look follows it
  const TermLook &tl() {
    const TermDepth d = term_depth();
    if (term_look_stale || term_look_.depth != d) {
      term_look_ = TermLook(ui_look, d);
      term_look_stale = false;
    }
    return term_look_;
  }

  // ---- one walk --------------------------------------------------------------------------------

  // A container being filled during the walk.
  struct Frame {
    enum class Type {
      Root,
      Menubar,
      Menu,
      InlineMenu,
      SubMenu, // ARIADNE_SHELL.md 4.9 (SH19) an open submenu of a dropdown: a popup beside its row
      Window,
      Grid,
      Backdrop,
      ItemGroup,
      Fullscreen
    };
    Type type = Type::Root;
    fx::Elements items;
    std::vector<fx::Elements> cells; // Grid: one list per cell
    Layout layout;                   // Grid
    std::vector<float> tracks;       // Grid: seeded row-split sizes (px)
    std::vector<float> columns;      // Grid: seeded table column widths (px)
    std::string id;                  // Window / Menu
    std::string title;               // Window
    Size size;                       // Window: the authored size spec (min / max)
    bool *p_open = nullptr;          // Window
    Backdrop backdrop;               // Backdrop
    bool maximizable = false;        // Window: drawn with a maximize marker
    bool resizable = true;           // Window: the user may resize it (hosted: the host)
    bool raise = false;              // Window: raised this walk (hosted: the host raises it)
    std::vector<std::string> behind; // Window: it opens behind these (hosted: the host puts it so)
    bool focusable = false;          // ItemGroup: Tab reaches it, Enter fires it
    bool highlight = false;          // ItemGroup: lit while the pointer is over it
    // Window: its inside's width in cells, as far as the walk knows it (its own width, else the
    // room it has to the screen's right edge): a rich text's first guess at its width (§5.20).
    int cols = 0;
    // Menubar: the columns its menu titles take, and where among its items the tray starts (the
    // bar's filler goes there, so the tray sits at the right end); -1: no tray (§5.22).
    int bar_cols = 0;
    int tray_from = -1;
    int tray_cols = 0; // the columns its tray took
    // Grid (a table): each selectable row's gutter mark, by the index of its first cell, and how
    // its row is drawn (1 selected: inverted); the last row's item, and whether the next row takes
    // the focus (Down on the row before).
    std::map<std::size_t, fx::Element> row_marks;
    std::map<std::size_t, int> row_styles;
    std::string last_row;
    bool focus_next_row = false;
    void add(fx::Element e) {
      if (type == Type::Grid) {
        if (cells.empty())
          cells.emplace_back();
        cells.back().push_back(std::move(e));
      } else {
        items.push_back(std::move(e));
      }
    }
    fx::Element *last() { // the element added last, or null
      fx::Elements *v = type == Type::Grid ? (cells.empty() ? nullptr : &cells.back()) : &items;
      return v && !v->empty() ? &v->back() : nullptr;
    }
  };

  // A draggable boundary between two grid tracks: `index` is the track after it (rows of a row
  // split, or columns of a resizable table), `sizes` the GridSizes key, `box` its reflected box.
  struct Seam {
    std::string sizes;
    int index = 0;
    bool rows = true;
    std::string win;
    std::string box;
  };

  // §5.28 what a leaf's context menu offers: Copy (a text, a notification's entry), Cut / Copy /
  // Paste / Select all (a field), Copy line / Copy all (a text view); §5.29 Save image... or Save
  // video... (a picture).
  enum class Menu { None, Text, Field, View, Save };

  // One emitted leaf, kept for the next event's focus walk and hit-test.
  struct Item {
    std::string id;
    std::string win;   // owning window id; "" = the root layer
    std::string menu;  // owning dropdown; "" = none
    std::string group; // the item group (begin_item_group) it is inside, innermost; "" = none
    std::string area;  // §5.30 the context area (begin_context_area) it is in, innermost; "" none
    bool focusable = false;
    // §5.20 a rich text: where its links are (its link k is the item `<id>/k`), as last drawn.
    std::shared_ptr<RichHits> rich;
    // §5.28 its context menu, and what Copy copies: a text's, a field's value, a text view's text.
    Menu ctx = Menu::None;
    std::string copy;
    bool masked = false; // a password field's: no Cut or Copy
    std::shared_ptr<const MediaSave> save; // §5.29 a picture's: what its Save saves
  };

  // What a walk produced, beyond the Element tree.
  struct Walk {
    std::vector<Item> items;
    std::vector<std::string> focus_order; // focusable leaves outside any dropdown, in walk order
    std::vector<std::string> menu_titles; // menubar menus, left to right
    std::map<std::string, std::vector<std::string>> menu_items; // dropdown -> its items
    std::set<std::string> subs; // SH19 the submenu rows drawn in the open dropdown (their ids)
    std::vector<fx::Element> sub_popups; // ... and the open ones' popups, innermost first
    std::vector<std::string> windows;                           // windows, in emit order
    std::set<std::string> closable;                             // windows drawn with an [x]
    std::set<std::string> maximizable;                          // ... with a maximize marker
    // §5.9 the windows the user may resize by an edge or a corner, and each one's authored min:
    // and max: in cells (0 and INT_MAX: none), which a resize keeps to.
    std::set<std::string> resizable;
    struct Bounds {
      int min_w = 0, max_w = INT_MAX, min_h = 0, max_h = INT_MAX;
    };
    std::map<std::string, Bounds> bounds;
    std::string menu_popup;                                     // dropdown drawn, if any
    std::string combo_popup;                                    // combo list drawn, if any
    // §5.30 the document's context_menu: areas: each window's own (its area's key), the
    // document's over the main view, and every area whose menu was asked for.
    std::map<std::string, std::string> window_menus;
    std::string main_menu;
    std::set<std::string> menu_areas; // the areas whose begin_context_menu ran
    int combo_n = 0;
    bool has_menubar = false;
    // The bar so far this walk (§5.22): a document's second bar continues it, after its menus and
    // before its tray, rather than replacing it.
    std::vector<fx::Element> bar_menus, bar_tray;
    int bar_cols = 0, bar_tray_cols = 0;
    std::vector<Seam> seams; // draggable grid seams, for the hit-test
    // Hosted chrome (Options::hosted): each window's body ("" = outside every window) and the menu
    // bar's model, for the host to draw.
    struct Body {
      std::string title;
      bool closable = false;
      fx::Element body;
      fx::Elements popups;
      bool resizable = true;
      bool raise = false;
      std::vector<std::string> behind;
    };
    std::map<std::string, Body> bodies;
    std::vector<FtxuiBackend::HostedMenu> menus;
    std::vector<FtxuiBackend::HostedTrayIcon> tray; // §5.22
    // §13 scripted input: a widget's id: -> the key in `boxes` of the item that stands for it
    // (Backend::begin_widget_id), kept only while the core brackets the widgets.
    std::unordered_map<std::string, std::string> widget_ids;
  };

  struct Layer {
    long z;
    fx::Element el;
  };

  std::vector<Frame> stack;
  std::vector<std::string> ids;  // the push_id path
  std::vector<std::string> wins; // windows open in the walk
  std::string cur_menu;          // the dropdown being emitted
  int disabled = 0;
  // §5.26 begin_text_color's colours, innermost last: a leaf drawn under one takes it.
  std::vector<fx::Color> text_colors;
  std::unordered_map<std::string, int> id_uses;
  Walk walk;  // being built
  Walk last;  // the last walk finished
  Walk shown; // the walk whose frame was last drawn (what the hit-test sees)
  // §13 that frame from render_to_string: its size in cells, and its text when drawn plain.
  int shown_w = 0, shown_h = 0;
  std::string shown_plain;
  std::vector<Layer> layers;
  fx::Elements popups;
  std::string frame_rate; // ARIADNE_SHELL.md 4.14 this frame's draw_frame_rate, "" for none
  fx::Element menubar;
  fx::Element root = fx::text("");
  std::string tooltip;
  // §8.4 the main window's canvas gave this frame's tooltip: the pointer rests on it. An item's
  // replaces it only under the pointer, not for having the focus (tooltip_for_item).
  bool tooltip_main = false;
  bool tooltip_for_item() const {
    return !tooltip_main ||
           (!last_item.empty() && (last_item == hovered || hover_groups.count(last_item) != 0));
  }
  // §10.2 this frame's tooltip's options (`tooltip:` as a map), with tooltip_has_opts set.
  TooltipOptions tooltip_opts;
  bool tooltip_has_opts = false;
  // §10.2 the tooltip as a block at most `cols` wide and `max_rows` tall, on a screen `screen_rows`
  // tall (a percent height's): `h` its rows. Defined with the pictures' cells, below.
  fx::Element tooltip_block(int cols, int screen_rows, int max_rows, int &h);
  std::string clipboard_out;            // OSC 52 escapes clipboard-set queued, for run() to write
  FtxuiBackend *self = nullptr;         // its clipboard_copy / clipboard_request (tvision's own)
  // §5.28 the context menu open: the item it opened on ("" none), the window and dropdown it is
  // in, the cell it opened at (hosted: in the window's cells), what it offers, taken when it
  // opened, and the entry lit.
  struct ContextMenu {
    std::string on, win, menu;
    int x = 0, y = 0;
    Menu kind = Menu::None;
    std::string copy, line; // Copy's (a text view's Copy all's), a text view's line
    bool masked = false;
    std::shared_ptr<const MediaSave> save; // §5.29 Save's
    std::vector<std::string> entries;
    std::vector<bool> enabled;
    int hi = 0;
    // §5.30 the document's context_menu: whose items follow the leaf's own (or, with no leaf, are
    // the menu): its context area's key ("" none); how and where it was asked for, told to the
    // core once; its items as the core emits them, built in a walk and shown from the last; and
    // the one picked, which the next walk runs.
    std::string area;
    std::string via = "pointer";
    float px = 0.0f, py = 0.0f;
    bool told = false;
    std::vector<FtxuiBackend::HostedMenuItem> rows, rows_next;
    std::string pick;
    // The item it was asked for on and the item groups around it (a table's row), innermost first.
    std::vector<std::string> from;
  } ctx;
  long ctx_serial = 0;      // one more for each menu opened (hosted_context_menu)
  bool ctx_collect = false; // the core is emitting the open menu's document items
  int ctx_depth = 0;        // ... in this many submenus
  bool ctx_ran = false;     // ... and one of them was picked: the walk's end closes the menu
  std::string next_copy; // next_item_copy, for the next leaf
  bool have_next_copy = false;
  // A Paste asked of the clipboard for this field, answered as typed text until paste_until; after
  // it, `hint` says to paste with the terminal's own paste, until hint_until.
  std::string paste_field;
  std::chrono::steady_clock::time_point paste_until, hint_until;
  std::string hint;
  std::string last_item;                // the leaf emitted last (item_* queries, set_tooltip)
  std::vector<std::string> trailers;    // begin_trailer's last items, innermost last (CV8c)
  int last_picture_cols = 0;            // that leaf's width in columns, when it is a picture
  // §5.22 the tray this walk: drawn at all (not when even its overflow icon has no room beside the
  // menus), the next icon's index (its id), and whether a hosted tray menu's items are being
  // emitted.
  bool tray_shown = false;
  int tray_k = 0;
  bool in_tray_menu = false;
  int hosted_depth = 0;                 // hosted: the submenus the items being emitted are in
  std::vector<std::string> item_groups; // the item groups open in the walk, innermost last
  std::vector<std::string> ctx_areas;   // §5.30 the context areas open in the walk, innermost last
  std::string area_now() const { return ctx_areas.empty() ? std::string() : ctx_areas.back(); }
  // The last item group closed, and whether this walk's press or key fired it (item_clicked).
  std::string group_hit_id;
  bool group_hit = false;
  bool menu_close_req = false;
  WindowGeom pending_geom;
  bool have_geom = false;
  std::string last_window; // the window begin_window opened last (window_geometry)
  std::vector<float> pending_tracks;
  bool have_tracks = false;
  std::vector<float> last_tracks;
  std::vector<float> pending_columns;
  bool have_columns = false;
  std::vector<float> last_columns;
  int last_fit_rows = -1; // grid_fit_rows: the last grid's, -1 when it does not fill
  int term_w = 80, term_h = 24;

  // ---- across frames ---------------------------------------------------------------------------

  struct Win {
    int x = 0, y = 0; // top-left cell, as placed (by the document, the persisted geometry, a drag)
    int sx = 0, sy = 0; // where it is drawn this frame: x / y kept on the current screen
    int w = 0, h = 0;   // outer size in cells: the authored size, or the user's when `sized`
    bool sized = false; // w x h is the user's: persisted (seeded) or a host's user resize
    bool placed = false;
    bool seeded = false;
    bool maximized = false; // drawn filling the screen (x, y, w, h stay where it goes back to)
    long z = 0;
    // A body taller than the window: the wheel scrolls it. scroll_top is its first row in view
    // (-1: it follows the focused widget, as it does until the wheel turns over it); content_h
    // and view_h its height and the rows that show, as of the last layout.
    int scroll_top = -1;
    int content_h = 0, view_h = 0;
    // Hosted (render_window), sideways as well: a host's scroll bar sets scroll_left (-1: it
    // follows the focus), content_w / view_w the body's width and the columns that show.
    int scroll_left = -1;
    int content_w = 0, view_w = 0;
  };
  struct Edit {
    std::string text;
    std::size_t cursor = 0; // byte offset, on a UTF-8 boundary
    std::string reported;   // a live message field: the text it last reported (message_input)
    // §5.28 the selection's other end (npos: none): [lo(), hi()) is selected. Shift with the
    // arrows, Home and End extends it; Select all selects everything; typing replaces it.
    std::size_t anchor = std::string::npos;
    bool selected() const { return anchor != std::string::npos && anchor != cursor; }
    std::size_t lo() const { return selected() ? std::min(anchor, cursor) : cursor; }
    std::size_t hi() const { return selected() ? std::max(anchor, cursor) : cursor; }
    std::string selection() const { return text.substr(lo(), hi() - lo()); }
    // Deletes the selection: false when there was none.
    bool erase_selection() {
      const bool had = selected();
      if (had) {
        const std::size_t a = lo();
        text.erase(a, hi() - a);
        cursor = a;
      }
      anchor = std::string::npos;
      return had;
    }
    void insert(const std::string &s) {
      erase_selection();
      text.insert(cursor, s);
      cursor += s.size();
    }
    // The cursor to P, the selection extended to it (shift) or dropped.
    void move(std::size_t p, bool shift) {
      if (shift && anchor == std::string::npos)
        anchor = cursor;
      if (!shift)
        anchor = std::string::npos;
      cursor = std::min(p, text.size());
    }
    // An editing key: Backspace / Delete (the selection, else a character), Left / Right / Home /
    // End (with Shift, extending the selection; without, a selection's Left / Right goes to its
    // start / end). False for any other key.
    bool key(const TermEvent &ev) {
      if (ev.kind != TermEvent::Kind::Key)
        return false;
      const std::string &k = ev.key;
      if (k == "Backspace" || k == "Delete") {
        if (!erase_selection() && (k == "Backspace" ? cursor > 0 : cursor < text.size())) {
          const std::size_t a = k == "Backspace" ? utf8_prev(text, cursor) : cursor;
          const std::size_t b = k == "Backspace" ? cursor : utf8_next(text, cursor);
          text.erase(a, b - a);
          cursor = a;
        }
      } else if (k == "Left") {
        move(selected() && !ev.shift ? lo() : utf8_prev(text, cursor), ev.shift);
      } else if (k == "Right") {
        move(selected() && !ev.shift ? hi() : utf8_next(text, cursor), ev.shift);
      } else if (k == "Home") {
        move(0, ev.shift);
      } else if (k == "End") {
        move(text.size(), ev.shift);
      } else {
        return false;
      }
      return true;
    }
  };

  // T's [start, stop) as a focused field draws it: the selection inverted, else the cursor's cell
  // (when the cursor is on it); `shown` masks a password's text.
  fx::Element edit_row(const std::string &t, std::size_t start, std::size_t stop,
                       std::size_t cursor, const Edit *ed,
                       const std::function<std::string(const std::string &)> &shown) {
    const auto text = [&](std::size_t a, std::size_t b) {
      const std::string s = t.substr(a, b - a);
      return fx::text(shown ? shown(s) : s);
    };
    if (ed && ed->selected()) {
      const std::size_t lo = std::clamp(ed->lo(), start, stop),
                        hi = std::clamp(ed->hi(), start, stop);
      // A line break inside the selection: the line's end is a selected cell.
      const bool nl = ed->lo() <= stop && ed->hi() > stop && stop < t.size();
      return fx::hbox({text(start, lo), text(lo, hi) | tl().selected(),
                       nl ? fx::text(" ") | tl().selected() : fx::text(""), text(hi, stop)});
    }
    if (cursor < start || cursor > stop)
      return text(start, stop);
    const std::size_t c2 = std::min(utf8_next(t, cursor), stop);
    return fx::hbox({text(start, cursor),
                     (cursor < stop ? text(cursor, c2) : fx::text(" ")) | fx::inverted,
                     text(c2, stop)});
  }
  // A text_view's wrapped rows and scroll.
  struct TextView {
    std::string text;
    std::vector<std::string> rows; // the text's lines, word-wrapped to `width` cells
    // §5.28 each row's line in the text, [begin, end): a right-click's Copy line.
    std::vector<std::pair<std::size_t, std::size_t>> row_line;
    int label_rows = 0;    // rows its label takes above the text
    std::size_t lines = 0; // logical lines in the text
    int width = 0;
    int top = 0;           // the first row in view
    bool at_bottom = true; // the last row is in view
    bool fresh = true;     // never drawn, or another text altogether: start at the bottom
    bool reported = false; // a text that fits has reported the room above it
  };
  // A pixel-mode image's resampled pixels, kept while the picture and its cells stay the same.
  struct PixCache {
    cvc::image raster; // at the size image_raster gives
    cvc::image cells;  // raster per cell (PixelGfx::cells)
    long gen = -1;
  };
  struct Picture {
    cvc::image rgb;    // the published image as RGB8 (over black where it is transparent)
    cvc::image alpha;  // its alpha as GRAY8, or empty when it is opaque throughout
    cvc::image scaled; // rgb resampled to the last drawn cell grid
    cvc::image scaled_alpha; // alpha resampled to the same grid
    long gen = 0;      // bumped by each set_image
    PixCache px;       // the pixel modes' resampling
    // CV3 its pixels as straight RGBA8 (rasterize_canvas's), made when a canvas first draws it.
    std::vector<std::uint8_t> straight;
    long straight_gen = -1;
  };
  // A grid's track sizes in cells, kept across frames: `fixed` tracks hold `size` (seeded or
  // dragged); the rest lay out naturally.
  struct GridSizes {
    std::vector<int> size;
    std::vector<bool> fixed;
    bool seeded = false;
    // A table that fills its window (Layout::fill): its columns are `size` (else `authored`) at
    // the least, and grow in proportion to it with the table's room.
    bool fill = false;
    std::vector<int> authored; // each column's authored width in cells, 0 for none
  };
  struct SeamDrag {
    bool active = false;
    std::string sizes;
    int index = 0;
    bool rows = true;
    int origin = 0;     // pointer row / column when the drag began
    int a0 = 0, b0 = 0; // the two tracks' sizes then
    // Drawn cells per cell of size: a filling table draws its columns wider than their sizes, so
    // a drag of the seam by d cells moves d / scale of size between them, and the seam follows
    // the pointer.
    float scale = 1.0f;
  };

  std::string focused;
  bool focus_next = false; // autofocus: the next focusable leaf of this walk takes focus
  std::string hovered;
  std::string active; // the item the left button went down on, until it comes up
  // The item groups around `hovered`, which the pointer is over too; and around the item the
  // left button went down on, when that one takes no clicks of its own (text, a picture), whose
  // press is theirs.
  std::set<std::string> hover_groups, press_groups;
  // Kind::Table rows open in the walk (begin_table_row .. end_table_row), innermost last, by item
  // id; and the last press on a row or a tree node and when, for a double-click.
  std::vector<std::string> table_rows;
  std::string dbl_item;
  std::chrono::steady_clock::time_point dbl_at;
  // A press on `id` now: true when it is the second on the same item within half a second (a
  // double-click, which then starts afresh).
  bool double_press(const std::string &id) {
    const auto now = std::chrono::steady_clock::now();
    const bool dbl =
        !dbl_item.empty() && dbl_item == id && now - dbl_at < std::chrono::milliseconds(500);
    dbl_item = dbl ? std::string() : id;
    dbl_at = now;
    return dbl;
  }
  std::string open_menu;
  // ARIADNE_SHELL.md 4.9 (SH19) the submenus open in it, outermost first (their rows' ids), and
  // whether the innermost takes the focus on its first item when it is next drawn.
  std::vector<std::string> open_subs;
  bool sub_focus_first = false;
  std::size_t sub_depth = 0; // walk: the open submenus the items being emitted are in
  std::string focus_before_menu;
  std::string open_combo;
  int combo_hi = 0;
  std::string drag_win;
  int drag_dx = 0, drag_dy = 0;
  bool drag_from_max = false; // §5.9 drag_win was maximized when its title bar was pressed
  // §5.9 a window being resized by an edge or a corner: the edges that follow the pointer, and the
  // window's outer box and the pointer's cell when the press came.
  struct ResizeDrag {
    std::string win;
    bool left = false, right = false, bottom = false;
    int x0 = 0, y0 = 0, w0 = 0, h0 = 0; // the window's top-left cell and outer size
    int px = 0, py = 0;                 // where the press was
    bool from_max = false;              // it was maximized when the press came
    bool moved = false;                 // the pointer has left the press's cell: it resizes now
  };
  ResizeDrag resize_drag;
  std::map<std::string, Edit> edits;
  std::map<std::string, TextView> text_views;
  std::string wheel_id;  // the item the wheel last turned over (a text_view takes it) ...
  int wheel_dir = 0;     // ... and which way: -1 up, +1 down
  std::string wheel_win; // ... and the window it was over, which scrolls when no text_view did
  bool wheel_turned = false, wheel_taken = false;
  std::set<std::string> blur_commit;      // fields that lost focus with an edit pending
  std::map<std::string, double> inflight; // slider value while the mouse holds it
  std::map<std::string, int> color_chan;
  std::map<std::string, Win> windows;
  std::map<std::string, GridSizes> grid_sizes;
  SeamDrag seam_drag;
  std::map<std::string, fx::Elements> win_popups; // hosted: popups by owning window, this walk
  std::map<std::string, int> body_h;              // hosted: each body's last rendered height
  std::string host_window;                        // hosted: the window the current input is for
  // ARIADNE_SHELL.md 4.6 the window the keyboard focus is in ("" the body outside every window):
  // the focused widget's, else the one last clicked or raised; hosted, the host's, as is the
  // window under the pointer (standalone that is the window at ptr_x, ptr_y).
  std::string focus_win, host_hover;
  // ARIADNE_SHELL_SH20.md 5.4 the windows drawn this walk and the last; hosted, the Runtime's ask
  // for no window (take_main_view_focus), the host's move to no window (main_view_focused), and
  // the windows the host closed lately (by the walk it closed them in), whose "" is not one.
  std::set<std::string> drawn_now, drawn_last;
  bool main_focus_asked = false, main_focused_once = false;
  // SH20 the host took the Runtime's ask for the main view: its report of no window that follows
  // is its answer, not the user's press.
  bool main_answer_due = false;
  std::map<std::string, long> host_closed;
  bool attention_next = false;  // begin_menu_with: the next menu title gets the attention mark
  long walks = 0;               // walks finished (hosted menus join from the second)
  std::string background;       // the published image drawn behind everything ("" = none)
  cvc::image background_scaled; // that image resampled to the screen's cells
  // §5.31 the main window this frame (draw_main_window): the composed picture's name, or "" when
  // the document draws none (the host's background shows), and what it was composed from.
  std::string main_bg, main_key;
  PixCache main_px; // its pixel modes' resampling
  // ARIADNE_CANVAS.md 5.1 a canvas it shows: its picture's key in `canvases`, "" for none.
  std::string main_canvas;
  long z_top = 0;
  std::unordered_map<std::string, fx::Box> boxes; // node-based: reflect() keeps references
  std::map<std::string, Picture> images;
  long image_gen = 0;
  // §5.12 backdrops by their uid: the fitted cells (behind) and a banner's cropped picture.
  std::unordered_map<std::string, std::shared_ptr<BackdropPaint>> backdrops;
  struct Banner {
    Picture pic; // the picture cropped to the banner's shape
    long src_gen = -1;
    int cols = 0, rows = 0;
  };
  std::unordered_map<std::string, Banner> banners;

  // ---- canvases (CV3) --------------------------------------------------------------------------

  // What a canvas's picture was made from: rasterized again only when it changes.
  struct CanvasSig {
    std::uint64_t revision = 0;             // CanvasSpec::revision: the primitives' hash
    double map[6] = {0, 0, 0, 0, 0, 0};     // canvas units to the raster's px
    int rw = 0, rh = 0, cols = 0, rows = 0; // the raster, the cells
    ImageMode mode = ImageMode::Auto;
    // FTXUI's palette: a colour is its nearest there from when it is made, so cells made for one
    // palette are not another's (a plain draw, then a full-colour one).
    fx::Terminal::Color palette = fx::Terminal::Color::TrueColor;
    float row_px = 0.0f;                                // a row's px (texts' rows)
    std::uint64_t look = 0; // the look's serial and depth under `terminal: theme`; 0 under `own`
    std::vector<std::pair<std::string, long>> pictures; // each picture's name and gen (-1 none)
    bool has_bg = false, bg_fill = false;
    std::string bg_image;
    long bg_gen = -1;
    ImageFit bg_fit = ImageFit::Cover;
    float bg_opacity = 1.0f;
    float fill[3] = {0, 0, 0};
    // ARIADNE_CANVAS.md 5.1 the main window's colour, opaque under everything (its background too)
    bool has_floor = false;
    float floor[3] = {0, 0, 0};
    bool operator==(const CanvasSig &) const = default;
  };
  struct CanvasPic {
    CanvasSig sig;
    std::shared_ptr<const CanvasDraw> draw;
    Picture pic;                      // the pixel modes' picture; gen moves only when its pixels do
    std::uint64_t hash = 0;           // of pic's pixels
    float box_w = 0.0f, box_h = 0.0f; // the box it was drawn in, px
    long used = 0;                    // the walk that last drew it
    bool gesture = false;             // the button went down on its cells and is held
  };
  std::unordered_map<std::string, CanvasPic> canvases;
  std::uint64_t canvas_rasters = 0; // rasterizations (a test's counter)
  // A walk only an event drives (feed): its tree is never drawn, so a canvas changed since the last
  // drawn walk keeps the picture it has until the next one.
  bool feeding = false;
  // Whether the last drawn walk saw a terminal without colour (FTXUI's Palette1; -1: none drawn
  // yet). A walk only an event drives builds the tree that walk drew, so it asks this, not FTXUI:
  // a headless draw sets FTXUI's palette for its walk only (PaletteScope; tvision's full colour),
  // and under NO_COLOR a press would otherwise meet a canvas's text form, not the cells it hit.
  int drawn_mono = -1;
  struct Feeding {
    Impl &m;
    explicit Feeding(Impl &i) : m(i) { m.feeding = true; }
    ~Feeding() { m.feeding = false; }
    Feeding(const Feeding &) = delete;
    Feeding &operator=(const Feeding &) = delete;
  };

  // ---- pixel graphics (Kitty / Sixel) ----------------------------------------------------------

  TermGraphics term_gfx; // what the terminal draws (probed by run, or set by the host)
  bool term_gfx_set = false;
  PixCache background_px;                           // the backdrop's resampling
  std::vector<std::shared_ptr<PixelGfx>> gfx_walk;  // pixel images of the walk being built
  std::vector<std::shared_ptr<PixelGfx>> gfx_last;  // ... of the last walk finished
  std::vector<std::shared_ptr<PixelGfx>> gfx_shown; // ... of the frame last drawn
  bool drew = false; // run(): the renderer laid a frame out this iteration
  // What the terminal holds, per Kitty tile key: the id its placeholders name and what was sent.
  // A Kitty tile's images in the terminal, double-buffered. Re-sending a picture under the id the
  // placeholders name makes the terminal drop the shown image for the whole transfer, so a picture
  // that changes every frame (an animated scene behind the widgets) never shows at all: the cells
  // only ever get their average colour. So a changed picture goes to the OTHER id, which nothing
  // names yet, and the next layout switches the placeholders to it (kitty_id), by which time it
  // has fully arrived; the picture after that reuses the first id. The first send, and a change of
  // size, go to the id the placeholders already name.
  struct KittySent {
    std::uint32_t ids[2] = {0, 0};
    int shown = 0;                // the slot the placeholders name
    bool pending = false;         // ids[shown ^ 1] holds a newer picture: switch at the next layout
    bool has[2] = {false, false}; // the slot holds an image in the terminal
    long gen = -1;
    std::uint64_t hash = 0; // of the latest picture sent (shown, or pending)
    int w = 0, h = 0, cols = 0, rows = 0;
    long frame = 0; // the last emit that drew it
  };
  std::map<std::string, KittySent> kitty;
  std::uint32_t kitty_next = 0;
  // Encoded Sixel / iTerm2 images by image key and cell rectangle, while their picture stays the
  // same.
  struct SixelCached {
    long gen = -1;
    std::string bytes;
    long frame = 0;
    // What the bytes were cut from: the same picture (gen) laid out over other cells, resampled
    // to another raster, or cut to another size (a Sixel's last band) needs new bytes for the same
    // rectangle.
    int raster_w = 0, raster_h = 0, cols = 0, rows = 0, pw = 0, ph = 0;
    bool stale(const PixelGfx &g, int w, int h) const {
      return bytes.empty() || gen != g.gen || raster_w != g.raster.width() ||
             raster_h != g.raster.height() || cols != g.cols || rows != g.rows || pw != w ||
             ph != h;
    }
    void made_from(const PixelGfx &g, int w, int h) {
      gen = g.gen;
      raster_w = g.raster.width();
      raster_h = g.raster.height();
      cols = g.cols;
      rows = g.rows;
      pw = w;
      ph = h;
    }
  };
  std::map<std::string, SixelCached> sixel_cache;
  long gfx_frames = 0;

  // ---- the event the current walk handles ------------------------------------------------------

  bool ev_live = false; // a key / text event still waiting for the focused widget
  TermEvent ev;
  bool consumed = false;
  std::string press_id, release_id, close_win;
  std::string max_win;         // a window whose maximize marker was pressed
  bool *pending_max = nullptr; // the next window's tree.<id>.maximized (next_window_maximize)
  bool raise_next = false;     // the next window comes to the front (focus_next_window)
  bool lift_next = false;      // ... without the focus (raise_next_window)
  std::vector<std::string> behind_next; // the next window opens behind these (next_window_behind)
  bool next_resizable = true;  // the next window's `resizable:` (next_window_resizable)
  bool next_modal = false;     // §5.32 the next window is a modal one (next_window_modal)
  int combo_pick = -1;
  bool moved = false;
  bool doc_press = false; // the last press was none of the UI's: the document's until its release
  int ptr_x = 0, ptr_y = 0, press_x = 0, press_y = 0;

  explicit Impl(const Options &o) : opt(o) {
    opt.cell_px_w = std::max(1, opt.cell_px_w);
    opt.cell_px_h = std::max(1, opt.cell_px_h);
  }

  int px_to_cols(float px) const { return static_cast<int>(std::lround(px / opt.cell_px_w)); }
  int px_to_rows(float px) const { return static_cast<int>(std::lround(px / opt.cell_px_h)); }
  int extent_cols(const Extent &e) const {
    if (e.unit == Unit::Px)
      return px_to_cols(e.value);
    if (e.unit == Unit::Percent)
      return static_cast<int>(std::lround(term_w * e.value / 100.0f));
    return 0;
  }
  int extent_rows(const Extent &e) const {
    if (e.unit == Unit::Px)
      return px_to_rows(e.value);
    if (e.unit == Unit::Percent)
      return static_cast<int>(std::lround(term_h * e.value / 100.0f));
    return 0;
  }
  int top_row() const { return !opt.hosted && (walk.has_menubar || last.has_menubar) ? 1 : 0; }

  Frame &top() { return stack.back(); }
  void add(fx::Element e) {
    if (!stack.empty())
      top().add(std::move(e));
  }
  Frame pop() {
    Frame f = std::move(stack.back());
    stack.pop_back();
    return f;
  }

  // A per-walk unique, frame-to-frame stable id: the push_id path plus `base`, with a repeat
  // counter when the same base recurs under the same path.
  std::string uid(const std::string &base) {
    std::string id;
    for (const std::string &s : ids) {
      id += s;
      id += '/';
    }
    id += base;
    const int n = ++id_uses[id];
    if (n > 1)
      id += "#" + std::to_string(n);
    return id;
  }

  bool is_disabled() const { return disabled > 0; }
  bool has_focus(const std::string &id) const { return !is_disabled() && focused == id; }

  // Record a leaf and append its Element (reflected, so the next event can hit-test it).
  // §13 the widgets (by id:) the core has begun whose first item is still to come, and whether it
  // came: the first item begun inside a widget stands for it (claim_ids, with the item's box key).
  std::vector<std::pair<std::string, bool>> open_ids;
  int unclaimed_ids = 0;
  void claim_ids(const std::string &box) {
    if (unclaimed_ids == 0)
      return;
    for (auto &[id, claimed] : open_ids)
      if (!claimed) {
        walk.widget_ids.emplace(id, box); // a repeated id: its first instance
        claimed = true;
      }
    unclaimed_ids = 0;
  }

  void leaf(const std::string &id, bool focusable, fx::Element el) {
    claim_ids(id);
    Item it;
    it.id = id;
    it.win = wins.empty() ? std::string() : wins.back();
    it.menu = cur_menu;
    it.group = item_groups.empty() ? std::string() : item_groups.back();
    it.area = area_now();
    it.focusable = focusable && !is_disabled();
    if (!text_colors.empty())
      el = el | fx::color(text_colors.back());
    if (it.focusable && focus_next && cur_menu.empty()) {
      focus_next = false;
      set_focus(id); // autofocus: (focus_next_widget)
    }
    if (it.focusable) {
      if (!cur_menu.empty())
        walk.menu_items[cur_menu].push_back(id);
      else
        walk.focus_order.push_back(id);
    }
    if (is_disabled())
      el = el | tl().dim();
    if (it.focusable && focused == id)
      el = el | fx::focus; // a scrolled window keeps its focused widget in view
    add(el | fx::reflect(boxes[id]));
    walk.items.push_back(std::move(it));
    last_item = id;
    last_picture_cols = 0;
  }

  // The focused widget takes the pending key event `name` (consuming it).
  bool key(const std::string &id, const char *name) {
    if (!ev_live || !has_focus(id) || ev.kind == TermEvent::Kind::Mouse || ev.key != name)
      return false;
    ev_live = false;
    consumed = true;
    return true;
  }
  bool pressed(const std::string &id) const {
    return !is_disabled() && (press_id == id || press_groups.count(id) != 0);
  }
  bool activated(const std::string &id) {
    return pressed(id) || key(id, "Return") || key(id, "Space");
  }

  // SH19 the open submenus' popups, after their dropdown's, the outermost first (each over the one
  // it opened from).
  void flush_sub_popups() {
    for (auto p = walk.sub_popups.rbegin(); p != walk.sub_popups.rend(); ++p)
      popups.push_back(std::move(*p));
    walk.sub_popups.clear();
  }

  // Hosted: an item of the menu being emitted, into the model: a tray menu's (§5.22), else the
  // bar's last menu.
  void hosted_add(FtxuiBackend::HostedMenuItem it) {
    it.depth = hosted_depth;
    if (in_tray_menu && !walk.tray.empty())
      walk.tray.back().items.push_back(std::move(it));
    else if (!walk.menus.empty())
      walk.menus.back().items.push_back(std::move(it));
  }

  // ---- pixel graphics --------------------------------------------------------------------------

  // Options::image_color with Auto resolved. Hosted output is tvision's, so it stays half-blocks
  // (Auto there means: colour, or the ramp on a terminal with none, decided as it draws).
  ImageMode mode() const {
    const ImageMode c = opt.image_color;
    if (opt.hosted)
      return pixel_mode(c) ? ImageMode::Auto : c;
    if (c != ImageMode::Auto)
      return c;
    if (term_gfx.kitty)
      return ImageMode::Kitty;
    if (term_gfx.sixel && term_gfx.cell_w > 0 && term_gfx.cell_h > 0)
      return ImageMode::Sixel; // a bitmap is placed in real pixels, so it needs the cell size
    if (term_gfx.iterm)
      return ImageMode::Iterm; // scaled to its cells by the terminal: no cell size needed
    return ImageMode::Auto;
  }
  static bool pixel_mode(ImageMode md) {
    return md == ImageMode::Kitty || md == ImageMode::Sixel || md == ImageMode::Iterm;
  }
  bool pixels() const { return pixel_mode(mode()); }
  int cell_w() const { return term_gfx.cell_w > 0 ? term_gfx.cell_w : opt.cell_px_w; }
  int cell_h() const { return term_gfx.cell_h > 0 ? term_gfx.cell_h : opt.cell_px_h; }

  void raster_size(int cols, int rows, ImageMode md, int &w, int &h) const {
    if (!pixel_mode(md)) {
      w = std::max(1, cols);
      h = std::max(1, 2 * rows);
      return;
    }
    w = std::max(1, cols * cell_w());
    h = std::max(1, rows * cell_h());
    const double px = double(w) * double(h);
    if (md != ImageMode::Sixel && opt.max_image_pixels > 0 && px > opt.max_image_pixels) {
      const double k = std::sqrt(opt.max_image_pixels / px); // the terminal scales it back up
      w = std::max(1, static_cast<int>(w * k));
      h = std::max(1, static_cast<int>(h * k));
    }
  }

  std::uint32_t next_kitty_id() {
    if (kitty_next == 0) // a random base, so another program's images in the window are safe
      kitty_next = 1 + ((std::random_device{}() & 0x7FFFu) << 8);
    const std::uint32_t id = kitty_next;
    kitty_next = kitty_next >= 0xFFFFFFu ? 1 : kitty_next + 1; // ids fit the 24-bit colour
    return id;
  }

  // The id a tile's placeholders name in this layout. A picture sent to the other slot since the
  // last layout has fully arrived by now, so they switch to it here.
  std::uint32_t kitty_id(const std::string &key) {
    KittySent &k = kitty[key];
    if (k.ids[0] == 0) {
      k.ids[0] = next_kitty_id();
      k.ids[1] = next_kitty_id();
    }
    if (k.pending) {
      k.shown ^= 1;
      k.pending = false;
    }
    return k.ids[k.shown];
  }

  // Lay picture `p` out as a pixel-mode image of cols x rows cells, recorded for this walk.
  // `keep_shape`: a picture (draw_image) is cut to the box's shape rather than stretched to it; the
  // backdrop is stretched over the screen. `tile`: a Kitty tile's columns and rows at most; a
  // canvas's are small, so a sprite that moved sends only the tiles it touched.
  std::shared_ptr<PixelGfx> pixel_image(const std::string &key, const Picture &p, PixCache &pc,
                                        int cols, int rows, ImageMode md, bool keep_shape = false,
                                        int tile = gfx::kKittyMaxCells) {
    int w = 0, h = 0;
    raster_size(cols, rows, md, w, h);
    if (pc.gen != p.gen || pc.raster.width() != w || pc.raster.height() != h) {
      // w x h has the box's shape
      const cvc::image shaped = keep_shape ? cut_to_shape(p.rgb, w, h) : p.rgb;
      pc.raster = shaped.width() == w && shaped.height() == h
                      ? shaped
                      : shaped.resized(w, h, cvc::image::resize_filter::box);
      pc.gen = p.gen;
      pc.cells = cvc::image();
    }
    const int cells_h = md == ImageMode::Kitty ? rows : 2 * rows; // a bitmap's half-block underlay
    if (pc.cells.width() != cols || pc.cells.height() != cells_h)
      pc.cells = pc.raster.resized(cols, cells_h, cvc::image::resize_filter::box);
    auto g = std::make_shared<PixelGfx>();
    g->key = key;
    g->mode = md;
    g->raster = pc.raster;
    g->cells = pc.cells;
    g->gen = p.gen;
    g->cols = cols;
    g->rows = rows;
    g->cell_w = cell_w();
    g->cell_h = cell_h();
    g->tile_cells = std::clamp(tile, 1, gfx::kKittyMaxCells);
    if (md == ImageMode::Kitty) {
      const int k = g->tile_cells;
      for (int r0 = 0; r0 < rows; r0 += k)
        for (int c0 = 0; c0 < cols; c0 += k) {
          KittyTile t;
          t.c0 = c0;
          t.r0 = r0;
          t.cols = std::min(k, cols - c0);
          t.rows = std::min(k, rows - r0);
          t.px = c0 * w / cols;
          t.py = r0 * h / rows;
          t.pw = std::max(1, (c0 + t.cols) * w / cols - t.px);
          t.ph = std::max(1, (r0 + t.rows) * h / rows - t.py);
          t.key = key + "#" + std::to_string(c0) + "," + std::to_string(r0);
          t.id = kitty_id(t.key);
          g->tiles.push_back(std::move(t));
        }
    }
    gfx_walk.push_back(g);
    return g;
  }

  // ---- canvases (CV3) --------------------------------------------------------------------------

  // A canvas row's px: a column is cell_px_w px, and a row as many as keep a px square on the
  // screen (16 on a nominal 8 x 16 cell, more on a narrower one), so a circle stays round.
  float canvas_row_px() const {
    return static_cast<float>(cell_h()) * static_cast<float>(opt.cell_px_w) /
           static_cast<float>(std::max(1, cell_w()));
  }

  // ARIADNE_CANVAS.md 5.1 the main window's canvas: the screen's cells, as many as a canvas takes
  // (a Sixel picture's within the rasterizer's side, as FtxuiBackend::canvas keeps one).
  void main_canvas_cells(int &cols, int &rows) const {
    cols = std::clamp(term_w, 1, kCanvasMaxCells);
    rows = std::clamp(term_h, 1, kCanvasMaxCells);
    if (mode() == ImageMode::Sixel) {
      cols = std::min(cols, std::max(1, canvas_raster_side / cell_w()));
      rows = std::min(rows, std::max(1, canvas_raster_side / cell_h()));
    }
  }

  // A canvas that fills (CanvasSpec::fill): the room of the window it is in, measured on the frame
  // before as a filling table's is. Down: from where it starts in the window's body to the view's
  // bottom, less what the body has after it, `share` of that; only a window with a height of its
  // own has room (one that fits its content has none, and the authored height stays). Across: the
  // width the layout gave it (a body's, a grid column's share), cut at the view's right edge, in a
  // window with a width of its own; then `ask` is the width it asks the layout for: the authored
  // one cut at that edge, which never follows the width it filled (no feedback). True when it set
  // the width. A share of 0 fills across only (CanvasSpec::line_width: a chart's, a plot's).
  bool canvas_fill(const std::string &id, double share, int &cols, int &rows, int &ask) const {
    const std::string win = wins.empty() ? std::string() : wins.back();
    const auto wi = windows.find(win);
    const auto at = [&](const std::string &k) -> const fx::Box * {
      const auto it = boxes.find(k);
      return it == boxes.end() ? nullptr : &it->second;
    };
    const fx::Box *o = at("cvo|" + id), *body = at("wbody|" + win), *view = at("wview|" + win);
    if (wi == windows.end() || !o || !body || !view)
      return false; // not laid out yet, or not in a window: the authored size
    const Win &w = wi->second;
    if (share > 0.0 && (opt.hosted || w.maximized || w.h > 0) && w.content_h > 0) {
      const int top = o->y_min - body->y_min;
      const int below = (body->y_min + w.content_h - 1) - o->y_max;
      const int room = (view->y_max - view->y_min + 1) - top - std::max(0, below);
      rows = std::max(1, static_cast<int>(std::floor(room * std::min(share, 1.0))));
    }
    if (!(opt.hosted || w.maximized || w.w > 0))
      return false;
    ask = std::max(1, std::min(cols, view->x_max - o->x_min + 1));
    cols = std::max(1, std::min(o->x_max, view->x_max) - o->x_min + 1);
    return true;
  }

  // Picture `name` as straight RGBA8, for the rasterizer: made from its RGB (over black) and alpha
  // once each time it is published again.
  const std::uint8_t *straight_pixels(const std::string &name, int &w, int &h) {
    const auto it = images.find(name);
    if (it == images.end() || it->second.rgb.empty())
      return nullptr;
    Picture &p = it->second;
    w = p.rgb.width();
    h = p.rgb.height();
    if (p.straight_gen != p.gen) {
      const std::size_t n = static_cast<std::size_t>(w) * h;
      p.straight.resize(n * 4);
      const unsigned char *c = std::as_const(p.rgb).data();
      const unsigned char *a = p.alpha.empty() ? nullptr : std::as_const(p.alpha).data();
      for (std::size_t i = 0; i < n; ++i) {
        const unsigned k = a ? a[i] : 255u;
        for (int j = 0; j < 3; ++j)
          p.straight[4 * i + j] = static_cast<std::uint8_t>(
              k == 0 ? 0u : std::min(255u, (c[3 * i + j] * 255u + k / 2) / k));
        p.straight[4 * i + 3] = static_cast<std::uint8_t>(k);
      }
      p.straight_gen = p.gen;
    }
    return p.straight.data();
  }

  // What canvas `spec` shows in `cols` x `rows` cells in mode `md`: the raster's size (the
  // rasterizer's largest, aspect kept), the maps from canvas units to the box's px (a column
  // cell_px_w, a row canvas_row_px) and on to the raster's, the pictures and the background; it is
  // rasterized again only when that changes.
  CanvasSig canvas_sig(const CanvasSpec &spec, int cols, int rows, ImageMode md,
                       CanvasAffine &to_box, CanvasAffine &to_raster) {
    const float box_w = static_cast<float>(cols) * static_cast<float>(opt.cell_px_w);
    const float box_h = static_cast<float>(rows) * canvas_row_px();
    int rw = 0, rh = 0;
    raster_size(cols, rows, md, rw, rh);
    if (rw > canvas_raster_side || rh > canvas_raster_side) {
      const double k = std::min(double(canvas_raster_side) / rw, double(canvas_raster_side) / rh);
      rw = std::clamp(static_cast<int>(rw * k), 1, canvas_raster_side);
      rh = std::clamp(static_cast<int>(rh * k), 1, canvas_raster_side);
    }
    to_box = spec.map_for(box_w, box_h);
    const double sx = rw / static_cast<double>(box_w), sy = rh / static_cast<double>(box_h);
    to_raster = CanvasAffine{to_box.a * sx, to_box.b * sy, to_box.c * sx,
                             to_box.d * sy, to_box.e * sx, to_box.f * sy};
    CanvasSig sig;
    sig.revision = spec.revision;
    const double map[6] = {to_raster.a, to_raster.b, to_raster.c,
                           to_raster.d, to_raster.e, to_raster.f};
    std::copy(map, map + 6, sig.map);
    sig.rw = rw;
    sig.rh = rh;
    sig.cols = cols;
    sig.rows = rows;
    sig.mode = md;
    sig.palette = fx::Terminal::ColorSupport();
    sig.row_px = canvas_row_px();
    if (tl().theme)
      sig.look = 4 * ui_look_serial + static_cast<std::uint64_t>(tl().depth) + 1;
    for (const auto &[src, name] : spec.pictures) {
      const auto it = name.empty() ? images.end() : images.find(name);
      sig.pictures.emplace_back(src + '\x1F' + name, it == images.end() ? -1L : it->second.gen);
    }
    std::sort(sig.pictures.begin(), sig.pictures.end());
    if (spec.has_background) {
      const Backdrop &bd = spec.background;
      sig.has_bg = true;
      sig.bg_fill = bd.has_fill;
      std::copy(bd.fill, bd.fill + 3, sig.fill);
      sig.bg_opacity = bd.opacity;
      sig.bg_fit = bd.fit;
      if (!bd.image.empty() && bd.terminal != BackdropTerminal::Off) {
        sig.bg_image = bd.image;
        const auto it = images.find(bd.image);
        sig.bg_gen = it == images.end() ? -1L : it->second.gen;
      }
    }
    return sig;
  }

  // Rasterize canvas `spec` into `cv` (its picture, its cells, its texts as cells), as `sig` says:
  // the primitives mapped by `to_raster` into sig.rw x sig.rh px, their texts placed by `to_box`
  // in the box's px (a column cell_px_w px, a row sig.row_px).
  // Returns the rasterizer's warning, if it had one.
  std::string make_canvas(CanvasPic &cv, CanvasSig sig, const CanvasSpec &spec,
                          const CanvasAffine &to_box, const CanvasAffine &to_raster) {
    ++canvas_rasters;
    const int cols = sig.cols, rows = sig.rows, rw = sig.rw, rh = sig.rh;
    const bool px = pixel_mode(sig.mode);
    std::vector<CanvasPrim> prims;
    if (spec.prims)
      prims = canvas_prims_in_box(*spec.prims, to_raster);
    // A stroke wider than a hairline (CV8a: a chart's lines, CanvasStroke::width_px in the box's
    // px) keeps that width: in raster px its share of one (a half-block's is a column), at least 1.
    const double wscale = std::sqrt((rw / (static_cast<double>(cols) * opt.cell_px_w)) *
                                    (rh / (static_cast<double>(rows) * sig.row_px)));
    for (CanvasPrim &p : prims)
      if (auto *st = std::get_if<CanvasStroke>(&p.what); st && st->width_px > 1.0f)
        st->width_px = std::max(1.0f, static_cast<float>(st->width_px * wscale));
    // The background (§10.2): its colour under everything, its picture as the first primitive.
    CanvasColor under{0.0f, 0.0f, 0.0f, 0.0f};
    if (sig.has_bg && sig.bg_fill)
      under = CanvasColor{sig.fill[0], sig.fill[1], sig.fill[2], sig.bg_opacity};
    if (sig.has_floor) // the background's colour over it: every pixel is opaque
      under = CanvasColor{under.r * under.a + sig.floor[0] * (1.0f - under.a),
                          under.g * under.a + sig.floor[1] * (1.0f - under.a),
                          under.b * under.a + sig.floor[2] * (1.0f - under.a), 1.0f};
    if (!sig.bg_image.empty()) {
      CanvasImage im;
      im.image = "\x1F" + sig.bg_image; // a published name, not a shape's src
      const float q[8] = {0.0f, 0.0f, float(rw), 0.0f, float(rw), float(rh), 0.0f, float(rh)};
      std::copy(q, q + 8, im.quad);
      im.opacity = sig.bg_opacity;
      im.fit = sig.bg_fit == ImageFit::Contain ? CanvasFit::Contain
               : sig.bg_fit == ImageFit::Fill  ? CanvasFit::Fill
                                               : CanvasFit::Cover;
      CanvasPrim bp;
      bp.what = std::move(im);
      prims.insert(prims.begin(), std::move(bp));
    }
    const auto lookup = [&](const std::string &src, int &w, int &h, const std::uint8_t *&out) {
      std::string name;
      if (!src.empty() && src[0] == '\x1F') {
        name = src.substr(1);
      } else {
        const auto it = spec.pictures.find(src);
        if (it == spec.pictures.end() || it->second.empty())
          return false;
        name = it->second;
      }
      out = straight_pixels(name, w, h);
      return out != nullptr;
    };
    // A frame's worth of work at most: the walk runs on the UI thread.
    std::vector<std::string> warns;
    const std::vector<std::uint8_t> rgba =
        rasterize_canvas(prims, rw, rh, under, lookup, &warns, std::size_t(1) << 24);

    auto d = std::make_shared<CanvasDraw>();
    d->cols = cols;
    d->rows = rows;
    const std::size_t ncells = static_cast<std::size_t>(cols) * rows;
    // Each cell's pixels: their colour weighted by alpha, alpha summed, the most opaque.
    std::vector<float> sum(ncells * 3, 0.0f), wsum(ncells, 0.0f);
    std::vector<unsigned char> most(ncells, 0);
    std::vector<int> col_of(static_cast<std::size_t>(rw));
    for (int x = 0; x < rw; ++x)
      col_of[static_cast<std::size_t>(x)] = std::min(cols - 1, x * cols / rw);
    for (int y = 0; y < rh; ++y) {
      const std::size_t row = static_cast<std::size_t>(std::min(rows - 1, y * rows / rh)) * cols;
      const std::uint8_t *p = rgba.data() + static_cast<std::size_t>(y) * rw * 4;
      for (int x = 0; x < rw; ++x, p += 4) {
        if (p[3] == 0)
          continue;
        const std::size_t i = row + col_of[static_cast<std::size_t>(x)];
        const float a = p[3] / 255.0f;
        sum[3 * i] += p[0] * a;
        sum[3 * i + 1] += p[1] * a;
        sum[3 * i + 2] += p[2] * a;
        wsum[i] += a;
        most[i] = std::max(most[i], p[3]);
      }
    }
    // A pixel at least a quarter opaque is drawn, in its own colour: a terminal has no colour to
    // blend a translucent one with.
    constexpr unsigned char kSolid = 64;
    std::vector<unsigned char> drawn(ncells, 0);
    if (px) {
      d->clear.assign(ncells, 1);
      for (std::size_t i = 0; i < ncells; ++i) {
        d->clear[i] = most[i] >= kSolid ? 0 : 1;
        drawn[i] = d->clear[i] ? 0 : 1;
      }
      // The picture the pixel modes send: RGB over black. A new gen only when its pixels moved,
      // so an equal picture is neither sent again (Kitty) nor encoded again (Sixel).
      cvc::image rgb(rw, rh, cvc::image::pixel_format::RGB, cvc::image::data_type::u8);
      unsigned char *o = rgb.data();
      const std::size_t n = static_cast<std::size_t>(rw) * rh;
      for (std::size_t k = 0; k < n; ++k) {
        const unsigned a = rgba[4 * k + 3];
        for (int j = 0; j < 3; ++j)
          o[3 * k + j] = static_cast<unsigned char>((rgba[4 * k + j] * a + 127u) / 255u);
      }
      const std::uint64_t h =
          hash_pixels(std::as_const(rgb).data(), rw, rh, rgb.row_stride_bytes());
      if (h != cv.hash || cv.pic.rgb.width() != rw || cv.pic.rgb.height() != rh) {
        cv.pic.rgb = rgb;
        cv.pic.gen = ++image_gen;
        cv.hash = h;
      }
    } else {
      d->half.resize(ncells);
      cv.pic = Picture{};
      cv.hash = 0;
      const auto pixel = [&](int c, int y) {
        const int x = std::min(rw - 1, c * rw / cols);
        return rgba.data() + (static_cast<std::size_t>(std::min(rh - 1, y)) * rw + x) * 4;
      };
      for (int r = 0; r < rows; ++r)
        for (int c = 0; c < cols; ++c) {
          const std::uint8_t *top = pixel(c, (2 * r) * rh / (2 * rows));
          const std::uint8_t *bot = pixel(c, (2 * r + 1) * rh / (2 * rows));
          const bool t = top[3] >= kSolid, b = bot[3] >= kSolid;
          if (!t && !b)
            continue;
          const std::size_t i = static_cast<std::size_t>(r) * cols + c;
          CanvasDraw::Half &h = d->half[i];
          drawn[i] = 1;
          const std::uint8_t *f = t ? top : bot;
          if (spec.solid_cells && t && b && top[0] == bot[0] && top[1] == bot[1] &&
              top[2] == bot[2]) { // one colour on whole cells: a space on it (CV8b)
            h.glyph = " ";
            h.fg = fx::Color::Default;
            h.bg = fx::Color::RGB(f[0], f[1], f[2]);
            continue;
          }
          h.glyph = t ? "\xe2\x96\x80" : "\xe2\x96\x84"; // ▀ ▄
          h.fg = fx::Color::RGB(f[0], f[1], f[2]);
          h.bg = t && b ? fx::Color::RGB(bot[0], bot[1], bot[2]) : fx::Color::Default;
        }
    }
    canvas_text_cells(*d, spec, to_box, sig.row_px, drawn, sum, wsum);
    cv.draw = std::move(d);
    cv.sig = std::move(sig);
    return warns.empty() ? std::string() : warns.front();
  }

  // A canvas's texts (CanvasText) as cells over its picture, upright, as the core laid them out in
  // the box's px: a piece's column from its left edge, each line on the row its middle falls in
  // (the next free one, where two lines would share a row). A cell the picture drew in takes its
  // colour there as background; a text in the default colour (text_rgb) takes the colour of what it
  // is in (the terminal's own, or the look's), or black or white over the picture. One of
  // text_style::own takes its cells from the picture.
  void canvas_text_cells(CanvasDraw &d, const CanvasSpec &spec, const CanvasAffine &to_box,
                         float row_px, std::vector<unsigned char> &drawn,
                         const std::vector<float> &sum, const std::vector<float> &wsum) {
    // The default colour as the core packed it (text_rgb), and a code run's two under
    // `terminal: theme`; under `own` white on grey 23, whatever the terminal's colours.
    const TermLook &t_look = tl();
    std::uint32_t default_text = kCanvasDefaultText;
    if (const auto c = t_look.canvas_role(UiRole::text))
      default_text = c->r | (std::uint32_t(c->g) << 8) | (std::uint32_t(c->b) << 16);
    fx::Color code_fg = fx::Color::White;
    if (t_look.theme)
      if (const TermPair p = ui_term_pair(t_look.look, UiRole::text, UiRole::code, t_look.depth);
          !p.inverse) {
        code_fg = fx_color(p.fg);
        d.code = fx_color(p.bg);
      }
    d.text_at.assign(static_cast<std::size_t>(d.cols) * d.rows, -1);
    if (!spec.prims)
      return;
    const float cpw = static_cast<float>(opt.cell_px_w);
    for (const CanvasPrim &p : *spec.prims) {
      const auto *t = std::get_if<CanvasText>(&p.what);
      if (!t || t->pieces.empty())
        continue;
      double ax = 0, ay = 0;
      to_box.apply(t->x, t->y, ax, ay);
      const double left = ax + t->box_x, top = ay + t->box_y;
      int row = -1, last_row = INT_MIN;
      float line = -1e30f;
      double middle = 0.0; // the line's middle, the box's px: where its cells are hit
      for (const CanvasTextPiece &k : t->pieces) {
        if (k.line_y != line) { // a new line
          line = k.line_y;
          middle = top + k.line_y + k.line_h / 2.0;
          row = static_cast<int>(std::floor(middle / row_px));
          if (row <= last_row)
            row = last_row + 1;
          last_row = row;
        }
        if (row < 0 || row >= d.rows || ((k.rgba >> 24) & 0xFFu) == 0)
          continue;
        const bool fallback = (k.rgba & 0xFFFFFFu) == default_text;
        const bool code = (k.style & text_style::code) != 0;
        const bool own = (k.style & text_style::own) != 0;
        int col = static_cast<int>(std::lround((left + k.x) / cpw));
        const int col0 = col; // the piece's first cell: a cell's hit is its share of the piece
        std::size_t prev = SIZE_MAX; // the text cell the last cluster went in
        for (std::size_t i = 0; i < k.text.size();) {
          const std::size_t j = cvc::text::next_grapheme(k.text, i);
          std::string g = k.text.substr(i, j - i);
          i = j;
          if (g == "\t")
            g = " ";
          const int gw = cvc::text::grapheme_width(g);
          if (gw <= 0) { // a lone mark: with the cluster before it; a control: nothing
            if (prev != SIZE_MAX && cvc::text::joins_previous(g)) {
              std::string &pg = d.texts[prev].glyph;
              if ((fx::string_width(pg + g) == 2) == (fx::string_width(pg) == 2))
                pg += g;
            }
            continue;
          }
          if (col < 0 || col + gw > d.cols) {
            col += gw;
            prev = SIZE_MAX;
            continue;
          }
          const std::vector<std::string> cells = ftxui_cells(g, gw);
          for (int c = 0; c < gw; ++c) {
            if (own) {
              const std::size_t i0 = static_cast<std::size_t>(row) * d.cols + col + c;
              if (d.text_at[i0] >= 0) // under the texts there
                continue;
              drawn[i0] = 0;
              if (d.clear.empty())
                d.half[i0].glyph = nullptr;
              else
                d.clear[i0] = 1;
            }
            CanvasDraw::Text cell;
            cell.col = col + c;
            cell.row = row;
            cell.glyph = cells[static_cast<std::size_t>(c)];
            cell.style = k.style;
            cell.link = k.link >= 0;
            cell.hit_x = static_cast<float>(left + k.x + (cell.col - col0 + 0.5) * cpw);
            cell.hit_y = static_cast<float>(middle);
            const std::size_t at = static_cast<std::size_t>(row) * d.cols + cell.col;
            cell.has_bg = drawn[at] != 0 && wsum[at] > 0.0f;
            unsigned char bg[3] = {0, 0, 0};
            if (cell.has_bg) {
              for (int q = 0; q < 3; ++q)
                bg[q] = static_cast<unsigned char>(
                    std::clamp(sum[3 * at + q] / wsum[at], 0.0f, 255.0f));
              cell.bg = fx::Color::RGB(bg[0], bg[1], bg[2]);
            }
            // Code is on its own box, whatever is under it: that box's text colour there.
            if (!fallback)
              cell.fg = fx::Color::RGB(k.rgba & 0xFF, (k.rgba >> 8) & 0xFF, (k.rgba >> 16) & 0xFF);
            else if (code)
              cell.fg = code_fg;
            else if (cell.has_bg)
              cell.fg =
                  (bg[0] * 3 + bg[1] * 6 + bg[2]) / 10 > 140 ? fx::Color::Black : fx::Color::White;
            cell.own_fg = !own && (!fallback || code || cell.has_bg);
            if (c == 0)
              prev = d.texts.size();
            d.text_at[at] = static_cast<int>(d.texts.size());
            d.texts.push_back(std::move(cell));
          }
          col += gw;
        }
      }
    }
  }

  // The bytes that bring the terminal up to date with the frame last drawn (take_graphics).
  std::string emit_graphics() {
    std::string out;
    const long frame = ++gfx_frames;
    const int colors = term_gfx.sixel_colors > 0 ? term_gfx.sixel_colors : 256;
    for (const std::shared_ptr<PixelGfx> &gp : gfx_shown) {
      const PixelGfx &g = *gp;
      if (!g.drawn || g.raster.empty())
        continue;
      const unsigned char *raster = std::as_const(g.raster).data();
      const std::size_t stride = g.raster.row_stride_bytes();
      if (g.mode == ImageMode::Kitty) {
        for (const KittyTile &t : g.tiles) {
          KittySent &k = kitty[t.key];
          k.frame = frame;
          const bool same_place =
              k.has[k.shown] && k.w == t.pw && k.h == t.ph && k.cols == t.cols && k.rows == t.rows;
          const int other = k.shown ^ 1;
          // Once the picture stops changing, the other id's older picture is no longer needed.
          const auto free_other = [&] {
            if (!k.pending && k.has[other]) {
              out += gfx::kitty_delete(k.ids[other]);
              k.has[other] = false;
            }
          };
          if (same_place && k.gen == g.gen) {
            free_other();
            continue; // the same picture, already there
          }
          const unsigned char *origin =
              raster + static_cast<std::size_t>(t.py) * stride + static_cast<std::size_t>(t.px) * 3;
          const std::uint64_t hash = hash_pixels(origin, t.pw, t.ph, stride);
          if (!same_place) { // the first picture, or a new size: under the id the cells name now
            out += gfx::kitty_transmit(origin, t.pw, t.ph, stride, k.ids[k.shown], t.cols, t.rows);
            k.has[k.shown] = true;
            k.pending = false;
          } else if (hash != k.hash) { // a new picture: to the other id (see KittySent)
            out += gfx::kitty_transmit(origin, t.pw, t.ph, stride, k.ids[other], t.cols, t.rows);
            k.has[other] = true;
            k.pending = true;
          } else { // a frame published again unchanged is not re-sent
            free_other();
          }
          k.gen = g.gen;
          k.hash = hash;
          k.w = t.pw;
          k.h = t.ph;
          k.cols = t.cols;
          k.rows = t.rows;
        }
        continue;
      }
      if (g.visible.size() != static_cast<std::size_t>(g.cols) * g.rows)
        continue; // Sixel / Iterm from here
      // A bitmap that reaches the screen's last row makes some terminals scroll (the cursor moves
      // below it), so that row keeps the half-blocks.
      std::vector<unsigned char> mask = g.visible;
      for (int r = 0; r < g.rows; ++r)
        if (g.box.y_min + r >= g.screen_h - 1)
          std::fill_n(mask.begin() + static_cast<std::ptrdiff_t>(r) * g.cols, g.cols, 0);
      // A bitmap is whole six-pixel bands tall, so its last band may reach into the row below.
      // Where that row shows the image too, let it: those pixels are the image's own there.
      // Elsewhere stop short, and the half-blocks show in the few pixels left. A terminal that
      // gives a bitmap the cells it touches crops an older one under a newer one, so draw top
      // first: the rectangle reached into always starts lower than the one reaching.
      std::vector<gfx::CellRect> rects = gfx::cover_rects(mask, g.cols, g.rows);
      std::stable_sort(rects.begin(), rects.end(),
                       [](const gfx::CellRect &a, const gfx::CellRect &b) { return a.y < b.y; });
      for (const gfx::CellRect &rc : rects) {
        SixelCached &sc =
            sixel_cache[g.key + "@" + std::to_string(rc.x) + "," + std::to_string(rc.y) + "," +
                        std::to_string(rc.w) + "," + std::to_string(rc.h)];
        if (g.mode == ImageMode::Iterm) {
          // The terminal scales the image to the rectangle's cells, so its pixels are the raster's
          // share of them, at whatever resolution the raster has.
          const int x0 = rc.x * g.raster.width() / g.cols;
          const int x1 = (rc.x + rc.w) * g.raster.width() / g.cols;
          const int y0 = rc.y * g.raster.height() / g.rows;
          const int y1 = (rc.y + rc.h) * g.raster.height() / g.rows;
          if (x1 <= x0 || y1 <= y0)
            continue;
          if (sc.stale(g, x1 - x0, y1 - y0)) {
            const unsigned char *origin =
                raster + static_cast<std::size_t>(y0) * stride + static_cast<std::size_t>(x0) * 3;
            sc.bytes = gfx::iterm_image(origin, x1 - x0, y1 - y0, stride, rc.w, rc.h);
            sc.made_from(g, x1 - x0, y1 - y0);
          }
        } else {
          bool below_shows = rc.y + rc.h < g.rows;
          for (int k = rc.x; k < rc.x + rc.w && below_shows; ++k)
            below_shows = mask[static_cast<std::size_t>(rc.y + rc.h) * g.cols + k] != 0;
          const int pw = rc.w * g.cell_w;
          const int ph = (rc.h * g.cell_h + (below_shows ? 5 : 0)) / 6 * 6;
          if (pw <= 0 || ph <= 0 || (rc.y * g.cell_h + ph) > g.raster.height() ||
              (rc.x + rc.w) * g.cell_w > g.raster.width())
            continue;
          if (sc.stale(g, pw, ph)) {
            const unsigned char *origin = raster +
                                          static_cast<std::size_t>(rc.y) * g.cell_h * stride +
                                          static_cast<std::size_t>(rc.x) * g.cell_w * 3;
            sc.bytes = gfx::sixel_encode(origin, pw, ph, stride, colors);
            sc.made_from(g, pw, ph);
          }
        }
        sc.frame = frame;
        // Save the cursor (DECSC), draw at the rectangle's top-left cell, put it back (DECRC).
        out += '\x1b';
        out += "7\x1b[" + std::to_string(g.box.y_min + rc.y + 1) + ";" +
               std::to_string(g.box.x_min + rc.x + 1) + "H";
        out += sc.bytes;
        out += '\x1b';
        out += '8';
      }
    }
    for (auto it = kitty.begin(); it != kitty.end();) {
      if (it->second.frame == frame) {
        ++it;
        continue;
      }
      for (int slot = 0; slot < 2; ++slot) // no longer drawn: free it in the terminal
        if (it->second.has[slot])
          out += gfx::kitty_delete(it->second.ids[slot]);
      it = kitty.erase(it);
    }
    for (auto it = sixel_cache.begin(); it != sixel_cache.end();)
      it = it->second.frame == frame ? std::next(it) : sixel_cache.erase(it);
    return out;
  }

  std::string release_graphics() {
    std::string out;
    for (const auto &k : kitty)
      for (int slot = 0; slot < 2; ++slot)
        if (k.second.has[slot])
          out += gfx::kitty_delete(k.second.ids[slot]);
    kitty.clear();
    sixel_cache.clear();
    return out;
  }

  // ---- focus / windows / menus -----------------------------------------------------------------

  const Item *find_item(const Walk &w, const std::string &id) const {
    for (const Item &it : w.items)
      if (it.id == id)
        return &it;
    return nullptr;
  }

  void raise(const std::string &win) {
    if (!win.empty())
      windows[win].z = ++z_top;
  }

  // `win` directly behind the one of `ids` furthest back, when one of them has been drawn: that
  // one and every window over it move up by one.
  void put_behind(const std::string &win, const std::vector<std::string> &ids) {
    long at = 0;
    for (const std::string &id : ids)
      if (const auto w = windows.find(id); w != windows.end() && id != win && w->second.z > 0)
        at = at == 0 ? w->second.z : std::min(at, w->second.z);
    if (at == 0)
      return;
    for (auto &[id, w] : windows)
      if (w.z >= at)
        ++w.z;
    ++z_top;
    windows[win].z = at;
  }

  void set_focus(const std::string &id) {
    if (focused == id)
      return;
    if (!focused.empty() && edits.count(focused))
      blur_commit.insert(focused); // the field it leaves commits on the next walk
    focused = id;
    if (const Item *it = find_item(last, id)) {
      raise(it->win);
      if (!opt.hosted)
        focus_win = it->win;
    }
  }

  void focus_step(int dir) {
    std::vector<std::string> scoped; // hosted: focus moves stay inside the window input is for
    if (opt.hosted)
      for (const std::string &id : last.focus_order)
        if (const Item *it = find_item(last, id); it && it->win == host_window)
          scoped.push_back(id);
    const std::vector<std::string> &order = opt.hosted ? scoped : last.focus_order;
    if (order.empty())
      return;
    const int n = static_cast<int>(order.size());
    const auto at = std::find(order.begin(), order.end(), focused);
    int i = at == order.end() ? (dir > 0 ? 0 : n - 1)
                              : (static_cast<int>(at - order.begin()) + dir + n) % n;
    set_focus(order[static_cast<std::size_t>(i)]);
    // Moved by the keys: its window follows the focus again, however the wheel left it.
    if (const Item *it = find_item(last, focused); it && windows.count(it->win))
      windows[it->win].scroll_top = windows[it->win].scroll_left = -1;
  }

  // Scroll window `win`'s body `dir` notches (3 rows each, up < 0), from where it shows now.
  // False when it has nothing to scroll (no such window, or all of it shows).
  bool scroll_window(const std::string &win, int dir) {
    const auto it = windows.find(win);
    if (win.empty() || it == windows.end())
      return false;
    Win &w = it->second;
    const int max_top = std::max(0, w.content_h - w.view_h);
    if (w.view_h <= 0 || max_top == 0)
      return false;
    int top = w.scroll_top;
    if (top < 0) { // following the focus: from the row the frame shows at its top
      const auto body = boxes.find("wbody|" + win), view = boxes.find("wview|" + win);
      top =
          body != boxes.end() && view != boxes.end() ? view->second.y_min - body->second.y_min : 0;
    }
    w.scroll_top = std::clamp(top + 3 * dir, 0, max_top);
    return true;
  }
  // A body laid out in `view_h` rows with its first row at `top` (a frame centres the focused
  // row, so the focus goes half a view below it).
  static fx::Element scrolled(fx::Element body, int top, int view_h) {
    return body | fx::focusPosition(0, top + std::max(0, view_h - 1) / 2);
  }

  void open_menu_at(const std::string &title) {
    if (open_menu.empty())
      focus_before_menu = focused;
    open_menu = title;
    open_subs.clear();
    const auto it = last.menu_items.find(title);
    focused = (it != last.menu_items.end() && !it->second.empty()) ? it->second.front() : "";
  }

  void close_menu() {
    if (open_menu.empty())
      return;
    open_menu.clear();
    open_subs.clear();
    focused = focus_before_menu;
  }

  // ---- §5.30 a document's context_menu: areas -------------------------------------------------

  // A context area's key: the core's id under the push_id path, so a repeated group's are apart.
  std::string ctx_key(const char *id) const {
    std::string key;
    for (const std::string &s : ids) {
      key += s;
      key += '/';
    }
    return key + (id ? id : "");
  }

  // The document's context_menu: a menu at `it` (a leaf, or null) in window `win` takes: the
  // innermost area around it, else its window's, else over no window the document's, as walk `w`
  // drew them; "" none.
  static std::string area_for(const Item *it, const std::string &win, const Walk &w) {
    if (it && !it->area.empty())
      return it->area;
    if (!win.empty()) {
      const auto m = w.window_menus.find(win);
      return m != w.window_menus.end() ? m->second : std::string();
    }
    return w.main_menu;
  }

  // Open the context menu at cell (x, y) of window `win`: leaf's own entries (none without one),
  // then area's items (none for ""), asked for `via` the pointer or a key on item `at` (the leaf
  // under the pointer or with the focus; null none); (px, py) is where, as the core hears it.
  void open_menu_of(const Item *leaf, const std::string &area, const std::string &win, int x, int y,
                    const char *via, float px, float py, const Item *at) {
    if (leaf) {
      open_context(*leaf, x, y);
    } else {
      ctx = ContextMenu{};
      ctx.win = win;
      ctx.x = x;
      ctx.y = y;
    }
    ctx.area = area;
    ctx.via = via;
    ctx.px = px;
    ctx.py = py;
    ctx.from.clear();
    if (at) {
      ctx.from.push_back(at->id);
      for (const Item *g : groups_around(at))
        ctx.from.push_back(g->id);
    }
    ++ctx_serial;
  }
  // Whether the menu just opened (the core not told yet) was asked for on item `id` or inside it.
  bool menu_asked_on(const std::string &id) const {
    return context_open() && !ctx.told &&
           std::find(ctx.from.begin(), ctx.from.end(), id) != ctx.from.end();
  }

  // A document item of the open menu, as the core emits it in the walk (collecting: between
  // begin_context_menu and end_context_menu): kept as a row, and true when it is the one picked.
  bool ctx_row(const std::string &label, bool toggle, bool checked, bool sep = false,
               bool submenu = false) {
    FtxuiBackend::HostedMenuItem r;
    r.id = uid("cx|" + label);
    r.label = label;
    r.toggle = toggle;
    r.checked = checked;
    r.separator = sep;
    r.submenu = submenu;
    r.depth = ctx_depth;
    r.disabled = is_disabled(); // shown, never run (a contributed part's name, ARIADNE_SHELL 4.7)
    const bool hit = !sep && !submenu && !r.disabled && !ctx.pick.empty() && ctx.pick == r.id;
    if (hit) {
      ctx.pick.clear();
      ctx_ran = true; // the walk's end closes the menu
    }
    ctx.rows_next.push_back(std::move(r));
    return hit;
  }
  // The open menu's entries: its leaf's own, then its document rows.
  int ctx_count() const { return static_cast<int>(ctx.entries.size() + ctx.rows.size()); }
  bool ctx_selectable(int i) const {
    const int e = static_cast<int>(ctx.entries.size());
    if (i < 0 || i >= ctx_count())
      return false;
    if (i < e)
      return ctx.enabled[static_cast<std::size_t>(i)];
    const FtxuiBackend::HostedMenuItem &r = ctx.rows[static_cast<std::size_t>(i - e)];
    return !r.separator && !r.submenu && !r.disabled;
  }

  std::string window_at(int x, int y) const {
    std::string best;
    long best_z = -1;
    for (const std::string &w : shown.windows) {
      const auto b = boxes.find("win|" + w);
      const auto wi = windows.find(w);
      if (b == boxes.end() || wi == windows.end() || !inside(b->second, x, y))
        continue;
      if (wi->second.z > best_z) {
        best_z = wi->second.z;
        best = w;
      }
    }
    return best;
  }

  // The pointer at (x, y) is over the UI, as ImGui's WantCaptureMouse says: a window (hosted, the
  // window whose body this is; the desktop's is none), the menu bar, an open menu, or anywhere
  // while a combo's list is open (it takes every press and the wheel). A move or a press there is
  // the UI's when no widget takes it, so the main window's canvas (§8.4), the document's
  // on_pointer: and a scene behind the windows do not get it.
  bool over_ui(int x, int y) const {
    if (opt.hosted)
      return !host_window.empty();
    if (!open_combo.empty() || y < top_row() || !window_at(x, y).empty())
      return true;
    if (open_menu.empty())
      return false;
    const auto over = [&](const std::string &menu) {
      const auto b = boxes.find("menud|" + menu);
      return b != boxes.end() && inside(b->second, x, y);
    };
    if (over(open_menu))
      return true;
    for (const std::string &sub : open_subs)
      if (over(sub))
        return true;
    return false;
  }

  // The item groups `it` is inside, in the frame last drawn, innermost first.
  std::vector<const Item *> groups_around(const Item *it) const {
    std::vector<const Item *> out;
    for (const Item *g = it ? find_item(shown, it->group) : nullptr; g;
         g = find_item(shown, g->group))
      out.push_back(g);
    return out;
  }
  void set_hovered(const Item *it) {
    hovered = it ? it->id : "";
    hover_groups.clear();
    for (const Item *g : groups_around(it))
      hover_groups.insert(g->id);
  }

  // §5.20 the link under (x, y) when `it` is a rich text with one there, else `it`.
  const Item *link_at(const Item *it, int x, int y) const {
    if (!it || !it->rich)
      return it;
    for (const auto &[k, b] : it->rich->pieces)
      if (inside(b, x, y))
        if (const Item *l = find_item(shown, it->id + "/" + std::to_string(k)))
          return l;
    return it;
  }

  // §5.20 the width a rich text is laid out at before its box is known: the inside of the window
  // it is in (Frame::cols), less the gutter of each item group around it that has one.
  int rich_width() const {
    int gutters = 0;
    for (auto f = stack.rbegin(); f != stack.rend(); ++f) {
      if (f->type == Frame::Type::ItemGroup && (f->focusable || f->highlight))
        ++gutters;
      if (f->type == Frame::Type::Window && f->cols > 0)
        return std::max(1, f->cols - gutters);
    }
    return std::max(1, term_w - 4 - gutters);
  }

  const Item *item_at(int x, int y, const std::string &win, const std::string &menu) const {
    for (const Item &it : shown.items) {
      if (it.win != win || it.menu != menu)
        continue;
      const auto b = boxes.find(it.id);
      if (b != boxes.end() && inside(b->second, x, y))
        return &it;
    }
    return nullptr;
  }

  // ---- §5.28 context menus ---------------------------------------------------------------------

  // The leaf just emitted has a context menu of KIND that copies SHOWN (or next_item_copy's text).
  // A menu item has one only when next_item_copy gave it one.
  void leaf_menu(Menu kind, const std::string &shown, bool menu_item = false) {
    const bool given = have_next_copy;
    have_next_copy = false;
    if ((menu_item && !given) || walk.items.empty())
      return;
    Item &it = walk.items.back();
    it.ctx = kind;
    it.copy = given ? next_copy : shown;
  }

  // The leaf with a context menu at cell (x, y): the innermost (the last drawn) of those there.
  const Item *menu_item_at(int x, int y, const std::string &win, const std::string &menu) const {
    const Item *found = nullptr;
    for (const Item &it : shown.items) {
      if (it.ctx == Menu::None || it.win != win || it.menu != menu)
        continue;
      const auto b = boxes.find(it.id);
      if (b != boxes.end() && inside(b->second, x, y))
        found = &it;
    }
    return found;
  }

  bool context_open() const { return !ctx.on.empty() || !ctx.area.empty(); }
  void close_context() { ctx = ContextMenu{}; }

  // Open IT's menu at cell (x, y).
  void open_context(const Item &it, int x, int y) {
    ContextMenu c;
    c.on = it.id;
    c.win = it.win;
    c.menu = it.menu;
    c.x = x;
    c.y = y;
    c.kind = it.ctx;
    c.copy = it.copy;
    c.masked = it.masked;
    c.save = it.save;
    switch (it.ctx) {
    case Menu::Field: {
      const auto e = edits.find(it.id);
      const std::string &t = e != edits.end() ? e->second.text : it.copy;
      const bool can = !it.masked && !t.empty();
      c.entries = {"Cut", "Copy", "Paste", "Select all"};
      c.enabled = {can, can, true, !t.empty()};
      break;
    }
    case Menu::View: {
      const auto v = text_views.find(it.id);
      const auto b = boxes.find(it.id);
      if (v != text_views.end() && b != boxes.end()) {
        const int row = v->second.top + (y - b->second.y_min - v->second.label_rows);
        if (row >= 0 && row < static_cast<int>(v->second.row_line.size())) {
          const auto span = v->second.row_line[static_cast<std::size_t>(row)];
          c.line = v->second.text.substr(span.first, span.second - span.first);
        }
      }
      c.entries = {"Copy line", "Copy all"};
      c.enabled = {!c.line.empty(), !c.copy.empty()};
      break;
    }
    case Menu::Save: // §5.29 a picture
      c.entries = {c.save && c.save->video ? "Save video..." : "Save image..."};
      c.enabled = {c.save != nullptr};
      break;
    default:
      c.entries = {"Copy"};
      c.enabled = {!c.copy.empty()};
      break;
    }
    c.hi = 0;
    while (c.hi < static_cast<int>(c.enabled.size()) - 1 && !c.enabled[c.hi])
      ++c.hi;
    ctx = std::move(c);
  }

  // Shift+F10 or the Menu key: the focused leaf's menu, under it. A focused item group with none
  // of its own (a picture with fullscreen: true, a clickable card) has its picture's Save. The
  // document's context_menu: around the focus (§5.30) adds its items, or with no leaf menu is the
  // menu; with nothing focused, the window the input is for (hosted) or the document's own.
  bool open_context_focused() {
    const Item *focus = focused.empty() ? nullptr : find_item(last, focused);
    const Item *it = focus;
    if (!it || it->ctx == Menu::None)
      for (const Item &in : last.items)
        if (in.group == focused && in.ctx == Menu::Save) {
          it = &in;
          break;
        }
    const Item *leaf = it && it->ctx != Menu::None ? it : nullptr;
    const std::string win = focus ? focus->win : (opt.hosted ? host_window : std::string());
    const std::string area = area_for(focus, win, last);
    if (!leaf && area.empty())
      return false;
    int x = 0, y = top_row();
    if (const Item *at = leaf ? leaf : focus) {
      const auto b = boxes.find(at->id);
      if (b != boxes.end()) {
        x = b->second.x_min;
        y = b->second.y_max + 1;
      }
    } else if (!win.empty() && !opt.hosted) {
      const auto b = boxes.find("win|" + win);
      if (b != boxes.end()) {
        x = b->second.x_min + 1;
        y = b->second.y_min + 1;
      }
    }
    open_menu_of(leaf, area, win, x, y, "key", 0.0f, 0.0f, focus);
    return true;
  }

  // The field's edit, made from its value when it is not being edited.
  Edit &field_edit(const std::string &id, const std::string &value) {
    auto e = edits.find(id);
    if (e == edits.end())
      e = edits.emplace(id, Edit{value, value.size()}).first;
    return e->second;
  }

  void copy_out(const std::string &text) {
    if (self && !text.empty())
      self->clipboard_copy(text);
  }

  // Entry I of the open menu, picked.
  void context_pick(int i) {
    const int own = static_cast<int>(ctx.entries.size());
    if (i >= own && ctx_selectable(i)) { // §5.30 a document item: the next walk runs it
      ctx.pick = ctx.rows[static_cast<std::size_t>(i - own)].id;
      return;
    }
    if (i < 0 || i >= own || !ctx.enabled[i]) {
      close_context();
      return;
    }
    const std::string what = ctx.entries[static_cast<std::size_t>(i)];
    ContextMenu c = ctx;
    close_context();
    if (const Item *it = find_item(last, c.on)) // its value now (a commit since it was drawn)
      c.copy = it->copy;
    if (c.kind == Menu::Save) { // §5.29 the core saves it, from its next drain
      if (self && c.save)
        self->media_save_chosen(*c.save);
      return;
    }
    if (c.kind != Menu::Field) {
      copy_out(what == "Copy line" ? c.line : c.copy);
      return;
    }
    // A Copy leaves a field that is not being edited as it is; Cut and Select all edit it.
    const auto e = edits.find(c.on);
    if (what == "Copy") {
      copy_out(e == edits.end()       ? c.copy
               : e->second.selected() ? e->second.selection()
                                      : e->second.text);
    } else if (what == "Cut") {
      Edit &ed = field_edit(c.on, c.copy);
      if (!ed.selected()) { // nothing selected: all of it
        ed.anchor = 0;
        ed.cursor = ed.text.size();
      }
      copy_out(ed.selection());
      ed.erase_selection();
    } else if (what == "Select all") {
      Edit &ed = field_edit(c.on, c.copy);
      ed.anchor = 0;
      ed.cursor = ed.text.size();
    } else if (what == "Paste") {
      // The answer comes as typed text, to the focused field: this one.
      if (self && self->clipboard_request()) {
        paste_field = c.on;
        paste_until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
      } else {
        paste_hint();
      }
    }
    set_focus(c.on);
  }

  void paste_hint() {
    hint = "Paste with the terminal's own paste (Ctrl+Shift+V, Shift+Insert or its menu)";
    hint_until = std::chrono::steady_clock::now() + std::chrono::seconds(6);
  }

  // A key while the menu is open: Up / Down move along it, Return or Space picks, anything else
  // closes it (and is swallowed).
  void route_context_key(const TermEvent &e) {
    const int n = ctx_count();
    if ((e.key == "Up" || e.key == "Down") && n > 0) {
      const int d = e.key == "Up" ? -1 : 1;
      for (int k = 1; k <= n; ++k) {
        const int i = ((ctx.hi + d * k) % n + n) % n;
        if (ctx_selectable(i)) {
          ctx.hi = i;
          break;
        }
      }
    } else if (e.key == "Return" || e.key == "Space") {
      context_pick(ctx.hi);
    } else {
      close_context();
    }
    use();
  }

  // The menu's entry at cell (x, y), or -1.
  int context_entry_at(int x, int y) const {
    for (int i = 0; i < ctx_count(); ++i) {
      const auto b = boxes.find("ctx|" + std::to_string(i));
      if (b != boxes.end() && inside(b->second, x, y))
        return static_cast<int>(i);
    }
    return -1;
  }

  // The open menu, drawn over its window (end_frame): a bordered list at the cell it opened at,
  // kept inside the screen or the window's body: the leaf's own entries, then under a rule the
  // document's items (§5.30), a submenu's title over its items, indented. A host that shows the
  // menu as a popup of its own (Options::host_draws_context_menu) gets it from
  // hosted_context_menu() instead.
  void draw_context() {
    if (!context_open() || (opt.hosted && opt.host_draws_context_menu))
      return;
    fx::Elements rows;
    int w = 0;
    const auto add = [&](int i, const std::string &text, bool enabled) {
      fx::Element row = fx::text(" " + text + " ");
      if (!enabled)
        row = row | tl().dim();
      else if (i == ctx.hi)
        row = row | tl().focused();
      if (enabled)
        row = row | fx::reflect(boxes["ctx|" + std::to_string(i)]);
      rows.push_back(std::move(row));
      w = std::max(w, fx::string_width(text) + 4);
    };
    const int e = static_cast<int>(ctx.entries.size());
    for (int i = 0; i < e; ++i)
      add(i, ctx.entries[static_cast<std::size_t>(i)], ctx.enabled[static_cast<std::size_t>(i)]);
    if (e > 0 && !ctx.rows.empty())
      rows.push_back(fx::separator());
    for (std::size_t j = 0; j < ctx.rows.size(); ++j) {
      const FtxuiBackend::HostedMenuItem &r = ctx.rows[j];
      if (r.separator) {
        rows.push_back(fx::separator());
        continue;
      }
      const std::string indent(static_cast<std::size_t>(2 * r.depth), ' ');
      if (r.submenu) {
        rows.push_back(fx::text(" " + indent + r.label + " ▸ ") | fx::bold);
        w = std::max(w, fx::string_width(indent + r.label) + 6);
        continue;
      }
      add(e + static_cast<int>(j),
          indent + (r.toggle ? (r.checked ? "[x] " : "[ ] ") : "") + r.label, !r.disabled);
    }
    if (rows.empty())
      rows.push_back(fx::text(" (empty) ") | tl().dim());
    const int n = static_cast<int>(rows.size());
    const auto bh = body_h.find(ctx.win);
    const int room_h = opt.hosted && bh != body_h.end() ? bh->second : term_h;
    const int x = std::clamp(ctx.x, 0, std::max(0, term_w - w));
    const int y = ctx.y + n + 2 > room_h ? std::max(0, room_h - n - 2) : std::max(0, ctx.y);
    fx::Element list = place(isolated(fx::vbox(std::move(rows)) | tl().menu() | fx::border |
                                      tl().edge() | tl().menu() | fx::clear_under),
                             x, y);
    if (!opt.hosted)
      popups.push_back(std::move(list));
    else if (ctx.win.empty())
      win_popups[""].push_back(std::move(list));
    else if (auto bd = walk.bodies.find(ctx.win); bd != walk.bodies.end())
      bd->second.popups.push_back(std::move(list));
  }

  // ---- routing (step 1 of feed) ----------------------------------------------------------------

  void route(const TermEvent &e) {
    if (e.kind == TermEvent::Kind::Mouse) {
      route_mouse(e);
      return;
    }
    if (context_open()) {
      route_context_key(e);
      return;
    }
    // §5.28 Shift+F10 or the Menu key: the focused leaf's context menu, with the document's items
    // around it (§5.30).
    if (e.kind == TermEvent::Kind::Key && ((e.key == "F10" && e.shift) || e.key == "Menu")) {
      if (open_context_focused())
        use();
      return;
    }
    if (!paste_field.empty() && e.kind == TermEvent::Kind::Text && focused == paste_field)
      paste_field.clear(); // the clipboard's answer, typed into the field
    if (!open_menu.empty()) {
      route_menu_key(e);
      return;
    }
    if (!open_combo.empty()) {
      route_combo_key(e);
      return;
    }
    if (e.key == "F10" && !last.menu_titles.empty()) {
      open_menu_at(last.menu_titles.front());
      use();
      return;
    }
    if (e.kind == TermEvent::Kind::Key && e.key == "Tab") {
      focus_step(e.shift ? -1 : 1);
      use();
    }
    // Anything else waits for the focused widget in the walk.
  }

  void use() {
    consumed = true;
    ev_live = false;
  }

  void route_menu_key(const TermEvent &e) {
    const std::vector<std::string> &titles = last.menu_titles;
    // ARIADNE_SHELL.md 4.9 (SH19) a submenu: Right (or Return, in the walk) on its row opens it,
    // Left or Escape closes the innermost and puts the focus back on its row.
    if (e.key == "Right" && last.subs.count(focused) &&
        (open_subs.empty() || open_subs.back() != focused)) {
      open_subs.push_back(focused);
      sub_focus_first = true;
    } else if ((e.key == "Left" || e.key == "Escape") && !open_subs.empty()) {
      focused = open_subs.back();
      open_subs.pop_back();
    } else if (e.key == "Escape" || e.key == "F10" || e.key == "Tab") {
      close_menu();
    } else if (e.key == "Left" || e.key == "Right") {
      const auto at = std::find(titles.begin(), titles.end(), open_menu);
      if (at != titles.end()) {
        const int n = static_cast<int>(titles.size());
        const int i = (static_cast<int>(at - titles.begin()) + (e.key == "Left" ? -1 : 1) + n) % n;
        open_menu_at(titles[static_cast<std::size_t>(i)]);
      }
    } else if (e.key == "Up" || e.key == "Down") {
      const auto mi = last.menu_items.find(open_subs.empty() ? open_menu : open_subs.back());
      if (mi != last.menu_items.end() && !mi->second.empty()) {
        const std::vector<std::string> &v = mi->second;
        const int n = static_cast<int>(v.size());
        const auto at = std::find(v.begin(), v.end(), focused);
        const int i = at == v.end()
                          ? 0
                          : (static_cast<int>(at - v.begin()) + (e.key == "Up" ? -1 : 1) + n) % n;
        focused = v[static_cast<std::size_t>(i)];
      }
    } else if (e.key == "Return" || e.key == "Space") {
      consumed = true;
      return; // stays live: the focused menu item activates in the walk
    }
    use(); // a menu swallows every other key while it is open
  }

  void route_combo_key(const TermEvent &e) {
    const int n = std::max(1, last.combo_n);
    if (e.key == "Escape" || e.key == "Tab")
      open_combo.clear();
    else if (e.key == "Up")
      combo_hi = std::max(0, combo_hi - 1);
    else if (e.key == "Down")
      combo_hi = std::min(n - 1, combo_hi + 1);
    else if (e.key == "Home")
      combo_hi = 0;
    else if (e.key == "End")
      combo_hi = n - 1;
    else if (e.key == "Return" || e.key == "Space")
      combo_pick = combo_hi;
    use();
  }

  void route_mouse(const TermEvent &e) {
    ptr_x = e.x;
    ptr_y = e.y;
    // §5.28 the context menu: over it the pointer lights an entry and a press picks it; a press
    // anywhere else closes it. A right-click opens the menu of the leaf under it.
    if (context_open()) {
      const int i = context_entry_at(e.x, e.y);
      if (e.mouse == TermEvent::Mouse::Move && i >= 0 && ctx.enabled[static_cast<std::size_t>(i)])
        ctx.hi = i;
      if (e.mouse == TermEvent::Mouse::Press) {
        if (i >= 0 && e.button == 1)
          context_pick(i);
        else if (e.button != 3)
          close_context();
      }
      if (e.mouse != TermEvent::Mouse::Press || e.button != 3) {
        consumed = true;
        return;
      }
      close_context(); // a right-click elsewhere: that leaf's menu instead
    }
    if (e.mouse == TermEvent::Mouse::Press && e.button == 3) {
      const std::string win = opt.hosted ? host_window : window_at(e.x, e.y);
      const auto dd = boxes.find("menud|" + open_menu);
      const bool in_dropdown = !open_menu.empty() && shown.menu_popup == open_menu &&
                               dd != boxes.end() && inside(dd->second, e.x, e.y);
      const Item *leaf =
          in_dropdown ? menu_item_at(e.x, e.y, "", open_menu) : menu_item_at(e.x, e.y, win, "");
      // §5.30 the document's context_menu: under the pointer adds its items (a dropdown's entry
      // has none); where it opened, as the core hears it: px from the window's inside (the
      // screen's).
      const Item *under = leaf ? leaf : item_at(e.x, e.y, win, "");
      const std::string area = in_dropdown ? std::string() : area_for(under, win, shown);
      if (leaf || !area.empty()) {
        int ox = 0, oy = 0;
        if (!opt.hosted && !win.empty())
          if (const auto b = boxes.find("win|" + win); b != boxes.end()) {
            ox = b->second.x_min + 1;
            oy = b->second.y_min + 1;
          }
        open_menu_of(leaf, area, leaf ? leaf->win : win, e.x, e.y, "pointer",
                     static_cast<float>((e.x - ox) * opt.cell_px_w),
                     static_cast<float>((e.y - oy) * opt.cell_px_h), under);
        consumed = true;
        return;
      }
    }
    switch (e.mouse) {
    case TermEvent::Mouse::Move:
      if (seam_drag.active) {
        drag_seam(seam_drag.rows ? e.y : e.x);
        consumed = true;
      } else if (!resize_drag.win.empty()) {
        resize_to(e.x, e.y);
        consumed = true;
      } else if (!drag_win.empty()) {
        Win &w = windows[drag_win];
        if (drag_from_max) {
          // §5.9 a maximized window dragged by its title bar is no longer maximized: it comes back
          // to its own size under the pointer, held where along its title bar it was grabbed.
          drag_from_max = false;
          max_win = drag_win; // its next begin_window puts it back
          drag_dx = w.w > 0 ? std::clamp(drag_dx * w.w / std::max(1, term_w), 0, w.w - 1)
                            : std::min(drag_dx, 8);
        }
        w.x = w.sx = std::clamp(e.x - drag_dx, 0, std::max(0, term_w - 4));
        w.y = w.sy = std::clamp(e.y - drag_dy, top_row(), std::max(top_row(), term_h - 2));
        consumed = true;
      } else if (!active.empty()) {
        moved = true;
        consumed = true;
      } else {
        set_hovered(link_at(item_at(e.x, e.y, opt.hosted ? host_window : window_at(e.x, e.y), ""),
                            e.x, e.y));
        // While a press the UI did not take is held, the gesture is the document's wherever the
        // pointer goes (a scene's camera drag, the canvas's on_drag:), as ImGui keeps one.
        consumed = !doc_press && over_ui(e.x, e.y);
      }
      return;
    case TermEvent::Mouse::Release:
      if (seam_drag.active) {
        seam_drag.active = false;
        consumed = true;
      } else if (!resize_drag.win.empty()) {
        resize_to(e.x, e.y);
        resize_drag.win.clear();
        consumed = true;
      } else if (!drag_win.empty()) {
        drag_win.clear();
        consumed = true;
      } else if (!active.empty()) {
        release_id = active;
        consumed = true;
      }
      return;
    case TermEvent::Mouse::WheelUp:
    case TermEvent::Mouse::WheelDown:
      if (!open_combo.empty()) {
        const int n = std::max(1, last.combo_n);
        combo_hi = std::clamp(combo_hi + (e.mouse == TermEvent::Mouse::WheelUp ? -1 : 1), 0, n - 1);
        consumed = true;
      } else {
        // A text_view under the pointer scrolls in the walk; else the window it is over (feed).
        wheel_win = opt.hosted ? host_window : window_at(e.x, e.y);
        const Item *it = item_at(e.x, e.y, wheel_win, "");
        wheel_id = it ? it->id : "";
        wheel_dir = e.mouse == TermEvent::Mouse::WheelUp ? -1 : 1;
        wheel_turned = true;
        wheel_taken = false;
      }
      return;
    case TermEvent::Mouse::Press:
      break;
    }
    // Only the left button drives widgets. The others are the UI's over it, else the document's.
    if (e.button != 1) {
      consumed = over_ui(e.x, e.y);
      return;
    }
    consumed = true;
    const int x = e.x, y = e.y;
    auto on_title = [&](const std::string &t) {
      const auto b = boxes.find(t);
      return b != boxes.end() && inside(b->second, x, y);
    };
    if (!open_menu.empty()) {
      // SH19 an open submenu's popup, innermost first: a click there is its item's
      for (std::size_t i = open_subs.size(); i-- > 0;) {
        const auto sd = boxes.find("menud|" + open_subs[i]);
        if (sd != boxes.end() && inside(sd->second, x, y)) {
          if (const Item *it = item_at(x, y, "", open_subs[i])) {
            focused = it->id;
            press_id = it->id;
          }
          open_subs.resize(i + 1);
          return;
        }
      }
      const auto dd = boxes.find("menud|" + open_menu);
      if (shown.menu_popup == open_menu && dd != boxes.end() && inside(dd->second, x, y)) {
        if (const Item *it = item_at(x, y, "", open_menu)) {
          focused = it->id;
          press_id = it->id;
        }
        return;
      }
      for (const std::string &t : shown.menu_titles)
        if (on_title(t)) {
          if (t == open_menu)
            close_menu();
          else
            open_menu_at(t);
          return;
        }
      close_menu();
      return;
    }
    if (!open_combo.empty()) {
      if (shown.combo_popup == open_combo)
        for (int i = 0; i < shown.combo_n; ++i)
          if (on_title("combo|" + open_combo + "#" + std::to_string(i))) {
            combo_pick = i;
            return;
          }
      open_combo.clear();
      return;
    }
    for (const std::string &t : shown.menu_titles)
      if (on_title(t)) {
        open_menu_at(t);
        return;
      }
    const std::string win = opt.hosted ? host_window : window_at(x, y);
    if (!opt.hosted)
      focus_win = win; // a click puts the focus in its window, or outside every one (4.6)
    if (!win.empty() && !opt.hosted) { // a hosted window's chrome is the host's
      raise(win);
      if (shown.closable.count(win) && on_title("winx|" + win)) {
        close_win = win;
        return;
      }
      if (shown.maximizable.count(win) && on_title("winmax|" + win)) {
        max_win = win;
        return;
      }
      const fx::Box wb = boxes["win|" + win];
      if (y == wb.y_min) { // the title bar: a move (out of maximized, too)
        const Win &w = windows[win];
        drag_win = win;
        drag_dx = x - w.sx;
        drag_dy = y - w.sy;
        drag_from_max = w.maximized;
        return;
      }
      // §5.9 its left, right or bottom edge, or a bottom corner: a resize. The size the user
      // leaves it at is its own (persisted); a maximized window comes out of it at that size.
      if (shown.resizable.count(win) && (x == wb.x_min || x == wb.x_max || y == wb.y_max)) {
        resize_drag = ResizeDrag{};
        resize_drag.win = win;
        resize_drag.left = x == wb.x_min;
        resize_drag.right = x == wb.x_max && !resize_drag.left;
        resize_drag.bottom = y == wb.y_max;
        resize_drag.x0 = wb.x_min;
        resize_drag.y0 = wb.y_min;
        resize_drag.w0 = wb.x_max - wb.x_min + 1;
        resize_drag.h0 = wb.y_max - wb.y_min + 1;
        resize_drag.px = x;
        resize_drag.py = y;
        resize_drag.from_max = windows[win].maximized;
        return;
      }
    }
    for (const Seam &sm : shown.seams) {
      const auto b = boxes.find(sm.box);
      if (sm.win == win && b != boxes.end() && inside(b->second, x, y)) {
        begin_seam_drag(sm, sm.rows ? y : x);
        return;
      }
    }
    if (const Item *it = link_at(item_at(x, y, win, ""), x, y)) {
      press_id = it->id;
      active = it->id;
      set_hovered(it);
      press_x = x;
      press_y = y;
      if (it->focusable) {
        set_focus(it->id);
      } else { // text or a picture: the press is the item groups' around it (a feed's card)
        const Item *focus = nullptr;
        for (const Item *g : groups_around(it)) {
          press_groups.insert(g->id);
          if (!focus && g->focusable)
            focus = g;
        }
        if (focus)
          set_focus(focus->id);
      }
    } else {
      set_focus(""); // a click on empty space blurs (and so commits) the focused field
      if (win.empty())
        consumed = false; // the background's: RunOptions::background_input, then the document
    }
  }

  // §5.9 resize_drag's window, its edges at the pointer's cell (px, py): the right or left edge
  // across, the bottom down; the other edges stay. It keeps to its min: and max:, at least a
  // title bar's width and a row inside its frame, and to the screen. The size is the user's from
  // the first move (Win::sized, persisted), and a maximized window comes out of it there.
  void resize_to(int px, int py) {
    ResizeDrag &r = resize_drag;
    if (!r.moved && px == r.px && py == r.py)
      return; // a press on the edge, not (yet) a drag
    r.moved = true;
    Win &w = windows[r.win];
    if (r.from_max) {
      r.from_max = false;
      max_win = r.win; // its next begin_window ends the maximize; it stays where it was drawn
      w.maximized = false;
    }
    Walk::Bounds lim;
    if (const auto b = shown.bounds.find(r.win); b != shown.bounds.end())
      lim = b->second;
    const int min_w = std::max(8, lim.min_w), min_h = std::max(3, lim.min_h);
    const int dx = px - r.px, dy = py - r.py;
    int x = r.x0, cols = r.w0;
    if (r.left) { // the right edge stays put
      const int right = r.x0 + r.w0 - 1;
      cols = std::clamp(r.w0 - dx, min_w, std::max(min_w, std::min(lim.max_w, right + 1)));
      x = std::max(0, right - cols + 1);
    } else {
      cols = std::clamp(r.right ? r.w0 + dx : r.w0, min_w,
                        std::max(min_w, std::min(lim.max_w, term_w - x)));
    }
    const int rows = std::clamp(r.bottom ? r.h0 + dy : r.h0, min_h,
                                std::max(min_h, std::min(lim.max_h, term_h - r.y0)));
    w.x = w.sx = x;
    w.y = w.sy = r.y0;
    w.w = cols;
    w.h = rows;
    w.sized = true;
  }

  // A seam drag resizes the two tracks either side of it, keeping their sum (each at least 1 cell).
  // A track that was laying out naturally is fixed at its drawn size when the drag begins.
  int drawn_size(const Seam &sm, int track) const {
    const std::string key = (sm.rows ? "pane|" : "col|") + sm.sizes + "#" + std::to_string(track);
    const auto b = boxes.find(key);
    if (b == boxes.end())
      return 1;
    return std::max(1, sm.rows ? b->second.y_max - b->second.y_min + 1
                               : b->second.x_max - b->second.x_min + 1);
  }
  void begin_seam_drag(const Seam &sm, int at) {
    GridSizes &gs = grid_sizes[sm.sizes];
    const std::size_t a = static_cast<std::size_t>(sm.index - 1),
                      b = static_cast<std::size_t>(sm.index);
    if (b >= gs.size.size())
      return;
    // A filling table's two columns keep their least widths (authored, else as drawn) and share
    // the drag in proportion to how much wider than those they are drawn.
    const int drawn = drawn_size(sm, static_cast<int>(a)) + drawn_size(sm, static_cast<int>(b));
    for (std::size_t t : {a, b})
      if (!gs.fixed[t]) {
        gs.size[t] = gs.fill && t < gs.authored.size() && gs.authored[t] > 0
                         ? gs.authored[t]
                         : drawn_size(sm, static_cast<int>(t));
        gs.fixed[t] = true;
      }
    seam_drag = SeamDrag{true, sm.sizes, sm.index, sm.rows, at, gs.size[a], gs.size[b]};
    if (gs.fill && gs.size[a] + gs.size[b] > 0)
      seam_drag.scale =
          std::max(1.0f, static_cast<float>(drawn) / static_cast<float>(gs.size[a] + gs.size[b]));
  }
  void drag_seam(int at) {
    GridSizes &gs = grid_sizes[seam_drag.sizes];
    const std::size_t a = static_cast<std::size_t>(seam_drag.index - 1),
                      b = static_cast<std::size_t>(seam_drag.index);
    if (b >= gs.size.size())
      return;
    const int total = seam_drag.a0 + seam_drag.b0;
    const int moved =
        static_cast<int>(std::lround(static_cast<float>(at - seam_drag.origin) / seam_drag.scale));
    const int na = std::clamp(seam_drag.a0 + moved, 1, std::max(1, total - 1));
    gs.size[a] = na;
    gs.size[b] = std::max(1, total - na);
  }

  // Clear the per-event state after the walk that handled it.
  void end_event() {
    if (!release_id.empty())
      active.clear();
    ev_live = false;
    press_id.clear();
    press_groups.clear();
    release_id.clear();
    close_win.clear();
    combo_pick = -1;
    moved = false;
  }

  // ---- composing the frame ---------------------------------------------------------------------

  // The backdrop as a screen-filling image, or nullptr: the document's main window (§5.31),
  // composed for this screen, else the host's (set_background).
  fx::Element backdrop() {
    if (!main_canvas.empty()) { // ARIADNE_CANVAS.md 5.1 its canvas over its colour, as made
      const auto it = canvases.find(main_canvas);
      if (it != canvases.end() && it->second.draw) {
        CanvasPic &cv = it->second;
        std::shared_ptr<PixelGfx> g;
        if (pixel_mode(cv.sig.mode))
          g = pixel_image(main_canvas, cv.pic, cv.pic.px, cv.sig.cols, cv.sig.rows, cv.sig.mode,
                          false, 16);
        return std::make_shared<CanvasNode>(cv.draw, std::move(g), cv.sig.cols);
      }
    }
    if (!main_bg.empty()) {
      const auto mw = images.find(main_bg);
      if (mw != images.end() && !mw->second.rgb.empty()) {
        const int cols = std::max(1, term_w), rows = std::max(1, term_h);
        if (pixels())
          return std::make_shared<PixelImage>(
              pixel_image("mw|", mw->second, main_px, cols, rows, mode()));
        return std::make_shared<HalfBlockImage>(
            mw->second.rgb.width() == cols && mw->second.rgb.height() == 2 * rows
                ? mw->second.rgb
                : mw->second.rgb.resized(cols, 2 * rows, cvc::image::resize_filter::box),
            cols, rows, opt.image_color);
      }
    }
    const auto it = images.find(background);
    if (background.empty() || it == images.end() || it->second.rgb.empty())
      return nullptr;
    const int cols = std::max(1, term_w), rows = std::max(1, term_h);
    if (pixels())
      return std::make_shared<PixelImage>(
          pixel_image("bg|", it->second, background_px, cols, rows, mode()));
    if (background_scaled.width() != cols || background_scaled.height() != 2 * rows)
      background_scaled = it->second.rgb.resized(cols, 2 * rows, cvc::image::resize_filter::box);
    return std::make_shared<HalfBlockImage>(background_scaled, cols, rows, opt.image_color);
  }

  // ARIADNE_SHELL.md 4.14 the frame rate at the right end of row `y`; nullptr while it is off.
  fx::Element frame_rate_el(int y) const {
    if (frame_rate.empty())
      return nullptr;
    const int w = fx::string_width(frame_rate);
    return place(fx::text(frame_rate) | fx::clear_under, std::max(0, term_w - w), y);
  }

  void compose() {
    fx::Elements base = stack.empty() ? fx::Elements{} : std::move(stack.front().items);
    fx::Element backdrop_el = backdrop();
    if (opt.hosted) {
      root = base.empty() ? fx::emptyElement() : fx::vbox(std::move(base));
      if (backdrop_el)
        root = fx::dbox({backdrop_el, root});
      if (fx::Element fps = frame_rate_el(0))
        root = fx::dbox({root, fps}); // the desktop's top right, under tvision's windows
      walk.bodies[""] = Walk::Body{"", false, root, std::move(win_popups[""])};
      return;
    }
    fx::Elements column;
    if (menubar)
      column.push_back(menubar);
    column.push_back(base.empty() ? fx::emptyElement() : fx::vbox(std::move(base)));
    fx::Elements screen;
    if (backdrop_el)
      screen.push_back(backdrop_el); // under everything; widgets draw over it
    const bool bar = menubar != nullptr;
    screen.push_back(fx::vbox(std::move(column)));
    if (fx::Element fps = frame_rate_el(bar ? 1 : 0))
      screen.push_back(fps); // over the main window, under the windows and the menus
    std::stable_sort(layers.begin(), layers.end(),
                     [](const Layer &a, const Layer &b) { return a.z < b.z; });
    for (Layer &l : layers)
      screen.push_back(std::move(l.el));
    for (fx::Element &p : popups)
      screen.push_back(std::move(p));
    if (!tooltip.empty() || tooltip_has_opts) {
      // §10.2 wrapped to the terminal's columns, a cell of margin each side, on as many rows as it
      // needs up to half the screen, the last on the screen's last row: one that fits a row is
      // drawn as it always was. With options, as they say (tooltip_block).
      int rows = 0;
      fx::Element tip = tooltip_block(term_w, term_h, std::max(1, term_h / 2), rows);
      screen.push_back(place(tip | fx::clear_under, 0, std::max(0, term_h - rows)));
    }
    if (!gfx_walk.empty())
      screen.push_back(std::make_shared<PixelFinish>(gfx_walk)); // after every layer
    root = fx::dbox(std::move(screen));
  }

  // The menu-and-focus bookkeeping a finished walk settles.
  void settle() {
    focus_next = false; // an autofocus with nothing focusable after it lapses with its walk
    if (menu_close_req) {
      close_menu();
      menu_close_req = false;
    }
    if (!open_menu.empty()) {
      if (std::find(walk.menu_titles.begin(), walk.menu_titles.end(), open_menu) ==
          walk.menu_titles.end()) {
        close_menu(); // its menu is gone
      } else {
        // SH19 a submenu whose row went closes, and the ones in it
        for (std::size_t i = 0; i < open_subs.size(); ++i)
          if (!walk.subs.count(open_subs[i])) {
            open_subs.resize(i);
            sub_focus_first = false;
            break;
          }
        const std::vector<std::string> &v =
            walk.menu_items[open_subs.empty() ? open_menu : open_subs.back()];
        if (!v.empty() && (sub_focus_first || std::find(v.begin(), v.end(), focused) == v.end()))
          focused = v.front();
        sub_focus_first = false;
      }
    }
    if (!open_combo.empty() && walk.combo_popup != open_combo)
      open_combo.clear(); // its combo is no longer drawn
    last = std::move(walk);
    walk = Walk{};
  }
};

FtxuiBackend::FtxuiBackend() : m_(new Impl(Options{})) { m_->self = this; }
FtxuiBackend::FtxuiBackend(const Options &opts) : m_(new Impl(opts)) { m_->self = this; }
FtxuiBackend::~FtxuiBackend() = default;

Capabilities FtxuiBackend::capabilities() const {
  Capabilities c;
  c.windows = true; // floating, movable, z-ordered windows (cell-quantized)
  c.menubar = true;
  c.mouse = true;
  c.keyboard = true;
  c.color = true;
  c.glsl = false; // the cells draw no GLSL: a shader widget degrades (§16.3); a GL scene adapter
                  // behind them still runs the scene's (gl.scene.shaders)
  c.view_embed = false;
  c.owns_loop = true; // run() owns the terminal's event loop (§16.2)
  c.terminal = true;
  // What the terminal can draw, as far as is known: run() probes it, and a host that wants the
  // answer before loading a document (a requires: check) probes first, set_terminal_graphics().
  c.kitty = m_->term_gfx.kitty;
  c.sixel = m_->term_gfx.sixel;
  c.bitmap = m_->pixels();
  c.item_groups = true;                // begin_item_group: focusable, lit in a gutter
  c.clipboard = !m_->opt.hosted;       // OSC 52 (a hosted backend's host has its own)
  c.fullscreen_view = !m_->opt.hosted; // a layer over the screen (tvision's desktop owns it)
  c.maximize = !m_->opt.hosted;        // a window's [^] (tvision's zoom box is its own)
  c.badge = true;                      // on the line under the picture
  c.rich_text = true;                  // a paragraph; Tab reaches each link, Enter activates it
  c.button_selected = true;            // [>label<], bold
  c.context_menu = true;               // §5.30 the Menu key, Shift+F10, a right-click
  c.raise_behind = !m_->opt.hosted;    // up the stack, focus_win kept (tvision's raise selects)
  return c;
}

void FtxuiBackend::begin_frame() {
  Impl &m = *m_;
  if (!m.feeding)
    m.drawn_mono = fx::Terminal::ColorSupport() == fx::Terminal::Color::Palette1 ? 1 : 0;
  m.main_bg.clear(); // §5.31 drawn again this frame, or not at all
  m.main_canvas.clear();
  m.stack.clear();
  m.stack.emplace_back(); // the root list
  m.ids.clear();
  m.wins.clear();
  m.cur_menu.clear();
  m.disabled = 0;
  m.id_uses.clear();
  m.walk = Impl::Walk{};
  m.open_ids.clear(); // §13 balanced within a walk; a walk an exception cut short leaves some
  m.unclaimed_ids = 0;
  m.layers.clear();
  m.popups.clear();
  m.win_popups.clear();
  m.frame_rate.clear(); // ARIADNE_SHELL.md 4.14 drawn again this frame, or not at all
  m.menubar = nullptr;
  m.tooltip.clear();
  m.tooltip_has_opts = false;
  m.tooltip_main = false;
  m.last_item.clear();
  m.item_groups.clear();
  m.ctx_areas.clear();
  m.group_hit_id.clear();
  m.have_geom = false;
  m.have_tracks = false;
  m.have_columns = false;
  m.gfx_walk.clear();
  m.drawn_now.clear();
}

void FtxuiBackend::end_frame() {
  Impl &m = *m_;
  // SH20 F4a a focused window this walk did not draw keeps no focus: the Runtime's successor
  // takes it.
  if (!m.opt.hosted && !m.focus_win.empty() && !m.drawn_now.count(m.focus_win))
    m.focus_win.clear();
  m.drawn_last = m.drawn_now;
  for (auto c = m.host_closed.begin(); c != m.host_closed.end();)
    c = m.walks > c->second + 2 ? m.host_closed.erase(c) : std::next(c);
  // An unbalanced walk (a backend throw mid-tree) leaves frames open; fold them into the root so
  // the screen still shows what was emitted.
  while (m.stack.size() > 1) {
    Impl::Frame f = m.pop();
    for (fx::Element &e : f.items)
      m.add(std::move(e));
  }
  // §5.28 the context menu, over everything in its window; a Paste the clipboard did not answer.
  m.ctx_collect = false;
  m.ctx_depth = 0;
  if (m.context_open() && !m.ctx.on.empty() && !m.find_item(m.walk, m.ctx.on))
    m.close_context(); // its leaf is gone
  // §5.30 its document items, as this walk emitted them; an item that ran closes it, and so does
  // its area going (a menu with no leaf of its own) or showing nothing.
  if (m.context_open() && !m.ctx.area.empty()) {
    if (m.ctx_ran || (m.ctx.on.empty() && !m.walk.menu_areas.count(m.ctx.area))) {
      m.close_context();
    } else {
      m.ctx.rows = std::move(m.ctx.rows_next);
      m.ctx.rows_next.clear();
      if (m.ctx.on.empty() && m.ctx.rows.empty())
        m.close_context();
      else if (!m.ctx_selectable(m.ctx.hi))
        for (int i = 0; i < m.ctx_count(); ++i)
          if (m.ctx_selectable(i)) {
            m.ctx.hi = i;
            break;
          }
    }
  }
  m.ctx_ran = false;
  m.draw_context();
  const auto now = std::chrono::steady_clock::now();
  if (!m.paste_field.empty() && now > m.paste_until) {
    m.paste_field.clear();
    m.paste_hint();
  }
  if (m.tooltip.empty() && now < m.hint_until)
    m.tooltip = m.hint;
  m.compose();
  m.gfx_last = std::move(m.gfx_walk);
  m.gfx_walk.clear();
  m.settle();
  ++m.walks;
  if ((m.walks & 63) == 0) // CV3 canvases no longer drawn
    for (auto it = m.canvases.begin(); it != m.canvases.end();)
      it = m.walks - it->second.used > 300 ? m.canvases.erase(it) : std::next(it);
}

// ---- menus
// ---------------------------------------------------------------------------------------

bool FtxuiBackend::begin_main_menu_bar() {
  Impl &m = *m_;
  // Hosted menus are "open" to every walk (so the host can show and activate their items), which
  // would run a menu toggle before the widgets after the bar — and the core seeds a bound key with
  // the first default it meets, so a toggle for a window's tree.<id>.open would seed it closed
  // before the window could seed it open. A menu otherwise first runs when the user opens it, after
  // the first frame; hosted menus join the walk from the second frame to keep that order.
  if (m.opt.hosted && m.walks == 0)
    return false;
  Impl::Frame f;
  f.type = Impl::Frame::Type::Menubar;
  f.items = m.walk.bar_menus; // a second bar goes on after the first one's menus
  f.bar_cols = m.walk.bar_cols;
  m.stack.push_back(std::move(f));
  m.walk.has_menubar = true;
  return true;
}

void FtxuiBackend::end_main_menu_bar() {
  Impl &m = *m_;
  Impl::Frame f = m.pop();
  if (m.opt.hosted)
    return; // the host draws the bar from hosted_menus()
  // The filler before the tray (§5.22), so the tray sits at the bar's right end. A document's
  // second bar continues the first: its menus after the first one's, its tray left of the first
  // one's tray.
  const std::size_t at = std::min(
      f.tray_from >= 0 ? static_cast<std::size_t>(f.tray_from) : f.items.size(), f.items.size());
  m.walk.bar_menus.assign(f.items.begin(), f.items.begin() + static_cast<std::ptrdiff_t>(at));
  m.walk.bar_tray.insert(m.walk.bar_tray.begin(), f.items.begin() + static_cast<std::ptrdiff_t>(at),
                         f.items.end());
  m.walk.bar_cols = f.bar_cols;
  m.walk.bar_tray_cols += f.tray_cols;
  f.items = m.walk.bar_menus;
  f.items.push_back(fx::filler() | m.tl().bar());
  f.items.insert(f.items.end(), m.walk.bar_tray.begin(), m.walk.bar_tray.end());
  // Over a picture behind the widgets the bar is its own: inverted over the image's colours its
  // titles would take them (the same colour on both sides of a cell, often).
  m.menubar = fx::hbox(std::move(f.items)) | fx::clear_under;
}

bool FtxuiBackend::begin_menu(const char *label) {
  Impl &m = *m_;
  if (m.ctx_collect) { // §5.30 a submenu in a context menu: its title, its items under it
    m.ctx_row(label, false, false, false, true);
    ++m.ctx_depth;
    return true;
  }
  const bool attention = std::exchange(m.attention_next, false); // SH20 begin_menu_with
  // Its mark, after the title and outside it: the title is what the menu is keyed by.
  const std::string mark = !attention ? std::string() : unicode_glyphs() ? "\xE2\x80\xA2" : "*";
  if (m.top().type == Impl::Frame::Type::Menubar && m.opt.hosted) {
    // Hosted: every menu is "open" to the walk, so its items are emitted (and so can be activated)
    // and recorded into the model; nothing is drawn.
    const std::string mid = std::string("menu|") + label;
    m.walk.menus.push_back(HostedMenu{label, {}, attention});
    Impl::Frame f;
    f.type = Impl::Frame::Type::Menu;
    f.id = mid;
    m.stack.push_back(std::move(f));
    m.cur_menu = mid;
    return true;
  }
  if (m.top().type == Impl::Frame::Type::Menubar) {
    const std::string mid = std::string("menu|") + label;
    m.walk.menu_titles.push_back(mid);
    m.claim_ids(mid);                                // §13 a menu's title stands for it
    m.top().bar_cols += fx::string_width(label) + 2 + fx::string_width(mark); // the tray's room
    const bool open = m.open_menu == mid; // is what the titles leave
    fx::Element t = fx::text(std::string(" ") + label + mark + " ");
    t = t | (open ? m.tl().bar_open() : m.tl().bar()); // the open menu's title stands out: under
                                                       // `own` by NOT being inverted, as the bar is
    m.add(t | fx::reflect(m.boxes[mid]));
    if (!open)
      return false;
    Impl::Frame f;
    f.type = Impl::Frame::Type::Menu;
    f.id = mid;
    m.stack.push_back(std::move(f));
    m.cur_menu = mid;
    return true;
  }
  // ARIADNE_SHELL.md 4.9 (SH19) a submenu of an open dropdown: a row of its own, "Title ▸"; open,
  // its items are a popup beside the row (end_menu), and they are the keys' list.
  if (!m.opt.hosted && !m.cur_menu.empty()) {
    // Its id is its menu's and its title, as the user sees it, not the push-id path it was drawn
    // under: an application the shell lists by its - app_menus entry and, a tick later, by its
    // app_menu: row stays one row, so a click or an open submenu does not lose it. A second row of
    // one title in one menu is told apart by its count, as uid does.
    std::string id = "sub|" + m.cur_menu + "/" + label;
    if (const int n = ++m.id_uses[id]; n > 1)
      id += "#" + std::to_string(n);
    const std::size_t depth = m.sub_depth;
    if (m.activated(id)) {
      m.open_subs.resize(std::min(depth, m.open_subs.size()));
      m.open_subs.push_back(id);
      m.sub_focus_first = true;
    }
    const bool open = m.open_subs.size() > depth && m.open_subs[depth] == id;
    fx::Element el = fx::text(std::string(" ") + label + mark + " \xE2\x96\xB8 "); // U+25B8
    if (m.has_focus(id) || open)
      el = el | m.tl().focused();
    m.leaf(id, true, el);
    m.walk.subs.insert(id);
    if (!open)
      return false;
    Impl::Frame f;
    f.type = Impl::Frame::Type::SubMenu;
    f.id = id;
    f.title = m.cur_menu; // the dropdown it is in, back when it ends
    m.stack.push_back(std::move(f));
    m.cur_menu = id;
    ++m.sub_depth;
    return true;
  }
  // A submenu, or a menu outside the bar: an always-open list under a header line. Hosted, a
  // submenu's title goes into the model, and its items after it, one deeper.
  m.add(fx::text(std::string(label) + mark + " ▸") | fx::bold);
  Impl::Frame f;
  f.type = Impl::Frame::Type::InlineMenu;
  if (m.opt.hosted && !m.cur_menu.empty()) {
    HostedMenuItem sub;
    sub.label = attention ? std::string(label) + " " + mark : std::string(label);
    sub.submenu = true;
    m.hosted_add(std::move(sub));
    ++m.hosted_depth;
    f.id = "hosted-submenu";
  }
  m.stack.push_back(std::move(f));
  return true;
}

void FtxuiBackend::end_menu() {
  Impl &m = *m_;
  if (m.ctx_collect) {
    m.ctx_depth = std::max(0, m.ctx_depth - 1);
    return;
  }
  Impl::Frame f = m.pop();
  if (f.type == Impl::Frame::Type::Menu && m.opt.hosted) {
    m.cur_menu.clear();
    return;
  }
  if (f.type == Impl::Frame::Type::SubMenu) { // SH19 beside its row, over the dropdown
    m.cur_menu = f.title;
    --m.sub_depth;
    fx::Element dd = (f.items.empty() ? fx::text(" (empty) ") : fx::vbox(std::move(f.items))) |
                     m.tl().menu() | fx::border | m.tl().edge() | m.tl().menu() |
                     fx::reflect(m.boxes["menud|" + f.id]) | fx::clear_under;
    const fx::Box &row = m.boxes[f.id];
    m.walk.sub_popups.push_back(
        place(isolated(std::move(dd)), row.x_max + 1, std::max(0, row.y_min - 1)));
    return;
  }
  if (f.type == Impl::Frame::Type::Menu) {
    m.cur_menu.clear();
    fx::Element dd = (f.items.empty() ? fx::text(" (empty) ") : fx::vbox(std::move(f.items))) |
                     m.tl().menu() | fx::border | m.tl().edge() | m.tl().menu() |
                     fx::reflect(m.boxes["menud|" + f.id]) | fx::clear_under;
    const fx::Box &title = m.boxes[f.id];
    m.popups.push_back(place(isolated(std::move(dd)), title.x_min, title.y_max + 1));
    m.flush_sub_popups();
    m.walk.menu_popup = f.id;
    return;
  }
  if (f.id == "hosted-submenu")
    --m.hosted_depth;
  m.add(fx::hbox({fx::text("  "), fx::vbox(std::move(f.items))}));
}

// ---- the tray (§5.22)
// ----------------------------------------------------------------------------

namespace {
// A tray icon in the bar: its glyph inverted like the bar (not while its menu is open), and its
// badge in the tone's colour.
fx::Element tray_element(const TermLook &tl, const Backend::TrayIcon &t, bool open) {
  fx::Element glyph = fx::text(" " + t.glyph);
  fx::Element after = fx::text(" ");
  glyph = glyph | (open ? tl.bar_open() : tl.bar());
  after = after | (open ? tl.bar_open() : tl.bar());
  if (t.badge.empty())
    return fx::hbox({glyph, after});
  // The badge in its tone: error, warning or info, and the colour on it.
  const UiRole tone = t.tone >= 2 ? UiRole::error : t.tone == 1 ? UiRole::warning : UiRole::info;
  const UiRole on = t.tone >= 2   ? UiRole::on_error
                    : t.tone == 1 ? UiRole::on_warning
                                  : UiRole::on_info;
  return fx::hbox(
      {glyph, fx::text(t.badge) | fx::bold | fx::bgcolor(tl.fixed(tone)) | fx::color(tl.fixed(on)),
       after});
}

int tray_cols(const Backend::TrayIcon &t) {
  return 1 + fx::string_width(t.glyph) + fx::string_width(t.badge) + 1;
}
} // namespace

int FtxuiBackend::begin_tray(const std::vector<TrayIcon> &icons) {
  Impl &m = *m_;
  if (m.stack.empty() || m.top().type != Impl::Frame::Type::Menubar)
    return -1;
  m.tray_k = 0;
  m.tray_shown = true;
  const int n = static_cast<int>(icons.size());
  if (m.opt.hosted)
    return n; // the host lays the tray out (and overflows it) itself
  Impl::Frame &f = m.top();
  f.tray_from = static_cast<int>(f.items.size());
  // A column between the menus and the tray, and the room an earlier bar's tray took.
  const int room = m.term_w - f.bar_cols - 1 - m.walk.bar_tray_cols;
  int used = 0, fit = 0;
  while (fit < n && used + tray_cols(icons[n - 1 - fit]) <= room)
    used += tray_cols(icons[n - 1 - fit++]);
  if (fit < n) { // the rest go in the overflow icon: its glyph and a two-digit badge
    TrayIcon more;
    more.glyph = unicode_glyphs() ? "\xC2\xBB" : ">>";
    more.badge = "00";
    const int mw = tray_cols(more);
    while (fit > 0 && used + mw > room)
      used -= tray_cols(icons[n - fit--]);
    m.tray_shown = used + mw <= room;
    used += mw;
  }
  f.tray_cols = m.tray_shown ? used : 0;
  return m.tray_shown ? fit : 0;
}

bool FtxuiBackend::tray_button(const TrayIcon &icon) {
  Impl &m = *m_;
  if (!m.tray_shown)
    return false;
  const std::string id = m.uid("tray|" + std::to_string(m.tray_k++));
  if (m.opt.hosted) {
    m.walk.tray.push_back(
        HostedTrayIcon{id, icon.glyph, icon.badge, icon.tooltip, icon.tone, false, {}});
    return m.activated(id);
  }
  m.leaf(id, false, tray_element(m.tl(), icon, false));
  return m.activated(id);
}

bool FtxuiBackend::begin_tray_menu(const TrayIcon &icon) {
  Impl &m = *m_;
  if (!m.tray_shown)
    return false;
  const std::string mid = "menu|tray|" + std::to_string(m.tray_k++);
  Impl::Frame f;
  f.type = Impl::Frame::Type::Menu;
  f.id = mid;
  if (m.opt.hosted) { // open to every walk, as a hosted menu is, so its items can be activated
    m.walk.tray.push_back(
        HostedTrayIcon{mid, icon.glyph, icon.badge, icon.tooltip, icon.tone, true, {}});
    m.in_tray_menu = true;
    m.stack.push_back(std::move(f));
    m.cur_menu = mid;
    return true;
  }
  m.walk.menu_titles.push_back(mid); // F10 and Left / Right reach it as they reach the menus
  const bool open = m.open_menu == mid;
  m.add(tray_element(m.tl(), icon, open) | fx::reflect(m.boxes[mid]));
  if (!open)
    return false;
  m.stack.push_back(std::move(f));
  m.cur_menu = mid;
  return true;
}

void FtxuiBackend::end_tray_menu() {
  Impl &m = *m_;
  Impl::Frame f = m.pop();
  m.cur_menu.clear();
  if (m.opt.hosted) {
    m.in_tray_menu = false;
    return;
  }
  // The dropdown hangs left from the icon's right edge: at the bar's right end, a menu drawn from
  // the icon's left edge would run off the screen.
  fx::Element dd = (f.items.empty() ? fx::text(" (empty) ") : fx::vbox(std::move(f.items))) |
                   m.tl().menu() | fx::border | m.tl().edge() | m.tl().menu() |
                   fx::reflect(m.boxes["menud|" + f.id]) | fx::clear_under;
  dd->ComputeRequirement();
  const int w = dd->requirement().min_x;
  const fx::Box &title = m.boxes[f.id];
  m.popups.push_back(
      place(isolated(std::move(dd)), std::max(0, title.x_max + 1 - w), title.y_max + 1));
  m.flush_sub_popups();
  m.walk.menu_popup = f.id;
}

void FtxuiBackend::end_tray() {
  Impl &m = *m_;
  m.tray_shown = false;
}

// §5.23 the titles as begin_menu draws them (" Title "), a column between them and the tray, and
// the tray as begin_tray lays it out, across the terminal. Hosted, the same sum across the host's
// screen (set_screen_size): tvision draws its bar's titles that way too, from its second column.
bool FtxuiBackend::menus_fit(const std::vector<std::string> &titles,
                             const std::vector<TrayIcon> &tray) {
  const Impl &m = *m_;
  // After an earlier bar's menus and tray, when this is a document's second bar.
  int used = (m.opt.hosted ? 1 : m.walk.bar_cols) + m.walk.bar_tray_cols;
  for (const std::string &t : titles)
    used += fx::string_width(t) + 2;
  if (!tray.empty())
    used += 1;
  for (const TrayIcon &t : tray)
    used += tray_cols(t);
  return used <= m.term_w;
}

bool FtxuiBackend::menu_item_action(const char *label) { return menu_item_with(label, {}); }

// ARIADNE_SHELL.md 4.7 (SH19c) an action item, its shortcut (if any) after its label, dimmed and in
// parentheses when shadowed. No pictures in a terminal: the icon and the letter are not drawn.
bool FtxuiBackend::menu_item_with(const char *label, const MenuItemLook &look) {
  Impl &m = *m_;
  if (m.ctx_collect) // §5.30 a context menu's document item
    return m.ctx_row(label, false, false);
  const std::string id = m.uid("mi|" + m.cur_menu + "/" + label);
  const bool hit = m.activated(id);
  const std::string shortcut = look.shortcut.empty()    ? std::string()
                               : look.shortcut_shadowed ? "(" + look.shortcut + ")"
                                                        : look.shortcut;
  fx::Element el = shortcut.empty()
                       ? fx::text(std::string(" ") + label + " ")
                       : fx::hbox({fx::text(std::string(" ") + label + "  "), fx::filler(),
                                   look.shortcut_shadowed ? fx::text(shortcut + " ") | m.tl().dim()
                                                          : fx::text(shortcut + " ")});
  if (m.has_focus(id))
    el = el | m.tl().focused();
  m.leaf(id, true, el);
  m.leaf_menu(Impl::Menu::Text, label, /*menu_item=*/true); // §5.28 a notification's entry
  if (hit && !m.cur_menu.empty())
    m.menu_close_req = true;
  if (m.opt.hosted && !m.cur_menu.empty()) {
    HostedMenuItem item{id, label, false, false, false};
    item.disabled = m.is_disabled(); // the host shows it dimmed, and it never runs
    item.shortcut = shortcut;
    m.hosted_add(std::move(item));
  }
  return hit;
}

BoolEdit FtxuiBackend::menu_item_toggle(const char *label, bool current) {
  Impl &m = *m_;
  if (m.ctx_collect) { // §5.30 a context menu's document item
    BoolEdit t;
    t.value = current;
    if (m.ctx_row(label, true, current)) {
      t.value = !current;
      t.changed = t.committed = true;
    }
    return t;
  }
  const std::string id = m.uid("mt|" + m.cur_menu + "/" + label);
  BoolEdit e;
  e.value = current;
  if (m.activated(id)) {
    e.value = !current;
    e.changed = e.committed = true;
    if (!m.cur_menu.empty())
      m.menu_close_req = true;
  }
  fx::Element el = fx::text(std::string(e.value ? " [x] " : " [ ] ") + label + " ");
  if (m.has_focus(id))
    el = el | m.tl().focused();
  m.leaf(id, true, el);
  if (m.opt.hosted && !m.cur_menu.empty())
    m.hosted_add(HostedMenuItem{id, label, true, e.value, false});
  return e;
}

// ---- a document's context_menu: (§5.30)
// --------------------------------------------------------------------------

void FtxuiBackend::begin_context_area(const char *id, ContextMenuOver over) {
  Impl &m = *m_;
  const std::string key = m.ctx_key(id);
  m.ctx_areas.push_back(key);
  if (over == ContextMenuOver::Window && !m.wins.empty())
    m.walk.window_menus[m.wins.back()] = key;
}

void FtxuiBackend::end_context_area() {
  Impl &m = *m_;
  if (!m.ctx_areas.empty())
    m.ctx_areas.pop_back();
}

// The open context menu (§5.28) holds this area's items: the core emits them now, and the menu
// keeps them as rows after the leaf's own entries (Impl::ctx_row); nothing is drawn here.
bool FtxuiBackend::begin_context_menu(const char *id, ContextMenuOver over,
                                      ContextMenuOpen &opened) {
  Impl &m = *m_;
  const std::string key = m.ctx_key(id);
  m.walk.menu_areas.insert(key);
  if (over == ContextMenuOver::Main)
    m.walk.main_menu = key;
  if (!m.context_open() || m.ctx.area != key || m.ctx_collect)
    return false;
  if (!m.ctx.told) {
    m.ctx.told = true;
    opened.now = true;
    opened.via = m.ctx.via;
    opened.x = m.ctx.px;
    opened.y = m.ctx.py;
  }
  m.ctx_collect = true;
  m.ctx_depth = 0;
  m.ctx.rows_next.clear();
  m.stack.emplace_back(); // anything else the items draw goes nowhere
  return true;
}

void FtxuiBackend::end_context_menu() {
  Impl &m = *m_;
  if (!m.ctx_collect)
    return;
  m.ctx_collect = false;
  if (m.stack.size() > 1)
    m.pop();
}

FtxuiBackend::HostedContextMenu FtxuiBackend::hosted_context_menu() const {
  const Impl &m = *m_;
  HostedContextMenu h;
  if (!m.context_open())
    return h;
  h.open = true;
  h.serial = m.ctx_serial;
  h.by_key = m.ctx.via == "key";
  h.win = m.ctx.win;
  h.x = m.ctx.x;
  h.y = m.ctx.y;
  for (std::size_t i = 0; i < m.ctx.entries.size(); ++i) {
    HostedMenuItem it;
    it.id = "ctx#" + std::to_string(i);
    it.label = m.ctx.entries[i];
    it.disabled = !m.ctx.enabled[i];
    h.items.push_back(std::move(it));
  }
  if (!m.ctx.entries.empty() && !m.ctx.rows.empty()) {
    HostedMenuItem sep;
    sep.separator = true;
    h.items.push_back(std::move(sep));
  }
  h.items.insert(h.items.end(), m.ctx.rows.begin(), m.ctx.rows.end());
  return h;
}

void FtxuiBackend::pick_context_entry(Runtime &rt, const std::string &id) {
  Impl &m = *m_;
  m.ev_live = false;
  m.consumed = false;
  if (!m.context_open()) {
    return;
  } else if (id.rfind("ctx#", 0) == 0) { // one of the leaf's own
    m.context_pick(std::atoi(id.c_str() + 4));
  } else if (!id.empty()) { // a document item: the walk runs it
    m.ctx.pick = id;
  } else {
    m.close_context();
  }
  {
    const Impl::Feeding feeding(m);
    rt.render();
  }
  m.end_event();
}

// ---- windows
// -------------------------------------------------------------------------------------

void FtxuiBackend::seed_window_geometry(const WindowGeom &g) {
  m_->pending_geom = g;
  m_->have_geom = true;
}

void FtxuiBackend::reset_layout() {
  m_->windows.clear();
  m_->drag_win.clear();
  m_->resize_drag = Impl::ResizeDrag{};
}

bool FtxuiBackend::begin_window(const char *title, const char *id, const Size &size,
                                float /*border*/, bool *p_open) {
  Impl &m = *m_;
  const std::string wid = id ? id : title;
  m.drawn_now.insert(wid);
  Impl::Win &w = m.windows[wid];
  const bool fresh = !w.placed;
  // §11.4 apply-once seed: the persisted geometry (or the authored pos) places the window the
  // first time it appears; after that the user's moves own it.
  if (m.have_geom && !w.seeded) {
    w.seeded = true;
    if (m.pending_geom.has_pos) {
      w.x = m.px_to_cols(m.pending_geom.x);
      w.y = m.px_to_rows(m.pending_geom.y);
      w.placed = true;
    }
    if (m.pending_geom.has_size && m.pending_geom.w > 0 && m.pending_geom.h > 0) {
      w.w = m.px_to_cols(m.pending_geom.w);
      w.h = m.px_to_rows(m.pending_geom.h);
      w.sized = true;
    }
  }
  m.have_geom = false;
  // §5.32 a modal window: placed near the middle the first time (its own size, else a dialog's),
  // and kept at the front, with the keyboard, while it is open.
  const bool modal = m.next_modal;
  m.next_modal = false;
  if (modal && !w.placed) {
    const int ow = size.w.is_set() ? m.extent_cols(size.w) : std::min(60, m.term_w);
    const int oh = size.h.is_set() ? m.extent_rows(size.h) : std::min(12, m.term_h);
    w.x = std::max(0, (m.term_w - ow) / 2);
    w.y = std::max(m.top_row(), m.top_row() + (m.term_h - m.top_row() - oh) / 2);
    w.placed = true;
  }
  if (!w.placed) { // cascade new windows so they don't stack exactly
    const int k = static_cast<int>(m.walk.windows.size());
    w.x = 2 + 3 * k;
    w.y = m.top_row() + 1 + k;
    w.placed = true;
  }
  if (!w.sized && (size.w.is_set() || size.h.is_set())) {
    w.w = m.extent_cols(size.w);
    w.h = m.extent_rows(size.h);
  }
  if (fresh)
    w.z = ++m.z_top;
  // Raised (focus_next_window): to the top of the stack, or, hosted, the host is told to.
  const bool raise = m.raise_next || modal;
  m.raise_next = false;
  if (raise && !m.opt.hosted) {
    m.raise(wid);
    m.focus_win = wid;
  }
  // Lifted (raise_next_window): to the top of the stack, the focus left in the window that has it.
  // Hosted, the host hears only of a raise with the focus (HostedWindow::raise, which tvision
  // answers with select()), so the window stays where it is.
  if (m.lift_next && !raise && !m.opt.hosted)
    m.raise(wid);
  // Behind (next_window_behind); hosted, the host places its window (HostedWindow::behind).
  const std::vector<std::string> behind = std::move(m.behind_next);
  m.behind_next.clear();
  if (!behind.empty() && !raise && !m.lift_next && !m.opt.hosted)
    m.put_behind(wid, behind);
  m.lift_next = false;
  // Keep it on screen where it is DRAWN, never by moving where it is placed: a frame drawn on a
  // momentarily tiny screen (a terminal or browser page before its first resize) must not pile
  // every window into the corner for good.
  w.sx = std::clamp(w.x, 0, std::max(0, m.term_w - 4));
  w.sy = std::clamp(w.y, m.top_row(), std::max(m.top_row(), m.term_h - 2));
  if (p_open && m.close_win == wid) {
    *p_open = false;
    m.close_win.clear();
  }
  // §5.9 maximized: drawn from the top-left under the menu bar, as big as the screen.
  bool *const maximize = m.pending_max;
  m.pending_max = nullptr;
  if (maximize && m.max_win == wid) {
    *maximize = !*maximize;
    m.max_win.clear();
  }
  w.maximized = maximize && *maximize;
  if (w.maximized) {
    w.sx = 0;
    w.sy = m.top_row();
  }
  Impl::Frame f;
  f.type = Impl::Frame::Type::Window;
  f.id = wid;
  {
    // Its own width, else the room to the screen's right edge (within its max:), less its frame
    // and the scroll bar it had last frame.
    const int set_w = w.maximized ? m.term_w : w.w;
    int outer = set_w > 0 ? set_w : std::max(4, m.term_w - w.sx);
    if (set_w <= 0 && size.max_w.is_set())
      outer = std::min(outer, std::max(4, m.extent_cols(size.max_w)));
    f.cols = std::max(1, outer - 2 - (w.view_h > 0 ? 1 : 0));
  }
  f.title = title ? title : "";
  f.size = size;
  f.p_open = p_open;
  f.maximizable = maximize != nullptr;
  f.resizable = m.next_resizable;
  f.raise = raise;
  f.behind = behind;
  m.next_resizable = true;
  m.stack.push_back(std::move(f));
  m.wins.push_back(wid);
  m.last_window = wid;
  m.claim_ids("win|" + wid); // §13 the window stands for its widget (find_widget: its title bar)
  return true;
}

WindowGeom FtxuiBackend::window_geometry() const {
  const Impl &m = *m_;
  WindowGeom g;
  const auto it = m.windows.find(m.last_window);
  if (it == m.windows.end())
    return g;
  const Impl::Win &w = it->second;
  g.has_pos = true;
  g.x = static_cast<float>(w.x * m.opt.cell_px_w);
  g.y = static_cast<float>(w.y * m.opt.cell_px_h);
  if (w.sized) {
    g.has_size = true;
    g.w = static_cast<float>(w.w * m.opt.cell_px_w);
    g.h = static_cast<float>(w.h * m.opt.cell_px_h);
  }
  return g;
}

bool FtxuiBackend::reports_focus() const { return true; }

bool FtxuiBackend::window_focused() const {
  const Impl &m = *m_;
  return !m.last_window.empty() && m.last_window == m.focus_win;
}

bool FtxuiBackend::window_hovered() const {
  const Impl &m = *m_;
  return !m.last_window.empty() &&
         m.last_window == (m.opt.hosted ? m.host_hover : m.window_at(m.ptr_x, m.ptr_y));
}

bool FtxuiBackend::item_has_keyboard() const {
  const Impl &m = *m_;
  return !m.last_item.empty() && m.has_focus(m.last_item);
}

void FtxuiBackend::end_window() {
  Impl &m = *m_;
  Impl::Frame f = m.pop();
  m.wins.pop_back();
  if (m.opt.hosted) { // keep the body for the host's window; the frame is the host's
    m.walk.bodies[f.id] =
        Impl::Walk::Body{f.title, f.p_open != nullptr,
                         f.items.empty() ? fx::emptyElement() : fx::vbox(std::move(f.items)),
                         std::move(m.win_popups[f.id])};
    m.walk.bodies[f.id].resizable = f.resizable;
    m.walk.bodies[f.id].raise = f.raise;
    m.walk.bodies[f.id].behind = std::move(f.behind);
    m.walk.windows.push_back(f.id);
    return;
  }
  const Impl::Win &w = m.windows[f.id];
  // The window holding focus (or, failing that, the topmost) draws a heavy frame.
  bool holds_focus = false;
  for (const Impl::Item &it : m.walk.items)
    if (it.win == f.id && it.id == m.focused)
      holds_focus = true;
  fx::Element body = f.items.empty() ? fx::emptyElement() : fx::vbox(std::move(f.items));
  // §3.0.3b: a window with no size is as big as its content, held to its min: / max: and stopped at
  // the screen's edge from where it is drawn. Content past the window's size, authored or not,
  // scrolls: the body becomes a frame that keeps the focused widget in view, with a scroll bar.
  body->ComputeRequirement();
  const int content_h = body->requirement().min_y;
  // The window's size on one axis (0: the content's) for content needing `need` cells there,
  // including the window's frame.
  auto window_extent = [](int set, int need, int floor, int room, int lo, int hi) {
    if (set > 0)
      return std::max(floor, set);
    hi = std::min(hi, std::max(floor, room));
    return need > std::max(lo, hi) ? std::max({floor, lo, hi}) : 0;
  };
  const int min_w = f.size.min_w.is_set() ? m.extent_cols(f.size.min_w) : 0;
  const int max_w = f.size.max_w.is_set() ? m.extent_cols(f.size.max_w) : INT_MAX;
  const int min_h = f.size.min_h.is_set() ? m.extent_rows(f.size.min_h) : 0;
  const int max_h = f.size.max_h.is_set() ? m.extent_rows(f.size.max_h) : INT_MAX;
  int need_w = body->requirement().min_x + 2;
  int need_h = body->requirement().min_y + 2;
  // Maximized: the whole screen under the menu bar.
  const int set_w = w.maximized ? m.term_w : w.w;
  const int set_h = w.maximized ? std::max(3, m.term_h - m.top_row()) : w.h;
  int win_h = window_extent(set_h, need_h, 3, m.term_h - w.sy, min_h, max_h);
  bool scroll_y = win_h && need_h > win_h;
  need_w += scroll_y ? 1 : 0; // the vertical scroll bar's column
  const int win_w = window_extent(set_w, need_w, 4, m.term_w - w.sx, min_w, max_w);
  const bool scroll_x = win_w && need_w > win_w;
  if (scroll_x && !scroll_y) { // the horizontal scroll bar's row
    win_h = window_extent(set_h, ++need_h, 3, m.term_h - w.sy, min_h, max_h);
    scroll_y = win_h && need_h > win_h;
  }
  // The wheel's scroll, once it has turned over the window (else the frame follows the focus).
  Impl::Win &wm = m.windows[f.id];
  wm.content_h = content_h;
  wm.view_h = scroll_y ? win_h - 2 - (scroll_x ? 1 : 0) : 0;
  body = body | layout_box(m.boxes["wbody|" + f.id]);
  if (scroll_y && wm.scroll_top >= 0) {
    wm.scroll_top = std::min(wm.scroll_top, std::max(0, content_h - wm.view_h));
    body = Impl::scrolled(body, wm.scroll_top, wm.view_h);
  }
  if (scroll_y)
    body = body | fx::vscroll_indicator;
  if (scroll_x)
    body = body | fx::hscroll_indicator;
  if (scroll_x)
    body = body | (win_h ? fx::frame : fx::xframe) | fx::flex;
  else if (win_h)
    body = body | fx::yframe | fx::flex; // scrolls to keep the focused widget in view
  body = body | fx::reflect(m.boxes["wview|" + f.id]);
  fx::Elements bar{fx::text(" " + f.title + " ") | (holds_focus ? fx::bold : fx::nothing) |
                       m.tl().title(holds_focus),
                   fx::filler()};
  if (f.maximizable) {
    const bool uni = unicode_glyphs();
    // [U+2191] to maximize, [U+2195] to restore (tvision's zoom box); [^] / [=] without them.
    const char *mark =
        w.maximized ? (uni ? "[\xE2\x86\x95]" : "[=]") : (uni ? "[\xE2\x86\x91]" : "[^]");
    bar.push_back(fx::text(mark) | m.tl().on_frame() | fx::reflect(m.boxes["winmax|" + f.id]));
    m.walk.maximizable.insert(f.id);
  }
  if (f.p_open) {
    bar.push_back(fx::text("[x]") | m.tl().on_frame() | fx::reflect(m.boxes["winx|" + f.id]));
    m.walk.closable.insert(f.id);
  }
  if (f.resizable)
    m.walk.resizable.insert(f.id);
  m.walk.bounds[f.id] = Impl::Walk::Bounds{min_w, max_w, min_h, max_h};
  const TermLook &tl = m.tl();
  fx::Element el = fx::window(fx::hbox(std::move(bar)), body | tl.body(),
                              holds_focus ? tl.frame_focused : tl.frame) |
                   tl.edge() | tl.body();
  if (win_w) {
    el = el | fx::size(fx::WIDTH, fx::EQUAL, win_w);
  } else {
    // §5.8 its content's width: content that would stretch (a bordered group, a filler, a
    // separator) takes the window's width rather than widening it to the screen's edge, as
    // under ImGui's auto-fit.
    el->ComputeRequirement();
    el = el | fx::size(fx::WIDTH, fx::EQUAL, std::max(min_w, el->requirement().min_x));
  }
  if (win_h)
    el = el | fx::size(fx::HEIGHT, fx::EQUAL, win_h);
  else if (min_h)
    el = el | fx::size(fx::HEIGHT, fx::GREATER_THAN, min_h);
  el = el | fx::reflect(m.boxes["win|" + f.id]) | fx::clear_under;
  m.layers.push_back({w.z, place(isolated(std::move(el)), w.sx, w.sy)});
  m.walk.windows.push_back(f.id);
}

void FtxuiBackend::push_id(const char *id) { m_->ids.emplace_back(id ? id : ""); }
void FtxuiBackend::pop_id() {
  if (!m_->ids.empty())
    m_->ids.pop_back();
}

// ---- grids
// ---------------------------------------------------------------------------------------

void FtxuiBackend::seed_grid_tracks(const std::vector<float> &sizes) {
  m_->pending_tracks = sizes;
  m_->have_tracks = true;
}

std::vector<float> FtxuiBackend::grid_tracks() const { return m_->last_tracks; }

void FtxuiBackend::seed_grid_columns(const std::vector<float> &widths) {
  m_->pending_columns = widths;
  m_->have_columns = true;
}

std::vector<float> FtxuiBackend::grid_columns() const { return m_->last_columns; }

bool FtxuiBackend::begin_grid(const Layout &layout, const char *id) {
  Impl &m = *m_;
  Impl::Frame f;
  f.type = Impl::Frame::Type::Grid;
  f.layout = layout;
  f.id = m.uid(std::string("grid|") + (id ? id : "")); // keys the grid's draggable sizes
  if (m.have_tracks)
    f.tracks = m.pending_tracks;
  if (m.have_columns)
    f.columns = m.pending_columns;
  m.have_tracks = m.have_columns = false;
  m.stack.push_back(std::move(f));
  return true;
}

void FtxuiBackend::grid_next_cell() { m_->top().cells.emplace_back(); }

void FtxuiBackend::begin_backdrop(const Backdrop &bd) {
  Impl &m = *m_;
  Impl::Frame f;
  f.type = Impl::Frame::Type::Backdrop;
  f.backdrop = bd;
  f.id = m.uid("bd|");
  m.stack.push_back(std::move(f));
}

void FtxuiBackend::end_backdrop() {
  Impl &m = *m_;
  if (m.stack.empty() || m.top().type != Impl::Frame::Type::Backdrop)
    return;
  Impl::Frame f = m.pop();
  const Backdrop &bd = f.backdrop;
  fx::Element content = f.items.empty() ? fx::emptyElement() : fx::vbox(std::move(f.items));
  // A group's authored size is the least it takes (in cells, as a window's).
  if (!bd.window) {
    if (const int w = m.extent_cols(bd.size.w); w > 0)
      content = content | fx::size(fx::WIDTH, fx::GREATER_THAN, w);
    if (const int h = m.extent_rows(bd.size.h); h > 0)
      content = content | fx::size(fx::HEIGHT, fx::GREATER_THAN, h);
  }
  const auto it = bd.image.empty() ? m.images.end() : m.images.find(bd.image);
  const bool mono = image_mode() == ImageMode::Mono; // no colours to put behind text
  if (it == m.images.end() || it->second.rgb.empty() || bd.terminal == BackdropTerminal::Off ||
      mono) {
    // §5.26 a fill, where there is no picture to draw: the content's cells on it (dimmed toward
    // black by opacity, as a picture is), its text black or white, whichever reads on it, where
    // the document did not colour that text. A grid's cell fills its whole cell.
    if (bd.has_fill && !mono) {
      const float k = std::clamp(bd.opacity, 0.0f, 1.0f);
      const float fill[3] = {bd.fill[0] * k, bd.fill[1] * k, bd.fill[2] * k};
      const float lum = 0.299f * fill[0] + 0.587f * fill[1] + 0.114f * fill[2];
      content = content | fx::color(lum > 0.55f ? fx::Color::Black : fx::Color::White) |
                fx::bgcolor(rgb_color(fill));
      if (bd.cell)
        content = content | fx::xflex_grow | fx::yflex_grow;
    }
    m.add(content); // loading, failed or not drawn in a terminal: the content alone
    return;
  }
  Impl::Picture &p = it->second;
  std::shared_ptr<BackdropPaint> &paint = m.backdrops[f.id];
  if (!paint)
    paint = std::make_shared<BackdropPaint>();
  if (paint->gen != p.gen) { // the picture as RGBA (its colour over black where transparent)
    const int n = p.rgb.width() * p.rgb.height();
    cvc::image rgba(p.rgb.width(), p.rgb.height(), cvc::image::pixel_format::RGBA,
                    cvc::image::data_type::u8);
    const unsigned char *s = std::as_const(p.rgb).data();
    const unsigned char *a = p.alpha.empty() ? nullptr : std::as_const(p.alpha).data();
    unsigned char *d = rgba.data();
    for (int i = 0; i < n; ++i) {
      d[i * 4 + 0] = s[i * 3 + 0];
      d[i * 4 + 1] = s[i * 3 + 1];
      d[i * 4 + 2] = s[i * 3 + 2];
      d[i * 4 + 3] = a ? a[i] : 255;
    }
    paint->rgba = rgba;
    paint->gen = p.gen;
  }
  paint->fit = bd.fit;
  if (bd.terminal == BackdropTerminal::Behind) {
    paint->opacity = bd.opacity;
    m.add(fx::dbox(
        {std::make_shared<BackdropCells>(paint), content, std::make_shared<BackdropText>(paint)}));
    return;
  }
  // A banner: the picture as a row above the content, at full strength. In pixels once the row's
  // width is known (the frame before laid it out), else half-blocks.
  paint->opacity = 1.0f;
  const int rows = std::max(1, bd.banner_rows);
  const fx::Box &last = m.boxes["bdb|" + f.id];
  const int cols = last.x_max - last.x_min + 1;
  fx::Element banner;
  if (m.pixels() && cols > 0) {
    Impl::Banner &bn = m.banners[f.id];
    if (bn.src_gen != p.gen || bn.cols != cols || bn.rows != rows) {
      cvc::image fitted = media::fit_image(paint->rgba, cols * m.cell_w(), rows * m.cell_h(),
                                           bd.fit, ImageShape::Rect, 1.0);
      bn.pic.rgb = fitted.empty()
                       ? cvc::image()
                       : fitted.converted(cvc::image::pixel_format::RGB, cvc::image::data_type::u8);
      bn.pic.gen = ++m.image_gen;
      bn.src_gen = p.gen;
      bn.cols = cols;
      bn.rows = rows;
    }
    if (!bn.pic.rgb.empty())
      banner = std::make_shared<PixelImage>(
          m.pixel_image("bdb|" + f.id, bn.pic, bn.pic.px, cols, rows, m.mode()));
  }
  if (!banner)
    banner = std::make_shared<BackdropCells>(paint, rows);
  m.add(fx::vbox({banner | fx::reflect(m.boxes["bdb|" + f.id]), content}));
}

void FtxuiBackend::end_grid() {
  Impl &m = *m_;
  Impl::Frame f = m.pop();
  const Layout &L = f.layout;
  const std::string &gid = f.id;
  const std::string win = m.wins.empty() ? std::string() : m.wins.back();
  std::vector<fx::Element> cells;
  // A table whose rows are marked in a gutter column: every row's first cell has one (the header's
  // blank), so the columns stay in line.
  const std::size_t gutter_cols = std::max<std::size_t>(1, L.col_widths.size());
  for (std::size_t i = 0; i < f.cells.size(); ++i) {
    fx::Elements &c = f.cells[i];
    fx::Element cell = c.empty() ? fx::emptyElement() : fx::vbox(std::move(c));
    if (const auto mk = f.row_marks.find(i); mk != f.row_marks.end()) // a selectable row's gutter
      cell = fx::hbox({mk->second, cell | fx::xflex});
    else if (!f.row_marks.empty() && i % gutter_cols == 0)
      cell = fx::hbox({fx::text(" "), cell | fx::xflex});
    cells.push_back(std::move(cell));
  }
  // An authored border colour tints the frames and seams, never the cell content.
  // Without one, the look's (`border` under `terminal: theme`).
  const fx::Decorator tint =
      L.has_border_color ? fx::color(rgb_color(L.border_color)) : m.tl().edge();
  const fx::Decorator frame =
      L.has_border_color ? fx::borderStyled(fx::ROUNDED, rgb_color(L.border_color))
      : m.tl().framed    ? fx::borderStyled(fx::ROUNDED, m.tl().role(UiRole::border))
                         : fx::borderStyled(fx::ROUNDED);
  // A seam the mouse can drag: tagged so route_mouse finds it, and drawn bold while held.
  auto seam = [&](fx::Element e, const std::string &sizes, int index, bool rows,
                  const std::string &box_key) {
    m.walk.seams.push_back({sizes, index, rows, win, box_key});
    const bool held =
        m.seam_drag.active && m.seam_drag.sizes == sizes && m.seam_drag.index == index;
    return e | tint | (held ? fx::bold : fx::nothing) | fx::reflect(m.boxes[box_key]);
  };
  // What a grid reports for persistence (grid_tracks / grid_columns): a track's size in px when it
  // is fixed (authored, seeded or dragged), else 0, "not set". A track laid out naturally has no
  // size until FTXUI lays this frame out, and persisting the last frame's size would pin it there
  // on the next load (a first walk would even persist the 1 cell of a box never laid out).
  m.last_columns.clear();
  auto report = [](std::vector<float> &out) {
    if (std::all_of(out.begin(), out.end(), [](float v) { return v <= 0.0f; }))
      out.clear(); // nothing set: nothing to persist
  };

  if (L.is_row_split()) {
    // A row split: one framed stack of panes with a draggable seam between each pair. A pane's
    // height comes, once, from the persisted size (seed_grid_tracks) or the authored px track; a
    // pane with neither stretches until a drag fixes it. Sizes are content rows.
    const std::string key = "rows|" + gid;
    Impl::GridSizes &gs = m.grid_sizes[key];
    if (gs.size.size() != cells.size()) {
      gs.size.assign(cells.size(), 0);
      gs.fixed.assign(cells.size(), false);
      gs.seeded = false;
    }
    if (!gs.seeded) {
      for (std::size_t i = 0; i < cells.size(); ++i) {
        float px = 0.0f;
        if (i < f.tracks.size() && f.tracks[i] > 0.0f)
          px = f.tracks[i];
        else if (i < L.row_heights.size() && L.row_heights[i].unit == Unit::Px)
          px = L.row_heights[i].value;
        if (px > 0.0f) {
          gs.size[i] = std::max(1, m.px_to_rows(px));
          gs.fixed[i] = true;
        }
      }
      gs.seeded = true;
    }
    fx::Elements stack;
    m.last_tracks.clear();
    for (std::size_t i = 0; i < cells.size(); ++i) {
      if (i > 0)
        stack.push_back(seam(fx::separator(), key, static_cast<int>(i), true,
                             "seam|" + key + "#" + std::to_string(i)));
      const std::string pane_key = "pane|" + key + "#" + std::to_string(i);
      fx::Element pane = cells[i] | fx::reflect(m.boxes[pane_key]);
      pane = gs.fixed[i] ? pane | fx::yframe | fx::size(fx::HEIGHT, fx::EQUAL, gs.size[i])
                         : pane | fx::yflex;
      stack.push_back(std::move(pane));
      m.last_tracks.push_back(gs.fixed[i] ? static_cast<float>(gs.size[i] * m.opt.cell_px_h)
                                          : 0.0f);
    }
    report(m.last_tracks);
    m.add(stack.empty() ? fx::emptyElement() : fx::vbox(std::move(stack)) | frame);
    return;
  }
  m.last_tracks.clear();
  m.last_fit_rows = -1;

  // A table: cells flow row-major into col_widths.size() columns (one per cell for a bare
  // horizontal layout, one column for a bare grid). px tracks fix a width, percent tracks stretch.
  // A `resizable` table gets a draggable seam between columns (drawn as a blank column when the
  // table shows no inner borders); a dragged column keeps its width.
  const int n = static_cast<int>(cells.size());
  int cols = static_cast<int>(L.col_widths.size());
  if (cols == 0)
    cols = L.kind == LayoutKind::Horizontal ? std::max(1, n) : 1;
  const int rows = n == 0 ? 0 : (n + cols - 1) / cols;
  const bool inner = L.borders == BorderShow::Inner || L.borders == BorderShow::All;
  const bool outer = L.borders == BorderShow::Outer || L.borders == BorderShow::All;
  const bool resizable = L.resizable && cols > 1;
  const std::string key = "cols|" + gid;
  Impl::GridSizes *cs = nullptr;
  if (resizable) {
    cs = &m.grid_sizes[key];
    if (cs->size.size() != static_cast<std::size_t>(cols)) {
      cs->size.assign(static_cast<std::size_t>(cols), 0);
      cs->fixed.assign(static_cast<std::size_t>(cols), false);
      cs->seeded = false;
    }
    if (!cs->seeded) { // the persisted widths (seed_grid_columns) fix their columns, once
      for (std::size_t c = 0; c < cs->size.size() && c < f.columns.size(); ++c)
        if (f.columns[c] > 0.0f) {
          cs->size[c] = std::max(1, m.px_to_cols(f.columns[c]));
          cs->fixed[c] = true;
        }
      cs->seeded = true;
    }
    for (int c = 0; c < cols; ++c) {
      const std::size_t k = static_cast<std::size_t>(c);
      float px = 0.0f;
      if (cs->fixed[k])
        px = static_cast<float>(cs->size[k] * m.opt.cell_px_w);
      else if (k < L.col_widths.size() && L.col_widths[k].unit == Unit::Px)
        px = L.col_widths[k].value; // authored: as written, so a reload never drifts it
      m.last_columns.push_back(px);
    }
    report(m.last_columns);
  }
  // Layout::fill across: each column with a width is that wide at the least (the user's, else the
  // authored px) and grows with the table's room in proportion to it, unless the table has "N%"
  // columns, which take the spare width as they always do. A column with no width keeps its
  // content's.
  bool fill_w = L.fill;
  for (const Track &t : L.col_widths)
    if (t.unit == Unit::Percent)
      fill_w = false;
  std::vector<int> least(static_cast<std::size_t>(cols), 0);
  if (fill_w)
    for (int c = 0; c < cols; ++c) {
      const std::size_t k = static_cast<std::size_t>(c);
      if (k < L.col_widths.size() && L.col_widths[k].unit == Unit::Px)
        least[k] = std::max(1, m.px_to_cols(L.col_widths[k].value));
      if (cs) {
        cs->fill = true;
        cs->authored.resize(static_cast<std::size_t>(cols), 0);
        cs->authored[k] = least[k];
        if (cs->fixed[k])
          least[k] = cs->size[k];
      }
    }
  else if (cs)
    cs->fill = false;
  constexpr int kAnyGrow = 1 << 20; // a rule's: the column grows by its cells', the least
  std::vector<fx::Elements> lines;
  for (int r = 0; r < rows; ++r) {
    if (inner && r > 0) {
      fx::Elements rule;
      for (int c = 0; c < cols; ++c) {
        if (c > 0)
          rule.push_back(fx::separator() | tint);
        rule.push_back(fill_w && least[static_cast<std::size_t>(c)] > 0
                           ? fill_cell(fx::separator() | tint, 0, kAnyGrow)
                           : fx::separator() | tint);
      }
      lines.push_back(std::move(rule));
    }
    fx::Elements line;
    const auto style = f.row_styles.find(static_cast<std::size_t>(r * cols));
    const bool lit = style != f.row_styles.end() && style->second == 1; // a selected row
    for (int c = 0; c < cols; ++c) {
      const int i = r * cols + c;
      fx::Element cell = i < n ? cells[static_cast<std::size_t>(i)] : fx::emptyElement();
      if (lit)
        cell = cell | m.tl().selected();
      if (fill_w && least[static_cast<std::size_t>(c)] > 0) {
        const int w = least[static_cast<std::size_t>(c)];
        cell = fill_cell(std::move(cell), w, w);
      } else if (cs && cs->fixed[static_cast<std::size_t>(c)]) {
        cell = cell | fx::size(fx::WIDTH, fx::EQUAL, cs->size[static_cast<std::size_t>(c)]);
      } else if (c < static_cast<int>(L.col_widths.size())) {
        const Track &t = L.col_widths[static_cast<std::size_t>(c)];
        if (t.unit == Unit::Px)
          cell = cell | fx::size(fx::WIDTH, fx::EQUAL, std::max(1, m.px_to_cols(t.value)));
        else if (t.unit == Unit::Percent)
          cell = cell | fx::xflex;
      }
      if (r < static_cast<int>(L.row_heights.size()) &&
          L.row_heights[static_cast<std::size_t>(r)].unit == Unit::Px)
        cell = cell | fx::size(fx::HEIGHT, fx::GREATER_THAN,
                               m.px_to_rows(L.row_heights[static_cast<std::size_t>(r)].value));
      if (r == 0 && cs) // a column's drawn width, for the drag that fixes it
        cell = cell | fx::reflect(m.boxes["col|" + key + "#" + std::to_string(c)]);
      if (L.fill && c == 0 && r < 2) // the header's height and a row's, for the rows that fit
        cell = cell | layout_box(m.boxes[(r == 0 ? "fhead|" : "frow|") + gid]);
      if (c > 0 && (inner || resizable)) {
        fx::Element sep = inner ? fx::separator() : fx::separatorEmpty();
        line.push_back(resizable
                           ? seam(sep, key, c, false,
                                  "seam|" + key + "#" + std::to_string(c) + "@" + std::to_string(r))
                           : sep | tint);
      }
      line.push_back(std::move(cell));
    }
    lines.push_back(std::move(line));
  }
  fx::Element box = lines.empty() ? fx::emptyElement() : fx::gridbox(std::move(lines));
  // Layout::fill down: in a window with a height of its own (authored, the user's, maximized), the
  // rows' area runs down to what the window draws after the table, blank past the last row, and
  // the rows that fit there are reported (grid_fit_rows). Measured on the frame before, as a text
  // view's fill is under ImGui: where the table starts in the window's body, what the body has
  // after it (its content's height, not its box, which a frame stretches to the view), and the
  // view's height. In a window that fits its content there is no more room: 0.
  if (L.fill) {
    const auto wi = m.windows.find(win);
    const bool own_h = wi != m.windows.end() && (wi->second.maximized || wi->second.h > 0);
    const auto at = [&](const std::string &k) -> const fx::Box * {
      const auto it = m.boxes.find(k);
      return it == m.boxes.end() ? nullptr : &it->second;
    };
    const fx::Box *g = at("fgrid|" + gid), *body = at("wbody|" + win), *view = at("wview|" + win),
                  *head = at("fhead|" + gid), *row = at("frow|" + gid);
    if (!own_h) {
      m.last_fit_rows = 0;
    } else if (g && body && view && head && wi->second.content_h > 0) {
      const int top = g->y_min - body->y_min;
      const int below = (body->y_min + wi->second.content_h - 1) - g->y_max;
      // The grid's own height, inside any frame: the frame's lines are above `g` and in `below`.
      const int room = (view->y_max - view->y_min + 1) - top - std::max(0, below);
      const int head_h = std::max(1, head->y_max - head->y_min + 1);
      const int row_h = (row ? std::max(1, row->y_max - row->y_min + 1) : 1) + (inner ? 1 : 0);
      m.last_fit_rows = std::max(0, (room - head_h) / row_h);
      if (room > 0)
        box = box | fx::size(fx::HEIGHT, fx::GREATER_THAN, room);
    } // else not laid out yet: the next frame measures it (-1, nothing reported)
    box = box | layout_box(m.boxes["fgrid|" + gid]);
  }
  if (outer)
    box = box | frame;
  m.add(box);
}

int FtxuiBackend::grid_fit_rows() const { return m_->last_fit_rows; }

// ---- disabled / tooltip / pointer queries
// ---------------------------------------------------------

void FtxuiBackend::begin_disabled() { ++m_->disabled; }
void FtxuiBackend::end_disabled() {
  if (m_->disabled > 0)
    --m_->disabled;
}

void FtxuiBackend::focus_next_window() { m_->raise_next = true; }
void FtxuiBackend::raise_next_window() { m_->lift_next = true; }
void FtxuiBackend::next_window_behind(const std::vector<std::string> &ids) {
  m_->behind_next = ids;
}
void FtxuiBackend::next_window_resizable(bool resizable) { m_->next_resizable = resizable; }
void FtxuiBackend::next_window_modal() { m_->next_modal = true; }

bool FtxuiBackend::next_window_maximize(bool *maximized) {
  if (m_->opt.hosted)
    return false; // the host's window chrome: tvision's zoom box
  m_->pending_max = maximized;
  return true;
}

void FtxuiBackend::item_badge(const char *text) {
  Impl &m = *m_;
  if (!text || !*text || m.stack.empty())
    return;
  fx::Element *last = m.top().last();
  if (!last)
    return;
  // Centred to the picture's columns, by hand: a size(WIDTH, EQUAL) box is two columns wider.
  const int pad = std::max(0, (m.last_picture_cols - fx::string_width(text)) / 2);
  fx::Element label = fx::hbox({fx::text(std::string(pad, ' ')), fx::text(text) | fx::bold});
  *last = fx::vbox({*last, label}); // the picture keeps its reflected box: still the item
}

// CV8c: what a fixed widget draws after its main item leaves that item the last one (tf_editor's
// axis and table after its canvas), so a tooltip, a click or a hover asked of it after the widget
// is its main item's.
void FtxuiBackend::begin_trailer() { m_->trailers.push_back(m_->last_item); }
void FtxuiBackend::end_trailer() {
  Impl &m = *m_;
  if (m.trailers.empty())
    return;
  m.last_item = m.trailers.back();
  m.trailers.pop_back();
}

void FtxuiBackend::set_tooltip(const char *text) {
  Impl &m = *m_;
  if (text && item_shows_tooltip() && m.tooltip_for_item()) {
    m.tooltip = text;
    m.tooltip_has_opts = false;
  }
}

// §10.2 a terminal shows the focused item's tooltip, and the hovered one's. An open context menu's
// rows are no items: a tip of theirs, with options or not, has none to attach to.
bool FtxuiBackend::item_shows_tooltip() {
  const Impl &m = *m_;
  return !m.ctx_collect && !m.last_item.empty() &&
         (m.last_item == m.focused || m.last_item == m.hovered ||
          m.hover_groups.count(m.last_item));
}

void FtxuiBackend::set_tooltip_styled(const char *text, const TooltipOptions &o) {
  Impl &m = *m_;
  if (!item_shows_tooltip() || !m.tooltip_for_item())
    return;
  m.tooltip = text ? text : "";
  m.tooltip_opts = o;
  m.tooltip_has_opts = true;
}

// §8.4 the main window's canvas's: no item is under the pointer, which the core has found over
// the canvas and no window, so there is nothing to ask item_shows_tooltip about.
void FtxuiBackend::set_main_window_tooltip(const char *text, const TooltipOptions *o) {
  Impl &m = *m_;
  m.tooltip = text ? text : "";
  m.tooltip_has_opts = o != nullptr;
  m.tooltip_main = !m.tooltip.empty() || o != nullptr;
  if (o)
    m.tooltip_opts = *o;
}

bool FtxuiBackend::tooltip_styled() const { return m_->tooltip_has_opts; }

bool FtxuiBackend::item_clicked() {
  const Impl &m = *m_;
  if (!m.last_item.empty() && m.last_item == m.group_hit_id)
    return m.group_hit; // an item group: a press on it, or Enter / Space while it has focus
  return !m.last_item.empty() && m.pressed(m.last_item);
}
bool FtxuiBackend::item_hovered() {
  const Impl &m = *m_;
  return !m.last_item.empty() && !m.is_disabled() &&
         (m.hovered == m.last_item || m.hover_groups.count(m.last_item) != 0);
}

// §4.6 a group that is one item: its own frame of the walk, then one item over all of it. In Tab
// order it comes before what it holds. Focus marks it with a bar in a gutter column to its left
// (`>` where the terminal has no block glyphs) and a grey background; so does the pointer, with
// `hover: highlight`, as a thinner bar. The gutter is there whenever it can be lit, so the layout
// never shifts.
void FtxuiBackend::begin_item_group(const char *id, const ItemGroupOptions &opts) {
  Impl &m = *m_;
  Impl::Frame f;
  f.type = Impl::Frame::Type::ItemGroup;
  f.id = m.uid(std::string("g|") + (id ? id : ""));
  m.claim_ids(f.id); // §13 the group is its widget's item, before anything inside it
  f.focusable = opts.focusable && !m.is_disabled();
  f.highlight = opts.highlight;
  if (f.focusable) {
    if (m.focus_next && m.cur_menu.empty()) {
      m.focus_next = false;
      m.set_focus(f.id); // autofocus:
    }
    if (!m.cur_menu.empty())
      m.walk.menu_items[m.cur_menu].push_back(f.id);
    else
      m.walk.focus_order.push_back(f.id);
  }
  m.item_groups.push_back(f.id);
  m.stack.push_back(std::move(f));
}

// A terminal takes a clipboard escape of any size it likes; a link fits many times over, and a
// payload past this is more likely a mistake than something to copy.
constexpr std::size_t kMaxClipboard = 1 << 20;

bool FtxuiBackend::set_clipboard(cvc::app &, const std::string &text) {
  return clipboard_copy(text);
}

bool FtxuiBackend::clipboard_copy(const std::string &text) {
  Impl &m = *m_;
  if (m.opt.hosted || text.size() > kMaxClipboard)
    return false;
  m.clipboard_out += gfx::osc52_copy(text);
  return true;
}

bool FtxuiBackend::clipboard_request() {
  Impl &m = *m_;
  if (m.opt.hosted)
    return false;
  m.clipboard_out += gfx::osc52_query();
  return true;
}

std::string FtxuiBackend::take_clipboard() {
  std::string out;
  out.swap(m_->clipboard_out);
  return out;
}

FullscreenView FtxuiBackend::begin_fullscreen_view() {
  Impl &m = *m_;
  Impl::Frame f;
  f.type = Impl::Frame::Type::Fullscreen;
  m.stack.push_back(std::move(f));
  FullscreenView v;
  if (m.opt.hosted)
    return v;
  v.shown = true;
  // The screen less a column each side (draw_image's widest picture), in the document's px.
  v.w = static_cast<float>(std::max(1, m.term_w - 2) * m.opt.cell_px_w);
  v.h = static_cast<float>(std::max(1, m.term_h) * m.opt.cell_px_h);
  v.controls_h = static_cast<float>(m.opt.cell_px_h);
  if (m.ev_live && m.ev.kind == TermEvent::Kind::Key && m.ev.key == "Escape") {
    m.use();
    v.exit = true;
  }
  return v;
}

void FtxuiBackend::end_fullscreen_view() {
  Impl &m = *m_;
  if (m.stack.empty() || m.top().type != Impl::Frame::Type::Fullscreen)
    return;
  Impl::Frame f = m.pop();
  if (m.opt.hosted)
    return;
  // Over everything, the screen cleared under it: the picture centred, its controls below it.
  fx::Element el = f.items.empty() ? fx::emptyElement() : fx::vbox(std::move(f.items));
  el = fx::vbox({fx::filler(), el | fx::hcenter, fx::filler()}) |
       fx::size(fx::WIDTH, fx::EQUAL, std::max(1, m.term_w)) |
       fx::size(fx::HEIGHT, fx::EQUAL, std::max(1, m.term_h)) | fx::clear_under;
  m.layers.push_back({m.z_top + 1, place(isolated(std::move(el)), 0, 0)});
}

void FtxuiBackend::end_item_group() {
  Impl &m = *m_;
  if (m.stack.empty() || m.top().type != Impl::Frame::Type::ItemGroup)
    return;
  Impl::Frame f = m.pop();
  if (!m.item_groups.empty())
    m.item_groups.pop_back();
  const std::string gid = f.id;
  fx::Element el = f.items.empty() ? fx::emptyElement() : fx::vbox(std::move(f.items));
  const bool focused = f.focusable && m.has_focus(gid);
  const bool over = !m.is_disabled() && (m.hovered == gid || m.hover_groups.count(gid) != 0);
  if (f.focusable || f.highlight) {
    const bool lit = focused || (f.highlight && over);
    const bool blocks = unicode_glyphs();
    const char *mark = focused ? (blocks ? "\xE2\x96\x8C" : ">") // U+258C left half block
                       : lit   ? (blocks ? "\xE2\x94\x82" : "|") // U+2502 light vertical
                               : " ";
    // A separator fills the group's height: the mark is beside every row of it.
    fx::Element gutter = fx::separatorCharacter(mark) | (focused ? fx::bold : fx::nothing);
    el = el | fx::xflex;
    if (lit && image_mode() != ImageMode::Mono)
      el = el | fx::bgcolor(m.tl().fixed(UiRole::selection)); // behind the text: a picture's
                                                              // cells keep theirs
    el = fx::hbox({gutter, el});
  }
  if (focused)
    el = el | fx::focus; // a scrolled window keeps it in view
  Impl::Item it;
  it.id = gid;
  it.win = m.wins.empty() ? std::string() : m.wins.back();
  it.menu = m.cur_menu;
  it.group = m.item_groups.empty() ? std::string() : m.item_groups.back();
  it.area = m.area_now();
  it.focusable = f.focusable;
  m.add(el | fx::reflect(m.boxes[gid]));
  m.walk.items.push_back(std::move(it));
  m.last_item = gid;
  m.group_hit_id = gid;
  m.group_hit = f.focusable ? m.activated(gid) : m.pressed(gid);
}
bool FtxuiBackend::item_dragged() {
  return !m_->last_item.empty() && !m_->is_disabled() && m_->moved && m_->active == m_->last_item;
}
bool FtxuiBackend::item_drag_started() { return item_clicked(); }
bool FtxuiBackend::item_drag_ended() {
  return !m_->last_item.empty() && !m_->is_disabled() && m_->release_id == m_->last_item;
}

bool FtxuiBackend::item_pointer(float &x, float &y, float &dx, float &dy, int &button) {
  Impl &m = *m_;
  x = y = dx = dy = 0.0f;
  button = 0;
  if (m.last_item.empty())
    return false;
  const fx::Box &b = m.boxes[m.last_item];
  const float cw = static_cast<float>(m.opt.cell_px_w), ch = static_cast<float>(m.opt.cell_px_h);
  x = (m.ptr_x - b.x_min) * cw + cw / 2;
  y = (m.ptr_y - b.y_min) * ch + ch / 2;
  if (m.active == m.last_item) {
    dx = (m.ptr_x - m.press_x) * cw;
    dy = (m.ptr_y - m.press_y) * ch;
    button = 1;
  }
  return true;
}

// ---- leaves
// --------------------------------------------------------------------------------------

// §5.28 each text has a context menu with Copy (a value's: the value).
void FtxuiBackend::text_line(const char *t) {
  m_->leaf(m_->uid("t|"), false, text_block(t));
  m_->leaf_menu(Impl::Menu::Text, t ? t : "");
}

// "label: value"; with no label just the value, as the ImGui backend draws it.
static std::string labelled(const char *label, const std::string &value) {
  return label && *label ? std::string(label) + ": " + value : value;
}

void FtxuiBackend::text_value(const char *label, const std::string &value) {
  m_->leaf(m_->uid("t|"), false, text_block(labelled(label, value)));
  m_->leaf_menu(Impl::Menu::Text, value);
}

void FtxuiBackend::text_line_colored(const char *t, const float rgb[3]) {
  m_->leaf(m_->uid("t|"), false, text_block(t) | fx::color(rgb_color(rgb)));
  m_->leaf_menu(Impl::Menu::Text, t ? t : "");
}

void FtxuiBackend::text_value_colored(const char *label, const std::string &value,
                                      const float rgb[3]) {
  m_->leaf(m_->uid("t|"), false, text_block(labelled(label, value)) | fx::color(rgb_color(rgb)));
  m_->leaf_menu(Impl::Menu::Text, value);
}

// §5.29 the picture just drawn: Save image... / Save video... in its context menu.
void FtxuiBackend::item_save(const MediaSave &m) {
  Impl &m_impl = *m_;
  if (m_impl.walk.items.empty() || m_impl.walk.items.back().id != m_impl.last_item)
    return;
  Impl::Item &it = m_impl.walk.items.back();
  it.ctx = Impl::Menu::Save;
  it.save = std::make_shared<const MediaSave>(m);
}

void FtxuiBackend::next_item_copy(const std::string &text) {
  m_->next_copy = text;
  m_->have_next_copy = true;
}

void FtxuiBackend::begin_text_color(const float rgb[3]) {
  m_->text_colors.push_back(rgb_color(rgb));
}
void FtxuiBackend::end_text_color() {
  if (!m_->text_colors.empty())
    m_->text_colors.pop_back();
}

// §5.20 a rich text: one item for the paragraph (its own clicks and hover, its tooltip), and
// before it one for each link, in Tab order as they read. A press on a link's cells is the link's
// (Impl::link_at); Enter or Space activates the focused one. The link under the pointer or with
// focus shows its tip on the tooltip line.
RichTextEvent FtxuiBackend::rich_text(const std::vector<TextRun> &runs, const RichTextOptions &o) {
  Impl &m = *m_;
  const std::string id = m.uid("rt|");
  RichTextEvent ev;
  RichLook look;
  look.colour = image_mode() != ImageMode::Mono;
  const TermLook &tl = m.tl();
  look.link = tl.fixed(UiRole::link);
  look.code = tl.fixed(UiRole::code);
  look.code_inner = tl.code_inner();
  look.wrap = o.wrap;
  look.max_lines = o.max_lines;
  look.max_cols = o.max_width > 0.0f ? std::max(1, m.px_to_cols(o.max_width)) : 0;
  look.ellipsis = unicode_glyphs() ? "\xE2\x80\xA6" : "...";
  if (o.rgb) {
    look.tint = true;
    look.tint_color = rgb_color(o.rgb);
  }
  const int links = std::max(0, o.links);
  look.links.assign(static_cast<std::size_t>(links), 0);
  // With max_lines a link in the lines cut away isn't drawn, so it is no stop either: the links
  // laid out at the width the paragraph had last frame (before it has one, the walk's guess).
  std::vector<bool> drawn(static_cast<std::size_t>(links), true);
  if (o.max_lines > 0 && links > 0) {
    int w = m.rich_width();
    if (const auto b = m.boxes.find(id); b != m.boxes.end() && b->second.x_max >= b->second.x_min)
      w = b->second.x_max - b->second.x_min + 1;
    if (look.max_cols > 0)
      w = std::min(w, look.max_cols);
    const auto picture = [](const TextRun &r) { return rich_cells(r.text, 0u); };
    const RichLayout l = layout_rich_text(runs, o.wrap ? static_cast<float>(std::max(1, w)) : 0.0f,
                                          o.max_lines, rich_cells, picture, look.ellipsis);
    std::fill(drawn.begin(), drawn.end(), false);
    for (const RichLine &line : l.lines)
      for (const RichPiece &p : line.pieces)
        if (p.run < runs.size() && runs[p.run].link >= 0 && runs[p.run].link < links)
          drawn[static_cast<std::size_t>(runs[p.run].link)] = true;
  }
  bool focused = false;
  for (int k = 0; k < links; ++k) {
    if (!drawn[static_cast<std::size_t>(k)])
      continue;
    const std::string lid = id + "/" + std::to_string(k);
    Impl::Item it;
    it.id = lid;
    it.win = m.wins.empty() ? std::string() : m.wins.back();
    it.menu = m.cur_menu;
    it.group = m.item_groups.empty() ? std::string() : m.item_groups.back();
    it.area = m.area_now();
    it.focusable = !m.is_disabled();
    if (it.focusable) {
      if (m.focus_next && m.cur_menu.empty()) {
        m.focus_next = false;
        m.set_focus(lid); // autofocus:
      }
      if (!m.cur_menu.empty())
        m.walk.menu_items[m.cur_menu].push_back(lid);
      else
        m.walk.focus_order.push_back(lid);
    }
    m.walk.items.push_back(std::move(it));
    if (ev.clicked < 0 && m.activated(lid))
      ev.clicked = k;
    int &st = look.links[static_cast<std::size_t>(k)];
    if (!m.is_disabled() && m.hovered == lid) {
      ev.hovered = k;
      st = 1;
    }
    if (m.has_focus(lid)) {
      st = 2;
      focused = true;
    }
    const std::size_t ki = static_cast<std::size_t>(k);
    if (st != 0 && ki < o.link_tips.size() && !o.link_tips[ki].empty() &&
        (st == 1 || !m.tooltip_main)) // the canvas's, which a link replaces only under the pointer
      m.tooltip = o.link_tips[ki];
  }
  auto hits = std::make_shared<RichHits>();
  fx::Element el = std::make_shared<RichTextNode>(runs, std::move(look), m.rich_width(), hits);
  if (focused)
    el = el | fx::focus; // a scrolled window keeps the focused link in view
  m.leaf(id, false, el);
  m.walk.items.back().rich = std::move(hits);
  std::string shown; // §5.28 the paragraph's text, a picture as its :shortcode:
  for (const TextRun &r : runs)
    shown += r.text;
  m.leaf_menu(Impl::Menu::Text, shown);
  return ev;
}

void FtxuiBackend::separator() {
  Impl &m = *m_;
  if (m.ctx_collect) { // §5.30 in a context menu's document items
    m.ctx_row("", false, false, true);
    return;
  }
  if (m.opt.hosted && !m.cur_menu.empty())
    m.hosted_add(HostedMenuItem{"", "", false, false, true});
  m.add(fx::separator());
}

bool FtxuiBackend::button(const char *label) { return button_with(label, ButtonLook{}); }

bool FtxuiBackend::table_header(const std::string &label, int dir, bool sortable) {
  Impl &m = *m_;
  const std::string id = m.uid("th|" + label);
  const bool hit = sortable && m.activated(id);
  fx::Element el = text_block(table_header_text(label, dir, unicode_glyphs())) | fx::bold;
  if (sortable && m.has_focus(id))
    el = el | m.tl().focused();
  m.leaf(id, sortable, el);
  return hit;
}

// A selectable row: an item of its own (a stop in Tab order), its mark a gutter column ahead of its
// first cell (end_grid puts it there), and the item group of what its cells draw, so a press on
// their text is the row's while a button keeps its own. end_grid draws a selected row inverted.
TableRowEvent FtxuiBackend::begin_table_row(const char *id, int row, const TableRowOptions &o) {
  Impl &m = *m_;
  TableRowEvent e;
  if (m.stack.empty() || m.top().type != Impl::Frame::Type::Grid || m.top().cells.empty()) {
    m.table_rows.emplace_back(); // no row drawn; end_table_row still pairs with this
    return e;
  }
  Impl::Frame &g = m.top();
  const std::string rid = m.uid(std::string("tr|") + (id ? id : ""));
  const bool focusable = !m.is_disabled();
  if (focusable && g.focus_next_row) // Down on the row before
    m.set_focus(rid);
  g.focus_next_row = false;
  Impl::Item it;
  it.id = rid;
  it.win = m.wins.empty() ? std::string() : m.wins.back();
  it.menu = m.cur_menu;
  it.group = m.item_groups.empty() ? std::string() : m.item_groups.back();
  it.area = m.area_now();
  it.focusable = focusable;
  if (focusable) {
    if (m.focus_next && m.cur_menu.empty()) {
      m.focus_next = false;
      m.set_focus(rid);
    }
    m.walk.focus_order.push_back(rid);
  }
  m.walk.items.push_back(std::move(it));
  const bool focused = m.has_focus(rid);
  if (m.pressed(rid)) {
    if (m.double_press(rid)) {
      e.activated = true;
    } else if (o.select) {
      e.clicked = true;
      e.ctrl = m.ev.ctrl;
      e.shift = m.ev.shift;
    }
  }
  if (focused) {
    if (o.select && m.key(rid, "Space")) {
      e.clicked = true;
      e.ctrl = m.ev.ctrl;
      e.shift = m.ev.shift;
    } else if (m.key(rid, "Return")) {
      e.activated = true;
    } else if (o.select && row + 1 < o.rows && m.key(rid, "Down")) {
      e.step = 1;
      e.shift = m.ev.shift;
      g.focus_next_row = true;
    } else if (o.select && row > 0 && !g.last_row.empty() && m.key(rid, "Up")) {
      e.step = -1;
      e.shift = m.ev.shift;
      m.set_focus(g.last_row);
    }
  }
  e.context = m.menu_asked_on(rid);
  const bool blocks = unicode_glyphs();
  fx::Element mark = fx::text(focused ? (blocks ? "\xE2\x96\x8C" : ">") : " "); // U+258C
  if (focused)
    mark = mark | fx::bold | fx::focus; // a scrolled window keeps the focused row in view
  const std::size_t cell = g.cells.size() - 1;
  g.row_marks[cell] = mark | fx::reflect(m.boxes[rid]);
  if (o.select && o.selected)
    g.row_styles[cell] = 1;
  g.last_row = rid;
  m.item_groups.push_back(rid); // its cells' text presses are the row's (groups_around)
  m.table_rows.push_back(rid);
  m.last_item = rid;
  return e;
}

void FtxuiBackend::end_table_row() {
  Impl &m = *m_;
  if (m.table_rows.empty())
    return;
  const std::string rid = m.table_rows.back();
  m.table_rows.pop_back();
  if (!rid.empty() && !m.item_groups.empty() && m.item_groups.back() == rid)
    m.item_groups.pop_back();
}

// A tree: a line a node (the focus gutter, the indent, the open / closed mark, the text), each an
// item; the selected ones inverted. A press on the mark opens or closes it, on the text selects
// it; the keys move, open, close, select and activate while a node has the focus.
TreeEvent FtxuiBackend::tree(const char *label, const char *id, const TreeView &view) {
  Impl &m = *m_;
  TreeEvent e;
  if (label && *label && !m.ctx_collect)
    m.add(fx::text(label));
  const std::string base = m.uid(std::string("tree|") + (id ? id : ""));
  const int n = static_cast<int>(view.nodes.size());
  std::vector<std::string> ids(view.nodes.size());
  for (int i = 0; i < n; ++i)
    ids[static_cast<std::size_t>(i)] = base + "/" + view.nodes[static_cast<std::size_t>(i)].id;
  const bool blocks = unicode_glyphs();
  Impl::Frame box; // the nodes, in a scrolling box when the tree has rows
  m.stack.push_back(std::move(box));
  const auto pick = [&](int to) {
    m.set_focus(ids[static_cast<std::size_t>(to)]);
    e.clicked = to;
    e.shift = m.ev.shift;
  };
  for (int i = 0; i < n; ++i) {
    const TreeNodeView &node = view.nodes[static_cast<std::size_t>(i)];
    const std::string &nid = ids[static_cast<std::size_t>(i)];
    const int depth = std::max(0, node.depth);
    if (m.has_focus(nid)) {
      if (i + 1 < n && m.key(nid, "Down")) {
        if (view.select)
          pick(i + 1);
        else
          m.set_focus(ids[static_cast<std::size_t>(i + 1)]);
      } else if (i > 0 && m.key(nid, "Up")) {
        if (view.select)
          pick(i - 1);
        else
          m.set_focus(ids[static_cast<std::size_t>(i - 1)]);
      } else if (node.branch && !node.open && m.key(nid, "Right")) {
        e.toggled = i;
      } else if (node.branch && node.open && i + 1 < n && m.key(nid, "Right")) {
        if (view.select)
          pick(i + 1);
      } else if (node.branch && node.open && m.key(nid, "Left")) {
        e.toggled = i;
      } else if (depth > 0 && m.key(nid, "Left")) {
        int up = i - 1; // its parent: the nearest node above it one level up
        while (up >= 0 && view.nodes[static_cast<std::size_t>(up)].depth >= depth)
          --up;
        if (up >= 0 && view.select)
          pick(up);
      } else if (view.select && m.key(nid, "Space")) {
        e.clicked = i;
        e.ctrl = m.ev.ctrl;
        e.shift = m.ev.shift;
      } else if (m.key(nid, "Return")) {
        e.activated = i;
      }
    }
    if (m.pressed(nid)) {
      // Where the press landed, by the box the node was drawn in last: on its mark (two columns
      // after the gutter and the indent) it opens or closes a branch.
      const fx::Box &b = m.boxes[nid];
      const int mark_x = b.x_min + 1 + 2 * depth;
      if (node.branch && m.press_x >= mark_x && m.press_x <= mark_x + 1) {
        e.toggled = i;
      } else if (m.double_press(nid)) {
        e.activated = i;
      } else if (view.select) {
        e.clicked = i;
        e.ctrl = m.ev.ctrl;
        e.shift = m.ev.shift;
      }
    }
    if (m.menu_asked_on(nid))
      e.context = i;
    const bool focused = m.has_focus(nid);
    const char *gutter = focused ? (blocks ? "\xE2\x96\x8C" : ">") : " "; // U+258C
    const char *mk = !node.branch ? "  "
                     : node.open  ? (blocks ? "\xE2\x96\xBE " : "- ") // U+25BE
                                  : (blocks ? "\xE2\x96\xB8 " : "+ "); // U+25B8
    fx::Element text = fx::text(node.label.empty() ? std::string("(unnamed)") : node.label);
    if (node.selected && view.select)
      text = text | m.tl().selected();
    fx::Element line = fx::hbox({fx::text(gutter) | (focused ? fx::bold : fx::nothing),
                                 fx::text(std::string(static_cast<std::size_t>(depth) * 2, ' ')),
                                 fx::text(mk), text});
    m.leaf(nid, true, line);
  }
  if (n == 0 && !view.empty.empty())
    m.add(fx::text(view.empty) | m.tl().dim());
  Impl::Frame f = m.pop();
  fx::Element body = f.items.empty() ? fx::emptyElement() : fx::vbox(std::move(f.items));
  if (view.rows > 0)
    body = body | fx::vscroll_indicator | fx::yframe |
           fx::size(fx::HEIGHT, fx::EQUAL, std::max(1, view.rows));
  m.add(body);
  return e;
}

// §5.27 a chosen button is [>label<] in bold, as wide as [ label ], so choosing one moves nothing.
// A picture (look.icon) isn't drawn: a button is its label in a terminal.
bool FtxuiBackend::button_with(const char *label, const ButtonLook &look) {
  Impl &m = *m_;
  const std::string id = m.uid(std::string("b|") + label);
  const bool hit = m.activated(id);
  fx::Element el = look.selected ? fx::text(std::string("[>") + label + "<]") | fx::bold
                                 : fx::text(std::string("[ ") + label + " ]");
  if (m.has_focus(id))
    el = el | m.tl().focused();
  m.leaf(id, true, el);
  return hit;
}

BoolEdit FtxuiBackend::checkbox(const char *label, bool current) {
  Impl &m = *m_;
  const std::string id = m.uid(std::string("c|") + label);
  BoolEdit e;
  e.value = current;
  if (m.activated(id)) {
    e.value = !current;
    e.changed = e.committed = true;
  }
  fx::Element box = fx::text(e.value ? "[x]" : "[ ]");
  if (m.has_focus(id))
    box = box | m.tl().focused();
  m.leaf(id, true, fx::hbox({box, fx::text(std::string(" ") + label)}));
  return e;
}

namespace {

// The keyboard step of a slider over [lo, hi]: Left/Right one step, PageDown/PageUp a tenth of the
// range, Home/End the ends. Returns whether a key moved it, with the new (unclamped) value.
template <class Take>
bool slider_key(Take &&take, double v, double lo, double hi, double step, double &out) {
  const double page = std::max(step, (hi - lo) / 10.0);
  if (take("Left"))
    out = v - step;
  else if (take("Right"))
    out = v + step;
  else if (take("PageDown"))
    out = v - page;
  else if (take("PageUp"))
    out = v + page;
  else if (take("Home"))
    out = lo;
  else if (take("End"))
    out = hi;
  else
    return false;
  return true;
}

constexpr int kGaugeWidth = 20;

} // namespace

IntEdit FtxuiBackend::slider_int(const char *label, const char *key, int current, int lo, int hi) {
  Impl &m = *m_;
  const std::string id = m.uid(std::string("si|") + (key ? key : label));
  const std::string gid = "g|" + id;
  IntEdit e;
  e.value = current;
  const auto fl = m.inflight.find(id);
  int v = fl != m.inflight.end() ? static_cast<int>(fl->second) : current;
  if (!m.is_disabled()) {
    double nv = v;
    if (slider_key([&](const char *k) { return m.key(id, k); }, v, lo, hi, 1.0, nv)) {
      const int iv = std::clamp(static_cast<int>(std::lround(nv)), lo, hi);
      m.inflight.erase(id);
      e = {iv != current, iv != current, iv};
      v = iv;
    } else {
      const fx::Box &g = m.boxes[gid];
      const bool on_gauge = m.press_id == id && inside(g, m.ptr_x, m.ptr_y);
      if ((on_gauge || (m.active == id && m.moved && m.inflight.count(id))) && hi > lo) {
        const double t =
            std::clamp(double(m.ptr_x - g.x_min) / std::max(1, g.x_max - g.x_min), 0.0, 1.0);
        v = lo + static_cast<int>(std::lround(t * (hi - lo)));
        m.inflight[id] = v;
        e.changed = v != current;
        e.value = v;
      }
      if (m.release_id == id && m.inflight.count(id)) {
        e.value = static_cast<int>(m.inflight[id]);
        e.changed = e.committed = true;
        m.inflight.erase(id);
        v = e.value;
      }
    }
  }
  const float p = hi > lo ? std::clamp(float(v - lo) / float(hi - lo), 0.f, 1.f) : 0.f;
  fx::Element name = fx::text(std::string(label) + " ");
  if (m.has_focus(id))
    name = name | m.tl().focused();
  m.leaf(id, true,
         fx::hbox({name,
                   fx::gauge(p) | fx::size(fx::WIDTH, fx::EQUAL, kGaugeWidth) |
                       fx::reflect(m.boxes[gid]),
                   fx::text(" " + std::to_string(v))}));
  return e;
}

DoubleEdit FtxuiBackend::slider_double(const char *label, const char *key, double current,
                                       double lo, double hi, const char *fmt) {
  Impl &m = *m_;
  const std::string id = m.uid(std::string("sd|") + (key ? key : label));
  const std::string gid = "g|" + id;
  DoubleEdit e;
  e.value = current;
  const auto fl = m.inflight.find(id);
  double v = fl != m.inflight.end() ? fl->second : current;
  if (!m.is_disabled()) {
    const double step = (hi - lo) / (m.ev.ctrl ? 1000.0 : 100.0);
    double nv = v;
    if (hi > lo && slider_key([&](const char *k) { return m.key(id, k); }, v, lo, hi, step, nv)) {
      nv = std::clamp(nv, lo, hi);
      m.inflight.erase(id);
      e = {nv != current, nv != current, nv};
      v = nv;
    } else {
      const fx::Box &g = m.boxes[gid];
      const bool on_gauge = m.press_id == id && inside(g, m.ptr_x, m.ptr_y);
      if ((on_gauge || (m.active == id && m.moved && m.inflight.count(id))) && hi > lo) {
        const double t =
            std::clamp(double(m.ptr_x - g.x_min) / std::max(1, g.x_max - g.x_min), 0.0, 1.0);
        v = lo + t * (hi - lo);
        m.inflight[id] = v;
        e.changed = v != current;
        e.value = v;
      }
      if (m.release_id == id && m.inflight.count(id)) {
        e.value = m.inflight[id];
        e.changed = e.committed = true;
        m.inflight.erase(id);
        v = e.value;
      }
    }
  }
  const float p = hi > lo ? std::clamp(float((v - lo) / (hi - lo)), 0.f, 1.f) : 0.f;
  char buf[64];
  std::snprintf(buf, sizeof(buf), fmt && *fmt ? fmt : "%.3f", v);
  fx::Element name = fx::text(std::string(label) + " ");
  if (m.has_focus(id))
    name = name | m.tl().focused();
  m.leaf(id, true,
         fx::hbox({name,
                   fx::gauge(p) | fx::size(fx::WIDTH, fx::EQUAL, kGaugeWidth) |
                       fx::reflect(m.boxes[gid]),
                   fx::text(std::string(" ") + buf)}));
  return e;
}

IndexEdit FtxuiBackend::combo(const char *label, int current_index,
                              const std::vector<std::string> &options) {
  Impl &m = *m_;
  const std::string id = m.uid(std::string("co|") + label);
  const int n = static_cast<int>(options.size());
  IndexEdit e;
  const int cur = n == 0 ? -1 : std::clamp(current_index, 0, n - 1);
  int shown = cur;
  if (n > 0 && !m.is_disabled()) {
    if (m.open_combo == id) {
      if (m.combo_pick >= 0 && m.combo_pick < n) {
        e = {true, true, m.combo_pick};
        shown = m.combo_pick;
        m.open_combo.clear();
        m.combo_pick = -1;
      }
    } else if (m.activated(id)) {
      m.open_combo = id;
      m.combo_hi = std::max(0, cur);
    } else if (m.key(id, "Left")) {
      shown = (cur - 1 + n) % n;
      e = {true, true, shown};
    } else if (m.key(id, "Right")) {
      shown = (cur + 1) % n;
      e = {true, true, shown};
    }
  }
  fx::Element value = fx::text("< " + (shown >= 0 ? options[shown] : std::string()) + " >");
  if (m.has_focus(id))
    value = value | m.tl().focused();
  m.leaf(id, true, fx::hbox({fx::text(std::string(label) + ": "), value}));
  if (m.open_combo == id && n > 0) {
    fx::Elements rows;
    for (int i = 0; i < n; ++i) {
      fx::Element row = fx::text(" " + options[static_cast<std::size_t>(i)] + " ");
      if (i == m.combo_hi)
        row = row | m.tl().focused();
      rows.push_back(row | fx::reflect(m.boxes["combo|" + id + "#" + std::to_string(i)]));
    }
    const fx::Box &anchor = m.boxes[id];
    // Hosted: the list belongs to the combo's window and is laid out in that window's cells.
    const std::string win = m.wins.empty() ? std::string() : m.wins.back();
    const auto bh = m.body_h.find(win);
    const int room = m.opt.hosted && bh != m.body_h.end() ? bh->second : m.term_h;
    int y = anchor.y_max + 1;
    if (y + n + 2 > room)
      y = std::max(0, anchor.y_min - n - 2); // no room below: open upward
    fx::Element list =
        place(isolated(fx::vbox(std::move(rows)) | fx::border | fx::clear_under), anchor.x_min, y);
    (m.opt.hosted ? m.win_popups[win] : m.popups).push_back(std::move(list));
    m.walk.combo_popup = id;
    m.walk.combo_n = n;
  }
  return e;
}

// One focusable leaf: the caption, then "(*) a  ( ) b" side by side (row) or stacked under it.
// A click on an option picks it; Left / Right pick the previous / next option and Space / Enter
// the next, wrapping, like a combo's Left / Right.
IndexEdit FtxuiBackend::radio(const char *label, int current_index,
                              const std::vector<std::string> &options, bool row) {
  return radio_colored(label, current_index, options, row, {});
}

IndexEdit FtxuiBackend::radio_colored(const char *label, int current_index,
                                      const std::vector<std::string> &options, bool row,
                                      const std::vector<ItemColor> &colors) {
  Impl &m = *m_;
  const std::string id = m.uid(std::string("ra|") + label);
  const int n = static_cast<int>(options.size());
  const auto opt_box = [&](int i) -> fx::Box & { return m.boxes[id + "#" + std::to_string(i)]; };
  IndexEdit e;
  const int cur = n == 0 ? -1 : std::clamp(current_index, 0, n - 1);
  int shown = cur;
  if (n > 0 && !m.is_disabled()) {
    int pick = -1;
    if (m.pressed(id)) {
      for (int i = 0; i < n; ++i)
        if (inside(opt_box(i), m.ptr_x, m.ptr_y))
          pick = i;
    } else if (m.key(id, "Left")) {
      pick = (cur - 1 + n) % n;
    } else if (m.key(id, "Right") || m.key(id, "Space") || m.key(id, "Return")) {
      pick = (cur + 1) % n;
    }
    if (pick >= 0) {
      e = {true, true, pick};
      shown = pick;
    }
  }
  const bool f = m.has_focus(id);
  fx::Elements opts;
  for (int i = 0; i < n; ++i) {
    fx::Element o = fx::text((i == shown ? "(*) " : "( ) ") + options[static_cast<std::size_t>(i)]);
    if (const std::size_t k = static_cast<std::size_t>(i); k < colors.size() && colors[k].set)
      o = o | fx::color(rgb_color(colors[k].rgb)); // §5.26 the option's own colour
    if (f && i == shown)
      o = o | m.tl().focused();
    o = o | fx::reflect(opt_box(i));
    if (row) {
      opts.push_back(fx::text(i == 0 ? "" : "  "));
      opts.push_back(o);
    } else {
      opts.push_back(fx::hbox({fx::text("  "), o}));
    }
  }
  // As ImGui does, "##..." in the label is an id and not shown: "##entries" has no caption.
  const std::string shown_label = std::string(label).substr(0, std::string(label).find("##"));
  if (shown_label.empty() && n > 0) {
    m.leaf(id, true, row ? fx::hbox(std::move(opts)) : fx::vbox(std::move(opts)));
    return e;
  }
  fx::Element caption = fx::text(shown_label + ":" + (row ? " " : ""));
  if (f && n == 0)
    caption = caption | m.tl().focused();
  m.leaf(id, true,
         row ? fx::hbox({caption, fx::hbox(std::move(opts))})
             : fx::vbox({caption, fx::vbox(std::move(opts))}));
  return e;
}

void FtxuiBackend::focus_next_widget() { m_->focus_next = true; }

void FtxuiBackend::begin_widget_id(const char *id) {
  Impl &m = *m_;
  m.open_ids.emplace_back(id ? id : "", false);
  ++m.unclaimed_ids;
}

void FtxuiBackend::end_widget_id() {
  Impl &m = *m_;
  if (m.open_ids.empty())
    return;
  if (!m.open_ids.back().second) // it drew no item
    --m.unclaimed_ids;
  m.open_ids.pop_back();
}

StringEdit FtxuiBackend::input_text(const char *label, const char *key, const std::string &current,
                                    bool masked) {
  Impl &m = *m_;
  const std::string id = m.uid(std::string("in|") + (key ? key : label));
  StringEdit e;
  e.value = current;
  auto it = m.edits.find(id);
  auto edit = [&]() -> Impl::Edit & {
    if (it == m.edits.end())
      it = m.edits.emplace(id, Impl::Edit{current, current.size()}).first;
    return it->second;
  };
  if (m.blur_commit.erase(id)) {
    if (it != m.edits.end()) { // focus left with an edit pending: commit it
      e.value = it->second.text;
      e.changed = e.value != current;
      e.committed = true;
      m.edits.erase(it);
      it = m.edits.end();
    }
  } else if (m.ev_live && m.has_focus(id) && m.ev.kind != TermEvent::Kind::Mouse) {
    const TermEvent &ev = m.ev;
    bool used = true;
    if (ev.kind == TermEvent::Kind::Text && !ev.ctrl && !ev.alt) {
      edit().insert(one_line(ev.text)); // over the selection, if any
    } else if (edit().key(ev)) {
    } else if (ev.key == "Return") {
      // Enter commits even when nothing changed (a chat box's send), as the ImGui backend does.
      e.value = it != m.edits.end() ? it->second.text : current;
      e.changed = e.value != current;
      e.committed = true;
      e.entered = true; // §5.10 the form's default button presses
      if (it != m.edits.end()) {
        m.edits.erase(it);
        it = m.edits.end();
      }
    } else if (ev.key == "Escape" && it != m.edits.end()) {
      m.edits.erase(it); // revert to the value in state
      it = m.edits.end();
    } else {
      used = false;
    }
    if (used)
      m.use();
  }
  if (it != m.edits.end() && !e.committed) {
    e.value = it->second.text;
    e.changed = e.value != current;
  }
  // "label: [text]", with the cursor drawn as an inverted cell while focused. A password field
  // draws one mark per character in place of the text.
  const auto shown = [masked](const std::string &s) {
    if (!masked)
      return s;
    std::string out;
    // U+2022 as UTF-8 bytes: MSVC encodes a \u literal in the code page unless built with /utf-8.
    for (std::size_t p = 0; p < s.size(); p = utf8_next(s, p))
      out += "\xe2\x80\xa2";
    return out;
  };
  fx::Elements row{fx::text(std::string(label) + ": [")};
  if (m.has_focus(id)) {
    const Impl::Edit *ed = it != m.edits.end() ? &it->second : nullptr;
    const std::string &t = ed ? ed->text : e.value;
    row.push_back(m.edit_row(t, 0, t.size(), ed ? ed->cursor : t.size(), ed, shown));
  } else {
    row.push_back(fx::text(shown(e.value)));
  }
  row.push_back(fx::text("]"));
  m.leaf(id, true, fx::hbox(std::move(row)));
  m.leaf_menu(Impl::Menu::Field, e.value); // §5.28 Cut, Copy, Paste, Select all
  m.walk.items.back().masked = masked;
  return e;
}

namespace {
// LINE word-wrapped to W cells (a word longer than W is cut), at least one row.
std::vector<std::string> wrap_cells(const std::string &line, int w) {
  w = std::max(1, w);
  std::vector<std::string> out;
  std::string cur;
  int cw = 0;
  std::size_t space = std::string::npos; // the last space in cur
  for (std::size_t i = 0; i < line.size();) {
    const std::size_t j = utf8_next(line, i);
    const std::string cp = line.substr(i, j - i);
    const int cpw = std::max(0, fx::string_width(cp));
    if (cw + cpw > w && !cur.empty()) {
      if (space != std::string::npos && space > 0) {
        out.push_back(cur.substr(0, space));
        cur.erase(0, space + 1);
      } else {
        out.push_back(cur);
        cur.clear();
      }
      cw = fx::string_width(cur);
      space = std::string::npos;
    }
    if (cp == " ")
      space = cur.size();
    cur += cp;
    cw += cpw;
    i = j;
  }
  out.push_back(cur);
  return out;
}
} // namespace

MessageEdit FtxuiBackend::message_input(const char *label, const char *key,
                                        const std::string &current,
                                        const MessageInputOptions &opts) {
  Impl &m = *m_;
  const std::string id = m.uid(std::string("msg|") + (key ? key : label));
  MessageEdit e;
  e.value = current;
  auto it = m.edits.find(id);
  auto edit = [&]() -> Impl::Edit & {
    if (it == m.edits.end())
      it = m.edits.emplace(id, Impl::Edit{current, current.size()}).first;
    return it->second;
  };
  const auto fits = [&](const std::string &t, std::size_t add) {
    return opts.max_length <= 0 || t.size() + add <= static_cast<std::size_t>(opts.max_length);
  };
  // Live (the core writes each change): a draft in state this field did not report is the
  // document's own, a completion, which it takes, the cursor at its end.
  if (opts.live && it != m.edits.end() && current != it->second.reported &&
      current != it->second.text) {
    it->second.text = current;
    it->second.cursor = current.size();
  }
  if (m.blur_commit.erase(id)) {
    if (it != m.edits.end()) { // focus left with a draft: keep it
      e.value = it->second.text;
      e.changed = e.value != current;
      e.committed = true;
      m.edits.erase(it);
      it = m.edits.end();
    }
  } else if (m.ev_live && m.has_focus(id) && m.ev.kind != TermEvent::Kind::Mouse) {
    const TermEvent &ev = m.ev;
    const bool newline = (ev.key == "Return" && (ev.alt || ev.shift)) || (ev.key == "J" && ev.ctrl);
    bool used = true;
    if (ev.kind == TermEvent::Kind::Text && !ev.ctrl && !ev.alt) {
      Impl::Edit &ed = edit();
      const std::string add = opts.multiline ? ev.text : one_line(ev.text);
      if (fits(ed.text, add.size() - std::min(add.size(), ed.hi() - ed.lo())))
        ed.insert(add); // over the selection, if any
    } else if (newline) {
      Impl::Edit &ed = edit();
      if (opts.multiline && fits(ed.text, 1))
        ed.insert("\n");
    } else if (ev.key == "Return") {
      // Sent, unless there is nothing but blanks. The field stays focused for the next one.
      const std::string t = it != m.edits.end() ? it->second.text : current;
      if (t.find_first_not_of(" \t\r\n") != std::string::npos) {
        e.value = t;
        e.submitted = true;
        e.changed = true;
      }
      if (it != m.edits.end()) {
        m.edits.erase(it);
        it = m.edits.end();
      }
      if (e.submitted)
        it = m.edits.emplace(id, Impl::Edit{std::string(), 0}).first;
    } else if (edit().key(ev)) {
    } else if (ev.key == "Escape" && it != m.edits.end()) {
      m.edits.erase(it); // back to the draft in state
      it = m.edits.end();
    } else {
      used = false;
    }
    if (used)
      m.use();
  }
  if (it != m.edits.end() && !e.submitted && !e.committed) {
    e.value = it->second.text;
    e.changed = e.value != current;
  }
  if (it != m.edits.end())
    it->second.reported = e.submitted ? std::string() : e.value;
  // "label: [text]", a line per line of the text, the cursor an inverted cell while focused; the
  // hint, dimmed, while it is empty and not focused.
  const bool focused = m.has_focus(id);
  const Impl::Edit *ed = it != m.edits.end() ? &it->second : nullptr;
  const std::string &t = ed ? ed->text : (e.submitted ? "" : e.value);
  const std::size_t cursor = ed ? ed->cursor : t.size();
  fx::Elements lines;
  std::size_t start = 0;
  for (;;) {
    const std::size_t nl = t.find('\n', start);
    const std::size_t stop = nl == std::string::npos ? t.size() : nl;
    const fx::Element row = focused ? m.edit_row(t, start, stop, cursor, ed, nullptr)
                                    : fx::text(t.substr(start, stop - start));
    lines.push_back(row);
    if (nl == std::string::npos)
      break;
    start = nl + 1;
  }
  if (t.empty() && !focused && !opts.hint.empty())
    lines.back() = fx::text(opts.hint) | m.tl().dim();
  const std::string caption = std::string(label) + ": [";
  fx::Elements right(lines.size(), fx::text(" "));
  right.back() = fx::text("]");
  fx::Elements rows;
  for (std::size_t i = 0; i < lines.size(); ++i)
    rows.push_back(fx::hbox({fx::text(i == 0 ? caption : std::string(caption.size(), ' ')),
                             lines[i] | fx::flex, right[i]}));
  m.leaf(id, true, fx::vbox(std::move(rows)));
  m.leaf_menu(Impl::Menu::Field, e.submitted ? std::string() : e.value); // §5.28
  return e;
}

TextViewEvent FtxuiBackend::text_view(const char *label, const char *key, const std::string &text,
                                      const TextViewOptions &opts) {
  Impl &m = *m_;
  const std::string id = m.uid(std::string("tv|") + (key ? key : label));
  Impl::TextView &v = m.text_views[id];
  TextViewEvent ev;
  const int rows = opts.height > 0.0f ? std::max(2, m.px_to_rows(opts.height)) : 8;
  // The width it was laid out at last walk, less the gutter; before that, the screen's.
  int width = m.term_w > 4 ? m.term_w - 4 : 76;
  if (const auto b = m.boxes.find(id); b != m.boxes.end() && b->second.x_max > b->second.x_min)
    width = b->second.x_max - b->second.x_min; // the box is inclusive; one column is the gutter
  const auto wrap = [&](const std::string &all, std::vector<std::string> &out) {
    out.clear();
    v.row_line.clear();
    std::size_t lines = 0;
    for (std::size_t i = 0; i <= all.size();) {
      const std::size_t j = std::min(all.find('\n', i), all.size());
      if (j == all.size() && i == j && lines > 0)
        break; // the text's last newline ends the last line
      const std::string line = all.substr(i, j - i);
      if (opts.wrap) {
        for (std::string &r : wrap_cells(line, width))
          out.push_back(std::move(r));
      } else {
        out.push_back(line);
      }
      v.row_line.resize(out.size(), {i, j});
      ++lines;
      i = j + 1;
    }
    return lines;
  };
  if (text != v.text) {
    const bool grew = !v.text.empty() && text.size() > v.text.size();
    const bool prepended =
        grew && text.compare(text.size() - v.text.size(), v.text.size(), v.text) == 0;
    const bool appended = grew && !prepended && text.compare(0, v.text.size(), v.text) == 0;
    const int before = static_cast<int>(v.rows.size());
    v.text = text;
    v.width = width;
    v.lines = wrap(v.text, v.rows);
    v.reported = false;
    if (prepended)
      v.top += static_cast<int>(v.rows.size()) - before; // what was in view stays in view
    else if (!appended)
      v.fresh = true;
    else if (opts.follow && v.at_bottom)
      v.top = static_cast<int>(v.rows.size());
  } else if (width != v.width) {
    v.width = width;
    v.lines = wrap(v.text, v.rows);
    if (v.at_bottom)
      v.top = static_cast<int>(v.rows.size());
  }
  const int n = static_cast<int>(v.rows.size());
  if (v.fresh)
    v.top = n;
  bool up = false; // the user moved up this walk
  int step = 0;
  if (m.ev_live && m.has_focus(id) && m.ev.kind == TermEvent::Kind::Key) {
    const std::string &k = m.ev.key;
    if (k == "Up")
      step = -1;
    else if (k == "Down")
      step = 1;
    else if (k == "PageUp")
      step = -(rows - 1);
    else if (k == "PageDown")
      step = rows - 1;
    else if (k == "Home")
      step = -n;
    else if (k == "End")
      step = n;
    if (step != 0)
      m.use();
  }
  if (m.wheel_id == id) {
    step += 3 * m.wheel_dir;
    m.wheel_id.clear();
    m.wheel_taken = true;
  }
  up = step < 0;
  const int was = std::clamp(v.top, 0, std::max(0, n - rows));
  v.top = std::clamp(v.top + step, 0, std::max(0, n - rows));
  v.at_bottom = v.top >= n - rows;
  if (n <= rows) {
    if (!v.reported && !v.text.empty()) { // all of it fits: there is room above for more
      ev.at_top = true;
      v.reported = true;
    }
  } else if (up && v.top == 0 && !v.fresh) {
    ev.at_top = was > 0 || step < 0; // reached the top, or pushed against it again
  }
  v.fresh = false;
  // `rows` rows of text and a gutter showing which way there is more.
  const bool uni = unicode_glyphs();
  fx::Elements shown;
  for (int r = 0; r < rows; ++r) {
    const int i = v.top + r;
    const std::string gutter = r == 0 && v.top > 0                 ? (uni ? "\xe2\x96\xb2" : "^")
                               : r == rows - 1 && v.top + rows < n ? (uni ? "\xe2\x96\xbc" : "v")
                                                                   : " ";
    shown.push_back(
        fx::hbox({fx::text(i < n ? v.rows[static_cast<std::size_t>(i)] : std::string()) | fx::flex,
                  fx::text(gutter) | m.tl().dim()}));
  }
  fx::Element body = fx::vbox(std::move(shown)) | fx::flex;
  v.label_rows = 0;
  if (label && *label && std::string(label).rfind("##", 0) != 0) {
    body = fx::vbox(
        {fx::text(label) | (m.has_focus(id) ? m.tl().focused() : fx::Decorator(fx::nothing)),
         body});
    v.label_rows = 1;
  }
  m.leaf(id, true, body);
  m.leaf_menu(Impl::Menu::View, text); // §5.28 Copy line, Copy all
  return ev;
}

ColorEdit FtxuiBackend::color(const char *label, const float rgb[3]) {
  Impl &m = *m_;
  const std::string id = m.uid(std::string("cl|") + label);
  ColorEdit e;
  e.drawn = true;
  for (int i = 0; i < 3; ++i)
    e.rgb[i] = rgb[i];
  // Space / Enter picks the channel, Left / Right moves it (Ctrl for a fine step).
  int &chan = m.color_chan[id];
  if (m.key(id, "Space") || m.key(id, "Return"))
    chan = (chan + 1) % 3;
  const float step = m.ev.ctrl ? 1.0f / 255.0f : 1.0f / 32.0f;
  if (m.key(id, "Left") || m.key(id, "Right")) {
    const float v = std::clamp(e.rgb[chan] + (m.ev.key == "Left" ? -step : step), 0.0f, 1.0f);
    if (v != e.rgb[chan]) {
      e.rgb[chan] = v;
      e.changed = e.committed = true;
    }
  }
  const bool f = m.has_focus(id);
  fx::Elements row{fx::text(std::string(label) + ": "),
                   fx::text("████") | fx::color(rgb_color(e.rgb)), fx::text(" ")};
  static const char kChan[3] = {'R', 'G', 'B'};
  for (int i = 0; i < 3; ++i) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%c %.2f", kChan[i], e.rgb[i]);
    fx::Element c = fx::text(buf);
    if (f && i == chan)
      c = c | m.tl().focused();
    row.push_back(c);
    row.push_back(fx::text(" "));
  }
  m.leaf(id, true, fx::hbox(std::move(row)));
  return e;
}

// ---- canvas (CV3)
// ------------------------------------------------------------------------------------

// The canvas as a picture of its box's cells, rasterized by the core's coverage rasterizer when
// what it shows changed: half-blocks, or Kitty / Sixel / iTerm2 pixels; its texts as cells over
// it. The box's px: a column cell_px_w, a row canvas_row_px. A mono terminal, or `terminal: text`,
// keeps the text form.
CanvasEvent FtxuiBackend::canvas(const char *label, const CanvasSpec &spec) {
  Impl &m = *m_;
  if (spec.terminal == CanvasTerminal::Text || image_mode() == ImageMode::Mono)
    return Backend::canvas(label, spec);
  // Its id (its press, its box from the last layout, its picture): spec.id where its label is
  // computed (a chart's or a plot's title), so a title that changes keeps them.
  const std::string id =
      m.uid("cv|" + (spec.id.empty() ? std::string(label ? label : "") : spec.id));
  const float cpw = static_cast<float>(m.opt.cell_px_w), rpx = m.canvas_row_px();
  int cols = std::max(1, static_cast<int>(std::lround(spec.w / cpw)));
  int rows = std::max(1, static_cast<int>(std::lround(spec.h / rpx)));
  int ask = cols; // the width it asks the layout for (canvas_fill)
  // fill: takes a share of the room down and the width across; a fixed widget's line_width the
  // width only (CV8a).
  const bool across = (spec.fill > 0.0 || spec.line_width) &&
                      m.canvas_fill(id, spec.line_width ? 0.0 : spec.fill, cols, rows, ask);
  // No terminal is wider or taller: a larger box keeps its view, drawn smaller. Sixel's picture is
  // sent at the cells' own px, so its cells stay within the rasterizer's side. A solid canvas is
  // drawn as cells (each of its cells one colour, there is nothing for pixels to show).
  const ImageMode md = spec.solid_cells && Impl::pixel_mode(m.mode()) ? ImageMode::Color : m.mode();
  const int max_cells = spec.solid_cells ? kCanvasMaxSolidCells : kCanvasMaxCells;
  int max_cols = max_cells, max_rows = max_cells;
  if (md == ImageMode::Sixel) {
    max_cols = std::min(max_cols, std::max(1, canvas_raster_side / m.cell_w()));
    max_rows = std::min(max_rows, std::max(1, canvas_raster_side / m.cell_h()));
  }
  cols = std::min(cols, max_cols);
  rows = std::min(rows, max_rows);
  // The width it asks the layout for: while fill: sets its width from the room the layout gave
  // it, size:'s cut at the view's edge, so that room is never last frame's width fed back.
  const int min_cols = across ? std::min(ask, max_cols) : cols;
  const float box_w = static_cast<float>(cols) * cpw, box_h = static_cast<float>(rows) * rpx;
  // A fixed widget's keyboard (CV8b): with the focus, one key a walk, Tab or a press giving it.
  std::string key;
  bool focused = false;
  if (spec.focusable) {
    for (const char *k : {"Left", "Right", "Up", "Down", "Return", "Space"})
      if (m.key(id, k)) {
        key = k;
        break;
      }
    focused = m.has_focus(id);
  }
  // CV8c: a fixed widget's Delete or Backspace with the pointer over its cells (tf_editor removes
  // the node it selected), unless a text field has the keyboard, or the focus is not in its window:
  // a key typed for the application in front is that application's. Its leaf may be wider than its
  // cells (its container's width): a key there is not the canvas's, as a press there is not.
  const auto over_cells = [&] {
    const fx::Box &shown = m.boxes["cvp|" + id], &origin = m.boxes["cvo|" + id];
    const int cx = m.ptr_x - origin.x_min, cy = m.ptr_y - origin.y_min;
    return cx >= 0 && cy >= 0 && cx < cols && cy < rows && inside(shown, m.ptr_x, m.ptr_y);
  };
  if (spec.hover_keys && key.empty() && m.ev_live && m.ev.kind == TermEvent::Kind::Key &&
      m.hovered == id && !m.is_disabled() && (m.ev.key == "Delete" || m.ev.key == "Backspace") &&
      m.focus_win == (m.wins.empty() ? std::string() : m.wins.back()) && over_cells()) {
    bool field = false;
    for (const Impl::Item &it : m.shown.items)
      field = field || (it.id == m.focused && it.ctx == Impl::Menu::Field);
    if (!field) {
      key = m.ev.key;
      m.ev_live = false;
      m.consumed = true;
    }
  }

  // A fixed widget's prims (CV8a), for this box and the pointer over its cells now (as the event
  // below reports it, but for a text cell's snap): drawn from a copy of the spec that holds them.
  CanvasSpec fixed;
  const CanvasSpec *use = &spec;
  if (spec.prims_for) {
    CanvasEvent now;
    now.box_w = box_w;
    now.box_h = box_h;
    now.key = key;
    now.focused = focused;
    if (!m.is_disabled()) {
      const fx::Box &shown = m.boxes["cvp|" + id], &origin = m.boxes["cvo|" + id];
      const int cx = m.ptr_x - origin.x_min, cy = m.ptr_y - origin.y_min;
      now.x = (static_cast<float>(cx) + 0.5f) * cpw;
      now.y = (static_cast<float>(cy) + 0.5f) * rpx;
      const bool on = m.hovered == id || m.press_id == id || m.active == id || m.menu_asked_on(id);
      now.hovered =
          on && cx >= 0 && cy >= 0 && cx < cols && cy < rows && inside(shown, m.ptr_x, m.ptr_y);
    }
    fixed.w = spec.w;
    fixed.h = spec.h;
    fixed.view = spec.view;
    fixed.fit = spec.fit;
    fixed.y_up = spec.y_up;
    fixed.pictures = spec.pictures;
    fixed.has_background = spec.has_background;
    fixed.background = spec.background;
    fixed.solid_cells = spec.solid_cells;
    fixed.prims = spec.prims_for(now, fixed.revision);
    use = &fixed;
  }

  // What it shows (canvas units to the box's px, and on to the raster's): drawn again only when
  // that changed, and only in a walk that is drawn.
  CanvasAffine to_box, to_raster;
  Impl::CanvasSig sig = m.canvas_sig(*use, cols, rows, md, to_box, to_raster);
  Impl::CanvasPic &cv = m.canvases[id];
  cv.used = m.walks;
  CanvasEvent ev;
  if (!cv.draw || (!(cv.sig == sig) && !m.feeding))
    ev.warning = m.make_canvas(cv, std::move(sig), *use, to_box, to_raster);
  ev.box_w = box_w;
  ev.box_h = box_h;
  ev.key = key;
  ev.focused = focused;

  // The pointer, in the box's px from its top left (a cell's middle, or on a text's cell the middle
  // of the line drawn there, which may be shorter than a row): over its cells, a press on them (a
  // click, and the start of a drag), the drag while the button stays down (even out of the box),
  // the release. A context menu opened on it counts as over it, where it opened. The leaf's box
  // takes its label and the width its container gives it: a press there is not on the canvas.
  const fx::Box &shown = m.boxes["cvp|" + id];  // what shows (a scrolled window cuts it)
  const fx::Box &origin = m.boxes["cvo|" + id]; // where it is laid out
  if (!m.is_disabled()) {
    const int cx = m.ptr_x - origin.x_min, cy = m.ptr_y - origin.y_min;
    const bool in_cells = cx >= 0 && cy >= 0 && cx < cv.draw->cols && cy < cv.draw->rows &&
                          inside(shown, m.ptr_x, m.ptr_y);
    ev.x = (static_cast<float>(cx) + 0.5f) * cpw;
    ev.y = (static_cast<float>(cy) + 0.5f) * rpx;
    if (in_cells) {
      const std::vector<int> &at = cv.draw->text_at;
      const std::size_t i = static_cast<std::size_t>(cy) * cv.draw->cols + cx;
      if (i < at.size() && at[i] >= 0) {
        const CanvasDraw::Text &t = cv.draw->texts[static_cast<std::size_t>(at[i])];
        ev.x = t.hit_x;
        ev.y = t.hit_y;
      }
    }
    const bool on = m.hovered == id || m.press_id == id || m.active == id || m.menu_asked_on(id);
    ev.hovered = on && in_cells;
    if (m.press_id == id) { // a gesture: a press on its cells, until the release
      cv.gesture = in_cells;
      ev.clicked = cv.gesture;
      ev.drag_started = cv.gesture;
      // CV8c: the second press on the same cell within half a second is a double-click.
      if (cv.gesture) {
        const std::string cell = id + "@" + std::to_string(cx) + "," + std::to_string(cy);
        ev.clicks = m.double_press(cell) ? 2 : 1;
      }
    }
    // The wheel turned over a box that takes it: its own, and its window does not scroll.
    if (spec.takes_wheel && m.wheel_id == id && in_cells) {
      ev.wheel = static_cast<float>(-m.wheel_dir);
      ev.hovered = true; // the pointer is where the wheel turned, whatever the last move lit
      m.wheel_id.clear();
      m.wheel_taken = true;
    }
    if ((m.active == id || m.press_id == id || m.release_id == id) && cv.gesture) {
      ev.button = 1;
      ev.dx = static_cast<float>(m.ptr_x - m.press_x) * cpw;
      ev.dy = static_cast<float>(m.ptr_y - m.press_y) * rpx;
      ev.dragging = m.moved && m.active == id;
      ev.drag_ended = m.release_id == id;
      ev.held = cv.gesture && m.active == id;
    }
  }

  // The picture as made (an event's walk may keep an older one): small Kitty tiles, so a sprite
  // that moved sends only the tiles it touched.
  std::shared_ptr<PixelGfx> g;
  if (Impl::pixel_mode(cv.sig.mode))
    g = m.pixel_image(id, cv.pic, cv.pic.px, cv.sig.cols, cv.sig.rows, cv.sig.mode, false, 16);
  fx::Element pic = std::make_shared<CanvasNode>(cv.draw, std::move(g), min_cols) |
                    fx::reflect(m.boxes["cvp|" + id]) | layout_box(m.boxes["cvo|" + id]);
  if (label && *label)
    pic = fx::vbox({fx::text(label), std::move(pic)});
  m.leaf(id, spec.focusable, std::move(pic));
  return ev;
}

// A text's width in a terminal: its cells (rich_cells), cell_px_w px each, whatever its size; a
// line is a canvas row.
std::array<float, 2> FtxuiBackend::measure_text(const std::string &text, float) const {
  return {rich_cells(text, 0u) * static_cast<float>(m_->opt.cell_px_w), m_->canvas_row_px()};
}

// So that a line at the default line height (1.2) is one row.
float FtxuiBackend::canvas_text_size() const { return m_->canvas_row_px() / 1.2f; }

void FtxuiBackend::text_rgb(float rgb[3]) const {
  if (const auto c = m_->tl().canvas_role(UiRole::text)) {
    rgb[0] = c->r / 255.0f, rgb[1] = c->g / 255.0f, rgb[2] = c->b / 255.0f;
    return;
  }
  rgb[0] = rgb[1] = rgb[2] = 254.0f / 255.0f; // kCanvasDefaultText: the terminal's own colour
}

bool FtxuiBackend::ui_rgba(UiRole role, float rgba[4]) const {
  const auto grey = [&](float v) {
    rgba[0] = rgba[1] = rgba[2] = v;
    rgba[3] = 1.0f;
    return true;
  };
  switch (role) {
  case UiRole::background:
  case UiRole::surface:
  case UiRole::raised:
  case UiRole::control:
    return false; // what the canvas is in shows: a window's body, the terminal's own background
  default:
    break;
  }
  const TermLook &tl = m_->tl();
  if (const auto c = tl.canvas_role(role)) {
    rgba[0] = c->r / 255.0f, rgba[1] = c->g / 255.0f, rgba[2] = c->b / 255.0f, rgba[3] = 1.0f;
    return true;
  }
  switch (role) {
  case UiRole::text:
    return grey(254.0f / 255.0f);
  case UiRole::muted: // under `theme` a theme's 16 may leave it to the terminal: its own colour
    return grey(tl.theme ? 254.0f / 255.0f : 0.6f);
  case UiRole::border:
    return grey(0.5f);
  default:
    return Backend::ui_rgba(role, rgba);
  }
}

std::uint64_t FtxuiBackend::canvas_rasters() const { return m_->canvas_rasters; }

// ---- images
// --------------------------------------------------------------------------------------

void FtxuiBackend::set_image(const std::string &name, const cvc::image &img) {
  Impl::Picture &p = m_->images[name];
  p.alpha = cvc::image();
  if (!img.empty() && (img.format() == cvc::image::pixel_format::RGBA ||
                       img.format() == cvc::image::pixel_format::GRAY_ALPHA)) {
    // Keep the alpha (half-blocks leave transparent halves to the terminal's background), and
    // composite the colour over black for the pixel modes, which draw RGB.
    const cvc::image rgba =
        img.converted(cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
    const int n = rgba.width() * rgba.height();
    const unsigned char *s = rgba.data();
    cvc::image rgb(rgba.width(), rgba.height(), cvc::image::pixel_format::RGB,
                   cvc::image::data_type::u8);
    cvc::image alpha(rgba.width(), rgba.height(), cvc::image::pixel_format::GRAY,
                     cvc::image::data_type::u8);
    unsigned char *d = rgb.data(), *a = alpha.data();
    bool opaque = true;
    for (int i = 0; i < n; ++i) {
      const unsigned k = s[i * 4 + 3];
      opaque = opaque && k == 255;
      a[i] = static_cast<unsigned char>(k);
      for (int c = 0; c < 3; ++c)
        d[i * 3 + c] = static_cast<unsigned char>((s[i * 4 + c] * k + 127) / 255);
    }
    p.rgb = rgb;
    if (!opaque)
      p.alpha = alpha;
  } else {
    p.rgb = img.empty() ? cvc::image()
                        : img.converted(cvc::image::pixel_format::RGB, cvc::image::data_type::u8);
  }
  p.scaled = cvc::image();
  p.scaled_alpha = cvc::image();
  p.straight.clear(); // CV3 made again when a canvas draws it
  p.gen = ++m_->image_gen;
  if (name == m_->background)
    m_->background_scaled = cvc::image(); // a new frame for the backdrop: resample it next draw
}

void FtxuiBackend::clear_image(const std::string &name) { m_->images.erase(name); }

// ---- the look (docs/roadmap/ARIADNE_THEMES.md 5.3, 5.4) ----------------------------------------

void FtxuiBackend::apply_ui_look(const UiLook &look) {
  m_->ui_look = look;
  m_->term_look_stale = true;
  ++m_->ui_look_serial;
#ifdef __EMSCRIPTEN__
  ari_page_look(ui_page_look_json(look).c_str());
#endif
}

UiLookSupport FtxuiBackend::ui_look_support() const {
  UiLookSupport s;
  s.metrics = UiLookSupport::Metrics::frames;
  switch (term_depth()) {
  case TermDepth::truecolor:
    s.colors = UiLookSupport::Colors::all;
    break;
  case TermDepth::c256:
    s.colors = UiLookSupport::Colors::c256;
    break;
  case TermDepth::c16:
    s.colors = UiLookSupport::Colors::ansi;
    break;
  case TermDepth::mono:
    break;
  }
  s.system_mode = s.colors != UiLookSupport::Colors::none;
  return s;
}

void FtxuiBackend::draw_main_window(const MainWindowDraw &mw) {
  Impl &s = *m_;
  s.main_bg.clear();
  const ImageMode md = s.mode();
  // The scene is the host's (a terminal draws none; arigl --terminal sets its own background), and
  // a terminal without colour draws no picture behind the windows (§5.12): --graphics mono, or
  // auto on a terminal FTXUI draws in one colour (NO_COLOR), as a window's background and a
  // canvas's picture ask it (image_mode), not s.mode(), which says auto there.
  if (mw.look.show == MainWindowShow::Scene || image_mode() == ImageMode::Mono)
    return;
  // ARIADNE_CANVAS.md 5.1 a canvas: rasterized as a window's canvas is (make_canvas), across the
  // screen's cells, with the colour under it and under its own background, so every cell is drawn;
  // its texts are cells over it. Again only when what it shows changed, and never in a walk only
  // an event drives (that one's tree is not drawn).
  if (mw.look.show == MainWindowShow::Canvas && mw.canvas) {
    const CanvasSpec &spec = *mw.canvas;
    int cc = 0, cr = 0;
    s.main_canvas_cells(cc, cr);
    CanvasAffine to_box, to_raster;
    Impl::CanvasSig sig = s.canvas_sig(spec, cc, cr, md, to_box, to_raster);
    sig.has_floor = true;
    std::copy(mw.look.color.begin(), mw.look.color.end(), sig.floor);
    Impl::CanvasPic &cv = s.canvases[kMainCanvas];
    cv.used = s.walks;
    if (!cv.draw || (!(cv.sig == sig) && !s.feeding)) {
      std::string warning = s.make_canvas(cv, std::move(sig), spec, to_box, to_raster);
      if (mw.canvas_warning)
        *mw.canvas_warning = std::move(warning);
    }
    s.main_canvas = kMainCanvas;
    return;
  }
  const int cols = std::max(1, s.term_w), rows = std::max(1, s.term_h);
  int w = 0, h = 0;
  s.raster_size(cols, rows, md, w, h);
  const Impl::Picture *pic = nullptr;
  if ((mw.look.show == MainWindowShow::Image || mw.look.show == MainWindowShow::Video) &&
      !mw.image.empty())
    if (const auto it = s.images.find(mw.image); it != s.images.end() && !it->second.rgb.empty())
      pic = &it->second;
  // Composed again only when what it shows, the picture or the raster changed.
  std::string key = std::to_string(w) + "x" + std::to_string(h) + "|" + mw.image + "#" +
                    std::to_string(pic ? pic->gen : 0);
  for (const auto &[leaf, text] : main_window_leaves(mw.look))
    key += "|" + text;
  if (key != s.main_key) {
    s.main_key = key;
    // A picture pixel per terminal pixel: the raster's pixels are cells' worth of them scaled.
    const float sx = static_cast<float>(w) / static_cast<float>(cols * std::max(1, s.cell_w()));
    const float sy = static_cast<float>(h) / static_cast<float>(rows * std::max(1, s.cell_h()));
    const cvc::image composed = compose_main_window(
        mw.look, pic ? pic->rgb : cvc::image(), pic ? pic->alpha : cvc::image(),
        pic ? pic->rgb.width() * sx : 0.0f, pic ? pic->rgb.height() * sy : 0.0f, w, h);
    set_image(kMainWindowImage, composed);
  }
  s.main_bg = kMainWindowImage;
}

std::array<float, 4> FtxuiBackend::main_window_area() const {
  const Impl &s = *m_;
  // Without colour, as draw_main_window asks it; on auto, as the last drawn walk saw the terminal
  // (drawn_mono, set as a walk begins, so a walk's own call reads its palette), since a headless
  // draw sets FTXUI's palette for its walk alone.
  const bool mono = s.drawn_mono >= 0 && s.mode() == ImageMode::Auto
                        ? s.drawn_mono == 1
                        : image_mode() == ImageMode::Mono;
  if (mono)
    return {0.0f, 0.0f, 1.0f, 1.0f}; // nothing drawn, nothing to point at
  int cols = 0, rows = 0;
  s.main_canvas_cells(cols, rows);
  const float rpx = s.canvas_row_px();
  // The pointer: cell_px_w x cell_px_h a cell (input_events); a canvas row is rpx px.
  return {static_cast<float>(cols * s.opt.cell_px_w), static_cast<float>(rows) * rpx, 1.0f,
          static_cast<float>(s.opt.cell_px_h) / rpx};
}
void FtxuiBackend::draw_frame_rate(const std::string &text) { m_->frame_rate = text; }

void FtxuiBackend::set_background(const std::string &image_name) {
  m_->background = image_name;
  m_->background_scaled = cvc::image();
  m_->background_px = Impl::PixCache{};
}

int FtxuiBackend::screen_width() const { return m_->term_w; }
int FtxuiBackend::screen_height() const { return m_->term_h; }

void FtxuiBackend::set_terminal_graphics(const TermGraphics &g) {
  m_->term_gfx = g;
  m_->term_gfx_set = true;
}

TermGraphics FtxuiBackend::terminal_graphics() const { return m_->term_gfx; }

FtxuiBackend::Options::ImageColor FtxuiBackend::image_mode() const {
  const ImageMode md = m_->mode();
  if (md != ImageMode::Auto)
    return md;
  const bool mono = m_->feeding && m_->drawn_mono >= 0
                        ? m_->drawn_mono == 1
                        : fx::Terminal::ColorSupport() == fx::Terminal::Color::Palette1;
  return mono ? ImageMode::Mono : ImageMode::Color;
}

int FtxuiBackend::cell_pixel_width() const { return m_->cell_w(); }
int FtxuiBackend::cell_pixel_height() const { return m_->cell_h(); }

void FtxuiBackend::image_raster(int cols, int rows, int &w, int &h) const {
  m_->raster_size(cols, rows, m_->mode(), w, h);
}

std::string FtxuiBackend::take_graphics() { return m_->emit_graphics(); }
std::string FtxuiBackend::release_graphics() { return m_->release_graphics(); }

namespace {

// The box of whole cells a picture is drawn in, at most `cols` wide: `aspect` is the picture's
// height over its width, `cell` a cell's width over its height. Rows round to whole cells, up to
// half a row off, which is a fifth of the height of a picture three rows tall (an avatar). So of
// the boxes from `cols` down to three quarters of it, the widest whose shape is within 2% of the
// picture's, else the nearest.
void picture_cells(double aspect, double cell, int cols, int &c, int &r) {
  const auto rows_at = [&](int n) {
    return std::max(1, static_cast<int>(std::lround(n * aspect * cell)));
  };
  const auto off = [&](int n, int m) { return std::abs(std::log(m / (n * aspect * cell))); };
  c = std::max(1, cols);
  r = rows_at(c);
  double best = off(c, r);
  const int narrowest = std::max(1, c - c / 4);
  for (int n = c - 1; n >= narrowest && best > 0.02; --n) {
    const int m = rows_at(n);
    const double e = off(n, m);
    if (e < best) {
      best = e;
      c = n;
      r = m;
    }
  }
}

} // namespace

// §10.2 the tooltip's block. With no options: its text wrapped to the columns less a cell of margin
// each side, inverse (`terminal: theme`: TermLook::tip), on at most `max_rows` rows, the last
// ending in an ellipsis when it needs more (as since the wrap). With options, sizes are cells at
// the nominal cell (Options::cell_px_w x cell_px_h): width: and height: that many, max_width: and
// max_height: no more, a percent of the screen's; never more than `cols` x `max_rows`. Padding is
// whole cells (the theme's: a cell each side, none above and below, as with no options); border: a
// colour draws a frame in it. color: and background: replace the inverse video, or under `terminal:
// theme` the theme's own two. The picture is half blocks above the text, on at most half the rows
// (all of them with no text), no larger than its own pixels at its scale.
fx::Element FtxuiBackend::Impl::tooltip_block(int cols, int screen_rows, int max_rows, int &h) {
  cols = std::max(1, cols);
  max_rows = std::max(1, max_rows);
  const std::string ellipsis = self && self->unicode_glyphs() ? "\xE2\x80\xA6" : "...";
  if (!tooltip_has_opts) {
    const std::vector<std::string> rows =
        FtxuiBackend::tooltip_rows(tooltip, std::max(1, cols - 2), max_rows, ellipsis);
    fx::Elements lines;
    for (const std::string &r : rows)
      lines.push_back(fx::text(" " + r + " "));
    h = static_cast<int>(rows.size());
    return fx::vbox(std::move(lines)) | tl().tip();
  }
  const TooltipOptions &o = tooltip_opts;
  const float cw = static_cast<float>(std::max(1, opt.cell_px_w));
  const float ch = static_cast<float>(std::max(1, opt.cell_px_h));
  const auto cells = [](float px, float cell) {
    return std::max(1, static_cast<int>(std::lround(px / cell)));
  };
  const float screen_w = cols * cw, screen_h = std::max(1, screen_rows) * ch;
  int most_w = cols, most_h = max_rows;
  if (o.max_width.set())
    most_w = std::min(most_w, cells(o.max_width.px(screen_w), cw));
  if (o.max_height.set())
    most_h = std::min(most_h, cells(o.max_height.px(screen_h), ch));
  const int fixed_w = o.width.set() ? std::min(most_w, cells(o.width.px(screen_w), cw)) : 0;
  const int fixed_h = o.height.set() ? std::min(most_h, cells(o.height.px(screen_h), ch)) : 0;
  const int frame = o.border.set && !o.no_border ? 1 : 0;
  const int pad_x = o.pad_x >= 0.0f ? static_cast<int>(std::lround(o.pad_x / cw)) : 1;
  const int pad_y = o.pad_y >= 0.0f ? static_cast<int>(std::lround(o.pad_y / ch)) : 0;
  const int inner_w = std::max(1, (fixed_w ? fixed_w : most_w) - 2 * (frame + pad_x));
  const int inner_h = std::max(1, (fixed_h ? fixed_h : most_h) - 2 * (frame + pad_y));

  // The picture: as wide as its own pixels allow (at its scale, in nominal cells) and the room,
  // its shape kept on the terminal's cell, then no taller than its share of the rows.
  fx::Element picture;
  int pic_rows = 0;
  const auto it = o.image.empty() ? images.end() : images.find(o.image);
  if (it != images.end() && !it->second.rgb.empty()) {
    const Picture &p = it->second;
    const double scale = o.image_scale > 0.0 ? o.image_scale : 1.0;
    const int own_cols = std::max(1, static_cast<int>(p.rgb.width() / scale / cw));
    const int own_rows = std::max(1, static_cast<int>(p.rgb.height() / scale / ch));
    const int room_rows = tooltip.empty() ? inner_h : inner_h / 2;
    if (room_rows >= 1) {
      const double aspect = double(p.rgb.height()) / double(p.rgb.width());
      const double cell = double(cell_w()) / double(cell_h());
      int c = 1, r = 1;
      picture_cells(aspect, cell, std::min(inner_w, own_cols), c, r);
      const int most_rows = std::min(room_rows, own_rows);
      if (r > most_rows) // narrower, so its shape fits the rows it may take
        picture_cells(aspect, cell,
                      std::max(1, static_cast<int>(most_rows / std::max(1e-6, aspect * cell))), c,
                      r);
      r = std::min(r, most_rows);
      const double box_w = double(c) * cell_w(), box_h = double(r) * cell_h();
      const cvc::image px =
          cut_to_shape(p.rgb, box_w, box_h).resized(c, 2 * r, cvc::image::resize_filter::box);
      const cvc::image al = p.alpha.empty()
                                ? cvc::image()
                                : cut_to_shape(p.alpha, box_w, box_h)
                                      .resized(c, 2 * r, cvc::image::resize_filter::box);
      picture = std::make_shared<HalfBlockImage>(px, c, r, opt.image_color, al);
      pic_rows = r;
    }
  }

  const std::vector<std::string> rows =
      tooltip.empty()
          ? std::vector<std::string>()
          : FtxuiBackend::tooltip_rows(tooltip, inner_w, std::max(1, inner_h - pic_rows), ellipsis);
  fx::Elements content;
  if (picture)
    content.push_back(picture);
  for (const std::string &r : rows)
    content.push_back(fx::text(r));
  fx::Element body = fx::vbox(std::move(content));
  if (fixed_w)
    body = body | fx::size(fx::WIDTH, fx::EQUAL, inner_w);
  if (fixed_h)
    body = body | fx::size(fx::HEIGHT, fx::EQUAL, inner_h);
  if (pad_x > 0)
    body = fx::hbox({fx::text(std::string(static_cast<std::size_t>(pad_x), ' ')), body,
                     fx::text(std::string(static_cast<std::size_t>(pad_x), ' '))});
  if (pad_y > 0) {
    fx::Elements stack;
    for (int i = 0; i < pad_y; ++i)
      stack.push_back(fx::text(""));
    stack.push_back(body);
    for (int i = 0; i < pad_y; ++i)
      stack.push_back(fx::text(""));
    body = fx::vbox(std::move(stack));
  }
  if (o.color.set || o.background.set) {
    if (o.color.set)
      body = body | fx::color(rgb_color(o.color.rgb));
    if (o.background.set)
      body = body | fx::bgcolor(rgb_color(o.background.rgb));
    // ARIADNE_THEMES.md 5.4 under `terminal: theme` the side they leave out is the theme's: it
    // goes outside them, since FTXUI draws an element's own colours over those around it.
    if (tl().tip_painted())
      body = body | tl().tip();
  } else {
    body = body | tl().tip();
  }
  if (frame)
    body = body | fx::borderStyled(fx::LIGHT, rgb_color(o.border.rgb));
  body->ComputeRequirement();
  h = std::min(std::max(1, body->requirement().min_y), max_rows);
  return body;
}

bool FtxuiBackend::draw_image(const char *name, float width) {
  Impl &m = *m_;
  const auto it = m.images.find(name ? name : "");
  if (it == m.images.end() || it->second.rgb.empty())
    return false;
  Impl::Picture &p = it->second;
  // `width` px -> at most that many columns, and rows that keep the picture's shape on the
  // terminal's cell: its real size where the terminal or --cell-size gave one (a browser page
  // measures it), else cell_px_w x cell_px_h. A half-block cell shows a 1 x 2 block of the
  // picture's pixels, a pixel-mode cell its share of them; either way the box has the picture's
  // shape, to within whole cells, and the picture is cut to the box (cut_to_shape: a sliver off two
  // sides), never stretched. (On a 7 x 17 cell, 8 x 16 made every picture a fifth too tall.)
  const int most = std::clamp(m.px_to_cols(width), 1, std::max(1, m.term_w - 2));
  const double aspect = double(p.rgb.height()) / double(p.rgb.width());
  int cols = most, rows = 1;
  picture_cells(aspect, m.cell_w() / double(m.cell_h()), most, cols, rows);
  if (m.pixels()) {
    const std::string id = m.uid("img|");
    m.leaf(id, false,
           std::make_shared<PixelImage>(m.pixel_image(id, p, p.px, cols, rows, m.mode(), true)));
    m.last_picture_cols = cols;
    return true;
  }
  if (p.scaled.width() != cols || p.scaled.height() != 2 * rows) {
    const double box_w = double(cols) * m.cell_w(), box_h = double(rows) * m.cell_h();
    p.scaled =
        cut_to_shape(p.rgb, box_w, box_h).resized(cols, 2 * rows, cvc::image::resize_filter::box);
    p.scaled_alpha = p.alpha.empty() ? cvc::image()
                                     : cut_to_shape(p.alpha, box_w, box_h)
                                           .resized(cols, 2 * rows, cvc::image::resize_filter::box);
  }
  m.leaf(m.uid("img|"), false,
         std::make_shared<HalfBlockImage>(p.scaled, cols, rows, m.opt.image_color, p.scaled_alpha));
  m.last_picture_cols = cols;
  return true;
}

double FtxuiBackend::display_scale() const {
  // A pixel-mode picture's cells are cell_w() of the terminal's pixels wide for cell_px_w document
  // px. A half-block cell shows a picture's pixel a column: coarser than a px, so 1.
  const Impl &m = *m_;
  return m.pixels() ? double(m.cell_w()) / double(m.opt.cell_px_w) : 1.0;
}

bool FtxuiBackend::draw_image_fit(const char *name, float box_w, float box_h) {
  // The width whose aspect-following height fits the box: no bars in a terminal, but the same
  // bound on the picture.
  const auto it = m_->images.find(name ? name : "");
  if (it == m_->images.end() || it->second.rgb.empty() || !(box_w > 0.0f) || !(box_h > 0.0f))
    return draw_image(name, box_w);
  const auto &img = it->second.rgb;
  const float fit_w = box_h * static_cast<float>(img.width()) / static_cast<float>(img.height());
  return draw_image(name, std::min(box_w, fit_w));
}

// ---- headless driving
// ----------------------------------------------------------------------------

namespace {

fx::Terminal::Color ftxui_palette(FtxuiBackend::Options::Palette p) {
  using P = FtxuiBackend::Options::Palette;
  switch (p) {
  case P::Rgb24:
    return fx::Terminal::Color::TrueColor;
  case P::Colors256:
    return fx::Terminal::Color::Palette256;
  case P::Colors16:
    return fx::Terminal::Color::Palette16;
  case P::Mono:
    return fx::Terminal::Color::Palette1;
  case P::Auto:
    break;
  }
  return fx::Terminal::ColorSupport();
}

// FTXUI's palette for one headless draw: full colour where `true_color`, else `p` (Auto: as it
// is), the one before restored when it ends. FTXUI picks a colour's nearest when the colour is
// made, so it covers the walk as well as the print.
struct PaletteScope {
  fx::Terminal::Color saved = fx::Terminal::ColorSupport();
  bool set = false;
  PaletteScope(bool true_color, FtxuiBackend::Options::Palette p) {
    if (true_color || p != FtxuiBackend::Options::Palette::Auto) {
      fx::Terminal::SetColorSupport(true_color ? fx::Terminal::Color::TrueColor : ftxui_palette(p));
      set = true;
    }
  }
  ~PaletteScope() {
    if (set)
      fx::Terminal::SetColorSupport(saved);
  }
  PaletteScope(const PaletteScope &) = delete;
  PaletteScope &operator=(const PaletteScope &) = delete;
};

} // namespace

std::string FtxuiBackend::render_to_string(Runtime &rt, int width, int height, bool ansi) {
  Impl &m = *m_;
  m.term_w = std::max(1, width);
  m.term_h = height > 0 ? height : 24; // percent sizes resolve against a nominal 24 rows
  // The placeholders' 24-bit colour names their image, and a terminal with the kitty protocol has
  // true colour, so lay out and print as one would. For the whole walk, not only the print: FTXUI
  // quantizes an RGB colour to the terminal's palette when the colour is made, during layout, and
  // a palette colour names no image. Otherwise the palette Options::palette says.
  const PaletteScope palette(ansi && m.mode() == ImageMode::Kitty, m.opt.palette);
  rt.render(); // walk the tree -> (re)builds m.root through the methods above
  m.gfx_shown = m.gfx_last;
  fx::Screen screen =
      fx::Screen::Create(fx::Dimension::Fixed(m.term_w),
                         height > 0 ? fx::Dimension::Fixed(height) : fx::Dimension::Fit(m.root));
  fx::Render(screen, m.root);
  m.shown = m.last; // the boxes now hold this frame's layout
  m.shown_w = screen.dimx();
  m.shown_h = screen.dimy();
  if (ansi) {
    m.shown_plain.clear(); // §13 find_text reads a plain frame
    return screen.ToString();
  }
  std::string &out = m.shown_plain;
  out.clear();
  for (int y = 0; y < screen.dimy(); ++y) {
    std::string line;
    bool wide = false; // the cell before held a full-width glyph (an emoji, CJK)
    for (int x = 0; x < screen.dimx(); ++x) {
      const std::string &c = screen.CellAt(x, y).character;
      // A full-width glyph takes this cell too: a terminal advances two columns for it, so the
      // cell isn't written, as Screen::ToString() leaves it out. Written as a space, it pushed the
      // rest of the line a column right.
      if (wide) {
        wide = false;
        continue;
      }
      line += c.empty() ? std::string(" ") : c;
      wide = !c.empty() && fx::string_width(c) == 2;
    }
    const std::size_t end = line.find_last_not_of(' ');
    out += end == std::string::npos ? std::string() : line.substr(0, end + 1);
    out += '\n';
  }
  return out;
}

const std::string &FtxuiBackend::shown_text() const { return m_->shown_plain; }

bool FtxuiBackend::find_text(const std::string &text, int &x, int &y) const {
  const std::string &frame = m_->shown_plain;
  if (text.empty())
    return false;
  int row = 0;
  for (std::size_t start = 0; start < frame.size(); ++row) {
    std::size_t nl = frame.find('\n', start);
    if (nl == std::string::npos)
      nl = frame.size();
    const std::size_t at = frame.substr(start, nl - start).find(text);
    if (at != std::string::npos) {
      // Its column in cells: the plain frame leaves out the cell a full-width glyph spills into.
      int col = 0;
      for (std::size_t i = start; i < start + at;) {
        const unsigned char c = static_cast<unsigned char>(frame[i]);
        const std::size_t n = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 4;
        col += std::max(0, fx::string_width(frame.substr(i, n)));
        i += n;
      }
      x = col;
      y = row;
      return true;
    }
    start = nl + 1;
  }
  return false;
}

bool FtxuiBackend::find_widget(const std::string &id, int &x, int &y) const {
  const Impl &m = *m_;
  const auto it = m.shown.widget_ids.find(id);
  if (it == m.shown.widget_ids.end())
    return false;
  const auto b = m.boxes.find(it->second);
  if (b == m.boxes.end())
    return false;
  // The part of its box on the screen; none, and it is not there to click.
  const int x0 = std::max(b->second.x_min, 0), x1 = std::min(b->second.x_max, m.shown_w - 1);
  const int y0 = std::max(b->second.y_min, 0), y1 = std::min(b->second.y_max, m.shown_h - 1);
  if (x0 > x1 || y0 > y1)
    return false;
  if (it->second.rfind("win|", 0) == 0) { // a window: its title bar, inside the corner
    x = std::min(x0 + 1, x1);
    y = y0;
  } else {
    x = (x0 + x1) / 2;
    y = (y0 + y1) / 2;
  }
  return true;
}

bool FtxuiBackend::feed(Runtime &rt, const TermEvent &ev) {
  Impl &m = *m_;
  m.ev = ev;
  m.ev_live = ev.kind != TermEvent::Kind::Mouse;
  m.consumed = false;
  m.route(ev);
  {
    const Impl::Feeding feeding(m);
    rt.render(); // the walk in which the target widget reports its edit
  }
  // The wheel no text_view took scrolls the window it was over, where its body overflows.
  if (m.wheel_turned) {
    if (!m.wheel_taken && m.scroll_window(m.wheel_win, m.wheel_dir))
      m.use();
    m.wheel_turned = false;
    m.wheel_id.clear();
  }
  // A key no widget took: Up / Down fall back to moving focus.
  if (m.ev_live && !ev.ctrl && !ev.alt && (ev.key == "Up" || ev.key == "Down")) {
    m.focus_step(ev.key == "Up" ? -1 : 1);
    m.use();
  }
  const bool used = m.consumed;
  // A press the UI did not take is the document's (the main window's canvas's, a scene's camera's):
  // its moves are too, over the UI or not, until its release (route_mouse's Move).
  if (ev.kind == TermEvent::Kind::Mouse) {
    if (ev.mouse == TermEvent::Mouse::Press)
      m.doc_press = !used;
    else if (ev.mouse == TermEvent::Mouse::Release)
      m.doc_press = false;
  }
  m.end_event();
  return used;
}

// ---- hosted chrome
// -------------------------------------------------------------------------------

namespace {

std::string sgr(const fx::Color &c, bool background) {
  return c == fx::Color(fx::Color::Default) ? std::string() : c.Print(background);
}

} // namespace

std::vector<FtxuiBackend::HostedWindow> FtxuiBackend::hosted_windows() const {
  const Impl &m = *m_;
  std::vector<HostedWindow> out;
  for (const std::string &id : m.last.windows) {
    const auto b = m.last.bodies.find(id);
    if (b == m.last.bodies.end())
      continue;
    HostedWindow hw;
    hw.id = id;
    hw.title = b->second.title;
    hw.closable = b->second.closable;
    hw.resizable = b->second.resizable;
    hw.raise = b->second.raise;
    hw.behind = b->second.behind;
    if (const auto w = m.windows.find(id); w != m.windows.end()) {
      hw.x = w->second.x;
      hw.y = w->second.y;
      hw.w = w->second.w;
      hw.h = w->second.h;
      hw.user_sized = w->second.sized;
    }
    if (b->second.body) {
      b->second.body->ComputeRequirement();
      hw.content_w = b->second.body->requirement().min_x;
      hw.content_h = b->second.body->requirement().min_y;
    }
    out.push_back(std::move(hw));
  }
  return out;
}

std::vector<FtxuiBackend::HostedMenu> FtxuiBackend::hosted_menus() const { return m_->last.menus; }
std::vector<FtxuiBackend::HostedTrayIcon> FtxuiBackend::hosted_tray() const {
  return m_->last.tray;
}

bool FtxuiBackend::hosted_root() const {
  if (!m_->background.empty())
    return true;
  for (const Impl::Item &it : m_->last.items)
    if (it.win.empty() && it.menu.empty())
      return true;
  return false;
}

std::string FtxuiBackend::tooltip() const { return m_->tooltip; }

// §10.2 the tooltip's cells for a host (tvision draws them above its status line): its block,
// `cols` wide at most and `max_rows` tall at most, in the cells it takes. On a screen as tall as
// the walk's, for a percent height (twice the rows when the walk has none).
TermRows FtxuiBackend::render_tooltip(int cols, int max_rows) {
  Impl &m = *m_;
  TermRows rows;
  if ((m.tooltip.empty() && !m.tooltip_has_opts) || cols <= 0 || max_rows <= 0)
    return rows;
  // As render_window's palette: FTXUI picks a colour's nearest when the colour is made.
  const PaletteScope palette(false, m.opt.palette);
  int h = 0;
  fx::Element el = m.tooltip_block(cols, m.term_h > 0 ? m.term_h : 2 * max_rows, max_rows, h);
  el->ComputeRequirement();
  const int w = std::clamp(el->requirement().min_x, 1, cols);
  h = std::clamp(h, 1, max_rows);
  fx::Screen screen(w, h);
  fx::Render(screen, el);
  rows.resize(static_cast<std::size_t>(h));
  for (int y = 0; y < h; ++y) {
    std::vector<TermCell> &row = rows[static_cast<std::size_t>(y)];
    row.resize(static_cast<std::size_t>(w));
    for (int x = 0; x < w; ++x) {
      const fx::Cell &c = screen.CellAt(x, y);
      TermCell &t = row[static_cast<std::size_t>(x)];
      t.ch = c.character;
      t.fg = sgr(c.foreground_color, false);
      t.bg = sgr(c.background_color, true);
      t.bold = c.bold;
      t.dim = c.dim;
      t.italic = c.italic;
      t.underlined = c.underlined;
      t.inverted = c.inverted;
    }
  }
  return rows;
}

TermRows FtxuiBackend::render_window(const std::string &id, int width, int height) {
  Impl &m = *m_;
  TermRows rows;
  const auto b = m.last.bodies.find(id);
  if (b == m.last.bodies.end() || width <= 0 || height <= 0)
    return rows;
  m.body_h[id] = height;
  // The wheel's scroll, as in a window of our own (end_window): the host's cells are the view.
  // A body wider than them scrolls sideways too, under the host's scroll bar (scroll_window_to).
  fx::Element body = b->second.body;
  if (body) {
    body->ComputeRequirement();
    Impl::Win &w = m.windows[id];
    w.content_w = body->requirement().min_x;
    w.content_h = body->requirement().min_y;
    w.view_w = width;
    w.view_h = height;
    const bool tall = w.content_h > height, wide = w.content_w > width;
    if (!tall)
      w.scroll_top = -1;
    if (!wide)
      w.scroll_left = -1;
    if (w.scroll_top >= 0 || w.scroll_left >= 0) {
      // Moved on one axis: the other stays where it shows now (it no longer follows the focus,
      // which would pull the moved one back).
      const HostedScroll now = window_scroll(id);
      if (tall)
        w.scroll_top = std::min(w.scroll_top >= 0 ? w.scroll_top : now.top, w.content_h - height);
      if (wide)
        w.scroll_left =
            std::min(w.scroll_left >= 0 ? w.scroll_left : now.left, w.content_w - width);
    }
    body = body | layout_box(m.boxes["wbody|" + id]);
    if (w.scroll_top >= 0 || w.scroll_left >= 0) // a frame centres the focus: half a view on
      body = body | fx::focusPosition(std::max(0, w.scroll_left) + (width - 1) / 2,
                                      std::max(0, w.scroll_top) + (height - 1) / 2);
    body = body | (wide ? fx::frame : fx::yframe) | fx::reflect(m.boxes["wview|" + id]);
  }
  fx::Elements stack{body ? body : fx::emptyElement()};
  for (const fx::Element &p : b->second.popups)
    stack.push_back(p);
  fx::Element el = fx::dbox(std::move(stack));
  fx::Screen screen(width, height);
  {
    // In the palette the bodies were laid out in (tvision's: full colour, §5.26), as a frame's
    // walk is: a picture's half-blocks and the main window (§5.31) make their colours as they
    // render, and FTXUI gives a colour the terminal's nearest when it is made. Without it a
    // terminal FTXUI takes for 16 colours (TERM, no COLORTERM) would get the nearest of those.
    const PaletteScope palette(false, m.opt.palette);
    fx::Render(screen, el);
  }
  m.shown = m.last; // this window's boxes now hold its layout, in its own cells
  rows.resize(static_cast<std::size_t>(height));
  for (int y = 0; y < height; ++y) {
    std::vector<TermCell> &row = rows[static_cast<std::size_t>(y)];
    row.resize(static_cast<std::size_t>(width));
    for (int x = 0; x < width; ++x) {
      const fx::Cell &c = screen.CellAt(x, y);
      TermCell &t = row[static_cast<std::size_t>(x)];
      t.ch = c.character;
      t.fg = sgr(c.foreground_color, false);
      t.bg = sgr(c.background_color, true);
      t.bold = c.bold;
      t.dim = c.dim;
      t.italic = c.italic;
      t.underlined = c.underlined;
      t.inverted = c.inverted;
    }
    // A cluster a rich text spread over its cells for FTXUI's printing (ftxui_cells) is one cell
    // again here, with the cells after it empty, as a wide glyph's are: the host draws it whole.
    std::size_t prev = row.size(); // the last cell with text
    for (std::size_t x = 0; x < row.size(); ++x) {
      std::string &ch = row[x].ch;
      if (ch.empty())
        continue;
      if (prev < row.size()) {
        std::string &p = row[prev].ch;
        const bool ascii =
            static_cast<unsigned char>(ch[0]) < 0x80 && static_cast<unsigned char>(p.back()) < 0x80;
        if (!ascii) {
          const std::size_t start = cvc::text::prev_grapheme(p, p.size());
          const std::string joined = p + ch;
          if (cvc::text::next_grapheme(joined, start) > p.size()) {
            p = joined;
            ch.clear();
            continue;
          }
        }
      }
      prev = x;
    }
  }
  return rows;
}

FtxuiBackend::HostedScroll FtxuiBackend::window_scroll(const std::string &id) const {
  const Impl &m = *m_;
  HostedScroll s;
  const auto w = m.windows.find(id);
  if (w == m.windows.end())
    return s;
  s.content_w = w->second.content_w;
  s.content_h = w->second.content_h;
  s.view_w = w->second.view_w;
  s.view_h = w->second.view_h;
  // The body's box is its whole layout, moved by the frame's scroll (layout_box); the view's is
  // what shows.
  const auto body = m.boxes.find("wbody|" + id), view = m.boxes.find("wview|" + id);
  if (body != m.boxes.end() && view != m.boxes.end()) {
    s.left = std::max(0, view->second.x_min - body->second.x_min);
    s.top = std::max(0, view->second.y_min - body->second.y_min);
  }
  return s;
}

void FtxuiBackend::scroll_window_to(const std::string &id, int left, int top) {
  Impl::Win &w = m_->windows[id];
  w.scroll_left = std::max(0, left);
  w.scroll_top = std::max(0, top);
}

bool FtxuiBackend::feed_window(Runtime &rt, const std::string &id, const TermEvent &ev) {
  m_->host_window = id;
  return feed(rt, ev);
}

void FtxuiBackend::set_window_focus(const std::string &focused, const std::string &hovered) {
  Impl &m = *m_;
  // SH20 F3 the host moved its focus off a window it drew last walk to none, by the user's act (a
  // press on its desktop): a press on the main view. Not after that window closed, nor as the
  // host's answer to the Runtime's own ask (focus_main_view).
  if (focused.empty() && !m.focus_win.empty() && m.drawn_last.count(m.focus_win) &&
      !m.host_closed.count(m.focus_win) && !m.main_answer_due)
    m.main_focused_once = true;
  if (focused.empty() || focused != m.focus_win)
    m.main_answer_due = false; // answered (no window), or the host picked a window since
  m.focus_win = focused;
  m.host_hover = hovered;
}

bool FtxuiBackend::take_main_view_focus() {
  const bool asked = std::exchange(m_->main_focus_asked, false);
  m_->main_answer_due = m_->main_answer_due || asked;
  return asked;
}

void FtxuiBackend::focus_main_view() {
  Impl &m = *m_;
  // A window's field loses the focus, and commits on the next walk; keys typed after reach no
  // window's field. A field of the main view's own (outside every window: hosted, on the host's
  // desktop, where a press on it gave the main view the focus) keeps it. Hosted, the host selects
  // no window, then says so (set_window_focus).
  const Impl::Item *field = m.focused.empty() ? nullptr : m.find_item(m.last, m.focused);
  if (!field || !field->win.empty())
    m.set_focus("");
  if (m.opt.hosted) {
    m.main_focus_asked = true;
    return;
  }
  m.focus_win.clear();
}

void FtxuiBackend::focus_no_window() {
  m_->set_focus(""); // every field: the keys are the application's (F1)
  focus_main_view();
}

bool FtxuiBackend::main_view_focused() { return std::exchange(m_->main_focused_once, false); }

void FtxuiBackend::main_view_pressed() { m_->main_focused_once = true; }

bool FtxuiBackend::begin_menu_with(const char *label, const MenuItemLook &look) {
  m_->attention_next = look.attention;
  const bool open = begin_menu(label);
  m_->attention_next = false;
  return open;
}

void FtxuiBackend::activate_menu_item(Runtime &rt, const std::string &item_id) {
  Impl &m = *m_;
  m.ev_live = false;
  m.consumed = false;
  m.press_id = item_id; // the walk's activated() takes it as a press
  {
    const Impl::Feeding feeding(m);
    rt.render();
  }
  m.end_event();
}

void FtxuiBackend::close_window(Runtime &rt, const std::string &id) {
  Impl &m = *m_;
  m.close_win = id;
  m.host_closed[id] = m.walks; // SH20 its "" after is no press on the desktop
  {
    const Impl::Feeding feeding(m);
    rt.render();
  }
  m.end_event();
}

void FtxuiBackend::set_window_geometry(const std::string &id, int x, int y, int w, int h,
                                       bool user_sized) {
  Impl::Win &win = m_->windows[id];
  win.x = x;
  win.y = y;
  win.placed = win.seeded = true;
  // A size the host computed to fit the content is not the window's: keeping it would hold the
  // window at that size when it next opens, whatever it shows by then. The next walk takes the
  // authored size again (begin_window), or none.
  win.sized = user_sized;
  win.w = user_sized ? w : 0;
  win.h = user_sized ? h : 0;
}

void FtxuiBackend::set_screen_size(int width, int height) {
  m_->term_w = std::max(1, width);
  m_->term_h = std::max(1, height);
}

// ---- the interactive loop
// ------------------------------------------------------------------------

namespace {

// FTXUI event -> TermEvent. False for events that are not input (the idle redraw tick, terminal
// capability reports).
bool translate(fx::Event e, TermEvent &out) {
  if (e == fx::Event::Custom)
    return false;
  if (e.is_mouse()) {
    const fx::Mouse mo = e.mouse();
    out = TermEvent{};
    out.kind = TermEvent::Kind::Mouse;
    out.x = mo.x;
    out.y = mo.y;
    out.shift = mo.shift;
    out.ctrl = mo.control;
    out.alt = mo.meta;
    switch (mo.button) {
    case fx::Mouse::Left:
      out.button = 1;
      break;
    case fx::Mouse::Middle:
      out.button = 2;
      break;
    case fx::Mouse::Right:
      out.button = 3;
      break;
    case fx::Mouse::None:
      out.button = 0;
      break;
    case fx::Mouse::WheelUp:
      out.mouse = TermEvent::Mouse::WheelUp;
      return true;
    case fx::Mouse::WheelDown:
      out.mouse = TermEvent::Mouse::WheelDown;
      return true;
    default:
      return false;
    }
    out.mouse = mo.motion == fx::Mouse::Pressed    ? TermEvent::Mouse::Press
                : mo.motion == fx::Mouse::Released ? TermEvent::Mouse::Release
                                                   : TermEvent::Mouse::Move;
    return true;
  }
  if (e.is_character()) {
    out = TermEvent::text_event(e.character());
    return true;
  }
  struct Special {
    const fx::Event *ev;
    const char *name;
    bool shift, ctrl;
  };
  static const Special kSpecials[] = {
      {&fx::Event::Tab, "Tab", false, false},
      {&fx::Event::TabReverse, "Tab", true, false},
      {&fx::Event::Return, "Return", false, false},
      {&fx::Event::Escape, "Escape", false, false},
      {&fx::Event::Backspace, "Backspace", false, false},
      {&fx::Event::Delete, "Delete", false, false},
      {&fx::Event::Insert, "Insert", false, false},
      {&fx::Event::ArrowLeft, "Left", false, false},
      {&fx::Event::ArrowRight, "Right", false, false},
      {&fx::Event::ArrowUp, "Up", false, false},
      {&fx::Event::ArrowDown, "Down", false, false},
      {&fx::Event::ArrowLeftCtrl, "Left", false, true},
      {&fx::Event::ArrowRightCtrl, "Right", false, true},
      {&fx::Event::ArrowUpCtrl, "Up", false, true},
      {&fx::Event::ArrowDownCtrl, "Down", false, true},
      {&fx::Event::Home, "Home", false, false},
      {&fx::Event::End, "End", false, false},
      {&fx::Event::PageUp, "PageUp", false, false},
      {&fx::Event::PageDown, "PageDown", false, false},
      {&fx::Event::F1, "F1", false, false},
      {&fx::Event::F2, "F2", false, false},
      {&fx::Event::F3, "F3", false, false},
      {&fx::Event::F4, "F4", false, false},
      {&fx::Event::F5, "F5", false, false},
      {&fx::Event::F6, "F6", false, false},
      {&fx::Event::F7, "F7", false, false},
      {&fx::Event::F8, "F8", false, false},
      {&fx::Event::F9, "F9", false, false},
      {&fx::Event::F10, "F10", false, false},
      {&fx::Event::F11, "F11", false, false},
      {&fx::Event::F12, "F12", false, false},
  };
  for (const Special &s : kSpecials)
    if (e == *s.ev) {
      out = TermEvent::key_event(s.name, s.shift, s.ctrl);
      return true;
    }
  const std::string &in = e.input();
  // §5.28 the terminal's answer to a context menu's Paste (an OSC 52 read): its text, typed.
  if (std::string pasted; gfx::osc52_reply(in, pasted)) {
    out = TermEvent::text_event(std::move(pasted));
    return true;
  }
  if (in == "\x1b[21;2~") { // Shift-F10: the focused widget's context menu
    out = TermEvent::key_event("F10", true);
    return true;
  }
  if (in == "\x1b[29~") { // the Menu key (xterm's, and the Linux console's)
    out = TermEvent::key_event("Menu");
    return true;
  }
  if (in.size() == 1 && in[0] >= 1 && in[0] <= 26) { // Ctrl-A .. Ctrl-Z
    out = TermEvent::key_event(std::string(1, static_cast<char>('A' + in[0] - 1)), false, true);
    return true;
  }
  // Keypad Enter in the keypad's application mode (xterm's SS3 M), and the kitty keyboard
  // protocol's: Enter. In numeric mode a terminal sends it as a plain Return.
  if (in == "\x1bOM" || in == "\x1b[57414u") {
    out = TermEvent::key_event("Return");
    return true;
  }
  if (in == "\x1b\r" || in == "\x1b\n") { // Alt-Return
    out = TermEvent::key_event("Return", false, false, true);
    return true;
  }
  // Shift-Return, where the terminal tells it apart: the kitty keyboard protocol, xterm's
  // modifyOtherKeys.
  if (in == "\x1b[13;2u" || in == "\x1b[27;2;13~") {
    out = TermEvent::key_event("Return", true);
    return true;
  }
  if (in.size() == 2 && in[0] == 27 && in[1] > 32 && in[1] < 127) { // Alt-<key>
    char c = in[1];
    if (c >= 'a' && c <= 'z')
      c = static_cast<char>(c - 'a' + 'A');
    out = TermEvent::key_event(std::string(1, c), false, false, true);
    return true;
  }
  return false;
}

// Wait out the rest of a frame. In the browser the loop runs on the page's main thread, so the wait
// has to hand control back to the event loop — that is when xterm.js delivers input and paints.
// emscripten_sleep does under Asyncify (link the executable with -sASYNCIFY); sleep_for would spin
// and freeze the page.
void wait_frame(std::chrono::milliseconds period) {
#ifdef __EMSCRIPTEN__
  emscripten_sleep(static_cast<unsigned>(period.count()));
#else
  std::this_thread::sleep_for(period);
#endif
}

// Whether Ctrl-Z suspends (FTXUI's own SIGTSTP handling). A browser page has no job control to
// suspend to, so there the key is swallowed.
#ifdef __EMSCRIPTEN__
constexpr bool kCanSuspend = false;
#else
constexpr bool kCanSuspend = true;
#endif

} // namespace

FtxuiBackend::RunExit
FtxuiBackend::run_loop(Runtime &rt, const RunOptions &opts, const std::function<void()> &drain,
                       const std::function<bool()> &should_close,
                       const std::function<void(const TermEvent &)> &unhandled) {
  Impl &m = *m_;
  RunExit result;
  // Interrupt keys are signals: Ctrl-C is SIGINT, Ctrl-\ SIGQUIT. A document with an on_signal:
  // program gets them and decides; without one they leave the loop. Three Ctrl-Cs inside two
  // seconds always leave, so a handler that never quits can't trap the user.
  using clock = std::chrono::steady_clock;
  clock::time_point burst_start{};
  int burst = 0;
  auto interrupt = [&](const char *signal) {
    const clock::time_point now = clock::now();
    if (now - burst_start > std::chrono::seconds(2)) {
      burst_start = now;
      burst = 0;
    }
    return ++burst >= 3 || !rt.post_signal(signal, "terminal");
  };
  // Pixel graphics: ask the terminal what it can draw before FTXUI takes it over. A reply to a
  // kitty query arriving later would reach FTXUI's input parser (it has no APC case) as typed text.
  const bool want_pixels = !m.opt.hosted && (m.opt.image_color == ImageMode::Auto ||
                                             Impl::pixel_mode(m.opt.image_color));
  if (want_pixels && !m.term_gfx_set) {
    m.term_gfx = gfx::probe_terminal();
    m.term_gfx_set = true;
  }
  fx::ScreenInteractive screen = fx::ScreenInteractive::Fullscreen();
  screen.TrackMouse(opts.mouse);
  // Ctrl-C is handled here (see `interrupt`), so it returns to the host. FTXUI's own handling
  // re-raises SIGINT, which would end the whole process under a host that embeds this loop.
  screen.ForceHandleCtrlC(false);
  bool pixels = false; // a pixel image mode is on (decided once the terminal is set up)
  fx::Component renderer = fx::Renderer([&] {
    const fx::Dimensions d = fx::Terminal::Size();
    m.term_w = std::max(1, d.dimx);
    m.term_h = std::max(1, d.dimy);
    int cw = 0, ch = 0;
    if (pixels && gfx::cell_pixel_size(1, cw, ch)) { // follows a font-size change
      m.term_gfx.cell_w = cw;
      m.term_gfx.cell_h = ch;
    }
    rt.render();
    m.shown = m.last; // FTXUI lays this frame out next, which fills the boxes
    m.gfx_shown = m.gfx_last;
    m.drew = true;
    const std::string notice = opts.notice ? opts.notice() : std::string();
    if (notice.empty())
      return m.root;
    // Wrapped, so a narrow terminal still shows what failed.
    fx::Element bar = fx::paragraph(notice) | fx::bold |
                      fx::color(m.tl().fixed(UiRole::on_warning)) |
                      fx::bgcolor(m.tl().fixed(UiRole::warning));
    return fx::dbox({m.root, fx::vbox({fx::filler(), std::move(bar)})});
  });
  fx::Component app = fx::CatchEvent(renderer, [&](fx::Event e) {
    if (e == fx::Event::CtrlC || e.input() == "\x1c") {
      const char *signal = e == fx::Event::CtrlC ? "SIGINT" : "SIGQUIT";
      if (interrupt(signal)) {
        result.signal = signal;
        screen.Exit();
      }
      return true;
    }
    if (e == fx::Event::CtrlZ)
      return !kCanSuspend; // FTXUI's own suspend, where there is one
    TermEvent te;
    if (!translate(e, te))
      return false;
    route(rt, te, opts.background_input, unhandled);
    return true;
  });
  fx::Loop loop(&screen, app); // sets the terminal up (and FTXUI's signal handlers)
  // FTXUI's own DA1 exchange (just now) also reports Sixel.
  if (want_pixels)
    for (const int cap : screen.TerminalCapabilities())
      if (cap == 4)
        m.term_gfx.sixel = true;
  pixels = m.pixels();
  const fx::Terminal::Color colors = fx::Terminal::ColorSupport();
  // The placeholders' 24-bit colour names their image; else the palette Options::palette says.
  if (m.mode() == ImageMode::Kitty)
    fx::Terminal::SetColorSupport(fx::Terminal::Color::TrueColor);
  else if (m.opt.palette != Options::Palette::Auto)
    fx::Terminal::SetColorSupport(ftxui_palette(m.opt.palette));
  if (opts.on_start)
    opts.on_start();
  const auto period = std::chrono::milliseconds(1000 / std::max(1, opts.fps));
  const bool bitmaps = m.mode() == ImageMode::Sixel || m.mode() == ImageMode::Iterm;
  while (!loop.HasQuitted()) {
    const clock::time_point frame_start = clock::now();
    // A repaint goes out between synchronized-output marks, so a terminal that has them shows it
    // whole. Sixel / iTerm2 bitmaps go inside: the repaint just covered the ones it replaces. Kitty
    // images go after: a big one would overflow the terminal's synchronized-update buffer, and a
    // changed one goes to an id the repaint does not name yet (KittySent), so the shown image
    // stays whole while the next one arrives.
    if (pixels)
      std::cout << "\x1b[?2026h";
    m.drew = false;
    loop.RunOnce();
    if (pixels) {
      const std::string g = m.drew ? m.emit_graphics() : std::string();
      if (bitmaps)
        std::cout << g << "\x1b[?2026l";
      else
        std::cout << "\x1b[?2026l" << g;
      std::cout << std::flush;
    }
    // OS signals the host collected: the document's on_signal: decides, else they end the loop.
    if (opts.take_signal)
      for (std::string sig = opts.take_signal(); !sig.empty(); sig = opts.take_signal())
        if (!rt.post_signal(sig, "os") && result.signal.empty()) {
          result = RunExit{sig, true};
          screen.Exit();
        }
    if (opts.system_appearance) // 4.4 a look under mode: system follows the host's word
      if (const std::string s = opts.system_appearance(); !s.empty())
        rt.set_system_appearance(s);
    if (drain)
      drain(); // queued actions run here, off the walk (§7.2)
    if (const std::string copy = m.clipboard_out; !copy.empty()) { // (clipboard-set ...): OSC 52
      m.clipboard_out.clear();
      std::cout << copy << std::flush;
    }
    if (should_close && should_close())
      screen.Exit();
    if (loop.HasQuitted())
      break;
    screen.PostEvent(fx::Event::Custom); // redraw, so state changed off the UI shows
    // What is left of the frame's period: a frame that took long (a canvas drawn again) still
    // comes at the rate asked for. At least a millisecond: the browser needs the turn (wait_frame).
    const auto spent =
        std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - frame_start);
    wait_frame(std::max(std::chrono::milliseconds(1), period - spent));
  }
  if (!loop.HasQuitted())
    loop.RunOnce(); // let a pending Exit() take effect before the terminal is restored
  if (pixels)
    std::cout << m.release_graphics() << std::flush;
  fx::Terminal::SetColorSupport(colors);
  if (opts.on_stop)
    opts.on_stop();
  return result;
}

FtxuiBackend::RunExit FtxuiBackend::run(Runtime &rt) { return run(rt, RunOptions{}); }

FtxuiBackend::RunExit FtxuiBackend::run(Runtime &rt, const RunOptions &opts) {
  return run_loop(rt, opts, [&] { rt.drain(); }, nullptr, nullptr);
}

FtxuiBackend::RunExit FtxuiBackend::run(AppRuntime &app) { return run(app, RunOptions{}); }

namespace {

// A terminal event as the Runtime's input: keys with SDL's modifier bits (shift 0x1, ctrl 0x40,
// alt 0x100) as a press + release pair (a terminal reports no key-up), pointer events at the
// cell's centre in px.
std::vector<InputEvent> input_events(const TermEvent &e, int cw, int ch, bool ui) {
  std::vector<InputEvent> out;
  if (e.kind != TermEvent::Kind::Mouse) {
    if (e.key.empty())
      return out;
    InputEvent k;
    k.kind = InputEvent::Kind::KeyDown;
    k.key = e.key;
    k.mods = (e.shift ? 0x1u : 0u) | (e.ctrl ? 0x40u : 0u) | (e.alt ? 0x100u : 0u);
    k.ui = ui;
    out.push_back(k);
    k.kind = InputEvent::Kind::KeyUp;
    out.push_back(k);
    return out;
  }
  InputEvent p;
  p.x = static_cast<float>(e.x * cw + cw / 2.0);
  p.y = static_cast<float>(e.y * ch + ch / 2.0);
  p.ui = ui;
  switch (e.mouse) {
  case TermEvent::Mouse::Press:
    p.kind = InputEvent::Kind::MouseButtonDown;
    p.button = e.button;
    p.clicks = 1;
    break;
  case TermEvent::Mouse::Release:
    p.kind = InputEvent::Kind::MouseButtonUp;
    p.button = e.button;
    p.clicks = 1;
    break;
  case TermEvent::Mouse::Move:
    p.kind = InputEvent::Kind::MouseMove;
    p.button = e.button;
    break;
  case TermEvent::Mouse::WheelUp:
  case TermEvent::Mouse::WheelDown:
    p.kind = InputEvent::Kind::MouseWheel;
    p.dy = e.mouse == TermEvent::Mouse::WheelUp ? 1.0f : -1.0f;
    break;
  }
  out.push_back(p);
  return out;
}

} // namespace

void FtxuiBackend::forward_to_document(AppRuntime &app, const TermEvent &e) const {
  for (const InputEvent &ev : input_events(e, m_->opt.cell_px_w, m_->opt.cell_px_h, false))
    app.runtime().post_input(ev);
}

void FtxuiBackend::post_taken(Runtime &rt, const TermEvent &e) const {
  for (const InputEvent &ev : input_events(e, m_->opt.cell_px_w, m_->opt.cell_px_h, true))
    rt.post_input(ev);
}

FtxuiBackend::RunExit FtxuiBackend::run(AppRuntime &app, const RunOptions &opts) {
  // What the UI didn't use goes to the document's on_key / on_pointer.
  return run_loop(
      app.runtime(), opts, [&] { app.drain(); }, [&] { return app.should_close(); },
      [&](const TermEvent &e) { forward_to_document(app, e); });
}

bool FtxuiBackend::available() { return true; }

namespace {
// The cells a code point takes on the terminal (0 for a combining mark).
int term_cells(const std::string &cp) { return std::max(0, fx::string_width(cp)); }
} // namespace

#else // !CVC_ARIADNE_FTXUI — inert stub so libcvc builds without FTXUI.

struct FtxuiBackend::Impl {};

namespace {
int term_cells(const std::string &) { return 1; } // no FTXUI: a cell a code point
} // namespace
FtxuiBackend::FtxuiBackend() : m_(new Impl) {}
FtxuiBackend::FtxuiBackend(const Options &) : m_(new Impl) {}
FtxuiBackend::~FtxuiBackend() = default;
Capabilities FtxuiBackend::capabilities() const { return {}; }
void FtxuiBackend::begin_frame() {}
void FtxuiBackend::end_frame() {}
bool FtxuiBackend::begin_main_menu_bar() { return false; }
void FtxuiBackend::end_main_menu_bar() {}
bool FtxuiBackend::begin_menu(const char *) { return false; }
void FtxuiBackend::end_menu() {}
int FtxuiBackend::begin_tray(const std::vector<TrayIcon> &) { return -1; }
bool FtxuiBackend::tray_button(const TrayIcon &) { return false; }
bool FtxuiBackend::begin_tray_menu(const TrayIcon &) { return false; }
void FtxuiBackend::end_tray_menu() {}
void FtxuiBackend::end_tray() {}
bool FtxuiBackend::menus_fit(const std::vector<std::string> &, const std::vector<TrayIcon> &) {
  return true;
}
bool FtxuiBackend::begin_window(const char *, const char *, const Size &, float, bool *) {
  return false;
}
void FtxuiBackend::end_window() {}
void FtxuiBackend::seed_window_geometry(const WindowGeom &) {}
void FtxuiBackend::reset_layout() {}
WindowGeom FtxuiBackend::window_geometry() const { return {}; }
void FtxuiBackend::push_id(const char *) {}
void FtxuiBackend::pop_id() {}
bool FtxuiBackend::begin_grid(const Layout &, const char *) { return false; }
void FtxuiBackend::grid_next_cell() {}
void FtxuiBackend::end_grid() {}
void FtxuiBackend::seed_grid_tracks(const std::vector<float> &) {}
std::vector<float> FtxuiBackend::grid_tracks() const { return {}; }
void FtxuiBackend::seed_grid_columns(const std::vector<float> &) {}
std::vector<float> FtxuiBackend::grid_columns() const { return {}; }
int FtxuiBackend::grid_fit_rows() const { return -1; }
void FtxuiBackend::begin_disabled() {}
void FtxuiBackend::end_disabled() {}
void FtxuiBackend::set_tooltip(const char *) {}
void FtxuiBackend::begin_trailer() {}
void FtxuiBackend::end_trailer() {}
void FtxuiBackend::set_tooltip_styled(const char *, const TooltipOptions &) {}
void FtxuiBackend::set_main_window_tooltip(const char *, const TooltipOptions *) {}
bool FtxuiBackend::item_shows_tooltip() { return false; }
bool FtxuiBackend::tooltip_styled() const { return false; }
TermRows FtxuiBackend::render_tooltip(int, int) { return {}; }
void FtxuiBackend::focus_next_window() {}
void FtxuiBackend::raise_next_window() {}
void FtxuiBackend::next_window_behind(const std::vector<std::string> &) {}
void FtxuiBackend::next_window_resizable(bool) {}
void FtxuiBackend::next_window_modal() {}
bool FtxuiBackend::next_window_maximize(bool *) { return false; }
void FtxuiBackend::item_badge(const char *) {}
void FtxuiBackend::text_line(const char *) {}
void FtxuiBackend::text_value(const char *, const std::string &) {}
void FtxuiBackend::text_line_colored(const char *, const float[3]) {}
void FtxuiBackend::text_value_colored(const char *, const std::string &, const float[3]) {}
void FtxuiBackend::begin_text_color(const float[3]) {}
void FtxuiBackend::end_text_color() {}
CanvasEvent FtxuiBackend::canvas(const char *label, const CanvasSpec &spec) {
  return Backend::canvas(label, spec);
}
std::array<float, 2> FtxuiBackend::measure_text(const std::string &text, float size_px) const {
  return Backend::measure_text(text, size_px);
}
float FtxuiBackend::canvas_text_size() const { return Backend::canvas_text_size(); }
void FtxuiBackend::text_rgb(float rgb[3]) const { Backend::text_rgb(rgb); }
bool FtxuiBackend::ui_rgba(UiRole role, float rgba[4]) const {
  return Backend::ui_rgba(role, rgba);
}
std::uint64_t FtxuiBackend::canvas_rasters() const { return 0; }
bool FtxuiBackend::table_header(const std::string &, int, bool) { return false; }
TableRowEvent FtxuiBackend::begin_table_row(const char *, int, const TableRowOptions &) {
  return {};
}
void FtxuiBackend::end_table_row() {}
TreeEvent FtxuiBackend::tree(const char *, const char *, const TreeView &) { return {}; }
RichTextEvent FtxuiBackend::rich_text(const std::vector<TextRun> &, const RichTextOptions &) {
  return {};
}
void FtxuiBackend::separator() {}
bool FtxuiBackend::button(const char *) { return false; }
bool FtxuiBackend::button_with(const char *, const ButtonLook &) { return false; }
bool FtxuiBackend::menu_item_action(const char *) { return false; }
bool FtxuiBackend::menu_item_with(const char *, const MenuItemLook &) { return false; }
bool FtxuiBackend::item_clicked() { return false; }
bool FtxuiBackend::item_hovered() { return false; }
void FtxuiBackend::begin_item_group(const char *, const ItemGroupOptions &) {}
void FtxuiBackend::end_item_group() {}
void FtxuiBackend::begin_context_area(const char *, ContextMenuOver) {}
void FtxuiBackend::end_context_area() {}
bool FtxuiBackend::begin_context_menu(const char *, ContextMenuOver, ContextMenuOpen &) {
  return false;
}
void FtxuiBackend::end_context_menu() {}
bool FtxuiBackend::set_clipboard(cvc::app &, const std::string &) { return false; }
bool FtxuiBackend::clipboard_copy(const std::string &) { return false; }
bool FtxuiBackend::clipboard_request() { return false; }
void FtxuiBackend::next_item_copy(const std::string &) {}
void FtxuiBackend::item_save(const MediaSave &) {}
std::string FtxuiBackend::take_clipboard() { return {}; }
FullscreenView FtxuiBackend::begin_fullscreen_view() { return {}; }
void FtxuiBackend::end_fullscreen_view() {}
bool FtxuiBackend::item_dragged() { return false; }
bool FtxuiBackend::item_drag_started() { return false; }
bool FtxuiBackend::item_drag_ended() { return false; }
bool FtxuiBackend::item_pointer(float &x, float &y, float &dx, float &dy, int &button) {
  x = y = dx = dy = 0.0f;
  button = 0;
  return false;
}
BoolEdit FtxuiBackend::menu_item_toggle(const char *, bool) { return {}; }
BoolEdit FtxuiBackend::checkbox(const char *, bool) { return {}; }
IntEdit FtxuiBackend::slider_int(const char *, const char *, int, int, int) { return {}; }
DoubleEdit FtxuiBackend::slider_double(const char *, const char *, double, double, double,
                                       const char *) {
  return {};
}
IndexEdit FtxuiBackend::combo(const char *, int, const std::vector<std::string> &) { return {}; }
IndexEdit FtxuiBackend::radio(const char *, int, const std::vector<std::string> &, bool) {
  return {};
}
IndexEdit FtxuiBackend::radio_colored(const char *, int, const std::vector<std::string> &, bool,
                                      const std::vector<ItemColor> &) {
  return {};
}
StringEdit FtxuiBackend::input_text(const char *, const char *, const std::string &, bool) {
  return {};
}
MessageEdit FtxuiBackend::message_input(const char *, const char *, const std::string &,
                                        const MessageInputOptions &) {
  return {};
}
TextViewEvent FtxuiBackend::text_view(const char *, const char *, const std::string &,
                                      const TextViewOptions &) {
  return {};
}
void FtxuiBackend::focus_next_widget() {}
void FtxuiBackend::begin_widget_id(const char *) {}
void FtxuiBackend::end_widget_id() {}
bool FtxuiBackend::draw_image(const char *, float) { return false; }
double FtxuiBackend::display_scale() const { return 1.0; }
void FtxuiBackend::begin_backdrop(const Backdrop &) {}
void FtxuiBackend::end_backdrop() {}
bool FtxuiBackend::draw_image_fit(const char *, float, float) { return false; }
ColorEdit FtxuiBackend::color(const char *, const float[3]) { return {}; }
void FtxuiBackend::set_image(const std::string &, const cvc::image &) {}
void FtxuiBackend::clear_image(const std::string &) {}
void FtxuiBackend::draw_main_window(const MainWindowDraw &) {}
std::array<float, 4> FtxuiBackend::main_window_area() const { return {0.0f, 0.0f, 1.0f, 1.0f}; }
void FtxuiBackend::draw_frame_rate(const std::string &) {}
void FtxuiBackend::apply_ui_look(const UiLook &) {}
UiLookSupport FtxuiBackend::ui_look_support() const { return {}; }
void FtxuiBackend::set_background(const std::string &) {}
int FtxuiBackend::screen_width() const { return 0; }
int FtxuiBackend::screen_height() const { return 0; }
void FtxuiBackend::set_terminal_graphics(const TermGraphics &) {}
TermGraphics FtxuiBackend::terminal_graphics() const { return {}; }
FtxuiBackend::Options::ImageColor FtxuiBackend::image_mode() const {
  return Options::ImageColor::Color;
}
int FtxuiBackend::cell_pixel_width() const { return 8; }
int FtxuiBackend::cell_pixel_height() const { return 16; }
void FtxuiBackend::image_raster(int cols, int rows, int &w, int &h) const {
  w = cols;
  h = 2 * rows;
}
std::string FtxuiBackend::take_graphics() { return {}; }
std::string FtxuiBackend::release_graphics() { return {}; }
std::string FtxuiBackend::render_to_string(Runtime &, int, int, bool) {
  return "ari: libcvc was built without FTXUI (terminal backend unavailable)\n";
}
bool FtxuiBackend::feed(Runtime &, const TermEvent &) { return false; }
const std::string &FtxuiBackend::shown_text() const {
  static const std::string none;
  return none;
}
bool FtxuiBackend::find_text(const std::string &, int &, int &) const { return false; }
bool FtxuiBackend::find_widget(const std::string &, int &, int &) const { return false; }
std::vector<FtxuiBackend::HostedWindow> FtxuiBackend::hosted_windows() const { return {}; }
std::vector<FtxuiBackend::HostedMenu> FtxuiBackend::hosted_menus() const { return {}; }
std::vector<FtxuiBackend::HostedTrayIcon> FtxuiBackend::hosted_tray() const { return {}; }
bool FtxuiBackend::hosted_root() const { return false; }
std::string FtxuiBackend::tooltip() const { return {}; }
TermRows FtxuiBackend::render_window(const std::string &, int, int) { return {}; }
FtxuiBackend::HostedScroll FtxuiBackend::window_scroll(const std::string &) const { return {}; }
void FtxuiBackend::scroll_window_to(const std::string &, int, int) {}
bool FtxuiBackend::feed_window(Runtime &, const std::string &, const TermEvent &) { return false; }
void FtxuiBackend::activate_menu_item(Runtime &, const std::string &) {}
FtxuiBackend::HostedContextMenu FtxuiBackend::hosted_context_menu() const { return {}; }
void FtxuiBackend::pick_context_entry(Runtime &, const std::string &) {}
void FtxuiBackend::close_window(Runtime &, const std::string &) {}
void FtxuiBackend::set_window_geometry(const std::string &, int, int, int, int, bool) {}
void FtxuiBackend::set_screen_size(int, int) {}
FtxuiBackend::RunExit FtxuiBackend::run_loop(Runtime &, const RunOptions &,
                                             const std::function<void()> &,
                                             const std::function<bool()> &,
                                             const std::function<void(const TermEvent &)> &) {
  return {};
}
FtxuiBackend::RunExit FtxuiBackend::run(Runtime &) { return {}; }
FtxuiBackend::RunExit FtxuiBackend::run(Runtime &, const RunOptions &) { return {}; }
FtxuiBackend::RunExit FtxuiBackend::run(AppRuntime &) { return {}; }
FtxuiBackend::RunExit FtxuiBackend::run(AppRuntime &, const RunOptions &) { return {}; }
void FtxuiBackend::forward_to_document(AppRuntime &, const TermEvent &) const {}
void FtxuiBackend::post_taken(Runtime &, const TermEvent &) const {}
void FtxuiBackend::set_window_focus(const std::string &, const std::string &) {}
bool FtxuiBackend::take_main_view_focus() { return false; }
void FtxuiBackend::focus_main_view() {}
void FtxuiBackend::focus_no_window() {}
bool FtxuiBackend::main_view_focused() { return false; }
void FtxuiBackend::main_view_pressed() {}
bool FtxuiBackend::begin_menu_with(const char *label, const MenuItemLook &) {
  return begin_menu(label);
}
bool FtxuiBackend::reports_focus() const { return false; }
bool FtxuiBackend::window_focused() const { return false; }
bool FtxuiBackend::window_hovered() const { return false; }
bool FtxuiBackend::item_has_keyboard() const { return false; }
bool FtxuiBackend::available() { return false; }

#endif

void FtxuiBackend::route(Runtime &rt, const TermEvent &ev,
                         const std::function<bool(const TermEvent &)> &background,
                         const std::function<void(const TermEvent &)> &unhandled) {
  if (ev.kind != TermEvent::Kind::Mouse && unhandled && rt.key_capture_pending()) {
    unhandled(ev);
    return;
  }
  if (feed(rt, ev))
    post_taken(rt, ev); // never the document's; a mounted application's, if it holds it (4.6)
  else if (!(background && background(ev)) && unhandled)
    unhandled(ev);
}

void FtxuiBackend::deliver(AppRuntime &app, const TermEvent &ev) {
  route(app.runtime(), ev, nullptr, [&](const TermEvent &e) { forward_to_document(app, e); });
}

std::vector<std::string> FtxuiBackend::tooltip_rows(const std::string &text, int cols, int max_rows,
                                                    const std::string &ellipsis) {
  cols = std::max(1, cols);
  max_rows = std::max(1, max_rows);
  std::vector<std::string> rows;
  std::size_t end = text.size(); // line breaks at its end make no rows
  while (end > 0 && (text[end - 1] == '\n' || text[end - 1] == '\r'))
    --end;
  std::size_t from = 0;
  while (from <= end) { // each of its own lines (a CR before the LF dropped)
    std::size_t to = text.find('\n', from);
    if (to == std::string::npos || to > end)
      to = end;
    std::string line = text.substr(from, to - from);
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    from = to + 1;
    // Greedy: a row takes code points while they fit; one that does not breaks the row at its last
    // space (dropped), or, with none, where it is.
    std::string cur;
    int used = 0;
    std::size_t space = std::string::npos; // the last space in cur
    for (std::size_t i = 0; i < line.size();) {
      std::size_t j = i + 1;
      while (j < line.size() && (static_cast<unsigned char>(line[j]) & 0xC0) == 0x80)
        ++j;
      const std::string cp = line.substr(i, j - i);
      const int w = term_cells(cp);
      if (used + w > cols && !cur.empty()) {
        if (cp == " ") { // the break is here: the space goes
          rows.push_back(cur);
          cur.clear();
          used = 0;
          space = std::string::npos;
          i = j;
          continue;
        }
        if (space != std::string::npos && space > 0) {
          rows.push_back(cur.substr(0, space));
          cur.erase(0, space + 1);
        } else {
          rows.push_back(cur);
          cur.clear();
        }
        used = 0;
        space = std::string::npos;
        for (std::size_t k = 0; k < cur.size();) { // what moved down: its width, its last space
          std::size_t l = k + 1;
          while (l < cur.size() && (static_cast<unsigned char>(cur[l]) & 0xC0) == 0x80)
            ++l;
          if (cur[k] == ' ')
            space = k;
          used += term_cells(cur.substr(k, l - k));
          k = l;
        }
      }
      if (cp == " ")
        space = cur.size();
      cur += cp;
      used += w;
      i = j;
    }
    rows.push_back(cur);
    if (to == end)
      break;
  }
  if (static_cast<int>(rows.size()) > max_rows) {
    rows.resize(static_cast<std::size_t>(max_rows));
    // The last row shown ends with the ellipsis: code points off its end until it fits.
    std::string &last = rows.back();
    const auto width = [](const std::string &s) {
      int n = 0;
      for (std::size_t k = 0; k < s.size();) {
        std::size_t l = k + 1;
        while (l < s.size() && (static_cast<unsigned char>(s[l]) & 0xC0) == 0x80)
          ++l;
        n += term_cells(s.substr(k, l - k));
        k = l;
      }
      return n;
    };
    const int ew = width(ellipsis);
    while (!last.empty() && width(last) + ew > cols) {
      std::size_t k = last.size() - 1;
      while (k > 0 && (static_cast<unsigned char>(last[k]) & 0xC0) == 0x80)
        --k;
      last.erase(k);
    }
    last += ellipsis;
  }
  return rows;
}

// A spinner's braille dots need a terminal that shows them: not the Linux console (its font has
// none), a dumb terminal or a VT-series one. A browser's xterm.js sets no TERM.
bool FtxuiBackend::unicode_glyphs() const {
  const char *t = std::getenv("TERM");
  const std::string_view term = t ? t : "";
  return !(term == "linux" || term == "dumb" || term.rfind("vt", 0) == 0);
}

// ── custom widgets: the same in both builds (a host's draw fn calls the primitives above)
// ─────────

void FtxuiBackend::register_widget(cvc::app &app, std::string custom_type, CustomDrawFn draw) {
  if (draw) {
    // As ImGuiBackend::register_widget does: the loader then knows the type, and has_widget_type()
    // (so requires: and (has? ...)) reports it present.
    register_known_widget_type(app, custom_type);
    customWidgets_[std::move(custom_type)] = std::move(draw);
  } else
    customWidgets_.erase(custom_type);
}

CustomEdit FtxuiBackend::custom_widget(const char *type, const std::string &current,
                                       const Widget &w) {
  const auto it = customWidgets_.find(type ? type : "");
  if (it == customWidgets_.end())
    return {}; // not handled: the core draws a placeholder
  CustomEdit e = it->second(current, w);
  e.handled = true; // a registered handler drew it, whatever its edit says
  return e;
}

} // namespace ariadne
} // namespace cvc

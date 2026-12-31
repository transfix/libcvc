// TvisionBackend — see the header. tvision supplies the desktop (windows, menu bar, status line,
// the event loop); each window's content is the FTXUI backend's, in hosted mode.
//
// The bridge, per iteration of tvision's loop:
//   - sync(): run one walk (Runtime::render), then make tvision match it — a TWindow per hosted
//     window (created at the document's placement, destroyed when the document stops drawing it,
//     retitled), the menu bar rebuilt from the hosted menu model when it changes, the background
//     view for widgets outside any window — and report every window's bounds back
//     (set_window_geometry) so a move, or a size the user chose, persists. Then redraw.
//   - a content view's draw() asks the backend to lay its window's body out at the view's size
//     (render_window) and blits the cells; its handleEvent() turns tvision input into TermEvents
//     in window-local cells (feed_window).
//   - chrome actions come back as backend calls: a menu command -> activate_menu_item, a window's
//     close box -> close_window. Destroying a window waits for the next sync, which runs only
//     after the event that asked for it has finished, so no view is deleted under its own feet.

#include <algorithm> // min: a context popup kept on the desktop
#include <array>
#include <chrono>
#include <cstdlib>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/appearance.h> // UiLookSupport (ARIADNE_THEMES.md 5.1)
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/tvision_backend.h>
#include <map>
#include <string>
#include <vector>

#ifdef CVC_ARIADNE_TVISION
#include <ftxui/screen/terminal.hpp> // SetColorSupport: lay out at full colour; tvision quantizes

#define Uses_TApplication
#define Uses_TBackground
#define Uses_TClipboard
#define Uses_TDeskTop
#define Uses_TDrawBuffer
#define Uses_TEvent
#define Uses_TFrame
#define Uses_TKeys
#define Uses_TMenu
#define Uses_TMenuBar
#define Uses_TMenuBox
#define Uses_TMenuItem
#define Uses_TMenuPopup
#define Uses_TPalette
#define Uses_TProgram
#define Uses_TRect
#define Uses_TScrollBar
#define Uses_TStatusDef
#define Uses_TStatusItem
#define Uses_TStatusLine
#define Uses_TSubMenu
#define Uses_TView
#define Uses_TWindow
#include <tvision/tv.h>

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <dlfcn.h>
#include <sys/stat.h>
#endif
#endif

namespace cvc {
namespace ariadne {

TvisionBackend::TvisionBackend() : TvisionBackend(Options{}) {}

TvisionBackend::TvisionBackend(Options opts)
    : FtxuiBackend([&] {
        opts.hosted = true;
        opts.host_draws_context_menu = true; // a popup of tvision's own (Host::show_context)
        // Bodies at full colour: tvision draws each as the nearest the terminal has (§5.26).
        if (opts.palette == Options::Palette::Auto)
          opts.palette = Options::Palette::Rgb24;
        return opts;
      }()) {}

Capabilities TvisionBackend::capabilities() const {
  Capabilities c = FtxuiBackend::capabilities();
  c.windows = available(); // native movable / resizable / overlapping windows
  c.menubar = available();
  c.clipboard = available(); // TClipboard
  return c;
}

FtxuiBackend::RunExit TvisionBackend::run(Runtime &rt) { return run(rt, RunOptions{}); }

FtxuiBackend::RunExit TvisionBackend::run(Runtime &rt, const RunOptions &opts) {
  return run_desktop(rt, opts, [&] { rt.drain(); }, nullptr, nullptr);
}

FtxuiBackend::RunExit TvisionBackend::run(AppRuntime &app) { return run(app, RunOptions{}); }

FtxuiBackend::RunExit TvisionBackend::run(AppRuntime &app, const RunOptions &opts) {
  return run_desktop(
      app.runtime(), opts, [&] { app.drain(); }, [&] { return app.should_close(); },
      [&](const TermEvent &e) { forward_to_document(app, e); });
}

#ifdef CVC_ARIADNE_TVISION

namespace {

constexpr ushort cmAriMenuBase = 1000; // menu item k is command cmAriMenuBase + k
// The smallest window, frame included: room for its title and one row. (tvision's own is 16 x 6,
// which would leave a window that refits, or a drag, two rows taller than its content.)
constexpr TPoint kMinWindow{16, 4};

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
// tvision reads the terminal's description through ncurses. A cvcpkg prefix ships ncurses' own
// terminfo database (share/terminfo) beside libcvc, while the bundle's compiled-in search path
// names the builder's prefix, which no user machine has. So point ncurses at the database next to
// this library, ahead of the system's, unless the user already chose. The trailing ':' keeps
// ncurses' built-in search after it. Done here, not in a host, so every host (ari, arigl, cvcGL's
// ariadne_terminal) gets it.
void use_bundled_terminfo() {
  if (std::getenv("TERMINFO_DIRS"))
    return;
  Dl_info info;
  if (!dladdr(reinterpret_cast<const void *>(&use_bundled_terminfo), &info) || !info.dli_fname)
    return;
  const std::string lib = info.dli_fname;
  const std::size_t slash = lib.find_last_of('/');
  if (slash == std::string::npos)
    return;
  const std::string dir = lib.substr(0, slash) + "/../share/terminfo";
  struct stat st;
  if (stat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
    setenv("TERMINFO_DIRS", (dir + ":").c_str(), 0);
}
#endif

// ---- colour: the hosted cells carry SGR parameters; tvision wants TColor ------------------------

TColor sgr_color(const std::string &sgr, TColor fallback) {
  if (sgr.empty())
    return fallback;
  std::vector<int> v;
  std::size_t start = 0;
  while (start <= sgr.size()) {
    const std::size_t semi = sgr.find(';', start);
    v.push_back(std::atoi(sgr.substr(start, semi - start).c_str()));
    if (semi == std::string::npos)
      break;
    start = semi + 1;
  }
  if (v.size() >= 5 && (v[0] == 38 || v[0] == 48) && v[1] == 2)
    return TColorRGB(static_cast<uint8_t>(v[2]), static_cast<uint8_t>(v[3]),
                     static_cast<uint8_t>(v[4]));
  if (v.size() >= 3 && (v[0] == 38 || v[0] == 48) && v[1] == 5)
    return TColorXTerm(static_cast<uint8_t>(v[2]));
  const int c = v.empty() ? 0 : v[0];
  if (c >= 30 && c <= 37)
    return TColorXTerm(static_cast<uint8_t>(c - 30));
  if (c >= 90 && c <= 97)
    return TColorXTerm(static_cast<uint8_t>(c - 90 + 8));
  if (c >= 40 && c <= 47)
    return TColorXTerm(static_cast<uint8_t>(c - 40));
  if (c >= 100 && c <= 107)
    return TColorXTerm(static_cast<uint8_t>(c - 100 + 8));
  return fallback; // 39 / 49: the default
}

// ---- tvision input -> TermEvent -----------------------------------------------------------------

bool key_event(const KeyDownEvent &k, TermEvent &out) {
  const bool shift = (k.controlKeyState & kbShift) != 0;
  const bool ctrl = (k.controlKeyState & kbCtrlShift) != 0;
  const bool alt = (k.controlKeyState & kbAltShift) != 0;
  struct Named {
    ushort code;
    const char *name;
    bool shift, ctrl;
  };
  static const Named kNamed[] = {
      {kbTab, "Tab", false, false},        {kbShiftTab, "Tab", true, false},
      {kbEnter, "Return", false, false},   {kbEsc, "Escape", false, false},
      {kbBack, "Backspace", false, false}, {kbDel, "Delete", false, false},
      {kbIns, "Insert", false, false},     {kbLeft, "Left", false, false},
      {kbRight, "Right", false, false},    {kbUp, "Up", false, false},
      {kbDown, "Down", false, false},      {kbCtrlLeft, "Left", false, true},
      {kbCtrlRight, "Right", false, true}, {kbHome, "Home", false, false},
      {kbEnd, "End", false, false},        {kbPgUp, "PageUp", false, false},
      {kbPgDn, "PageDown", false, false},  {kbF1, "F1", false, false},
      {kbF2, "F2", false, false},          {kbF3, "F3", false, false},
      {kbF4, "F4", false, false},          {kbF5, "F5", false, false},
      {kbF7, "F7", false, false},          {kbF8, "F8", false, false},
      {kbF9, "F9", false, false},          {kbF11, "F11", false, false},
      {kbF12, "F12", false, false},        {kbShiftF10, "F10", true, false}, // §5.28 a menu
  };
  for (const Named &n : kNamed)
    if (k.keyCode == n.code) {
      out = TermEvent::key_event(n.name, n.shift || shift, n.ctrl || ctrl, alt);
      return true;
    }
  if (k.textLength > 0 && !ctrl && !alt) {
    out = TermEvent::text_event(std::string(k.getText()));
    return true;
  }
  const uchar c = k.charScan.charCode;
  if (ctrl && c >= 1 && c <= 26) {
    out = TermEvent::key_event(std::string(1, static_cast<char>('A' + c - 1)), shift, true, alt);
    return true;
  }
  return false;
}

struct Host;

// The interior of one window (or, for id "", the desktop background): draws the hosted cells and
// feeds input to the backend.
class ContentView : public TView {
public:
  ContentView(const TRect &r, Host &host, std::string id);
  void draw() override;
  void handleEvent(TEvent &ev) override;
  TPalette &getPalette() const override;
  // A turn of the wheel over this body (or its window's frame): up and down go to the backend,
  // which scrolls a text_view under the pointer or else the window; sideways moves the window's
  // horizontal scroll bar.
  void wheel(const TEvent &ev);
  // getPalette()'s answers (TVision hands out a mutable reference).
  mutable TPalette window_text_{"\x06\x07", 2};
  mutable TPalette desktop_text_{"\x01\x01", 2};
  std::string id;

private:
  Host &host_;
  bool drawing_ = false; // in draw(): a scroll bar shown or hidden from there redraws under it
  bool feed_mouse(TermEvent::Mouse kind, TPoint where, int button);
};

class ContentWindow;

// One of a window's scroll bars, on its frame where tvision's standardScrollBar puts them: set from
// the body's layout after each draw (FtxuiBackend::window_scroll), shown only while the body is
// larger than the window on its axis. Moved by the user (its arrows, a click in its track, a drag
// of its thumb), it scrolls the body (FtxuiBackend::scroll_window_to).
class HostScrollBar : public TScrollBar {
public:
  HostScrollBar(const TRect &r, ContentWindow &win) : TScrollBar(r), win_(win) {}
  void scrollDraw() override; // the value changed
  // Set from the layout: on, at `value` of 0 .. `max`, a page being `page` cells; or hidden.
  void set(bool on, int value, int max, int page);

private:
  ContentWindow &win_;
  bool quiet_ = false; // in set(): the layout moved it, not the user
};

class ContentWindow : public TWindow {
public:
  ContentWindow(const TRect &r, Host &host, const std::string &id, const std::string &title,
                bool closable, bool resizable)
      : TWindowInit(&TWindow::initFrame), TWindow(r, title, wnNoNumber), id(id), host_(host) {
    // `resizable: false`: no corner to drag, and Ctrl-F5 only moves it (the zoom box still fills
    // the desktop).
    flags = wfMove | (resizable ? wfGrow : 0) | wfZoom | (closable ? wfClose : 0);
    options |= ofFirstClick; // the click that raises a window also reaches the widget under it
    TRect inner = getExtent();
    inner.grow(-1, -1);
    content = new ContentView(inner, host, id);
    content->growMode = gfGrowHiX | gfGrowHiY;
    insert(content);
    // In front of the content, over the frame's right column and bottom row (standardScrollBar's
    // places), hidden until the body is larger than the window.
    const TRect e = getExtent();
    vbar = new HostScrollBar(TRect(e.b.x - 1, e.a.y + 1, e.b.x, e.b.y - 1), *this);
    hbar = new HostScrollBar(TRect(e.a.x + 2, e.b.y - 1, e.b.x - 2, e.b.y), *this);
    for (HostScrollBar *b : {vbar, hbar}) {
      b->hide();
      insert(b);
    }
  }
  void close() override; // the close box: the document decides (tree.<id>.open)
  // tvision hands a turn of the wheel to every window, front to back, wherever the pointer is
  // (evMouseWheel is neither positional nor focused), and a scroll bar takes it from anywhere. So
  // the first window under the pointer takes it here, for its body, and no other window sees it.
  void handleEvent(TEvent &ev) override {
    if (ev.what == evMouseWheel) {
      if (mouseInView(ev.mouse.where)) {
        content->wheel(ev);
        clearEvent(ev);
      }
      return;
    }
    TWindow::handleEvent(ev);
  }
  // The scroll bars, from the body's layout render_window just made.
  void update_bars();
  // A scroll bar moved: the body shows from where the two bars say.
  void bars_moved();
  // How the user moves and resizes a window: a drag of its frame (the corner resizes), the
  // keyboard's Ctrl-F5, the zoom box. A size they leave it at is theirs.
  void dragView(TEvent &ev, uchar mode, TRect &limits, TPoint minSize, TPoint maxSize) override {
    const TPoint before = size;
    TWindow::dragView(ev, mode, limits, minSize, maxSize);
    if (size != before)
      user_sized = true;
  }
  void zoom() override {
    TWindow::zoom();
    user_sized = true;
  }
  void sizeLimits(TPoint &min, TPoint &max) override {
    TWindow::sizeLimits(min, max);
    min = kMinWindow;
  }
  ContentView *content = nullptr;
  HostScrollBar *vbar = nullptr, *hbar = nullptr;
  std::string id;
  std::string shown_title;
  // Until the user resizes it, the host sizes the window on every walk, as the FTXUI loop does
  // (ARIADNE.md §5.8): the document's size where it gave one, else the content's. Only the user's
  // own resize stops that, never a size tvision or the host gave it (a refit, or the windows
  // scaling with the desktop when the terminal resizes), so a window that closes and opens again
  // fits what it shows then.
  bool user_sized = false;

private:
  Host &host_;
};

// The menu bar knows when it is executing, so a rebuild never swaps the menu out from under it.
class HostMenuBar : public TMenuBar {
public:
  HostMenuBar(const TRect &r, TMenu *m) : TMenuBar(r, m) {}
  ushort execute() override {
    ++executing;
    const ushort r = TMenuBar::execute();
    --executing;
    return r;
  }
  void replace(TMenu *m) {
    TMenu *old = menu;
    menu = m;
    delete old;
    drawView();
  }
  int executing = 0;
};

class HostStatusLine : public TStatusLine {
public:
  HostStatusLine(const TRect &r, TStatusDef &d) : TStatusLine(r, d) {}
  const char *hint(ushort) override { return tip.c_str(); } // the focused widget's tooltip
  // The columns the hint has after the items, as TStatusLine::drawSelect lays them out.
  int hint_cols() const {
    int i = 0;
    for (const TStatusItem *t = items; t; t = t->next)
      if (t->text)
        i += cstrlen(t->text) + 2;
    return size.x - i - 2;
  }
  std::string tip;
};

// §10.2 a tooltip too long for the status line: word-wrapped to the screen's columns
// (FtxuiBackend::tooltip_rows) on the rows just above the line, in its colours, at most half the
// screen. A tooltip with options is drawn there too, from the cells FTXUI renders for it
// (FtxuiBackend::render_tooltip): its colours, frame and picture. It takes no input: the pointer's
// events go on to what is under it.
class TipView : public TView {
public:
  explicit TipView(const TRect &r) : TView(r) {}
  void draw() override {
    const TColorAttr c = TProgram::statusLine ? TProgram::statusLine->getColor(1) : getColor(1);
    for (int y = 0; y < size.y; ++y) {
      TDrawBuffer b;
      b.moveChar(0, ' ', c, static_cast<ushort>(size.x));
      if (!cells.empty()) {
        if (y < static_cast<int>(cells.size()))
          draw_cells(b, cells[static_cast<std::size_t>(y)], c);
      } else if (y < static_cast<int>(rows.size())) {
        b.moveStr(1, rows[static_cast<std::size_t>(y)], c);
      }
      writeLine(0, static_cast<short>(y), static_cast<short>(size.x), 1, b);
    }
  }
  void handleEvent(TEvent &ev) override {
    if (!(ev.what & positionalEvents) || !owner)
      return;
    hide(); // out of the way, so the group finds the view under the pointer
    owner->TGroup::handleEvent(ev);
    if (shown()) // still wanted (the event may have changed the focus)
      show();
  }
  bool shown() const { return !rows.empty() || !cells.empty(); }
  std::vector<std::string> rows; // empty while hidden or drawn from cells
  std::string text;              // what they wrap
  TermRows cells;                // a tooltip with options' cells, else empty

private:
  // One row of cells in their colours over the status line's (`normal`), as ContentView draws a
  // window's: a wide glyph is drawn whole across the cells after it, which are empty.
  void draw_cells(TDrawBuffer &b, const std::vector<TermCell> &row, TColorAttr normal) {
    for (int x = 0; x < size.x && x < static_cast<int>(row.size()); ++x) {
      const TermCell &t = row[static_cast<std::size_t>(x)];
      if (t.ch.empty())
        continue;
      TColor fg = sgr_color(t.fg, normal.getForeground());
      TColor bg = sgr_color(t.bg, normal.getBackground());
      if (t.inverted)
        std::swap(fg, bg);
      const ushort style =
          (t.bold ? slBold : 0) | (t.italic ? slItalic : 0) | (t.underlined ? slUnderline : 0);
      int n = 1;
      while (x + n < size.x && x + n < static_cast<int>(row.size()) &&
             row[static_cast<std::size_t>(x + n)].ch.empty())
        ++n;
      b.moveStr(static_cast<ushort>(x), t.ch, TColorAttr(fg, bg, style), static_cast<ushort>(n));
    }
  }
};

// §5.22 the tray, over the right end of the menu bar's row, where tvision's own demo puts its
// clock: the document's tray icons (FtxuiBackend::hosted_tray). The ones with no room go in a »
// menu at its left end. A click on a button activates it; on a menu, opens it as a popup under it.
// The pointer resting on an icon shows its tooltip in the status line.
class TrayView : public TView {
public:
  TrayView(const TRect &r, Host &host) : TView(r), host_(host) {}
  void draw() override;
  void handleEvent(TEvent &ev) override;
  static int width(const FtxuiBackend::HostedTrayIcon &t) {
    return 1 + strwidth(t.glyph) + strwidth(t.badge) + 1;
  }
  // The icon under `global` (a screen point), or null.
  const FtxuiBackend::HostedTrayIcon *at(TPoint global); // makeLocal is not const

  std::vector<FtxuiBackend::HostedTrayIcon> shown;  // left to right, the overflow icon first
  std::vector<FtxuiBackend::HostedTrayIcon> hidden; // in the overflow icon's menu

private:
  Host &host_;
};
constexpr const char *kTrayMore = "##tray.more"; // the overflow icon's id
constexpr ushort cmAriTrayBase = 30000;          // tray popup item k: cmAriTrayBase + k
constexpr ushort cmAriContextBase = 40000;       // context menu item k: cmAriContextBase + k

// §5.28 / §5.30 a context menu's popup: tvision's TMenuPopup, except that one a key opened has its
// first entry lit, as the terminal backend's list has, so Enter picks it at once (tvision's own
// popups light nothing until an arrow key).
class ContextPopup : public TMenuPopup {
public:
  ContextPopup(const TRect &r, TMenu *m, bool lit) : TMenuPopup(r, m), lit_(lit) {}
  ushort execute() override {
    menu->deflt = nullptr;
    if (lit_)
      for (TMenuItem *i = menu->items; i; i = i->next)
        if (i->name && !i->disabled) {
          menu->deflt = i;
          break;
        }
    return TMenuBox::execute(); // TMenuView's loop, past TMenuPopup's unlit start
  }

private:
  bool lit_;
};

// popupMenu with a ContextPopup: placed as tvision places its popups (below `where`, absolute, kept
// inside the desktop's bottom right), run, disposed. Owns `items`. Returns the command chosen, 0
// for none.
ushort context_popup(TPoint where, TMenuItem &items, bool lit) {
  TGroup *app = TProgram::application;
  if (!app)
    return 0;
  const TPoint p = app->makeLocal(where);
  auto *popup = new ContextPopup(TRect(p, p), new TMenu(items), lit);
  TRect r = popup->getBounds();
  const TPoint d = app->size - p;
  r.move(std::min(popup->size.x, d.x), std::min(popup->size.y + 1, d.y));
  if (r.contains(p) && r.b.y - r.a.y < p.y)
    r.move(0, -(r.b.y - p.y));
  popup->setBounds(r);
  const ushort res = app->execView(popup);
  TObject::destroy(popup); // and its menu, the items with it
  return res;
}

class App : public TApplication {
public:
  explicit App(Host &host)
      : TProgInit(&App::initStatusLine, &App::initMenuBar, &TApplication::initDeskTop),
        host_(host) {}
  static TMenuBar *initMenuBar(TRect r) {
    r.b.y = r.a.y + 1;
    return new HostMenuBar(r, new TMenu());
  }
  static TStatusLine *initStatusLine(TRect r) {
    r.a.y = r.b.y - 1;
    return new HostStatusLine(r, *new TStatusDef(0, 0xFFFF) +
                                     *new TStatusItem("~F10~ Menu", kbF10, cmMenu) +
                                     *new TStatusItem("~F6~ Next", kbF6, cmNext) +
                                     *new TStatusItem("~Alt-X~ Exit", kbAltX, cmQuit) +
                                     // unlabelled, as in tvision's own status line: Ctrl-F5
                                     // moves / resizes the window from the keyboard
                                     *new TStatusItem(TStringView(), kbCtrlF5, cmResize));
  }
  void getEvent(TEvent &ev) override;
  void handleEvent(TEvent &ev) override;
  void idle() override;
  // docs/roadmap/ARIADNE_THEMES.md 5.5: the look's palette under `terminal: theme`, else
  // tvision's own (its colour or monochrome one).
  TPalette &getPalette() const override;

private:
  Host &host_;
  mutable TPalette themed_{"", 0};
  mutable long themed_serial_ = -1; // the look themed_ was built from
  long drawn_serial_ = 0;           // the look the desktop was last drawn with
};

struct Host {
  TvisionBackend &be;
  Runtime &rt;
  const FtxuiBackend::RunOptions &opts;
  const std::function<void()> &drain;
  const std::function<bool()> &should_close;
  const std::function<void(const TermEvent &)> &unhandled;

  FtxuiBackend::RunExit result;
  std::map<std::string, ContentWindow *> windows;
  ContentView *background = nullptr;
  std::vector<std::string> menu_items; // command cmAriMenuBase + k -> item id
  std::string menu_signature;
  TrayView *tray = nullptr; // §5.22, made at the first sync with a tray
  // §10.2 a tooltip too long for the status line, made for the first one
  TipView *tip_view = nullptr;
  TPoint mouse{-1, -1};     // where the pointer last was (screen), for the tray's tooltip
  bool dirty = true; // a sync is due (after input, or the redraw tick)
  // §5.28 / §5.30 the context menu last shown (FtxuiBackend::HostedContextMenu::serial), whether
  // its popup is up now (its own event loop runs then; the redraw tick still syncs).
  long context_shown = 0;
  bool in_context = false;
  // ARIADNE_SHELL_SH20.md 5.4 the main view has the focus: tell_focus reports no window. Set by the
  // Runtime's ask (take_main_view_focus) and by a press on the bare desktop; cleared as tvision
  // selects a window (a click on one, a raise's select(), its own reselection).
  bool main_focus = false;
  TView *seen_current = nullptr;
  std::chrono::steady_clock::time_point last_sync{};
  std::chrono::steady_clock::time_point burst_start{};
  int burst = 0;

  // Interrupt keys are signals, as in the FTXUI loop: the document's on_signal: decides, else they
  // end the run; three Ctrl-Cs in two seconds always do.
  void interrupt(const char *signal) {
    const auto now = std::chrono::steady_clock::now();
    if (now - burst_start > std::chrono::seconds(2)) {
      burst_start = now;
      burst = 0;
    }
    if (++burst >= 3 || !rt.post_signal(signal, "terminal"))
      quit(signal, false);
  }

  void quit(const std::string &signal, bool from_os) {
    if (result.signal.empty() && !signal.empty())
      result = FtxuiBackend::RunExit{signal, from_os};
    TProgram::application->endModal(cmQuit);
  }

  bool feed(const std::string &id, const TermEvent &e) {
    // While the Keys window waits for a key, every key is the document's, as in the FTXUI loop
    // (FtxuiBackend::route): Tab, the arrows and Return would otherwise move the body's focus.
    if (e.kind != TermEvent::Kind::Mouse && unhandled && rt.key_capture_pending()) {
      unhandled(e);
      dirty = true;
      return true;
    }
    tell_focus();
    bool used = be.feed_window(rt, id, e);
    if (used)
      be.post_taken(rt, e); // never the document's; a mounted application's, if it holds it
    if (!used && id.empty() && opts.background_input && opts.background_input(e))
      used = true; // e.g. cvcGL's TerminalScene steering its camera from the desktop
    if (!used && unhandled)
      unhandled(e);
    dirty = true;
    return used;
  }

  // ARIADNE_SHELL.md 4.6 the window the keyboard focus is in (the desktop's current one) and the
  // one under the pointer (the frontmost holding it), for the backend to report as ImGui does.
  void tell_focus() {
    TDeskTop *desk = TProgram::deskTop;
    std::string focused, hovered;
    if (desk->current != seen_current) { // tvision selected another window
      seen_current = desk->current;
      if (dynamic_cast<ContentWindow *>(desk->current))
        main_focus = false;
    }
    if (auto *w = dynamic_cast<ContentWindow *>(desk->current); w && !main_focus)
      focused = w->id;
    const TPoint at = desk->makeLocal(mouse);
    for (TView *v = desk->first(); v && hovered.empty(); v = v->nextView())
      if (auto *w = dynamic_cast<ContentWindow *>(v);
          w && (v->state & sfVisible) && v->getBounds().contains(at))
        hovered = w->id;
    be.set_window_focus(focused, hovered);
  }

  void activate(ushort command) {
    const std::size_t k = command - cmAriMenuBase;
    if (k < menu_items.size())
      be.activate_menu_item(rt, menu_items[k]);
    dirty = true;
  }

  void close(const std::string &id) {
    be.close_window(rt, id); // the window goes in the next sync, when the document drops it
    dirty = true;
  }

  // Of the windows `ids`, the one furthest back on the desktop: null when none is there.
  TView *furthest_back(const std::vector<std::string> &ids) {
    TView *back = nullptr;
    for (TView *v = TProgram::deskTop->first(); v != nullptr; v = v->nextView()) // front to back
      for (const std::string &id : ids)
        if (const auto w = windows.find(id); w != windows.end() && w->second == v)
          back = v;
    return back;
  }

  // One walk, then make the desktop match it. `may_popup`: after an event, where a context menu
  // the event opened is shown (show_context); not from the idle tick.
  void sync(bool may_popup = false) {
    TDeskTop *desk = TProgram::deskTop;
    // Report the windows' current bounds first, so a move / resize persists in this walk. Only
    // the user's size is the window's own (FtxuiBackend::set_window_geometry).
    for (auto &[id, w] : windows)
      be.set_window_geometry(id, w->origin.x, w->origin.y, w->size.x, w->size.y, w->user_sized);
    be.set_screen_size(desk->size.x, desk->size.y);
    tell_focus();
    rt.render();
    if (be.take_main_view_focus()) // SH20 the Runtime gave the main view the focus
      main_focus = true;
    dirty = false;
    last_sync = std::chrono::steady_clock::now();

    std::map<std::string, bool> seen;
    for (const FtxuiBackend::HostedWindow &hw : be.hosted_windows()) {
      seen[hw.id] = true;
      auto it = windows.find(hw.id);
      // Its outer size on this desktop, per axis: the user's or the document's (hw.w / hw.h),
      // else its body's natural size plus the frame.
      const TPoint want{
          std::max<int>(kMinWindow.x, std::min(hw.w > 0 ? hw.w : hw.content_w + 2, desk->size.x)),
          std::max<int>(kMinWindow.y, std::min(hw.h > 0 ? hw.h : hw.content_h + 2, desk->size.y))};
      if (it == windows.end()) {
        TRect r(hw.x, hw.y, hw.x + want.x, hw.y + want.y);
        auto *win = new ContentWindow(r, *this, hw.id, hw.title, hw.closable, hw.resizable);
        win->shown_title = hw.title;
        win->user_sized = hw.user_sized; // reopened after the user resized it: still theirs
        if (TView *const over = furthest_back(hw.behind)) // behind it: before the next one down
          desk->insertBefore(win, over->nextView());
        else
          desk->insert(win);
        it = windows.emplace(hw.id, win).first;
      } else if (ContentWindow *win = it->second;
                 !win->user_sized && !(win->state & sfDragging) && want != win->size) {
        // (Not while the user drags it: tvision's drag loop runs this sync between moves.)
        TRect r(win->origin.x, win->origin.y, win->origin.x + want.x, win->origin.y + want.y);
        win->locate(r);
      }
      if (hw.raise) { // picked in the Windows menu, or raised by the document (tree.<id>.raise)
        it->second->select();
        main_focus = false;
      }
      if (ContentWindow *win = it->second; ((win->flags & wfGrow) != 0) != hw.resizable) {
        win->flags ^= wfGrow; // a new document made it resizable, or not
        win->frame->drawView();
      }
      if (it->second->shown_title != hw.title) {
        ContentWindow *win = it->second;
        delete[] const_cast<char *>(win->title);
        win->title = newStr(hw.title);
        win->shown_title = hw.title;
        win->frame->drawView();
      }
    }
    TView *const current_was = desk->current;
    for (auto it = windows.begin(); it != windows.end();) {
      if (seen.count(it->first)) {
        ++it;
        continue;
      }
      TObject::destroy(it->second); // the document stopped drawing it (e.g. closed)
      it = windows.erase(it);
    }
    // SH20 F4a the current window went and tvision selected another: its pick, not the user's. No
    // window is reported until the Runtime's successor is raised (or the main view kept).
    if (desk->current != current_was) {
      seen_current = desk->current;
      main_focus = true;
    }

    // Widgets outside every window live on a view just in front of the desktop's background.
    if (be.hosted_root() && !background) {
      background = new ContentView(desk->getExtent(), *this, "");
      background->growMode = gfGrowHiX | gfGrowHiY;
      desk->insert(background);
      if (desk->background) // just in front of tvision's own backdrop: behind every window
        background->putInFrontOf(desk->background);
    } else if (!be.hosted_root() && background) {
      TObject::destroy(background);
      background = nullptr;
    }

    sync_menus();
    sync_tray();
    if (auto *status = dynamic_cast<HostStatusLine *>(TProgram::statusLine)) {
      std::string tip = opts.notice ? opts.notice() : std::string(); // a warning, while recent
      if (tip.empty() && tray && (tray->state & sfVisible))
        if (const FtxuiBackend::HostedTrayIcon *t = tray->at(mouse))
          tip = t->tooltip; // the tray icon under the pointer
      // §10.2 whether it is a widget's tooltip with options
      bool styled = false;
      if (tip.empty()) {
        tip = be.tooltip();
        styled = be.tooltip_styled();
      }
      // §10.2 one that does not fit the line goes above it, wrapped, and the line shows none; so
      // does one with options, drawn as they say.
      const bool fits = !styled && tip.find('\n') == std::string::npos &&
                        static_cast<int>(strwidth(tip.c_str())) <= status->hint_cols();
      if ((fits ? tip : std::string()) != status->tip) {
        status->tip = fits ? tip : std::string();
        status->drawView();
      }
      sync_tip(fits ? std::string() : tip, styled);
    }
    for (auto &[id, w] : windows)
      w->content->drawView();
    if (background)
      background->drawView();
    if (may_popup && !in_context)
      show_context();
  }

  // §5.28 / §5.30 a context menu the last walk opened, as a popup of tvision's own at the cell it
  // hangs from in its window (not inside the window's body, which a short window would cut off):
  // its entries, the leaf's own and the document's items, worked by tvision (the arrows, Enter,
  // Esc, the mouse). The entry chosen, or none, goes back to the backend.
  void show_context() {
    const FtxuiBackend::HostedContextMenu cm = be.hosted_context_menu();
    if (!cm.open || cm.serial == context_shown)
      return;
    context_shown = cm.serial;
    std::vector<std::string> ids;
    TMenuItem *first = nullptr, **next = &first;
    std::size_t k = 0;
    menu_items_of(cm.items, k, 0, cmAriContextBase, ids, next);
    if (!first) {
      be.pick_context_entry(rt, "");
      return;
    }
    TView *body = background;
    if (!cm.win.empty()) {
      const auto w = windows.find(cm.win);
      body = w != windows.end() ? w->second->content : nullptr;
    }
    const TPoint where = body ? body->makeGlobal(TPoint{cm.x, cm.y}) : TPoint{cm.x, cm.y};
    in_context = true;
    const ushort c = context_popup(where, *first, cm.by_key);
    in_context = false;
    const bool picked =
        c >= cmAriContextBase && static_cast<std::size_t>(c - cmAriContextBase) < ids.size();
    be.pick_context_entry(rt, picked ? ids[c - cmAriContextBase] : std::string());
    dirty = true;
  }

  void sync_menus() {
    auto *bar = dynamic_cast<HostMenuBar *>(TProgram::menuBar);
    if (!bar || bar->executing)
      return;
    const std::vector<FtxuiBackend::HostedMenu> menus = be.hosted_menus();
    std::string sig;
    for (const auto &m : menus) {
      sig += m.label + (m.attention ? "!" : "") + '\x1f';
      for (const auto &i : m.items)
        sig += i.id + (i.checked ? "+" : "-") + std::to_string(i.depth) + i.label + '\x1e';
    }
    if (sig == menu_signature)
      return;
    menu_signature = sig;
    menu_items.clear();
    TMenuItem *first = nullptr, **next = &first;
    for (const auto &m : menus) {
      // Alt and the title's first letter opens it; a title that starts with a symbol (the
      // collapsed bar's, §5.23) has no such key.
      const unsigned char c0 = m.label.empty() ? 0 : static_cast<unsigned char>(m.label[0]);
      const char hot = c0 >= 0x80 ? 0 : static_cast<char>(std::toupper(c0));
      // SH20 F2 an application waiting for the focus: the mark after its title.
      const std::string mark = !m.attention          ? std::string()
                               : be.unicode_glyphs() ? " \xE2\x80\xA2"
                                                     : " *";
      auto *sub = new TSubMenu(
          (hot ? "~" + m.label.substr(0, 1) + "~" + m.label.substr(1) : m.label) + mark,
          hot ? TKey(hot, kbAltShift) : TKey(kbNoKey));
      TMenuItem **inner = &sub->subMenu->items;
      std::size_t k = 0;
      menu_items_of(m.items, k, 0, cmAriMenuBase, menu_items, inner);
      *next = sub;
      next = &sub->next;
    }
    bar->replace(first ? new TMenu(*first) : new TMenu());
  }

  // §5.22 lay the tray out over the menu bar's right end: as many of its last icons as fit beside
  // the bar's menus, the rest in a » icon at its left end. The menus never yield.
  void sync_tray() {
    TMenuBar *bar = TProgram::menuBar;
    if (!bar)
      return;
    std::vector<FtxuiBackend::HostedTrayIcon> icons = be.hosted_tray();
    if (icons.empty() && !tray)
      return;
    int used = 1; // TMenuBar draws " Title " from its second column
    for (const FtxuiBackend::HostedMenu &m : be.hosted_menus())
      used += strwidth(m.label) + 2 + (m.attention ? 2 : 0);
    const int room = bar->size.x - used - 1;
    const int n = static_cast<int>(icons.size());
    int fit = 0, w = 0;
    while (fit < n && w + TrayView::width(icons[n - 1 - fit]) <= room)
      w += TrayView::width(icons[n - 1 - fit++]);
    std::vector<FtxuiBackend::HostedTrayIcon> shown, hidden;
    if (fit < n) {
      FtxuiBackend::HostedTrayIcon more;
      more.id = kTrayMore;
      more.glyph = be.unicode_glyphs() ? "\xC2\xBB" : ">>";
      more.menu = true;
      long count = 0;
      while (fit > 0 && w + TrayView::width(more) + 2 > room)
        w -= TrayView::width(icons[n - fit--]);
      for (int k = 0; k < n - fit; ++k) {
        more.tone = std::max(more.tone, icons[k].tone);
        try {
          count += icons[k].badge.empty() ? 0 : std::stol(icons[k].badge);
        } catch (const std::exception &) {
          ++count; // a badge that is not a number counts once
        }
        hidden.push_back(icons[k]);
      }
      if (count > 0)
        more.badge = std::to_string(count);
      more.tooltip = std::to_string(n - fit) + " more";
      if (w + TrayView::width(more) <= room) {
        w += TrayView::width(more);
        shown.push_back(std::move(more));
      } else {
        w = 0; // not even the overflow icon fits: no tray
        fit = 0;
        hidden.clear();
      }
    }
    for (int k = n - fit; k < n && w > 0; ++k)
      shown.push_back(icons[k]);
    if (!tray) {
      tray = new TrayView(TRect(0, 0, 1, 1), *this);
      TProgram::application->insert(tray); // after the menu bar: drawn over its right end
    }
    tray->shown = std::move(shown);
    tray->hidden = std::move(hidden);
    if (w <= 0) {
      tray->hide();
      return;
    }
    const TRect r(bar->origin.x + bar->size.x - w, bar->origin.y, bar->origin.x + bar->size.x,
                  bar->origin.y + 1);
    if (r != tray->getBounds())
      tray->changeBounds(r);
    tray->show();
    tray->drawView();
  }

  // §10.2 the tooltip too long for the status line (empty: none), on the rows above it; or, when
  // `styled`, the widget's tooltip with options, from its cells (render_tooltip), as wide as they.
  void sync_tip(const std::string &text, bool styled = false) {
    const TStatusLine *line = TProgram::statusLine;
    const auto hide_tip = [&] {
      if (tip_view && tip_view->shown()) {
        tip_view->rows.clear();
        tip_view->text.clear();
        tip_view->cells.clear();
        tip_view->hide();
      }
    };
    if ((text.empty() && !styled) || !line) {
      hide_tip();
      return;
    }
    const int cols = line->size.x;
    const int most = std::max(1, std::min(TProgram::application->size.y / 2, line->origin.y - 1));
    if (!tip_view) {
      tip_view = new TipView(TRect(0, 0, 1, 1));
      TProgram::application->insert(tip_view); // over the desktop's windows
    }
    int n = 0, w = cols;
    if (styled) { // drawn again each sync: its colours and picture may follow state
      tip_view->cells = be.render_tooltip(cols, most);
      tip_view->rows.clear();
      tip_view->text.clear();
      if (tip_view->cells.empty()) {
        hide_tip();
        return;
      }
      n = static_cast<int>(tip_view->cells.size());
      w = static_cast<int>(tip_view->cells.front().size());
    } else {
      if (tip_view->text == text && !tip_view->rows.empty() && tip_view->cells.empty() &&
          tip_view->size.x == cols)
        return;
      tip_view->cells.clear();
      tip_view->text = text;
      tip_view->rows = FtxuiBackend::tooltip_rows(text, std::max(1, cols - 2), most,
                                                  be.unicode_glyphs() ? "\xE2\x80\xA6" : "...");
      n = static_cast<int>(tip_view->rows.size());
    }
    const TRect r(line->origin.x, line->origin.y - n, line->origin.x + w, line->origin.y);
    if (r != tip_view->getBounds())
      tip_view->changeBounds(r);
    tip_view->show();
    tip_view->drawView();
  }

  // The menu items from items[k] on that are `depth` submenus deep, each picked item's command
  // `base` + its index in `ids`; a submenu's title takes the deeper items after it as its own.
  static void menu_items_of(const std::vector<FtxuiBackend::HostedMenuItem> &items, std::size_t &k,
                            int depth, int base, std::vector<std::string> &ids, TMenuItem **&next) {
    while (k < items.size() && items[k].depth >= depth) {
      const FtxuiBackend::HostedMenuItem &i = items[k++];
      if (i.depth > depth) // under a title it was never given: skipped
        continue;
      if (i.separator) {
        *next = &newLine();
      } else if (i.submenu) {
        auto *sub = new TSubMenu(i.label, kbNoKey);
        TMenuItem **inner = &sub->subMenu->items;
        menu_items_of(items, k, depth + 1, base, ids, inner);
        *next = sub;
      } else {
        const std::string label = (i.toggle ? (i.checked ? "[x] " : "[ ] ") : "") + i.label;
        // SH19c its shortcut, right-aligned as tvision shows a key (it is the document's to act
        // on, not tvision's: kbNoKey)
        *next = new TMenuItem(label, static_cast<ushort>(base + ids.size()), kbNoKey, hcNoContext,
                              i.shortcut);
        (*next)->disabled = i.disabled;
        ids.push_back(i.id);
      }
      next = &(*next)->next;
    }
  }

  // A popup menu's items for `items`, each item's command cmAriTrayBase + its index in `ids`.
  static void tray_items(const std::vector<FtxuiBackend::HostedMenuItem> &items,
                         std::vector<std::string> &ids, TMenuItem **&next) {
    std::size_t k = 0;
    menu_items_of(items, k, 0, cmAriTrayBase, ids, next);
  }

  // A click on tray icon `t`: a button activates; a menu (or the overflow icon) opens as a popup
  // at `where`, under the icon, and the item picked from it activates.
  void tray_click(const FtxuiBackend::HostedTrayIcon &t, TPoint where) {
    if (!t.menu) {
      be.activate_menu_item(rt, t.id);
      dirty = true;
      return;
    }
    std::vector<std::string> ids;
    TMenuItem *first = nullptr, **next = &first;
    if (t.id == kTrayMore) {
      for (const FtxuiBackend::HostedTrayIcon &h : tray->hidden) {
        std::string label = h.glyph;
        if (!h.badge.empty())
          label += " " + h.badge;
        if (!h.tooltip.empty())
          label += "  " + h.tooltip;
        if (h.menu) {
          auto *sub = new TSubMenu(label, kbNoKey);
          TMenuItem **inner = &sub->subMenu->items;
          tray_items(h.items, ids, inner);
          *next = sub;
        } else {
          *next = new TMenuItem(label, static_cast<ushort>(cmAriTrayBase + ids.size()), kbNoKey);
          ids.push_back(h.id);
        }
        next = &(*next)->next;
      }
    } else {
      tray_items(t.items, ids, next);
    }
    if (!first)
      return;
    // popupMenu owns the items it is given: it builds its menu from them and frees them after.
    const ushort c = popupMenu(where, *first, nullptr);
    if (c >= cmAriTrayBase && static_cast<std::size_t>(c - cmAriTrayBase) < ids.size())
      be.activate_menu_item(rt, ids[c - cmAriTrayBase]);
    dirty = true;
  }
};

const FtxuiBackend::HostedTrayIcon *TrayView::at(TPoint global) {
  const TPoint p = makeLocal(global);
  if (p.y != 0 || p.x < 0 || p.x >= size.x)
    return nullptr;
  int x = 0;
  for (const FtxuiBackend::HostedTrayIcon &t : shown) {
    const int w = width(t);
    if (p.x < x + w)
      return &t;
    x += w;
  }
  return nullptr;
}

// docs/roadmap/ARIADNE_THEMES.md 5.5: whether the desktop draws with the look's roles (`terminal:
// theme`, on a terminal with colour) or tvision's own palette.
bool themed(const TvisionBackend &be) {
  return be.ui_look().terminal_theme && TProgram::appPalette != apMonochrome;
}

TColor role_rgb(const UiLook &look, UiRole r) {
  const UiColor c = ui_opaque_roles(look.roles)[static_cast<std::size_t>(r)];
  return TColorRGB(c.r, c.g, c.b);
}

// 5.5: tvision's application palette from the look's roles, in RGB; tvision draws each as the
// nearest the terminal has.
TPalette theme_app_palette(const UiLook &look) {
  const TvisionBackend::PaletteRoles roles = TvisionBackend::app_palette_roles();
  std::array<TColorAttr, 135> p{};
  for (std::size_t i = 0; i < p.size(); ++i)
    p[i] = TColorAttr(role_rgb(look, roles[i].first), role_rgb(look, roles[i].second));
  return TPalette(p.data(), static_cast<ushort>(p.size()));
}

void TrayView::draw() {
  const TColorAttr normal = TProgram::menuBar ? TProgram::menuBar->getColor(1) : getColor(1);
  TDrawBuffer b;
  b.moveChar(0, ' ', normal, size.x);
  int x = 0;
  for (const FtxuiBackend::HostedTrayIcon &t : shown) {
    b.moveStr(static_cast<ushort>(x + 1), t.glyph, normal);
    x += 1 + strwidth(t.glyph);
    if (!t.badge.empty()) {
      // The tones (5.5): the look's under `terminal: theme`, tvision's BIOS colours under `own`.
      const UiLook &look = host_.be.ui_look();
      const bool th = themed(host_.be);
      const auto tone = [&](UiRole fg, UiRole bg, int bfg, int bbg) {
        return th ? TColorAttr(role_rgb(look, fg), role_rgb(look, bg), slBold)
                  : TColorAttr(TColorBIOS(static_cast<uchar>(bfg)),
                               TColorBIOS(static_cast<uchar>(bbg)), slBold);
      };
      const TColorAttr badge = t.tone >= 2   ? tone(UiRole::on_error, UiRole::error, 0xF, 0x4)
                               : t.tone == 1 ? tone(UiRole::on_warning, UiRole::warning, 0x0, 0xE)
                                             : tone(UiRole::on_info, UiRole::info, 0xF, 0x1);
      b.moveStr(static_cast<ushort>(x), t.badge, badge);
      x += strwidth(t.badge);
    }
    x += 1;
  }
  writeLine(0, 0, static_cast<short>(size.x), 1, b);
}

void TrayView::handleEvent(TEvent &ev) {
  TView::handleEvent(ev);
  if (ev.what != evMouseDown)
    return;
  int x = 0;
  const TPoint p = makeLocal(ev.mouse.where);
  for (const FtxuiBackend::HostedTrayIcon &t : shown) {
    const int w = width(t);
    if (p.x >= x && p.x < x + w) {
      const FtxuiBackend::HostedTrayIcon icon = t; // the click's sync may replace `shown`
      host_.tray_click(icon, TPoint{ev.mouse.where.x - p.x + x, ev.mouse.where.y + 1});
      break;
    }
    x += w;
  }
  clearEvent(ev);
}

ContentView::ContentView(const TRect &r, Host &host, std::string id)
    : TView(r), id(std::move(id)), host_(host) {
  options |= ofSelectable | ofFirstClick;
  eventMask |= evMouseMove | evMouseAuto | evMouseUp | evMouseWheel;
}

TPalette &ContentView::getPalette() const {
  // Inside a window: its scroller text colours (TWindow palette entries 6-7), like TScroller.
  return id.empty() ? desktop_text_ : window_text_;
}

void ContentView::draw() {
  const TColorAttr normal = getColor(1);
  const TermRows rows = host_.be.render_window(id, size.x, size.y);
  const bool outer = !drawing_;
  drawing_ = true;
  for (int y = 0; y < size.y; ++y) {
    TDrawBuffer b;
    b.moveChar(0, ' ', normal, size.x);
    if (y < static_cast<int>(rows.size())) {
      const std::vector<TermCell> &row = rows[static_cast<std::size_t>(y)];
      for (int x = 0; x < size.x && x < static_cast<int>(row.size()); ++x) {
        const TermCell &c = row[static_cast<std::size_t>(x)];
        if (c.ch.empty())
          continue; // the second half of a wide glyph
        TColor fg = sgr_color(c.fg, normal.getForeground());
        TColor bg = sgr_color(c.bg, normal.getBackground());
        if (c.inverted)
          std::swap(fg, bg);
        const ushort style =
            (c.bold ? slBold : 0) | (c.italic ? slItalic : 0) | (c.underlined ? slUnderline : 0);
        // A cell holds a grapheme cluster (§5.20), wide ones followed by the cells they spill
        // into. tvision measures it by code point, which can make it wider (emoji joined by ZWJ:
        // two cells, six by code point) or longer than a tvision cell holds (15 bytes), so it
        // draws within the cells the layout gave it and no further: what fits of it, the row
        // after it where the layout put it.
        int cells = 1;
        while (x + cells < size.x && x + cells < static_cast<int>(row.size()) &&
               row[static_cast<std::size_t>(x + cells)].ch.empty())
          ++cells;
        b.moveStr(static_cast<ushort>(x), c.ch, TColorAttr(fg, bg, style),
                  static_cast<ushort>(cells));
      }
    }
    writeLine(0, static_cast<short>(y), static_cast<short>(size.x), 1, b);
  }
  // The window's scroll bars follow the layout just drawn. Not from a draw that showing or hiding
  // one of them caused (it redraws what is under it, this view included).
  if (outer) {
    if (auto *win = dynamic_cast<ContentWindow *>(owner))
      win->update_bars();
    drawing_ = false;
  }
}

void ContentView::wheel(const TEvent &ev) {
  const ushort turn = ev.mouse.wheel;
  if (turn == mwUp || turn == mwDown) {
    feed_mouse(turn == mwUp ? TermEvent::Mouse::WheelUp : TermEvent::Mouse::WheelDown,
               ev.mouse.where, 0);
  } else if (auto *win = dynamic_cast<ContentWindow *>(owner);
             win && (win->hbar->state & sfVisible)) {
    win->hbar->setValue(win->hbar->value + (turn == mwLeft ? -3 : 3)); // scrolls (scrollDraw)
  }
  drawView();
}

void HostScrollBar::scrollDraw() {
  if (!quiet_)
    win_.bars_moved();
}

void HostScrollBar::set(bool on, int value, int max, int page) {
  quiet_ = true;
  if (on) {
    setParams(value, 0, max, std::max(1, page - 1), 1);
    if (!(state & sfVisible))
      show();
  } else if (state & sfVisible) {
    hide();
  }
  quiet_ = false;
}

void ContentWindow::update_bars() {
  const FtxuiBackend::HostedScroll s = host_.be.window_scroll(id);
  vbar->set(s.view_h > 0 && s.content_h > s.view_h, s.top, s.content_h - s.view_h, s.view_h);
  hbar->set(s.view_w > 0 && s.content_w > s.view_w, s.left, s.content_w - s.view_w, s.view_w);
}

void ContentWindow::bars_moved() {
  host_.be.scroll_window_to(id, hbar->value, vbar->value);
  content->drawView();
}

bool ContentView::feed_mouse(TermEvent::Mouse kind, TPoint where, int button) {
  const TPoint p = makeLocal(where);
  return host_.feed(id, TermEvent::mouse_event(kind, p.x, p.y, button));
}

void ContentView::handleEvent(TEvent &ev) {
  TView::handleEvent(ev); // selects (focuses) the view on a click
  if (ev.what == evMouseDown) {
    const int button = (ev.mouse.buttons & mbLeftButton) ? 1 : (ev.mouse.buttons & 0x02) ? 3 : 2;
    feed_mouse(TermEvent::Mouse::Press, ev.mouse.where, button);
    drawView();
    // tvision's drag idiom: follow the pointer until the button comes up.
    TPoint last = ev.mouse.where;
    while (mouseEvent(ev, evMouseMove | evMouseAuto)) {
      if (ev.mouse.where != last) {
        last = ev.mouse.where;
        feed_mouse(TermEvent::Mouse::Move, last, button);
        drawView();
      }
    }
    feed_mouse(TermEvent::Mouse::Release, last, button);
    drawView();
    clearEvent(ev);
  } else if (ev.what == evMouseMove) {
    feed_mouse(TermEvent::Mouse::Move, ev.mouse.where, 0);
  } else if (ev.what == evMouseWheel) {
    // A window's body gets the wheel from its window (ContentWindow::handleEvent); this is the
    // background's, which tvision hands every turn to: only one over it, past every window.
    if (mouseInView(ev.mouse.where)) {
      wheel(ev);
      clearEvent(ev);
    }
  } else if (ev.what == evKeyDown) {
    TermEvent te;
    if (key_event(ev.keyDown, te) && host_.feed(id, te)) {
      drawView();
      clearEvent(ev);
    }
  }
}

void ContentWindow::close() {
  if (flags & wfClose)
    host_.close(id);
}

void App::getEvent(TEvent &ev) {
  TApplication::getEvent(ev);
  if (ev.what & evMouse)
    host_.mouse = ev.mouse.where; // the tray's tooltip follows the pointer (§5.22)
  // ARIADNE_SHELL_SH20.md F3 a press on the bare desktop puts the focus on the main view; one on a
  // window, on that window. The menu bar and the status line are the host's: they move nothing, and
  // so are a menu's, the tray's and a context menu's boxes over the desktop, which their own loop
  // (execView) puts in front of it: the press is the desktop's only when the desktop is the
  // application's frontmost view under it, and no other view's loop runs.
  const TView *top = TopView();
  TView *under = nullptr;
  if (ev.what == evMouseDown && deskTop)
    for (TView *v = first(); v && !under; v = v->nextView())
      if ((v->state & sfVisible) && v->getBounds().contains(makeLocal(ev.mouse.where)))
        under = v;
  if (ev.what == evMouseDown && deskTop && under == deskTop && (top == nullptr || top == this)) {
    const TPoint at = deskTop->makeLocal(ev.mouse.where);
    if (deskTop->getExtent().contains(at)) {
      bool over = false;
      for (TView *v = deskTop->first(); v && !over; v = v->nextView())
        over = dynamic_cast<ContentWindow *>(v) && (v->state & sfVisible) &&
               v->getBounds().contains(at);
      host_.main_focus = !over;
      if (!over) // the Runtime hears it, whatever window tvision reported before (none too)
        host_.be.main_view_pressed();
      host_.dirty = true;
    }
  }
  if (ev.what == evKeyDown &&
      (ev.keyDown.keyCode == kbCtrlC || ev.keyDown.charScan.charCode == '\x1c')) {
    host_.interrupt(ev.keyDown.keyCode == kbCtrlC ? "SIGINT" : "SIGQUIT");
    clearEvent(ev);
  }
}

void App::handleEvent(TEvent &ev) {
  if (ev.what == evCommand && ev.message.command >= cmAriMenuBase) {
    host_.activate(ev.message.command);
    clearEvent(ev);
  }
  TApplication::handleEvent(ev);
  if (host_.dirty) // after the event has finished with every view, so a dropped window can go
    host_.sync(/*may_popup=*/true);
}

TPalette &App::getPalette() const {
  if (!themed(host_.be))
    return TApplication::getPalette();
  if (themed_serial_ != host_.be.ui_look_serial()) {
    themed_ = theme_app_palette(host_.be.ui_look());
    themed_serial_ = host_.be.ui_look_serial();
  }
  return themed_;
}

void App::idle() {
  TApplication::idle();
  if (host_.opts.system_appearance) // 4.4 a look under mode: system follows the host's word
    if (const std::string s = host_.opts.system_appearance(); !s.empty())
      host_.rt.set_system_appearance(s);
  if (host_.opts.take_signal)
    for (std::string sig = host_.opts.take_signal(); !sig.empty(); sig = host_.opts.take_signal())
      if (!host_.rt.post_signal(sig, "os"))
        host_.quit(sig, true);
  if (host_.drain)
    host_.drain(); // queued actions run here, off the walk (§7.2)
  if (host_.should_close && host_.should_close()) {
    host_.quit("", false);
    return;
  }
  const auto period = std::chrono::milliseconds(1000 / std::max(1, host_.opts.fps));
  if (host_.dirty || std::chrono::steady_clock::now() - host_.last_sync >= period)
    host_.sync(); // the redraw tick, so state changed off the UI shows
  if (drawn_serial_ != host_.be.ui_look_serial()) { // 5.5 a new look: the whole desktop again
    drawn_serial_ = host_.be.ui_look_serial();
    redraw();
  }
}

} // namespace

FtxuiBackend::RunExit
TvisionBackend::run_desktop(Runtime &rt, const RunOptions &opts, const std::function<void()> &drain,
                            const std::function<bool()> &should_close,
                            const std::function<void(const TermEvent &)> &unhandled) {
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) // the browser build has no ncurses
  use_bundled_terminfo(); // before TApplication starts ncurses
#endif
  // Lay window bodies out at full colour; tvision quantizes to what the terminal can show.
  const ftxui::Terminal::Color colors = ftxui::Terminal::ColorSupport();
  ftxui::Terminal::SetColorSupport(ftxui::Terminal::Color::TrueColor);
  Host host{*this, rt, opts, drain, should_close, unhandled};
  {
    TProgram::eventTimeoutMs = std::max(1, 1000 / std::max(1, opts.fps));
    App app(host);
    if (opts.on_start)
      opts.on_start();
    host.sync();
    app.run();
    if (opts.on_stop)
      opts.on_stop();
    app.shutDown();
  }
  ftxui::Terminal::SetColorSupport(colors);
  return host.result;
}

bool TvisionBackend::available() { return true; }

void TvisionBackend::apply_ui_look(const UiLook &look) {
  look_ = look;
  if (TProgram::appPalette == apMonochrome)
    look_.terminal_theme = false; // 5.5 a mono terminal keeps its own colours, bodies and all
  FtxuiBackend::apply_ui_look(look_);
  ++look_serial_;
}

bool TvisionBackend::set_clipboard(cvc::app &, const std::string &text) {
  return clipboard_copy(text);
}

bool TvisionBackend::clipboard_copy(const std::string &text) {
  TClipboard::setText(TStringView(text.data(), text.size())); // it reports nothing back
  return true;
}

bool TvisionBackend::clipboard_request() {
  TClipboard::requestText(); // the text comes as a paste of keys to the focused view
  return true;
}

#else // !CVC_ARIADNE_TVISION

FtxuiBackend::RunExit TvisionBackend::run_desktop(Runtime &, const RunOptions &,
                                                  const std::function<void()> &,
                                                  const std::function<bool()> &,
                                                  const std::function<void(const TermEvent &)> &) {
  return {};
}

bool TvisionBackend::available() { return false; }

void TvisionBackend::apply_ui_look(const UiLook &look) {
  look_ = look;
  FtxuiBackend::apply_ui_look(look);
  ++look_serial_;
}

bool TvisionBackend::set_clipboard(cvc::app &, const std::string &) { return false; }
bool TvisionBackend::clipboard_copy(const std::string &) { return false; }
bool TvisionBackend::clipboard_request() { return false; }

#endif

// docs/roadmap/ARIADNE_THEMES.md 5.5 / appendix B: the roles of tvision's application palette
// (cpAppColor's 135 entries, tvision/app.h), in its groups' order.
TvisionBackend::PaletteRoles TvisionBackend::app_palette_roles() {
  using R = UiRole;
  TvisionBackend::PaletteRoles p{};
  const auto set = [&p](int i, R fg, R bg) { p[static_cast<std::size_t>(i - 1)] = {fg, bg}; };
  set(1, R::text, R::background); // the desktop (the main window's backdrop covers it)
  // 2-7 the menu bar and menus, and the status line (cpStatusLine names the same six): normal,
  // disabled, shortcut; the selected item's three.
  set(2, R::text, R::raised);
  set(3, R::muted, R::raised);
  set(4, R::accent, R::raised);
  set(5, R::on_accent, R::accent);
  set(6, R::muted, R::accent);
  set(7, R::on_accent, R::accent);
  // The window kinds (blue, cyan and gray at 8, 16 and 24) and the help window (128) alike: the
  // frame passive and active, its icons, the scroll bar's page and controls, the scroller's text
  // and its selected text, a reserved entry.
  for (const int w : {8, 16, 24, 128}) {
    set(w, R::muted, R::title);
    set(w + 1, R::text, R::title_active);
    set(w + 2, R::accent, R::title_active);
    set(w + 3, R::muted, R::control);
    set(w + 4, R::text, R::control);
    set(w + 5, R::text, R::surface);
    set(w + 6, R::text, R::selection);
    set(w + 7, R::text, R::surface);
  }
  set(134, R::link, R::surface);    // a help keyword
  set(135, R::on_accent, R::focus); // the selected keyword
  // The dialog kinds (gray, blue and cyan at 32, 64 and 96) alike, in TDialog's order.
  for (const int d : {32, 64, 96}) {
    set(d, R::muted, R::title);             // frame, passive
    set(d + 1, R::text, R::title_active);   // frame, active
    set(d + 2, R::accent, R::title_active); // frame icons
    set(d + 3, R::muted, R::control);       // scroll bar page
    set(d + 4, R::text, R::control);        // scroll bar controls
    set(d + 5, R::text, R::surface);        // static text
    set(d + 6, R::text, R::surface);        // label
    set(d + 7, R::accent, R::surface);      // label, selected
    set(d + 8, R::accent, R::surface);      // label, shortcut
    set(d + 9, R::on_accent, R::accent);    // button
    set(d + 10, R::on_accent, R::accent);   // button, default
    set(d + 11, R::on_accent, R::focus);    // button, selected
    set(d + 12, R::muted, R::control);      // button, disabled
    set(d + 13, R::on_accent, R::accent);   // button, shortcut
    set(d + 14, R::border, R::surface);     // button, shadow
    set(d + 15, R::text, R::surface);       // cluster
    set(d + 16, R::on_accent, R::focus);    // cluster, selected
    set(d + 17, R::accent, R::surface);     // cluster, shortcut
    set(d + 18, R::text, R::control);       // input line
    set(d + 19, R::text, R::selection);     // input line, selected
    set(d + 20, R::accent, R::control);     // input line, arrows
    set(d + 21, R::on_accent, R::accent);   // history button
    set(d + 22, R::accent, R::surface);     // history sides
    set(d + 23, R::muted, R::control);      // history bar page
    set(d + 24, R::text, R::control);       // history bar icons
    set(d + 25, R::text, R::surface);       // list
    set(d + 26, R::on_accent, R::focus);    // list, focused
    set(d + 27, R::text, R::selection);     // list, selected
    set(d + 28, R::border, R::surface);     // list divider
    set(d + 29, R::text, R::raised);        // information pane
    set(d + 30, R::muted, R::surface);      // cluster, disabled
    set(d + 31, R::text, R::surface);       // reserved
  }
  return p;
}

UiLookSupport TvisionBackend::ui_look_support() const {
  UiLookSupport s;
  s.colors = UiLookSupport::Colors::all;
  s.system_mode = true;
  return s;
}

} // namespace ariadne
} // namespace cvc

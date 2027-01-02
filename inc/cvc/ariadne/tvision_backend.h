#ifndef CVC_ARIADNE_TVISION_BACKEND_H
#define CVC_ARIADNE_TVISION_BACKEND_H

// TvisionBackend — the Ariadne terminal backend with a native desktop (roadmap §16.4 / §16.5 row
// 5). Turbo Vision (magiblot's tvision) owns the terminal and draws the chrome natively: real
// movable, resizable, overlapping windows with close and zoom boxes, a pull-down menu bar, and a
// status line. It is the terminal counterpart of Ariadne's default `free` desktop layout.
//
// What is inside each window is the FTXUI backend's. A TvisionBackend is an FtxuiBackend in hosted
// mode (FtxuiBackend::Options::hosted): every widget's layout, focus, editing and commit rule is
// shared with the FTXUI backend, which lays each window's body out offscreen for tvision to draw
// and takes the window's input in its own cells. FTXUI is only a layout engine here; it never
// touches the terminal.
//
// Built when libcvc finds tvision (+ ncursesw) and FTXUI and builds shared (CVC_ARIADNE_TVISION —
// the feature flag the roadmap keeps for tvision's Borland-derived licensing). Otherwise
// available() is false and run() returns at once. tvision keeps process-wide state (one
// TApplication per process), so only one TvisionBackend may run at a time.
//
// Keys, inside the desktop: tvision's own (F10 menu, F6 next window, Alt-X exit, Ctrl-F5 move /
// resize, the mouse on frames) plus the FTXUI backend's inside a window (Tab, arrows, Enter /
// Space, text entry, ...). Ctrl-C is SIGINT for the document's on_signal:, as in the FTXUI loop.

#include <array>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/ui_theme.h> // UiLook: the desktop's palette (ARIADNE_THEMES.md 5.5)
#include <utility>

namespace cvc {
namespace ariadne {

class TvisionBackend : public FtxuiBackend {
public:
  TvisionBackend();
  explicit TvisionBackend(Options opts); // opts.hosted is forced on

  Capabilities capabilities() const override;
  // (clipboard-set TEXT): tvision's TClipboard (the Windows clipboard; on Unix wl-copy, xsel or
  // xclip, else an OSC 52 escape).
  bool set_clipboard(cvc::app &app, const std::string &text) override;

  // Run the tvision desktop on the terminal until a quit (Alt-X, a quit action, should_close) or an
  // interrupt the document does not handle; the same RunOptions and signal routing as
  // FtxuiBackend::run. These hide FtxuiBackend's run overloads: a TvisionBackend always runs
  // tvision.
  RunExit run(Runtime &rt);
  RunExit run(Runtime &rt, const RunOptions &opts);
  RunExit run(AppRuntime &app);
  RunExit run(AppRuntime &app, const RunOptions &opts);

  // Whether this build has the tvision backend.
  static bool available();

  // docs/roadmap/ARIADNE_THEMES.md 5.5 the look: the window bodies take it as FtxuiBackend does (at
  // full colour), and under `terminal: theme` the desktop's application palette (the menu bar and
  // menus, the frames, the status line, dialogs) comes from its roles. On a mono terminal tvision's
  // own monochrome palette, and the bodies keep the terminal's colours.
  void apply_ui_look(const UiLook &look) override;
  // 5.1: every colour (tvision draws the nearest the terminal has); no metrics (tvision's frames);
  // the terminal's font; the system's mode from the host.
  UiLookSupport ui_look_support() const override;
  // The roles (foreground, background) of each of tvision's application palette entries under
  // `terminal: theme` (cpAppColor's 135, tvision/app.h: the desktop, the menus and status line,
  // the window kinds, the dialog kinds, the help window), entry i at [i - 1].
  using PaletteRoles = std::array<std::pair<UiRole, UiRole>, 135>;
  static PaletteRoles app_palette_roles();
  // The look last applied, and how many have been: the desktop redraws when the count moves.
  const UiLook &ui_look() const { return look_; }
  long ui_look_serial() const { return look_serial_; }

protected:
  // §5.28 a context menu's Copy is TClipboard::setText; its Paste TClipboard::requestText, whose
  // text tvision delivers as a paste of keys to the focused window, so to the field.
  bool clipboard_copy(const std::string &text) override;
  bool clipboard_request() override;

private:
  RunExit run_desktop(Runtime &rt, const RunOptions &opts, const std::function<void()> &drain,
                      const std::function<bool()> &should_close,
                      const std::function<void(const TermEvent &)> &unhandled);

  UiLook look_;
  long look_serial_ = 0;
};

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_TVISION_BACKEND_H

#ifndef CVC_ARIADNE_FTXUI_BACKEND_H
#define CVC_ARIADNE_FTXUI_BACKEND_H

// FtxuiBackend — the pure-terminal Ariadne backend, built on FTXUI (roadmap §16.4: the portable,
// zero-dependency default terminal backend). It renders the SAME cvc::ariadne Widget tree the
// ImGui/VTK backend renders, with no ImGui, no VTK, no GL — just a terminal.
//
// It is the framework-owned-loop counterpart to the host-pumped ImGui backend:
// capabilities().owns_loop == true (run() drives FTXUI's loop, which calls Runtime::render()),
// where cvc::gl::ImGuiBackend is owns_loop == false (VTK's render pass drives it).
//
// The model is IMMEDIATE-MODE over FTXUI's DOM, the way ImGui works: each walk of the tree rebuilds
// an FTXUI Element tree, and the backend keeps only the cross-frame interaction state (focus, the
// pressed / hovered item, open menu / combo, in-progress text and slider edits, window placement).
// Each Element is tagged with its on-screen Box when FTXUI lays it out, so a mouse event is
// hit-tested against the last frame drawn. That maps the Backend contract one-to-one: a primitive
// draws value-in and reports {changed, committed, value} out, and never touches cvc::state.
//
// What a terminal gets:
//   - keyboard: Tab / Shift-Tab (and Up / Down) move focus; Enter / Space activate; Left / Right
//     step a slider or cycle a combo; text fields edit in place and commit on Enter or focus loss;
//     Esc reverts an edit or closes a popup; F10 opens the menu bar.
//   - mouse: click to focus / activate, drag a slider, drag a window by its title bar, click [x] to
//     close it, click a menu title to open it; the wheel scrolls a window whose content overflows.
//   - free floating windows (capabilities().windows): placed from the authored pos/size or the
//     persisted tree.<id>.geometry, raised on focus, z-ordered.
//   - graphics: draw_image renders a published cvc::image. Where the terminal speaks a pixel
//     protocol it gets real pixels: Kitty (Unicode placeholder cells for an image sent once, out of
//     band) or Sixel (a bitmap re-sent after each draw, clipped to what nothing covers); see
//     term_graphics.h. Everywhere else it is half-block cells (two pixels per cell, 24-bit colour
//     where the terminal has it).
//
// Units. Ariadne authors positions and sizes in px. A terminal lays out in character cells, so this
// backend converts px to cells by a nominal cell size (Options::cell_px_w / cell_px_h, default
// 8x16) and converts back when it reports geometry (window_geometry, grid_tracks, item_pointer). A
// layout persisted under one backend therefore stays meaningful under the other. The terminal's
// REAL cell size in pixels (terminal_graphics()) is only a rasterizer parameter for the pixel image
// modes; it never changes the layout, except a canvas's rows (canvas()), which keep its px square.
//
// Optional: compiled with the real FTXUI only when libcvc is built with it (CVC_ARIADNE_FTXUI, via
// find_package(ftxui)); otherwise every method is an inert stub and available() is false, so libcvc
// still builds without FTXUI. The FTXUI types are hidden behind a Pimpl, so this header pulls in no
// FTXUI headers — a consumer needs FTXUI only to LINK a build that uses it.

#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/term_event.h> // TermEvent
#include <cvc/ariadne/term_graphics.h>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class app;
class image;
namespace ariadne {

class Runtime;
class AppRuntime;

// One rendered terminal cell, toolkit-neutral — what render_window hands a host to draw.
struct TermCell {
  std::string ch;     // the glyph (UTF-8); "" for the cell a wide glyph spills into
  std::string fg, bg; // SGR colour parameters, "" for the default: "31", "38;5;21", "48;2;0;0;255"
  bool bold = false, dim = false, italic = false, underlined = false, inverted = false;
};
using TermRows = std::vector<std::vector<TermCell>>;

class FtxuiBackend : public Backend {
public:
  struct Options {
    // The nominal pixel size of one terminal cell, for the px <-> cell conversion (see the header).
    int cell_px_w = 8;
    int cell_px_h = 16;
    // How draw_image and set_background paint. Color draws coloured half-blocks (two pixels per
    // cell), Mono a luminance ramp; both work on any terminal. Kitty, Sixel and Iterm draw real
    // pixels (term_graphics.h): Kitty as Unicode placeholder cells for an image sent once, Sixel
    // and Iterm (an iTerm2 inline image, which Windows' ConPTY passes on) as a bitmap re-sent
    // after each draw. Auto picks Kitty, else Sixel, else Iterm, from what run() detects in the
    // terminal (terminal_graphics()), else Color, or Mono on a terminal with no colour. Hosted mode
    // (the tvision desktop, which owns the output) always draws half-blocks.
    enum class ImageColor { Auto, Mono, Color, Kitty, Sixel, Iterm };
    ImageColor image_color = ImageColor::Auto;
    // A Kitty image bigger than this many pixels is sent scaled down, and the terminal scales it
    // back up to its cells. It bounds what an image that changes every frame (a 3D scene) costs.
    int max_image_pixels = 1 << 20;
    // Hosted chrome: draw no window frames and no menu bar, for a host that supplies its own (see
    // "hosted chrome" below).
    bool hosted = false;
    // Hosted: the host shows the context menu (§5.28, §5.30) as a popup of its own, from
    // hosted_context_menu(), rather than in the window's body, where a short window cuts it off.
    // TvisionBackend does.
    bool host_draws_context_menu = false;
    // The colours the terminal shows. An RGB colour (a widget's `color:`, a group's fill, §5.26; a
    // border's) is drawn as the nearest of them. Auto asks the terminal (FTXUI reads COLORTERM and
    // TERM); the others say, for a host that knows better and for a test. TvisionBackend lays out
    // at Rgb24, and tvision draws each colour as the nearest the terminal has. Mono is a terminal
    // with no colour, as FTXUI takes one under NO_COLOR: every cell in the terminal's own colours.
    enum class Palette { Auto, Rgb24, Colors256, Colors16, Mono };
    Palette palette = Palette::Auto;
  };

  FtxuiBackend();
  explicit FtxuiBackend(const Options &opts);
  ~FtxuiBackend() override;

  FtxuiBackend(const FtxuiBackend &) = delete;
  FtxuiBackend &operator=(const FtxuiBackend &) = delete;

  Capabilities capabilities() const override;

  void begin_frame() override;
  void end_frame() override;

  bool begin_main_menu_bar() override;
  void end_main_menu_bar() override;
  bool begin_menu(const char *label) override;
  void end_menu() override;
  // §5.22 the tray: after the bar's filler, at its right end. A button is an item (a click or
  // Enter fires it); a menu is a menubar title whose dropdown hangs left from its right edge.
  // Hosted, the tray is a model (hosted_tray) the host draws.
  int begin_tray(const std::vector<TrayIcon> &icons) override;
  bool menus_fit(const std::vector<std::string> &titles,
                 const std::vector<TrayIcon> &tray) override;
  bool tray_button(const TrayIcon &icon) override;
  bool begin_tray_menu(const TrayIcon &icon) override;
  void end_tray_menu() override;
  void end_tray() override;
  bool begin_window(const char *title, const char *id, const Size &size, float border,
                    bool *p_open = nullptr) override;
  void end_window() override;
  void seed_window_geometry(const WindowGeom &g) override;
  void reset_layout() override; // a new document: windows placed afresh, as when first drawn
  WindowGeom window_geometry() const override;
  void focus_next_window() override; // the next window to the top (hosted: HostedWindow::raise)
  void raise_next_window() override; // to the top, the focus left where it is (not hosted)
  void next_window_behind(const std::vector<std::string> &ids) override; // hosted: ::behind
  // ARIADNE_SHELL.md 4.6 where the keyboard and the pointer are, for a mounted application holding
  // delegate.keys or delegate.pointer, as ImGui reports them: the window the focus is in (the one
  // holding the focused widget, else the one last clicked or raised), the window under the
  // pointer (hosted, both as the host says: set_window_focus), and whether the text field just
  // drawn has the focus, so typed keys go into it.
  bool reports_focus() const override;
  bool window_focused() const override;
  bool window_hovered() const override;
  bool item_has_keyboard() const override;
  // ARIADNE_SHELL_SH20.md 5.4 the main view takes the focus: no window keeps it, a window's focused
  // field blurred (committed), the main view's own field kept; hosted, the host is asked
  // (take_main_view_focus). main_view_focused: once, after the host moved its focus off a drawn
  // window to no window (its desktop), or said its main view was pressed (main_view_pressed).
  void focus_main_view() override;
  // F1 an application on no window: as focus_main_view, and every field blurred, the main view's
  // own too, so the keys go to that application.
  void focus_no_window() override;
  bool main_view_focused() override;
  // SH20 F2 an application's menu marked for attention: the mark after its title, outside it.
  bool begin_menu_with(const char *label, const MenuItemLook &look) override;
  void next_window_resizable(bool resizable) override; // hosted: the host's frame resizes it
  // §5.32 a modal window opens near the middle of the screen and stays at the front, with the
  // keyboard (hosted: the host raises it each frame).
  void next_window_modal() override;
  void push_id(const char *id) override;
  void pop_id() override;

  bool begin_grid(const Layout &layout, const char *id) override;
  void grid_next_cell() override;
  void end_grid() override;
  void seed_grid_tracks(const std::vector<float> &sizes) override;
  std::vector<float> grid_tracks() const override;
  void seed_grid_columns(const std::vector<float> &widths) override;
  std::vector<float> grid_columns() const override;
  int grid_fit_rows() const override;

  void begin_disabled() override;
  void end_disabled() override;
  void set_tooltip(const char *text) override;
  void begin_trailer() override; // CV8c: the item before them stays the last item
  void end_trailer() override;
  void set_tooltip_styled(const char *text, const TooltipOptions &o) override;
  // §8.4 the main window's canvas's, on the tooltip line as any other.
  void set_main_window_tooltip(const char *text, const TooltipOptions *o) override;
  // §5.9 a window's maximize marker ([^], restoring [=]) beside its [x]: maximized, it fills the
  // screen under the menu bar. Not in hosted mode, whose host has its own (tvision's zoom box).
  bool next_window_maximize(bool *maximized) override;
  // §5.11 a picture's badge: on the line under it, centred to its width (a terminal can't draw
  // over a picture's cells); the picture stays the item.
  void item_badge(const char *text) override;

  void text_line(const char *text) override;
  void text_value(const char *label, const std::string &value) override;
  void text_line_colored(const char *text, const float rgb[3]) override;
  void text_value_colored(const char *label, const std::string &value, const float rgb[3]) override;
  // §5.26 the leaf between them in that colour (FTXUI picks the terminal's nearest).
  void begin_text_color(const float rgb[3]) override;
  void end_text_color() override;
  // Kind::Canvas (docs/roadmap/ARIADNE_CANVAS.md, CV3): the shapes as a picture of the box's cells
  // (half-blocks, or Kitty / Sixel / iTerm2 pixels), rasterized again only when what it shows
  // changed and only in a walk that is drawn; its texts as cells over it, upright. The box's px: a
  // column is cell_px_w px and a row as many as keep a px square on the screen (cell_px_w times the
  // real cell's height over its width), so a circle stays round; the pointer, a press, a drag and
  // the release over it are reported in those px. A mono terminal and `terminal: text` keep the
  // core's text form.
  CanvasEvent canvas(const char *label, const CanvasSpec &spec) override;
  // A text's width: its cells, cell_px_w px each; a line is a canvas row.
  std::array<float, 2> measure_text(const std::string &text, float size_px) const override;
  float canvas_text_size() const override;    // a row at line height 1.2
  // A grey that draws in the terminal's own colour; the look's `text` under `terminal: theme`.
  void text_rgb(float rgb[3]) const override;
  // A fixed widget's colours (CV8a): text the terminal's own, muted and border greys, the chart
  // slots as dark; under `terminal: theme` the look's roles at the terminal's depth. No surface
  // (what the widget is in shows).
  bool ui_rgba(UiRole role, float rgba[4]) const override;
  // How many times a canvas was rasterized (a test's counter: an unchanged one is not).
  std::uint64_t canvas_rasters() const;
  // Kind::Table: a header in bold. A sortable one is a stop in Tab order: a click, or Enter or
  // Space while it has focus (it is inverted then), sorts by it.
  bool table_header(const std::string &label, int dir, bool sortable) override;
  // Kind::Table's selectable rows: a selected row is drawn inverted, and each row is a stop in Tab
  // order, marked in a gutter column ahead of its first cell while it has the focus. A click on
  // its text (or the gutter) or Space selects it (Ctrl / Shift held: toggle / range), Up / Down
  // move the focus and the selection a row, Enter or a double-click activates it, and the Menu
  // key, Shift+F10 or a right-click on it opens the table's menu for it.
  TableRowEvent begin_table_row(const char *id, int row, const TableRowOptions &o) override;
  void end_table_row() override;
  // Kind::Tree: a line a node, its depth an indent, a branch marked open or closed (a click on the
  // mark opens or closes it), the selected ones inverted; each a stop in Tab order. Up / Down move
  // the focus and the selection, Right opens a node (or goes to its first child), Left closes it
  // (or goes to its parent), Space selects (Ctrl: toggle), Enter or a double-click activates, the
  // Menu key, Shift+F10 or a right-click asks for its menu. `rows` makes it a scrolling box.
  TreeEvent tree(const char *label, const char *id, const TreeView &view) override;
  // §5.20 a paragraph laid out at its box's width; each link a stop in Tab order (Enter / Space or
  // a click activates it), underlined, inverted while it has focus.
  RichTextEvent rich_text(const std::vector<TextRun> &runs, const RichTextOptions &opts) override;
  void separator() override;
  bool unicode_glyphs() const override; // not on the Linux console, a dumb or a VT terminal
  bool button(const char *label) override;
  bool button_with(const char *label, const ButtonLook &look) override; // §5.27 [>chosen<]
  bool menu_item_action(const char *label) override;
  bool menu_item_with(const char *label, const MenuItemLook &look) override; // SH19c a shortcut

  bool item_clicked() override;
  bool item_hovered() override;
  bool item_shows_tooltip() override; // §10.2
  bool item_dragged() override;
  bool item_drag_started() override;
  bool item_drag_ended() override;
  bool item_pointer(float &x, float &y, float &dx, float &dy, int &button) override;
  // §4.6 a group that is one item: a click on its text or pictures is its own, and one with an
  // on_click takes focus (Tab, a click), Enter or Space firing it; a gutter column marks it lit.
  void begin_item_group(const char *id, const ItemGroupOptions &opts) override;
  void end_item_group() override;
  // §5.30 a document's context_menu: joins the context menu (§5.28): the Menu key or Shift+F10
  // opens the menu of the focused widget and the area around it (with nothing focused, the
  // document's), a right-click the one under the pointer. The area's items follow the widget's own
  // entries, under a rule; over a widget with none they are the menu.
  void begin_context_area(const char *id, ContextMenuOver over) override;
  void end_context_area() override;
  bool begin_context_menu(const char *id, ContextMenuOver over, ContextMenuOpen &opened) override;
  void end_context_menu() override;
  // (clipboard-set TEXT): an OSC 52 escape, which run() writes after the drain that ran it (the
  // terminal decides; take_clipboard() is it, headless). Hosted: none (TvisionBackend has its own).
  // A context menu's Paste queues its OSC 52 read (osc52_query) there too; run() hands the
  // terminal's answer to the focused field as typed text (a TermEvent::text_event of all of it).
  bool set_clipboard(cvc::app &app, const std::string &text) override;
  std::string take_clipboard();
  // §5.13 the fullscreen view: a layer over the whole screen (Esc leaves). Not hosted: tvision's
  // desktop owns the screen there.
  FullscreenView begin_fullscreen_view() override;
  void end_fullscreen_view() override;

  BoolEdit menu_item_toggle(const char *label, bool current) override;
  BoolEdit checkbox(const char *label, bool current) override;
  IntEdit slider_int(const char *label, const char *key, int current, int lo, int hi) override;
  DoubleEdit slider_double(const char *label, const char *key, double current, double lo, double hi,
                           const char *fmt) override;
  IndexEdit combo(const char *label, int current_index,
                  const std::vector<std::string> &options) override;
  IndexEdit radio(const char *label, int current_index, const std::vector<std::string> &options,
                  bool row) override;
  IndexEdit radio_colored(const char *label, int current_index,
                          const std::vector<std::string> &options, bool row,
                          const std::vector<ItemColor> &colors) override;
  StringEdit input_text(const char *label, const char *key, const std::string &current,
                        bool masked) override;
  // A message field: Enter sends it; Alt+Enter, Ctrl+J, or Shift+Enter where the terminal reports
  // it (the kitty keyboard protocol, xterm's modifyOtherKeys) adds a line.
  MessageEdit message_input(const char *label, const char *key, const std::string &current,
                            const MessageInputOptions &opts) override;
  // A scrolling text buffer, `opts.height` px tall in rows of cell_px_h (8 rows without one), its
  // lines word-wrapped to the width it was laid out at last walk. While it has focus, Up / Down,
  // PageUp / PageDown and Home / End scroll it; so does the wheel over it.
  TextViewEvent text_view(const char *label, const char *key, const std::string &text,
                          const TextViewOptions &opts) override;
  void focus_next_widget() override;
  void begin_widget_id(const char *id) override; // §13 scripted input: find_widget
  void end_widget_id() override;
  // §5.28 the next text or menu item copies `text` from its context menu.
  void next_item_copy(const std::string &text) override;
  // §5.29 the picture just drawn offers Save image... / Save video... in its context menu.
  void item_save(const MediaSave &m) override;
  bool draw_image(const char *name, float width) override;
  // §5.11 a pixel-mode cell's real pixels per document px (cell_w() over Options::cell_px_w); 1 in
  // half-blocks, which show two of a picture's pixels a cell.
  double display_scale() const override;
  // §5.12 a container's background: half-blocks behind the content (dimmed, text kept readable),
  // or the picture as a banner row above it (pixels where the terminal has them).
  void begin_backdrop(const Backdrop &bd) override;
  void end_backdrop() override;
  bool draw_image_fit(const char *name, float box_w, float box_h) override;
  ColorEdit color(const char *label, const float rgb[3]) override;

  // Custom widgets (§16.1b), the terminal counterpart of cvc::gl::ImGuiBackend::register_widget: a
  // host registers a draw fn for a custom type, and custom_widget() calls it during the walk, where
  // it draws with this backend's own primitives (text_line, set_image + draw_image, ...). It gets
  // the bound value and the Widget and returns the edit; the core owns the cvc::state write. An
  // unregistered type is not handled, so the core draws a placeholder. TvisionBackend inherits it.
  // Registering also marks the type known to `app` (register_known_widget_type), so a document's
  // requires: [type] and (has? "type") find it there. `stream_view` registers this way
  // (register_stream_view_widget, stream/stream_view.h).
  using CustomDrawFn = std::function<CustomEdit(const std::string &current, const Widget &w)>;
  void register_widget(cvc::app &app, std::string custom_type, CustomDrawFn draw);
  CustomEdit custom_widget(const char *type, const std::string &current, const Widget &w) override;

  // Publish (or replace) the image a Kind::Image widget named `name` shows — the terminal
  // counterpart of cvc::gl::ImGuiBackend::set_image. Any pixel format / data type; it is converted
  // to 8-bit RGB once here and box-filtered to the cell grid at draw time.
  void set_image(const std::string &name, const cvc::image &img) override;
  void clear_image(const std::string &name);
  void drop_image(const std::string &name) override { clear_image(name); }

  // Draw the published image `name` behind everything, stretched over the whole screen: the
  // terminal counterpart of the GL canvas the ImGui backend draws over. Widgets, menus and windows
  // draw on top of it. "" (the default) draws none. In hosted mode it is the background body
  // (window id ""). cvcGL's TerminalScene shows a 3D scene rendered offscreen this way.
  void set_background(const std::string &image_name);
  // §5.31 the document's main window (ARIADNE_SHELL.md 4.14), drawn behind everything in place of
  // set_background's picture: a colour, a gradient (each half-block cell its place's blend) or a
  // picture placed for its fit, in half-blocks, or in real pixels on a kitty, Sixel or iTerm
  // terminal. A scene, or a terminal without colour, draws none (the host's background shows).
  // A canvas (docs/roadmap/ARIADNE_CANVAS.md 5.1) is rasterized over the colour as a window's
  // canvas is, across the screen's cells, its texts as cells over it.
  void draw_main_window(const MainWindowDraw &mw) override;
  // The screen in a canvas's px (a column cell_px_w, a row a canvas row), and the pointer's
  // (cell_px_w x cell_px_h a cell) per px across and down. None on a terminal without colour.
  std::array<float, 4> main_window_area() const override;
  // ARIADNE_SHELL.md 4.14 the main view's frame rate, in the top-right cells below the menu bar (a
  // hosted backend: the desktop's top row), over the main window and under every window and menu,
  // on cells cleared to the terminal's own colours. It takes no input. A terminal's frame is a
  // repaint, at most RunOptions::fps a second.
  void draw_frame_rate(const std::string &text) override;
  // docs/roadmap/ARIADNE_THEMES.md 5.4 the look in a terminal: under `terminal: own` its few fixed
  // colours (links, code runs, the tray's tones, the notice, a lit card) from the variant's `ansi`,
  // under `terminal: theme` the roles at the terminal's depth; the frame styles under both. In the
  // browser (ari.html) the page's terminal takes its palette too (5.3).
  void apply_ui_look(const UiLook &look) override;
  // 5.1: every colour at truecolour, the nearest of 256, the variant's 16, none in mono; the frame
  // styles; the terminal's font; the system's mode from the host (OSC 11), but in mono.
  UiLookSupport ui_look_support() const override;
  // The screen size in cells, as of the last frame drawn (or set_screen_size).
  int screen_width() const;
  int screen_height() const;

  // ---- pixel graphics (Kitty / Sixel) ----

  // What the terminal can draw beyond text. run() asks the terminal (gfx::probe_terminal) when it
  // first starts, unless this was set; a headless driver (render_to_string, a test) or a host that
  // probed already sets it.
  void set_terminal_graphics(const TermGraphics &g);
  TermGraphics terminal_graphics() const;
  // The image mode in effect: Options::image_color with Auto resolved (Kitty, Sixel, Color, Mono).
  // Auto picks Sixel only when the cell size in pixels is known.
  Options::ImageColor image_mode() const;
  // One cell's size in pixels for the pixel modes: the terminal's, else the nominal cell.
  int cell_pixel_width() const;
  int cell_pixel_height() const;
  // The raster size an image covering cols x rows cells is best drawn from in image_mode(): one
  // pixel per column and two per row for half-blocks, the cells' real pixels for Kitty (scaled to
  // fit max_image_pixels) and Sixel. cvcGL's TerminalScene renders its frames at this size.
  void image_raster(int cols, int rows, int &w, int &h) const;
  // The out-of-band bytes for the frame last drawn (by render_to_string or run()): for Kitty, the
  // images whose pixels changed since they were last sent and deletions for those no longer drawn;
  // for Sixel, every image drawn, clipped to the cells nothing covers. run() writes them after each
  // draw.
  std::string take_graphics();
  // Deletions for every Kitty image still in the terminal (run() sends them as it exits).
  std::string release_graphics();

  // ---- headless (no TTY) ----

  // Render the current tree at `width` x `height` cells (height 0 = fit the content) and return it
  // as text: plain characters, one line per row with trailing blanks trimmed, or — with `ansi` —
  // the escape-coded string a terminal would show. Calls rt.render() to (re)build the frame. The
  // frame this draws is the one the next feed()'s mouse hit-test runs against.
  std::string render_to_string(Runtime &rt, int width = 80, int height = 0, bool ansi = false);

  // Deliver one input event: route it (focus, popups, window drag, hit-test against the last frame
  // drawn) and run a walk so the widget it lands on reports its edit to the core. Returns whether
  // the UI used the event; an unused key is what a host forwards to the document's on_key.
  bool feed(Runtime &rt, const TermEvent &ev);

  // Scripted input (docs/ARIADNE.md §13, input_script.h). deliver hands one event to the UI and the
  // document as run(AppRuntime&) does each event it reads from the terminal: route(), with what
  // the UI does not use going to the document's on_key / on_pointer.
  void deliver(AppRuntime &app, const TermEvent &ev);
  // The frame render_to_string drew last, as plain text (what it returned without `ansi`; empty
  // after an `ansi` one).
  const std::string &shown_text() const;
  // Where `text` is first drawn in that plain frame, row by row: the 0-based column and row of its
  // first character's cell, counted in cells (a full-width glyph takes two). False when no row
  // shows it.
  bool find_text(const std::string &text, int &x, int &y) const;
  // Where the widget whose `id:` is `id` is in the frame render_to_string drew last: the middle
  // cell of the item standing for it (Backend::begin_widget_id), or a window's title bar. False
  // when that frame did not draw it, or drew it off the screen. Needs Runtime::set_widget_ids.
  bool find_widget(const std::string &id, int &x, int &y) const;

  // What the terminal loop does with each event it reads: the UI first (feed), then `background`,
  // then `unhandled` (the document's on_key / on_pointer). While the Keys window waits for a key
  // (Runtime::key_capture_pending) every key goes straight to `unhandled`: Tab, the arrows and
  // Return would otherwise move the UI's focus or press a button.
  // An event the UI used goes to the Runtime marked `ui` (post_taken): never the document's, but a
  // mounted application whose window has the focus or the pointer may take it (4.6).
  void route(Runtime &rt, const TermEvent &ev,
             const std::function<bool(const TermEvent &)> &background,
             const std::function<void(const TermEvent &)> &unhandled);
  // Post an event the UI used to the Runtime marked `ui` (InputEvent::ui), as the GL host does
  // what ImGui takes: keys as a press + release pair, pointer events at the cell's centre in px.
  void post_taken(Runtime &rt, const TermEvent &e) const;

  // ---- hosted chrome ----
  // With Options::hosted this backend draws no window frames and no menu bar. It keeps each
  // window's body for a host that supplies its own chrome — cvc::ariadne::TvisionBackend, with
  // native movable windows and menus — to render into its window, exposes the menu bar as a model
  // whose items the host activates, and takes input per window in window-local cells. Widgets
  // outside every window form the body of the window id "" (the host's background).

  struct HostedWindow {
    std::string id, title;
    bool closable = false;
    bool resizable = true; // the user may resize it (§5.9 `resizable:`)
    bool raise = false;    // bring it to the front: the core raised it in this walk (§5.9)
    std::vector<std::string> behind; // new, it goes behind these windows (next_window_behind)
    int x = 0, y = 0; // placement from the authored pos / persisted geometry / the host (cells)
    // Outer size per axis: the user's (user_sized), else the authored size, else 0 (fit the
    // content). A size the host gave the window to fit its content is never reported back here,
    // so a window that closes and opens again fits what it shows then.
    int w = 0, h = 0;
    bool user_sized = false;          // w x h is a size the user gave the window (or persisted)
    int content_w = 0, content_h = 0; // the body's natural size (cells)
  };
  struct HostedMenuItem {
    std::string id, label;
    bool toggle = false, checked = false, separator = false;
    // A submenu's title (no id): the items after it with a greater depth are its own. depth counts
    // the submenus an item is in (0: straight in its menu); a collapsed bar (§5.23) holds its menus
    // this way.
    bool submenu = false;
    int depth = 0;
    bool disabled = false; // shown, but it cannot be chosen (a context menu's Cut with no text)
    std::string shortcut;  // SH19c its key, shown after it ("(Ctrl+Q)" when shadowed)
  };
  struct HostedMenu {
    std::string label;
    std::vector<HostedMenuItem> items;
    bool attention = false; // SH20 F2 its application waits for the focus: a mark after its label
  };
  // §5.22 one of the tray's icons. A button's `id` is an item the host activates
  // (activate_menu_item); a menu's items are activated the same way.
  struct HostedTrayIcon {
    std::string id, glyph, badge, tooltip;
    int tone = 0; // 0 info, 1 warn, 2 error
    bool menu = false;
    std::vector<HostedMenuItem> items;
  };

  std::vector<HostedWindow> hosted_windows() const; // the windows the last walk drew, in order
  std::vector<HostedMenu> hosted_menus() const;     // the menu bar the last walk drew
  std::vector<HostedTrayIcon> hosted_tray() const;  // its tray, left to right (§5.22)
  bool hosted_root() const;                         // whether body "" has any widgets
  std::string tooltip() const;                      // the focused / hovered widget's tooltip
  // §10.2 a tooltip on a terminal: `text` word-wrapped to `cols` cells, its own line breaks kept,
  // the space a row breaks at dropped and a word longer than `cols` cut. At most `max_rows` rows:
  // when it needs more, the last row shown ends with `ellipsis`. At least one row.
  static std::vector<std::string> tooltip_rows(const std::string &text, int cols, int max_rows,
                                               const std::string &ellipsis);
  // §10.2 whether this frame's tooltip has options (`tooltip:` as a map): a host draws it from
  // render_tooltip's cells, above its status line, never in it.
  bool tooltip_styled() const;
  // §10.2 this frame's tooltip as cells, `cols` wide and as tall as it is, at most `max_rows`: its
  // text wrapped to fit, in its colours, its frame and its picture in half blocks. Empty: none.
  TermRows render_tooltip(int cols, int max_rows);
  // §5.28 / §5.30 the context menu open, for a host that shows it itself
  // (Options::host_draws_context_menu): `win`, its window ("" the body outside every window), the
  // cell it hangs from in that body, and its entries: the leaf's own (ids "ctx#<i>"), then the
  // document's context_menu: items. `serial` is one more for each menu opened, so the host shows
  // each once; `by_key`: a key opened it (the Menu key, Shift+F10), so its first entry starts lit.
  // Not open: `open` false.
  struct HostedContextMenu {
    bool open = false;
    long serial = 0;
    bool by_key = false;
    std::string win;
    int x = 0, y = 0;
    std::vector<HostedMenuItem> items;
  };
  HostedContextMenu hosted_context_menu() const;
  // The host's context menu closed: entry `id` chosen ("" none, and the menu closes). Runs a walk.
  void pick_context_entry(Runtime &rt, const std::string &id);

  // Lay out window `id`'s body (from the last walk) into width x height cells. Mouse events fed
  // for that window hit-test against this layout. A body larger than that scrolls on each axis
  // where it is: it keeps the focused widget in view until the wheel (feed_window) or the host's
  // scroll bar (scroll_window_to) moves it.
  TermRows render_window(const std::string &id, int width, int height);
  // Window `id`'s scroll as render_window last laid it out: the body's natural size, the view's,
  // and the body's cell at the view's top-left. A host draws its scroll bars from it: the body
  // scrolls on an axis where content_* > view_*.
  struct HostedScroll {
    int content_w = 0, content_h = 0;
    int view_w = 0, view_h = 0;
    int left = 0, top = 0;
  };
  HostedScroll window_scroll(const std::string &id) const;
  // The host's scroll bar moved: from the next render_window, window `id`'s body shows from cell
  // (left, top), as after a turn of the wheel, until Tab or an arrow key moves the focus.
  void scroll_window_to(const std::string &id, int left, int top);
  // feed() for one window: mouse coordinates are local to that window's body, and Tab / arrow
  // focus moves stay inside it.
  bool feed_window(Runtime &rt, const std::string &id, const TermEvent &ev);
  // The host's chrome acted: a menu item was chosen, a window's close box was hit. Each runs a
  // walk, so the widget reports it to the core.
  void activate_menu_item(Runtime &rt, const std::string &item_id);
  void close_window(Runtime &rt, const std::string &id);
  // The host's current bounds for window `id` (cells), reported back as its geometry (§11.4).
  // The place is always the window's from now on. The size is only when `user_sized`: the user
  // resized the window (its frame's corner, a keyboard resize, zoom), so it persists and holds
  // when the window opens again. Otherwise w x h is the size the host gave it, which the next
  // walk recomputes from the document and the content.
  void set_window_geometry(const std::string &id, int x, int y, int w, int h, bool user_sized);
  // The window the host's keyboard focus is in and the one under its pointer ("" its desktop,
  // outside every window), for window_focused and window_hovered (4.6).
  void set_window_focus(const std::string &focused, const std::string &hovered);
  // ARIADNE_SHELL_SH20.md 5.4: true once after the Runtime gave the main view the focus, for the
  // host to select no window (tvision: its desktop).
  bool take_main_view_focus();
  // SH20 F3 the host's user pressed its main view (tvision: the bare desktop, or a widget drawn
  // there): main_view_focused() answers true once, whatever window the host reported before (none
  // too, as after the Runtime gave an application the focus on no window).
  void main_view_pressed();
  // The host's screen size in cells, which percent sizes resolve against.
  void set_screen_size(int width, int height);

  // ---- interactive (owns the terminal) ----

  struct RunOptions {
    int fps = 20;      // redraw rate while idle, so state changed off the UI (on_tick, async verbs,
                       // replicated peers) shows up; input redraws immediately regardless
    bool mouse = true; // enable mouse reporting

    // OS signals (SIGTERM, SIGHUP, a SIGINT from `kill`, ...). Signal handlers are process-wide,
    // so they are the host application's to own; the loop only offers the seams. `on_start` runs
    // once the terminal is set up, after FTXUI has installed its own handlers, so a handler the
    // host installs there takes precedence; `on_stop` runs before the terminal is restored — put
    // the previous handlers back there. `take_signal` is polled every iteration and returns the
    // name of one pending signal ("SIGTERM") or "" for none; each goes to the document's
    // on_signal: (source "os") and, when the document has no handler, ends the loop. See
    // src/ari/main.cpp for a host that wires these to a signal_route (host_signals.h).
    std::function<void()> on_start;
    std::function<void()> on_stop;
    std::function<std::string()> take_signal;

    // Input no widget used — a click or drag on the background, the wheel, a key nothing took — is
    // offered here before the document's on_key / on_pointer; return true to take it. Pointer
    // coordinates are screen cells (on the tvision desktop, the desktop's). cvcGL's TerminalScene
    // turns background drags and the wheel into camera moves with it.
    std::function<bool(const TermEvent &)> background_input;

    // A line to show along the bottom of the screen, over the document (wrapped when it is wider
    // than the screen), asked every frame; "" shows none. ari shows its latest warning there for a
    // few seconds (LiveWarnings::notice, host_warnings.h). The tvision desktop shows it in its
    // status line.
    std::function<std::string()> notice;

    // docs/roadmap/ARIADNE_THEMES.md 4.4 the system's dark or light, asked every iteration:
    // "dark", "light", or "" when the host cannot tell (the runtime keeps what it had). A look
    // under `mode: system` follows it. ari asks the terminal once, at the start (OSC 11, then
    // $COLORFGBG, term_appearance.h), and in the browser the page's prefers-color-scheme.
    std::function<std::string()> system_appearance;
  };

  // Why run() returned.
  struct RunExit {
    std::string signal;   // the signal that ended the loop, or "" (a quit action / should_close)
    bool from_os = false; // it came from take_signal rather than an interrupt key
  };

  // Run FTXUI's event loop fullscreen on the terminal: each input is fed, each iteration drains
  // rt's queued actions, and the screen redraws. Ctrl-C and Ctrl-\ are signals (SIGINT, SIGQUIT):
  // they go to the document's on_signal: program when it has one (Runtime::post_signal), and
  // otherwise end the loop; three Ctrl-Cs within two seconds always end it. Returns when the loop
  // ends. A no-op in a build without FTXUI.
  RunExit run(Runtime &rt);
  RunExit run(Runtime &rt, const RunOptions &opts);

  // The same loop over a full application: drains `app` (actions, scheduler slice, on_tick) every
  // iteration, forwards keys and pointer events the UI did not use to the document's on_key /
  // on_pointer, and returns once app.should_close() (e.g. a "quit" action) or on an interrupt the
  // document does not handle.
  RunExit run(AppRuntime &app);
  RunExit run(AppRuntime &app, const RunOptions &opts);

  // Whether this build was compiled with FTXUI.
  static bool available();

protected:
  // Hand an event the UI did not use to the document's on_key / on_pointer, the way
  // run(AppRuntime&) does: keys as a press + release pair with SDL's modifier bits, pointer events
  // at the cell's centre in px.
  void forward_to_document(AppRuntime &app, const TermEvent &e) const;
  // §5.28 the clipboard of the context menus (a right-click, Shift+F10 or the Menu key: Cut, Copy,
  // Paste and Select all in a field, Copy on a text or a notification, Copy line and Copy all in a
  // text view). clipboard_copy puts `text` on it: here an OSC 52 escape, as set_clipboard sends
  // (none hosted). clipboard_request asks for its text, which comes back as typed text to the
  // focused field: here an OSC 52 read, answered by a terminal that allows it (false hosted, where
  // there is no terminal to ask). TvisionBackend uses tvision's clipboard for both.
  virtual bool clipboard_copy(const std::string &text);
  virtual bool clipboard_request();

private:
  struct Impl;
  std::unique_ptr<Impl> m_;
  std::map<std::string, CustomDrawFn> customWidgets_; // register_widget, in both builds
  RunExit run_loop(Runtime &rt, const RunOptions &opts, const std::function<void()> &drain,
                   const std::function<bool()> &should_close,
                   const std::function<void(const TermEvent &)> &unhandled);
};

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_FTXUI_BACKEND_H

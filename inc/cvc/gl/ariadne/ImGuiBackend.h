#ifndef CVC_GL_ARIADNE_IMGUIBACKEND_H
#define CVC_GL_ARIADNE_IMGUIBACKEND_H

// ImGuiBackend — the reference Ariadne backend: renders a cvc::ariadne Widget
// tree as Dear ImGui, over cvcGL's VTK canvas (roadmap §16.1). This is the ONE
// place ImGui/VTK is touched; the Ariadne core (cvc::ariadne) stays pure libcvc.
//
// It is a guest-mode backend: VTK owns the vtkRenderWindow + the single GL
// context, and ImGui draws inside VTK's RenderEvent framebuffer via ImGuiOverlay
// (owns_loop == false — the host render pass drives Runtime::render()). Use
// install() to wire an overlay's per-frame draw callback to a Runtime.
//
// It degrades to safe no-ops when libcvc is built without CVC_ENABLE_IMGUI
// (every draw becomes an inert stub, mirroring the cvc::gl::ui:: layer).

#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/tooltip_options.h>
#include <cvc/gl/Clipboard.h>
#include <cvc/image/image.h> // set_image publishes a cvc::image for the Kind::Image raster viewer
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct ImDrawList;
struct ImGuiContext; // Dear ImGui (global namespace); forward-declared, the header stays imgui-free
struct ImFont;

namespace cvc {
class app;
namespace ariadne {
class Runtime;
}
namespace gl {
class ImGuiOverlay;

class ImGuiBackend : public cvc::ariadne::Backend {
public:
  ImGuiBackend() = default;

  cvc::ariadne::Capabilities capabilities() const override;

  bool begin_main_menu_bar() override;
  void end_main_menu_bar() override;
  bool begin_menu(const char *label) override;
  void end_menu() override;
  int begin_tray(const std::vector<TrayIcon> &icons) override;
  bool tray_button(const TrayIcon &icon) override;
  bool begin_tray_menu(const TrayIcon &icon) override;
  void end_tray_menu() override;
  void end_tray() override;
  bool menus_fit(const std::vector<std::string> &titles,
                 const std::vector<TrayIcon> &tray) override;
  bool begin_window(const char *title, const char *id, const cvc::ariadne::Size &size, float border,
                    bool *p_open = nullptr) override;
  void end_window() override;
  void seed_window_geometry(const cvc::ariadne::WindowGeom &g) override; // §11.4 (pre begin_window)
  cvc::ariadne::WindowGeom window_geometry() const override; // §11.4 (post begin_window)
  void focus_next_window() override;                         // raise edge (pre begin_window)
  void raise_next_window() override; // the same, without the focus (behind a sheet, 4.12)
  // ARIADNE_SHELL_SH20.md 5.4: no window keeps the focus from the next frame; the next window
  // opens without it.
  void focus_main_view() override;
  void next_window_unfocused() override;
  void next_window_behind(const std::vector<std::string> &ids) override; // under all of those
  // ARIADNE_SHELL.md 4.6 where the keyboard and the pointer are: the window just begun (post
  // begin_window) and the text field just drawn (post input_text / message_input).
  bool reports_focus() const override { return true; }
  bool window_focused() const override { return m_windowFocused; }
  bool window_hovered() const override { return m_windowHovered; }
  bool item_has_keyboard() const override { return m_fieldKeyboard; }
  bool next_window_maximize(bool *maximized) override;       // §5.9 a title-bar square button
  void next_window_resizable(bool resizable) override;       // §5.9 `resizable: false`: NoResize
  void next_window_drag_anywhere(bool anywhere) override;    // §5.9 moved from its body too
  void next_window_modal() override; // §5.32 the shade under it, centred, kept in front
  void reset_layout() override; // a new document: each window is laid out afresh when next drawn
  bool begin_grid(const cvc::ariadne::Layout &layout, const char *id) override;
  void grid_next_cell() override;
  void end_grid() override;
  void seed_grid_tracks(const std::vector<float> &sizes) override;   // §11.4 (pre begin_grid)
  std::vector<float> grid_tracks() const override;                   // §11.4 (post end_grid)
  void seed_grid_columns(const std::vector<float> &widths) override; // §11.4 (pre begin_grid)
  std::vector<float> grid_columns() const override;                  // §11.4 (post end_grid)
  int grid_fit_rows() const override; // Layout::fill: the rows that fit (post end_grid)
  void begin_disabled() override; // §4: ImGui::BeginDisabled (greyed, non-interactive)
  void end_disabled() override;
  // ARIADNE_SPEC.md 10.2 `font:`: ImGui::PushFont of the family's face (ImGuiOverlay's UI font,
  // monospace font or installed family) for its weight and style, at its size.
  void begin_font(const cvc::ariadne::WidgetFont &f) override;
  void end_font() override;
  void set_tooltip(const char *text) override; // §4: hover tooltip on the last item
  // §10.2: a tooltip with its map form's options (size, font, colours, a picture)
  void set_tooltip_styled(const char *text, const cvc::ariadne::TooltipOptions &o) override;
  // §8.4 the main window's canvas's, at the pointer: the canvas is on the background draw list,
  // no item, so none has to be hovered.
  void set_main_window_tooltip(const char *text, const cvc::ariadne::TooltipOptions *o) override;
  void item_badge(const char *text) override;  // §5.11: a picture's "+3", over it, dimmed
  void push_id(const char *id) override;
  void pop_id() override;

  void text_line(const char *text) override;
  void text_value(const char *label, const std::string &value) override;
  void text_line_colored(const char *text, const float rgb[3]) override;
  void text_value_colored(const char *label, const std::string &value, const float rgb[3]) override;
  // §5.26 a widget's colour: ImGuiCol_Text over the leaf between them (a button's, a menu item's).
  void begin_text_color(const float rgb[3]) override;
  void end_text_color() override;
  // §5.11 a line with pictures in it: the runs with no gap, each picture one line tall.
  bool text_runs(const std::vector<cvc::ariadne::TextRun> &runs, const float *rgb) override;
  // §5.20 a paragraph wrapped to the line's width: bold drawn twice, italic slanted, code on a
  // tinted box, each link an item (a tap or click activates it; keyboard navigation reaches it).
  cvc::ariadne::RichTextEvent rich_text(const std::vector<cvc::ariadne::TextRun> &runs,
                                        const cvc::ariadne::RichTextOptions &opts) override;
  void separator() override;
  void progress_bar(const char *label, float fraction, const std::string &overlay) override;
  // plot:, chart: and heatmap: are the core's (CV8a, chart_draw.cpp; CV8b, heatmap_draw.cpp):
  // canvases it lays out and this backend draws as it draws a canvas (canvas_imgui.cpp).
  // Kind::Canvas (canvas_imgui.cpp, docs/roadmap/ARIADNE_CANVAS.md section 6): the primitives on
  // the window's draw list inside one item, the box: fills as triangles, their edge as each says
  // (CanvasEdge: an antialiased line, none, or ImGui's convex fill), hairlines, texts in their
  // faces (turned where they turn), pictures and sprite batches, each run of one picture one draw
  // call, sampled as each says. Its texts are measured as it draws them. The core maps the pointer
  // and hit tests.
  cvc::ariadne::CanvasEvent canvas(const char *label,
                                   const cvc::ariadne::CanvasSpec &spec) override;
  std::array<float, 2> measure_text(const std::string &text, float size_px) const override;
  std::array<float, 2> measure_styled_text(const std::string &text, float size_px,
                                           unsigned style) const override;
  float canvas_text_size() const override;
  void text_rgb(float rgb[3]) const override;
  bool ui_rgba(cvc::ariadne::UiRole role, float rgba[4]) const override;
  bool plot_rgba(bool hovered, float rgba[4]) const override;
  float control_rounding() const override;
  // What drawing the last canvas put on the draw list: counts a test or a bench reads (section
  // 13.4: work counts are asserted, times only recorded).
  struct CanvasDrawStats {
    std::size_t prims = 0;      // primitives drawn
    std::size_t vertices = 0;   // ImDrawVerts written
    std::size_t indices = 0;    // ImDrawIdx written
    std::size_t draw_calls = 0; // draw commands holding them (consecutive ones of a texture merge)
    std::size_t samplers = 0;   // sampler changes asked of the renderer (sampling: nearest)
    std::size_t pictures = 0;   // pictures and sprite batches drawn (their textures were ready)
  };
  const CanvasDrawStats &last_canvas_draw() const { return m_canvasDraw; }
  // Kind::Table: ImGui's own header cell (TableHeader: its background, lit under the pointer) in
  // the table's header row (begin_grid's Layout::header_row); the text, a click on it.
  bool table_header(const std::string &label, int dir, bool sortable) override;
  // Kind::Table's selectable rows: a Selectable spanning every column under the row's cells (its
  // highlight the row's background), as tall as the row was last frame, so a click on any text in
  // the row is the row's and a cell's button keeps its own; a double-click or Enter activates it,
  // a right-click asks for its menu. end_table_row keeps the row's height for the next frame.
  cvc::ariadne::TableRowEvent begin_table_row(const char *id, int row,
                                              const cvc::ariadne::TableRowOptions &o) override;
  void end_table_row() override;
  // Kind::Tree: ImGui tree nodes, each node a line (its depth an indent, a branch's arrow opening
  // it, the selected ones lit), in a scrolling box `rows` lines tall when it has rows; a click on
  // the text selects, a double-click or Enter activates, a right-click asks for its menu, and the
  // arrow keys move and open as ImGui's keyboard navigation does.
  cvc::ariadne::TreeEvent tree(const char *label, const char *id,
                               const cvc::ariadne::TreeView &view) override;
  // Kind::Settings (settings_imgui.cpp): a collapsing header for each branch under the root and a
  // tree node for each deeper one, a reset on a header whose keys can be reset; each key a row of
  // its name, its editor (a checkbox, a slider by ratio over a wide range, a field, a combo, or a
  // read-out) and a reset while it is not its default, with its tooltip; a search box above.
  cvc::ariadne::SettingsEdit settings(const char *label, const char *id,
                                      const cvc::ariadne::SettingsSpec &spec) override;
  void spinner(const char *label, double seconds, bool ascii) override; // a turning arc
  bool button(const char *label) override;
  bool view_is_phone() const override; // §5.14 under 500 CSS px on its short side
  // §5.27 a button with a picture (a published image, a line tall or look.icon_h) and/or the
  // chosen one of a row: drawn pressed in (sunken, darker, its content nudged down and right),
  // and the others raised beside it.
  bool button_with(const char *label, const cvc::ariadne::ButtonLook &look) override;
  bool menu_item_action(const char *label) override;
  // ARIADNE_SHELL.md 4.9 an action item with its icon (a published image) or its letter tile, a
  // line tall, in the menu's icon column before the label; menu_icon_px is that line in device px.
  bool menu_item_with(const char *label, const cvc::ariadne::MenuItemLook &look) override;
  bool begin_menu_with(const char *label, const cvc::ariadne::MenuItemLook &look) override;
  int menu_icon_px() const override;
  bool item_clicked() override; // §4.6 widget on_click: ImGui::IsItemClicked() on the last item
  bool item_hovered() override; // §4.6 widget on_hover: ImGui::IsItemHovered() on the last item
  bool item_shows_tooltip() override; // §10.2
  bool item_visible() override; // §5.13 autoplay: ImGui::IsItemVisible() on the last item
  // §5.11 size: "N%": GetContentRegionAvail().x in the document's px; in a window that fits its
  // content, at least `at_least`.
  float available_width(float at_least) const override;
  void begin_max_width(float px) override;
  void end_max_width() override;
  void begin_scroll(const char *id) override; // §3.0.2 a child window of room_below()'s height
  void end_scroll() override;
  // The room left below the cursor in the current window, in screen px, down to its content's
  // bottom: measured on the window's own content rect, which holds in a grid's cell as anywhere (a
  // cell's own room is not the window's), less the bottom padding of each grid row it sits in
  // (left in, the window would scroll by that much). < 0 in a window that fits its content, which
  // has no room of its own to share. A viewport's fill: and a group's scroll: take it.
  static float room_below();
  bool item_dragged() override; // §4.6 widget on_drag: IsItemActive() && IsMouseDragging() on it
  bool item_drag_started() override; // §4.6 on_drag_start: ImGui::IsItemActivated() (gesture begin)
  bool item_drag_ended() override;   // §4.6 on_drag_end: ImGui::IsItemDeactivated() (gesture end)
  bool item_pointer(float &x, float &y, float &dx, float &dy, int &button) override; // §4.6 event.*
  // §4.6 a group that is one item: an InvisibleButton over its area once it is laid out, which a
  // button inside it hides (a click there is the button's), lit under the content (a draw-list
  // channel below it) while hovered with `highlight`.
  void begin_item_group(const char *id, const cvc::ariadne::ItemGroupOptions &opts) override;
  void end_item_group() override;
  // §5.30 a document's context_menu:, one of the context menus (§5.28): an item's area is an ImGui
  // group, the item drawn last inside it staying the last item. A menu a text, a field or a
  // picture inside it opens takes the area's items after its own, under a separator; elsewhere
  // over the area a right-click released without a drag (a drag pans a view), a long press on a
  // touch screen, or the Menu key or Shift+F10 opens a menu of the area's items alone. One menu a
  // frame: the innermost asks first.
  void begin_context_area(const char *id, cvc::ariadne::ContextMenuOver over) override;
  void end_context_area() override;
  bool begin_context_menu(const char *id, cvc::ariadne::ContextMenuOver over,
                          cvc::ariadne::ContextMenuOpen &opened) override;
  void end_context_menu() override;
  // (clipboard-set TEXT): cvc::gl::clipboard::set on the document's app (SDL's, the platform's, the
  // browser's navigator.clipboard, which wants the click's user activation: an action a frame later
  // still has it).
  bool set_clipboard(cvc::app &app, const std::string &text) override;
  // §10.8 (file-pick): the system's file dialog, through SDL (Windows' and macOS' own, a desktop
  // portal or zenity on Linux), where SDL's video is up (cvcGL's SDL window). SDL may answer on
  // another thread; the answer reaches the program at the next frame (begin_frame). False
  // elsewhere: a browser page asks its <input type=file>, and under VTK's own window the core draws
  // its "Open file" window with this backend's widgets.
  bool pick_files(const cvc::ariadne::FilePickRequest &req,
                  cvc::ariadne::FilePickDone done) override;
  // Hands a file dialog's answer to the program that asked (pick_files), and sees a touch screen's
  // long press (§5.28).
  void begin_frame() override;
  // §5.28 after the document's windows: the Select text window, a refused browser Paste's hint, and
  // the browser's armed Copy or Paste (cvc::gl::clipboard::arm).
  void end_frame() override;
  // §5.28 the next text or menu item copies `text` from its context menu.
  void next_item_copy(const std::string &text) override;
  // §5.29 the picture just drawn offers Save image... / Save video... in its context menu. In a
  // browser its opening asks the core to fetch the bytes (media_save_prepare), and the page's
  // pointer release over the item downloads them (browser_save_arm).
  void item_save(const cvc::ariadne::MediaSave &m) override;
  // §5.29 SDL3's Save dialog, where SDL's video is up (not in a browser): it opens in the user's
  // Downloads folder with the name filled in, and answers from begin_frame. False when one is open
  // already, or there is no SDL: the core then uses the Downloads folder itself.
  bool ask_save_path(const cvc::ariadne::SavePathRequest &req,
                     cvc::ariadne::SavePathDone done) override;
  // The window's fullscreen, as the host does it (AriRuntime: the VTK / SDL window natively,
  // requestFullscreen on the canvas in a browser): `set(on)` asks and says whether it could, `is()`
  // says whether the window covers the screen now. Until one is installed, (fullscreen ON)
  // answers #f.
  void set_fullscreen_handler(std::function<bool(bool)> set, std::function<bool()> is);
  bool set_fullscreen(bool on) override;
  bool is_fullscreen() const override;
  // §5.13 the fullscreen view: a borderless black window over the whole viewport, its content in
  // the document's px; Esc leaves.
  cvc::ariadne::FullscreenView begin_fullscreen_view() override;
  void end_fullscreen_view() override;

  cvc::ariadne::BoolEdit menu_item_toggle(const char *label, bool current) override;
  cvc::ariadne::BoolEdit checkbox(const char *label, bool current) override;
  cvc::ariadne::IntEdit slider_int(const char *label, const char *key, int current, int lo,
                                   int hi) override;
  cvc::ariadne::DoubleEdit slider_double(const char *label, const char *key, double current,
                                         double lo, double hi, const char *fmt) override;
  cvc::ariadne::DoubleEdit slider_double_log(const char *label, const char *key, double current,
                                             double lo, double hi, const char *fmt) override;
  cvc::ariadne::IndexEdit combo(const char *label, int current_index,
                                const std::vector<std::string> &options) override;
  cvc::ariadne::IndexEdit radio(const char *label, int current_index,
                                const std::vector<std::string> &options, bool row) override;
  // §5.26 each option's button and text in its own colour.
  cvc::ariadne::IndexEdit
  radio_colored(const char *label, int current_index, const std::vector<std::string> &options,
                bool row, const std::vector<cvc::ariadne::ItemColor> &colors) override;
  // An ImGui tab bar. The selection follows `current` (a write to the tab's key from anywhere
  // selects that tab); a click on another tab is reported as the pick.
  cvc::ariadne::IndexEdit tab_bar(const char *label, const char *id, int current,
                                  const std::vector<std::string> &labels) override;
  // A list box of selectable rows, `o.rows` tall, with Add and Remove (disabled with nothing
  // selected) under it.
  cvc::ariadne::ListEdit list(const char *label, const char *id, int current,
                              const std::vector<std::string> &items,
                              const cvc::ariadne::ListOptions &o) override;
  void focus_next_widget() override;
  cvc::ariadne::StringEdit input_text(const char *label, const char *key,
                                      const std::string &current, bool masked) override;
  // A message field: one line that grows to opts.max_lines as the text wraps or Shift+Enter adds
  // lines (an InputTextMultiline with CtrlEnterForNewLine, under which Enter validates and
  // Shift/Ctrl+Enter add a line); Enter sends and keeps the focus in the field.
  cvc::ariadne::MessageEdit message_input(const char *label, const char *key,
                                          const std::string &current,
                                          const cvc::ariadne::MessageInputOptions &opts) override;
  // A scrollable text buffer in a bordered child window. Only the lines in view are drawn: the
  // wrapped layout is kept per key and redone only when the text or the width changes. It stays
  // at the bottom while lines arrive (follow), and lines added above keep what is in view where it
  // is. Height 0 fills the window less what the window draws after it, as measured last frame.
  // Right-click copies the text.
  cvc::ariadne::TextViewEvent text_view(const char *label, const char *key, const std::string &text,
                                        const cvc::ariadne::TextViewOptions &opts) override;
  cvc::ariadne::ColorEdit color(const char *label, const float rgb[3]) override; // §G7 RGB picker
  cvc::ariadne::ColorEdit color_hex(const char *label, const float rgb[3]) override; // #rrggbb
  // CV8c: what the core's own tf_editor (drawn on canvas()) asks of ImGui: a picker in a popup of
  // its own (ColorPicker4, `ref` beside the colour picked), its file dialog's popup, its tooltips
  // with a colour swatch, its axis and table drawn after the canvas with the canvas kept the last
  // item, and ImGui's clock and hover delays.
  bool begin_popup(const char *id, bool open) override;
  void end_popup() override;
  void close_popup() override;
  void same_line() override;
  cvc::ariadne::ColorEdit color_picker(const char *label, const float rgb[3],
                                       const float ref[3]) override;
  bool begin_tooltip(bool always) override;
  void end_tooltip() override;
  void swatch(const float rgb[3]) override;
  void begin_trailer() override;
  void end_trailer() override;
  double ui_seconds() const override;
  float hover_delay(bool brief) const override;

  // Novel-primitive custom widgets (§16.1b): a host registers a raw-ImGui draw fn for
  // a custom_type; custom_widget() dispatches to it. The draw fn gets the bound value
  // as a string (value-in) and the Widget (props/label) and returns the edit; the
  // Ariadne core owns the cvc::state read/write. An unregistered type -> {handled:
  // false} -> the core draws a placeholder. Use this for widgets the compositional
  // register_widget_type can't express (a colour wheel, a shader canvas).
  using CustomDrawFn = std::function<cvc::ariadne::CustomEdit(const std::string &current,
                                                              const cvc::ariadne::Widget &w)>;
  // Registering also declares the type to `app`'s documents (register_known_widget_type).
  void register_widget(cvc::app &app, std::string custom_type, CustomDrawFn draw);
  cvc::ariadne::CustomEdit custom_widget(const char *type, const std::string &current,
                                         const cvc::ariadne::Widget &w) override;

  // Publish/update a named image the Kind::Image raster viewer displays (a nav grid colorized to a
  // cvc::image, updated each frame). The image is copied (COW) and uploaded to a GL texture lazily
  // inside draw_image (on the render thread, where the GL context is current). Call it from the
  // host loop; draw_image references it by the name a `- image:` widget's src/bind resolves to.
  void set_image(const std::string &name, const cvc::image &img) override;
  bool draw_image(const char *name, float width) override; // §raster viewer (ImGui::Image over GL)
  // §5.11 a document px in framebuffer pixels: the UI's scale (ui_px) times the display's
  // framebuffer scale.
  double display_scale() const override;
  // §5.11 lazy loading: ImGui::IsRectVisible on the room draw_image would take at the cursor, grown
  // by the display's size each way; false in a window that skips its items (collapsed).
  bool image_near_view(float width, float aspect) const override;
  void reserve_image(float width, float aspect) override; // ImGui::Dummy of that room
  // Free the texture and pixels published as `name` (Runtime::render calls it, GL current).
  void drop_image(const std::string &name) override;
  // §5.12 a container's background: the content between the two goes on a draw-list channel above
  // the picture, which is drawn once the content's area is known (a window's inner area).
  void begin_backdrop(const cvc::ariadne::Backdrop &bd) override;
  void end_backdrop() override;
  // §5.31 the main window, on the background draw list under every window (ARIADNE_SHELL.md 4.14):
  // its colour over the whole display, then its picture's quads, or the gradient's bands.
  void draw_main_window(const cvc::ariadne::MainWindowDraw &mw) override;
  // ARIADNE_CANVAS.md 5.1 the display in the document's px, and the pointer's units a px.
  std::array<float, 4> main_window_area() const override;
  // ARIADNE_SHELL.md 4.14 the main view's frame rate, on the background draw list too: at the top
  // right below the main menu bar, in the monospace font (ImGuiOverlay::monoFont).
  void draw_frame_rate(const std::string &text) override;
  // ARIADNE_SHELL.md 4.14 an application's settings page: a collapsing header, open at first.
  bool begin_section(const char *title, const char *id) override;
  void end_section() override {}
  bool draw_image_fit(const char *name, float box_w, float box_h) override;

  // Convenience: install `rt`'s per-frame walk as `overlay`'s draw callback, so
  // VTK drives Runtime::render() once per rendered frame. Call after
  // rt.set_backend(this). `rt` must outlive the overlay's callback.
  void install(cvc::ariadne::Runtime &rt, ImGuiOverlay &overlay);

  // docs/roadmap/ARIADNE_THEMES.md 5.2 the look: its style (ui_theme_imgui.h) handed to the
  // overlay install() wired (setBaseStyle), or, with none, written into the current context's
  // style at its scale; the UI's size when a `scale` leaf chose one (the host's own size again
  // when the leaf goes); and the tray's tones, the backdrops and the chart's slots from its
  // roles. `default` keeps today's fixed colours for the roles nothing changed.
  void apply_ui_look(const cvc::ariadne::UiLook &look) override;
  cvc::ariadne::UiLookSupport ui_look_support() const override;
  // The host tells the system's dark or light (Runtime::set_system_appearance): SDL3's in a
  // window, the page's prefers-color-scheme in a browser (AriRuntime). Mirrored as
  // ariadne.appearance.honours.system_mode.
  void set_tells_system_mode(bool on) { m_tellsSystemMode = on; }
  // Called with each look after it is applied: the page's variables in a browser (AriRuntime).
  using UiLookHandler = std::function<void(const cvc::ariadne::UiLook &)>;
  void set_ui_look_handler(UiLookHandler handler) { m_lookHandler = std::move(handler); }
  // The look last applied; nullptr before the first.
  const cvc::ariadne::UiLook *ui_look() const { return m_look.get(); }

  // Make `ctx` the current Dear ImGui context of the module this backend runs in (libcvcGL), for a
  // host that created the context itself rather than through ImGuiOverlay. Where imgui is a static
  // library linked into both the host and libcvcGL (the cvcpkg Windows imgui), each copy keeps its
  // own current context, so without this the backend sees none and crashes. With ImGuiOverlay, or
  // a shared imgui, it is not needed and harmless. Pass nullptr before destroying `ctx`.
  static void setImGuiContext(ImGuiContext *ctx);

  // After each menu title (begin_menu) and action or toggle item of a menu bar's menus (a Windows
  // menu's windows are toggles): its label and screen rect (x0, y0, x1, y1), for a test or a tool
  // driving the menus of a backend it does not own (an AriRuntime's). Empty: none.
  using MenuItemProbe = std::function<void(const std::string &label, const float rect[4])>;
  void set_menu_item_probe(MenuItemProbe probe) { m_menuItemProbe = std::move(probe); }
  // For the same test or tool: the window ImGui gives the keys to, by its ImGui name ("title###id";
  // the root of a child window's), "" with none; and the size of the screen ImGui lays out, whose
  // units the probe's rects are in (0 x 0 before its first frame).
  static std::string focused_window();
  static void display_size(float &w, float &h);

protected:
  // settings() calls this after each key's row, with the screen rects (x0, y0, x1, y1) of its
  // editor and of its reset button (all 0 when it has none): for a test or a tool driving a row.
  virtual void settings_row_drawn(const cvc::ariadne::SettingsNode &row, const float editor[4],
                                  const float reset[4]) {
    (void)row;
    (void)editor;
    (void)reset;
  }
  // §5.28 after each item of a context menu, and each button of the Select text window: its label
  // and screen rect (x0, y0, x1, y1), for a test or a tool driving the menu.
  virtual void context_item_drawn(const char *label, const float rect[4]) {
    (void)label;
    (void)rect;
  }
  // §5.28 how a field's Paste reads the clipboard: cvc::gl::clipboard's readIsAsync, beginRead
  // and pollRead. In a browser the read answers later, once the browser has asked the user (its
  // own Paste button in Firefox and Safari, a permission in Chrome), or is refused. A test stands
  // in for a browser's here.
  virtual bool clipboard_read_is_async();
  virtual int clipboard_begin_read();
  virtual cvc::gl::clipboard::ReadState clipboard_poll_read(int ticket, std::string &text);
  // §5.28 in a browser, a field's context menu is the browser's own, over the page's editor (see
  // cvc::gl::clipboard::Field): cvc::gl::clipboard's fieldMenuIsBrowsers, armField,
  // fieldMenuTaken and pollField. A test stands in for a browser's page here.
  virtual bool field_menu_is_browsers();
  virtual void field_menu_arm(const cvc::gl::clipboard::Field *field);
  virtual bool field_menu_taken(unsigned id);
  virtual bool field_menu_poll(cvc::gl::clipboard::Field &out);
  // A canvas's picture (canvas_imgui.cpp): the texture the picture published as `name` is drawn
  // from, and its W x H; 0 when there is none yet. By default the published image's GL texture
  // (image_texture). A test without GL stands in its own textures here.
  virtual unsigned int canvas_texture(const char *name, int &W, int &H);

private:
  // §10.2 a tooltip with its options, shown now (set_tooltip_styled once its item is hovered).
  void show_styled_tooltip(const char *text, const cvc::ariadne::TooltipOptions &o);
  // §10.8 the file dialog out (pick_files), shared with SDL's callback until it answers.
  struct FileDialog;
  std::shared_ptr<FileDialog> m_fileDialog;
  // §5.29 the Save dialog out (ask_save_path), shared with SDL's callback until it answers.
  struct SaveDialog;
  std::shared_ptr<SaveDialog> m_saveDialog;

  // begin_trailer's: the last item before each open trailer, restored by end_trailer (CV8c).
  struct Trailers;
  std::shared_ptr<Trailers> m_trailers;

  // ImGui style vars pushed per open window (WindowBorderSize, §3.0.3b), popped
  // in end_window. A stack so window nesting is correct.
  std::vector<int> m_windowStylePushes;

  // Per open grid (§3.0.3b). A grid is realized either as an ImGui table (columns
  // + optional per-row min-heights) or, when resizable with row tracks, as a
  // vertical split-pane stack with draggable seams (row splitter). Held on a
  // stack so nested grids compose. No ImGui types here (backend-header-clean).
  struct GridState {
    bool split = false;     // split-pane mode vs table mode
    bool flow = false;      // a horizontal row with no col_widths: cells side by side
    bool resizable = false; // table mode: draggable columns, whose widths persist (§11.4)
    bool header = false;    // table mode: its first row is a header row (Layout::header_row)
    int cols = 1;
    int cell = 0;              // cells emitted so far
    std::vector<float> row_px; // resolved row heights (px; 0 = auto/fit)
    // split mode: ImGui-storage KEYS (salted ImHashStr) for each pane's live height. We store keys,
    // NOT float* — a GetFloatRef that inserts a new key can realloc the storage's backing vector
    // and dangle a cached pointer, so we re-resolve by key at each use (grid_next_cell drag,
    // end_grid snapshot), by which point every slot exists and no further insert can happen.
    // unsigned int == ImGuiID, so the header stays free of ImGui types.
    std::vector<unsigned int> pane_keys;
    float split_long_axis = 0.0f; // split mode: the seam's cross length
    int color_pushes = 0;         // table border-colour style pushes to pop
    // flow mode: the ImGui-storage key its cells' widths (last frame's) hang off, the screen x of
    // its left edge and of the right edge past which a cell goes to the next line.
    unsigned int flow_key = 0;
    float flow_left = 0.0f;
    float flow_right = 0.0f;
    // table mode, Layout::fill: its FillTable's key (an ImGuiID), whether its px columns stretch
    // (fill_w), whether its window has a height of its own to fill and how much of it the table
    // was given (room), and the screen y its first rows started at (header, rows 1 and 2).
    bool fill = false;
    bool fill_w = false;
    bool fill_room = false;
    float room = 0.0f;
    unsigned int fill_key = 0;
    std::vector<float> row_y;
    // table mode, in a window that fits its content: whether each column comes after a stretch
    // one (its left edge moves with the window's width), and the window's ideal right edge (an
    // ImGui IdealMaxPos.x) as the current cell began, which such a cell leaves as it found it.
    bool fits = false;
    std::vector<bool> after_stretch;
    float ideal_x = 0.0f;
  };
  std::vector<GridState> m_grids;
  // A table that fills its window (Layout::fill), kept across frames under its ImGui id: its px
  // columns' least widths (logical px: authored, persisted, or as the user's drag left them, in
  // proportion, totalling what they did), each column's width last frame (screen px), the
  // header's and a row's heights last frame, and, as a text view's height 0 does, what its window
  // drew after it (below; end_y is the window's cursor right after the table).
  struct FillTable {
    std::vector<float> least;
    std::vector<float> drawn;
    float head_h = 0.0f, row_h = 0.0f;
    float below = 0.0f, end_y = 0.0f;
  };
  std::unordered_map<unsigned int, FillTable> m_fillTables;
  unsigned int m_lastFillTable = 0; // the last filling table drawn in m_lastFillWindow
  void *m_lastFillWindow = nullptr; // an ImGuiWindow*
  int m_lastFitRows = -1;           // grid_fit_rows(): the last grid's
  // Whether the next widget is a cell of a horizontal row with no col_widths (its cells side by
  // side): a slider there leaves the cells after it their room.
  bool in_flow_row() const { return !m_grids.empty() && m_grids.back().flow; }
  // The room left on the current line, in screen px: to the line's right edge (a window's, a
  // table cell's); in a window whose width fits its content, to the view's right edge instead, so
  // a phone's narrow window wraps what would run past it (as rich_text does).
  float line_room() const;
  // A line of text that wraps at a word where it is wider than line_room(); rgb tints it.
  void fitted_text(const char *text, const float *rgb);

  // §11.4 geometry persistence. The core seeds the NEXT window / grid before begin_* and reads the
  // current geometry back after. m_pendingSeed / m_pendingTracks are consumed by the next
  // begin_window / begin_grid; m_lastWindowGeom / m_lastGridTracks are the snapshots
  // window_geometry() / grid_tracks() return. No ImGui types (backend-header-clean).
  cvc::ariadne::WindowGeom m_pendingSeed;
  bool m_haveSeed = false;
  // ARIADNE_SHELL.md 4.6 the last window begun had the focus / the pointer; the last text field
  // drawn was being typed into.
  bool m_windowFocused = false, m_windowHovered = false, m_fieldKeyboard = false;
  // The menubar's tray this frame: where its next icon goes (screen x), and whether it is drawn at
  // all (not when even the overflow icon has no room beside the menus).
  float m_trayX = 0.0f, m_trayY = 0.0f;
  bool m_trayShown = false;
  // Where this frame's tray began (its left edge), so a second bar's tray goes left of it.
  int m_trayFrame = -1;
  float m_trayLeft = 0.0f;
  // Where the bar's menus ended: end_tray puts the cursor back there, so a bar begun again this
  // frame (ImGui appends to it from the cursor) goes on after the menus, not past the tray.
  float m_menusEndX = 0.0f, m_menusEndY = 0.0f;
  bool m_trayOpen = false;
  cvc::ariadne::WindowGeom m_lastWindowGeom;
  // §5.9 the next window's tree.<id>.maximized, and each maximized window's way back: where it was
  // and, unless it fits its content, its size.
  bool *m_maximize = nullptr;
  bool m_resizable = true; // §5.9 the next window's `resizable:`
  bool m_dragAnywhere = false; // §5.9 the next window's `drag_anywhere:`
  bool m_modal = false;    // §5.32 the next window is a modal one (next_window_modal)
  bool m_lift = false;     // the next window to the front, not focused (raise_next_window)
  bool m_focusMain = false; // SH20 focus_main_view: FocusWindow(nullptr) at the next begin_frame
  bool m_unfocused = false; // SH20 next_window_unfocused: the next Begin, NoFocusOnAppearing
  std::vector<std::string> m_behind; // the next window opens behind these (next_window_behind)
  struct Unmaximized {
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    bool sized = false;
  };
  std::unordered_map<std::string, Unmaximized> m_unmaximized;
  std::vector<float> m_pendingTracks;
  bool m_haveTracks = false;
  std::vector<float> m_lastGridTracks;
  std::vector<float> m_pendingColumns; // the same, for a resizable table's column widths
  bool m_haveColumns = false;
  std::vector<float> m_lastGridColumns;

  // Windows that came with no place of their own (no authored pos, nothing persisted) are placed
  // down the left of the viewport, one under another, in columns: once, when they open. Each window
  // id maps to where it was put last frame, until it is placed measured (its second frame); then it
  // leaves the flow and stays where it is, as any other window does. One the user drags before that
  // leaves it too. The cursor restarts each frame. The windows that stand where they are (every
  // window not being placed) are in the flow's way, as last frame drew them: a window being placed
  // goes below one it would cover.
  struct FlowSpot {
    float x = -1.0f, y = -1.0f;
    unsigned int window = 0; // its ImGuiID, to tell it from the windows in the flow's way
  };
  struct FlowRect {
    float x0, y0, x1, y1;
  };
  std::unordered_map<std::string, FlowSpot> m_flow;
  std::vector<FlowRect> m_flowObstacles;
  int m_flowFrame = -1;
  float m_flowX = 0.0f, m_flowY = 0.0f, m_flowColumnW = 0.0f;
  // Windows that fit their content and opened at a place of their own before ImGui had measured
  // them: the next frame moves each in again, measured, until all of it shows (§5.8).
  std::unordered_set<std::string> m_placedUnmeasured;
  // The work area each window was last drawn in: when the view gets smaller, a window that showed
  // in full there moves back in (§5.8).
  std::unordered_map<std::string, FlowRect> m_lastView;
  // A window moved in to fit the view (where it opened, or when the view got smaller) keeps its
  // home, the place and size it had without the move, and heads back to it as far as the view
  // allows, until it is there or the user moves or resizes it (§5.8).
  struct Home {
    float x = 0.0f, y = 0.0f; // its place
    float w = 0.0f, h = 0.0f; // its size; 0: it fits its content
    float placedX = 0.0f, placedY = 0.0f, placedW = 0.0f, placedH = 0.0f; // where it was last put
  };
  std::unordered_map<std::string, Home> m_home;
  // On a phone, the windows whose authored place did not fit the view open collapsed instead, their
  // title bars one under another from the top of the view (§5.14): how many have, since the
  // document was laid out.
  int m_stacked = 0;

  // reset_layout(): the windows drawn since, by id. A window's first draw after it takes its
  // authored place and size (or rejoins the flow) though ImGui still holds the last document's.
  bool m_relayout = false;
  std::unordered_set<std::string> m_relaid;
  std::unordered_set<std::string> m_relaidGrids; // ... and grids: their authored sizes again
  // §5.8 windows that fit their content which the user has resized by an edge or the corner
  // (fit_grips): the size is theirs from then on, as FTXUI's and tvision's are, until a double
  // click on the corner fits the window again, or a new document (reset_layout).
  std::unordered_set<std::string> m_userSized;
  // The drag of one of those grips: the grip's ImGui id, its window, the window's size and the
  // pointer where it began, and which way it resizes (1 or 0 on each axis).
  struct FitDrag {
    unsigned int grip = 0;
    std::string window;
    float w0 = 0.0f, h0 = 0.0f, x0 = 0.0f, y0 = 0.0f;
    float ax = 0.0f, ay = 0.0f;
  };
  FitDrag m_fitDrag;
  // After Begin, for a window that fits its content: its right edge, bottom edge and bottom-right
  // corner, which ImGui gives such a window none of (an AlwaysAutoResize window has no resize).
  void fit_grips(const std::string &id);
  int m_resetFrame = -1; // the frame reset_layout() came before: nothing is in the flow's way yet

  // Host-registered raw-ImGui draw fns for custom widget types (register_widget).
  std::unordered_map<std::string, CustomDrawFn> m_customWidgets;

  // Host-published images (Kind::Image). Each keeps its source cvc::image + a lazily-created GL
  // texture; `dirty` forces a re-upload after set_image. Textures are process-lifetime (freed at
  // exit) — deleting them would need a live GL context the destructor cannot assume.
  struct PublishedImage {
    cvc::image img;
    unsigned int tex = 0; // GL texture id (0 = not yet created)
    bool dirty = true;    // needs (re-)upload
  };
  std::unordered_map<std::string, PublishedImage> m_images;
  // §5.20 rich texts drawn this frame, per id-stack key (ImGuiID): the next one's place among
  // them, so each paragraph's links have ids of their own frame after frame.
  int m_richFrame = -1;
  std::unordered_map<unsigned int, int> m_richSeen;
  // ARIADNE_SPEC.md 10.2 the font scopes open in the walk, innermost last: each one's family ("ui",
  // "mono" or an installed one), its text_style bits (bold, italic), and whether it pushed an ImGui
  // font. The families no font directory has, warned of once each.
  struct FontScope {
    std::string family = "ui";
    unsigned style = 0;
    bool pushed = false;
  };
  std::vector<FontScope> m_fontScopes;
  mutable std::unordered_set<std::string> m_missingFamilies;
  // The face of `family` for text_style bits `style` (bold 1, italic 2) among the context's fonts:
  // its own file for exactly that style, or null where it has none (or no such family is loaded).
  ImFont *family_face(const std::string &family, unsigned style) const;
  // ARIADNE_SPEC.md 10.2 the face and size `f` asks for inside the scope `s`, which takes its
  // family and style: a widget's `font:` (begin_font) or a tooltip's (set_tooltip_styled). The
  // face is null where the family has none (the current font stands), and `size` 0 where `f`
  // keeps the current size; else px before the UI's scale, as ImGui::PushFont takes it.
  ImFont *scope_face(const cvc::ariadne::WidgetFont &f, FontScope &s, float &size) const;
  // What a rich text's and a canvas's runs draw in, by text_style bits (bold 1, italic 2), null
  // where a style has no file of its own: `own` the current font and its family's other faces,
  // `mono` the monospace font's, for code.
  void text_faces(ImFont *own[4], ImFont *mono[4]) const;
  // The GL texture image `name` is published under, uploaded first if it changed, and its size in
  // W x H; 0 when nothing is published under it. Render thread (the GL context current).
  unsigned int image_texture(const char *name, int &W, int &H);

  // §5.12 backdrops open in this frame, innermost last (a splitter each, so they nest).
  struct BackdropFrame;
  std::vector<std::shared_ptr<BackdropFrame>> m_backdrops;
  // §5.26 ImGuiCol_Text pushes begin_text_color made that end_text_color pops.
  int m_textColorPushes = 0;
  cvc::ariadne::IndexEdit radio_options(const char *label, int current_index,
                                        const std::vector<std::string> &options, bool row,
                                        const std::vector<cvc::ariadne::ItemColor> *colors);
  // §4.6 item groups open in this frame, innermost last; the last one closed (its button's
  // ImGuiID) and whether it was clicked.
  struct ItemGroupFrame;
  std::vector<std::shared_ptr<ItemGroupFrame>> m_itemGroups;
  // §3.0.2 groups with max_width: open, innermost last: the window's work and content right edges
  // before (restored at the end), the indent that centres the column, and its right edge.
  struct MaxWidthFrame {
    float work_max_x = 0.0f;
    float content_max_x = 0.0f;
    float indent = 0.0f;
    float right = 0.0f;
  };
  std::vector<MaxWidthFrame> m_maxWidths;
  // §3.0.2 groups with scroll: open, innermost last: whether each opened a child window (not in a
  // window that fits its content).
  std::vector<bool> m_scrolls;
  unsigned int m_groupHitId = 0;
  bool m_groupHit = false;
  // §5.30 the document's context areas open, innermost last (true: an item's, an ImGui group); the
  // last item area closed, as a screen rect (min x, min y, max x, max y). Which menu is open, and
  // the areas' ids, are ContextMenus'.
  std::vector<bool> m_contextAreas;
  float m_contextRect[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  // Kind::Table rows open (begin_table_row .. end_table_row), innermost last: the ImGui-storage key
  // its height is kept under (an ImGuiID) and the screen y its Selectable starts at.
  struct TableRowFrame {
    unsigned int height_key = 0;
    float top = 0.0f;
  };
  std::vector<TableRowFrame> m_tableRows;
  std::function<bool(bool)> m_setFullscreen; // set_fullscreen_handler
  MenuItemProbe m_menuItemProbe;             // set_menu_item_probe
  // The look (apply_ui_look): the overlay install() wired, the look, and the overlay's own UI size
  // while a `scale` leaf holds it (-1 while none does).
  ImGuiOverlay *m_overlay = nullptr;
  std::shared_ptr<const cvc::ariadne::UiLook> m_look;
  float m_hostUiScale = -1.0f;
  bool m_tellsSystemMode = false;
  UiLookHandler m_lookHandler;
  // The context's own style, for a host with no overlay (setImGuiContext): what a look is built
  // on. Taken at the first look.
  struct HostStyle;
  std::shared_ptr<HostStyle> m_hostStyle;
  void probe_menu_item(const char *label);   // the last item, to m_menuItemProbe
  std::function<bool()> m_isFullscreen;
  bool m_inFullscreenView = false; // between begin_ and end_fullscreen_view: an ImGui window open

  // A settings editor's number while its slider is held (settings_imgui.cpp), by key path: the
  // value the slider shows when `commit: release` keeps it out of state until the release.
  std::unordered_map<std::string, double> m_settingNumbers;
  // What drawing the last canvas put on the draw list (canvas_imgui.cpp): last_canvas_draw.
  CanvasDrawStats m_canvasDraw;
  // A canvas's background and primitives on `dl`, in the box (x0, y0)-(x1, y1) of screen px at `s`
  // screen px a document px: what canvas() draws in its window, and draw_main_window across the
  // main window (draw_main_canvas, on the background draw list). m_canvasDraw says what it cost.
  void draw_canvas_on(ImDrawList *dl, const cvc::ariadne::CanvasSpec &spec, float x0, float y0,
                      float x1, float y1, float s);
  void draw_main_canvas(const cvc::ariadne::CanvasSpec &spec);

  // Per-key in-progress InputText / InputInt text. Follows the value in state while no field is
  // active and holds the edit while one is — the string counterpart of cache_int/cache_float.
  std::unordered_map<std::string, std::string> m_textEdits;
  // Each tab bar's selection as this backend last asked ImGui for it (tab_bar), by bar id: a
  // different `current` is a write from outside, which selects that tab.
  std::unordered_map<std::string, int> m_tabSelected;

  // Per-key message fields: the text being written, and whether to take the focus back next frame
  // (sending a message ends ImGui's edit).
  struct MessageField {
    std::string text;
    bool refocus = false;
    std::string reported; // live: the text it last reported (a draft in state otherwise is new)
  };
  std::unordered_map<std::string, MessageField> m_messageFields;
  // Per-key text views (ImGuiBackend.cpp): the layout, the scroll and the top trigger.
  struct TextViewState;
  std::unordered_map<std::string, std::shared_ptr<TextViewState>> m_textViews;
  // The last text view drawn in the current window and that window (an ImGuiWindow*):
  // end_window measures what the window draws after it.
  std::shared_ptr<TextViewState> m_lastTextView;
  void *m_lastTextViewWindow = nullptr;

  // §5.28 context menus (ImGuiBackend.cpp): the one open and what it offers, a field's action
  // waiting for the field to have the focus again, the Select text window, a long press, and what
  // the browser's pointer release would copy or paste. Made on first use.
  struct ContextMenus;
  std::shared_ptr<ContextMenus> m_menus;
  ContextMenus &context_menus();
  // The context menu of the read-only item just drawn, which shows `shown`: Copy (it, or the
  // next_item_copy text) and Select text... `menu_item`: a menu item, which has one only when
  // next_item_copy gave it one.
  void copy_menu(const std::string &shown, bool menu_item = false);
};

} // namespace gl
} // namespace cvc

#endif // CVC_GL_ARIADNE_IMGUIBACKEND_H

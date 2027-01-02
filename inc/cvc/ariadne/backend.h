#ifndef CVC_ARIADNE_BACKEND_H
#define CVC_ARIADNE_BACKEND_H

// Ariadne — the pluggable UI backend (the "arbitrary UI handler"), §16 of the
// roadmap. The Backend is what actually renders a Widget tree into a concrete
// surface: cvc::gl::ImGuiBackend draws ImGui over VTK (the reference backend);
// a future terminal backend (FTXUI / tvision) draws the SAME tree into a screen.
//
// The split (roadmap §16.1): the CORE (Runtime, ariadne.cpp) owns the retained
// tree, the reconcile boundary, and ALL cvc::state binding — it reads a bound
// path, hands the current value to a Backend primitive to draw, and writes the
// value back only when the primitive reports it was *committed*. The Backend
// owns only the surface: it draws value-in / edit-out and NEVER touches
// cvc::state. That keeps the core pure libcvc (no VTK/ImGui/terminal), and keeps
// every commit-policy decision (immediate vs on-release) reported, not hidden.
//
// Each state-bound primitive returns an Edit result:
//   changed   — the value moved this frame (per-frame; e.g. mid-drag)
//   committed — the edit is final and should be written to state now
//               (discrete widgets: == changed; sliders: on release only)
//   value     — the current widget value
// The core writes to cvc::state on `committed`, so a slider drag costs ONE state
// write (which fans out to observers / replicated peers), not one per frame.

#include <algorithm>            // min (text_view's default)
#include <array>
#include <cstdint>
#include <cvc/ariadne/canvas.h> // CanvasSpec: a canvas's geometry (Kind::Canvas)
#include <cvc/ariadne/files.h>  // pick_files: FilePickRequest / FilePickDone (§10.8)
#include <cvc/ariadne/main_window.h> // draw_main_window (ARIADNE_SHELL.md 4.14)
#include <cvc/ariadne/media_save.h>
#include <cvc/ariadne/ui_theme.h> // UiRole: a fixed widget's colours (Backend::ui_rgba)
#include <cvc/ariadne/widget.h> // Size / Layout / Extent (§3.0.3b) passed to the backend
#include <cvc/tf/editor.h>      // tf_editor: the model + view the backend edits
#include <cvc/tf/overlays.h>    // tf_editor: the histogram / contour spectrum / tree layers
#include <functional>           // CustomEdit::context_pick (§5.30)
#include <string>
#include <unordered_map>
#include <utility> // move (set_custom_scope)
#include <vector>

namespace cvc {
class app;
class image;
namespace ariadne {

struct UiLook;        // appearance.h / ui_theme.h: the look a backend draws with
struct UiLookSupport; // ... and what it does with one

struct BoolEdit {
  bool changed = false;
  bool committed = false;
  bool value = false;
};
struct IntEdit {
  bool changed = false;
  bool committed = false;
  int value = 0;
};
struct DoubleEdit {
  bool changed = false;
  bool committed = false;
  double value = 0.0;
};
// Combo carries an option INDEX (the core maps it back to the option text it
// stores in state). index < 0 means "no change / nothing selected".
struct IndexEdit {
  bool changed = false;
  bool committed = false;
  int index = -1;
};
// A list (Kind::List): what it shows besides its rows, and what the user did with it this frame.
struct ListOptions {
  bool add = false;    // an Add button
  bool remove = false; // a Remove button (for the selected row)
  int rows = 6;        // rows that show at once, where the backend scrolls
};
struct ListEdit {
  bool selected = false; // a row was picked: `index`
  int index = -1;
  bool add = false;    // Add was pressed
  bool remove = false; // Remove was pressed
};
// A single-line text edit (Kind::InputText; Kind::InputInt reuses it, the core coercing to/from an
// int). `value` is the field's current text; `changed` = it differs from the value in state this
// frame; `committed` = the user finished the edit (pressed Enter or the field lost focus) — the
// core's write edge, mirroring the sliders' commit-on-release.
struct StringEdit {
  bool changed = false;
  bool committed = false;
  std::string value;
  // The commit was the Enter key (or keypad Enter), not focus leaving: the field's window or group
  // presses its `default: true` button (§5.10).
  bool entered = false;
};
// A message field's edit (Kind::MessageInput). `submitted`: the user sent it (Enter), and `value`
// is the message; the backend has cleared its field and keeps focus there. `committed` without
// `submitted`: the field lost focus, and `value` is the draft to keep. `changed`: the text moved.
struct MessageEdit {
  bool changed = false;
  bool committed = false;
  bool submitted = false;
  std::string value;
};
struct MessageInputOptions {
  std::string hint;      // shown while the field is empty
  bool multiline = true; // Shift+Enter adds a line (a terminal: Alt+Enter or Ctrl+J)
  int max_lines = 4;     // the field grows to this many lines, then scrolls
  int max_length = 0;    // bytes; 0: no cap
  std::string send;      // a button beside the field that sends it, so labelled ("" none)
  // The core writes the draft to state as it changes (`live: true`, `on_change:`): a value in state
  // the field did not report since is the document's own (a completion), and the field takes it,
  // the cursor at its end, even while it is being edited.
  bool live = false;
};

// What the core hands a backend to draw a text buffer (Kind::TextView).
struct TextViewOptions {
  float height = 0.0f; // px; 0: the space left in the window (a backend's default where none)
  bool follow = true;  // stay at the bottom while lines arrive, if already there
  bool wrap = true;    // wrap long lines to the view's width
};
// `at_top`: the user has scrolled the view to its top this frame (once each time it gets there,
// and only when there is more text than fits): the core runs the widget's `on_top`.
struct TextViewEvent {
  bool at_top = false;
};

// The result of a backend-drawn CUSTOM widget (a novel primitive the compositional
// path can't express — §16.1b). `handled` is the backend's signal that it actually
// drew this custom_type (false = it doesn't know it, so the core shows a placeholder).
// The value channel is a STRING (custom widgets bind arbitrary types via cvc::state's
// string channel, like combo stores the option text); `committed` is the write edge.
struct CustomEdit {
  bool handled = false;
  bool changed = false;
  bool committed = false;
  std::string value;
  // An event the widget raises this frame (a program, or a bare name for a host handler), and the
  // fields a program reads from its `event` dict. Empty: none.
  std::string fire;
  std::vector<std::pair<std::string, std::string>> fields;
  // More events this frame, queued after `fire` in this order, each with fields of its own (each
  // program runs as a process of its own, so not necessarily in this order). One with `document`
  // runs in the document's own scope (its prefix and functions), as on_key: does, wherever the
  // widget sits: a viewport raises a scene node's on_pick:, which is the scene's, that way, and
  // its own on_pick: as a plain one.
  struct Event {
    std::string fire;
    std::vector<std::pair<std::string, std::string>> fields;
    bool document = false;
  };
  std::vector<Event> events;
  // §5.30 a scene view's pick at the pointer, for a right-click menu over it: the fields an
  // `input: pick` view writes (x, y, z, hit, node, i, j, k, value, axis, view, mods) and the node's
  // tags (space-separated). The core calls it in the same frame, only when the menu opens. Empty:
  // the widget is not a scene view.
  std::function<std::vector<std::pair<std::string, std::string>>()> context_pick;
};
// An RGB colour edit (§ G7). `drawn` is the backend's signal that it actually rendered a colour
// widget (false on a backend that has none — the core then shows the value as text). `rgb` is the
// edited colour (each channel 0..1); the core writes it back as an "r,g,b" string on `committed`.
struct ColorEdit {
  bool drawn = false;
  bool changed = false;
  bool committed = false;
  float rgb[3] = {0.0f, 0.0f, 0.0f};
};

// What the core keeps for a transfer-function editor between frames (tf_editor_draw.h): its drag,
// its selection, its menu and popups, and the drawing it kept.
struct TfEditorDraw;

// What the core hands a backend to draw a transfer-function editor (Kind::TfEditor). The core has
// already read and parsed everything from cvc::state: the bound model, the overlays published
// beside it, and this instance's persisted view (zoom window + layer toggles).
struct TfEditorInput {
  const cvc::tf::model *model = nullptr;       // the bound model (normalized)
  const cvc::tf::overlays *overlays = nullptr; // published layers (members empty when absent)
  double lo = 0.0, hi = 1.0;                   // the effective domain in data units (labels, info)
  cvc::tf::view view;                          // this instance's persisted view
  // Commit on every drag frame (ColorTable2's interactiveUpdates), or only on release.
  bool interactive = true;
  float height = 0.0f; // canvas height in px (0 = the backend's default)

  // The interval a mesher builds from two isocontours (<tf>.interval, e.g. fe_lab's
  // mesh.region: interval): the ids of the two isocontours bounding it, in either order, to shade
  // the band between their bars. Both empty when none is published or either id is not in the
  // model (cvc::tf::interval_isocontours).
  std::string interval_a, interval_b;
  // CV8c: what the core keeps for this instance between frames (Backend::tf_editor's default draws
  // it on the canvas and keeps its drag, selection and menu there); null: kept for the frame only.
  TfEditorDraw *draw = nullptr;
};

// A transfer-function editor's edit. `drawn` = the backend rendered one (false on a backend with no
// such widget — the core then composes one from sliders and buttons). `committed` is the model's
// write edge; `view_changed` reports a zoom / layer-toggle change for the core to persist.
struct TfEdit {
  bool drawn = false;
  bool changed = false;
  bool committed = false;
  cvc::tf::model model;
  bool view_changed = false;
  cvc::tf::view view;
  // CV8c: a terminal drew the editor's picture; the core composes its rows of sliders, pickers and
  // buttons under it (the keyboard's way to edit it), as it does the whole editor where nothing
  // was drawn.
  bool rows = false;
};

// What the core hands a backend to draw a chart (Kind::Chart): every series parsed from state, its
// own x beside its y. A series' line and colour come from its `style:` (docs/ARIADNE.md §4), a
// marker's kind from its `kind` (chart_marker_kind).
enum class ChartLine { Solid, Dashed, Dotted, Points };
enum class ChartMarkerKind { Best, Elbow, Plateau, Note };
// A time x axis (`x_time:`): every x (the series', the markers', the cursor's) is Unix seconds,
// shown as a time in UTC or in the local zone. Off: plain numbers.
enum class ChartTime { Off, Utc, Local };
struct ChartDraw;
struct ChartSeries {
  std::string label;
  std::vector<double> x, y;   // one x for each y; a y that is not finite is a gap in the line
  std::vector<double> lo, hi; // a band about the line: empty, or one each for each y
  // Points the core added where the line crosses an x window's edge (ChartSpec::has_x_window):
  // empty, or one flag for each y. Drawn, never read out or picked.
  std::vector<char> edge;
  ChartLine line = ChartLine::Solid;
  int color = -1;       // a palette slot (`cN`); -1: the series' place in the list
  bool has_rgb = false; // `#rrggbb`: this colour rather than a slot's
  float rgb[3] = {0.0f, 0.0f, 0.0f};
};
struct ChartMarker {
  double x = 0.0;
  std::string label;
  ChartMarkerKind kind = ChartMarkerKind::Note;
};
struct ChartSpec {
  std::vector<ChartSeries> series;
  std::vector<ChartMarker> markers;
  // A log y axis. The core has already dropped what it cannot show: a y <= 0 is a gap, and so is
  // a band point whose hi is <= 0. A band whose lo is <= 0 reaches down to the axis' bottom.
  bool log_y = false;
  ChartLegend legend = ChartLegend::Top;
  std::string x_label;
  ChartTime x_time = ChartTime::Off; // x is Unix seconds, ticked and read out as times
  double cursor = 0.0; // the play-head's x, when has_cursor
  bool has_cursor = false;
  bool pick = false;     // a click picks the nearest x of a shown series (ChartEvent)
  float height = 160.0f; // px, where the backend has pixels
  // An x window (x_span:, x_view:): the x axis spans [x_lo, x_hi] whatever the data's extent, so
  // a live series scrolls in from the right at one scale. The core has already cut each series to
  // it, with a point at each edge a line crosses (ChartSeries::edge); y fits what shows.
  bool has_x_window = false;
  double x_lo = 0.0, x_hi = 0.0;
  // x_zoom: the wheel over the plot zooms the window, a drag pans it, a double-click follows the
  // newest x again (ChartEvent::view). `x_follow`: the window ends at the newest x; `x_first` and
  // `x_last`: the data's x extent, which a zoom and a pan keep to.
  bool x_zoom = false;
  bool x_follow = false;
  double x_first = 0.0, x_last = 0.0;
  // overview: the chart is a range selector: the whole x extent (its series uncut, has_x_window
  // false) under a brush over [x_lo, x_hi], the x_view's window (the extent, with none). Dragging
  // the brush moves it, an edge resizes it, a press outside centres it there and a double-click
  // follows the newest x again (ChartEvent::view).
  bool overview = false;
  // What the core keeps for this chart between frames (CV8a, chart_draw.h): which series its
  // legend hides, and what it last drew. Null (a spec a test made): none hidden, nothing kept.
  ChartDraw *draw = nullptr;
};
// `picked`: the user clicked the chart this frame, and `x` is the x of the nearest point of a
// shown series. The core writes it to the chart's `pick:` path.
struct ChartEvent {
  bool picked = false;
  double x = 0.0;
  // x_zoom: the window the user asked for this frame (a zoom, a pan, a double-click): `span` wide,
  // ending at the newest x when `follow`, else at `hi`. The core keeps it as the chart's view.
  bool view = false;
  double span = 0.0, hi = 0.0;
  bool follow = true;
};

// The box a chart's data fills: x over the finite points of the series and the markers' x (the
// x window, where the spec has one), y over the finite values and bands (only those > 0 on a log
// axis, as their logs when `log`). `shown` (one flag for each series; empty: all of them) leaves
// the hidden ones out. `ok` false: nothing to show.
struct ChartBounds {
  bool ok = false;
  double x0 = 0.0, x1 = 0.0, y0 = 0.0, y1 = 0.0;
};
ChartBounds chart_bounds(const ChartSpec &spec, const std::vector<char> &shown = {});
// A time axis' ticks over [lo, hi] (Unix seconds), at most about `max_ticks` of them, on a nice
// step in the axis' zone: 1, 5, 10, 15 or 30 seconds or minutes; 1, 2, 3, 6 or 12 hours; a day
// (midnight); a week (Monday); 1, 2, 3 or 6 months; whole years. Under a day a tick reads "14:30"
// ("14:30:15" under a minute), and one at midnight the date ("Dec 08"); a day reads "Mon 08" over
// ten days or less, else "Dec 08"; a week "Dec 08"; a month "Dec 2026"; a year "2026". Month and
// day names are English, whatever the locale.
struct ChartTick {
  double at = 0.0;
  std::string text;
};
std::vector<ChartTick> chart_time_ticks(double lo, double hi, ChartTime zone, int max_ticks);
// One instant for a readout: "Dec 08 14:32 UTC" ("Dec 08 14:32:05 UTC" when `span`, the axis'
// width in seconds, is under ten minutes). The local zone is named by its abbreviation, or as
// "UTC+05:30" where the system gives none.
std::string chart_time_text(double t, ChartTime zone, double span);
// A range for a heading: "14:00..15:00 UTC" within one day, "Dec 07 15:00..Dec 08 15:00 UTC" over
// two days or less, "Nov 09..Dec 08 UTC" over 180 days or less, else with the years
// ("Jan 01 2000..Dec 08 2026 UTC"); seconds too under ten minutes.
std::string chart_time_range(double lo, double hi, ChartTime zone);
// What an `x_time:` value says: "utc" (or a true flag) Utc, "local" Local, anything else None.
ChartTime chart_time_named(const std::string &text);
// A marker kind's name (best, elbow, plateau, note), and the kind a name says (else Note).
const char *chart_marker_kind_name(ChartMarkerKind kind);
ChartMarkerKind chart_marker_kind(const std::string &name);
// The ticks of a numeric axis over [lo, hi] in axis units, at most about max_ticks: a log axis
// spanning a decade or more on whole decades (and, over four decades or less, the 2..9 between
// them, unlabelled), else on a nice step (1, 2 or 5 times a power of ten), placed at their logs on
// a log axis.
struct ChartAxisTick {
  double at = 0.0;  // axis units
  std::string text; // "": a minor tick, a fainter rule with no label
};
std::vector<ChartAxisTick> chart_axis_ticks(double lo, double hi, bool log, int max_ticks);
// A tick's text: up to six significant digits, never "-0".
std::string chart_tick_text(double v);

// Consecutive points (px, x y pairs) thinned to at most four a px column, the first, the lowest,
// the highest and the last of each run of points in one column, in their order: a curve of more
// points than its width has columns, drawn the same.
std::vector<double> chart_thin(const std::vector<double> &xy);

struct HeatmapDraw; // what the core keeps for a heatmap between frames (heatmap_draw.h)
// What the core hands a backend to draw a heatmap (Kind::Heatmap): `rows` x `cols` cells, row
// after row, each already coloured from the ramp by the core, so every backend shows the same
// colours. A cell with no value (`has_value` false) is drawn empty, in the surface's frame colour.
struct HeatmapCell {
  bool has_value = false;
  double v = 0.0;
  float rgb[3] = {0.0f, 0.0f, 0.0f}; // the ramp's colour at v
  std::string text;                  // drawn on the cell ("" none)
  bool mark = false;                 // a corner triangle in HeatmapSpec::mark_rgb
};
struct HeatmapSpec {
  int rows = 0, cols = 0;
  std::vector<HeatmapCell> cells;            // rows * cols, cell (r, c) at r * cols + c
  std::vector<std::string> row_labels;       // one per row, or empty: none drawn
  std::vector<std::string> col_labels;       // one per column, or empty: none drawn
  std::vector<HeatmapStop> ramp;             // the legend's stops, sorted by `at`
  HeatmapLegend legend = HeatmapLegend::Off; // the ramp as a bar, its stops labelled
  float cell_size = 28.0f, gap = 2.0f;       // px, where the backend has pixels
  float mark_rgb[3] = {1.0f, 1.0f, 1.0f};
  int sel_row = -1, sel_col = -1; // the picked cell, outlined (-1: none)
  bool interactive = false; // a pick or an on_click: a click is wanted (a terminal takes focus)
  // Moves each time the core reads the cells again (only after a write to the subtree), so the
  // drawing built from them is kept until it does.
  std::uint64_t revision = 0;
  // What the core keeps for this heatmap between frames (its drawing and its keyboard's cell); null
  // (a spec made by hand): nothing is kept.
  HeatmapDraw *draw = nullptr;
};
// The cell under the pointer this frame (`hovered`), and the one clicked (`clicked`). The core
// writes a click to the heatmap's `pick:`, runs its on_click / on_hover with the cell, and shows
// the hovered cell's tooltip (Backend::set_tooltip, after the call: the heatmap is the last item).
struct HeatmapEvent {
  bool hovered = false;
  int row = -1, col = -1;
  bool clicked = false;
  int click_row = -1, click_col = -1;
  std::string warning; // its canvas's (CanvasEvent::warning), warned once
};
// The ramp's colour at `v`: mixed between the two stops about it, the end stop's beyond them (a
// mid grey with no stops). False (and `rgb` untouched) when `v` is not finite.
bool heatmap_color(const std::vector<HeatmapStop> &ramp, double v, float rgb[3]);

// A table's header text (Backend::table_header): `label`, and for the column the table is sorted
// by (`dir` 1 ascending, -1 descending; 0 none) " ▲" or " ▼", or " ^" / " v" without `unicode`.
std::string table_header_text(const std::string &label, int dir, bool unicode = true);
// A table's row, as the core hands it to begin_table_row: whether it is selected, whether the
// table's rows select (`select`, false: they only take a double-click or a menu) and whether many
// may be (`multi`).
struct TableRowOptions {
  bool selected = false;
  bool select = true;
  bool multi = false;
  int rows = 0; // how many rows the table has (a terminal's arrow keys stop at its ends)
};
// What the user did to a row this frame (begin_table_row). `clicked`: it was clicked somewhere
// that takes no click of its own (not a button in a cell), or Space while it has the focus, with
// Ctrl (`ctrl`: toggle it) or Shift (`shift`: the range to it) held. `activated`: double-clicked,
// or Enter while it has the focus. `context`: a context menu was asked for on it (a right-click on
// it, the Menu key or Shift+F10 while it has the focus). `step`: the focus moved off it to the row
// above (-1) or below (+1) with the arrow keys, the selection going with it (Shift held: extended).
struct TableRowEvent {
  bool clicked = false;
  bool ctrl = false, shift = false;
  bool activated = false;
  bool context = false;
  int step = 0;
};
// A tree's visible node (Kind::Tree, Backend::tree): its key under the root (`id`, stable), its
// text, how deep it is (0: a child of the root), whether it has children to open onto (`branch`),
// whether it is open and whether it is selected. A node's children follow it, one deeper.
struct TreeNodeView {
  std::string id;
  std::string label;
  int depth = 0;
  bool branch = false;
  bool open = false;
  bool selected = false;
};
struct TreeView {
  std::vector<TreeNodeView> nodes; // the visible nodes, in order: an open node's children follow it
  bool select = true;              // a click selects (false: select: none)
  bool multi = false;              // several may be selected
  int rows = 0;                    // lines tall where the backend scrolls (0: as tall as it is)
  std::string empty;               // shown when there are no nodes ("" nothing)
};
// What the user did to a tree this frame, each an index into TreeView::nodes (-1: nothing).
// `toggled`: open or close it (its arrow clicked; Right / Left in a terminal). `clicked`: selected
// by a click on its text, or Space, with `ctrl` / `shift` held (toggle / range), or reached by the
// arrow keys (the focus and the selection move together). `activated`: double-clicked, or Enter.
// `context`: a context menu was asked for on it.
struct TreeEvent {
  int toggled = -1;
  int clicked = -1;
  bool ctrl = false, shift = false;
  int activated = -1;
  int context = -1;
};
// What the core hands a backend to draw a settings editor (Kind::Settings): the keys under its
// root and the branches that hold them, in the order drawn, each key's editor chosen from its
// metadata (settings_kind). A node's children follow it, one `depth` deeper.
enum class SettingKind {
  Readout, // read-only: the value (and unit) as text
  Toggle,  // a checkbox; writes 1 / 0
  Int,     // an integer: a slider over [min, max], else a field
  Number,  // a number: a slider over [min, max] (by ratio when `log`), else a field
  Text,    // a text field, applied on Enter
  Choice   // one of `choices`, in a combo
};
struct SettingsNode {
  bool group = false;  // a branch's header; else a key
  int depth = 0;       // 0: straight under the root
  std::string id;      // its path under the root ("vehicle.vmax"): stable, unique in the editor
  std::string path;    // a key's absolute state path: the backend's key for an edit in progress
  std::string name;    // what its row shows: a key's last part, a branch's title
  std::string tooltip; // the path, the description, unit, range, default and when it applies
  // A group:
  bool open = false;  // open at first (`groups:` open:, or the widget's open: true)
  int resettable = 0; // keys under it that a reset would change
  // A key:
  SettingKind kind = SettingKind::Text;
  std::string value;           // in state now
  std::string unit;            // "" none; "1" a ratio, shown without one
  std::string fmt;             // a number's printf format, its unit after it ("%.4g m/s")
  double min = 0.0, max = 0.0; // the recommended range, when has_range
  bool has_range = false;
  bool log = false;                 // a slider that moves by ratio
  std::vector<std::string> choices; // Choice: the values the key may hold
  std::string def;                  // what a reset writes, when has_default
  bool has_default = false;
  bool changed = false; // its value is not its default: a reset is offered
};
struct SettingsSpec {
  std::vector<SettingsNode> nodes;
  bool search = false; // a search box above the keys, holding `search_text`
  std::string search_text;
  bool narrowed = false; // a search or a filter that picks keys: draw every group open
  std::string empty;     // shown when no key is left ("" none)
};
// What the user did with it this frame. `node` >= 0: nodes[node]'s new `value` (text): `changed`
// while it moves (a slider being dragged), `committed` when it is final (a release, Enter, a
// click). `reset` >= 0: the reset of nodes[reset] was pressed, a key back to its default or each
// key under a group to its own. `search_changed`: the search box now holds `search`.
struct SettingsEdit {
  int node = -1;
  std::string value;
  bool changed = false;
  bool committed = false;
  int reset = -1;
  bool search_changed = false;
  std::string search;
};

// §11.4 runtime geometry persistence. The CORE owns the state (tree.<id>.geometry /
// tree.<id>.tracks per §11.2); the backend only SEEDS a window / split-grid from a persisted
// geometry and REPORTS the surface's current geometry back — the same value-in / report-out split
// the state-bound widgets use, so the backend still NEVER touches cvc::state. A backend with no
// movable-window / draggable-pane concept (a terminal) leaves the non-pure defaults below and
// nothing is persisted.
struct WindowGeom {
  bool has_pos = false;  // x,y carry a real on-screen position
  bool has_size = false; // w,h carry a real size
  float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
  // x,y are the document's own `pos:`, not a position the backend reported: relative to the
  // backend's work area (below a main menu bar), where a persisted one is the backend's own.
  bool authored = false;
};

struct CanvasSpec; // below

// The main window behind every window (§5.31, docs/roadmap/ARIADNE_SHELL.md 4.14), handed to
// draw_main_window: what the document's main_window: shows this frame, and its picture as a
// published image (the picture, or the video's newest frame), "" while it loads, when it failed,
// and for the kinds without one. For show: canvas (docs/roadmap/ARIADNE_CANVAS.md 5.1), `canvas`
// is its display list as a canvas: widget's (Backend::canvas), drawn over the colour across
// main_window_area(); null for the other kinds.
struct MainWindowDraw {
  MainWindow look;
  std::string image;
  const CanvasSpec *canvas = nullptr;
  // Where a backend that rasterizes the canvas puts its rasterizer's warning (CanvasEvent's).
  std::string *canvas_warning = nullptr;
};

// A container's background (§5.12), handed to begin_backdrop: the published image to draw behind
// the container's content and how. `image` is empty while the picture loads or when it failed: the
// backend then draws nothing behind the content (but still brackets it).
struct Backdrop {
  std::string image;
  ImageFit fit = ImageFit::Cover;
  float opacity = 1.0f;
  BackdropTerminal terminal = BackdropTerminal::Behind;
  int banner_rows = 6;
  bool window = false; // the window's own background: it fills the window's inner area
  Size size;           // a group's authored size: the backdrop's area is at least this big
  // §5.26 a solid colour under the picture (or alone, with no `image`), `opacity` strong.
  bool has_fill = false;
  float fill[3] = {0.0f, 0.0f, 0.0f};
  // The group is a cell of a grid (Backend::begin_grid): where the backend can, the fill covers
  // the whole cell, not only the area the content takes.
  bool cell = false;
};

// How a group the document made one item (§4.6, Backend::begin_item_group) takes the pointer and
// the keyboard. `focusable` (it has an `on_click:`): keyboard focus reaches it, Enter fires it, and
// focus draws it lit. `highlight` (`hover: highlight`): it is drawn lit while the pointer is over
// it.
struct ItemGroupOptions {
  bool focusable = false;
  bool highlight = false;
};

// The pointer over a canvas this frame (section 3.7), as a backend reports it. The core maps it to
// canvas units, hit tests the geometry and runs the handlers; a backend never names a shape, except
// the text form's lines (`shape`).
struct CanvasEvent {
  float box_w = 0.0f, box_h = 0.0f; // the box it drew, px (0: the spec's w x h)
  bool hovered = false;             // the pointer is over the box
  float x = 0.0f, y = 0.0f;         // the pointer, px from the box's top left
  float dx = 0.0f, dy = 0.0f;       // the drag this gesture, px
  bool clicked = false;             // a click on the box this frame
  bool drag_started = false;        // a press on the box began this frame
  bool dragging = false;            // the press goes on, the pointer moved
  bool drag_ended = false;          // the press ended this frame
  // The notches the wheel turned over the box this frame, + away from the user (up), where the
  // spec takes the wheel (CanvasSpec::takes_wheel); else 0, and it scrolls the window as before.
  float wheel = 0.0f;
  int button = 0;                   // from 1; 0 for none
  bool held = false;                // CV8c: the press that began on it goes on, dragged or not
  // CV8c: the press that began this frame (drag_started) is the user's how-manyth in a row at one
  // place: 1, 2 a double-click (ImGui's own count and time; a terminal's double press); 0 no press.
  // Backend::canvas reports held and clicks; the main window's canvas (CV5) leaves them unset.
  int clicks = 0;
  int shape = -1; // the text form: the shape whose line was clicked (an index into geo->shapes)
  // A fixed widget's canvas that takes the keyboard (CanvasSpec::focusable, CV8b): whether it has
  // the focus, and the key it took this frame ("Left", "Right", "Up", "Down", "Return" or
  // "Space"; "" none). CV8c: or, with CanvasSpec::hover_keys, "Delete" or "Backspace" pressed with
  // the pointer over it and the focus in its window.
  bool focused = false;
  std::string key;
  // What went wrong drawing it, for the core to warn of once: the rasterizer ran out of work.
  std::string warning;
  // CV8c: the event as prims_for gets it holds this frame's press, drag, release, clicks and key
  // (ImGui's); unset, only the box and the pointer over it (a terminal's), and the rest comes in
  // the event the call returns.
  bool input = false;
};

class Backend;

// What the core hands a backend to draw a canvas (Kind::Canvas, docs/roadmap/ARIADNE_CANVAS.md
// sections 3.5 and 3.6): the geometry, built once per change in canvas units, and how they map into
// the box. Curves, arcs, rounded corners and dashes are flattened; strokes wider than a hairline
// are outlined into fills; fills are triangulated under their rule; gradients are split at their
// stops; texts are laid out. A backend lays out the box (w x h px, or the room `fill` gives it),
// maps the primitives into it with map_for (canvas_prims_in_box does it whole), draws them in order
// over `background`, and reports the pointer over the box in a CanvasEvent. Hit testing, the
// mapping to canvas units and every handler stay in the core (canvas_emit.cpp), the same on every
// backend.
struct CanvasSpec {
  float w = 320.0f, h = 240.0f; // the box, px
  double fill = 0.0;            // above 0: the share (to 1) of the room below the box fills
  CanvasView view;              // the canvas units the box shows
  CanvasFit fit = CanvasFit::Contain;
  bool y_up = false;
  const CanvasGeometry *geo = nullptr;            // the shapes and what each became
  const std::vector<CanvasPrim> *prims = nullptr; // in drawing order, canvas units
  // A picture primitive's image (its `src`) -> the name it is published under (Backend::set_image,
  // the media cache's), "" while it loads or when it failed.
  std::unordered_map<std::string, std::string> pictures;
  bool has_background = false;
  Backdrop background;        // spec §10.2's, behind the shapes (fills the box)
  // canvas_geometry_hash of the prims: it moves when, and only when, what they draw changed (a
  // shape that follows a link moves it only when its value did). Compare it, never order it.
  std::uint64_t revision = 0;
  bool interactive = false;   // a handler, pick: or pointer: wants the pointer
  CanvasTerminal terminal = CanvasTerminal::Picture; // what a terminal draws
  int selected = -1; // the shape pick: names (an index into geo->shapes), -1 none
  // What reading and building it cost (counts, not times; for a backend's or a test's counters):
  // the shapes read from state since the canvas was first drawn, and the last build's work.
  std::size_t shapes_read = 0;
  CanvasBuildStats build;
  // A fixed widget's canvas (CV8a: chart:, plot:; ARIADNE_CANVAS.md 13.2). `line_width`: the box
  // is the line's width (the room across, as fill:'s) by h px, and w px where the layout has no
  // room to give (a terminal's window that fits its content). `label_beside`: the label goes where
  // the backend puts a control's (ImGui: at the right, as a slider's; a terminal keeps it above),
  // and the box has a control's frame (ImGui: a look's control_border).
  bool line_width = false;
  bool label_beside = false;
  // CV8b (heatmap:): `focusable`, the canvas takes the keyboard's focus where the backend gives a
  // canvas one (a terminal: Tab or a press), and the arrows, Enter and Space reach it as
  // CanvasEvent::key (a document's canvas takes no keys). `bleed`, px the drawing may reach past
  // the box's edges (a picked cell's outline about its edge). `solid_cells`, the prims are laid
  // out on whole terminal cells: a terminal draws it as cells whatever its graphics (no pixels to
  // show), a cell the picture fills with one colour a space on that colour, not a half-block, and
  // lets it be wider and taller than another canvas (FTXUI: 4096 cells, not 1024).
  bool focusable = false;
  float bleed = 0.0f;
  bool solid_cells = false;
  // CV8c (tf_editor:): where a canvas takes no focus of its own (ImGui), Delete and Backspace
  // pressed while the pointer is over the box, its window has the focus (the main view, for a box
  // in no window), and no text field has the keyboard, reach CanvasEvent::key: a selected node is
  // deleted under the pointer, and never by a key typed for another window or application.
  bool hover_keys = false;
  // The wheel over the box is the canvas's (CanvasEvent::wheel): it does not scroll the window.
  bool takes_wheel = false;
  // Its identity where its label is not one (empty: the label): a chart's or a plot's title may be
  // computed each frame (docs/ARIADNE.md §4), and a backend keys what it keeps (ImGui's id, a
  // terminal's press, layout and picture) on this, so a title that changes keeps them.
  std::string id;
  // CV8a: the prims to draw, asked for once the backend knows this frame's box and the pointer
  // over it (`ev`'s box_w, box_h, hovered, x and y), in place of `prims` and `revision`: so a
  // chart lays its axes out for the box it gets, and draws its crosshair under the pointer with
  // no frame's lag. A backend that draws the canvas calls it at most once a frame, before it
  // draws; it returns the prims (kept until its next call) and sets `rev` as `revision` says.
  // CV8c: where `ev.input` is set it is the whole event the call returns (the press, drag, release,
  // clicks and key too), so a widget can apply a drag before it draws: no frame's lag either.
  std::function<const std::vector<CanvasPrim> *(const CanvasEvent &ev, std::uint64_t &rev)>
      prims_for;
  // CV8a: where the canvas is not drawn as a picture (Backend::canvas's text form: a backend
  // without one, a terminal without colour), the widget's own text form in its place (a chart's
  // sparklines), label and all; null: the canvas's.
  std::function<CanvasEvent(Backend &b, const char *label)> text_form;
  // Canvas units to the box's px, for a box of box_w x box_h px.
  CanvasAffine map_for(float box_w, float box_h) const {
    return canvas_view_map(box_w, box_h, view, fit, y_up);
  }
};

// A rich text run's style (§5.20 `runs:`), bits of TextRun::style. A backend draws what it can of
// them: ImGui draws bold over itself, slants italic and sets code on a tinted box; a terminal sets
// its cells' bold / italic attributes and code's background.
namespace text_style {
constexpr unsigned bold = 1u;
constexpr unsigned italic = 2u;
constexpr unsigned code = 4u;
constexpr unsigned underline = 8u; // a canvas's text (a heatmap's picked cell); no document syntax
// A terminal canvas's text only: the terminal's own colours dimmed, or swapped (a heatmap's cell
// with no value, and the keyboard's cell there). No document syntax.
constexpr unsigned dim = 16u;
constexpr unsigned inverse = 32u;
// A terminal canvas's too: in the terminal's own colours whatever the picture drew in its cells,
// which it takes for itself, but under the texts already there (a chart's cursor and markers).
constexpr unsigned own = 64u;
} // namespace text_style

// One piece of a line of text with pictures in it (a `text:` with `emoji:`, §5.11), handed to
// text_runs: text, or a published image drawn one line tall in the line. `text` is also what a
// picture says where it can't be drawn (its `:shortcode:`). In rich text (§5.20, rich_text) a run
// also has a style and may be part of a link.
struct TextRun {
  std::string text;
  std::string image;  // a published image's name ("" for text)
  unsigned style = 0; // text_style bits
  int link = -1;      // the link it is part of (0-based, RichTextOptions::links), -1 none
};

// What the core hands a backend with a rich text's runs (§5.20, Backend::rich_text).
struct RichTextOptions {
  const float *rgb = nullptr; // the text's tint (not its links'), or null
  bool wrap = true;           // wrap at word boundaries to the width it has (else '\n' only)
  int max_lines = 0;          // > 0: at most this many lines, the last ending in an ellipsis
  int links = 0;              // how many links the runs make (TextRun::link < links)
  float max_width = 0.0f;     // > 0: the widest it wraps at, in the document's px (`size:`)
  // Per link, what hovering it (or focusing it, in a terminal) shows: its tooltip, else its href.
  // Empty strings, or a shorter list: nothing.
  std::vector<std::string> link_tips;
};
// What the user did to a rich text's links this frame: `clicked` is the link activated (a click,
// a tap, or Enter / Space on the one with keyboard focus), -1 none; `hovered` the one under the
// pointer, -1 none. `missing_glyph`: a character the backend's font has no glyph for, which it
// drew as a box (the first it met), 0 none; the core warns of one once a document.
struct RichTextEvent {
  int clicked = -1;
  int hovered = -1;
  std::uint32_t missing_glyph = 0;
};

// What a surface can and cannot do. AppRuntime::load checks a document's
// `requires:` against it (§16.3/§7.6, cvc/ariadne/requires.h, which maps the
// capability tokens onto these fields), and (has? "...") reads it at run time —
// e.g. a shader widget needs `glsl`, `free` layout needs `windows`. A scene's
// shaders are not the backend's: they run in the SceneAdapter's renderer
// (SceneAdapter::runs_shaders, the gl.scene.shaders token). `owns_loop`
// distinguishes a host-pumped backend (ImGui: the host render pass calls
// Runtime::render()) from a framework-owned loop (FTXUI/tvision: the backend's
// own loop drives it). This seam is locked in P0 even though only the ImGui
// backend exists yet, because it is the one contract expensive to retrofit.
struct Capabilities {
  bool windows = false;    // real movable child windows (free layout)
  bool menubar = false;    // a top menu strip
  bool mouse = false;      // pointer input
  bool keyboard = false;   // key input / text entry
  bool color = false;      // color styling
  bool glsl = false;       // the UI draws GLSL itself (shader_canvas; gl.ui.shaders)
  bool view_embed = false; // can embed a live render-to-texture view
  bool owns_loop = false;  // the backend drives its own event loop
  bool terminal = false;   // draws in a text terminal
  bool bitmap = false;     // shows images in real pixels (a GL window, or a kitty / Sixel terminal)
  bool kitty = false;      // the terminal speaks the kitty graphics protocol
  bool sixel = false;      // the terminal draws DEC Sixel
  bool item_groups = false;     // a group can be one item (begin_item_group): ui.group_click
  bool clipboard = false;       // set_clipboard reaches the system clipboard: (clipboard-set TEXT)
  bool fullscreen = false;      // set_fullscreen makes the window cover the screen: ui.fullscreen
  bool fullscreen_view = false; // begin_fullscreen_view shows a picture alone: image.fullscreen
  bool maximize = false;        // next_window_maximize fills a window to the screen: ui.maximize
  bool badge = false;           // item_badge shows a picture's label: image.badge
  bool rich_text = false;       // rich_text draws styles and links that can be activated: text.runs
  bool button_icon = false;     // button_with draws ButtonLook::icon on the button: button.icon
  bool button_selected = false; // button_with draws a chosen button pressed in: button.selected
  bool context_menu = false;    // begin_context_menu opens right-click menus: ui.context_menu
  bool menu_icon = false;       // menu_item_with draws MenuItemLook's icon or letter: menu.icon
  bool raise_behind = false;    // raise_next_window raises a window without the focus (4.12)
  bool popups = false;          // begin_popup opens a popup of the core's own: tf_editor's dialogs
};

// §5.30 what a right-click menu (`context_menu:`) is over: an item (a group, a viewport), a
// window, or the main view (the document's top level: wherever no window is).
enum class ContextMenuOver { Item, Window, Main };

// What the backend says about a right-click menu it has open (Backend::begin_context_menu).
// `now`: it opened this frame, so the core takes the menu's `event` now and keeps it while the menu
// stays open. `x`, `y`: where it was opened, in px from the top left of the item (of the window's
// content, of the screen for the main view); 0 when it was opened by a key. `via`: how,
// "pointer" (a right-click), "touch" (a long press) or "key" (the Menu key, Shift+F10).
struct ContextMenuOpen {
  bool now = false;
  float x = 0.0f, y = 0.0f;
  std::string via;
};

// §5.27 how button_with draws a button: `icon`, a published image's name (set_image; empty for
// none) drawn in place of the label, `icon_h` tall in the document's px (0: a line of text);
// `selected`, the pressed-in look of the chosen button of a row.
struct ButtonLook {
  std::string icon;
  float icon_h = 0.0f;
  bool selected = false;
};

// ARIADNE_SHELL.md 4.9 how menu_item_with draws an action item: `icon`, a published image's name
// (set_image) drawn before the label, a line of text tall, in the menu's icon column; else
// `letter` (an application with no icon: its name's first letter, one UTF-8 character) on a tile
// of the same size; neither: the item as menu_item_action draws it.
struct MenuItemLook {
  std::string icon;
  std::string letter;
  // ARIADNE_SHELL.md 4.7 (SH19c) its shortcut, as its key: binding has it now ("Ctrl+N"; "" none),
  // drawn after the label; shadowed: a key the shell or the backend keeps, which never reaches it
  // (drawn dimmed, or in parentheses).
  std::string shortcut;
  bool shortcut_shadowed = false;
  // ARIADNE_SHELL_SH20.md F2 the application waits for the focus: a mark drawn beside the label,
  // never in it (the label stays what a menu is keyed by).
  bool attention = false;
};

// The fullscreen view's area (Backend::begin_fullscreen_view): `shown` false where the backend has
// none. `w` x `h` is its size in the document's px, `controls_h` the height a row of controls takes
// there, and `exit` says the user asked to leave it (Esc).
struct FullscreenView {
  bool shown = false;
  bool exit = false;
  float w = 0.0f, h = 0.0f;
  float controls_h = 0.0f;
};

// A spinner's glyph at `seconds` on a frame clock: ten braille dots a second, the cycle a terminal
// spinner commonly turns (U+280B U+2819 U+2839 U+2838 U+283C U+2834 U+2826 U+2827 U+2807
// U+280F), or with `ascii`, | / - \ at the same rate. Spelled as UTF-8 bytes: a \u literal is
// encoded in the code page on MSVC without /utf-8.
inline std::string spinner_glyph(double seconds, bool ascii) {
  static constexpr const char *kBraille[] = {
      "\xE2\xA0\x8B", "\xE2\xA0\x99", "\xE2\xA0\xB9", "\xE2\xA0\xB8", "\xE2\xA0\xBC",
      "\xE2\xA0\xB4", "\xE2\xA0\xA6", "\xE2\xA0\xA7", "\xE2\xA0\x87", "\xE2\xA0\x8F"};
  static constexpr const char *kAscii[] = {"|", "/", "-", "\\"};
  const double steps = seconds > 0.0 ? seconds * 10.0 : 0.0; // NaN and negative read 0
  const auto step = static_cast<unsigned long long>(steps < 1e15 ? steps : 0.0);
  return ascii ? kAscii[step % 4] : kBraille[step % 10];
}

// The pluggable UI handler. The core walks the tree and calls these; structural
// Begin*/End* pair unconditionally (End* is always called, even when Begin*
// returned false), mirroring immediate-mode contracts. `key` on the sliders is
// an opaque, stable per-widget string (the core passes the resolved state path)
// the backend may use to hold an in-progress edit across frames.
class Backend {
public:
  virtual ~Backend() = default;

  virtual Capabilities capabilities() const = 0;

  // Frame brackets. A host-pumped backend (ImGui) may leave these empty (the
  // host already brackets the frame); a framework-owned backend uses them.
  virtual void begin_frame() {}
  virtual void end_frame() {}

  // §5.31 the main window, once a frame after begin_frame and before any window, when the document
  // has a main_window: block. `scene` leaves the host's main view to show; every other kind covers
  // the whole window under every window (its colour first, so a picture's margins and a picture not
  // yet loaded show it). Default: nothing, so the main view shows.
  virtual void draw_main_window(const MainWindowDraw &mw) { (void)mw; }
  // The area draw_main_window covers, in the document's px, and how many of the pointer's units
  // (post_input's InputEvent x, y) make one of them across and down: what a main window canvas
  // maps its view into and the pointer from (docs/roadmap/ARIADNE_CANVAS.md 5.1). {w, h, sx, sy};
  // {0, 0, 1, 1} where there is none.
  virtual std::array<float, 4> main_window_area() const { return {0.0f, 0.0f, 1.0f, 1.0f}; }
  // ARIADNE_SHELL.md 4.14 the main view's frame rate (" 60.0 fps", frame_rate.h), once a frame
  // after draw_main_window while the user's `fps` leaf is on: drawn in the main window's top-right
  // corner, below the menu bar, in a monospace font, over the main window and under every window
  // and menu, taking no input. Default: nothing.
  virtual void draw_frame_rate(const std::string &text) { (void)text; }

  // docs/roadmap/ARIADNE_THEMES.md 4.2 the look to draw with: called before begin_frame, on the
  // first frame and then only when the look changes (the theme, the variant, an override, the
  // system's mode). Default: nothing, so the backend keeps its own look.
  virtual void apply_ui_look(const UiLook &look);
  // 5.1 what this backend does with a look, mirrored to ariadne.appearance.honours. Default:
  // nothing of it.
  virtual UiLookSupport ui_look_support() const;

  // ARIADNE_SHELL.md 4.14 a titled section of a settings window (an application's page): true when
  // its content is to be drawn now, closed with end_section(). The default draws a rule and the
  // title and is always open; ImGui draws a collapsing header, open at first.
  virtual bool begin_section(const char *title, const char *id) {
    (void)id;
    separator();
    text_line(title);
    return true;
  }
  virtual void end_section() {}

  // ---- structure ----------------------------------------------------------
  virtual bool begin_main_menu_bar() = 0;
  virtual void end_main_menu_bar() = 0;
  virtual bool begin_menu(const char *label) = 0;
  virtual void end_menu() = 0;

  // The menubar's tray: icons at its right end, after the menus (Kind::TrayIcon). Inside a
  // begin_main_menu_bar, after its menus, the core calls begin_tray with every icon this frame, in
  // the order the bar shows them; the backend returns how many of the LAST ones fit between the
  // menus and the bar's right edge, with room left for one overflow icon when not all of them fit,
  // and places them. The core then draws the ones that do not fit as items of an overflow menu
  // (begin_tray_menu with the overflow glyph), then the ones that fit, then calls end_tray. A
  // backend without a tray returns -1 (the default): the core draws each icon as an ordinary menu
  // at the end of the bar instead, so every backend shows them.
  struct TrayIcon {
    std::string glyph;   // what the icon shows
    std::string badge;   // drawn over its corner; empty: none
    std::string tooltip; // its tooltip, for a backend that shows it its own way (the core also
                         // calls set_tooltip after a button, or a menu that is not open)
    int tone = 0;        // 0 info, 1 warn, 2 error: the badge's colour
    bool menu = false;   // a click opens a menu (begin_tray_menu) rather than acting (tray_button)
    bool text = false;   // the glyph is text (the clock's time), drawn as the bar's text is
    std::string icon;    // the named icon it shows (cvc/ariadne/icons.h), "" when none: a backend
                         // may draw its own picture for a name ("bell") instead of the glyph
    std::string picture; // §5.22 a published image (round, already shaped) to draw in place of
                         // the glyph, the bar's height; "" when none or not loaded: the glyph
  };
  virtual int begin_tray(const std::vector<TrayIcon> &icons) {
    (void)icons;
    return -1;
  }
  virtual bool tray_button(const TrayIcon &icon) { // clicked this frame
    (void)icon;
    return false;
  }
  virtual bool begin_tray_menu(const TrayIcon &icon) { // open: the core emits its items
    (void)icon;
    return false;
  }
  virtual void end_tray_menu() {}
  virtual void end_tray() {}
  // §5.23 whether the bar's menus, under these titles (in order: a title is drawn as begin_menu
  // draws it), fit across the bar beside its whole tray. Asked right after begin_main_menu_bar,
  // before any menu. When they do not, and the document leaves the bar to collapse, the core draws
  // one menu instead, titled with the "menu" icon's glyph (cvc/ariadne/icons.h), whose items are
  // the menus as submenus; the tray stays at the bar's right end. The default says they fit: a
  // backend that cannot measure its bar never collapses it.
  virtual bool menus_fit(const std::vector<std::string> &titles,
                         const std::vector<TrayIcon> &tray) {
    (void)titles;
    (void)tray;
    return true;
  }
  // A visible window. `id` is a stable identity (the backend keeps a window's
  // geometry/state keyed on it, independent of the visible title). `size` is the
  // §3.0.3b sizing spec (px | percent-of-parent | auto per axis, with min/max) —
  // the backend resolves any percent against its own surface; `border` is the
  // §3.0.3b window border width in px (<0 = the backend's default).
  // `p_open` (when non-null) requests a close (X) button; the backend clears *p_open when the user
  // closes the window (the core then persists it). A backend with no window chrome ignores it.
  virtual bool begin_window(const char *title, const char *id, const Size &size, float border,
                            bool *p_open = nullptr) = 0;
  // §5.9 maximize, for the NEXT begin_window: `*maximized` is its tree.<id>.maximized. A backend
  // that can returns true, draws a maximize button in the window's title bar, flips *maximized
  // (during begin_window) when it is pressed, and while it is set fills the window to the screen
  // under the main menu bar; cleared, the window goes back to the place and size it had. The
  // pointer is the core's until begin_window returns. Default: false (no button; nothing filled).
  virtual bool next_window_maximize(bool *maximized) {
    (void)maximized;
    return false;
  }
  // §5.9 / §5.14 whether the view is a phone's (under 500 logical px on its short side), for a
  // window's `maximized: phone`. Default: no (a terminal, a test backend).
  virtual bool view_is_phone() const { return false; }
  // §5.9 `resizable:`, for the NEXT begin_window: false, and the user can't resize the window by
  // its edges or corners (a maximize still fills it). Called before every begin_window. Default:
  // ignored (a backend whose windows the user can't resize).
  virtual void next_window_resizable(bool resizable) { (void)resizable; }
  // §5.9 `drag_anywhere:`, for the NEXT begin_window: true, and the window moves when dragged from
  // anywhere in it, not only by its title bar (the default), and a drag over its body is the
  // window's rather than a text selection's (§5.28). Called before every begin_window. Default:
  // ignored (a backend whose windows move by their title bar or frame only: FTXUI, tvision).
  virtual void next_window_drag_anywhere(bool anywhere) { (void)anywhere; }
  // §5.32 the NEXT begin_window is a modal window (a `modal:` window, a message box, a file
  // dialog): while it is open the core draws every other window and the menu bar disabled, so they
  // take no input, and raises it when it opens. A backend may also centre it when it first appears
  // with no place of its own, keep it over the other windows, and shade what is behind it. Called
  // before each begin_window of one. Default: nothing more.
  virtual void next_window_modal() {}
  virtual void end_window() = 0;

  // §11.4 window-geometry persistence (the two-way edge). seed_window_geometry() is called right
  // BEFORE begin_window when the core holds a persisted tree.<id>.geometry: the backend positions /
  // sizes the NEXT window from `g`. A FREE window seeds with apply-once semantics (ImGuiCond_
  // FirstUseEver — the seed takes only on the window's first appearance and the user's drag then
  // owns it; the core re-passes the seed each frame, harmless under FirstUseEver, §16.2), so the
  // core never asks the backend to re-force geometry. window_geometry() is queried right AFTER
  // begin_window: the window's current on-screen geometry, so the core writes a user move / resize
  // back to state. Both default to no-op / {} — a backend with no movable windows persists nothing.
  virtual void seed_window_geometry(const WindowGeom &g) { (void)g; }
  // A new document's tree is coming (Runtime::forget_layout): its windows are new to it even where
  // the last document used the same ids, so a backend lays each one out afresh -- its authored
  // place and size, or the backend's own layout -- at its first begin_window from now on.
  virtual void reset_layout() {}
  virtual WindowGeom window_geometry() const { return {}; }

  // ARIADNE_SHELL.md 4.6 where the keyboard and the pointer are, for the input a mounted document
  // holds delegate.keys or delegate.pointer for. window_focused and window_hovered are asked right
  // after begin_window: whether the window just begun has the keyboard focus, and whether the
  // pointer is over it. item_has_keyboard is asked right after a text field (input_text,
  // message_input): whether it holds the keyboard now, being typed into. reports_focus: the backend
  // answers window_focused, so the window that takes the focus (a click, its keyboard switching)
  // takes it for its application. A frame in which no window reports it moves nothing by itself
  // (a menu, the host's own UI): only a press on the main view, or the focused window going, does
  // (ARIADNE_SHELL_SH20.md F3, F4). A backend that does not report (the default) leaves the focus
  // where the Runtime puts it.
  virtual bool reports_focus() const { return false; }
  virtual bool window_focused() const { return false; }
  virtual bool window_hovered() const { return false; }
  virtual bool item_has_keyboard() const { return false; }

  // Raise/focus the NEXT window to the front. Called right before begin_window when the core sees a
  // one-shot raise request at tree.<id>.raise (e.g. "click a user -> bring their camera window
  // forward"). Default no-op — a backend with no window z-order ignores it.
  virtual void focus_next_window() {}
  // Raise the NEXT window to the front WITHOUT the focus: the keys stay with the window that has
  // them. The core calls it in place of focus_next_window to bring an application forward behind a
  // sheet or prompt that is showing (ARIADNE_SHELL.md 4.12), then raises that sheet again. Default
  // no-op: a backend with no raise of its own short of the focus leaves the window where it is.
  virtual void raise_next_window() {}
  // ARIADNE_SHELL_SH20.md, spec §6.1 the main view takes the keyboard focus: from the next frame no
  // window has it, until one takes it (a click, focus_next_window). Default no-op.
  virtual void focus_main_view() {}
  // F1 an application holds the keyboard focus on no window (none of its own is open): no window
  // has it, as for focus_main_view, and no field of the main view's own either, since keys go to
  // that application. Default: focus_main_view.
  virtual void focus_no_window() { focus_main_view(); }
  // True once after the host moved its focus to no window by the user's act (hosted FTXUI, its
  // host saying so): a press on the main view (F3). The Runtime reads it once a frame.
  virtual bool main_view_focused() { return false; }
  // The NEXT window begun does not take the focus as it appears (F2: a window an application
  // opens without the focus). Default no-op: a backend whose new windows take no focus.
  virtual void next_window_unfocused() {}
  // The NEXT window begun opens behind the windows named (their begin_window ids): directly behind
  // the one of them drawn furthest back. The core calls it, with next_window_unfocused, for a
  // window of an application that opens after applications asked for later than it, as one whose
  // process was slow to start does, so the windows stack in the order the applications were asked
  // for (ARIADNE_SHELL_SH17.md 4.2). Default no-op: a backend with no window z-order.
  virtual void next_window_behind(const std::vector<std::string> & /*ids*/) {}

  virtual void push_id(const char *id) = 0;
  virtual void pop_id() = 0;

  // Grid / column layout (§3.0.3b). A container whose children flow into sized
  // tracks: begin_grid opens it (false → clipped, do not emit or call end_grid),
  // grid_next_cell advances before each child, end_grid closes it. The backend
  // realizes `layout` (col_widths tracks, resizable seams, cell borders); a
  // backend that cannot lay out in columns may treat it as a plain vertical flow.
  virtual bool begin_grid(const Layout &layout, const char *id) = 0;
  virtual void grid_next_cell() = 0;
  virtual void end_grid() = 0;

  // §11.4 split-pane track persistence (the row-split counterpart of the window-geometry pair).
  // seed_grid_tracks() is called right BEFORE begin_grid when the core holds a persisted
  // tree.<id>.tracks for a resizable row-split grid (is_row_split()): the backend seeds the NEXT
  // grid's draggable pane sizes from `sizes` (apply-once on the backend side — a later user drag
  // wins; empty / short = fall back to the authored row tracks). grid_tracks() returns the
  // row-split pane sizes after the last grid closed (post-drag) for the core to persist; empty =
  // the last grid was not a row-split. Both default to no-op / {}.
  virtual void seed_grid_tracks(const std::vector<float> &sizes) { (void)sizes; }
  virtual std::vector<float> grid_tracks() const { return {}; }

  // §11.4 table-column persistence: the same pair for a resizable TABLE (a resizable grid that is
  // not a row split), persisted to tree.<id>.columns. seed_grid_columns() comes right BEFORE
  // begin_grid with the persisted widths; the backend applies them once, when the table is
  // created (a later drag wins). grid_columns() returns the widths after the last grid closed,
  // for the core to persist; empty = the last grid was not a resizable table, or has none yet.
  // Widths are px for every column, the unit every backend shares. 0 in either direction means
  // "not set": the column keeps its authored track. A backend seeds a fixed column with its
  // width; a stretch (percent) column may take the persisted widths as weights, so stretch
  // columns keep their proportions at another table width (the ImGui backend does).
  virtual void seed_grid_columns(const std::vector<float> &widths) { (void)widths; }
  virtual std::vector<float> grid_columns() const { return {}; }

  // A table that fills its window (Layout::fill): how many of its rows, after the header, fit in
  // the height it was given, for the core to write to tree.<id>.fit after the grid closes. The
  // backend measures it as a text view's fill is measured: the window's height, less where the
  // rows start and what the window drew after the grid the frame before. 0 where the window fits
  // its content (it has no height of its own to fill); -1, the default, where the backend does not
  // measure it (the core writes nothing). Like grid_columns(), it is the last grid's.
  virtual int grid_fit_rows() const { return -1; }

  // Disabled scope (§4 read-lane enabled_when/disabled_when). The core wraps a widget
  // (and its subtree) that a reactive predicate has disabled in begin_disabled()/
  // end_disabled(): it is still drawn but non-interactive (greyed). Balanced like the
  // other begin/end pairs. Non-pure NO-OP defaults so a backend with no disabled concept
  // still compiles and renders (always-enabled); ImGuiBackend maps them to ImGui's
  // BeginDisabled()/EndDisabled().
  virtual void begin_disabled() {}
  virtual void end_disabled() {}

  // Font scope (ARIADNE_SPEC.md 10.2 `font:`). The core wraps a widget whose `font:` sets anything,
  // and its subtree, in begin_font()/end_font(), inside its disabled scope: the backend draws them
  // in that font, each field the widget leaves unset kept from the scope around it (the UI font
  // at the top). Balanced like the other begin/end pairs. NO-OP defaults: a terminal draws in its
  // own font.
  virtual void begin_font(const WidgetFont &) {}
  virtual void end_font() {}

  // Attach a hover tooltip to the item JUST emitted (§4 read-lane `tooltip`). Called
  // immediately after a widget's primitive. Non-pure NO-OP default so a backend with no
  // tooltip concept still compiles; ImGuiBackend maps it to a hover-gated ImGui::SetTooltip.
  virtual void set_tooltip(const char *text) {}
  // CV8c: a tooltip of the core's own lines over the item just drawn while the pointer is on it,
  // or (`always`) whatever the pointer is over (a drag that left the item). True: the text calls
  // up to end_tooltip go in it, a swatch() among them; false (a backend without one, or nothing
  // hovered): nothing is shown, and the core may set_tooltip its text instead.
  virtual bool begin_tooltip(bool always) {
    (void)always;
    return false;
  }
  virtual void end_tooltip() {}
  // CV8c: a square of `rgb` a text line high, with the next item on its line (a colour beside its
  // values in a tooltip). Default: not drawn.
  virtual void swatch(const float rgb[3]) { (void)rgb; }
  // CV8c: what a fixed widget draws after its main item (tf_editor's axis, legend and information
  // table): the item drawn right before begin_trailer stays the last item through end_trailer, so
  // the core's tooltip:, on_click and on_hover after the widget still see it. Balanced, nested.
  // Default: the backend keeps no last item.
  virtual void begin_trailer() {}
  virtual void end_trailer() {}
  // CV8c: a popup of the core's own (Capabilities::popups), as tf_editor's colour and file dialogs:
  // `open` opens it this frame at the pointer; while it is open, begin_popup returns true and the
  // calls up to end_popup go in it (only then is end_popup called). close_popup, inside it, closes
  // it after this frame. A click outside closes it too (begin_popup then returns false). The id is
  // the core's, under its push_id. Default: no popups (false).
  virtual bool begin_popup(const char *id, bool open) {
    (void)id;
    (void)open;
    return false;
  }
  virtual void end_popup() {}
  virtual void close_popup() {}
  // CV8c: the next item on the line of the item just drawn (a popup's Cancel beside its OK).
  // Default: under it.
  virtual void same_line() {}
  // CV8c: a colour picker of its own (a saturation-value square and a hue bar), `ref` the colour it
  // started from shown beside the one picked; for a popup's. The core keeps the colour between
  // frames and passes it back each frame. Default: color()'s.
  virtual ColorEdit color_picker(const char *label, const float rgb[3], const float ref[3]) {
    (void)ref;
    return color(label, rgb);
  }
  // CV8c: the UI's clock in seconds (ImGui's frame time, which a host stepping frames steps too; a
  // terminal's steady clock), and how long the pointer rests before a tooltip shows: `brief`, a
  // handle's (ImGui's HoverDelayShort), else a readout's (HoverDelayNormal).
  virtual double ui_seconds() const;
  virtual float hover_delay(bool brief) const { return brief ? 0.15f : 0.40f; }
  // §10.2 set_tooltip with the options a document gave it (`tooltip:` as a map), resolved for this
  // frame: its size, font, colours, padding and a published picture above `text` (which may be
  // empty when there is a picture). A backend that draws no options shows the text alone.
  virtual void set_tooltip_styled(const char *text, const TooltipOptions &o) {
    (void)o;
    if (text && *text)
      set_tooltip(text);
  }
  // §8.4 the main window's canvas's tooltip, at the pointer. No item is drawn for the canvas, so it
  // is not the last item's: the core gives one only while the pointer is over the canvas and over
  // no window, as the last input it was posted says. A backend that knows this frame's pointer
  // asks it again (ImGui: a pointer, and none of its windows wants it). `o`: the canvas's options,
  // as set_tooltip_styled's; null for the text alone. Default: as the last item's, which a backend
  // that asks whether its last item is hovered refuses; ImGui and FTXUI show it at the pointer.
  virtual void set_main_window_tooltip(const char *text, const TooltipOptions *o) {
    if (o)
      set_tooltip_styled(text, *o);
    else if (text && *text)
      set_tooltip(text);
  }
  // §5.11 `badge:` on a picture: TEXT shown over the item just drawn (its picture dimmed under
  // it), a media grid's "+3" on its last tile. The picture stays the last item, so its on_click,
  // hover and tooltip are its own. Capabilities::badge says the backend shows it; the ImGui one
  // draws over the picture, a terminal one on the line under it. Default: not shown.
  virtual void item_badge(const char *text) { (void)text; }
  // `autofocus:`: the next widget drawn takes keyboard focus (if it cannot, the next one that can).
  // The core calls it once when such a widget appears. Default: no keyboard focus to move.
  virtual void focus_next_widget() {}
  // Scripted input (docs/ARIADNE.md §13): which document widget the items drawn next belong to.
  // The core calls begin_widget_id with a widget's `id:` right before it draws the widget and
  // end_widget_id once the widget and everything inside it are drawn (balanced, nested), and only
  // while Runtime::set_widget_ids is on, so a host can find a widget by its id to click it. The
  // widget's own item (a button, a field, a group that takes clicks, a menu's title, a window)
  // stands for it, else the first item inside it. Default: no ids kept.
  virtual void begin_widget_id(const char *id) { (void)id; }
  virtual void end_widget_id() {}
  // §5.28 what Copy in the context menu of the next text or menu item puts on the clipboard, when
  // it is not the text the item shows: a notification's whole message under its one-line entry in
  // the bell's menu or the Notifications window. A menu item has a context menu only when it is
  // given one. Called just before the item; the item after it copies what it shows again.
  // Default: no context menus.
  virtual void next_item_copy(const std::string &text) { (void)text; }
  // §5.29 the item just drawn (an image:'s picture by URL or file, a video:'s picture) offers
  // "Save image..." (or, `m.video`, "Save video...") in its context menu. The core calls it right
  // after the picture, as it calls set_tooltip. When the user picks it, the backend hands `m` back
  // with media_save_chosen, and the core saves it. Default: no such menu.
  virtual void item_save(const MediaSave &m) { (void)m; }
  // §5.29 the host's own Save dialog, for a save the user asked for (the menu's, or (save-url)):
  // true when it asked the user, and then `done` is called once, on the thread that draws, in a
  // later frame (from begin_frame, say), with the path chosen, "" when the user cancelled. The core
  // writes the file there. False when it has none: the core then has a browser page download it,
  // or else puts it in the user's Downloads folder. Default: none.
  virtual bool ask_save_path(const SavePathRequest &req, SavePathDone done) {
    (void)req;
    (void)done;
    return false;
  }
  // §5.29 what the user asked of item_save's menus since the core last took them (each drain): a
  // Save picked, or (`prepare`) a menu offering one just opened, so a browser page fetches the
  // bytes while the pointer goes to the item and can download them inside the click (Safari counts
  // only that as the user's). A backend calls these on the thread that draws.
  struct MediaSaveAsk {
    MediaSave save;
    bool prepare = false;
  };
  void media_save_chosen(const MediaSave &m) { media_saves_.push_back({m, false}); }
  void media_save_prepare(const MediaSave &m) { media_saves_.push_back({m, true}); }
  std::vector<MediaSaveAsk> take_media_saves() { return std::exchange(media_saves_, {}); }

  // ---- leaves -------------------------------------------------------------
  virtual void text_line(const char *text) = 0;                             // literal caption
  virtual void text_value(const char *label, const std::string &value) = 0; // "label: value"
  // Coloured variants (§G? Text tint). `rgb` is a 3-float [0,1] colour. The DEFAULT impls drop the
  // colour and call the plain leaves, so a backend that cannot tint text (or predates this) stays
  // correct — only a colour-capable backend (e.g. ImGuiBackend) overrides them. The walker calls
  // these only when a Kind::Text carries has_text_color.
  virtual void text_line_colored(const char *text, const float rgb[3]) {
    (void)rgb;
    text_line(text);
  }
  virtual void text_value_colored(const char *label, const std::string &value, const float rgb[3]) {
    (void)rgb;
    text_value(label, value);
  }
  // §5.26 a colour scope: the text of what is drawn between begin_text_color and end_text_color (a
  // button's label, a menu item's, a radio's) is in `rgb`. Balanced, never nested by the core,
  // which opens one around a single leaf. Default: no-op, the backend's own colours.
  virtual void begin_text_color(const float rgb[3]) { (void)rgb; }
  virtual void end_text_color() {}
  // A line of text with pictures in it (§5.11 `emoji:`): the runs one after another on one line,
  // each picture one line tall at its own shape, in `rgb` when it is not null. Returns false when
  // the backend can't put a picture in a line (the terminals: the core then draws the text as it
  // is, the pictures' `:shortcode:`s included). Default false.
  virtual bool text_runs(const std::vector<TextRun> &runs, const float *rgb) {
    (void)runs;
    (void)rgb;
    return false;
  }
  // A paragraph of styled runs with links in it (§5.20 a `text:` with `runs:`), wrapped to the
  // width it has (rich_text.h lays it out), a picture run (emoji:) one line tall. The paragraph is
  // the last item afterwards, so the text's own on_click, hover and tooltip are over all of it,
  // while a click on a link is the link's. A link takes keyboard focus where the backend has it
  // (a terminal: Tab reaches each link, Enter or Space activates it), and the event says which link
  // the user activated this frame. Capabilities::rich_text says a backend does this. By default
  // the text alone on one line, the pictures as their text, nothing activated.
  virtual RichTextEvent rich_text(const std::vector<TextRun> &runs, const RichTextOptions &opts) {
    std::string line;
    for (const TextRun &r : runs)
      line += r.text;
    if (opts.rgb)
      text_line_colored(line.c_str(), opts.rgb);
    else
      text_line(line.c_str());
    return {};
  }
  virtual void separator() = 0;
  // A read-only line graph of VALUES (oldest first) between LO and HI (LO >= HI: fitted to them),
  // with OVERLAY as its caption, HEIGHT pixels tall where the backend has pixels. No backend draws
  // it itself (CV8a, chart_draw.cpp): it is a canvas the line's width, its label beside it, that
  // reads out the value under the pointer, through Backend::canvas; its text form, where no
  // picture is drawn, a text sparkline of the last 32 with the newest value and the range. ID is
  // its identity (CanvasSpec::id): the title as written, where LABEL is the one computed this
  // frame; null, LABEL.
  virtual void plot_lines(const char *label, const std::vector<float> &values, double lo, double hi,
                          const std::string &overlay, double height, const char *id);
  // Read-only curves (Kind::Chart), `spec.height` pixels tall where the backend has pixels; see
  // ChartSpec. Returns a pick when the user clicked an x. No backend draws it itself (CV8a,
  // chart_draw.cpp): the core lays out its axes, curves, markers, cursor and legend as canvases
  // (the legend's on top its own, above the chart's), hit tests them (a legend entry hides its
  // series, a click picks) and draws the crosshair and readout under the pointer, through
  // Backend::canvas. Its text form, where no picture is drawn: a heading with the x
  // range, a 32-column sparkline for each series binned on the shared x and y with its newest
  // value and its range, a gap for a column with no finite value, then a line for each marker and
  // for the cursor, so every backend has one. LABEL is the title as shown this frame (computed,
  // where the document's is an expression); its canvases keep spec.draw's id whatever it reads.
  // Defined in chart_draw.cpp (its text form in chart_emit.cpp).
  virtual ChartEvent chart(const char *label, const ChartSpec &spec);
  // A heatmap grid (Kind::Heatmap); see HeatmapSpec. Returns the hovered and clicked cells. No
  // backend draws it itself (CV8b, heatmap_draw.cpp): the core lays out its cells, labels, marks,
  // outlines and legend as a canvas (in px where the backend has pixels, on whole cells in a
  // terminal, where the canvas takes the keyboard), hit tests its cells, and where the backend has
  // pixels draws the hovered cell's outline under the pointer, through Backend::canvas. A warning
  // from the canvas is the event's. Its text form, where no picture is
  // drawn: the label, a line of column labels, then a line for each row, its label and each
  // cell's text (else its value) with `*` after a marked one, `.` for a cell with no value, then
  // the legend's stops, so every backend has one (heatmap_text_form, heatmap_emit.cpp).
  virtual HeatmapEvent heatmap(const char *label, const HeatmapSpec &spec);
  // A canvas (Kind::Canvas); see CanvasSpec. Returns the pointer over its box this frame. By
  // default the text form (ARIADNE_CANVAS.md 3.6): the label, `canvas WxH, N shapes`, then a line
  // for each shape with a tip or a text, at most 32; where the canvas takes the pointer each line
  // is a button that picks its shape, so every backend has one. Defined in canvas_emit.cpp.
  virtual CanvasEvent canvas(const char *label, const CanvasSpec &spec);
  // How long a canvas's text is and how tall a line of it, px, at size_px as this backend draws it,
  // so a text's box (its anchor and its hit test) matches what it draws. By default 0.6 em a
  // character by 1.2 em a line (canvas_measure_default).
  virtual std::array<float, 2> measure_text(const std::string &text, float size_px) const;
  // The same in a style (text_style bits), for a backend whose bold, italic or code is wider than
  // its plain text: what a canvas's paragraph is laid out with
  // (CanvasBuildOptions::measure_styled), so a run's box matches what the backend draws. By default
  // measure_text, the style ignored.
  virtual std::array<float, 2> measure_styled_text(const std::string &text, float size_px,
                                                   unsigned style) const;
  // A canvas's text size when a text gives none, px, and its text colour: the default fill of a
  // closed shape and stroke of an open one with neither (ARIADNE_CANVAS.md 3.2).
  virtual float canvas_text_size() const { return 13.0f; }
  virtual void text_rgb(float rgb[3]) const { rgb[0] = rgb[1] = rgb[2] = 1.0f; }
  // A UI colour role as this backend draws it, sRGB 0..1 and an opacity (CV8a: a chart's frame,
  // grid and muted text, its series' slots c0..c7). False for a role it has none of its own for:
  // the caller leaves that part out (a terminal's own background) or takes another. By default
  // text is text_rgb, muted and border are it fainter, c0..c7 ui_theme.h's dark slots, and the
  // surfaces none.
  virtual bool ui_rgba(UiRole role, float rgba[4]) const;
  // A plot's line, and its point under the pointer (`hovered`): c0, unless the backend has a colour
  // of its own for them (ImGui: its style's PlotLines and PlotLinesHovered). False: the line takes
  // c0's slot, the point the line's colour.
  virtual bool plot_rgba(bool hovered, float rgba[4]) const {
    (void)hovered;
    return ui_rgba(UiRole::c0, rgba);
  }
  // A control's corner radius, px (a chart's and a plot's frame).
  virtual float control_rounding() const { return 0.0f; }
  // A table's header cell (Kind::Table), in the cell grid_next_cell just opened: its column's
  // `label`, with the sort's arrow on the column the table is sorted by (`dir` 1 ascending, -1
  // descending, 0 not this column; table_header_text), and whether a click on it sorts
  // (`sortable`). Returns whether it was clicked this frame; the core then changes the sort, and
  // ignores a click on a column that does not sort. By default a text leaf of table_header_text
  // (its arrow ASCII where unicode_glyphs() is false) and item_clicked(), so every backend has one.
  // Defined in table_emit.cpp.
  virtual bool table_header(const std::string &label, int dir, bool sortable);
  // A table row that selects, activates or has a menu (Kind::Table with select:, on_activate: or
  // context_menu:): begin_table_row right after grid_next_cell opened the row's first cell, before
  // its widgets, and end_table_row after its last cell's, before the next row's first cell. `id`
  // is the row's identity (under its push_id). The backend draws the row selected or not and
  // reports what the user did to it (TableRowEvent); a widget in a cell that takes clicks (a
  // button) keeps them. By default a checkbox ahead of the first cell's widgets, its click a
  // row's (a toggle when `multi`), so every backend selects; no activation or menu. Defined in
  // table_emit.cpp.
  virtual TableRowEvent begin_table_row(const char *id, int row, const TableRowOptions &o);
  virtual void end_table_row() {}
  // A tree (Kind::Tree) titled `label` ("" none), `id` its identity: TreeView's visible nodes,
  // each indented by its depth, a branch with its open / closed mark. Returns what the user did
  // (TreeEvent). By default each node is a button of its marks and text, drawn chosen when it is
  // selected: a click on it selects it, and on a branch already selected opens or closes it, so
  // every backend has one. Defined in tree_emit.cpp.
  virtual TreeEvent tree(const char *label, const char *id, const TreeView &view);
  // A settings editor (Kind::Settings) titled `label` ("" none), `id` its identity; see
  // SettingsSpec. By default a flat list from this backend's own widgets, so every backend has
  // one: the search box, then each group as a "[title]" line (and a reset when it has keys to
  // reset), each key as its editor labelled with its path under the root, a reset beside a
  // changed one, and its tooltip. Defined in settings_emit.cpp.
  virtual SettingsEdit settings(const char *label, const char *id, const SettingsSpec &spec);
  // A read-only progress bar at `fraction` (0..1) with `overlay` drawn over it (empty: the
  // percent). By default a text value, "[########------------] 40%", so every backend has one.
  virtual void progress_bar(const char *label, float fraction, const std::string &overlay) {
    const float f = fraction > 0.f ? (fraction < 1.f ? fraction : 1.f) : 0.f;
    const int filled = static_cast<int>(f * 20.f + 0.5f);
    std::string bar = "[" + std::string(std::size_t(filled), '#') +
                      std::string(std::size_t(20 - filled), '-') + "] ";
    bar += overlay.empty() ? std::to_string(static_cast<int>(f * 100.f + 0.5f)) + "%" : overlay;
    text_value(label, bar);
  }
  // An activity indicator (Kind::Spinner) at `seconds` on the host's frame clock (Runtime::
  // frame_clock; frozen while the widget is disabled), with `label` beside it. By default a text
  // line, the glyph spinner_glyph() picks and the label: braille dots, or | / - \ with `ascii` or
  // where the surface cannot show braille (unicode_glyphs()).
  virtual void spinner(const char *label, double seconds, bool ascii) {
    std::string line = spinner_glyph(seconds, ascii || !unicode_glyphs());
    if (label && *label)
      line += std::string(" ") + label;
    text_line(line.c_str());
  }
  // Whether the surface shows glyphs beyond ASCII (braille, box drawing). Default yes.
  virtual bool unicode_glyphs() const { return true; }
  virtual bool button(const char *label) = 0;           // returns clicked
  // §5.27 a button with a picture and/or drawn chosen (ButtonLook); returns clicked. Default: the
  // plain button(label), for a backend that draws neither (Capabilities::button_icon and
  // button_selected say which one does).
  virtual bool button_with(const char *label, const ButtonLook &look) {
    (void)look;
    return button(label);
  }
  virtual bool menu_item_action(const char *label) = 0; // returns clicked
  // ARIADNE_SHELL.md 4.9 an action item with an icon (MenuItemLook); returns clicked. Default: the
  // label alone, for a backend that draws no pictures in a menu (Capabilities::menu_icon false).
  virtual bool menu_item_with(const char *label, const MenuItemLook &look) {
    (void)look;
    return menu_item_action(label);
  }
  // ARIADNE_SHELL.md 4.9 (SH19) a submenu with an icon, as menu_item_with draws an item's (a
  // running application's row in the Apps menu); returns open. Default: the label alone.
  virtual bool begin_menu_with(const char *label, const MenuItemLook &look) {
    (void)look;
    return begin_menu(label);
  }
  // How tall, in device pixels, menu_item_with draws an icon: a menu line at the display's scale,
  // the size the runtime picks an application's icon for (choose_icon). 0: it draws none.
  virtual int menu_icon_px() const { return 0; }

  // §4.6 widget-level on_click: did the LAST item drawn get clicked this frame? The walk queries
  // this after emitting any widget carrying an on_click (Runtime::emit_node), the same way it uses
  // button()'s return for a Button's `on`. Defaults false — a backend with no per-item pointer
  // input reports no widget clicks (the SDL document-level on_pointer path still works). The ImGui
  // backend returns ImGui::IsItemClicked(); a mock/test backend can drive it.
  virtual bool item_clicked() { return false; }

  // §4.6 widget-level on_hover / on_drag: per-item pointer state for the LAST item drawn, queried
  // by the walk right after emitting a widget that carries on_hover / on_drag (Runtime::emit_node)
  // — the continuous counterparts of item_clicked. item_hovered(): the pointer is over the item
  // this frame. item_dragged(): the item is being actively dragged this frame. Both default false —
  // a backend with no per-item pointer input reports neither (the document-level on_pointer path
  // still works). The ImGui backend returns IsItemHovered() / (IsItemActive() &&
  // IsMouseDragging()); a mock/test backend can drive them. A disabled item reports false for both.
  virtual bool item_hovered() { return false; }
  // §10.2 whether a tooltip given now (set_tooltip) would show: the last item is under the pointer,
  // or, where a backend shows the focused item's tooltip (a terminal), has the focus.
  virtual bool item_shows_tooltip() { return item_hovered(); }
  virtual bool item_dragged() { return false; }
  // §4.6 a group with `on_click:`, `on_hover:`, `on_hover_end:` or `hover: highlight` is ONE item:
  // begin_item_group comes right before its children, end_item_group right after them (balanced,
  // nested like begin_grid), and after end_item_group the group is the last item, so item_clicked,
  // item_hovered, item_pointer and set_tooltip report it over its whole area. A widget inside it
  // that takes its own clicks (a button, a checkbox, a field) keeps them: a click there is not the
  // group's. `id` is stable per group instance (the core's id: or its place in the tree). Default:
  // no bracket, so the last child drawn stays the last item.
  virtual void begin_item_group(const char *id, const ItemGroupOptions &opts) {
    (void)id;
    (void)opts;
  }
  virtual void end_item_group() {}
  // Whether the LAST item drawn shows in its window, not scrolled out of view or clipped away. An
  // autoplaying video plays while it does (§5.13). Default true: a backend that draws everything.
  virtual bool item_visible() { return true; }

  // §5.30 right-click menus (`context_menu:`). For a group or a viewport (`over` Item), the core
  // brackets what the menu is over with begin_context_area / end_context_area and then asks
  // begin_context_menu; for a window (Window), the same around its body, inside begin_window. For
  // the main view (Main) it asks begin_context_menu alone, after the whole walk. `id` is stable per
  // menu instance (under the push_id path). The area lets a backend that opens menus on an item
  // make the area one item (ImGui), and one that opens them by key tell which menu holds the focus
  // (the terminals). Areas nest, innermost last; the innermost menu under the pointer or around the
  // focus is the one that opens. Balanced, like begin_item_group.
  virtual void begin_context_area(const char *id, ContextMenuOver over) {
    (void)id;
    (void)over;
  }
  virtual void end_context_area() {}
  // Whether menu `id` is open this frame: opening it when the user asks for it here (a right-click
  // on its area, a long press, the Menu key or Shift+F10 with the focus in it), as a popup or a
  // list where it was asked for. While it is open the core emits its items (menu_item_action,
  // menu_item_toggle, begin_menu for a submenu, separator) and then calls end_context_menu; an
  // item that runs closes it. `opened` says whether it opened this frame, where and how.
  // Default: it never opens (Capabilities::context_menu false).
  virtual bool begin_context_menu(const char *id, ContextMenuOver over, ContextMenuOpen &opened) {
    (void)id;
    (void)over;
    (void)opened;
    return false;
  }
  virtual void end_context_menu() {}

  // §5.11 a picture or a player that fills the width (`size: "N%"`): the width, in the document's
  // px, the next widget has on its line. In a window that sizes itself to its content, where the
  // content makes the width, at least `at_least`, so a window holding little else still has room
  // for it. 0 where the backend can't tell before it lays out (the terminals): the core then uses
  // the widget's own width.
  virtual float available_width(float at_least) const {
    (void)at_least;
    return 0.0f;
  }
  // §3.0.2 a group's `max_width:` (`px`, the document's): between begin_max_width and
  // end_max_width (balanced, nested like begin_item_group) the line is at most `px` wide, so text
  // wraps, a picture or a player that fills the width (`size: "N%"`) and a card's frame stop there,
  // and the column is centred in a wider room. Default: nothing (a terminal's window is laid out
  // after its widgets are drawn, so the line's room is its own).
  virtual void begin_max_width(float px) { (void)px; }
  virtual void end_max_width() {}
  // §3.0.2 a group's `scroll: true`: between begin_scroll and end_scroll (balanced, nested like
  // begin_max_width, and outside it) the children are drawn in a region as tall as the room left
  // below it in its window, which scrolls them on its own: a column of tools taller than the window
  // scrolls beside the views, and the window does not. `id` names the region (the group's). In a
  // window that fits its content the children are drawn inline, as the window fits them. Default:
  // inline (a terminal's window scrolls its own lines).
  virtual void begin_scroll(const char *id) { (void)id; }
  virtual void end_scroll() {}

  // §4.6 widget-level on_drag_start / on_drag_end: one-shot EDGES for the LAST item drawn.
  // item_drag_started(): the item just became active this frame (a press/drag gesture began).
  // item_drag_ended(): the item just stopped being active (the gesture ended / released). The ImGui
  // backend returns IsItemActivated() / IsItemDeactivated(); both default false.
  virtual bool item_drag_started() { return false; }
  virtual bool item_drag_ended() { return false; }

  // §4.6 event scope: the pointer state for the LAST item drawn, for a widget handler's `event`
  // dict. Fills x/y (pointer position in the item's own content-rect-local pixels), dx/dy (drag
  // delta this gesture) and button (1-based; 0 = none). Returns true if it filled real values.
  // Default false / zeros — a backend with no per-item pointer info delivers a zeroed event (the
  // handler still fires; it just reads zeros). The ImGui backend derives these from GetMousePos -
  // GetItemRectMin and GetMouseDragDelta.
  virtual bool item_pointer(float &x, float &y, float &dx, float &dy, int &button) {
    x = y = dx = dy = 0.0f;
    button = 0;
    return false;
  }

  // ---- state-bound (value-in / edit-out) ----------------------------------
  virtual BoolEdit menu_item_toggle(const char *label, bool current) = 0;
  virtual BoolEdit checkbox(const char *label, bool current) = 0;
  virtual IntEdit slider_int(const char *label, const char *key, int current, int lo, int hi) = 0;
  virtual DoubleEdit slider_double(const char *label, const char *key, double current, double lo,
                                   double hi, const char *fmt) = 0;
  // A slider_float with `log: true`: its handle moves by ratio. A backend without one draws the
  // linear slider.
  virtual DoubleEdit slider_double_log(const char *label, const char *key, double current,
                                       double lo, double hi, const char *fmt) {
    return slider_double(label, key, current, lo, hi, fmt);
  }
  virtual IndexEdit combo(const char *label, int current_index,
                          const std::vector<std::string> &options) = 0;
  // Kind::Radio: the same choice with every option shown, side by side when `row`. A backend
  // with no radio buttons draws it as a combo.
  // A tab bar (Kind::Tabs): `labels` side by side, `current` the selected one; returns the pick
  // when the user selects another. `id` is the bar's identity. The default draws a row of radio
  // buttons (a backend with no tabs).
  virtual IndexEdit tab_bar(const char *label, const char *id, int current,
                            const std::vector<std::string> &labels) {
    (void)id;
    return radio(label, current, labels, true);
  }
  // A list (Kind::List): `items` one row each, `current` the selected one (-1: none). Returns a
  // selection, and whether the Add or Remove button was pressed. The default draws the rows as
  // stacked radio buttons and the two buttons under them.
  virtual ListEdit list(const char *label, const char *id, int current,
                        const std::vector<std::string> &items, const ListOptions &o);
  virtual IndexEdit radio(const char *label, int current_index,
                          const std::vector<std::string> &options, bool row) {
    (void)row;
    return combo(label, current_index, options);
  }
  // §5.26 a radio with a colour for each option: option i's text in `colors[i]` where that is set
  // (`colors` may be shorter than `options`; the rest, and the caption, keep the backend's). The
  // default draws the plain radio.
  virtual IndexEdit radio_colored(const char *label, int current_index,
                                  const std::vector<std::string> &options, bool row,
                                  const std::vector<ItemColor> &colors) {
    (void)colors;
    return radio(label, current_index, options, row);
  }
  // A single-line text field bound to a string state key (Kind::InputText; Kind::InputInt reuses it
  // with the core coercing to/from an int). `key` is the stable per-widget id (the resolved state
  // path), like the sliders, so the backend can hold the in-progress text across frames; `current`
  // is the value in state at frame start. Returns {changed, committed, value, entered}, where
  // committed is the write edge (Enter or focus-leave) and entered says it was Enter. A backend
  // with no text entry still implements it — a terminal renders the field read-only and reports no
  // edit. `masked` (`password: true`) shows a mask in place of the text, never the text itself.
  virtual StringEdit input_text(const char *label, const char *key, const std::string &current,
                                bool masked) = 0;

  // A field to post a message (Kind::MessageInput), keyed like input_text. One line until the user
  // adds another (Shift+Enter, with `multiline`); Enter sends: {submitted, value} = the message,
  // and the field is cleared, keeping focus. Losing focus reports the draft as committed. The
  // default is a single-line input_text whose commit is the send, for a backend without one.
  virtual MessageEdit message_input(const char *label, const char *key, const std::string &current,
                                    const MessageInputOptions &opts) {
    (void)opts;
    const StringEdit e = input_text(label, key, current, false);
    MessageEdit out;
    out.changed = e.changed;
    out.committed = out.submitted = e.committed && !e.value.empty();
    out.value = e.value;
    return out;
  }

  // A read-only, scrollable text buffer (Kind::TextView): `text`'s lines, split on '\n', keyed by
  // `key` (the backend keeps its scroll position under it). The default draws the last lines that
  // fit `opts.height` (16 px a line, 8 lines without one) as text lines, and never reports the top.
  virtual TextViewEvent text_view(const char *label, const char *key, const std::string &text,
                                  const TextViewOptions &opts) {
    (void)label;
    (void)key;
    const std::size_t rows =
        opts.height > 0.0f ? static_cast<std::size_t>(opts.height / 16.0f) + 1 : 8;
    std::vector<std::string> lines;
    for (std::size_t i = 0; i <= text.size();) {
      const std::size_t j = std::min(text.find('\n', i), text.size());
      lines.push_back(text.substr(i, j - i));
      i = j + 1;
    }
    for (std::size_t i = lines.size() > rows ? lines.size() - rows : 0; i < lines.size(); ++i)
      text_line(lines[i].c_str());
    return {};
  }

  // Draw a host-published image named `name` at display `width` px (height from the image's
  // aspect). A read-only viewer of a buffer the host set via a backend-specific publish API (e.g.
  // ImGuiBackend::set_image) — used for live rasters (a nav occupancy/risk grid colorized to a
  // cvc::image). NON-PURE: the default returns false (a backend with no image/texture path — a
  // terminal); the core then shows the name as text. Returns true if it actually drew.
  virtual bool draw_image(const char *name, float width) {
    (void)name;
    (void)width;
    return false;
  }
  // §5.11 lazy loading, as a browser's loading="lazy": whether a picture draw_image(name, width)
  // would draw at the cursor, `aspect` (height / width) its shape, is in its window's view or
  // within about a screen of it. The core neither asks the cache for a picture by URI that isn't
  // (no fetch, no decode, not kept as one the screen shows) nor draws it, and reserve_image keeps
  // its room. Default true: a backend that lays out after the walk (the terminals) can't tell, and
  // every picture loads.
  virtual bool image_near_view(float width, float aspect) const {
    (void)width;
    (void)aspect;
    return true;
  }
  // The room draw_image(name, width) takes for a picture of shape `aspect`, taken with nothing
  // drawn: a picture image_near_view says is far from the view. Default: nothing (a backend whose
  // image_near_view is always true is never asked).
  virtual void reserve_image(float width, float aspect) {
    (void)width;
    (void)aspect;
  }

  // §5.11 how many of the display's pixels a document px covers where draw_image draws a picture:
  // the core fits a picture by URI at this scale (media::raster_scale), so its raster is as sharp
  // as the screen shows it and no larger. The default, 1, is a px on a pixel.
  virtual double display_scale() const { return 1.0; }

  // Draw image `name` inside a BOX_W x BOX_H px box, its aspect ratio kept ("contain"): scaled to
  // touch the box on one axis and centred, the spare width or height left as bars. The box keeps
  // its size whatever shape the image is, so a portrait phone camera in a landscape tile shows
  // whole and unsquashed, and the tile does not grow. The default draws at the box width (the
  // image's height then follows its aspect), for a backend that cannot fit; same return.
  virtual bool draw_image_fit(const char *name, float box_w, float box_h) {
    (void)box_h;
    return draw_image(name, box_w);
  }

  // Publish/replace the image draw_image(name, ...) shows. The ImGui and terminal backends store
  // it (the ImGui one uploads it to a texture lazily); the core uses it for raster previews it
  // renders itself (the composed tf_editor). Default: dropped, matching a backend with no image
  // path. Call on the render/host thread.
  virtual void set_image(const std::string &name, const cvc::image &img) {
    (void)name;
    (void)img;
  }
  // Forget the image published as `name` (its texture, its resampled copies): the core no longer
  // draws it (a picture by URI the media cache dropped, §5.11). Default: nothing kept, nothing to
  // do.
  virtual void drop_image(const std::string &name) { (void)name; }

  // §5.12 a container's background: begin_backdrop comes right before a group's children (or
  // right after begin_window, with Backdrop::window, for a window's), end_backdrop right after them
  // (before end_window); balanced, nested like begin_grid. The backend draws `bd.image` behind
  // what is emitted between them, fitted to the area they take, over `bd.fill` where has_fill
  // (§5.26). Default: no background, the content drawn as without one.
  virtual void begin_backdrop(const Backdrop &bd) { (void)bd; }
  virtual void end_backdrop() {}

  // A transfer-function editor (Kind::TfEditor; a port of VolumeRover2's ColorTable2): the colour
  // ramp, opacity curve, isocontour bars and the overlay layers over a zoomable canvas. `key` is
  // the stable per-instance id ("<resolved bind>#<instance id>"); the drag, selection and menu are
  // kept on `in.draw`, so two editors on one model keep their own. The core owns the state
  // read/write.
  // CV8c: the default is the core's (tf_editor_draw.cpp, ARIADNE_CANVAS.md 13.2): a zoom strip, the
  // editor's canvas and an axis drawn on canvas() primitives, its right-click menu, popups and
  // tooltips through the calls above; a terminal draws that picture and returns `rows`, the core
  // composing its sliders, pickers and buttons under it. Where canvas() draws its text form (no
  // canvas, a terminal without colour) it returns {drawn:false}, and the core composes the whole
  // editor from sliders, colour pickers and buttons. Virtual for a test's backend.
  virtual TfEdit tf_editor(const char *label, const char *key, const TfEditorInput &in);

  // An RGB colour picker bound to an "r,g,b" state key (each 0..1). NON-PURE: the default returns
  // {drawn:false}, so a backend that has no colour widget (a terminal) need not implement it — the
  // core then falls back to showing the value as text. A backend that draws it edits `rgb` in place
  // and returns {drawn:true, changed, committed, rgb}. The core owns the state read/write.
  virtual ColorEdit color(const char *label, const float rgb[3]) {
    (void)label;
    (void)rgb;
    return {};
  }
  // The same picker showing the colour as "#rrggbb" beside its swatch rather than one field per
  // channel (the widget's `fmt: hex`). The default is color(): a backend that draws a colour one
  // way need not implement it.
  virtual ColorEdit color_hex(const char *label, const float rgb[3]) { return color(label, rgb); }

  // ---- host services: the verbs the core binds from them (§10.7) ----------
  // Put `text` on the system clipboard, for (clipboard-set TEXT) run by a document on `app`: true
  // when it went there, or was sent where nothing reports back (a terminal's OSC 52, a browser's
  // asynchronous write). The core binds the verb only where Capabilities::clipboard. Default: no
  // clipboard.
  virtual bool set_clipboard(cvc::app &app, const std::string &text) {
    (void)app;
    (void)text;
    return false;
  }
  // Make the window cover the whole screen, or not, for (fullscreen ON): true when the host did or
  // asked (a browser grants it only within a user's gesture). Only called where
  // Capabilities::fullscreen. is_fullscreen: whether it does now (a browser's Esc ends it without
  // the document hearing a key). Defaults: no such window.
  virtual bool set_fullscreen(bool on) {
    (void)on;
    return false;
  }
  virtual bool is_fullscreen() const { return false; }
  // §5.13 the fullscreen view: one picture or player shown alone over everything, with no chrome
  // (`fullscreen: true` on an image: or video:). The core draws it between begin_fullscreen_view
  // and end_fullscreen_view in place of the document's tree, sized to the view. Default: none
  // (`shown` false), and the core closes it.
  virtual FullscreenView begin_fullscreen_view() { return {}; }
  virtual void end_fullscreen_view() {}
  // §10.8 the host's own file picker, for (file-pick): true when it asked the user, and then `done`
  // is called once, on the thread that draws, in a later frame (from begin_frame, say): with the
  // files picked, none when the user cancelled. False when it has none: the core then asks through
  // the page's <input type=file> in a browser build, else draws its own "Open file" window with
  // this backend's widgets. Default: none.
  virtual bool pick_files(const FilePickRequest &req, FilePickDone done) {
    (void)req;
    (void)done;
    return false;
  }

  // ---- custom widgets: the novel-primitive escape (§16.1b) ----------------
  // Draw a registered custom widget the compositional path can't express (a colour
  // wheel, a GLSL canvas, …). `type` is the widget's custom_type, `current` its bound
  // value as a string (empty when unbound), and `w` the full Widget (props/label). A
  // backend that knows `type` draws it and returns {handled:true, …}; the DEFAULT is a
  // no-op {handled:false}, so a backend need NOT implement this (it is not a forced
  // override) — the core then shows a placeholder. The core owns the state read/write;
  // the backend only draws value-in and reports the edit. Most custom widgets should
  // use the compositional register_widget_type instead — this is for genuinely new
  // primitives, and only a backend that supports them renders them.
  virtual CustomEdit custom_widget(const char *type, const std::string &current, const Widget &w) {
    (void)type;
    (void)current;
    (void)w;
    return {};
  }
  // The state prefix the custom widget being drawn sits in, which its `bind:` resolves against:
  // the document's, or the mount's around it (a load:ed module's <prefix>.includes.<as>, §12). The
  // core sets it for the length of each custom_widget() call, so a handler that resolves keys of
  // its own (a viewport's pick:) resolves them where the widget's bind: goes, with resolve_bind,
  // inside a module's sandbox. Empty outside a call.
  const std::string &custom_scope() const { return custom_scope_; }
  void set_custom_scope(std::string scope) { custom_scope_ = std::move(scope); }

private:
  std::string custom_scope_;
  std::vector<MediaSaveAsk> media_saves_; // §5.29 take_media_saves
};

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_BACKEND_H

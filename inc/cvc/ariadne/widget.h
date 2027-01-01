#ifndef CVC_ARIADNE_WIDGET_H
#define CVC_ARIADNE_WIDGET_H

// Ariadne — the context-agnostic UI & scene DSL (cvc::ariadne, pure libcvc).
//
// widget.h is the retained widget-tree node model — the in-memory "DOM" the
// per-frame walk (ariadne.cpp) renders through a pluggable Backend (backend.h).
// It is deliberately backend-free (a plain data struct): no ImGui, no VTK, no
// terminal library — any consumer can build a tree without pulling a UI toolkit,
// and any Backend (ImGui-over-VTK, a terminal, …) can render the same tree.
//
// This is the P0 slice: a useful subset of widget kinds, built programmatically
// (see the builder helpers). The YAML loader (slice 1) will construct the same
// Widget tree from a .ari document; the state-tree layout, expressions, and the
// full widget vocabulary follow the roadmap (docs/roadmap/CVCGL-UI-DSL-ROADMAP.md).

#include <cstdint>
#include <cvc/ariadne/app_icons.h>   // MenuIcons: a menu item's icon set (ARIADNE_SHELL.md 4.9)
#include <cvc/ariadne/canvas.h>      // CanvasView, CanvasFit: a canvas's units (Kind::Canvas)
#include <cvc/ariadne/color_value.h> // ItemColor: a widget's colour (§5.26)
#include <cvc/ariadne/tooltip_options.h> // TooltipSpec: `tooltip:` as a map (§10.2)
#include <cvc/ariadne/value.h>       // Widget::props for a Kind::Custom widget
#include <exception>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
namespace ariadne {

// The widget kinds realized in the P0 walker. Structure (menubar/menu/window/
// group) plus the common state-bound leaves and fire-once actions.
enum class Kind {
  Group,          // a plain vertical container (the default)
  Menubar,        // the main menu bar (top strip)
  Menu,           // a menu inside the menubar
  MenuItemToggle, // a menu item bound to a bool state path (a tick)
  MenuItemAction, // a fire-once menu item -> raises `on` event
  Window,         // a floating window (title bar / move / resize / collapse)
  Text,           // static caption OR a read-only view of a state path
  Separator,      // a horizontal rule
  Progress,       // a read-only bar: the number at a state path, over [lo, hi]
  Plot,           // a read-only line graph: the comma-separated numbers at a state path
  Chart,          // read-only curves: series with their own x, bands, markers, log y, a cursor
  Settings,       // an editor for every key under a state subtree, each drawn from its metadata
  Checkbox,       // bound bool state
  SliderInt,      // bound int state, [ilo, ihi]
  SliderFloat,    // bound double state, [lo, hi]
  Combo,          // bound enum-as-text state
  InputText,      // bound string state (a single-line text field)
  InputInt,       // bound int state (a single-line numeric field)
  Color,          // bound "r,g,b" state (an RGB picker; §G7)
  Image,          // a host-published image viewer (a live raster); src / bound name
  Button,         // a fire-once button -> raises `on` event
  TfEditor,       // a transfer-function editor bound to a cvc::tf::model key (§10; props = config)
  Custom,         // a registered custom widget type (custom_type + props); §extensibility
  WindowsMenu,    // the built-in Windows menu (reopen a closed window): placed here in a menubar,
                  // or, outside one, the document's setting for it (bdef false: no such menu)
  Radio,          // bound enum-as-text state, every option shown (a combo's fields; radio_row)
  Spinner,        // an activity indicator: a glyph the host turns by its frame clock, and a label
  TextView,       // a read-only, scrollable multi-line text buffer (a chat log, a console)
  MessageInput,   // a field to post a message: Enter sends it, Shift+Enter adds a line
  Video,          // a video player (§5.13): src URI, picture box, controls; bind = its state keys
  Audio,          // an audio player (§5.13): the same without a picture
  TrayIcon,       // an icon at the menubar's right end (label = glyph): a click raises `on`, or
                  // opens its `children` as a menu; `badge` over its corner, `tone` its colour
  Tabs,           // a tab bar bound to a key: over its children (one tab each, the selected one
                  // shown under it), or over `options:` alone (a switch)
  List,           // rows of a state array (count at bind, rows at bind.<i>), one selected, with
                  // Add / Remove buttons that edit the array
  Heatmap,        // a rows x cols grid of cells, each filled from a colour ramp by its value, with
                  // an optional text, corner mark and tooltip; hover and click report the cell
  Canvas,         // a drawing of the shapes a program keeps in state (<bind>.shapes), in its own
                  // units; the pointer reports the point and the shape under it
  Mounts,         // on-demand mounts (docs/roadmap/ARIADNE_SHELL.md 4.2): one isolated mount per
                  // child of the state key at `bind`, loaded when it appears, freed when it goes
  AppSettings,    // the settings pages the running applications add (ARIADNE_SHELL.md 4.14), of
                  // the section in `bind` (applications | main_window), each in its own scope
  Table,          // a header row of columns (a click on a sortable one sorts by it) over rows of
                  // cells, one per column from its `children` with {i} the row, all in one grid
  Tree,           // the children of a state key as nodes, each opening onto its own children
                  // (read only while open), selected into a key, with a menu and an activation
  MessageDialog,  // §5.32 a message box the Runtime shows, modal, while `dialog.show` is true: the
                  // label's text, `options` its buttons; the answer goes to `bind`, then `on` runs
  FileDialog,     // §5.32 a file dialog the Runtime shows, modal, while `dialog.show` is true: a
                  // listing within the document's file access (`options` what it takes); the
                  // picked file's handle goes to `bind`, then `on` runs
  AppMenus,       // ARIADNE_SHELL.md 4.9 (SH19) the applications' menus: placed here in a menu, or,
                  // outside a menubar, the document's `app_menus:` setting (label its menu's title,
                  // "" for bar; bdef false: none)
  AppMenu,        // ... one application by its mount id (`bind`, a key or an expression): while it
                  // runs its menu, titled by the label; otherwise an item running `on`
};

// §5.32 what a Kind::MessageDialog or Kind::FileDialog shows, beside its label (a message box's
// text, a file dialog's title), `options` (a message box's buttons, a file dialog's accept list),
// `bind` (where the answer goes) and `on` (what runs after).
struct DialogSpec {
  std::string show;  // the state key that opens it: true opens it, and an answer clears it
  std::string title; // a message box's title ("" = by its kind)
  std::string kind;  // a message box's kind: info, warning, error or question ("" = info)
  std::string input; // a message box's text field: the state key it edits ("" = none)
  std::string dir;   // a file dialog's starting folder, relative to the document's directory
};

// How a Kind::Image fills its box (`fit:`) and the box's shape (`shape:`); media.h fits a picture
// loaded by URI to them.
enum class ImageFit {
  Contain, // the whole image, aspect kept, transparent padding (the default)
  Cover,   // the box filled, aspect kept, the centre cropped
  Fill     // stretched to the box
};
enum class ImageShape { Rect, Circle };

// A container's background picture (`background:` on a window, overlay or group, §5.12): drawn
// behind its content. `src` is a URI (loaded as an image: picture is, §5.11) or a host-published
// image name; `bind` a key or computed expression naming one instead. In a terminal, text can't sit
// on pixels, so `terminal` says what to draw there: dimmed half-blocks behind the content, the
// picture as a row of `banner_rows` above it, or nothing.
enum class BackdropTerminal { Behind, Banner, Off }; // Off: `terminal: none`

// Kind::Chart: where its legend goes (`legend:`; Off for `none`, as BorderShow says why).
enum class ChartLegend { Top, Right, Off };
// One entry of a chart's `series:` list: a state path (or a computed expression) holding the
// series, and the label and style the document gives it ("" takes the series' own, if any).
struct ChartSeriesBind {
  std::string bind;
  std::string label;
  std::string style;
};
// Kind::Heatmap: one stop of its colour ramp (`ramp: [[at, colour], ...]`): a value and the
// colour (0..1) a cell holding it is filled with. Between two stops the colour is mixed in
// proportion; below the first and above the last it is the end stop's.
struct HeatmapStop {
  double at = 0.0;
  float rgb[3] = {0.0f, 0.0f, 0.0f};
};
// Kind::Heatmap: where its legend goes (`legend:`; Off for `none`, the default).
enum class HeatmapLegend { Off, Bottom, Right };
// Kind::Heatmap's settings from the document. The cells, their count and the row and column
// labels come from the subtree at the widget's `bind` (docs/ARIADNE.md §4).
struct HeatmapOptions {
  std::vector<HeatmapStop> ramp; // sorted by `at`; empty: one grey
  float cell_size = 28.0f;       // a cell's side in px, where the backend has pixels
  float gap = 2.0f;              // px between cells
  bool row_labels = true; // `labels: {rows, cols}`: draw the subtree's labels when it has them
  bool col_labels = true;
  HeatmapLegend legend = HeatmapLegend::Off;
  float mark_rgb[3] = {1.0f, 1.0f, 1.0f}; // `mark_color:` a marked cell's corner triangle
};

// Kind::Canvas: what a terminal draws (`terminal:`): the core's picture, or the text form.
enum class CanvasTerminal { Picture, Text };
// Kind::Canvas's settings from the document (docs/roadmap/ARIADNE_CANVAS.md 3.1). The shapes are
// state, the children of <bind>.shapes, read by the Runtime (canvas_emit.cpp).
struct CanvasOptions {
  float w = 0.0f, h = 0.0f; // size: [W, H] px, or W alone (h 0: the view's shape); 0: 320 x 240
  double fill = 0.0;        // fill: the share (to 1) of the room below the box fills; 0 off
  bool view_given = false;  // view: [x, y, w, h] written in the document
  CanvasView view;
  std::string view_src; // view: a key or an expression, read each frame, giving "x,y,w,h"
  CanvasFit fit = CanvasFit::Contain;
  bool y_up = false;
  std::string pointer; // pointer: the key kept with the shape and point under the pointer
  std::string status;  // status: the key kept loading, ready or failed for its pictures
  CanvasTerminal terminal = CanvasTerminal::Picture;
};

// Kind::Settings: one entry of its `groups:` list, the branch at `key` (a path under the root,
// "a.b" for a nested one): drawn in the list's order among its siblings, under `title` ("" its
// name), with `help` as its tooltip ("" the branch's comment), open at first when `open`.
struct SettingsGroupSpec {
  std::string key;
  std::string title;
  std::string help;
  bool open = false;
};
struct Background {
  std::string src;
  std::string bind;
  std::string auth;   // the host credential an http(s) fetch sends
  std::string status; // a state key kept loading|ready|failed (and <key>.error)
  ImageFit fit = ImageFit::Cover;
  float opacity = 1.0f; // 0..1
  BackdropTerminal terminal = BackdropTerminal::Behind;
  int banner_rows = 6;
  // §5.26 `color:` a solid fill behind the content (under the picture, when there is one too):
  // `color` written in the document, or `color_src`, a state path or an expression giving one
  // each frame.
  ItemColor color;
  std::string color_src;
  bool any() const { return !src.empty() || !bind.empty() || color.set || !color_src.empty(); }
  bool has_picture() const { return !src.empty() || !bind.empty(); }
};

// ---------------------------------------------------------------------------
// Sizing & layout (roadmap §3.0.3 / §3.0.3b). A size or track value is one of:
//   auto     — fit content
//   px       — an absolute pixel count
//   percent  — a fraction of the parent's content rect (a "50%" string, or a
//              0..1 fraction the loader multiplies to 0..100)
// ---------------------------------------------------------------------------
enum class Unit { Auto, Px, Percent };

// A size value along one axis. `value` is pixels (Px) or 0..100 (Percent);
// unused for Auto.
struct Extent {
  Unit unit = Unit::Auto;
  float value = 0.0f;
  bool is_set() const { return unit != Unit::Auto; }
};

// ARIADNE_SPEC.md 10.2 `font:` the font a widget and everything inside it are drawn in. Each field
// left unset keeps the font around it (the UI font at the top).
struct WidgetFont {
  std::string family; // "ui", "mono" or an installed family's name; "" the surrounding one
  Extent size;        // Px: px at UI size 100 %; Percent: of the surrounding size; Auto: kept
  int weight = 0;     // 100 to 900, bold from 600; 0 kept
  int italic = -1;    // 1 italic, 0 upright; -1 kept
  bool any() const { return !family.empty() || size.is_set() || weight != 0 || italic >= 0; }
};

// A §3.0.3b size or track value as text: "50%" (or a bare 0<v<1 fraction) a percent, "", "auto"
// or 0 auto (fit), any other number px. Text that is no number is auto. The loader reads a
// document's sizes with it, and a table its columns' widths from state (columns: {bind}).
inline Extent extent_from_text(const std::string &s) {
  Extent e;
  if (s.empty() || s == "auto")
    return e;
  if (s.back() == '%') {
    e.unit = Unit::Percent;
    try {
      e.value = std::stof(s.substr(0, s.size() - 1));
    } catch (const std::exception &) {
    }
    return e;
  }
  try {
    const float v = std::stof(s);
    if (v == 0.0f) {
      // 0 = auto axis / no constraint (§3.0.3: "0 = auto", "0 = unbounded")
    } else if (v > 0.0f && v < 1.0f) { // a fraction -> percent
      e.unit = Unit::Percent;
      e.value = v * 100.0f;
    } else {
      e.unit = Unit::Px;
      e.value = v;
    }
  } catch (const std::exception &) {
  }
  return e;
}

// A widget's sizing within its parent's layout (§3.0.3): a hint plus optional
// min/max floors/ceilings, per axis. All-Auto = let the backend/toolkit size it.
struct Size {
  Extent w, h;         // preferred (hint) size
  Extent min_w, min_h; // floor (Auto = none)
  Extent max_w, max_h; // ceiling (Auto = none)
  bool any() const {
    return w.is_set() || h.is_set() || min_w.is_set() || min_h.is_set() || max_w.is_set() ||
           max_h.is_set();
  }
};

// One layout track — a column width (or, later, a row height): Px → fixed,
// Percent → stretch weight, Auto → fit content (§3.0.3b).
struct Track {
  Unit unit = Unit::Auto;
  float value = 0.0f;
};

enum class LayoutKind { Vertical, Horizontal, Grid };
// `Off`, not `None`: X11 <X11/X.h> defines `None` as a macro, which would break this
// declaration in any translation unit that includes an X11 header first.
enum class BorderShow { Off, Inner, Outer, All };

// A container's layout (§3.0.2 / §3.0.3b). `col_widths` sizes the tracks of a
// Grid/Horizontal layout; `resizable` lets the user drag the column seams (native
// for columns; default off); `borders` shows the inter-cell seams.
struct Layout {
  LayoutKind kind = LayoutKind::Vertical;
  std::vector<Track> col_widths;  // Grid/Horizontal column tracks
  std::vector<Track> row_heights; // Grid row tracks (§3.0.3b increment 2)
  bool resizable = false;
  BorderShow borders = BorderShow::Off;
  bool has_border_color = false;
  float border_color[4] = {0.3f, 0.3f, 0.35f, 1.0f};
  // The first row of cells is a header (a Kind::Table's column headers): a backend that has a
  // header row draws it as one (ImGui's), the others as any row.
  bool header_row = false;
  // A Kind::Table's `fill: true`: the grid takes the rest of its window, both ways. Its columns
  // share any width past theirs in proportion to their widths, and its rows' area runs down to
  // what the window draws after it, the rows that fit there reported (Backend::grid_fit_rows). A
  // window that fits its content has no more room: there the grid is its own size.
  bool fill = false;
  bool is_set() const {
    return kind != LayoutKind::Vertical || !col_widths.empty() || !row_heights.empty() ||
           resizable || borders != BorderShow::Off;
  }
  // A resizable grid with sized rows is realized as a vertical split-pane stack
  // with draggable seams (§3.0.3b: "rows are a manual splitter"); anything else
  // is a table.
  bool is_row_split() const { return resizable && !row_heights.empty(); }
};

// §12 load: one parent-scope "hole" a mount grants its module (link:). The Runtime plants a
// transparent link node at `<mount-sub-prefix>.<name>`, so the module — otherwise chrooted to
// its own subtree — reads/writes exactly this `target` through it. `target` is resolved against
// the mount's PARENT scope (leading '/' = app root). `writable` false = a read-only hole (reads
// see the target; a write stays on the hole's own local value, never scribbling the target).
// One entry of a `requires:` list (roadmap §7.6): something a document or a module needs from the
// host — a capability token, a function its programs call, or a widget type
// (cvc/ariadne/requires.h) — or from the document that loads it, a grant token (grants.h).
// AppRuntime::load checks them: a missing entry fails the load, an `optional: true` one warns.
// `origins` is net.origin's ({name: net.origin, origins: [...]}): the network origins it asks to
// reach.
struct HostRequirement {
  std::string name;
  bool optional = false;
  std::vector<std::string> origins;
  // proc.run's (docs/roadmap/ARIADNE_STDIO.md 5.10): the programs, or the host's lines as written,
  // it asks to run ({name: proc.run, programs: [...]}).
  std::vector<std::string> programs;
};

struct MountGrants;      // grants.h: a mount's asks and grants, and the input it holds for them
struct MountCommandLine; // doc_args.h: a mount's args: block and the argv it was given
struct MountStdio;       // mount_stdio.h: where a mount's stdin, stdout and stderr go

struct LinkHole {
  std::string name; // segment the module sees inside its chroot
  std::string
      target; // granted path (parent-scope-relative, or /-absolute), resolved by the Runtime
  bool writable = true; // false -> read-only (setLinkWritable(false))
  // A channels: grant with `mode: send` (IO-4): the module may send on the channel and nothing
  // else. `writable` is then false: no state write goes through it, and no read.
  bool send_only = false;
};

// A function a document declares in its `functions:` block (docs/ARIADNE.md §6.6): its name and
// its whole (defun name (params) body...) source.
struct FunctionDef {
  std::string name;
  std::string source;
};

// The functions every program in one scope can call: at the document's root, its own and the ones
// it imported; at a mount, the ones the mount granted and the module's own. `prelude` is their
// sources, one a line, which the Runtime runs ahead of each program in the scope (so each program
// defines them in its own process: code is shared, never a closure or a state grant).
struct FunctionScope {
  std::vector<FunctionDef> defs;
  std::string prelude;
};

// A scope over `defs` (prelude built from their sources).
inline std::shared_ptr<const FunctionScope> make_function_scope(std::vector<FunctionDef> defs) {
  auto scope = std::make_shared<FunctionScope>();
  for (const FunctionDef &d : defs)
    scope->prelude += d.source + "\n";
  scope->defs = std::move(defs);
  return scope;
}

// One run of a rich text's `runs:` (§5.20): its text, its style (words among bold, italic, code),
// and, for a link, where it goes (`href`, which the text's on_link: reads) or what it runs
// (`on_click`, only in a list the document writes itself). `tooltip` is what hovering the link
// shows (else its href).
struct TextRunSpec {
  std::string text;
  std::string style;
  std::string href;
  std::string on_click;
  std::string tooltip;
  bool operator==(const TextRunSpec &) const = default;
};

struct MountsSpec;     // Kind::Mounts's slot, below
struct MountScene;     // a mount's scene and datasets (mount_scene.h)
struct MainWindowSpec; // a document's main_window: block (main_window.h)
struct AppearanceSpec; // a document's appearance: block (appearance.h)
struct Contributions;  // what a document's contributes: adds, below
struct Shares;         // what a document's shares: names, below

// Kind::Table: one of its `columns:`: the header's text, the column's track (`width:`, as a
// col_widths entry takes it) and the key a click on the header sorts by (`sort:`; "": the column
// does not sort).
struct TableColumn {
  std::string label;
  Track width;
  std::string sort;
};
// How a table's rows or a tree's nodes are selected (`select:`): not at all (Off, for `none`, as
// BorderShow says why: X11 defines None), one at a time, or several (Ctrl toggles one, Shift takes
// a range).
enum class SelectMode { Off, Single, Multi };
// A table's rows' or a tree's nodes' selection and actions (TableSpec::select, TreeSpec::select).
// `selection` is the state key the selection is kept at ("" : tree.<id>.selected): the selected
// item's key, or with Multi each selected key on a line of its own ("" none). `on_select` runs
// after the user changes it, `on_activate` after a double-click (or Enter) on an item; both get
// the item as `event`.
struct RowSelect {
  SelectMode mode = SelectMode::Off;
  std::string selection;
  std::string on_select;
  std::string on_activate;
};
// Kind::Table's slot (Widget::table): its columns, and `rows`, how many rows of cells it has (a
// count in repeat:'s grammar, worked out each frame). The cells are the widget's children, one per
// column, `{i}` the row; `bind` holds the sort ("name", "-name" descending, "" none; default
// tree.<id>.sort) and `on` runs after the user changes it; `layout` is the grid its columns make.
struct TableSpec {
  std::vector<TableColumn> columns;
  std::string rows;
  // Columns and cells from state (`columns: {bind: key}`, `cells: {bind: key}`), read each frame:
  // column j is <columns_bind>.<j>'s label, width and sort, for j = 0, 1, ... while it exists (in
  // place of `columns` and the layout's col_widths); row i's cell j is the text at
  // <cells_bind>.<i>.<j> (in place of the children). "" : the document's.
  std::string columns_bind;
  std::string cells_bind;
  // The rows' selection (`select:`, `selection:`, `on_select:`, `on_activate:`), and `row_key`,
  // what names row {i} in it: a state path or an expression, `{i}` the row, as a cell's bind is
  // ("" : the row's index).
  RowSelect select;
  std::string row_key;
};

// Kind::Tree's slot (Widget::tree): the widget's `bind` is the root, whose children are the top
// nodes, in name order (as repeat: {children: key} enumerates them); a node's key is its path
// under the root ("volumes.head"). `field` names the child whose value a node shows ("" : its
// name; that child is no node), `depth` how many levels show (0: all), `rows` how many lines the
// tree is tall where the backend scrolls (0: as many as it shows), `on_expand` runs when the user
// opens a node (before its children are read again: a document may fill them in), and `empty` is
// shown while the root has no children. The open nodes' keys are kept at tree.<id>.expanded, one a
// line.
struct TreeSpec {
  RowSelect select;
  std::string field;
  int depth = 0;
  int rows = 0;
  std::string on_expand;
  std::string empty;
};

// §5.3 a `state:` block's seeds, in document order: each a path (relative to the prefix it is
// written under, or app-root-absolute with a leading '/') and the text written there.
using StateSeeds = std::vector<std::pair<std::string, std::string>>;

// One node of the retained tree. `bind` is a cvc::state path (relative to the
// Runtime's prefix, or absolute with a leading '/'); `on` is an event name a
// host handler is registered for (Runtime::on). Empty fields are simply unused
// by the kinds that don't read them.
//
// WidgetNode is every field but the node's two subtrees (Widget::children and
// Widget::context_items), so a Widget copies and frees its tree node by node,
// never recursing once per level (a document nested thousands deep is copied by
// a repeat: each frame, and freed, on a small stack).
struct WidgetNode {
  Kind kind = Kind::Group;
  // Document coverage (doc_coverage.h): the element of the document this widget was parsed from,
  // an index into the app's document table; 0 with coverage off. An include:'s widget has its
  // unit's. A repeat: copy carries it.
  std::uint32_t origin = 0;

  std::string id;    // stable widget id suffix; defaults to `label`
  std::string label; // display text / window title / menu name
  std::string bind;  // cvc::state path for bound widgets
  // The event (a name or a '(' program) an action widget (Button / MenuItemAction) raises; on a
  // bound widget (checkbox, sliders, combo, input_text/int, color, tf_editor, a bound menu_item),
  // raised after each committed write, so the handler sees the new value in state.
  std::string on;
  // §4.6 widget-level pointer handlers: each a two-shape value (an event name OR a program starting
  // with '(') fired for THIS widget — enqueued in the walk when the backend reports the matching
  // per-item pointer state, like Button's `on`. Any widget kind may carry any of them.
  //   on_click — the item was clicked this frame (Backend::item_clicked / ImGui::IsItemClicked).
  //              A one-shot edge: fires once per click.
  //   on_hover — the item is hovered (Backend::item_hovered / ImGui::IsItemHovered). CONTINUOUS:
  //              fires EVERY frame the pointer is over the item, so its handler should be
  //              idempotent/cheap (typically a state-set), like an on:tick body.
  //   on_drag  — the item is being actively dragged (Backend::item_dragged). CONTINUOUS: fires
  //              every frame the drag is active.
  //   on_drag_start — the item just became active this frame (Backend::item_drag_started /
  //              ImGui::IsItemActivated). A one-shot EDGE at the start of a press/drag gesture.
  //   on_drag_end — the item just stopped being active this frame (Backend::item_drag_ended /
  //              ImGui::IsItemDeactivated). A one-shot EDGE at the end of the gesture (release).
  // §4.6 event scope: when the handler is a PROGRAM, it runs with an `event` dict bound (read with
  // (get-attr event "x")): x/y are the pointer position in the item's own content-rect-local
  // pixels, dx/dy the drag delta this gesture, button the 1-based button. (A bare-name handler
  // routes to a host C++ handler and carries no payload.) The document-level on_pointer resident
  // remains the way to see the raw pointer stream; these give a widget handler its own local
  // coordinates. Disabled widgets fire none of these (the backend reports false while disabled).
  std::string on_click;
  std::string on_hover;
  std::string on_drag;
  std::string on_drag_start;
  std::string on_drag_end;
  // on_hover_end — the pointer left the item (or the item went) this frame: a one-shot EDGE after
  // the frames on_hover fired, with no `event`.
  std::string on_hover_end;
  // A Kind::Group's `hover: highlight`: the group is drawn lit while the pointer is over it. A
  // group with on_click / on_hover / on_hover_end or this is one item (Backend::begin_item_group).
  bool hover_highlight = false;

  // §4 read-lane (reactive): a state_exec predicate re-evaluated each frame; when it
  // is non-empty and evaluates falsy the widget (and its subtree) is skipped this
  // frame. Read-only, prefix-scoped, step/time-capped, fail-safe (a broken predicate
  // HIDES the widget and warns once — see Runtime). Empty = always visible.
  std::string visible_when;

  // §4 read-lane (reactive): predicates that grey a widget (and its subtree) out —
  // still drawn, but non-interactive. `enabled_when` disables when it is falsy;
  // `disabled_when` disables when it is truthy (both may be set). Fail-safe DISABLES on a
  // broken predicate (§4.1). Empty = always enabled. Realized via the backend's
  // begin_disabled()/end_disabled() scope.
  std::string enabled_when;
  std::string disabled_when;

  // §4 read-lane (reactive): a Combo's options as a computed expression (a list) evaluated
  // each frame, instead of the static `options` list. Empty = use the static list. Fail-safe
  // to an empty list on a broken expr.
  std::string options_expr;

  // §4 read-lane: a hover tooltip. A literal string, OR (if it starts with '(') a computed
  // expression re-evaluated each frame. Empty = no tooltip.
  std::string tooltip;
  // §10.2 `tooltip:` written as a map: its options beyond `text:` (which is `tooltip`). any()
  // false: none, and the tooltip is drawn as text alone.
  TooltipSpec tooltip_spec;

  // Kind::TrayIcon: the badge's tone, "info" (default), "warn" or "error", or an expression that
  // gives one each frame.
  std::string tone;
  // Kind::TrayIcon: the tray's clock (§5.22). In a menubar it places the clock there; elsewhere it
  // is the document's setting for it (bdef: shown or not).
  bool tray_clock = false;
  // Kind::TrayIcon: the tray's bell (§5.24), the host's notification feed. In a menubar it places
  // the bell there; elsewhere it is the document's setting for it (bdef: shown or not), and
  // bell_always (`notifications: always`) shows it with an empty feed too.
  bool tray_bell = false;
  bool bell_always = false;
  // Kind::Menu: `role: app` (ARIADNE_SHELL.md 4.9, SH19). In a mounted application's bar, its
  // items go straight into the application's menu rather than under a submenu of its own; alone
  // it is an ordinary menu.
  bool app_role = false;
  // Kind::MenuItemAction (ARIADNE_SHELL.md 4.7, SH19c): `key:`, the id of one of its document's
  // keys: bindings, whose key it shows (and whose on: it runs when it has none of its own); and in
  // a contributed menu `section:` and `order:`, which sort it among its application's items.
  std::string key_action;
  std::string menu_group;
  double menu_order = 0.0;
  // Kind::Menubar: when its menus fold into one ≡ menu (§5.23): "auto" (or empty) when they and
  // the tray do not fit across the bar, "never", or "always".
  std::string collapse;

  // `autofocus: true`: the widget takes keyboard focus each time it appears (a form's first field,
  // so a person can just type). If it cannot take focus, the next one that can does.
  bool autofocus = false;
  // `default: true` on a button (§5.10): Enter in a one-line text field of the innermost window or
  // group around the field that holds one presses it, as a click would.
  bool default_button = false;
  // `password: true` on an input_text: the backend shows a mask, not the text. The value is still
  // in state, as any input_text's is.
  bool password = false;
  // Kind::Spinner `glyphs: ascii`: turn | / - \ rather than braille dots (a console without them).
  bool ascii_glyphs = false;

  // §3/§4 dynamic repetition: when non-empty, this widget is a TEMPLATE emitted `repeat`
  // times, where `repeat` is a count expression re-evaluated each frame (capped, fail-safe
  // 0). Each instance gets its own backend id and has the `{i}` token (the 0-based index)
  // substituted into its bind / on / label / predicate / tooltip strings, so instances can
  // address distinct state (e.g. bind: items.{i}.on). Empty = emitted once.
  std::string repeat;
  // `repeat: {children: key}`: `repeat` is then a state key, and the template is emitted once per
  // child of it, in name order. An instance is the child it names, not a position: `{key}` is the
  // child's name (and `{i}` its place this frame), its backend id and a repeated mount's
  // sub-prefix go by the name, so it keeps its state as siblings come and go.
  bool repeat_children = false;

  // numeric widget params
  double lo = 0.0, hi = 1.0, def = 0.0; // SliderFloat
  int ilo = 0, ihi = 100, idef = 0;     // SliderInt
  bool bdef = false;                    // Checkbox / MenuItemToggle default
  std::string fmt = "%.3f";             // SliderFloat printf format
  // SliderFloat `log: true`: the handle moves by ratio, not difference, so a range of 1 to 5000
  // is as easy to set at its low end as at its high (a backend without one draws it linear).
  bool log_scale = false;
  // Slider `range: key`: the range is the bound key's "min" and "max" properties (as a parameter
  // table writes them, cvc/core/param_table.h; a node may write them as its data changes), read
  // each frame, each falling back to lo: / hi: while the key has none.
  bool range_from_key = false;
  // A slider writes its key on every change while it is dragged, so what it drives follows the
  // drag. `commit: release` (true here) writes once, when the drag ends: for a key whose change is
  // too costly to redo every frame.
  bool commit_on_release = false;
  std::string sdef; // Combo / Radio default (an option label, or — with `values` — a value)
  std::vector<std::string> options; // Combo / Radio options (the DISPLAYED labels)
  bool radio_row = false;           // Radio: the options side by side (`radio_row:`), else stacked
  // Kind::Tabs with children: each child's tab title (its `tab:`, else its label), parallel to
  // `children`. With none, the bar is over `options` (and `values`), as a radio is.
  std::vector<std::string> tab_titles;
  // Kind::List: `bind` is the array, the row count at <bind> and the rows at <bind>.<i>.<field>
  // (what host.set_table and state-from-json write, what a repeat: counts). Each row shows its
  // `list_field` (default name); `list_current` holds the selected row's index, -1 for none
  // (default <bind>.current); `list_add` / `list_remove` show the Add and Remove buttons; an added
  // row starts with the fields `list_new` gives, "{n}" in a value standing for its number from 1;
  // `on_add` / `on_remove` run after an edit (and `on` after a selection). `list_rows` is how many
  // rows show at once in a window backend.
  std::string list_field = "name";
  std::string list_current;
  bool list_add = false;
  bool list_remove = false;
  std::vector<std::pair<std::string, std::string>> list_new;
  std::string on_add, on_remove;
  int list_rows = 6;
  // §4 Combo value mapping: a parallel list the same length as `options`, so the bound key holds
  // `values[i]` (e.g. an int) while the combo shows `options[i]`. Empty = the key holds the option
  // TEXT (the default). Ignored when `options_expr` computes the options (no parallel values).
  std::vector<std::string> values;

  // Window initial placement (a backend hint; seeded first-use, user drag wins).
  bool has_pos = false;
  float pos_x = 0.f, pos_y = 0.f;

  Size size;                  // §3.0.3 / §3.0.3b: hint/min/max, px|percent|auto per axis
  Layout layout;              // §3.0.2 / §3.0.3b: container layout + tracks + borders
  // §3.0.2 a group's `max_width:` (document px, > 0): its children's line is at most this wide,
  // the column centred in a wider room (Backend::begin_max_width). 0: the room it has.
  double max_width = 0.0;
  // §3.0.2 a group's `scroll: true`: its children in a region as tall as the room left below it in
  // its window, scrolled on their own (Backend::begin_scroll).
  bool scroll = false;
  float frame_border = -1.0f; // §3.0.3b: widget/window border width in px; <0 = backend default

  // Window `closable:` (default true): a close (X) button in its title bar; its open state persists
  // at tree.<id>.open (default open). Closed → not rendered; the built-in Windows menu, or a
  // menu_toggle bound to the same key (e.g. a "Settings" menu), opens it again (§5.9).
  // `closable: false` = a window with no X.
  bool closable = true;
  // Window `maximizable:` (default true): a square button in its title bar fills it to the screen
  // under the main menu bar, and back; its state is tree.<id>.maximized (§5.9).
  bool maximizable = true;
  // Window `maximized:` (§5.9) the maximize it starts with, while tree.<id>.maximized holds
  // nothing: "true", or "phone" (only where the view is a phone's, Backend::view_is_phone); "":
  // not maximized. The user's restore writes the key, and that holds from then on.
  std::string start_maximized;
  // Window `resizable:` (default true): the user may resize it by an edge or a corner. A window
  // that fits its content (no `size:`) follows its content either way (§5.8, §5.9).
  bool resizable = true;
  // Window `modal:` (§5.32): while it is open, every other window and the menu bar take no input,
  // and it comes to the front.
  bool modal = false;
  // Window `drag_anywhere:` (§5.9, default false): the window moves when dragged from anywhere in
  // it, not only by its title bar. A drag over its body is then the window's, so its texts don't
  // select by a drag (§5.28).
  bool drag_anywhere = false;
  // Kind::MessageDialog, Kind::FileDialog (§5.32): what the dialog shows beside label and options.
  DialogSpec dialog;

  bool literal_text = false; // Text: `label` is a literal caption, not a path
  // Text: what Copy in its context menu puts on the clipboard (§5.28), when not what it shows. The
  // core sets it on the lines it builds itself (the Notifications window: each entry's message).
  std::string copy;

  // §G? Text COLOUR (severity styling). A Kind::Text (literal OR bound) may carry a fixed RGB
  // tint; the walker then emits the *_colored backend leaf instead of the plain one. Backends
  // that cannot colour text fall back to the uncoloured draw (Backend default impls), so this is
  // purely additive — a widget with has_text_color=false is byte-identical to before. Kept
  // deliberately general (any Text, not a demo-specific status widget) so every HUD can reuse it.
  bool has_text_color = false;
  float text_color[3] = {1.0f, 1.0f, 1.0f};
  // §5.26 a colour computed each frame, on a Text, a Radio, a Button or a menu item: `color_src` is
  // a state path (`color: { bind: key }`) or an expression (`color: "(...)"`) whose value is a
  // colour (color_value.h), or on a radio a list of them, one per option. It wins over
  // text_color. `option_colors`: a radio's list written in the document (`color: [c0, c1]`).
  std::string color_src;
  std::vector<ItemColor> option_colors;
  // §5.27 Kind::Button `icon:` (and §5.22 a Kind::TrayIcon's, round, the bar's height, in place of
  // its glyph; a video URL plays there as a decorative video): a picture drawn on the button in
  // place of its label: a URI (§5.11,
  // fetched as an image:'s is, with `auth:` in media_auth), a host-published image's name, or an
  // expression giving either. Empty, not loaded yet, failed, or on a backend that can't draw one:
  // the label. `icon_size` is its height in the document's px; 0, one line of text tall.
  std::string button_icon;
  float icon_size = 0.0f;
  // §5.27 Kind::Button `selected:`: "true", "false", or an expression; while it holds the button
  // is drawn pressed in, beside the raised buttons of its row (a choice of views, a bar's current
  // place). "false": a button of such a row that is never the chosen one. Empty: a plain button.
  std::string selected;
  // §5.11 Kind::Text `emoji:`: a state path holding a map of shortcode names to picture URIs. A
  // `:name:` in the text that the map names is drawn as that picture, one line tall, where the
  // backend can put a picture in a line. Empty: plain text.
  std::string emoji;
  // §5.20 Kind::Text `runs:`: rich text, a paragraph of styled runs and links (has_runs). `runs` is
  // a list written in the document, whose runs may carry an on_click: program; `runs_src` a state
  // path holding a list of runs, or an expression giving one: data, whose links take on_link:
  // (their on_click is never run). `on_link` (an event name or a program) runs when a link is
  // activated, with event.href / .text / .index (the run's) / .link (the link's). `text_max_lines`
  // > 0 (`max_lines:`) keeps that many lines, the last ending in an ellipsis; `wrap` (default
  // true) wraps it to the width it has.
  bool has_runs = false;
  std::vector<TextRunSpec> runs;
  std::string runs_src;
  std::string on_link;
  int text_max_lines = 0;

  // Kind::Image (§ raster viewer): the host-published image to show. `src` is a static image name;
  // a non-empty `bind` overrides it with the name held in that state key (so a combo can switch
  // which raster is shown). `img_size` is the display width in px (height follows the image's
  // aspect).
  std::string src;
  double img_size = 256.0;
  // A picture by URI (§5.11, media.h): `src` (or bind's value) is an http(s)://, file://, cvc:// or
  // state:// URI, loaded off the frame. `img_h` > 0 makes `size: [w, h]` a box the picture is
  // fitted to (`img_fit`, `img_shape`); `media_auth` names the host credential an http(s) fetch
  // sends
  // (`auth:`); `media_status` is a state path the widget writes loading|ready|failed to, and the
  // error to <path>.error (`status:`). `src` may also be a computed expression.
  double img_h = 0.0;
  // `size: "N%"` (or ["N%", h]): `img_fill` > 0 makes the width that percent of the width the
  // widget has on its line (Backend::available_width); `img_size` is then its width where the
  // backend can't tell (a terminal). `img_max_h` > 0 (`max_height:`) keeps a picture whose height
  // follows its shape no taller than that, narrower instead.
  double img_fill = 0.0;
  double img_max_h = 0.0;
  // `max_aspect:` (>= 1): a picture whose height follows its shape is drawn in a box at most this
  // many times as tall as it is wide or as wide as it is tall; one past it is fitted into that box
  // by `img_fit`. 0: its own shape, whatever it is.
  double img_max_aspect = 0.0;
  ImageFit img_fit = ImageFit::Contain;
  ImageShape img_shape = ImageShape::Rect;
  std::string media_auth;
  std::string media_status;

  // §5.12 a Window / Group's background picture (any() false: none).
  Background background;

  // ARIADNE_SPEC.md 10.2 `font:` (any() false: the surrounding font).
  WidgetFont font;

  // §5.13 Kind::Video / Kind::Audio: `src` (a URI, or a computed expression giving one) and
  // `media_auth` name the source; img_size / img_h / img_fit the picture's box; `bind` the state
  // prefix its player reports to and takes playing / seek / muted from; `poster` a picture (a URI)
  // shown until the first frame.
  std::string poster;
  bool autoplay = false;
  bool loop = false;
  bool muted = false;
  bool controls = true; // false: a decorative picture, no controls (autoplay/loop/muted default on)
  // `fullscreen: true` on an image: or a video:: a click on the picture (a video's Full screen
  // button) shows it alone, filling the window, until Esc.
  bool fullscreen_control = false;
  // `badge:` on an image: or a video: (§5.11): a text (or an expression giving one) drawn over the
  // picture, dimmed under it: a media grid's "+3" on its last tile.
  std::string badge;
  // §5.29 an image: by URL or file, or a video:, offers Save image... / Save video... in its
  // context menu; `save: false` leaves it out.
  bool save_menu = true;

  // Kind::Progress: the bar is the number at `bind` placed in [lo, hi] (clamped); `overlay` is a
  // state path (or a computed expression) whose text is drawn over the bar, else the percent.
  // Kind::Plot: `overlay` is the graph's caption the same way, and [lo, hi] its vertical range
  // (lo >= hi: fitted to the numbers).
  std::string overlay;
  double plot_height = 60.0; // Kind::Plot / Kind::Chart: pixels (a window backend's)

  // Kind::Chart: `bind` is a plot subtree (<bind>.s.<i>.{label,x,y,lo,hi,style} and
  // <bind>.m.<j>.{x,label,kind}, what host.set_plot writes) and `chart_series` the `series:` list,
  // drawn after the subtree's. `log_y` is "1" / "0", or a state path or computed expression read
  // each frame (a checkbox can switch it). `cursor` names the x of a play-head line and `pick` the
  // path a click writes the nearest x to (each a state path; the cursor may be an expression).
  // `x_time` is "" (plain numbers), "utc" or "local" (x is Unix seconds, shown as times), or a
  // state path or computed expression read each frame whose value says which.
  std::vector<ChartSeriesBind> chart_series;
  std::string log_y = "0";
  ChartLegend legend = ChartLegend::Top;
  std::string x_label;
  std::string x_time;
  std::string cursor;
  std::string pick;

  // Kind::Heatmap: `bind` is the subtree holding rows, cols, cells.<r>.<c>.{v,text,mark,tip} and
  // the optional row_labels / col_labels; `heatmap` the ramp and the layout. `pick` (shared with
  // Kind::Chart) is the key a click writes the cell to (<pick>.row, <pick>.col, then <pick> =
  // "row,col"), and the cell it names is outlined. Its `tooltip`, `on_click` and `on_hover` are the
  // heatmap's own: per cell, with the cell in their tokens (the tooltip) or `event` (the handlers).
  HeatmapOptions heatmap;
  // Kind::Canvas: `bind` is the subtree whose `shapes` children are its display list; `canvas` the
  // box, the units and the keys it keeps. `pick` (shared with Kind::Chart and Kind::Heatmap) is the
  // key a click writes the shape to (<pick>.x, .y, .index and .href, then <pick> = its name). Its
  // `tooltip`, pointer handlers and context menu are the canvas's own, with the point in canvas
  // units and the shape under it (ARIADNE_CANVAS.md 3.7).
  CanvasOptions canvas;
  // Kind::Settings: `settings_roots` are the subtrees it edits (`root:`, a state path or a list of
  // them); `settings_filter` the patterns a key's path under the root must match, one of them
  // (a substring, or a glob with * ? [..]; one starting with '-' excludes what it matches);
  // `settings_groups` orders, renames and opens branches; `settings_search` adds a search box
  // (its text kept at tree.<id>.search); `settings_readouts` false leaves out the read-only keys;
  // `settings_open` opens every group at first. `on` runs after each committed write and reset;
  // `commit_on_release` makes its sliders write once, at the release.
  std::vector<std::string> settings_roots;
  std::vector<std::string> settings_filter;
  std::vector<SettingsGroupSpec> settings_groups;
  bool settings_search = false;
  bool settings_readouts = true;
  bool settings_open = false;

  // Kind::TextView: its height in px (0: the rest of the window; rows of 16 px in a terminal);
  // `follow` keeps it at the bottom while lines arrive, if it is already there; `wrap` wraps long
  // lines; `on_top` (an event name or a program) runs when the view is scrolled to its top, once
  // each time it gets there (ask for older lines there).
  double view_height = 0.0;
  bool follow = true;
  bool wrap = true;
  std::string on_top;
  // Kind::MessageInput: `hint` is shown while it is empty; with `multiline` Shift+Enter adds a line
  // (else the message is one line); it grows to `max_lines` lines and then scrolls; `max_length`
  // caps it in bytes (0: no cap); `send` labels a button beside it that sends it ("" none).
  std::string hint;
  bool multiline = true;
  int max_lines = 4;
  int max_length = 0;
  std::string send;
  // `live: true`: the draft is written to `bind` as it changes, not only when focus leaves.
  // `on_change` (an event name or a program, implies live): runs each time it changes, with
  // `event.text` the draft, so a document can count it or complete a #tag in it (write the
  // completed draft to `bind`: the field takes it).
  bool live = false;
  std::string on_change;

  // §5.25 a mount's application name: the loaded document's meta.name ("" leaves it to the mount
  // id). Its menubar becomes one menu of the outer bar under this name. On a document's root, the
  // document's own meta.name, which the Runtime mirrors to ariadne.name.
  std::string app_name;
  // ... and the load: node's own `name:`, which the loader's scope works out each frame: a state
  // key, or an expression on the read lane, with `{i}` the instance under `repeat:`. Its value,
  // when not empty, names the application instead (one site's menu by the site's name).
  std::string app_name_bind;
  // ... and its `menu:` (ARIADNE_SHELL.md 4.9, SH19): how its application's menu shows in its
  // parent's, "submenu" (the default, ""), "inline" (its entries straight in the parent's menu) or
  // "none".
  std::string mount_menu;

  // §12 module mount (load:): when non-empty, this widget is a MOUNT POINT — a relative
  // state-path segment (e.g. "includes.stats") appended to the enclosing scope, so its whole
  // SUBTREE resolves binds and evaluates reactive/read-lane expressions against that deeper
  // sub-prefix (its own chroot), while the mount widget's own reactive fields stay in the
  // parent scope. Empty for ordinary widgets. This is how a loaded fragment is isolated
  // (roadmap §12.1: ui.docs.<doc>.includes.<as>).
  std::string scope;

  // §12 load: parent-scope "holes" (link:) — the Runtime plants a transparent link node inside
  // the mount's sub-prefix for each, so the otherwise-sandboxed module can reach exactly the
  // granted parent/shared scopes and nothing else (§7.8.3). Only set on a mount wrapper.
  std::vector<LinkHole> links;

  // §7.6 a mounted module's own `requires:`. They are checked against the host like the document's,
  // and they cover the calls of the programs in this mount's subtree. The document's own entries
  // cover them too. Only on a mount wrapper.
  std::vector<HostRequirement> requirements;

  // ARIADNE_SHELL.md 4.5 and 4.6, only on a mount wrapper (null elsewhere, and on a wrapper built
  // by hand, which then has the default grants): what the loading document grants it and it holds,
  // with the input and signal programs it holds the tokens for (grants.h), and its command line,
  // its args: block and argv (doc_args.h). Out of line, so every other widget stays its size.
  std::shared_ptr<const MountGrants> grants;
  std::shared_ptr<const MountCommandLine> command_line;
  // IO-4 (docs/roadmap/ARIADNE_STDIO.md 5.5), only on a mount wrapper: its `stdio:`
  // (mount_stdio.h), where the module's stdin, stdout and stderr go. Null: all three are its own.
  std::shared_ptr<const MountStdio> stdio;

  // §12 load: the mounted fragment's own init: script (a state_exec program), run ONCE at the
  // mount's sub-prefix when it first appears — after its holes are wired, so init may seed through
  // them. A seed, not a per-frame action: it does not re-run on a reconcile. Only on a mount
  // wrapper; empty otherwise.
  std::string init_script;

  // §12 load: the mounted fragment's directory, which a relative URI its programs load (data-load,
  // data-generate) resolves against, as its data: block's do. Only on a mount wrapper; empty
  // otherwise.
  std::string base_dir;

  // §12 load: the mounted fragment's own `state:` seeds (§5.3), written at the mount's sub-prefix
  // just before its init: runs, and like it once. Only on a mount wrapper; empty otherwise.
  StateSeeds state_seeds;

  // §12 load: the mounted fragment's own on_tick: body. The Runtime runs it as one resident per
  // mount, chrooted to the sub-prefix with the mount's functions, woken once per drain like the
  // document's: from the mount's first frame (after its init:) until a reconcile drops it. Only on
  // a mount wrapper; empty otherwise.
  std::string tick_script;

  // ARIADNE.md §9.8.3 (transfix/libcvc#1683): a mounts: entry's fragment's relay: block, which the
  // host's relay pool joins as the application opens (Runtime::set_mount_hook). Null otherwise.
  std::shared_ptr<const Value> relay;

  // transfix/libcvc#2030: a mounts: entry's fragment's saved: keys, relative to its scope, whose
  // leaves the host keeps across runs in the application's record (Runtime::KeptApp::saved). Out
  // of line, as `relay` is. Null for a load: module, and for a fragment that keeps none.
  std::shared_ptr<const std::vector<std::string>> saved;

  // docs/roadmap/ARIADNE_SHELL.md 4.3 (SH3): the mounted fragment's scene:, scenes:, data:,
  // assets: and keys:, and the load:'s view: and background: (mount_scene.h). The Runtime binds its
  // datasets at the sub-prefix as it opens, and a host with a scene realizes its scene there. Only
  // on a mount wrapper whose fragment has any of them; null otherwise.
  std::shared_ptr<const MountScene> mount_scene;

  // Kind::Mounts (docs/roadmap/ARIADNE_SHELL.md 4.2): `bind` is the state key whose children are
  // the mounts (<bind>.<as>.uri, .args.<name>, ...), and this the rest of the slot (MountsSpec,
  // below). Out of line, so every other widget stays the size it was. Null for every other kind.
  std::shared_ptr<const MountsSpec> mounts;

  // docs/roadmap/ARIADNE_SHELL.md 4.14, on the document's root only: its `main_window:` block (null
  // without one) and its `front:` key, which names the application in the main view.
  std::shared_ptr<const MainWindowSpec> main_window;
  std::string front;
  // docs/roadmap/ARIADNE_THEMES.md 4.1, on the document's root only: its `appearance:` block (null
  // without one), the look the Runtime resolves when its leaves change.
  std::shared_ptr<const AppearanceSpec> appearance;
  // ... on the document's root and on a mount wrapper: what its `contributes:` adds (its settings
  // pages, which an `app_settings:` widget shows while it runs; items for the menus and right-click
  // menus of the document that loads it, 4.7), and the settings its `shares:` names for the
  // documents it loads (4.8). Null when it adds or shares nothing.
  std::shared_ptr<const Contributions> contributes;
  std::shared_ptr<const Shares> shares;
  // Kind::Table: its columns and its row count (TableSpec, above), out of line as `mounts` is. Null
  // for every other kind.
  std::shared_ptr<const TableSpec> table;
  // Kind::Tree: its selection, label field, depth and handlers (TreeSpec, above). Null for every
  // other kind.
  std::shared_ptr<const TreeSpec> tree;

  // ARIADNE_SHELL.md 4.9 Kind::MenuItemAction's `icon:` as an icon set (MenuIcons, above), out of
  // line as `mounts` is. A picture `icon:` (a URI, a published name, an expression) is in
  // button_icon, as a button's. Null for every other widget.
  std::shared_ptr<const MenuIcons> menu_icons;

  // §6.6 functions: set on the document's root and on every mount wrapper, null elsewhere. The
  // programs started inside this subtree (on: actions, the mount's init:) run with these
  // functions defined, and no others: a mount gets an empty scope unless it grants some.
  std::shared_ptr<const FunctionScope> functions;

  // Kind::Custom: the registered type name, and the config bag (every widget key the
  // loader did not consume) a registered emit fn (register_widget_type) reads. Empty
  // for the built-in kinds.
  std::string custom_type;
  Value props;

  // §5.30 `context_menu:` the menu a right-click, a long press or the Menu key opens over this
  // window, group or viewport (on the document's root: over the main view). Its items are
  // Widget::context_items, as a menu's `items:` are; `context_menu_id` its `id:`, the name
  // `contributes: context_menus:` adds to (a menu without one takes items from no one).
  // `context_menu` says it has one, so an id with no items of its own yet still counts.
  bool context_menu = false;
  std::string context_menu_id;
};

struct Widget : WidgetNode {
  std::vector<Widget> children;
  std::vector<Widget> context_items; // §5.30 its context menu's items (WidgetNode::context_menu)

  Widget() = default;
  Widget(const Widget &other);
  Widget(Widget &&) noexcept = default;
  Widget &operator=(const Widget &other);
  Widget &operator=(Widget &&) noexcept = default;
  ~Widget();

private:
  struct node_only {};

public:
  // `other` without its subtrees: the copy constructor's step (node_only is its own).
  Widget(node_only, const Widget &other) : WidgetNode(other) {}
};

// A copy of `other`'s tree, a node at a time: each node's subtrees are copied
// from a list of the nodes still to do, not by a call per level. (Only a node
// whose children have subtrees of their own waits in that list.)
inline Widget::Widget(const Widget &other) : WidgetNode(other) {
  if (other.children.empty() && other.context_items.empty())
    return;
  std::vector<std::pair<Widget *, const Widget *>> todo;
  const auto lists_of = [&todo](Widget &to, const Widget &from) {
    for (auto lists : {std::pair{&to.children, &from.children},
                       std::pair{&to.context_items, &from.context_items}}) {
      lists.first->reserve(lists.second->size());
      for (const Widget &c : *lists.second)
        lists.first->emplace_back(node_only{}, c);
      // Taken once the list is whole: it is not grown again, so the pointers stay good.
      for (std::size_t i = 0; i < lists.second->size(); ++i)
        if (!(*lists.second)[i].children.empty() || !(*lists.second)[i].context_items.empty())
          todo.emplace_back(&(*lists.first)[i], &(*lists.second)[i]);
    }
  };
  lists_of(*this, other);
  while (!todo.empty()) {
    const auto [to, from] = todo.back();
    todo.pop_back();
    lists_of(*to, *from);
  }
}

inline Widget &Widget::operator=(const Widget &other) {
  if (this != &other) {
    Widget copy(other); // first: `other` may be in this tree
    *this = std::move(copy);
  }
  return *this;
}

// The tree's nodes moved out into a list and freed one at a time, each with its
// subtrees already empty, so no destructor call nests in another.
inline Widget::~Widget() {
  const auto leaves = [](const std::vector<Widget> &list) {
    for (const Widget &c : list)
      if (!c.children.empty() || !c.context_items.empty())
        return false;
    return true;
  };
  if (leaves(children) && leaves(context_items))
    return; // the lists free their nodes, each with nothing under it
  std::vector<Widget> todo;
  const auto take = [&todo](std::vector<Widget> &list) {
    for (Widget &c : list)
      todo.push_back(std::move(c));
    list.clear();
  };
  take(children);
  take(context_items);
  while (!todo.empty()) {
    Widget node = std::move(todo.back());
    todo.pop_back();
    take(node.children);
    take(node.context_items);
  }
}

// Kind::Mounts's slot (Widget::mounts). `allow` lists the URI prefixes that may be mounted, or
// `allow_bind` names a state key holding them (a list, or one per child); both empty: any.
// `catalog` / `catalog_bind` likewise list the catalog's documents, which run as the `local`
// principal. `base` is the directory of the document that holds the slot: its entries' relative
// URIs resolve against it. `background` (run | hold) or `background_bind` (a state key holding one)
// is whether its applications' worlds keep stepping while their scenes are drawn nowhere, where an
// entry's own `background` says nothing (ARIADNE_SHELL.md 4.4); both empty: run.
struct GrantSet; // grants.h
// ARIADNE_SHELL.md 4.12, 4.13 (SH14) a mounts: slot's `opening:`: how it opens a document from a
// file or the network (a `file:` or `remote:` principal). `bind` names the subtree the settings
// are read from each time one opens (the shell's shell.settings.opening); the literal fields are
// the defaults for the leaves it does not hold. A slot without `opening:` opens as SH1 to SH13
// built it: no sheet, no badge, nothing refused for being unsigned.
//   open             any (any file or link) | catalog (only the catalog's applications)
//   ask              1: the sheet comes before every such document, not only one that asks more
//   refuse_unsigned  1: an unsigned one is not opened
//   trusted.<i>      the publishers the user chose to always trust: {publisher, key, asks}
struct OpeningSpec {
  std::string bind;
  std::string open = "any";
  bool ask = false;
  bool refuse_unsigned = false;
};
// ARIADNE_SHELL_SH17.md 4.2 (SH17a) a mounts: slot's `processes:`: whether a top-level document
// from a file or the network runs in an OS process of its own (a sandbox process), and how many of
// those may run at once. `bind` names the subtree read each time one opens (the shell's
// shell.settings.processes); the literal fields are the defaults for the leaves it does not hold.
//   own   1: such a document opens only once its sandbox process has started and answered; 0: it
//         runs in the shell's process; `confined` (the default, SH17e-6, SH17-Q10): 1 where the
//         platform confines the processes the shell starts (sandbox_processes_confined()), else 0
//   refuse_unconfined  1: such a document that would run not isolated (SH17-Q9: its process is
//         not confined, or the shell starts none) is refused instead, saying why
//   max   the most sandbox processes at once (SH17-Q19: 16); past it, one is refused
struct ProcessesSpec {
  enum class Own { off, on, confined };
  std::string bind;
  Own own = Own::confined;
  bool refuse_unconfined = false;
  int max = 16;
};
struct MountsSpec {
  std::vector<std::string> allow;
  std::string allow_bind;
  std::vector<std::string> catalog;
  std::string catalog_bind;
  std::string base;
  std::string background;
  std::string background_bind;
  // ARIADNE_SHELL.md 4.5 its `grants:` with its `deny:` applied: the most any of its applications
  // may get, an entry's own `grants` picking from it. Null: the defaults.
  std::shared_ptr<const GrantSet> grants;
  // 4.12 (SH14) its `opening:`; null: none.
  std::shared_ptr<const OpeningSpec> opening;
  // ARIADNE_SHELL_SH17.md 4.2 (SH17a) its `processes:`; null: none (every document in this one).
  std::shared_ptr<const ProcessesSpec> processes;
  // IO-4 its `stdio:` (mount_stdio.h): every entry's, a name an entry gives itself excepted
  // (<entry>.stdio.<name>). Null: all three are an application's own.
  std::shared_ptr<const MountStdio> stdio;
};

// docs/roadmap/ARIADNE_SHELL.md 4.14 one page a document's `contributes: settings:` adds to the
// Settings window of the document that loads it: its title ("" takes the application's name), its
// section (applications, or main_window: shown only while it is in the main view), and its body:
// its own widgets (`children:`), or a settings: widget over subtrees of its own state (`root:`).
// Bound, and run, in the contributing document's scope.
struct SettingsPage {
  std::string title;
  std::string section = "applications";
  Widget body; // a group: the page's own widgets, or one settings: widget over its roots
};
// ARIADNE_SHELL.md 4.7 items a document's `contributes:` adds to a menu of the document that loads
// it (`menus:`, by the menu's title) or to a right-click menu (`context_menus:`, by its id). SH9's.
struct ContributedMenu {
  std::string name;
  std::vector<Widget> items;
};
// Everything a document's `contributes:` adds (4.7, 4.14).
struct Contributions {
  std::vector<SettingsPage> pages;
  std::vector<ContributedMenu> menus;
  std::vector<ContributedMenu> context_menus;
};
// ARIADNE_SHELL.md 4.8 a document's `shares: settings:`: each a name and the key, in the
// document's own scope, that a mount holding access.settings finds at host.settings.<name>.
struct Shares {
  std::vector<std::pair<std::string, std::string>> settings;
};

// §5.30 `w` with a right-click menu of `items` (named `id`, "" for none).
inline Widget with_context_menu(Widget w, std::vector<Widget> items, std::string id = {}) {
  w.context_menu = true;
  w.context_menu_id = std::move(id);
  w.context_items = std::move(items);
  return w;
}

// ---------------------------------------------------------------------------
// Builder helpers — ergonomic programmatic tree construction for the P0 slice
// and for tests, until the YAML loader lands. Each returns a Widget by value.
// ---------------------------------------------------------------------------

inline Widget menubar(std::vector<Widget> kids) {
  Widget w;
  w.kind = Kind::Menubar;
  w.children = std::move(kids);
  return w;
}

inline Widget menu(std::string name, std::vector<Widget> kids) {
  Widget w;
  w.kind = Kind::Menu;
  w.label = std::move(name);
  w.children = std::move(kids);
  return w;
}

inline Widget menu_toggle(std::string label, std::string bind, bool def = false) {
  Widget w;
  w.kind = Kind::MenuItemToggle;
  w.label = std::move(label);
  w.bind = std::move(bind);
  w.bdef = def;
  return w;
}

inline Widget menu_action(std::string label, std::string on) {
  Widget w;
  w.kind = Kind::MenuItemAction;
  w.label = std::move(label);
  w.on = std::move(on);
  return w;
}

// The built-in Windows menu (ARIADNE.md §5.9). In a menubar (or a menu), it is drawn there under
// `title` ("" = "Windows") instead of at the end of the bar. Anywhere else it only sets the menu
// up: `on` false turns it off for the whole document, and a `title` renames it.
// ARIADNE_SHELL.md 4.9 (SH19) `- app_menus` in a menu places the applications' menus there; the
// document's top-level `app_menus:` is the setting (`title` "" for bar, `on` false for none).
inline Widget app_menus(std::string title = std::string(), bool on = true) {
  Widget w;
  w.kind = Kind::AppMenus;
  w.label = std::move(title);
  w.bdef = on;
  return w;
}

inline Widget windows_menu(std::string title = std::string(), bool on = true) {
  Widget w;
  w.kind = Kind::WindowsMenu;
  w.label = std::move(title);
  w.bdef = on;
  return w;
}

// The tray's clock (§5.22): `- clock` in a menubar places it among the tray's icons; the document's
// top-level `clock: true|false` is the setting (on: whether it shows).
inline Widget tray_clock(bool on = true) {
  Widget w;
  w.kind = Kind::TrayIcon;
  w.tray_clock = true;
  w.bdef = on;
  return w;
}

// The tray's bell (§5.24): `- bell` in a menubar places it among the tray's icons; the document's
// top-level `notifications: true|false` is the setting (on: whether it shows).
inline Widget tray_bell(bool on = true) {
  Widget w;
  w.kind = Kind::TrayIcon;
  w.tray_bell = true;
  w.bdef = on;
  return w;
}

// An icon in the menubar's tray (its right end): `glyph` is what it shows (a named icon,
// cvc/ariadne/icons.h, or the text as written), `badge` a text or an expression giving one, drawn
// over its corner when not empty or "0", `on` what a click raises; with `items` a click opens them
// as a menu instead.
inline Widget tray_icon(std::string glyph, std::string badge = std::string(),
                        std::string on = std::string(), std::vector<Widget> items = {}) {
  Widget w;
  w.kind = Kind::TrayIcon;
  w.label = std::move(glyph);
  w.badge = std::move(badge);
  w.on = std::move(on);
  w.children = std::move(items);
  return w;
}

inline Widget window(std::string title, std::vector<Widget> kids) {
  Widget w;
  w.kind = Kind::Window;
  w.label = std::move(title);
  w.children = std::move(kids);
  return w;
}

inline Widget group(std::vector<Widget> kids) {
  Widget w;
  w.kind = Kind::Group;
  w.children = std::move(kids);
  return w;
}

inline Widget text(std::string caption) {
  Widget w;
  w.kind = Kind::Text;
  w.label = std::move(caption);
  w.literal_text = true;
  return w;
}

inline Widget text_bound(std::string label, std::string bind) {
  Widget w;
  w.kind = Kind::Text;
  w.label = std::move(label);
  w.bind = std::move(bind);
  return w;
}

// Tint ANY Text widget (literal or bound) a fixed RGB — the general severity-colour mutator, e.g.
// `with_text_color(text_bound("Min clearance", "stats.min_clearance"), 0.9f, 0.2f, 0.2f)`.
// Chainable; a no-op-safe pass-through for non-Text widgets (the walker only reads text_color on
// Kind::Text).
inline Widget with_text_color(Widget w, float r, float g, float b) {
  w.has_text_color = true;
  w.text_color[0] = r;
  w.text_color[1] = g;
  w.text_color[2] = b;
  return w;
}

inline Widget separator() {
  Widget w;
  w.kind = Kind::Separator;
  return w;
}

inline Widget plot(std::string label, std::string bind, double lo = 0.0, double hi = 0.0,
                   std::string overlay = "", double height = 60.0) {
  Widget w;
  w.kind = Kind::Plot;
  w.label = std::move(label);
  w.bind = std::move(bind);
  w.lo = lo;
  w.hi = hi;
  w.overlay = std::move(overlay);
  w.plot_height = height;
  return w;
}

// Read-only curves (Kind::Chart): the plot subtree at `bind` (host.set_plot's), and/or `series`
// entries, `height` pixels tall where the backend has pixels. Set log_y / legend / x_label /
// x_time / cursor / pick on the result.
inline Widget chart(std::string label, std::string bind, std::vector<ChartSeriesBind> series = {},
                    double height = 160.0) {
  Widget w;
  w.kind = Kind::Chart;
  w.label = std::move(label);
  w.bind = std::move(bind);
  w.chart_series = std::move(series);
  w.plot_height = height;
  return w;
}

// A heatmap grid (Kind::Heatmap) of the subtree at `bind`, coloured by `ramp`. Set the layout,
// labels, legend and mark colour on the result's `heatmap`, and `pick` / the handlers on it.
inline Widget heatmap(std::string label, std::string bind, std::vector<HeatmapStop> ramp = {}) {
  Widget w;
  w.kind = Kind::Heatmap;
  w.label = std::move(label);
  w.bind = std::move(bind);
  w.heatmap.ramp = std::move(ramp);
  return w;
}

// A canvas (Kind::Canvas) drawing the shapes under `bind`.shapes. Set the box, the view and the
// keys it keeps on the result's `canvas`, and `pick` / the handlers on it.
inline Widget canvas(std::string label, std::string bind) {
  Widget w;
  w.kind = Kind::Canvas;
  w.label = std::move(label);
  w.bind = std::move(bind);
  return w;
}

// A table (Kind::Table) named `id`: a header row of `columns` over `rows` rows (a count, a state
// key or an expression) of `cells`, one per column, `{i}` in them the row. Its sort is at `bind`
// ("" : tree.<id>.sort), `on` runs after the user changes it, and the columns' seams drag unless
// `resizable` is false. Set the layout's borders on the result.
inline Widget table(std::string id, std::vector<TableColumn> columns, std::string rows,
                    std::vector<Widget> cells, std::string bind = std::string(),
                    std::string on = std::string(), bool resizable = true) {
  Widget w;
  w.kind = Kind::Table;
  w.id = std::move(id);
  w.bind = std::move(bind);
  w.on = std::move(on);
  w.layout.kind = LayoutKind::Grid;
  for (const TableColumn &c : columns)
    w.layout.col_widths.push_back(c.width);
  w.layout.resizable = resizable;
  w.layout.header_row = true;
  auto spec = std::make_shared<TableSpec>();
  spec->columns = std::move(columns);
  spec->rows = std::move(rows);
  w.table = std::move(spec);
  w.children = std::move(cells);
  return w;
}

// A tree (Kind::Tree) named `id` over the children of the state key `bind`, selecting one node at a
// time into tree.<id>.selected. Set the rest on a copy of the result's TreeSpec.
inline Widget tree(std::string id, std::string bind, SelectMode select = SelectMode::Single) {
  Widget w;
  w.kind = Kind::Tree;
  w.id = std::move(id);
  w.bind = std::move(bind);
  auto spec = std::make_shared<TreeSpec>();
  spec->select.mode = select;
  w.tree = std::move(spec);
  return w;
}

// An editor for every key under the state subtree `root` (Kind::Settings), each drawn from its
// metadata (cvc/state/state_key_meta.h, cvc/core/param_table.h). Set the filter, groups, search
// and the rest on the result.
inline Widget settings(std::string label, std::string root) {
  Widget w;
  w.kind = Kind::Settings;
  w.label = std::move(label);
  w.settings_roots.push_back(std::move(root));
  return w;
}

inline Widget progress(std::string label, std::string bind, double lo = 0.0, double hi = 1.0,
                       std::string overlay = "") {
  Widget w;
  w.kind = Kind::Progress;
  w.label = std::move(label);
  w.bind = std::move(bind);
  w.lo = lo;
  w.hi = hi;
  w.overlay = std::move(overlay);
  return w;
}

// An activity indicator (Kind::Spinner): the host turns its glyph by the host's frame clock, not by
// any state, so it moves while the document's programs are parked (on a request, say). `label` is
// shown beside it; a non-empty `bind` (a state path, or a computed expression) gives the label
// instead. Show it while something is under way with visible_when.
inline Widget spinner(std::string label, std::string bind = "", bool ascii_glyphs = false) {
  Widget w;
  w.kind = Kind::Spinner;
  w.label = std::move(label);
  w.bind = std::move(bind);
  w.ascii_glyphs = ascii_glyphs;
  return w;
}

inline Widget checkbox(std::string label, std::string bind, bool def = false) {
  Widget w;
  w.kind = Kind::Checkbox;
  w.label = std::move(label);
  w.bind = std::move(bind);
  w.bdef = def;
  return w;
}

inline Widget slider_int(std::string label, std::string bind, int lo, int hi, int def = 0) {
  Widget w;
  w.kind = Kind::SliderInt;
  w.label = std::move(label);
  w.bind = std::move(bind);
  w.ilo = lo;
  w.ihi = hi;
  w.idef = def;
  return w;
}

inline Widget slider_float(std::string label, std::string bind, double lo, double hi,
                           double def = 0.0, std::string fmt = "%.3f") {
  Widget w;
  w.kind = Kind::SliderFloat;
  w.label = std::move(label);
  w.bind = std::move(bind);
  w.lo = lo;
  w.hi = hi;
  w.def = def;
  w.fmt = std::move(fmt);
  return w;
}

inline Widget combo(std::string label, std::string bind, std::vector<std::string> options,
                    std::string def = std::string()) {
  Widget w;
  w.kind = Kind::Combo;
  w.label = std::move(label);
  w.bind = std::move(bind);
  w.options = std::move(options);
  w.sdef = std::move(def);
  return w;
}

// A combo with every option shown as a radio button, stacked or (`row`) side by side. It stores
// what a combo stores (the option text, or with `values` the mapped value).
inline Widget radio(std::string label, std::string bind, std::vector<std::string> options,
                    std::string def = std::string(), bool row = false) {
  Widget w = combo(std::move(label), std::move(bind), std::move(options), std::move(def));
  w.kind = Kind::Radio;
  w.radio_row = row;
  return w;
}

// A single-line text field bound to a string state key (chat input, display name, room id). `on`
// (optional) is an event raised when the edit commits (Enter / focus-leave) — e.g. send-on-enter
// for a chat box. `def` seeds the key when it is unset.
inline Widget input_text(std::string label, std::string bind, std::string on = std::string(),
                         std::string def = std::string()) {
  Widget w;
  w.kind = Kind::InputText;
  w.label = std::move(label);
  w.bind = std::move(bind);
  w.on = std::move(on);
  w.sdef = std::move(def);
  return w;
}

// A read-only, scrollable multi-line text buffer: the text at `bind` (a state path or a computed
// expression), its lines split on newlines. `on_top` (optional) runs when the view is scrolled to
// its top, which is where a chat log asks for older messages.
inline Widget text_view(std::string label, std::string bind, std::string on_top = std::string()) {
  Widget w;
  w.kind = Kind::TextView;
  w.label = std::move(label);
  w.bind = std::move(bind);
  w.on_top = std::move(on_top);
  return w;
}

// A field to post a message (a chat's input). One line until Shift+Enter adds another; Enter sends
// it: `on` runs with `event.text` the message, and the draft at `bind` is cleared. The draft is
// kept at `bind` while the field loses focus.
inline Widget message_input(std::string label, std::string bind, std::string on = std::string()) {
  Widget w;
  w.kind = Kind::MessageInput;
  w.label = std::move(label);
  w.bind = std::move(bind);
  w.on = std::move(on);
  return w;
}

// A single-line numeric field bound to an int state key. Reuses the text primitive; the core parses
// the field to an int on commit (fail-safe: a non-numeric entry keeps the current value) and clamps
// to [lo, hi] when they differ (lo == hi = no clamp). `def` seeds the key when it is unset.
inline Widget input_int(std::string label, std::string bind, int lo = 0, int hi = 0, int def = 0,
                        std::string on = std::string()) {
  Widget w;
  w.kind = Kind::InputInt;
  w.label = std::move(label);
  w.bind = std::move(bind);
  w.ilo = lo;
  w.ihi = hi;
  w.idef = def;
  w.on = std::move(on);
  return w;
}

// A tab container: one tab per child, child i titled titles[i]; `bind` (optional) holds the
// selected tab's title.
inline Widget tabs(std::string bind, std::vector<std::string> titles, std::vector<Widget> kids) {
  Widget w;
  w.kind = Kind::Tabs;
  w.bind = std::move(bind);
  w.tab_titles = std::move(titles);
  w.children = std::move(kids);
  w.tab_titles.resize(w.children.size());
  return w;
}
// A tab bar alone over `options` (a switch), bound to `bind`.
inline Widget tab_bar(std::string label, std::string bind, std::vector<std::string> options) {
  Widget w;
  w.kind = Kind::Tabs;
  w.label = std::move(label);
  w.bind = std::move(bind);
  w.options = std::move(options);
  return w;
}
// A list over the state array at `bind` (count at bind, rows at bind.<i>), with Add / Remove.
inline Widget list(std::string label, std::string bind, bool add = false, bool remove = false) {
  Widget w;
  w.kind = Kind::List;
  w.label = std::move(label);
  w.bind = std::move(bind);
  w.list_add = add;
  w.list_remove = remove;
  return w;
}
inline Widget button(std::string label, std::string on) {
  Widget w;
  w.kind = Kind::Button;
  w.label = std::move(label);
  w.on = std::move(on);
  return w;
}

// An RGB colour picker bound to an "r,g,b" state key (each channel 0..1). `def` seeds the key when
// unset (e.g. "1,1,1"). §G7.
inline Widget color_widget(std::string label, std::string bind, std::string def = std::string()) {
  Widget w;
  w.kind = Kind::Color;
  w.label = std::move(label);
  w.bind = std::move(bind);
  w.sdef = std::move(def);
  return w;
}

// A host-published image viewer (a live raster). `src` = the image name; a non-empty `bind` names a
// state key whose value selects the image instead. `size` = display width in px.
inline Widget image_widget(std::string label, std::string src, double size = 256.0) {
  Widget w;
  w.kind = Kind::Image;
  w.label = std::move(label);
  w.src = std::move(src);
  w.img_size = size;
  return w;
}

// A transfer-function editor (§10) bound to a cvc::tf::model state key — the ColorTable2 port.
// Overlay layers are read from keys beside `bind` (bind.histogram, bind.contour_spectrum, ...);
// `props` carries the optional config (interactive_updates, height, layers, preset, ...; see
// docs/TRANSFER_FUNCTIONS.md).
inline Widget tf_editor(std::string label, std::string bind) {
  Widget w;
  w.kind = Kind::TfEditor;
  w.label = std::move(label);
  w.bind = std::move(bind);
  w.props.kind = Value::Kind::Map;
  return w;
}

// A custom widget (§ extensibility) — rendered by the emit fn registered for `type`
// via register_widget_type (or a labelled placeholder if none). Set `props` for extra
// config; `label`/`bind` are the common ones.
inline Widget custom(std::string type, std::string label = std::string(),
                     std::string bind = std::string()) {
  Widget w;
  w.kind = Kind::Custom;
  w.custom_type = std::move(type);
  w.label = std::move(label);
  w.bind = std::move(bind);
  return w;
}

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_WIDGET_H

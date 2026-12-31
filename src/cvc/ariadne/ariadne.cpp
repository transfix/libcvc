// Ariadne core walker + runtime (cvc::ariadne). Pure libcvc: NO ImGui/VTK.
//
// The walk drives a pluggable Backend (backend.h): the core owns the retained
// tree, the reconcile boundary, and ALL cvc::state binding; the backend only
// draws value-in / edit-out. For each bound widget the core reads (and seeds) the
// state value, hands it to a backend primitive, and writes back ONLY when the
// backend reports the edit committed — so a slider drag costs one state write on
// release, not one per frame (writes fan out to observers / replicated peers).

#include "canvas_emit.h"    // Kind::Canvas (the list read where written, the pointer events)
#include "chart_emit.h"     // Kind::Chart (series / marker parse caches, the pick edge)
#include "file_picker.h"    // §10.8 the Runtime's own "Open file" window
#include "heatmap_emit.h"   // Kind::Heatmap (the subtree read on a write, the cell events)
#include "settings_emit.h"  // Kind::Settings (the key walk, its write watch, the edits)
#include "table_emit.h"     // Kind::Table (the sort format, the header row)
#include "tf_editor_emit.h" // Kind::TfEditor (model / overlay / view state edges)
#include "tree_emit.h"      // Kind::Tree (the visible nodes, the open set, the selection)

#include <algorithm>
#include <array>
#include <atomic>
#include <boost/signals2/connection.hpp> // the read-lane cache's watch on the state tree
#include <cassert>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/bind.h>
#include <cvc/ariadne/data.h>     // ARIADNE_SHELL.md 4.3 a mount's datasets, bound as it opens
#include <cvc/ariadne/doc_args.h> // ARIADNE_SHELL.md 4.6 a mount's command line
#include <cvc/ariadne/doc_coverage.h> // ACV-5 the runtime layer of document coverage
#include <cvc/ariadne/files.h>    // §10.8 (file-pick): the files the app's programs hold
#include <cvc/ariadne/frame_rate.h> // ARIADNE_SHELL.md 4.14 the main view's frame rate
#include <cvc/ariadne/grants.h>   // ARIADNE_SHELL.md 4.5 what a mount asks for and holds
#include <cvc/ariadne/icons.h>    // §5.22 a tray icon's named glyphs
#include <cvc/ariadne/input.h>  // §4.6 InputEvent — Runtime::post_input feeds on_key/on_pointer
#include <cvc/ariadne/loader.h> // is_builtin_widget_type (has?)
#include <cvc/ariadne/media.h>  // §5.11 pictures by URI
#include <cvc/ariadne/media_player.h>  // §5.13 video: / audio: players
#include <cvc/ariadne/media_save.h>    // §5.29 saving a picture or a video
#include <cvc/ariadne/mount_scene.h>   // ARIADNE_SHELL.md 4.3 a mount's scene and datasets
#include <cvc/ariadne/net_host.h>      // net_host_status (the net capability tokens)
#include <cvc/ariadne/oidc_host.h>     // pump_oidc
#include <cvc/ariadne/principal.h>     // set_scope_principal: what a mount runs as (SH11)
#include <cvc/ariadne/proc_host.h>     // ARIADNE_STDIO.md 5.10 (IO-9a): proc-run
#include <cvc/ariadne/program_host.h>  // ARIADNE_SHELL_SH17.md 4.3: programs' contexts (SH17c)
#include <cvc/ariadne/requires.h>      // free_heads: the isolation rules' oidc check
#include <cvc/ariadne/rich_text.h>     // §5.20 parse_text_style
#include <cvc/ariadne/sandbox.h>       // SH12: a document from a file or the network, default deny
#include <cvc/ariadne/sandbox_calls.h> // SH17c: the call gate for its host verbs
#include <cvc/ariadne/sandbox_move.h>  // SH17f: a running application moved out
#include <cvc/ariadne/sandbox_players.h>   // SH17d-7b: ... its players' media decoded there
#include <cvc/ariadne/sandbox_process.h>   // SH17a: ... in a process of its own
#include <cvc/ariadne/sandbox_programs.h>  // SH17c: ... and its programs there
#include <cvc/ariadne/sandbox_rasters.h>   // SH17d-5: ... and its rasters painted there
#include <cvc/ariadne/sandbox_readers.h>   // SH17d: ... and its data decoded there
#include <cvc/ariadne/sandbox_replica.h>   // SH17b: ... its state across the pipe
#include <cvc/ariadne/stream/stream_registry.h> // SH17d-7c an application's process's scope
#include <cvc/ariadne/stream_intrinsics.h> // retarget_document_streams: a move takes its streams
#include <cvc/ariadne/uri.h>               // parse_uri: a mount's principal (ARIADNE_SHELL.md 4.12)
#include <cvc/core/app.h>
#include <cvc/core/exec_pool.h>    // an isolated document's pump; in_pump_all (host-thread calls)
#include <cvc/core/notify.h>       // §5.24 the feed the tray's bell shows
#include <cvc/core/server_clock.h> // §5.22 the relay's time, in the clock's tooltip
#include <cvc/core/spawn_set.h>    // a document's spawn set (S3-Q12)
#include <cvc/net/credentials.h>   // SH18b-2: the main window's source fetched with a credential
#include <cvc/net/net_policy.h>    // SH18b: an application's source on its principal's list
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>      // ictx.host: each lane's async host (S1.9)
#include <cvc/state/state_exec/async_scheduler.h> // §4.7 app-wide action scheduler (exec_scheduler)
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/evaluator.h> // evaluation_timeout / evaluation_interrupted
#include <cvc/state/state_exec/exceptions.h> // dsl_error (has?)
#include <cvc/state/state_exec/exec_group.h> // install_providers: a group installs by kind
#include <cvc/state/state_exec/heap.h>       // the init lane's own cycle registry
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/parser.h> // parse, parse_error
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/process_snapshot.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stackless_evaluator.h> // §4 read-lane predicate evaluator
#include <cvc/state/state_exec/value_cbor.h> // SH17c: a call's arguments and result, as CBOR
#include <deque>
#include <exception>
#include <functional>
#include <locale> // §11.4 geometry (de)serialize: pin std::locale::classic() so digit grouping
                  // in a global locale can't corrupt the comma-joined "x,y,w,h" round-trip
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread> // SH17c finish_signals waits a moment between drains
#include <unordered_map>
#include <unordered_set>
#include <utility> // exchange
#include <vector>

namespace cvc {
namespace ariadne {

namespace {

// read_or_seed<T> / write<T> / resolve_bind now live in cvc/ariadne/bind.h so the
// widget walk here and the scene binder (§9) share ONE definition and can't drift.
// They are used unqualified below (same cvc::ariadne namespace).

// Read a state value as a plain string with no seeding (read-only Text view). Follows a
// transparent-link hole to its target (§12), on every hop, so a bound Text in a mounted module
// shows the granted parent value (or a value under it), matching every other read path.
std::string read_string(cvc::app &ctx, const std::string &path) {
  try {
    cvc::state *n = read_node(ctx, path);
    return n ? n->value() : std::string();
  } catch (const std::exception &) {
    return "<unset>";
  }
}

// A slider's `range: key`: the bound key's "min" and "max" properties over `lo` / `hi`, each kept
// where the key has none (or one that is not a number). Follows a transparent link as reads do.
void key_range(cvc::app &ctx, const std::string &path, double &lo, double &hi) {
  try {
    cvc::state *n = read_node(ctx, path);
    if (!n)
      return;
    for (auto [prop, out] : {std::pair<const char *, double *>{"min", &lo}, {"max", &hi}}) {
      const std::string t = n->property(prop);
      char *end = nullptr;
      const double d = std::strtod(t.c_str(), &end);
      if (!t.empty() && end && *end == '\0' && std::isfinite(d))
        *out = d;
    }
  } catch (const std::exception &) {
  }
}

// Not inlined into its caller: emit_node recurses with the widget tree, and MSVC gives it one
// frame for every case's locals, so a case's work that has its own goes in a function of its own
// (a 40-deep tree's walk stays well inside a thread's stack).
#if defined(_MSC_VER)
#define CVC_ARI_NOINLINE __declspec(noinline)
#else
#define CVC_ARI_NOINLINE __attribute__((noinline))
#endif

// §4 read-lane: is this bind an s-EXPRESSION (a computed value) rather than a state path?
// State paths are dotted identifiers and never begin with '('; an s-expr always does. So the
// first non-space character decides — no ambiguity, and no new field/key needed.
bool is_expr(const std::string &bind) {
  for (char c : bind) {
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
      continue;
    return c == '(';
  }
  return false;
}

// A count written as text (a repeat: or a table's rows:, or a state value one names): a whole
// number, or a finite number cut to one, with blanks around it. False for anything else.
bool count_text(const std::string &text, int64_t &out) {
  std::istringstream in(text);
  in.imbue(std::locale::classic());
  double d = 0.0;
  if (!(in >> d) || !(in >> std::ws).eof() || !std::isfinite(d))
    return false;
  out = d >= 9.2e18 ? INT64_MAX : d <= -9.2e18 ? INT64_MIN : static_cast<int64_t>(d);
  return true;
}

// §G7 colour: parse an "r,g,b" state string into rgb[3] (comma- or space-separated). Returns false
// (leaving `out` at the caller's default) unless exactly three numbers parse.
bool parse_rgb3(const std::string &s, float out[3]) {
  std::string t = s;
  for (char &c : t)
    if (c == ',')
      c = ' ';
  std::istringstream is(t);
  float a = 0, b = 0, c = 0;
  if (is >> a >> b >> c) {
    out[0] = a;
    out[1] = b;
    out[2] = c;
    return true;
  }
  return false;
}
std::string format_rgb3(const float rgb[3]) {
  std::ostringstream os;
  os << rgb[0] << "," << rgb[1] << "," << rgb[2];
  return os.str();
}

// §11.4 runtime geometry persistence: (de)serialize a WindowGeom / track list to the comma-joined
// string the tree.<id>.geometry / tree.<id>.tracks state keys use (§11.2 spells geometry
// "x,y,w,h"). Rounded to whole pixels so a static window's write is byte-stable and cvc::state's
// equality guard suppresses per-frame observer churn (write<> no-ops when the string is unchanged).
std::string format_geom(const WindowGeom &g) {
  std::ostringstream os;
  os.imbue(std::locale::classic()); // no digit grouping: a "C"-locale-independent "x,y,w,h" (a
                                    // grouping global locale would emit "1,000" and break the join)
  os << std::lround(g.x) << "," << std::lround(g.y) << "," << std::lround(g.w) << ","
     << std::lround(g.h);
  return os.str();
}
// Parse "x,y,w,h" (comma- or space-separated). Returns false (leaving `out` untouched) unless four
// numbers parse; has_size stays false when w/h are non-positive (a collapsed/unsized sentinel), so
// a window with position-only persisted geometry seeds its position but not a zero size.
bool parse_geom(const std::string &s, WindowGeom &out) {
  std::string t = s;
  for (char &c : t)
    if (c == ',')
      c = ' ';
  std::istringstream is(t);
  is.imbue(std::locale::classic()); // match format_geom's locale-independent encoding
  float x = 0, y = 0, w = 0, h = 0;
  if (!(is >> x >> y >> w >> h))
    return false;
  out.x = x;
  out.y = y;
  out.w = w;
  out.h = h;
  out.has_pos = true;
  out.has_size = (w > 0.0f && h > 0.0f);
  return true;
}
std::string format_tracks(const std::vector<float> &tr) {
  std::ostringstream os;
  os.imbue(std::locale::classic()); // no digit grouping (see format_geom)
  for (std::size_t i = 0; i < tr.size(); ++i) {
    if (i)
      os << ",";
    os << std::lround(tr[i]);
  }
  return os.str();
}
std::vector<float> parse_tracks(const std::string &s) {
  std::vector<float> out;
  std::string t = s;
  for (char &c : t)
    if (c == ',')
      c = ' ';
  std::istringstream is(t);
  is.imbue(std::locale::classic()); // match format_tracks (see format_geom)
  float v = 0.0f;
  while (is >> v)
    out.push_back(v);
  return out;
}

// Replace every occurrence of `token` in `s` with `rep`, in place: a string without it is left
// as it is, not copied.
void replace_in(std::string &s, std::string_view token, const std::string &rep) {
  if (token.empty())
    return;
  for (std::size_t pos = s.find(token); pos != std::string::npos;
       pos = s.find(token, pos + rep.size()))
    s.replace(pos, token.size(), rep);
}

// The same, on a copy.
std::string replace_all(std::string s, std::string_view token, const std::string &rep) {
  replace_in(s, token, rep);
  return s;
}

// A repeat's loop-index token.
constexpr std::string_view kIndexToken = "{i}";

// ... and a repeat over a key's children (repeat: {children: key}): the child's name.
constexpr std::string_view kKeyToken = "{key}";

// One repeat instance: its place this frame (`{i}`) and its key (`{key}`), the child's name under
// repeat: {children: key}, its index again under a count.
struct InstanceTokens {
  std::string idx, key;
};

// A repeated mount's instance sub-prefix: the mount's scope with its tokens filled in (as: "{key}"
// mounts each child at includes.<name>), else with the instance's key appended
// (includes.<as>.<i>). A key is a child's name, one segment; what isn't a letter, a digit, `_` or
// `-` in it is `_` here, so a name can only ever make one segment of the scope.
std::string instance_scope(std::string scope, const InstanceTokens &t) {
  std::string seg = t.key;
  for (char &c : seg)
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-')
      c = '_';
  if (scope.find(kKeyToken) == std::string::npos && scope.find(kIndexToken) == std::string::npos)
    return scope + "." + seg;
  replace_in(scope, kKeyToken, seg);
  replace_in(scope, kIndexToken, t.idx);
  return scope;
}

// §3 repeat: substitute the loop-index token `{i}` with the 0-based index, and `{key}` with the
// instance's key, in place on an instance's own copy of its template, in every field an instance
// uses to address distinct state or to display (id/label/bind/on and the pointer
// handlers/predicates/tooltip/options). Goes through its children (substitute_index_in), without
// recursing. (Single-level: a nested `repeat` shares the same tokens and is not independently
// indexed — a follow-up.)
void substitute_index_one(Widget &out, const InstanceTokens &t) {
  const auto sub = [&t](std::string &s) {
    if (s.find('{') == std::string::npos)
      return;
    replace_in(s, kIndexToken, t.idx);
    replace_in(s, kKeyToken, t.key);
  };
  sub(out.id);
  sub(out.label);
  sub(out.bind);
  sub(out.on);
  sub(out.pick);           // a chart's, a heatmap's or a canvas's pick: key
  sub(out.canvas.pointer); // a canvas's pointer:, status: and view: (a row's own camera)
  sub(out.canvas.status);
  sub(out.canvas.view_src);
  // A chart's series, cursor, log axis, time axis and x window: a row's own curves
  // (series: [{bind: runs.{i}.y}]).
  for (ChartSeriesBind &s : out.chart_series) {
    sub(s.bind);
    sub(s.label);
  }
  sub(out.cursor);
  sub(out.log_y);
  sub(out.x_time);
  sub(out.x_span);
  sub(out.x_view);
  // §4.6 the pointer handlers, a text_view's on_top, and a message_input's hint and send label: a
  // row's handler acts on that row (on_click: (state-set "tree.cam_{i}.open" "1")).
  sub(out.on_click);
  sub(out.on_hover);
  sub(out.on_drag);
  sub(out.on_drag_start);
  sub(out.on_drag_end);
  sub(out.on_hover_end);
  sub(out.on_top);
  sub(out.hint);
  sub(out.send);
  sub(out.on_change);
  // A list's selection key and edit handlers, and a tab bar's titles.
  sub(out.list_current);
  sub(out.on_add);
  sub(out.on_remove);
  for (std::string &title : out.tab_titles)
    sub(title);
  // A settings editor's roots and filter (root: vehicles.{i}).
  for (std::string &r : out.settings_roots)
    sub(r);
  for (std::string &f : out.settings_filter)
    sub(f);
  sub(out.visible_when);
  sub(out.enabled_when);
  sub(out.disabled_when);
  sub(out.tooltip);
  sub(out.tooltip_spec.color_src); // §10.2 `tooltip:` as a map: a row's colours and picture
  sub(out.tooltip_spec.background_src);
  sub(out.tooltip_spec.border_src);
  sub(out.tooltip_spec.image_src);
  sub(out.tooltip_spec.image_bind);
  sub(out.tooltip_spec.image_status);
  sub(out.overlay); // a progress bar's or a plot's caption (overlay: runs.{i}.status)
  sub(out.badge);   // §5.11 a picture's "+3"
  sub(out.options_expr);
  sub(out.src); // §5.11: a picture per item (src: feed.{i}.png)
  sub(out.media_status);
  sub(out.background.src); // §5.12
  sub(out.background.bind);
  sub(out.background.status);
  sub(out.background.color_src); // §5.26
  sub(out.color_src);            // §5.26 a row's colour (palette.{i})
  sub(out.poster);               // §5.13
  sub(out.emoji);                // §5.11 a post's own shortcodes
  sub(out.button_icon);          // §5.27 a row's button: its picture, whether it's chosen
  sub(out.selected);
  // ARIADNE_SHELL.md 4.9 a row's menu item: its icon set (icon: { bind: shell.catalog.{i}.icons })
  if (out.menu_icons) {
    const auto has_tok = [](const std::string &s) {
      return s.find(kIndexToken) != std::string::npos || s.find(kKeyToken) != std::string::npos;
    };
    bool any = has_tok(out.menu_icons->bind);
    for (const AppIcon &a : out.menu_icons->list)
      any = any || has_tok(a.src);
    if (any) {
      auto m = std::make_shared<MenuIcons>(*out.menu_icons);
      sub(m->bind);
      for (AppIcon &a : m->list)
        sub(a.src);
      out.menu_icons = std::move(m);
    }
  }
  // §5.20 rich text: a row's runs (runs: feed.items.{i}.runs) and its handlers
  sub(out.runs_src);
  sub(out.on_link);
  for (TextRunSpec &r : out.runs) {
    sub(r.text);
    sub(r.href);
    sub(r.on_click);
    sub(r.tooltip);
  }
  // §12: a repeated MOUNT (Widget::scope set) gets a per-instance sub-prefix — its key appended,
  // or filled in where its as: has a token, so each instance's fragment binds to its OWN state
  // subtree (includes.<as>.<i>, includes.<key>), rather than all N instances sharing one, which
  // would violate repeat's per-instance-state contract.
  if (!out.scope.empty())
    out.scope = instance_scope(std::move(out.scope), t);
  sub(out.app_name);      // §5.25 a name from as: "{key}"
  sub(out.app_name_bind); // §5.25 and its name: (slots.{i}.name)
  // A table's row count and its headers (rows: runs.{i}.count). Its cells keep their {i}: the row.
  if (out.table) {
    const auto has_tok = [](const std::string &s) {
      return s.find(kIndexToken) != std::string::npos || s.find(kKeyToken) != std::string::npos;
    };
    // Its selection's key and handlers too; row_key: is a row's template, its {i} the row. The
    // keys its columns and cells are read from are its own (runs.{i}.columns).
    const RowSelect &s = out.table->select;
    bool any = has_tok(out.table->rows) || has_tok(s.selection) || has_tok(s.on_select) ||
               has_tok(s.on_activate) || has_tok(out.table->columns_bind) ||
               has_tok(out.table->cells_bind);
    for (const TableColumn &c : out.table->columns)
      any = any || has_tok(c.label);
    if (any) {
      auto tbl = std::make_shared<TableSpec>(*out.table);
      sub(tbl->rows);
      for (TableColumn &c : tbl->columns)
        sub(c.label);
      sub(tbl->columns_bind);
      sub(tbl->cells_bind);
      sub(tbl->select.selection);
      sub(tbl->select.on_select);
      sub(tbl->select.on_activate);
      out.table = std::move(tbl);
    }
  }
  // A tree's selection key, label field and handlers (rows.{i}.files).
  if (out.tree) {
    const auto has_tok = [](const std::string &s) {
      return s.find(kIndexToken) != std::string::npos || s.find(kKeyToken) != std::string::npos;
    };
    const TreeSpec &t0 = *out.tree;
    if (has_tok(t0.select.selection) || has_tok(t0.select.on_select) ||
        has_tok(t0.select.on_activate) || has_tok(t0.on_expand) || has_tok(t0.field) ||
        has_tok(t0.empty)) {
      auto tr = std::make_shared<TreeSpec>(t0);
      sub(tr->select.selection);
      sub(tr->select.on_select);
      sub(tr->select.on_activate);
      sub(tr->on_expand);
      sub(tr->field);
      sub(tr->empty);
      out.tree = std::move(tr);
    }
  }
  // §12: and its parent-scope holes are {i}-substituted too, so an instance can grant a
  // per-instance target (link: { slot: fleet.{i} }) — mirroring the bind/on substitution above.
  for (LinkHole &h : out.links) {
    sub(h.name);
    sub(h.target);
  }
}

// `out` and its subtree (its children and its context menu's items), each node on its own: no
// call per level, and only a node with a subtree of its own waits in `todo`.
void substitute_index_in(Widget &out, const InstanceTokens &idx) {
  std::vector<Widget *> todo;
  for (Widget *w = &out;;) {
    substitute_index_one(*w, idx);
    // A nested `repeat` template is left UNtouched so its own expansion owns its `{i}` (rather
    // than the outer index clobbering the inner template's bindings). Single-level still: the
    // inner cannot also reference the outer index — the loader warns on a nested repeat.
    // §5.30 a row's right-click menu acts on that row (on: (delete-row {i})).
    // A table's cells are its rows' template, left as they are: their {i} is the table's row.
    for (std::vector<Widget> *list : {&w->children, &w->context_items}) {
      if (list == &w->children && w->kind == Kind::Table)
        continue;
      for (Widget &c : *list) {
        if (!c.repeat.empty())
          continue;
        if (c.children.empty() && c.context_items.empty())
          substitute_index_one(c, idx);
        else
          todo.push_back(&c);
      }
    }
    if (todo.empty())
      break;
    w = todo.back();
    todo.pop_back();
  }
}

// One deep copy of the template, then the index substituted through it in place. (Copying each
// level and then its children again copied a subtree once per level above it, each frame, for
// every instance of a feed's repeat.)
Widget substitute_index(const Widget &w, const InstanceTokens &t) {
  Widget out = w;
  substitute_index_in(out, t);
  return out;
}

} // namespace

// --- custom widget type registry (§ extensibility) --------------------------
namespace {
// An app's custom widget types.
struct widget_table {
  static constexpr const char *app_slot = "cvc.ariadne.widget-types";
  std::mutex m;
  std::unordered_map<std::string, WidgetEmitFn> emitters;
  // Widget types a BACKEND renders natively (no compositional emit fn) — so the loader does not
  // warn they are unregistered.
  std::set<std::string> known;
};
WidgetEmitFn lookup_widget(cvc::app &app, const std::string &type) {
  widget_table &t = app.slot<widget_table>();
  std::lock_guard<std::mutex> lock(t.m);
  auto it = t.emitters.find(type);
  return it != t.emitters.end() ? it->second : WidgetEmitFn{};
}
} // namespace

void register_widget_type(cvc::app &app, const std::string &type, WidgetEmitFn emit) {
  if (!emit || type.empty())
    return;
  widget_table &t = app.slot<widget_table>();
  std::lock_guard<std::mutex> lock(t.m);
  t.emitters[type] = std::move(emit);
}

void register_known_widget_type(cvc::app &app, const std::string &type) {
  if (type.empty())
    return;
  widget_table &t = app.slot<widget_table>();
  std::lock_guard<std::mutex> lock(t.m);
  t.known.insert(type);
}

bool has_widget_type(cvc::app &app, const std::string &type) {
  widget_table &t = app.slot<widget_table>();
  std::lock_guard<std::mutex> lock(t.m);
  return t.emitters.find(type) != t.emitters.end() || t.known.find(type) != t.known.end();
}

namespace {
// Every custom widget type `app` has (has_widget_type's), for an out-of-process application's
// has? table (ARIADNE_SHELL_SH17.md 4.3).
std::vector<std::string> widget_type_names(cvc::app &app) {
  widget_table &t = app.slot<widget_table>();
  std::lock_guard<std::mutex> lock(t.m);
  std::vector<std::string> out(t.known.begin(), t.known.end());
  for (const auto &[name, fn] : t.emitters)
    out.push_back(name);
  return out;
}
} // namespace

// --- the init: block runner (state_exec) --------------------------------------

// Host-contributed program-lane intrinsics (nav verbs et al.), each app's own list (app.slot).
// ActionIntrinsicProvider is state_exec-typed via forward-decls. Each provider keeps its kind
// (STATE_EXEC_THREADED.md 4.9, S1-Q7), and install_providers puts it into a program's env by it:
// - In group 0 (the app scheduler), in a host-affinity group, in the init lane and in the name
//   probes, every provider runs as it is, into the env itself.
// - In an `any` group (an isolated document the pool's workers may pump), an `any` provider runs
//   as it is, and a `host_only` one does not run, so its names are NameErrors. A `host_proxied`
//   one runs into a scratch scope over the env (environment::extend), so it reads the env's
//   bindings as it would, and what it bound there is then moved into the env: each native through
//   exec_group::install(..., host_proxied), which wraps it to run on the pump_all caller's thread
//   (S1.8), and anything else (a constant) as it is.
// A provider's body runs where the env is built: on the host thread for an action, a resident and
// the init lane, but on the pumping thread for a spawned child, which is a worker in an `any`
// group. So a provider an `any` group runs (`any` or `host_proxied`) has a thread-safe body.
// A `host_proxied` provider binds synchronous natives: an async one, so wrapped, would run its
// kernel inline on the caller (its host has no running process there), uncharged. What a provider
// binds that is not a native goes into the env as it is, so it is made fresh for each env or is
// immutable (c-m7): two groups' programs must never share a mutable value.
namespace {
namespace se_reg = cvc::state_exec;
struct registered_provider {
  std::string key; // empty: appended, never replaced
  ActionIntrinsicProvider provider;
  se_reg::provider_affinity affinity = se_reg::provider_affinity::host_only;
};
struct action_intrinsics_table {
  static constexpr const char *app_slot = "cvc.ariadne.action_intrinsics";
  std::mutex m;
  std::vector<registered_provider> providers;
  // Bumped by every register / clear, so a Runtime's cached program names know when to rebuild.
  std::atomic<std::uint64_t> generation{0};
};
std::uint64_t action_intrinsics_generation(cvc::app &app) {
  return app.slot<action_intrinsics_table>().generation.load();
}
std::vector<registered_provider> action_intrinsics_snapshot(cvc::app &app) {
  action_intrinsics_table &t = app.slot<action_intrinsics_table>();
  std::lock_guard<std::mutex> lock(t.m);
  return t.providers;
}

// Run each of `providers` into `env` for a program whose context is `ictx`, by kind when `group`
// is an `any` group (above); null `group`: group 0, the init lane or a probe. A Runtime's own
// (Runtime::add_program_intrinsics) go the same way, after the app's.
void install_providers(const std::vector<registered_provider> &providers,
                       const se_reg::environment_ptr &env, se_reg::intrinsics_context &ictx,
                       se_reg::exec_group *group) {
  const bool by_kind = group && group->opts().affinity == se_reg::group_affinity::any;
  for (const registered_provider &p : providers) {
    if (!p.provider)
      continue;
    if (!by_kind || p.affinity == se_reg::provider_affinity::any) {
      p.provider(env, ictx);
      continue;
    }
    if (p.affinity == se_reg::provider_affinity::host_only)
      continue;
    const se_reg::environment_ptr scratch = se_reg::environment::extend(env);
    p.provider(scratch, ictx);
    for (auto &[name, value] : scratch->bindings) {
      if (auto *fn = std::get_if<se_reg::native_fn>(&value.v))
        group->install(env, name, std::move(*fn), se_reg::provider_affinity::host_proxied);
      else
        env->set(name, std::move(value));
    }
  }
}

// `app`'s providers (register_action_intrinsics), as above.
void install_providers(cvc::app &app, const se_reg::environment_ptr &env,
                       se_reg::intrinsics_context &ictx, se_reg::exec_group *group) {
  install_providers(action_intrinsics_snapshot(app), env, ictx, group);
}
// (has? "name") in a program or predicate env answers from Runtime::has (bind_has, program_host.h),
// so a document can ask what its host provides, e.g. hide a GL panel in a terminal.
} // namespace

void register_action_intrinsics(cvc::app &app, ActionIntrinsicProvider provider) {
  register_action_intrinsics(app, std::string(), std::move(provider),
                             cvc::state_exec::provider_affinity::host_only);
}
void register_action_intrinsics(cvc::app &app, const std::string &key,
                                ActionIntrinsicProvider provider) {
  register_action_intrinsics(app, key, std::move(provider),
                             cvc::state_exec::provider_affinity::host_only);
}
void register_action_intrinsics(cvc::app &app, ActionIntrinsicProvider provider,
                                cvc::state_exec::provider_affinity affinity) {
  register_action_intrinsics(app, std::string(), std::move(provider), affinity);
}
void register_action_intrinsics(cvc::app &app, const std::string &key,
                                ActionIntrinsicProvider provider,
                                cvc::state_exec::provider_affinity affinity) {
  if (!provider)
    return;
  action_intrinsics_table &t = app.slot<action_intrinsics_table>();
  std::lock_guard<std::mutex> lock(t.m);
  auto same = key.empty()
                  ? t.providers.end()
                  : std::find_if(t.providers.begin(), t.providers.end(),
                                 [&key](const registered_provider &p) { return p.key == key; });
  if (same != t.providers.end()) {
    same->provider = std::move(provider);
    same->affinity = affinity;
  } else {
    t.providers.push_back({key, std::move(provider), affinity});
  }
  ++t.generation;
}
void clear_action_intrinsics(cvc::app &app) {
  action_intrinsics_table &t = app.slot<action_intrinsics_table>();
  std::lock_guard<std::mutex> lock(t.m);
  t.providers.clear();
  ++t.generation;
}

namespace {
// The unsigned integer the tree setting `key` holds; `fallback` when it's missing or unparsable.
uint64_t limit_setting(cvc::state &root, const char *key, uint64_t fallback) {
  cvc::state *node = root.findDescendant(key);
  if (!node)
    return fallback;
  const std::string v = node->value();
  uint64_t n = 0;
  const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
  return !v.empty() && ec == std::errc() && end == v.data() + v.size() ? n : fallback;
}

// §7.4 an action's memory budget: the tree setting ariadne.limits.action_max_memory (bytes;
// 0 = no limit), read on every submission so a host can tune it live. It also bounds each
// native call's allocations in the action (state_exec's per-step allocation limit takes what
// is left of max_memory). A missing or unparsable value keeps the 4 MiB default.
uint64_t action_max_memory(cvc::state &root) {
  return limit_setting(root, "ariadne.limits.action_max_memory", uint64_t{4} << 20);
}

// §7.4 an action's step and time caps: the tree settings ariadne.limits.action_max_steps (default
// 5000) and ariadne.limits.action_max_time (seconds, default 0.1), read on every submission like
// the memory budget; 0 = no limit. The action's async calls are charged to both
// (docs/STATE_EXEC_EXCEPTIONS.md 3.8), so a host whose documents call long-running async verbs
// raises them. These, at the application's root, are the outermost document's caps, which the host
// sets, or that document's state: (§8.3); a mounted document's are its outer document's
// (Runtime::Impl::action_caps). A missing or unparsable value keeps the default.
uint64_t action_max_steps(cvc::state &root) {
  return limit_setting(root, "ariadne.limits.action_max_steps", 5000);
}

// An action's with-lock default timeout (docs/STATE_EXEC_LOCKS.md 5.5, 14.2 Q1): the tree setting
// ariadne.exec.lock_timeout (seconds, default 1.0), read on every submission like the limits. An
// action and the children it spawns that name no :timeout give up after it (TimeoutError), so a
// document never hangs on another's lock. 0 never waits. A missing or unparsable value keeps
// the default.
double action_lock_timeout(cvc::state &root) {
  constexpr double kDefault = 1.0;
  cvc::state *node = root.findDescendant("ariadne.exec.lock_timeout");
  if (!node)
    return kDefault;
  const std::string v = node->value();
  char *end = nullptr;
  const double seconds = v.empty() ? -1.0 : std::strtod(v.c_str(), &end);
  return end == v.c_str() + v.size() && std::isfinite(seconds) && seconds >= 0.0 ? seconds
                                                                                 : kDefault;
}

double action_max_time(cvc::state &root) {
  constexpr double kDefault = 0.1;
  cvc::state *node = root.findDescendant("ariadne.limits.action_max_time");
  if (!node)
    return kDefault;
  const std::string v = node->value();
  char *end = nullptr;
  const double seconds = v.empty() ? -1.0 : std::strtod(v.c_str(), &end);
  return end == v.c_str() + v.size() && std::isfinite(seconds) && seconds >= 0.0 ? seconds
                                                                                 : kDefault;
}

// §7.5 the caps an action runs under: its steps, its seconds and its bytes; 0 is no cap.
struct ActionCaps {
  uint64_t steps = 0;
  double time = 0.0;
  uint64_t memory = 0;
};

// The tighter of two caps, where 0 is none.
template <typename T> T tighter_cap(T a, T b) { return a == 0 ? b : b == 0 ? a : std::min(a, b); }

// The cap the tree setting `key` holds, as action_max_steps and action_max_memory read theirs: a
// decimal integer. nullopt when it is missing or unparsable.
std::optional<uint64_t> count_cap(cvc::state &root, const std::string &key) {
  cvc::state *node = root.findDescendant(key);
  if (!node)
    return std::nullopt;
  const std::string v = node->value();
  uint64_t n = 0;
  const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
  if (v.empty() || ec != std::errc() || end != v.data() + v.size())
    return std::nullopt;
  return n;
}

// ... and as action_max_time reads its: seconds, finite and not negative.
std::optional<double> seconds_cap(cvc::state &root, const std::string &key) {
  cvc::state *node = root.findDescendant(key);
  if (!node)
    return std::nullopt;
  const std::string v = node->value();
  char *end = nullptr;
  const double seconds = v.empty() ? -1.0 : std::strtod(v.c_str(), &end);
  if (end != v.c_str() + v.size() || !std::isfinite(seconds) || seconds < 0.0)
    return std::nullopt;
  return seconds;
}

// §13.8 a resident's per-step time cap: the tree setting ariadne.limits.resident_max_step_time
// (seconds; 0 = none), read as each resident starts. The cap keeps one runaway step from hanging
// the host's drain. It is a se::time_budget, so time the OS deschedules the thread for counts
// only for its first half; but single-threaded wasm has no thread CPU clock (thread_cpu_seconds
// is the steady clock there), so on a loaded machine a step that checks often is charged for its
// waits too, up to a sixteenth of the half per check, and the default there is higher (cypkg's
// browser test, single-threaded, load 10-33: 1 run of 9 lost a module tick at 0.05 s, none at 2).
double resident_max_step_time(cvc::state &root) {
#ifdef __EMSCRIPTEN__
  constexpr double kDefault = 1.0;
#else
  constexpr double kDefault = 0.05;
#endif
  cvc::state *node = root.findDescendant("ariadne.limits.resident_max_step_time");
  if (!node)
    return kDefault;
  const std::string v = node->value();
  char *end = nullptr;
  const double seconds = v.empty() ? -1.0 : std::strtod(v.c_str(), &end);
  return end == v.c_str() + v.size() && std::isfinite(seconds) && seconds >= 0.0 ? seconds
                                                                                 : kDefault;
}
} // namespace

namespace {
// Run `script` as a FULL-ENV state_exec program chrooted to `prefix`, bounded by (max_steps,
// max_seconds, max_bytes). Returns "" on a clean, normal finish, else a human diagnostic (no
// leading "ari:" — the caller frames it). Used by the load-time `init:` lane (run_init) and a
// mounted fragment's init: — a synchronous run-to-completion in ONE local scope (scheduler, proc,
// and intrinsics_context all live only for this call). The per-interaction ACTION lane does NOT
// come through here: a program `on:` is submitted as a persistent process via
// Runtime::Impl::submit_action, whose ActionContext keeps its intrinsics_context alive across
// frames (and installs ictx.document for the per-document resource scope — which this local,
// no-owner init: context deliberately leaves null). Same trust model as the action lane (see the
// ReactiveEngine note on the full-env lanes): the full intrinsics env with writes confined to the
// document prefix, resource-capped, and it never throws.
// A failed program's exception for a report (docs/STATE_EXEC_EXCEPTIONS.md 2.6): "Class: message",
// and where it was raised, the innermost line of its traceback.
std::string failure_report(const std::optional<cvc::state_exec::value_t> &exc,
                           const std::optional<std::string> &exit_error) {
  namespace se = cvc::state_exec;
  if (!exc)
    return exit_error.value_or("failed");
  std::string report = se::exception_summary(*exc);
  if (const se::value_t *tb = se::field(*exc, "traceback"))
    if (const auto *lines = std::get_if<se::list_ptr>(&tb->v);
        lines && *lines && !(*lines)->empty())
      if (const auto *where = std::get_if<std::string>(&(*lines)->back().v))
        report += " (at " + *where + ")";
  return report;
}

// " [program]": which program a warning is about, on one line and at most 80 characters.
std::string program_tag(const std::string &script) {
  std::string one;
  bool space = false;
  for (char c : script) {
    const bool ws = c == ' ' || c == '\n' || c == '\t' || c == '\r';
    if (ws && (space || one.empty()))
      continue;
    space = ws;
    one += ws ? ' ' : c;
  }
  while (!one.empty() && one.back() == ' ')
    one.pop_back();
  if (one.size() > 80)
    one = one.substr(0, 77) + "...";
  return one.empty() ? std::string() : " [" + one + "]";
}

std::string run_scoped_program(cvc::app &app, const std::string &prefix, const std::string &script,
                               uint64_t max_steps, double max_seconds, uint64_t max_bytes,
                               const std::function<bool(const std::string &)> &has = {},
                               const ActionIntrinsicProvider &own = {}) {
  namespace se = cvc::state_exec;
  try {
    // All of these must outlive execute()+run(): the intrinsics capture &ictx by pointer. A
    // synchronous run-to-completion in this one scope satisfies that.
    // The run's own cycle registry (S1.1, S1-Q3), which the scheduler binds: the script's cycles
    // are collected and freed when the run ends, after the scheduler and the env. Declared first,
    // so it goes last.
    se::cycle_registry_ptr registry = se::make_cycle_registry();
    se::scheduler sched;
    sched.set_cycle_registry(registry.get());
    // Its with-lock table is the app's (docs/STATE_EXEC_LOCKS.md 8.4), so a request meets the
    // residents' and actions' holds. This thread pumps it: not cross_thread. The home attaches
    // here and detaches with the scheduler, at the end of this scope.
    sched.set_lock_manager(app.lock_manager());
    // DSL coverage (ACV-2): what the script runs counts into the app's registry, merged as the
    // scheduler goes at the end of this scope.
    if (coverage_tables *cov = exec_coverage(app)) [[unlikely]]
      sched.set_coverage(&cov->dsl);
    // Init's own inline host (S1-Q2): a provider registers its async verbs on *ictx.host, so here
    // they run inline, charged to init's process. Declared after sched, so it goes first.
    se::async_host init_host(&sched);
    se::memory_tracker tracker;
    auto proc = se::make_process();
    proc->pid = 1;
    proc->status = se::process_status::ready;
    se::intrinsics_context ictx;
    cvc::state &root = cvc::state::instance(app);
    ictx.sched = &sched;
    ictx.host = &init_host;
    ictx.tracker = &tracker;
    ictx.proc = proc;
    ictx.pid = 1;
    // The init lane never waits for a lock (docs/STATE_EXEC_LOCKS.md 5.5): this thread steps the
    // residents too, so a holder could never release meanwhile. A busy request is as :timeout 0
    // (TimeoutError, or :else with :if-available).
    ictx.lock_wait_allowed = false;
    ictx.lock_default_timeout = 0.0;
    // A child the script spawns copies both (so it never waits either), the chroot and this
    // scheduler, and gets the intrinsics, the host's providers, the document's own and has?
    // (docs/STATE_EXEC_LOCKS.md 5.5). This scope's sched.run steps it, and its context goes with
    // the scheduler. No Impl here, so no document scope: the library's callback, not
    // Runtime::Impl::make_action_context.
    ictx.spawn_context = se::make_spawn_context(
        nullptr, [has, own, &app](const se::environment_ptr &e, se::intrinsics_context &c) {
          install_providers(app, e, c, nullptr);
          if (own)
            own(e, c);
          bind_has(e, has);
        });
    se::apply_chroot(ictx, root, prefix); // scope writes under the document/mount prefix
    auto env = se::builtins::make_default_environment();
    se::register_intrinsics(env, &ictx);
    // Let a host bind extra program-lane intrinsics (nav verbs, …) into this env — AFTER the
    // standard ones, so it can add or override. Snapshot the registry so a provider is free to
    // register/throw without holding the lock. Every kind as it is: init runs on this thread.
    install_providers(app, env, ictx, nullptr);
    if (own) // the document's own, after the app's (Runtime::add_program_intrinsics)
      own(env, ictx);
    bind_has(env, has);
    // Bound the run so a looping or blocking script (an accidental infinite loop, or a
    // (msg-recv ...) with no sender) can never hang: cap the process (check_limits kills a runner
    // at the cap) AND the run loop (breaks out even when the sole process is blocked, which
    // check_limits can't catch).
    se::execute_options opts;
    opts.name = "init"; // SDK-9: (ps) names it
    opts.env = env;
    opts.max_steps = max_steps;
    opts.max_time = max_seconds;
    opts.max_memory = max_bytes;
    const int pid = sched.execute(script, opts); // throws se::parse_error on a syntax error
    sched.run(max_steps, max_seconds);           // bounded run to completion
    if (auto info = sched.get_process_info(pid)) {
      // Success is ONLY a normal finish. Any other terminal/non-terminal state — killed
      // (runtime error / resource limit) or still ready/running/waiting after the cap
      // (it blocked or looped past the budget) — is a reported failure, not silent.
      if (info->status == se::process_status::failed)
        return "failed: " +
               failure_report(sched.get_exit_exception(pid), sched.get_exit_error(pid));
      if (info->status != se::process_status::terminated)
        return "did not complete normally (a resource limit, or it blocked/looped past the "
               "budget)";
    }
    return std::string();
  } catch (const std::exception &e) {
    return std::string("failed: ") + e.what();
  }
}
} // namespace

namespace {
// ACV-5 how an init: script ended (run_scoped_program's report: empty when it finished), counted
// against its own text (without its scope's functions).
CVC_ARI_NOINLINE void cov_init_ended(doc_coverage &t, const std::string &script,
                                     const std::string &e) {
  t.program_started(script);
  t.program_ended(script, e.empty()                                         ? program_end::ok
                          : e.find("did not complete") != std::string::npos ? program_end::killed
                                                                            : program_end::raised);
}
} // namespace

bool run_init(cvc::app &app, const std::string &prefix, const std::string &script,
              std::vector<std::string> *errors, const std::function<bool(const std::string &)> &has,
              const ActionIntrinsicProvider &own, std::uint64_t max_bytes,
              const std::string &cov_text) {
  const auto err = [&](const std::string &m) {
    if (errors)
      errors->push_back(m);
  };
  if (script.empty())
    return true; // nothing to run
  // A load-time seed/compute is generous — well above the per-tick action budget (§7.4).
  static constexpr uint64_t kInitMaxSteps = 10'000'000;
  static constexpr double kInitMaxSeconds = 5.0;
  const std::string e =
      run_scoped_program(app, prefix, script, kInitMaxSteps, kInitMaxSeconds, max_bytes, has, own);
  if (coverage_tables *cov = exec_coverage(app)) [[unlikely]]
    cov_init_ended(cov->doc, cov_text.empty() ? script : cov_text, e);
  if (!e.empty()) {
    err("ari: init: script " + e);
    return false;
  }
  return true;
}

void seed_state(cvc::app &app, const std::string &prefix, const StateSeeds &seeds, bool nested) {
  // ARIADNE_SHELL.md 4.12 a sandboxed document seeds nothing at the app root. Its loader leaves
  // such a seed out, named; this holds wherever the seeds came from. -1: not asked yet.
  int sandboxed = -1;
  // A write through a link hole reaches its target.
  for (const auto &[path, value] : seeds) {
    // §7.5 a nested document's action caps are its outer document's to give: its
    // /ariadne.limits.action_max_* is its own ariadne.limits.action_max_*, in its scope, which its
    // mounts: entry's limits.own_max lets count (Runtime::Impl::action_caps). A sandboxed
    // document's loader already made it that relative key.
    if (nested &&
        (path == "/ariadne.limits.action_max_steps" || path == "/ariadne.limits.action_max_time" ||
         path == "/ariadne.limits.action_max_memory")) {
      write<std::string>(app, resolve_bind(prefix, path.substr(1)), value);
      continue;
    }
    if (!path.empty() && path[0] == '/') {
      if (sandboxed < 0)
        sandboxed = !prefix.empty() && !scope_principal(app, prefix).local() ? 1 : 0;
      if (sandboxed)
        continue;
    }
    write<std::string>(app, resolve_bind(prefix, path), value);
  }
}

// The read lane's builtins (read_lane_builtins, ariadne.h): what a reactive slot's predicate may
// call, and where a LaneProcess's `allow` starts.
namespace {
constexpr const char *kReadLaneBuiltins[] = {
    // arithmetic / comparison / coercion / type predicates / logic
    "+", "-", "*", "/", "%", "<", ">", "<=", ">=", "=", "!=", "int", "float", "str", "is-int",
    "is-float", "is-string", "is-null", "is-list", "type-of", "not", "and", "or", "==", "&&", "||",
    // bits on ints: pure scalars, under their names and C's
    "bit-and", "bit-or", "bit-xor", "bit-not", "shift-left", "shift-right", "&", "|", "^", "~",
    "<<", ">>",
    // bounded compound construction (by-reference; not the doubling materializers) + access
    "list", "cons", "car", "cdr", "nth", "length", "dict", "get-attr", "at",
    // side-effect-free state readers (state-data-get deep-copies; no aliasing, no callables;
    // state-json writes its document as sliced data steps, under the allocation limit)
    "state-get", "state-exists", "state-children", "state-data-get", "state-json",
    "state-root-path", "state-has-expiry", "state-is-expired",
    // (ref seg ...) and @path's typed read (assign_forms.h): a state-get that decodes the type
    "state-ref",
    // SDK-8: one level of names, and a node's record (the state inspector's reads)
    "state-child-names", "state-info",
    // JSON text to values and back: pure, sliced data steps under the allocation limit
    "json-parse", "json-encode",
    // the wall clock (a post's "2h ago"): one read, nothing written
    "time-now",
    // the stdlib: the pure, bounded functions (a scalar, or a result no bigger than its
    // argument), and the materializers, which do their work as sliced data steps (each
    // eval slices, see data_step_nodes_) under the per-call allocation limit. A function
    // collections.map/filter/reduce call runs as this evaluator's own frames, so the
    // special-form gate and the caps cover it too. math.random stays out because a
    // predicate must be deterministic.
    "string.length", "string.byte-length", "string.char-at", "string.substring", "string.upper",
    "string.lower", "string.trim", "string.starts-with", "string.ends-with", "string.contains",
    "string.split", "string.join", "string.replace", "string.encode", "bytes.length",
    "bytes.byte-at", "bytes.slice", "bytes.concat", "bytes.decode", "bytes.from-list",
    "bytes.to-list", "math.sqrt", "math.abs", "math.floor", "math.ceil", "math.round", "math.pow",
    "math.log", "math.sin", "math.cos", "math.tan", "math.min", "math.max", "math.clamp", "math.pi",
    "math.e", "collections.map", "collections.filter", "collections.reduce", "collections.zip",
    "collections.flatten", "collections.sort", "collections.sort-by", "collections.reverse",
    "collections.range", "collections.unique", "collections.dict-keys", "collections.dict-values",
    "collections.dict-merge"};
} // namespace

std::span<const char *const> read_lane_builtins() { return kReadLaneBuiltins; }

// --- §4 read-lane: the per-frame reactive predicate evaluator ----------------
namespace {
namespace se = cvc::state_exec;

// Evaluates a widget's read-lane expressions (visible_when, …) each frame on ONE
// long-lived stackless evaluator over a DEFAULT-DENY, SCALAR-ONLY environment. Only scalar
// arithmetic/comparison/coercion/logic and the side-effect-free scalar/bool state readers
// are bound; every writer, scheduler op, watch, and I/O is excluded — as is anything that
// could do unbounded work in one native step (see the ctor for why: the caps are checked
// only BETWEEN steps, so compound builders/walkers and `apply` are barred, not just the
// obvious looping builtins). A predicate that reaches off the allowlist hits an unbound
// symbol and fails fail-safe. Special forms (if/begin/while/for/let/lambda/…) and the
// true/false/nil literals are parser/evaluator-intrinsic, so an empty base still runs them.
//
// Each distinct expression is parsed ONCE and cached. Every eval is bounded three ways:
// a per-eval step cap, a per-eval time cap, and a per-FRAME aggregate time budget (so many
// reactive widgets cannot together stall a frame). The time caps are se::time_budgets, which
// time the thread spends not running cannot use up: a predicate that does next to no work
// never fails, however loaded the machine. It never throws out.
//
// state-get keys are prefix-relative (the context is chroot'd to the document prefix),
// so `(state-get "demo.n")` reads the SAME key a widget `bind: demo.n` resolves to.
//
// §2.1 results are cached: an expression that ran is kept with the state paths it read and the
// (has? …) answers it got, and it is reused, not run, until a write lands on one of those paths (or
// on an ancestor or a descendant of one), or one of those names answers otherwise. An expression
// that read the clock, an expiry, or a node through a link is never kept. The writes are seen
// through the tree root's childChanged, on whatever thread made them.
// §5.20 the most runs a rich text takes (from an expression or a state path); extras are dropped.
constexpr std::size_t kMaxRuns = 4096;

class ReactiveEngine {
public:
  // `has` answers (has? "name") in predicates (Runtime::has); empty leaves it unbound.
  ReactiveEngine(cvc::app &app, const std::string &prefix,
                 const std::function<bool(const std::string &)> &has = {}) {
    // The intrinsics capture &ctx_ by pointer; sched_/tracker_/proc_ back it and share
    // this object's lifetime. No scheduler op is ever exposed, so the scheduler stays
    // idle — it exists only to give the readers a well-formed context (mirrors run_init).
    proc_ = se::make_process();
    proc_->pid = 1;
    proc_->status = se::process_status::ready;
    cvc::state &root = cvc::state::instance(app);
    tree_ = &root;
    ctx_.sched = &sched_;
    ctx_.tracker = &tracker_;
    ctx_.proc = proc_;
    ctx_.pid = 1;
    se::apply_chroot(ctx_, root, prefix);
    root_path_ = prefix;

    // DEFAULT-DENY on two axes — builtins (via the env) AND special forms (via the evaluator
    // gate) — but now leaning on the hardened MECHANISMS rather than a bare scalar allowlist:
    //   * values_equal / to_string are memoized + bounded, so `=`/`!=`/`str` over a shared or
    //     cyclic structure cost its PHYSICAL size, never an exponential unfolding;
    //   * run() arms a per-thread deadline that nested evaluators inherit, so a loop that
    //     lives inside one native step (a method body, a generator drive) aborts at the budget.
    // With those in place a predicate can safely use compound values and structural equality.
    // What stays OUT: the SIZE-DOUBLING materializers (str-concat, append, slice, set-*), the
    // internal-loop / IO / capability builtins (generator/next/range/collect, print, apply,
    // send, every writer/scheduler/watch). And via the special-form gate below, the code-gen
    // and object-graph forms (defmacro/eval/root/defclass/super) — usable in the full-env
    // init:/action lanes, just not in a per-frame predicate.
    env_ = std::make_shared<se::environment>();
    se::environment_ptr full = se::builtins::make_default_environment();
    se::register_intrinsics(full, &ctx_);
    for (const char *name : read_lane_builtins())
      if (const se::value_t *v = full->lookup(name))
        env_->set(name, *v);
    // pure and bounded: a capability / name lookup, answered once a frame per name, and noted
    if (has) {
      has_ = has;
      bind_has(env_, [this](const std::string &name) { return has_answer(name); });
    }
    watch_reads();
    scope_ = &cache_[root_path_];
    watch_ =
        root.childChanged.connect([log = writes_](const std::string &path) { log->note(path); });
    ev_ = std::make_unique<se::stackless_evaluator>(env_);
    // Special-form gate: allow control flow, binding, functions, literals and loops (all
    // step-capped or bounded); DENY the code-generation / object-graph forms. `<-` is set or a
    // call the lane's builtins govern (a write finds no state-put here), and so are ++x, --x, x++
    // and x-- (no state-incr or incr-at here); ref reads through state-ref; `<<-` stays out, since
    // it writes a scope that encloses the predicate's own.
    ev_->restrict_special_forms(std::make_shared<const std::set<std::string>>(
        std::set<std::string>{"if",  "begin",  "and",   "or",  "&&",     "||",    "let",   "while",
                              "for", "lambda", "defun", "set", "return", "quote", "yield", "break",
                              "<-",  "ref",    "++",    "--",  "post++", "post--"}));
    resolve_data_settings();
    // DSL coverage (ACV-2): the predicates it parses register with the app's registry, and its
    // evaluator counts into a shard of its own, which this thread alone writes and which merges as
    // the engine goes (the Runtime, its owner, goes before the app).
    if (coverage_tables *t = exec_coverage(app)) [[unlikely]] {
      cov_registry_ = &t->dsl;
      cov_shard_ = std::make_unique<se::coverage_shard>();
      cov_shard_->follow(&t->dsl.context_source()); // the document test running (ACV-8)
      ev_->context().coverage = cov_shard_.get();
    }
  }
  ~ReactiveEngine() {
    if (cov_shard_) [[unlikely]]
      cov_registry_->merge(*cov_shard_);
  }
  ReactiveEngine(const ReactiveEngine &) = delete;
  ReactiveEngine &operator=(const ReactiveEngine &) = delete;

  // Reset the per-FRAME aggregate budget — call once at the top of each render frame,
  // before the walk. Once the frame's cumulative predicate-eval time is spent, the
  // remaining predicates this frame skip evaluation, and the Runtime keeps their last value,
  // so N reactive widgets cannot together stall the frame. A cached result is not run, so it
  // costs the budget nothing.
  void begin_frame(double budget_seconds = kFrameBudgetSeconds) {
    frame_ = se::time_budget(budget_seconds);
    resolve_data_settings();
    has_frame_.clear();
    if (++frame_no_ % kSweepFrames == 0)
      sweep();
  }

  // How many expressions ran (a result reused from the cache is not one), since it was made.
  std::uint64_t evaluations() const { return evaluated_; }

  // The write generation of the newest write at or under the absolute `path`, or at one of its
  // ancestors (the generation every result is stale from, when the write log overflowed): it
  // moves when, and only when, something there may have changed since. A Kind::Heatmap reads its
  // subtree again only then.
  std::uint64_t written(const std::string &path) {
    sync_writes();
    std::uint64_t g = all_gen_;
    const auto take = [&](const std::unordered_map<std::string, std::uint64_t> &m,
                          const std::string &key) {
      const auto it = m.find(key);
      if (it != m.end())
        g = std::max(g, it->second);
    };
    take(sub_gen_, path);
    for (std::size_t i = path.rfind('.'); i != std::string::npos && i > 0;
         i = path.rfind('.', i - 1))
      take(node_gen_, path.substr(0, i));
    return g;
  }

  // §12: re-chroot the read-lane to `path` so a mounted fragment's predicates read state
  // relative to its own sub-prefix, exactly as its widget binds resolve there. The evaluator,
  // env, and compile cache are unchanged — only ctx_.root moves (apply_chroot repoints it,
  // creating the subtree if absent). A no-op when the scope is unchanged (the common case).
  void set_root_path(cvc::app &app, const std::string &path) {
    if (path == root_path_)
      return;
    se::apply_chroot(ctx_, cvc::state::instance(app), path);
    root_path_ = path;
    scope_ = &cache_[root_path_]; // unordered_map: the element stays where it is
  }

  // §5.30 bind `event` to `ev` (a right-click menu's, while its items are drawn), or back to nil
  // (nullptr). `ev` must outlive the binding. While one is bound no result is reused or kept.
  void set_event(const se::value_t *ev) {
    if (ev == event_)
      return;
    event_ = ev;
    env_->set("event", ev ? *ev : se::value_t());
  }

  // A read function (Runtime::register_read_function), bound beside the allowlist, with this
  // engine's environment for the readers it calls. A result kept from before may have come from
  // the function it replaces, so the kept results go (each scope's map stays where it is).
  void bind_read_function(const std::string &name, const Runtime::ReadFunction &fn) {
    se::environment *env = env_.get();
    env_->set(name,
              se::value_t(se::native_fn([fn, env](se::call_args args) { return fn(args, *env); })));
    for (auto &[scope, kept] : cache_)
      kept.clear();
  }

  struct Outcome {
    bool value;           // predicate result, or the caller's `dflt` on any failure
    std::string error;    // empty on success; a diagnostic otherwise
    bool skipped = false; // not evaluated: the frame's budget was spent (not a broken predicate)
  };
  struct StringOutcome {
    std::string value;    // display string, or the caller's `dflt` on any failure
    std::string error;    // empty on success; a diagnostic otherwise
    bool skipped = false; // not evaluated: the frame's budget was spent
  };

  // Evaluate `src` as a boolean predicate (visible_when / enabled_when / …). Fail-safe: a
  // parse error, a runtime error, or a step/time-cap overrun returns {dflt, <why>}.
  Outcome eval_bool(const std::string &src, bool dflt) {
    const RawOutcome o = eval_raw(src);
    if (!o.error.empty())
      return {dflt, o.error, o.skipped};
    return {o.value.is_truthy(), std::string()};
  }

  // Evaluate `src` and coerce the result to a display string (computed text / fmt / …).
  // Same bounding + fail-safe as eval_bool; on any failure returns {dflt, <why>}.
  StringOutcome eval_string(const std::string &src, const std::string &dflt) {
    const RawOutcome o = eval_raw(src);
    if (!o.error.empty())
      return {dflt, o.error, o.skipped};
    return {display_string(o.value), std::string()};
  }

  struct StringListOutcome {
    std::vector<std::string> value; // empty on failure or a non-list/nil result
    std::string error;              // empty on success
    bool skipped = false;           // not evaluated: the frame's budget was spent
  };

  // Evaluate `src` and coerce a LIST result to display strings (computed combo options). A
  // non-list, non-nil result becomes a single-element list; nil / failure yields empty. The
  // list length is capped (a combo with thousands of options is pathological) — extras are
  // dropped. Same bounding + fail-safe as the others.
  StringListOutcome eval_string_list(const std::string &src) {
    const RawOutcome o = eval_raw(src);
    if (!o.error.empty())
      return {{}, o.error, o.skipped};
    std::vector<std::string> out;
    if (auto *l = std::get_if<se::list_ptr>(&o.value.v)) {
      if (*l)
        for (const auto &e : **l) {
          if (out.size() >= kMaxOptions)
            break;
          out.push_back(display_string(e));
        }
    } else if (!o.value.is_nil()) {
      out.push_back(display_string(o.value));
    }
    return {std::move(out), std::string()};
  }

  struct RunsOutcome {
    std::vector<TextRunSpec> value; // empty on failure or nil
    std::string error;              // empty on success
    bool skipped = false;           // not evaluated: the frame's budget was spent
  };

  // Evaluate `src` to a rich text's runs (§5.20): a list of strings (plain runs) and dicts of
  // text / style / href / tooltip; a lone string or dict is one run. A dict's on_click is not
  // taken: runs a program computes are data, and data never runs. Capped at kMaxRuns.
  RunsOutcome eval_runs(const std::string &src) {
    const RawOutcome o = eval_raw(src);
    if (!o.error.empty())
      return {{}, o.error, o.skipped};
    RunsOutcome out;
    const auto field = [](const se::dict_ptr &d, const char *key) {
      for (const auto &[k, v] : *d)
        if (k == key)
          return display_string(v);
      return std::string();
    };
    const auto add = [&](const se::value_t &e) {
      TextRunSpec r;
      if (const auto *d = std::get_if<se::dict_ptr>(&e.v)) {
        if (!*d)
          return;
        r.text = field(*d, "text");
        r.style = field(*d, "style");
        r.href = field(*d, "href");
        r.tooltip = field(*d, "tooltip");
      } else if (e.is_nil()) {
        return;
      } else {
        r.text = display_string(e);
      }
      out.value.push_back(std::move(r));
    };
    if (const auto *l = std::get_if<se::list_ptr>(&o.value.v)) {
      if (*l)
        for (const se::value_t &e : **l) {
          if (out.value.size() >= kMaxRuns)
            break;
          add(e);
        }
    } else {
      add(o.value);
    }
    return out;
  }

  struct ColorsOutcome {
    std::vector<ItemColor> value; // none on failure or nil
    std::string error;            // empty on success
    bool skipped = false;         // not evaluated: the frame's budget was spent
  };

  // §5.26 evaluate `src` to colours: a colour's text or a ';' list of them (color_value.h), three
  // numbers [r, g, b], or a list of colours (each a text or [r, g, b], nil unset). nil is none.
  ColorsOutcome eval_colors(const std::string &src) {
    const RawOutcome o = eval_raw(src);
    if (!o.error.empty())
      return {{}, o.error, o.skipped};
    const auto bad = [&src]() {
      return ColorsOutcome{{},
                           "ari: color: \"" + src +
                               "\" did not give a colour (r,g,b, [r, g, b], #rrggbb, c0..c7, or "
                               "a list of them)"};
    };
    // Three numbers, clamped to 0..1.
    const auto rgb_of = [](const se::list_ptr &l, float out[3]) {
      if (!l || l->size() != 3)
        return false;
      for (std::size_t i = 0; i < 3; ++i) {
        const se::value_t &e = (*l)[i];
        if (const auto *n = std::get_if<int64_t>(&e.v))
          out[i] = static_cast<float>(*n);
        else if (const auto *d = std::get_if<double>(&e.v); d && std::isfinite(*d))
          out[i] = static_cast<float>(*d);
        else
          return false;
        out[i] = std::clamp(out[i], 0.0f, 1.0f);
      }
      return true;
    };
    ColorsOutcome out;
    if (o.value.is_nil())
      return out;
    if (const auto *t = std::get_if<std::string>(&o.value.v)) {
      if (!parse_color_list(*t, out.value))
        return bad();
      return out;
    }
    const auto *l = std::get_if<se::list_ptr>(&o.value.v);
    if (!l)
      return bad();
    ItemColor one;
    if ((one.set = rgb_of(*l, one.rgb))) {
      out.value.push_back(one);
      return out;
    }
    if (*l)
      for (const se::value_t &e : **l) {
        if (out.value.size() >= kMaxOptions)
          break;
        ItemColor c;
        if (const auto *et = std::get_if<std::string>(&e.v)) {
          if (!is_no_color(*et) && !(c.set = parse_color_text(*et, c.rgb)))
            return bad();
        } else if (const auto *el = std::get_if<se::list_ptr>(&e.v)) {
          if (!(c.set = rgb_of(*el, c.rgb)))
            return bad();
        } else if (!e.is_nil()) {
          return bad();
        }
        out.value.push_back(c);
      }
    return out;
  }

  struct IntOutcome {
    int64_t value;        // the caller's `dflt` on any failure
    std::string error;    // empty on success
    bool skipped = false; // not evaluated: the frame's budget was spent
  };

  // Evaluate `src` and coerce the result to an integer (a repeat count). int as-is, double
  // truncated, a numeric string parsed; anything else is an error. Bounded + fail-safe.
  IntOutcome eval_int(const std::string &src, int64_t dflt) {
    const RawOutcome o = eval_raw(src);
    if (!o.error.empty())
      return {dflt, o.error, o.skipped};
    if (auto *i = std::get_if<int64_t>(&o.value.v))
      return {*i, std::string()};
    if (auto *d = std::get_if<double>(&o.value.v)) {
      // Casting a non-finite or out-of-range double to int64 is UB — guard it (a repeat
      // count that computes to inf/nan/huge is a broken expr -> fail-safe dflt).
      if (!std::isfinite(*d) || *d < -9.2e18 || *d > 9.2e18)
        return {dflt, "ari: reactive expr \"" + src + "\" did not yield an in-range integer"};
      return {static_cast<int64_t>(*d), std::string()};
    }
    if (auto *s = std::get_if<std::string>(&o.value.v)) {
      try {
        return {static_cast<int64_t>(std::stoll(*s)), std::string()};
      } catch (const std::exception &) {
        return {dflt, "ari: reactive expr \"" + src + "\" did not yield an integer"};
      }
    }
    return {dflt, "ari: reactive expr \"" + src + "\" did not yield a number"};
  }

private:
  struct RawOutcome {
    se::value_t value;    // valid only when error is empty
    std::string error;    // empty on success; a diagnostic otherwise (contains src + cause)
    bool skipped = false; // the per-frame budget was spent before it ran
  };

  // The shared evaluate path for every read-lane expression: compile-cached, bounded three
  // ways (per-eval step cap + per-eval time cap + per-frame aggregate), never throws out.
  RawOutcome eval_raw(const std::string &src) {
    const se::value_t *expr = compile(src);
    if (!expr)
      return {{}, "ari: reactive expr parse error in \"" + src + "\""};
    sync_writes();
    // §5.30 with a menu's `event` bound, a result may depend on it: neither reused nor kept.
    const auto hit = event_ ? scope_->end() : scope_->find(src);
    if (hit != scope_->end()) {
      if (fresh(hit->second)) { // nothing it read was written: last time's result
        hit->second.used = frame_no_;
        return {hit->second.value, std::string()};
      }
      scope_->erase(hit);
    }
    const double remaining = frame_.remaining();
    if (remaining <= 0.0)
      return {{}, "ari: reactive expr \"" + src + "\" skipped — per-frame budget exhausted", true};
    struct charge_frame { // charges the eval, and its steps, to the frame however run() ends
      se::time_budget &frame;
      const se::evaluator_state &st;
      ~charge_frame() { frame.stop(st.stats.get_step_count()); }
    };
    Reads reads; // what it reads, noted by the readers' wrappers
    rec_ = &reads;
    struct stop_noting {
      Reads *&rec;
      ~stop_noting() { rec = nullptr; }
    } const stop{rec_};
    const std::uint64_t made_at = gen_;
    ++evaluated_;
    try {
      se::evaluator_state st = ev_->create_state(*expr);
      st.data_step_nodes = data_step_nodes_;
      // The render lane can't wait (docs/STATE_EXEC_EXCEPTIONS.md 3.3): an async function is
      // unbound here, and one reached anyway raises RuntimeError instead of parking or blocking.
      const se::park_forbidden_scope no_parking(ev_->context());
      frame_.start();
      const charge_frame charge{frame_, st};
      se::value_t r = ev_->run(st, kMaxSteps, std::min(kMaxSeconds, remaining));
      if (!st.done) // step cap: run() returns nil with done==false
        return {{}, "ari: reactive expr \"" + src + "\" exceeded the eval budget (step cap)"};
      if (!reads.live && !event_)
        keep(src, r, std::move(reads), made_at);
      return {std::move(r), std::string()};
    } catch (const se::evaluation_timeout &) {
      return {{}, "ari: reactive expr \"" + src + "\" exceeded the eval budget (time cap)"};
    } catch (const se::evaluation_interrupted &) {
      return {{}, "ari: reactive expr \"" + src + "\" exceeded the eval budget (interrupted)"};
    } catch (const std::exception &e) {
      return {{}, "ari: reactive expr \"" + src + "\" failed at eval (" + e.what() + ")"};
    }
  }

  // Coerce a result value to a display string: a string is shown RAW (no quotes), a bool as
  // true/false, nil as empty; anything else via the bounded to_string (numbers → digits, a
  // list/dict → its readable, length-capped form).
  static std::string display_string(const se::value_t &v) {
    if (auto *s = std::get_if<std::string>(&v.v))
      return *s;
    if (auto *b = std::get_if<bool>(&v.v))
      return *b ? "true" : "false";
    if (v.is_nil())
      return std::string();
    return se::to_string(v);
  }

  // Parse once; cache the AST. A parse failure caches std::nullopt so a broken predicate
  // is not re-parsed every frame. Returns nullptr on a (cached) parse failure.
  const se::value_t *compile(const std::string &src) {
    auto it = compiled_.find(src);
    if (it != compiled_.end())
      return it->second ? &*it->second : nullptr;
    try {
      se::parse_options po = se::parse_options_from_state(*tree_); // parser.* settings
      po.coverage = cov_registry_;                                 // null: coverage off
      se::value_t v = se::parse(src, po);
      auto ins = compiled_.emplace(src, std::move(v));
      return &*ins.first->second;
    } catch (const se::parse_error &) {
      compiled_.emplace(src, std::nullopt);
      return nullptr;
    }
  }

  // The deep-data slice (data.step_nodes) every eval runs with: the tree's state_exec.defaults
  // over the host default. The caps are checked only between steps, so a predicate always
  // slices: a 0 there (no slicing) gets the host default here.
  void resolve_data_settings() {
    const se::data_options host = se::async_scheduler::host_data_defaults();
    data_step_nodes_ = se::data_options_from_state(*tree_, {}, host).step_nodes;
    if (data_step_nodes_ == 0)
      data_step_nodes_ = host.step_nodes;
  }

  // ---- §2.1 the result cache ----------------------------------------------------------------

  // What one evaluation read: the state paths (absolute, normalized; a whole scope as its root),
  // the (has? …) names it asked and their answers, and whether it read something no write signals
  // (the clock, an expiry, a node through a link), which makes its result one not to keep.
  struct Reads {
    std::vector<std::string> paths;
    std::vector<std::pair<std::string, bool>> asked;
    bool live = false;
  };
  struct Cached {
    se::value_t value;
    Reads reads;
    std::uint64_t gen = 0;  // the write generation it was made at
    std::uint64_t used = 0; // the frame it was last used in
  };

  // The paths written since the frame thread last looked, noted on the writer's thread.
  struct WriteLog {
    std::mutex mu;
    std::vector<std::string> paths;
    bool overflow = false; // more than kMaxPendingWrites: every result is stale
    std::atomic<std::uint64_t> count{0};
    void note(const std::string &path) {
      std::lock_guard<std::mutex> lock(mu);
      if (paths.size() < kMaxPendingWrites)
        paths.push_back(path);
      else
        overflow = true;
      count.fetch_add(1, std::memory_order_release);
    }
  };

  // Wrap each state reader to note the path it reads, and the clock and expiry readers to mark a
  // result live (never kept). One bound here but not as a plain native can't be wrapped: an
  // expression that names it is never kept.
  void watch_reads() {
    const auto wrap = [this](const char *name, bool live) {
      const se::value_t *v = env_->lookup(name);
      if (!v)
        return; // not bound here: nothing to note
      const se::native_fn *fn = std::get_if<se::native_fn>(&v->v);
      if (!fn) {
        unwatched_.emplace_back(name);
        return;
      }
      se::native_fn inner = *fn;
      const std::uint32_t paths = se::path_args_of(inner); // @a.b stays a path (path_native)
      env_->set(name, se::value_t(se::with_path_args(
                          [this, inner, live](se::call_args args) -> se::value_t {
                            if (rec_) {
                              if (live)
                                rec_->live = true;
                              else
                                note_read(args);
                            }
                            return inner(args);
                          },
                          paths)));
    };
    for (const char *name : {"state-get", "state-exists", "state-children", "state-data-get",
                             "state-json", "state-child-names", "state-info", "state-ref"})
      wrap(name, false);
    for (const char *name : {"time-now", "state-is-expired", "state-has-expiry"})
      wrap(name, true);
  }

  // A reader's path, absolute: under the scope; no path (or not a string) reads the whole scope.
  // A read through a link sees the target, whose writes are signalled under the target's own
  // path, so such a result is not kept.
  void note_read(std::span<const se::value_t> args) {
    const std::string *rel = args.empty() ? nullptr : std::get_if<std::string>(&args[0].v);
    if (rel && !rel->empty() && ctx_.root) {
      std::vector<cvc::state::state_ptr> chain;
      ctx_.root->findThroughLinksShared(*rel, &chain);
      for (const cvc::state::state_ptr &n : chain)
        if (n && n->isLink()) {
          rec_->live = true;
          return;
        }
    }
    const std::string path = !rel || rel->empty() ? root_path_
                             : root_path_.empty() ? *rel
                                                  : root_path_ + "." + *rel;
    rec_->paths.push_back(cvc::state::normalize_path(path));
  }

  // (has? NAME), asked once a frame per name; an evaluation notes what it asked. A grant token
  // (ARIADNE_SHELL.md 4.5) is answered for the scope the engine reads, so once a frame per scope.
  bool has_answer(const std::string &name) {
    const std::string key = is_grant_token(name) ? root_path_ + '\x1f' + name : name;
    const auto it = has_frame_.find(key);
    const bool v = it != has_frame_.end() ? it->second : (has_frame_[key] = has_(name));
    if (rec_)
      rec_->asked.emplace_back(name, v);
    return v;
  }

  // The writes since the last look, as generations: a written path's own (node_gen_), and the
  // newest write at or under each path (sub_gen_, the root's "" included).
  void sync_writes() {
    if (writes_->count.load(std::memory_order_acquire) == writes_seen_)
      return;
    std::vector<std::string> paths;
    bool overflow = false;
    {
      std::lock_guard<std::mutex> lock(writes_->mu);
      paths.swap(writes_->paths);
      overflow = writes_->overflow;
      writes_->overflow = false;
      writes_seen_ = writes_->count.load(std::memory_order_relaxed);
    }
    ++gen_;
    if (overflow || node_gen_.size() + sub_gen_.size() > kMaxWriteKeys) {
      node_gen_.clear();
      sub_gen_.clear();
      all_gen_ = gen_; // every result made before now is stale
      return;
    }
    for (const std::string &p : paths) {
      node_gen_[p] = gen_;
      sub_gen_[p] = gen_;
      for (std::size_t i = p.rfind('.'); i != std::string::npos && i > 0; i = p.rfind('.', i - 1))
        sub_gen_[p.substr(0, i)] = gen_;
      sub_gen_[std::string()] = gen_;
    }
  }

  // Whether `c` is what running it now would give: no write since on what it read (the path, an
  // ancestor or a descendant), and the same (has? …) answers.
  bool fresh(const Cached &c) {
    for (const auto &[name, v] : c.reads.asked)
      if (has_answer(name) != v)
        return false;
    if (c.gen == gen_)
      return true;
    if (c.gen < all_gen_)
      return false;
    const auto newer = [&](const std::unordered_map<std::string, std::uint64_t> &m,
                           const std::string &key) {
      const auto it = m.find(key);
      return it != m.end() && it->second > c.gen;
    };
    for (const std::string &r : c.reads.paths) {
      if (newer(sub_gen_, r))
        return false;
      for (std::size_t i = r.rfind('.'); i != std::string::npos && i > 0; i = r.rfind('.', i - 1))
        if (newer(node_gen_, r.substr(0, i)))
          return false;
    }
    return true;
  }

  void keep(const std::string &src, const se::value_t &v, Reads reads, std::uint64_t made_at) {
    for (const std::string &name : unwatched_)
      if (src.find(name) != std::string::npos)
        return; // it may have read what no wrapper noted
    std::sort(reads.paths.begin(), reads.paths.end());
    reads.paths.erase(std::unique(reads.paths.begin(), reads.paths.end()), reads.paths.end());
    Cached &c = (*scope_)[src];
    c.value = v;
    c.reads = std::move(reads);
    c.gen = made_at;
    c.used = frame_no_;
  }

  // Drop the results no frame used for kSweepFrames (a repeat's rows scrolled away, a closed
  // window), and the scopes left empty (not the current one).
  void sweep() {
    for (auto s = cache_.begin(); s != cache_.end();) {
      for (auto it = s->second.begin(); it != s->second.end();)
        it = frame_no_ - it->second.used > kSweepFrames ? s->second.erase(it) : std::next(it);
      s = s->second.empty() && &s->second != scope_ ? cache_.erase(s) : std::next(s);
    }
  }

  static constexpr std::size_t kMaxPendingWrites = 4096; // more in one frame: all stale
  static constexpr std::size_t kMaxWriteKeys = 65536;    // more paths written: start over
  static constexpr std::uint64_t kSweepFrames = 300;

  std::function<bool(const std::string &)> has_;
  std::unordered_map<std::string, bool> has_frame_; // this frame's (has? …) answers
  std::vector<std::string> unwatched_;              // readers bound but not wrapped
  // scope -> expression source -> result
  std::unordered_map<std::string, std::unordered_map<std::string, Cached>> cache_;
  std::unordered_map<std::string, Cached> *scope_ = nullptr; // the current scope's
  std::shared_ptr<WriteLog> writes_ = std::make_shared<WriteLog>();
  boost::signals2::scoped_connection watch_;
  std::uint64_t writes_seen_ = 0, gen_ = 0, all_gen_ = 0;
  std::unordered_map<std::string, std::uint64_t> node_gen_, sub_gen_;
  Reads *rec_ = nullptr; // the evaluation running now, noting what it reads
  std::uint64_t frame_no_ = 0, evaluated_ = 0;
  const se::value_t *event_ = nullptr; // set_event's: bound as `event` while a menu's items draw

  static constexpr uint64_t kMaxSteps = 100'000; // per-eval step cap (a predicate is tiny)
  static constexpr double kMaxSeconds = 0.005;   // per-eval time cap (5 ms)
  // Aggregate reactive-eval time across ALL predicates in a frame. This is a runaway guard, not a
  // normal operating point: a handful of scalar predicates finish in well under a millisecond. It
  // was 10 ms, but a live conference re-evaluates ~5-7 predicates PER PEER every frame (roster
  // rows' visible_when, the per-peer camera-window count/title/texture binds), and the stackless
  // evaluator is markedly slower under wasm while the browser's single thread is also decoding
  // video — so at a realistic peer count the 10 ms guard tripped mid-roster, skipping the rest and
  // blinking the participant list / peer windows empty. 30 ms clears a ~6-7 peer conference with
  // margin and is still a hard bound on a pathological document (eval time the thread spends
  // descheduled doesn't count against it, so a merely-loaded machine never trips it). See
  // last_good_count for the structural backstop that keeps a repeated list stable across any
  // residual skip.
  static constexpr double kFrameBudgetSeconds = 0.030; // aggregate across all predicates/frame
  static constexpr std::size_t kMaxOptions = 1024;     // cap on computed combo options

  std::size_t data_step_nodes_ = 0;            // see resolve_data_settings()
  se::time_budget frame_{kFrameBudgetSeconds}; // the current frame's predicate evals' time
  std::string root_path_;      // §12: the scope the ctx_ is currently chrooted to (set_root_path)
  cvc::state *tree_ = nullptr; // the app's state tree, for state_exec.defaults.parser.*
  se::scheduler sched_;
  se::memory_tracker tracker_;
  std::shared_ptr<se::process> proc_;
  se::intrinsics_context ctx_;
  se::environment_ptr env_;
  std::unique_ptr<se::stackless_evaluator> ev_;
  std::unordered_map<std::string, std::optional<se::value_t>> compiled_;
  se::coverage_registry *cov_registry_ = nullptr; // DSL coverage: the app's registry, or null
  std::unique_ptr<se::coverage_shard> cov_shard_; // ev_'s counts until they merge into it
};

// The app's exec scheduler if something has built it, else nullptr; never builds it. app::
// exec_scheduler() builds it on first call and cvc::app has no accessor that does not, so this
// reads the same handle under the same mutex, through pointers to its protected members that a
// class derived from cvc::app may form ([class.protected]). Once built, the scheduler lives as long
// as its app, so a Runtime may keep the pointer.
struct exec_scheduler_probe : cvc::app {
  static cvc::state_exec::async_scheduler *built(cvc::app &a) {
    boost::mutex::scoped_lock lock(a.*(&exec_scheduler_probe::_execSchedulerMutex));
    return (a.*(&exec_scheduler_probe::_execScheduler)).get();
  }
};

// The frame boundaries an app's Runtimes share. Each Runtime pumps the one app scheduler in its own
// drain(), so with N Runtimes an app frame holds N pumps, and only one of them may re-ready the
// (await …) frame-yielders, or an await would cross a 1/N of a frame. A pump starts the next frame
// exactly when its own Runtime has pumped since the last boundary: every Runtime drains once a
// frame, so its second pump since a boundary belongs to the next frame. There is no leader, so a
// Runtime that stops drawing holds nothing up, and a lone Runtime starts a frame at every pump.
// Kept in the app's data map (like the app's other per-app registries), so it dies with the app.
struct exec_pump_clock {
  std::mutex mutex;
  std::uint64_t frames = 0; // boundaries started so far
};

std::shared_ptr<exec_pump_clock> pump_clock_of(cvc::app &app) {
  static const char kKey[] = "__ariadne_exec_pump_clock";
  const cvc::mutex_ptr guard = app.mutex(kKey); // check-then-create, as for the app's state root
  boost::mutex::scoped_lock lock(*guard);
  std::shared_ptr<exec_pump_clock> clock;
  try {
    clock = app.data<std::shared_ptr<exec_pump_clock>>(kKey);
  } catch (const std::exception &) {
    // not yet present
  }
  if (!clock) {
    clock = std::make_shared<exec_pump_clock>();
    app.data(kKey, clock);
  }
  return clock;
}

// One pump of a document's scheduler a frame (drain_end, exec_pump_frame): a quick action
// completes within it, and the step and time backstops bound it.
constexpr uint64_t kPumpMaxSteps = 200000;
constexpr double kPumpMaxSeconds = 0.1;

// The host-thread calls (S1.10): post_input, post_signal and render start, post to and kill
// residents, so they run on the host thread between pumps, never inside the app pool's pump_all
// (from a native, an on_complete callback or a host_proxied body). Debug builds check it (AR-3's
// latch), through the probe, which never builds the pool. Stage 2: nor inside a pump of the
// document's own group outside any pump_all (an attached group's, on a worker or its attaching
// thread; S2-Q6 keeps Ariadne's groups fork-join).
void assert_outside_pump(const cvc::app &app, const cvc::state_exec::exec_group *group) {
#ifndef NDEBUG
  if (const cvc::exec_pool *pool = app.exec_pool_probe())
    assert(!pool->in_pump_all() && "ariadne: a host-thread call made inside a pump");
  assert(!(group && group->pumping_here()) && "ariadne: a host-thread call made inside a pump");
#else
  (void)app;
  (void)group;
#endif
}

// Tearing a Runtime down and moving a document out of its group (c-m4, R1b skeptic m2) kill and
// reap on that group's scheduler and take its group away: while a pump_all holds the group (from a
// host verb or body of that call, or from another thread), a worker may be pumping it, and the
// group's own teardown would abort anyway. That is refused in every build, from any thread: logged,
// then aborted before anything is touched. A group-0 document's teardown or move is not refused.
// An attached group (Stage 2; Ariadne's never are, S2-Q6) is held by no pump_all: the teardown or
// move waits for a worker's pump instead (detach_begin, S2-Q4), and no worker pumps it after.
void refuse_if_held(cvc::app &app, cvc::state_exec::exec_group *group,
                    const std::string &what) noexcept {
  if (!group || cvc::detail::detach_begin(*group))
    return;
  if (group->pool_link().call.load(std::memory_order_acquire) == nullptr)
    return; // held from its pump_all's entry until that call returns (exec_pool.cpp)
  const std::string text = "ari: " + what +
                           " while a pump of the app's pool holds its group: refused (host thread, "
                           "outside a pump)";
  std::fprintf(stderr, "%s\n", text.c_str());
  std::fflush(stderr);
  try {
    app.log(1, text);
  } catch (...) {
  }
  std::abort();
}

// ariadne.exec.isolate_documents (S1-Q6): on for "1" or "true".
bool isolate_documents_on(cvc::state &root) {
  cvc::state *node = root.findDescendant("ariadne.exec.isolate_documents");
  if (!node)
    return false;
  std::string v = node->value();
  std::transform(v.begin(), v.end(), v.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return v == "1" || v == "true";
}

// A count of groups in the app tree at `path`, read as isolate_documents is: 0 when unset, or not a
// whole number of at least 1; at most `most`, which a whole number past any limit counts as.
int group_count_on(cvc::state &root, const char *path, int most) {
  cvc::state *node = root.findDescendant(path);
  if (!node)
    return 0;
  const std::string v = node->value();
  if (v.empty() || !std::all_of(v.begin(), v.end(), [](char c) { return c >= '0' && c <= '9'; }))
    return 0; // a sign, a point, a word: not a whole number
  unsigned long long k = 0;
  const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), k);
  if (ec == std::errc::result_out_of_range)
    return most; // a whole number past any limit counts as the most
  if (ec != std::errc() || end != v.data() + v.size() || k < 1)
    return 0;
  return static_cast<int>(std::min<unsigned long long>(k, static_cast<unsigned long long>(most)));
}

// ariadne.exec.parallel_actions (S3d, S3-Q11): the action groups an isolated `any` document gets
// beside its own group. 0 (the default): none. At most kMaxActionGroups.
constexpr int kMaxActionGroups = 64;
int parallel_actions_on(cvc::state &root) {
  return group_count_on(root, "ariadne.exec.parallel_actions", kMaxActionGroups);
}

// ariadne.exec.spawn_groups (S3b, S3-Q12): the groups of the spawn set an isolated `any` document
// gets, where its spawn-isolated children run. 0 (the default): none, and they run in the caller's
// group. At most kMaxSpawnGroups, as parallel_actions.
constexpr int kMaxSpawnGroups = 64;
int spawn_groups_on(cvc::state &root) {
  return group_count_on(root, "ariadne.exec.spawn_groups", kMaxSpawnGroups);
}

// The channels a program names statically: the first argument of each (msg-send ...),
// (msg-recv ...), (msg-pending ...), (msg-close ...) and (msg-stats ...) written as a string or a
// literal @path (literal_state_path), as the loader's channel lint reads them. The walk
// keeps its open lists on a heap stack, so any depth the parser accepts is read.
void static_channels(const cvc::state_exec::value_t &v, std::vector<std::string> &out) {
  namespace se = cvc::state_exec;
  std::vector<std::pair<const std::vector<se::value_t> *, std::size_t>> stack;
  const auto enter = [&](const se::value_t &e) {
    const auto *lp = std::get_if<se::list_ptr>(&e.v);
    if (!lp || !*lp)
      return;
    const std::vector<se::value_t> &l = **lp;
    if (l.size() >= 2)
      if (const auto *head = std::get_if<se::symbol>(&l[0].v))
        if (head->name == "msg-send" || head->name == "msg-recv" || head->name == "msg-pending" ||
            head->name == "msg-close" || head->name == "msg-stats")
          if (std::optional<std::string> s = se::literal_state_path(l[1]))
            out.push_back(std::move(*s));
    stack.emplace_back(&l, 0);
  };
  enter(v);
  while (!stack.empty()) {
    auto &[elems, next] = stack.back();
    if (next == elems->size()) {
      stack.pop_back();
      continue;
    }
    enter((*elems)[next++]); // may push, invalidating the reference
  }
}
} // namespace

namespace {
// The owner ids of an app's Runtimes: each tags its processes on the app's scheduler.
struct runtime_owner_ids {
  static constexpr const char *app_slot = "cvc.ariadne.runtime-owner-ids";
  std::atomic<std::uint64_t> next{0};
};
std::uint64_t next_runtime_owner_id(cvc::app &app) {
  return app.slot<runtime_owner_ids>().next.fetch_add(1);
}
} // namespace

namespace {
// ARIADNE_SHELL.md 4.14 the override gate's state, which the verbs read and write on any thread (a
// program's) and the frame refreshes: the document's main_window: and front: as resolved, which
// application a request put in front, and each application's ask.
struct MainViewGate {
  std::mutex m;
  std::shared_ptr<const MainWindowSpec> spec; // null: the document has no main_window:
  std::string look_key;                       // its bind:, resolved ("" for none)
  std::string front_key;                      // the document's front:, resolved ("" for none)
  std::string by_request;                     // the application id a request put in front
  // ARIADNE_SHELL_SH20.md F1, F2 who put the latest application in front: the user (or the
  // document, the window manager) or the application's own request granted without the user; and a
  // serial, bumped by each one put in front, which the frame compares to see a new one.
  enum class FrontBy { User, Request };
  FrontBy last_by = FrontBy::User;
  std::uint64_t serial = 0;
  struct Ask {
    bool allowed = false;     // the user allowed it, for the run
    std::uint64_t notice = 0; // the notification asking the user, 0 when none is up
  };
  std::map<std::string, Ask> asks; // by the application's prefix
  // Whether each application holds request.main_view, by its prefix, as this frame found it
  // (refresh_view_grants). A request reads it when it is made, so a grant withdrawn while the
  // application runs refuses its next one; an application no frame has seen yet answers from its
  // program's start.
  std::map<std::string, bool> holds;
  // ARIADNE_SHELL.md 4.4 (SH6) what the main view can show, refreshed each frame: the open
  // applications whose scene this host draws or that have a main canvas (ARIADNE_CANVAS.md 5.2;
  // id -> sub-prefix), and why each other one it knows of cannot be shown there (id -> why).
  // Without gl.scene, only a canvas can (`scene_capable`).
  bool scene_capable = true;
  std::map<std::string, std::string> showable;
  std::map<std::string, std::string> unshowable;
  // ARIADNE_SHELL_SH18b.md each application's requests to change the main window's look
  // (request.main_window), by its prefix: the look waiting for the user's answer and how it is put
  // to them (its dialog up, or a notice), and a look granted and held until its second is up, the
  // frame being the one writer of the look.
  using Leaves = std::vector<std::pair<std::string, std::string>>;
  struct LookAsk {
    std::string name;         // as ariadne.apps names it: the dialog's, and set_by
    ScopePrincipal as;        // its principal at its latest request: whose credentials it names
    Leaves waiting;           // waiting for the user's answer (empty: none)
    bool dialog = false;      // its dialog is up
    std::uint64_t notice = 0; // the notice asking the user, 0 when none is up
    Leaves held;              // granted, written when its second is up (empty: none)
    bool changed = false;     // a change of it was written, at `last`
    std::chrono::steady_clock::time_point last;
  };
  std::map<std::string, LookAsk> looks;
  // Whether each application holds request.main_window, by its prefix, as the frame found it
  // (refresh_look_gate); an application no frame has seen yet answers from its program's start.
  std::map<std::string, bool> holds_look;
  std::uint64_t changed_notice = 0; // "... changed the main window. Click to put it back."
  // A refused request's reason, warned once in the application's scope: posted by the frame.
  std::set<std::string> look_warned;
  std::vector<std::pair<std::string, std::string>> look_warns; // (scope, text)
};
// SH6 why application `id` cannot be shown in the main view (call with g.m held): "" when it can,
// or when the frame does not know it yet (an entry opened this frame), which the frame settles.
std::string why_not_shown(const MainViewGate &g, const std::string &id) {
  if (g.showable.count(id)) // a scene this host draws, or a main canvas (ARIADNE_CANVAS.md 5.2)
    return std::string();
  if (!g.scene_capable)
    return "the main view needs gl.scene, which this host does not provide";
  const auto it = g.unshowable.find(id);
  return it == g.unshowable.end() ? std::string() : it->second;
}
} // namespace

namespace {
// ARIADNE_SHELL.md 4.12 (SH14) request.open: what a mounted document's (app-open) and (app-info)
// read on its program's thread, which the frame keeps, and the requests they make, which the frame
// answers. Per Runtime (no singleton): two documents in one app each keep their own.
struct OpenGate {
  std::mutex m;
  // Each open application (a mounts: entry or a load:) as this frame found it, by its sub-prefix:
  // whether it holds request.open, the slot its requests go to (the first mounts: slot of the
  // nearest document around it that has one: "" none), its name, and where its relative URIs
  // resolve.
  struct App {
    bool holds = false;
    std::string slot_key;
    std::string name;
    std::string base;
  };
  std::map<std::string, App> apps;
  // When each application last had input of its own (a click or a key in its window, a link it
  // drew, a key routed to it), by its sub-prefix: a request counts only within a second of it.
  std::map<std::string, std::chrono::steady_clock::time_point> input;
  // A request the frame answers: (app-open) or (app-info), for `requester`, at `uri` (resolved).
  struct Request {
    bool info = false;
    std::string requester, uri, from;
    std::shared_ptr<cvc::state_exec::async_call> call;
    cvc::state_exec::async_host::finisher fin;
    std::shared_ptr<std::atomic<bool>> settled;
  };
  std::vector<Request> queue;
  static constexpr double kInputWindow = 1.0; // seconds after its own input a request is taken
};
} // namespace

namespace {
// ARIADNE_SHELL.md 4.7 (SH19c) a contributes: menus: key that names a menu's id rather than its
// title: lower case, a letter first, then letters, digits and '_' ("help", "settings").
bool is_menu_id(const std::string &k) {
  if (k.empty() || k[0] < 'a' || k[0] > 'z')
    return false;
  for (const char c : k)
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
      return false;
  return true;
}
// ARIADNE_SHELL.md 4.7 (SH19c) the keys a backend keeps for itself: the menu bar (F10), the
// right-click menu (Shift+F10, Menu) and Escape (a menu's, a dialog's, the main view's).
bool reserved_key(const std::string &key) {
  const std::string k = canonical_key(key);
  for (const char *r : {"F10", "Shift+F10", "Menu", "Escape"})
    if (k == canonical_key(r))
      return true;
  return false;
}
} // namespace

namespace {
// ARIADNE_SHELL.md 4.14 the application a program at `scope` belongs to: the document's mount it is
// in, outermost (a nested one's is its outer application's), as its prefix; "" for the document's
// own programs.
std::string outer_app_scope(const std::string &doc, const std::string &scope) {
  const std::string sep = cvc::state::SEPARATOR;
  const std::string lead =
      doc.empty() ? std::string("includes") + sep : doc + sep + "includes" + sep;
  if (scope.compare(0, lead.size(), lead) != 0)
    return std::string();
  const std::size_t end = scope.find(sep, lead.size());
  return end == std::string::npos ? scope : scope.substr(0, end);
}
// The application id an application's prefix gives: the entry's (or the load:'s) mount id.
std::string app_id_of(const std::string &app_scope) {
  return app_scope.substr(app_scope.rfind(cvc::state::SEPARATOR[0]) + 1);
}
// 4.14 the one writer of the document's front: key (call with g.m held): application `id` in front,
// "" for none. `by_request` says an application's request put it there, so an override set to
// never sends it back; otherwise it is the user's choice, which nothing sends back. `by`
// (ARIADNE_SHELL_SH20.md F1, F2) says who put it there, for the focus: the user (Allow included),
// or its own request granted without the user. Does nothing without a front: key.
void set_front(MainViewGate &g, cvc::app &app, const std::string &id, bool by_request,
               MainViewGate::FrontBy by) {
  if (g.front_key.empty())
    return;
  write<std::string>(app, g.front_key, id);
  g.by_request = by_request ? id : std::string();
  if (!id.empty()) {
    g.last_by = by;
    ++g.serial;
  }
}
// The same, put there by its own request when `by_request`, else by the user.
void set_front(MainViewGate &g, cvc::app &app, const std::string &id, bool by_request) {
  set_front(g, app, id, by_request,
            by_request ? MainViewGate::FrontBy::Request : MainViewGate::FrontBy::User);
}
// Application `id` out of the main view if it is there, and no longer there by request (call with
// g.m held).
void give_back_front(MainViewGate &g, cvc::app &app, const std::string &id) {
  if (!g.front_key.empty() && read_string(app, g.front_key) == id)
    set_front(g, app, std::string(), false);
  else if (g.by_request == id)
    g.by_request.clear();
}
// 4.14 an application's request to take over the main window. It must hold request.main_view
// now (MainViewGate::holds; `held_at_start`, what its program found when it started, until a
// frame has seen it); the document's override answers. Returns granted, asked or refused.
std::string request_main_view(cvc::app &app, MainViewGate &g, const std::string &doc_prefix,
                              const std::string &app_scope, const std::string &name,
                              bool held_at_start, const std::string &allow_event) {
  std::lock_guard<std::mutex> lock(g.m);
  const auto held = g.holds.find(app_scope);
  if (!(held != g.holds.end() ? held->second : held_at_start))
    return "refused";
  if (g.front_key.empty())
    return "refused"; // the document names no front: key, so nothing takes its main window
  const MainWindowOverride ov = g.spec
                                    ? read_main_window(app, g.look_key, g.spec->defaults).override
                                    : MainWindowOverride::Ask;
  if (ov == MainWindowOverride::Never)
    return "refused";
  const std::string id = app_id_of(app_scope);
  if (!why_not_shown(g, id).empty())
    return "refused"; // SH6: no scene of its own to show, or no gl.scene on this host
  MainViewGate::Ask &ask = g.asks[app_scope];
  if (ov == MainWindowOverride::Allow || ask.allowed) {
    set_front(g, app, id, true);
    return "granted";
  }
  // Ask the user, once while the question stands: a dismissed notice may be asked again.
  if (ask.notice != 0) {
    for (const cvc::notification_entry &e : cvc::notifications(app))
      if (e.id == ask.notice)
        return "asked";
  }
  cvc::notification n;
  n.text = name + " asks to take over the main window. Click to allow it.";
  n.level = 0;
  n.source = name;
  n.path = app_scope;
  n.on = allow_event;
  n.scope = doc_prefix;
  ask.notice = cvc::notify(app, std::move(n));
  return "asked";
}

// ARIADNE_SHELL_SH18b.md 2 the leaves a LOOK may name: 4.14's table but override, the user's
// answer to applications (the gradient's colours and places by index, kLookGradientMax at most).
constexpr const char *kLookLeaves[] = {"show",        "image.src", "image.fit",     "image.auth",
                                       "video.src",   "video.fit", "video.auth",    "video.loop",
                                       "video.muted", "color",     "gradient.angle"};
constexpr int kLookGradientMax = 16;
// The index of gradient.colors.N or gradient.at.N (`kind` "colors" or "at"), -1 for anything else.
int look_gradient_index(const std::string &k, const char *kind) {
  const std::string lead = std::string("gradient.") + kind + ".";
  if (k.compare(0, lead.size(), lead) != 0 || k.size() == lead.size() || k.size() - lead.size() > 2)
    return -1;
  int n = 0;
  for (std::size_t i = lead.size(); i < k.size(); ++i) {
    if (k[i] < '0' || k[i] > '9')
      return -1;
    n = n * 10 + (k[i] - '0');
  }
  return n < kLookGradientMax ? n : -1;
}
bool look_leaf(const std::string &k) {
  for (const char *l : kLookLeaves)
    if (k == l)
      return true;
  return look_gradient_index(k, "colors") >= 0 || look_gradient_index(k, "at") >= 0;
}
// Why `text` does not parse as leaf `k`'s value ("" when it does): read as main_window_from_leaves
// reads it, with the colours before a gradient's N-th given, so the N-th is read at all.
std::string look_value_refusal(const std::string &k, const std::string &text) {
  const int at = std::max(look_gradient_index(k, "colors"), look_gradient_index(k, "at"));
  std::vector<std::string> warns;
  main_window_from_leaves(
      [&](std::string_view leaf) -> std::string {
        if (leaf == k)
          return text;
        for (int i = 0; i <= at; ++i)
          if (leaf == "gradient.colors." + std::to_string(i))
            return "0,0,0";
        return std::string();
      },
      &warns);
  return warns.empty() ? std::string() : warns.front();
}
// Why the shell may not show source `ref` (image.src or video.src) for the application at `scope`
// ("" when it may): it fetches it later as its own, so never what the application could not read
// itself. `ref` is made what the main window reads: a path a file URI, and one relative to the
// application's own directory (`base`) resolved there.
std::string look_source_refusal(cvc::app &app, const std::string &scope, const std::string &base,
                                std::string &ref) {
  ref = main_window_source(ref);
  if (ref.empty())
    return std::string();
  if (!media::is_uri(ref) && !base.empty() &&
      ref.find_first_of("/\\.") != std::string::npos) { // a path of its own, not a name
    ref = main_window_source(base.back() == '/' ? base + ref : base + "/" + ref);
  }
  const std::string scheme = parse_uri(ref).scheme;
  if (scheme == "state")
    return "'" + ref +
           "' is a state:// URI: it goes with the application, and the change "
           "outlives it";
  if (!media::is_uri(ref))
    return "'" + ref +
           "' is a published image's name: it goes with the application, and the "
           "change outlives it";
  // A sandboxed document reads a file by its path (SH12 refuses it a file:// URI): checked so.
  std::string as_read = ref;
  if (scheme == "file") {
    as_read = parse_uri(ref).path;
    if (as_read.size() > 2 && as_read[0] == '/' && as_read[2] == ':')
      as_read.erase(0, 1); // /C:/... is C:/...
  }
  if (std::string why = sandbox_media_refusal(app, scope, as_read, base, /*notify=*/false);
      !why.empty())
    return why;
  if (scheme == "http" || scheme == "https") {
    const std::optional<NetAccess> access = net_host_access(app, scope);
    if (!access)
      return "'" + ref + "' is on the network, and this host's network is off";
    if (std::string why; access->policy && !access->policy->allows_url(ref, &why))
      return why.empty() ? "'" + ref + "' is on an origin it may not reach" : why;
  }
  return std::string();
}
// LOOK, the dict an application gives (app-set-main-window LOOK), as the leaves the shell would
// write, into `out`; why it is refused when it is ("" when it is not). A video's sound is the
// user's: video.muted is written as 1 whatever LOOK says (Q4).
std::string read_look(cvc::app &app, const std::string &scope, const std::string &base,
                      const cvc::state_exec::dict_ptr &look, MainViewGate::Leaves &out) {
  namespace se = cvc::state_exec;
  bool video = false;
  for (const auto &[k, v] : *look) {
    if (k == "override")
      return "LOOK names override, which is the user's answer to applications, never theirs";
    // docs/roadmap/ARIADNE_CANVAS.md 5.2 a canvas's list is the application's state and goes with
    // it, and a look outlives the application: as a published image's name is refused, so is a
    // canvas. An application shows one by taking over the main view.
    if (k.rfind("canvas.", 0) == 0 || k == "canvas")
      return "LOOK names " + k +
             ": a canvas is the application's own state, which a look outlives (an application "
             "shows its canvas in the main view instead)";
    if (k == "show") {
      MainWindowShow s = MainWindowShow::Scene;
      const std::string *t = std::get_if<std::string>(&v.v);
      if (t && parse_main_window_show(*t, s) && s == MainWindowShow::Canvas)
        return "LOOK's show is canvas: a canvas is the application's own state, which a look "
               "outlives (an application shows its canvas in the main view instead)";
    }
    if (!look_leaf(k))
      return "LOOK's key '" + k + "' is not a leaf of the main window's look";
    std::string text;
    if (const auto *s = std::get_if<std::string>(&v.v))
      text = *s;
    else if (const auto *b = std::get_if<bool>(&v.v))
      text = *b ? "1" : "0";
    else if (const auto *i = std::get_if<int64_t>(&v.v))
      text = std::to_string(*i);
    else if (const auto *d = std::get_if<double>(&v.v)) {
      std::ostringstream o;
      o << *d;
      text = o.str();
    } else
      return "LOOK's '" + k + "' is not a string, a number or a boolean";
    if (const std::string why = look_value_refusal(k, text); !why.empty())
      return why;
    if (k == "image.src" || k == "video.src")
      if (const std::string why = look_source_refusal(app, scope, base, text); !why.empty())
        return why;
    video = video || (k == "show" && text == "video") || k.rfind("video.", 0) == 0;
    if (k != "video.muted")
      out.emplace_back(k, text);
  }
  // ARIADNE_SHELL_SH18b.md 9.2 a credential goes with the source it is for: one the application's
  // principal holds for that source's origin. A source of its own without one drops the user's, so
  // the user's sign-in never goes with an application's link.
  for (const char *kind : {"image", "video"}) {
    const std::string src_key = std::string(kind) + ".src", auth_key = std::string(kind) + ".auth";
    const auto find = [&](const std::string &k) {
      return std::find_if(out.begin(), out.end(), [&](const auto &l) { return l.first == k; });
    };
    const auto src = find(src_key), auth = find(auth_key);
    if (auth == out.end()) {
      if (src != out.end())
        out.emplace_back(auth_key, std::string());
      continue;
    }
    if (auth->second.empty())
      continue;
    if (src == out.end())
      return "LOOK names " + auth_key + " without the " + src_key + " it is for";
    const std::optional<cvc::net::Origin> origin = cvc::net::parse_origin(src->second);
    if (!origin)
      return auth_key + " is for an http(s) source, and '" + src->second + "' is not one";
    const std::optional<NetAccess> access = net_host_access(app, scope);
    if (!access || !access->credentials)
      return "'" + auth->second + "' is a credential, and this host keeps none";
    if (!access->credentials->has(auth->second, *origin))
      return "its principal holds no credential '" + auth->second + "' for " + origin->str();
  }
  if (video)
    out.emplace_back("video.muted", "1");
  return std::string();
}
// ARIADNE_SHELL_SH18b.md 2-4 what a request of the application at `app_scope` would get now
// (call with g.m held): granted, asked or refused (`why` then says why). It must hold
// request.main_window now (MainViewGate::holds_look; `held_at_start` until a frame has seen it);
// the user's setting (the look's change leaf) and their answer to it (its answers' main_window
// leaf, `answer_key`) say the rest.
std::string look_answer(cvc::app &app, const MainViewGate &g, const std::string &app_scope,
                        bool held_at_start, const std::string &answer_key, std::string &why) {
  const auto held = g.holds_look.find(app_scope);
  if (!(held != g.holds_look.end() ? held->second : held_at_start)) {
    why = "it does not hold request.main_window";
    return "refused";
  }
  if (g.look_key.empty()) {
    why = "this document's main_window: names no bind: key to change";
    return "refused";
  }
  const std::string change = read_string(app, g.look_key + cvc::state::SEPARATOR + "change");
  if (change == "never") {
    why = "the user's May change the main window is Never";
    return "refused";
  }
  const std::string answered = read_string(app, answer_key);
  if (answered == "denied") {
    why = "the user did not allow it";
    return "refused";
  }
  return change == "always" || answered == "allowed" ? "granted" : "asked";
}
// Whether notification `id` is still up (not dismissed, not cleared).
bool notice_up(cvc::app &app, std::uint64_t id) {
  if (id == 0)
    return false;
  for (const cvc::notification_entry &e : cvc::notifications(app))
    if (e.id == id)
      return true;
  return false;
}
// Remove the children of `key` (the gradient's colours, or its places), all but those LOOK keeps.
void drop_children(cvc::app &app, const std::string &key, const std::set<std::string> &keep) {
  cvc::state *n = cvc::state::instance(app).findDescendant(key);
  if (!n)
    return;
  for (const std::string &c : n->childNames())
    if (!keep.count(c))
      n->removeChild(c);
}
// ARIADNE_SHELL_SH18b.md 9.2 the principal a look's private source of `kind` (image or video) is
// fetched as: the application's that set it, whose credential its `<kind>.auth` names (its own
// store when its catalog entry gives it one, not the shell's). Kept beside the credential under
// the look's key `at`, as `<kind>.fetched_as.*`, so it outlives the application and comes back
// with the saved settings; only what its network is built from. None: the shell's own.
std::optional<ScopePrincipal> read_fetched_as(cvc::app &app, const std::string &at,
                                              const std::string &kind) {
  const std::string sep = cvc::state::SEPARATOR;
  const std::string base = at + sep + kind + sep + "fetched_as" + sep;
  ScopePrincipal p;
  p.principal = read_string(app, base + "principal");
  if (p.principal.empty())
    return std::nullopt;
  p.net_policy = read_string(app, base + "net_policy");
  p.credential_store = read_string(app, base + "credential_store");
  std::istringstream origins(read_string(app, base + "net_origins"));
  for (std::string o; std::getline(origins, o, ',');)
    if (!o.empty())
      p.net_origins.push_back(o);
  return p;
}
// Write `p` as `<kind>.fetched_as.*` under `at`, in place of what was there (none: removed).
void write_fetched_as(cvc::app &app, const std::string &at, const std::string &kind,
                      const std::optional<ScopePrincipal> &p) {
  const std::string sep = cvc::state::SEPARATOR;
  if (cvc::state *n = cvc::state::instance(app).findDescendant(at + sep + kind))
    n->removeChild("fetched_as");
  if (!p)
    return;
  const std::string base = at + sep + kind + sep + "fetched_as" + sep;
  write<std::string>(app, base + "principal", p->principal);
  if (!p->net_policy.empty())
    write<std::string>(app, base + "net_policy", p->net_policy);
  if (!p->credential_store.empty())
    write<std::string>(app, base + "credential_store", p->credential_store);
  std::string origins;
  for (const std::string &o : p->net_origins)
    origins += (origins.empty() ? "" : ",") + o;
  if (!origins.empty())
    write<std::string>(app, base + "net_origins", origins);
}
// ARIADNE_SHELL_SH18b.md 3 what the dialog says a look is: its kind, where its source is from (a
// link's host, a file of the application's, a file in a directory) and its fit.
std::string look_words(const MainWindow &mw, const std::string &app_base, const std::string &name) {
  switch (mw.show) {
  case MainWindowShow::Scene:
    return "the 3D scene";
  case MainWindowShow::Color:
    return "a colour";
  case MainWindowShow::Gradient:
    return "a gradient";
  case MainWindowShow::Canvas: // never asked: read_look refuses it
    return "a canvas";
  case MainWindowShow::Image:
  case MainWindowShow::Video:
    break;
  }
  const bool video = mw.show == MainWindowShow::Video;
  std::string out = video ? "a video, muted" : "a picture";
  const std::string src = video ? mw.video_src : mw.image_src;
  const Uri u = parse_uri(src);
  if (src.empty()) {
  } else if (u.scheme == "http" || u.scheme == "https") {
    out += " from " + u.path.substr(0, u.path.find('/'));
  } else if (u.scheme == "file") {
    std::string path = u.path;
    if (path.size() > 2 && path[0] == '/' && path[2] == ':')
      path.erase(0, 1); // /C:/... is C:/...
    const std::string dir = std::filesystem::path(path).parent_path().generic_string();
    std::string own = app_base;
    while (!own.empty() && own.back() == '/')
      own.pop_back();
    if (!own.empty() && (dir == own || dir.compare(0, own.size() + 1, own + "/") == 0))
      out += ", a file of " + name + "'s";
    else
      out += ", a file in " + dir;
  }
  out += " (" + std::string(main_window_fit_name(video ? mw.video_fit : mw.image_fit)) + ")";
  // ARIADNE_SHELL_SH18b.md 9.2 a private file: fetched with the user's own sign-in.
  if (const std::string &auth = video ? mw.video_auth : mw.image_auth; !auth.empty()) {
    const std::optional<cvc::net::Origin> origin = cvc::net::parse_origin(src);
    out += ", using your sign-in to " + (origin ? origin->host : auth);
  }
  return out;
}
// ARIADNE_SHELL_SH18b.md 4 Put back (call with g.m held): the look as it was before an
// application changed it, written back from previous.*, which goes, as does set_by. Each
// credential comes back with the principal it was fetched as then (9.2), none for the user's own.
// False when no application's change stands.
bool put_back_look(cvc::app &app, MainViewGate &g) {
  const std::string sep = cvc::state::SEPARATOR;
  const std::string at = g.look_key;
  if (at.empty() || read_string(app, at + sep + "set_by").empty())
    return false;
  cvc::state &tree = cvc::state::instance(app);
  if (tree.findDescendant(at + sep + "previous")) {
    const MainWindow before = read_main_window(app, at + sep + "previous");
    drop_children(app, at + sep + "gradient" + sep + "colors", {});
    drop_children(app, at + sep + "gradient" + sep + "at", {});
    for (const auto &[leaf, text] : main_window_leaves(before))
      if (leaf != "override")
        write<std::string>(app, at + sep + leaf, text);
    for (const char *kind : {"image", "video"})
      write_fetched_as(app, at, kind, read_fetched_as(app, at + sep + "previous", kind));
    if (cvc::state *n = tree.findDescendant(at))
      n->removeChild("previous");
  }
  if (cvc::state *n = tree.findDescendant(at))
    n->removeChild("set_by");
  if (g.changed_notice != 0)
    cvc::notify_clear(app, g.changed_notice);
  g.changed_notice = 0;
  return true;
}
} // namespace

struct Runtime::Impl {
  cvc::app &app;
  Backend *backend = nullptr;
  std::string prefix;
  // The backend as the host verbs see it (bind_backend_verbs): a program may outlive this Runtime
  // (a spawned child), and then finds none.
  std::shared_ptr<Backend *> backend_ref = std::make_shared<Backend *>(nullptr);
  // §10.7 the verbs the core answers from the backend: (clipboard-set TEXT) where it has a
  // clipboard, and (fullscreen [ON]) everywhere (#f where the window can't).
  void bind_backend_verbs(const std::shared_ptr<cvc::state_exec::environment> &env) const;
  // §5.24 what a program's notify verbs (bind_notify_verbs) take from the Runtime: the scope it
  // runs in, the source the feed names for it and a copy of the mounts' names. Taken on the host
  // thread, where mount_names is written, when its context is made (notify_scope); a spawned
  // child, made on the thread that pumps its group (a worker in an `any` group), binds from its
  // parent's (program_host.h).
  using NotifyScope = cvc::ariadne::NotifyScope;
  // bind_backend_verbs and bind_notify_verbs (for `notify`) by the kind of `group`
  // (finish_context, the name probe): host_proxied in an `any` group, as they are elsewhere
  // (null: group 0, the init lane). `host` is the program's async host (ictx.host), which
  // (file-pick) parks it on.
  // `scope` is the program's (its root_path): what it saves is fetched as its principal. `ictx` is
  // the program's context, which print and eprint ask for the running process's stdio binding
  // (IO-2): it outlives the env's natives.
  void install_host_verbs(const std::shared_ptr<cvc::state_exec::environment> &env,
                          cvc::state_exec::exec_group *group, cvc::state_exec::async_host &host,
                          const NotifyScope &notify, const std::string &scope,
                          cvc::state_exec::intrinsics_context &ictx) const;
  // §10.8 (file-pick): whether a picker is open (one at a time), and the Runtime's own "Open
  // file" window, drawn by render() where the host has no picker. Shared with the verb, as a
  // program may outlive this Runtime. Drawn and opened on the drawing thread; `cancel` is set by a
  // killed program's hook, from wherever that runs, and render() closes the window then.
  struct FilePickHub {
    std::mutex m;
    bool busy = false;
    std::atomic<bool> cancel{false};
    ComposedFilePicker composed;
  };
  std::shared_ptr<FilePickHub> file_pick = std::make_shared<FilePickHub>();
  // A program's print lines while the host captures them (set_print_capture; the ariadne-stdio
  // design, IO-Q10): the newest kPrintLines, and how many the bound dropped. Shared with the print
  // each program env binds (install_host_verbs), as a program may outlive this Runtime.
  struct PrintQueue {
    std::atomic<bool> on{false};
    std::mutex m;
    std::deque<std::string> lines;
    std::size_t dropped = 0;
  };
  std::shared_ptr<PrintQueue> print_queue = std::make_shared<PrintQueue>();
  // §5.32 the Runtime's own dialogs: (message-box), (file-dialog), and the message_box: and
  // file_dialog: widgets. A stack drawn after the document (emit_dialogs), the top one taking the
  // input and every other window drawn disabled. Only the host thread opens, draws and answers
  // them; a program's cancel reaches its dialog through `cancelled`.
  struct DialogHub {
    struct Open {
      std::unique_ptr<ComposedDialog> dialog;
      std::shared_ptr<std::atomic<bool>> cancelled; // its program is gone: close it unanswered
      std::string owner; // the instance key of the widget that opened it ("" a program's)
    };
    std::vector<Open> stack;
    unsigned serial = 0;
  };
  std::shared_ptr<DialogHub> dialogs = std::make_shared<DialogHub>();
  void emit_dialogs();
  void emit_dialog_widget(const Widget &w);
  // §5.32 modal windows. At each frame's start: whether one of the Runtime's dialogs is open (then
  // every window of the document's is blocked), and which of the document's `modal:` windows drawn
  // last frame is on top (the one opened last; every other window is blocked). A blocked window,
  // the menu bar and the main view are drawn disabled. The Runtime's own windows (the sheet, an
  // ask, the notifications) never are.
  bool modal_runtime_ = false;
  std::string modal_top_;                                        // a backend id
  std::map<std::string, std::uint64_t> modal_since_, modal_now_; // backend id -> its opening
  std::uint64_t modal_seq_ = 0;
  bool runtime_windows_ = false; // drawing the Runtime's own windows
  bool modal_active() const { return modal_runtime_ || !modal_top_.empty(); }
  bool modal_blocked(const Widget &w);
  // (file-pick), (file-info) and (file-forget), bound into the program's env as they are in every
  // group (install_host_verbs): file-info and file-forget lock the app's PickedFiles, and
  // file-pick parks its program on `host` and opens the picker on the host thread: through the
  // host-call queue of the pump_all holding `group` (null: group 0, the init lane, inline).
  void bind_file_verbs(const std::shared_ptr<cvc::state_exec::environment> &env,
                       cvc::state_exec::exec_group *group, cvc::state_exec::async_host &host,
                       const std::string &scope) const;

  // §5.29 saving a picture or a video: a context menu's Save image... / Save video..., and
  // (save-url). A save's bytes are fetched as the widget's are (image_cache().fetch), the file is
  // named from the URL and what the bytes are, and then the backend's Save dialog asks where (the
  // file is written there), a browser page downloads it, or it goes into the Downloads folder as a
  // new file. Each step that answers off the frame (a fetch, a dialog, a write) hands the next one
  // to the hub, which drain() runs on the drawing thread; one a Runtime that is gone never ran is
  // abandoned, and its save told why. The hub is shared with the verb, whose program may outlive
  // this Runtime.
  struct SaveOutcome {
    bool ok = false;
    bool cancelled = false; // the user closed the dialog
    bool browser = false;   // a browser page downloads it: no path here
    std::string name;       // the file's name
    std::string path;       // where it was written (natively)
    std::uint64_t size = 0;
    std::string error;
  };
  struct SaveJob {
    MediaSave save;
    bool menu = false; // a context menu's: a failure is a notification
    // (save-url)'s program: called once, from any thread, with the outcome.
    std::function<void(const SaveOutcome &)> done;
  };
  struct SaveHub {
    struct Step {
      std::function<void()> run;     // on the drawing thread, from drain()
      std::function<void()> abandon; // when the Runtime goes first: tell the save
    };
    std::mutex m;
    std::vector<SaveJob> asked; // (save-url)'s, from wherever its program runs
    std::vector<Step> steps;
    // The drawing thread's alone: a Save dialog is open (one at a time), and where a save with no
    // dialog goes ("" the Downloads folder).
    bool dialog_open = false;
    std::string dir;
    void post(Step s) {
      std::lock_guard<std::mutex> lock(m);
      steps.push_back(std::move(s));
    }
    void ask(SaveJob j) {
      std::lock_guard<std::mutex> lock(m);
      asked.push_back(std::move(j));
    }
    ~SaveHub() {
      for (Step &s : steps)
        if (s.abandon)
          s.abandon();
      SaveOutcome gone;
      gone.error = "the document is gone";
      for (SaveJob &j : asked)
        if (j.done)
          j.done(gone);
    }
  };
  std::shared_ptr<SaveHub> saves = std::make_shared<SaveHub>();
  // A browser page's save a context menu opened on (Backend::media_save_prepare): its bytes are
  // fetched and staged on the page, so the pointer's release over Save downloads them inside the
  // click. The saves chosen before they came wait for them.
  struct PreparedSave {
    std::string key; // media_save_key
    long gen = 0;
    bool staged = false;
    std::chrono::steady_clock::time_point staged_at; // the page lets it go after two minutes
    SaveOutcome outcome;                             // what its saves are told (name, size)
    std::vector<SaveJob> waiting;
  };
  std::unique_ptr<PreparedSave> prepared_save;
  long prepared_gen = 0;
  void pump_saves();                     // drain(): the saves asked for, and their steps
  void start_save(SaveJob job);          // fetch the bytes
  void prepare_save(const MediaSave &m); // a browser page: fetch now, stage on the page
  void save_fetched(SaveJob job, media::FetchResult r);
  void save_deliver(SaveJob job, const std::string &name, const std::string &mime,
                    std::shared_ptr<const std::string> bytes);
  void save_write(SaveJob job, const std::string &path, const std::string &name,
                  std::shared_ptr<const std::string> bytes, bool fresh);
  void finish_save(const SaveJob &job, const SaveOutcome &o);
  // The file name and type of `bytes` saved for `m` (its own name and mime, else the URL's and
  // what the bytes are).
  static void save_naming(const MediaSave &m, const std::string &bytes, std::string &name,
                          std::string &mime);
  // §5.29 the picture just drawn for `w` offers Save (unless `save: false`).
  void offer_save(const Widget &w, const std::string &uri, bool video) {
    if (!w.save_menu || !media::is_uri(uri))
      return;
    MediaSave m;
    m.url = uri;
    m.auth = w.media_auth;
    m.scope = current_prefix(); // fetched as its principal (ARIADNE_SHELL.md 4.12)
    m.video = video;
    backend->item_save(m);
  }

  // The document's own program-lane intrinsics (add_program_intrinsics), in order, each with its
  // kind: bound after the app's into every program env this Runtime builds, and into no other
  // Runtime's, by kind in an `any` group as the app's are (install_providers). Added on the
  // drain's thread and read where an env is built, a spawned child's on its pumping thread, so
  // under own_mutex: a reader copies the list and runs it unlocked (a provider binds, and adds
  // none).
  mutable std::mutex own_mutex;
  std::vector<registered_provider> own_intrinsics;
  std::vector<registered_provider> own_snapshot() const {
    std::lock_guard<std::mutex> lock(own_mutex);
    return own_intrinsics;
  }
  // `group` as install_providers takes it: null for group 0, the init lane and a probe.
  void bind_own_intrinsics(const std::shared_ptr<cvc::state_exec::environment> &env,
                           cvc::state_exec::intrinsics_context &ictx,
                           cvc::state_exec::exec_group *group) const {
    install_providers(own_snapshot(), env, ictx, group);
  }

  // What this host provides (requires:, has?). The names a program can reference are read from a
  // probe env built exactly like an action's, then cached; the cache is rebuilt when a provider is
  // registered (the registry's generation moves), add_program_intrinsics adds one, or
  // refresh_program_names() drops it.
  bool scene_capable = false;
  bool mount_scenes = false; // set_mount_scenes: a mounted document's scene drawn
  bool scene_shaders = false;
  bool relay_document = false;
  bool saved_mounted = false; // transfix/libcvc#2030 (set_saved_mounted)
  mutable std::mutex names_mutex;
  mutable bool names_valid = false;
  mutable std::uint64_t names_generation = 0;
  mutable std::set<std::string> names;
  // The names init: can call: the same, less the runtime's own verbs (install_host_verbs), which
  // the init lane does not bind (run_scoped_program).
  mutable std::set<std::string> init_names;
  void load_names() const; // names_mutex held
  bool has_function(const std::string &name) const {
    if (cvc::state_exec::stackless_evaluator::is_special_form(name))
      return true;
    std::lock_guard<std::mutex> lock(names_mutex);
    load_names();
    return names.count(name) != 0;
  }
  bool has_init_function(const std::string &name) const {
    if (cvc::state_exec::stackless_evaluator::is_special_form(name))
      return true;
    std::lock_guard<std::mutex> lock(names_mutex);
    load_names();
    return init_names.count(name) != 0;
  }
  HostFacts facts() const {
    HostFacts f;
    f.app = &app;
    if (backend)
      f.caps = backend->capabilities();
    f.scene = scene_capable;
    f.scene_shaders = scene_capable && scene_shaders;
    const NetHostStatus net = net_host_status(app);
    f.net = net.enabled;
    f.net_auth = net.auth;
    f.net_auth_persist = net.persist;
    f.media_player = media::have_player_factory(app); // §5.13
    f.media = f.media_player && media::may_play_here(app);
    f.oidc = net.oidc;
    f.oidc_loopback = net.oidc && net.oidc_flows.loopback;
    f.oidc_device = net.oidc && net.oidc_flows.device;
    f.oidc_redirect = net.oidc && net.oidc_flows.redirect;
    f.browser = net.enabled && net.browser;
    f.relay = relay_document;
    f.saved_mounted = saved_mounted;
    return f;
  }
  // `name` here, for the document's own programs: a grant token as the outermost document alone
  // holds it (ARIADNE_SHELL.md 4.5; a mount's are grant_holds').
  bool has(const std::string &name) const {
    if (is_grant_token(name))
      return held_alone(name);
    if (is_capability_token(name))
      return capability_holds(name, facts());
    if (name == kProcAnyToken) // ARIADNE_STDIO.md 5.10: the host passed --proc-allow-any
      return proc_allows_any(app) && scope_principal(app, prefix).local();
    return has_function(name) || is_builtin_widget_type(name) || has_widget_type(app, name);
  }
  // `name` as (has? ...) answers it in init:, whose env has no runtime verbs
  // (ARIADNE_SPEC.md 11.1): as has(), but a function only when init: can call it.
  bool has_in_init(const std::string &name) const {
    if (is_grant_token(name))
      return held_alone(name);
    if (is_capability_token(name))
      return capability_holds(name, facts());
    if (name == kProcAnyToken)
      return proc_allows_any(app) && scope_principal(app, prefix).local();
    return has_init_function(name) || is_builtin_widget_type(name) || has_widget_type(app, name);
  }

  // §12 channel enforcement: the document's channel policy, installed on every action/resident
  // ictx. Default (enforce=false, empty) = permissive; set_channel_policy fills it from a
  // LoadResult. Pointed-to by ictx.channels (non-owning), so it must outlive the contexts — it
  // lives here in the Impl, which owns the live_actions_ / residents that reference it. Declared
  // before them so it destructs after them.
  cvc::state_exec::channel_policy channel_policy_;

  // Per-document resource owner (Phase-2 streaming PR6): the non-singleton home for resources a DSL
  // intrinsic opens during this document's life — e.g. a (stream-open) stream. Installed on every
  // action/resident ictx (ictx.document), so a verb reaches it via ictx, NOT a process-static table
  // keyed by app*. ~Impl clear()s it FIRST (below), so anything the author left open is torn down
  // here while the app and its state tree are still alive, never at process exit against a dead
  // app.
  cvc::state_exec::document_scope doc_scope_;

  Widget root;
  Widget pending;
  bool has_pending = false;

  std::unordered_map<std::string, std::function<void()>> handlers;
  // A queued action fired this frame (§7.2/§4.7 deferred intent buffer). `event` is EITHER a bare
  // event name (looked up in `handlers`, the host C++ seam) OR — when it starts with '(' — a
  // state_exec PROGRAM (the action lane), run at drain against `prefix` (the mount scope captured
  // at enqueue time, so a mounted fragment's program writes its own subtree, like its binds).
  struct QueuedAction {
    std::string event;
    std::string prefix;
    // §4.6 event scope: pointer data for a widget-level on_click/hover/drag/drag_start/drag_end
    // handler. When has_event, a PROGRAM action runs with an `event` dict bound (x/y/dx/dy/button).
    bool has_event = false;
    float ex = 0.0f, ey = 0.0f, edx = 0.0f, edy = 0.0f;
    int ebutton = 0;
    // Otherwise, an `event` dict of these strings (a message_input's sent text), when any, and
    // these values (a heatmap cell's row, col and v).
    std::vector<std::pair<std::string, std::string>> event_fields;
    std::vector<std::pair<std::string, cvc::state_exec::value_t>> event_values;
    // Runtime::run_program: told how the program ended instead of a warning.
    std::function<void(const std::string &)> done;
    // §6.6 the functions of the scope it was started in (a FunctionScope prelude), run first.
    std::string functions;
    // A latest-only handler's key (on_change: its draft's path): a later one with the same key
    // replaces it while it waits for the drain.
    std::string coalesce;
    // ARIADNE_SHELL.md 4.12 (SH14) the user's own input (a click, a key, a field's edit): false
    // for what the pointer leaving starts and for what a host or a test runs.
    bool input = true;
    // Runtime::run_program's step cap, in place of ariadne.limits.action_max_steps (0: none).
    // Empty: the tree setting's, as every other action's.
    std::optional<std::uint64_t> max_steps;
  };
  std::vector<QueuedAction> queued_events;

  // §4 read-lane: the reactive predicate evaluator (lazily built on first use so a UI
  // with no reactive fields pays nothing), plus de-duplicated diagnostics surfaced by
  // take_reactive_warnings(). reactive_warned keeps the dedup set across drains.
  std::unique_ptr<ReactiveEngine> reactive;
  // ACV-5 (PLAN 3.3) the document coverage table while coverage is on (CVC_ARI_COVERAGE), else
  // null: each hook below is this one check. cov_clean_: the last predicate() was evaluated (not
  // skipped by the budget, no error), so its value counts.
  doc_coverage *cov_ = nullptr;
  bool cov_clean_ = false;
  CVC_ARI_NOINLINE void cov_emitted(const Widget &w);
  CVC_ARI_NOINLINE void cov_predicate(const Widget &w, doc_predicate which, bool value);
  // register_read_function's, bound into the engine when it is made, and into a live one at once.
  std::map<std::string, Runtime::ReadFunction> read_functions;
  double reactive_budget = 0.030; // set_reactive_frame_budget; the engine's default
  std::vector<std::string> reactive_warnings;
  std::set<std::string> reactive_warned;
  int frame_instances = 0; // §3: repeat instances emitted this frame (bounds many repeats)
  // Where the walk is in the tree, as child indices from the root: names an unnamed grid
  // (emit_container), so two in one window never share a backend id.
  std::vector<std::size_t> emit_path;
  // The repeat instances the walk is inside, outermost first (emit, emit_container), by key (an
  // index, or a child's name under repeat: {children: key}): with emit_path, one widget instance's
  // identity across frames (instance_key).
  std::vector<std::string> instance_path;
  // A widget's backend id as an item (begin_item_group): its id:, else its place in the tree.
  std::string item_id(const Widget &w) const {
    if (!w.id.empty())
      return w.id;
    std::string id = "~";
    for (std::size_t i = 0; i < emit_path.size(); ++i)
      id += (i ? "_" : "") + std::to_string(emit_path[i]);
    return id;
  }
  std::string instance_key() const {
    std::string key;
    for (const std::size_t k : emit_path)
      key += std::to_string(k) + ".";
    for (const std::string &i : instance_path)
      key += "#" + i;
    return key;
  }
  // §4.6 on_click handlers and button presses fired so far this walk: a group fires its own
  // on_click only when nothing inside it took the click.
  int clicks_fired = 0;
  // §4.6 on_hover_end: the instances (instance_key) whose item was hovered last walk and this one,
  // with the program to run, and its scope, when the pointer leaves.
  struct HoverEnd {
    std::string handler, prefix, functions;
  };
  std::unordered_map<std::string, HoverEnd> hovered_last, hovered_now;
  // §5.13 the fullscreen view: a picture or player shown alone in place of the tree. Its instance
  // as drawn when it opened, where it was in the tree and its scope (so a player keeps playing,
  // its slot keyed as before), and whether the core made the window fullscreen for it (made_os),
  // which it then saw (saw_os): once the window is no longer, the view closes too.
  struct FullscreenItem {
    bool active = false;
    Widget w;
    std::vector<std::size_t> emit_path;
    std::vector<std::string> instance_path;
    std::vector<std::string> scope_stack;
    std::shared_ptr<const FunctionScope> functions;
    bool made_os = false, saw_os = false;
  } fullscreen;
  bool in_fullscreen = false;   // drawing the fullscreen view's widget
  bool fullscreen_exit = false; // ... and it asked to leave (its Exit, a click on its picture)
  void open_fullscreen(const Widget &w);
  void close_fullscreen();
  bool emit_fullscreen(); // the view; false when it closed instead (the tree is drawn)
  // `autofocus:` widgets drawn last frame and this one, by tree position (and repeat index): one
  // takes focus when it appears, not on every frame it stays.
  std::set<std::string> autofocus_shown, autofocus_now;
  // §5.9 windows drawn maximized last frame and this one (their tree.<id>.maximized paths): one
  // that becomes maximized comes to the front.
  std::set<std::string> maximized_shown, maximized_now;
  void autofocus(const Widget &inst, const std::string *key); // key: a repeat instance's
  // §5.10 Enter in a form. Each window and group open on the walk, innermost last. Enter in a
  // one-line text field marks the innermost one; its first `default: true` button, drawn before or
  // after the field, then presses. One with none passes the Enter out to the group around it, up
  // to a window, a mount or the root, where an unclaimed Enter ends.
  struct EnterScope {
    bool boundary = false;    // a window, a mount or the root: an Enter goes no further out
    bool dis = false;         // it, or something around it, is disabled
    bool pending = false;     // Enter in a field inside it, and no default met yet
    bool has_default = false; // its first default button, drawn this walk:
    bool default_dis = false; // ... disabled, so the Enter does nothing
    QueuedAction press;       // ... its on:, in the button's scope
  };
  std::vector<EnterScope> enter_scopes_;
  void push_enter_scope(bool boundary, bool dis) {
    EnterScope e;
    e.boundary = boundary;
    e.dis = dis || (!enter_scopes_.empty() && enter_scopes_.back().dis);
    enter_scopes_.push_back(std::move(e));
  }
  void pop_enter_scope();
  void enter_pressed(); // a field's Enter, in the innermost scope
  void default_button_drawn(const Widget &w, bool dis);
  // Presses the scope's default when it has a pending Enter and a default.
  void settle_enter(EnterScope &e);
  // §3: last successful repeat-count per expression. A reactive repeat-count eval fail-safes to 0
  // on a transient per-frame budget exhaustion (reactive eval is slow in wasm, and video decode can
  // eat the frame); collapsing a repeated list — the conference roster, the per-peer camera windows
  // — to EMPTY for that frame and back flickers it, and under sustained load leaves an apparently
  // empty conference even though the peers are present in state. Reusing the last-good count
  // bridges those skips so the list stays stable; a genuine count change is picked up on the next
  // unskipped frame.
  std::unordered_map<std::string, int> last_good_count;
  // Kind::TfEditor parse caches, one per editor instance ("<model path>#<id>"): a state string is
  // re-parsed only when it changes.
  std::unordered_map<std::string, TfEditorCache> tf_caches;
  // Kind::Chart parse caches, one per chart instance: a series is re-parsed only when its text
  // changes. Swept of the charts no frame drew for a while (`chart_frame` counts render()s).
  std::unordered_map<std::string, ChartCache> chart_caches;
  // The series each chart's legend hides, by the chart's key (never swept; ChartContext::hidden).
  std::unordered_map<std::string, std::unordered_set<std::string>> chart_hidden;
  // x_zoom's view of each chart with no x_view (ChartContext::views), kept as chart_hidden is.
  std::unordered_map<std::string, ChartView> chart_views;
  std::uint64_t chart_frame = 0;
  // Kind::Heatmap caches, one per heatmap instance (heatmap_emit.h), swept with the charts'.
  std::unordered_map<std::string, HeatmapCache> heatmap_caches;
  // Kind::Canvas caches, one per canvas instance (canvas_emit.h), swept with the charts'.
  std::unordered_map<std::string, CanvasCache> canvas_caches;
  // Kind::Settings: one cache per editor instance, rebuilt only after a write under its roots,
  // which `settings_watch` counts from the tree root's childChanged (connected when the first
  // editor is drawn, on whatever thread writes). Swept with the charts' (`chart_frame`).
  std::unordered_map<std::string, SettingsCache> settings_caches;
  std::shared_ptr<SettingsWatch> settings_watch;
  boost::signals2::scoped_connection settings_watch_conn;

  // §5.11 pictures by URI: loaded off the frame by the cache, published to the backend under the
  // cache's names (each once per raster, tracked in `published` against the backend it went to).
  std::unique_ptr<media::ImageCache> images;
  std::string media_base;                          // relative file:// URIs resolve against it
  std::unordered_map<std::string, long> published; // name -> the raster generation published
  Backend *published_to = nullptr;                 // the backend `published` describes
  std::unordered_map<std::string, std::string> media_status_written; // status path -> last value
  bool drew_loading = false;  // the last frame drew a picture still loading (media_stale)
  long frame_publish_gen = 0; // §5.13 a player's frames, as published generations
  media::ImageCache &image_cache() {
    if (!images) {
      images = std::make_unique<media::ImageCache>(app);
      images->set_base(media_base);
    }
    return *images;
  }
  void emit_media_image(const Widget &w, const std::string &uri, const char *label);
  // §5.11 `badge:` on an image: or a video:: its text over the picture just drawn (not in the
  // fullscreen view, where the picture is shown alone).
  void emit_badge(const Widget &w);
  // §5.11: the name of what to draw for a picture request now: its fitted raster (published), the
  // frame of its animation that is due, or the placeholder of its box. `v` gets the cache's view.
  std::string media_picture(const media::ImageRequest &rq, media::ImageView &v);
  // §5.11 `size: "N%"`: a picture's or a player's width in px, that share of the width the backend
  // gives it on its line (at least its own width where the window fits its content), else its
  // own width (img_size).
  int fill_width(const Widget &w);
  // §5.11 a text: with emoji:: its line with the `:name:`s the map names as pictures, or as the
  // text the map gives; where the backend can't put a picture in a line, the text with them as
  // their `:name:`. False when the map names none of them (the caller draws the line as it is).
  bool emit_text_runs(const Widget &w, const char *label, const std::string &value, bool literal);
  // §5.11: `value`'s `:name:`s that the emoji: map at `map` (a resolved path) names, appended to
  // `out` as runs of `style` in link `link`: a picture where `pictures_here` (the backend draws one
  // in a line), else its :name:, and a name the map gives text for as that text. `plain` gets the
  // line with the map's text in it and its pictures as their :name:; `pictures` says whether one
  // went in. False when the map names none of them (nothing is appended).
  bool expand_emoji(const std::string &value, const std::string &map, bool pictures_here,
                    std::vector<TextRun> &out, std::string &plain, bool &pictures, unsigned style,
                    int link);
  // §5.20 a text: with runs:: the paragraph (Backend::rich_text) and the link the user activated,
  // whose handler runs (inner_click: the text's own on_click doesn't, nor a group's around it).
  void emit_rich_text(const Widget &w, const char *label, bool &inner_click);
  std::vector<TextRunSpec> eval_runs(const std::string &expr);
  std::unordered_map<std::string, std::vector<TextRunSpec>> last_good_runs;
  // §5.20 the documents (their prefixes) already warned of a character the font has no glyph for.
  std::set<std::string> glyph_warned;
  // §5.11: publish a ready picture once per raster generation; keep a status: key current.
  void publish_media(const media::ImageView &v);
  void write_media_status(const std::string &status_path, const media::ImageView &v);
  // §5.12: open a container's background (its picture, loading through the cache) before its
  // content; true when it did, so the caller closes it with backend->end_backdrop().
  bool open_backdrop(const Widget &w, bool window, bool cell = false);
  // The background open_backdrop draws, without drawing it: false when there is none this frame.
  bool backdrop_of(const Widget &w, bool window, bool cell, Backdrop &bd);
  // A canvas's picture by its src (a host-published name, or a URI the media cache fetches).
  CanvasPicture canvas_picture(const std::string &src, const std::string &auth);

  // §5.13 video: / audio: players, one per widget instance (its bind:, else its place and source),
  // kept while the widget is drawn: paused at once when a walk does not draw it, dropped after 5 s.
  struct PlayerSlot {
    std::string uri, auth;
    std::unique_ptr<media::Player> player;
    media::PlayerState state = media::PlayerState::Idle;
    bool decided = false; // state chosen for this source (a player made, or Remote/Unsupported)
    std::string error;
    std::string frame_name; // the published picture's name
    long frame_gen = 0;
    bool have_frame = false;
    cvc::image pending; // a frame waiting for the terminal's frame-rate cap
    bool has_pending = false;
    double last_publish = 0.0;
    bool autoplay_done = false;
    // An autoplaying player the user (or the document) hasn't played or paused since: it plays
    // while its picture is in view, and `offscreen_paused` says it was paused for leaving it.
    bool autoplay_owned = false, offscreen_paused = false;
    float aspect = 0.0f; // the last frame's height / width (0: none yet)
    std::string wrote_playing, wrote_muted, wrote_state, wrote_duration, wrote_error;
    std::string wrote_fullscreen;
    std::string wrote_loop;   // the Loop box: "1" / "0" (or the document's "true" / "false")
    int box_w = 0, box_h = 0; // the frame box its player decodes for (set_frame_box)
    double wrote_position = -1.0, wrote_position_at = 0.0;
    std::uint64_t drawn_walk = 0;
    double last_drawn = 0.0;
    bool hidden_paused = false;
    double made_at = 0.0; // when its player was made (a video with no frame 3 s on says why)
  };
  std::unordered_map<std::string, PlayerSlot> players;
  std::uint64_t walk_count = 0;
  void emit_player(const Widget &w, const char *label);
  void players_end_walk();
  // The player for `key` playing `ps` (made, or reported unsupported / remote, on first sight or a
  // new source), marked drawn this walk.
  PlayerSlot &player_slot(const std::string &key, const media::PlayerSource &ps);
  // Publish its newest frame fitted to the box (8 a second at most in a terminal); true once one
  // is up.
  bool player_frame(PlayerSlot &p, int bw, int bh, ImageFit fit, ImageShape shape, double now);
  // §5.13 the animated pictures' frame on screen: by published name, the index and when it went.
  struct AnimShown {
    std::size_t index = 0;
    double at = 0.0;
  };
  std::unordered_map<std::string, AnimShown> anim_shown;

  // §4.7 action lane: a unique owner tag for this Runtime's processes on the app-wide
  // scheduler (app.exec_scheduler()), or its own group's, so teardown reaps exactly this
  // document's process group via kill_owner. Counted per app (the app's Runtimes share its
  // scheduler or groups it built), so two Runtimes on the same prefix never collide.
  std::string owner_ = "ari#" + std::to_string(next_runtime_owner_id(app)) + ":" + prefix;

  Impl(cvc::app &a, std::string p) : app(a), prefix(std::move(p)) {}
  ~Impl();

  // A submitted `on:` program's persistent context (program_host.h), kept alive across frames
  // until its process ends or is reaped. Its three owners: live_actions_ (an action's), the
  // resident slots (a resident's) and a spawned child's process (process::keep_alive). Its `held`
  // is taken on the host thread.
  using ActionContext = ProgramContext;
  // ARIADNE_SHELL_SH17.md 4.3 (SH17c) the program host: what builds every program's context and
  // environment here, as ari-sandbox's builds them in a sandboxed application's own process. Its
  // hooks bind the Runtime's providers, the document's own intrinsics, its host verbs and has?.
  ProgramHost programs_{app, prefix, owner_, &channel_policy_, &doc_scope_, program_hooks()};
  ProgramHost::Hooks program_hooks();
  std::unordered_map<int, std::shared_ptr<ActionContext>> live_actions_;
  // A program's process carries its context's chroot, as a spawned child's does, and this
  // document's prefix as its owner's root: `(ps)` names whose it is from the two ("" for the
  // document's own, "includes.<as>" for a mount's; docs/roadmap/ARIADNE_SHELL.md 4.10), and its
  // async calls post their progress under its chroot (docs/STATE_EXEC_EXCEPTIONS.md 3.10).
  void own_scope(cvc::state_exec::execute_options &opts, const ActionContext &ac) const {
    opts.root_path = ac.ictx.root_path;
    opts.owner_root = prefix;
    opts.account = ac.account; // a mount's budget (ARIADNE_SHELL.md 4.11), its children keep it
  }
  // Runtime::start_process while the sweep walks live_actions_ (a done that starts the next one):
  // joined to them once the walk is over.
  bool sweeping_actions_ = false;
  std::vector<std::pair<int, std::shared_ptr<ActionContext>>> started_in_sweep_;
  // Pids of the children actions and residents spawned (spawn_child), reaped once they finish:
  // those in the document's group (an action group keeps its own, ActionGroup::children, S3d).
  std::vector<int> spawned_children_;
  bool used_scheduler_ = false; // did we ever submit to the app scheduler? (gate teardown reap)

  // ---- isolated documents (threaded Stage 1, S1.10, S1-Q6) ----
  // Where the document's programs run is decided at load (ensure_placement, again after each
  // set_root; AppRuntime::load asks at its end): in group_, an exec_group of its own (owner
  // owner_, a frame group of the app), when ariadne.exec.isolate_documents is on and the document
  // is eligible; else in group 0, the app scheduler. Every process the Runtime starts, every post
  // it makes and every kill go there. Declared after channel_policy_, doc_scope_ and the contexts,
  // which the group's processes point at; ~Impl destroys it first anyway, after the kills and the
  // reaps.
  std::unique_ptr<cvc::state_exec::exec_group> group_;
  cvc::frame_group_handle frame_handle_; // group_'s registration; goes before group_
  // ---- parallel actions (threaded Stage 3, S3d, S3-Q11) ----
  // ariadne.exec.parallel_actions: k action groups beside an isolated `any` document's group_,
  // made with it (ensure_placement) and retired with it. Each is an `any` exec_group of the owner
  // with no prefix that is not an island (exec_group::options::island), so the document's keys stay
  // group_'s and a `/` key reaches group 0, and each is a frame group of the app. submit_action
  // puts a fire-once action of the document's local scopes on the one with the fewest live actions
  // (place_action); every other process stays in group_ (td 4.12, S3-Q11). A step on a worker
  // writes only its own group's `children`: two groups are pumped at once.
  struct ActionGroup {
    std::vector<int> children; // the children spawned in it, reaped by the sweep; outlives it
    std::unique_ptr<cvc::state_exec::exec_group> group;
    cvc::frame_group_handle frame_handle; // its registration; goes before the group
  };
  std::vector<std::unique_ptr<ActionGroup>> action_groups_; // go before group_
  // ---- a document's spawn set (threaded Stage 3, S3b, S3-Q12) ----
  // ariadne.exec.spawn_groups: k groups of a spawn set (spawn_set.h) beside an isolated `any`
  // document's group_, made with it (ensure_placement) and retired with it, driven as frame groups,
  // in the document's host family: its spawn-isolated children run there (a group-0 or `host`
  // document has none, and its children run in the caller's group, the intrinsic's fallback). The
  // set calls spawn_child on a view of the parent's context, so children_in gives each of its
  // groups its own record: the set calls the child's spawned(pid) on that group's thread, and that
  // group's steps record their forks and spawns there too, so one thread writes each list.
  struct SpawnGroup {
    std::vector<int> children; // the children spawned in it, reaped by the sweep; outlives it
    cvc::state_exec::exec_group *group = nullptr; // the set's
  };
  std::vector<std::unique_ptr<SpawnGroup>> spawn_groups_; // outlive the set's groups
  std::unique_ptr<cvc::spawn_set> spawn_set_; // goes before the records, the action groups, group_
  bool document_set_ = false;                 // set_root has given it a document
  bool placement_decided_ = false;       // for the document set_root last gave
  std::string isolation_reason_ = "no document has been set yet";
  std::string logged_reason_; // the last reason decided with a document set (the log's)
  std::vector<std::string> thread_affine_;     // declare_thread_affine_prefix
  std::string host_thread_why_;                // require_host_thread: "" until declared
  std::vector<std::string> document_programs_; // set_document_programs: init:, tests:
  // Decide where the programs run: when `submitting` (a program is about to start) or a document
  // has been set, unless that document's placement is decided already. Host thread.
  void ensure_placement(bool submitting);
  // A placement change (ensure_placement) moves the document: move_out kills and reaps its
  // processes where they ran and drops their records, so its residents start again in the new
  // place; the streams it owns are re-pointed there (retarget_document_streams). Its old group, if
  // any, is retired: unregistered (as a frame group, and from the router: retire_from_router) and
  // unpumped, it keeps the contexts taken from it and is destroyed at a later drain_begin once its
  // host has no kernel in flight (R1b skeptic m1, m5), so a move never waits for them. Only its own
  // kernels' completions can post to it then: its processes are gone, no stream names it, the
  // Runtime posts to the new place and its host-call queue is empty outside a pump. The contexts
  // taken from group 0 stay until ~Impl, for a process a failed kill left there.
  struct RetiredGroup {
    std::unique_ptr<cvc::state_exec::exec_group> group;
    std::vector<std::shared_ptr<ActionContext>> contexts; // go after the group
    // Its action groups (S3d), retired with it and destroyed with it, before the contexts.
    std::vector<std::unique_ptr<ActionGroup>> action_groups;
    // Its spawn set (S3b), retired with it (spawn_set::retire) and destroyed first: the set's
    // groups go before their records.
    std::vector<std::unique_ptr<SpawnGroup>> spawn_groups;
    std::unique_ptr<cvc::spawn_set> spawn_set;
  };
  std::vector<RetiredGroup> retired_groups_;
  std::vector<std::shared_ptr<ActionContext>> retired_contexts_;
  // Kill and reap what the document runs where it runs, drop its records, and hand back the
  // contexts taken from them.
  std::vector<std::shared_ptr<ActionContext>> move_out();
  // drain_begin: destroy the retired groups whose hosts have no kernel in flight.
  void destroy_idle_retired_groups();
  // A group the document leaves leaves the app's router at once (S2b), not at its teardown, which
  // waits for its kernels: its prefix is unregistered and what it holds for the router (pending
  // messages, waits of other groups, router entries) goes to the keys' new homes. Called once the
  // document's new group, if any, has registered the prefix. Logs what it throws.
  void retire_from_router(cvc::state_exec::exec_group &g) noexcept;
  // Late registrations (R1b skeptic m3, the lead's rule): a registration after the placement
  // (refresh_program_names, or the providers' registry moving past placement_generation_) has it
  // decided again only when a move would kill nothing; else it waits for the document's next
  // restart (set_root, set_*_program, a load), noted once.
  std::uint64_t placement_generation_ = 0;  // the providers' registry when it was decided
  bool registered_since_placement_ = false; // refresh_program_names since then
  bool late_noted_ = false;                 // the wait is logged once per placement
  // Nothing of the document runs where it runs: no live action, started resident or mount tick,
  // nor spawned child.
  bool nothing_running() const;
  // Kill every process of the owner on `sched` and reap each one the Runtime knows of, each step
  // catching and logging what it throws (`when`: "tearing down", "moving").
  void kill_and_reap(cvc::state_exec::async_scheduler &sched, const char *when) noexcept;
  // "" when the document may have a group (S1-Q6, S2-Q16), else the first rule it fails;
  // `host_affinity` tells whether that group must be pumped on the host thread.
  std::string isolation_verdict(bool &host_affinity) const;
  // Whether a host_only provider binds anything in an action's env (the group is then host).
  bool host_only_bindings() const;
  // Build a context like an action's, chrooted at the prefix and never run, and call `fill` with
  // it and its env (with the intrinsics): load_names' and host_only_bindings' probes.
  void probe_env(const std::function<void(const cvc::state_exec::environment_ptr &,
                                          cvc::state_exec::intrinsics_context &)> &fill) const;
  // The scheduler the document's processes run on now: its group's, or group 0's.
  cvc::state_exec::async_scheduler &current_sched();
  // IO-1: the scheduler key every key of the document's own channels is under (empty for a
  // document at the app's root, whose every key is its own): what a load or an unload releases.
  std::string channel_flow_prefix() const;
  // IO-1: declare the document's capacity:/full: policies (channel_policy_.flow) at its home,
  // current_sched(), as soon as that is known: a channel its programs only receive on, or only the
  // host or another group sends to, holds its policy too. Host thread, outside a pump.
  void declare_flows();
  // S3d: the document's group, the action group or (S3b) the spawn group whose scheduler is
  // `sched`; null for group 0 or a scheduler that is none of them (spawn_child's). Any thread,
  // while the groups are not being made or retired (the host thread does that outside a pump).
  cvc::state_exec::exec_group *group_for(const cvc::state_exec::scheduler_base *sched) const;
  // S3d: where the children spawned in `group` (group_for's answer) are recorded: an action or
  // (S3b) a spawn group's own list, else spawned_children_ (group_'s or group 0's).
  std::vector<int> &children_in(cvc::state_exec::exec_group *group);
  // S3d (S3-Q11): the action group a fire-once action at `scope` runs in, the one with the fewest
  // live actions (the first of them on a tie); null for the document's group: there are no action
  // groups, the scope is under a mounts: entry (its frame account is charged as a plain load and
  // store, and every scheduler resets the accounts it knows each frame), or it runs as a sandboxed
  // principal (the spawn cap, ps and the process verbs count its own scheduler). So a mount's
  // processes, its children included, are all in the document's group, where quit_app, close_mount
  // and measure_mounts look for them. Its spawn-isolated children (S3b) are the exception: they run
  // in the spawn groups, where quit_app (and close_mount, through it) kills them, and
  // measure_mounts does not count them, since a mount's budget does not extend to isolated
  // children (S3-Q4). Host thread, after ensure_placement.
  cvc::state_exec::exec_group *place_action(const std::string &scope);
  // has? in an `any` group, which a worker may pump: the facts and names drain_begin snapshotted
  // on the host thread (S1-Q7), read under names_mutex.
  HostFacts facts_snapshot_;
  void snapshot_has();
  bool has_snapshot(const std::string &name) const;
  // has? for a program in `group` (null: group 0): live on the host thread, else the snapshot. A
  // grant token from `held`, what the program's mount holds, taken on the host thread when its
  // context was made (null: the document's own scope, which holds them as it would alone).
  std::function<bool(const std::string &)>
  program_has(cvc::state_exec::exec_group *group,
              std::shared_ptr<const std::set<std::string>> held);
  // The drain's halves (Runtime::drain_begin/drain_end).
  std::uint64_t begin_generation_ = 0; // app.exec_pump_generation() at drain_begin
  bool drain_begun_ = false;
  // Every process of the owner the Runtime knows of: its actions, their forks, its spawned
  // children and its residents.
  std::vector<int> own_pids() const;
  // Teardown and moves, each step catching and logging what it throws.
  void teardown_note(const char *when, const char *step, const char *what) noexcept;

  // The context an action, a resident or a child of one runs in: the document's scheduler and
  // host (its group's, else group 0's), a placeholder proc, writes chrooted to `scope_prefix`,
  // the document's channel policy and resource scope, the intrinsics, the host's action intrinsic
  // providers (by kind) and has?, and the with-lock default (nullopt: a request with no :timeout
  // waits as long as it takes). `in`: an action group submit_action placed it in (S3d), whose
  // scheduler and host it gets instead of the document's group's. `guest`: a guest's activation
  // (LaneProcess::no_programs); it, and a load whose mount was never registered, runs no program
  // (ProgramContext::no_programs), which is decided here, on the host thread.
  std::shared_ptr<ActionContext> make_action_context(const std::string &scope_prefix,
                                                     std::optional<double> lock_default_timeout,
                                                     cvc::state_exec::exec_group *in = nullptr,
                                                     bool guest = false);
  // A context's env: the intrinsics, the providers by kind for `group` (null: group 0) and has?
  // (ProgramHost::finish).
  void finish_context(ActionContext &ac, cvc::state_exec::exec_group *group);
  // ARIADNE_SHELL.md 4.12 (SH12, sandbox.h): when `scope` runs as a sandboxed principal, close
  // `env`, which the host's providers have filled, around it (ProgramHost::confine). Returns the
  // verbs it may not call (has? is false for them); nothing for a local scope, whose env is left
  // as it is.
  std::set<std::string> sandbox_env(const cvc::state_exec::environment_ptr &env,
                                    cvc::state_exec::intrinsics_context &ictx,
                                    const std::string &scope,
                                    std::shared_ptr<const cvc::state_exec::channel_policy> &keep);
  // The names the intrinsics bind, which sandbox_env leaves to the DSL (ProgramHost::core_names).
  const std::set<std::string> &core_names() { return programs_.core_names(); }
  // Why a mount whose document is `wrapper`, about to run as `who` (or, for a local `who`, as the
  // sandboxed document holding its slot at `parent_scope`), is refused before anything of it runs:
  // a host verb it may not call that its requires: says it needs, a data: entry or a scene file
  // the sandbox does not let it read. "" when it is not.
  std::string sandbox_mount_refusal(const Widget &wrapper, const ScopePrincipal &who,
                                    const std::string &parent_scope);
  // The spawn_context of an action's or a resident's context (docs/STATE_EXEC_THREADED.md 4.15): a
  // child runs in a context of its own, made from its parent's: its scheduler and host, its
  // chroot as the parent holds it (a child of a deleted chroot writes the parent's detached node),
  // its lock fields, so a child of an action gives up after the action's default, and its spawn
  // context. It runs on the pumping thread (a worker in an `any` group). The child's process
  // keeps it alive, and the child keeps the document's owner (intrinsic_spawn), so ~Impl's
  // kill_owner reaps it. `notify` is its parent's notify scope, taken on the host thread, and
  // `held` its parent's grants (ActionContext::held), and `no_programs` and `proc_grant` its
  // parent's.
  cvc::state_exec::spawn_setup spawn_child(const cvc::state_exec::intrinsics_context &parent,
                                           std::shared_ptr<const NotifyScope> notify,
                                           std::shared_ptr<const std::set<std::string>> held,
                                           bool no_programs,
                                           std::shared_ptr<const ProcGrant> proc_grant);

  // Submit a program `on:` as a process on the document's scheduler (owner-tagged, chrooted
  // to `prefix`), keeping its ActionContext alive in live_actions_. Returns immediately.
  void submit_action(const QueuedAction &action);
  // Group 0 when drain_end pumps it, or nullptr to skip: when this Runtime has submitted to it or
  // any process is live on it (whoever submitted it). Never builds it.
  cvc::state_exec::async_scheduler *scheduler_to_pump();
  cvc::state_exec::async_scheduler *seen_scheduler_ = nullptr; // the app's, once something built it
  // Whether this pump starts the next app frame (exec_pump_clock), advancing the shared clock.
  bool starts_frame();
  std::shared_ptr<exec_pump_clock> pump_clock_; // shared by the app's Runtimes; got at first pump
  std::uint64_t pumped_at_ = 0; // the clock's frame count at this Runtime's last pump
  // drain_end's pump, when no exec_pump_frame() ran since drain_begin: group 0 a bounded slice (as
  // scheduler_to_pump says), and the document's group through the app's pool.
  void pump_frame();
  // Sweep finished actions out of live_actions_ (reporting a killed one; a still-parked one
  // persists to a later frame), and the residents and children.
  void sweep_actions(cvc::state_exec::async_scheduler &sched);
  // sweep_actions where the document's processes run: its group's scheduler, else group 0's once
  // it has used it (nothing to sweep before); and (S3b) the children in its spawn groups.
  void sweep_document();
  // Reap the finished children of `children` on `on`, reporting a killed or failed one as
  // sweep_actions does a spawned program, and keep the rest (S3b: a spawn group's).
  void reap_spawned(cvc::state_exec::async_scheduler &on, std::vector<int> &children);
  // S3b (R3b F1): quit_app's first step for the spawn groups. A child is made when its spawn group
  // applies its entry, at that group's next drain, and frame groups are pumped once a frame, so an
  // entry posted after its group's pump waits for the next frame; a Quit between frames would miss
  // the child, and the owner gate cannot help (every mount shares the Runtime's owner). So each
  // spawn group's ingress is applied here, on the host thread under the group's token, and the
  // queued children exist when quit_app kills by scope. Between frames nothing pumps the frame
  // groups, and a drain steps no process: it applies what the group's next pump would apply
  // first, in the order posted. A group a pump holds is left to that pump (logged: a child queued
  // there is made there and runs on). Host thread, outside a pump; `scope` names the app.
  void apply_queued_spawns(const std::string &scope) noexcept;

  // §7.1 resident on:tick handler. tick_script_ is the author's per-frame body (empty = none).
  // ensure_tick_resident() submits ONE long-lived process (idempotent) that loops
  // (while t (begin (msg-recv "<owner>#tick") <body>)) — parking between frames; post_tick()
  // wakes it once per drain. Reaped by ~Impl's kill_owner (owner-tagged) or set_tick_program.
  std::string tick_script_;    // §7.1 on:tick body (woken every frame, coalesced)
  std::string key_script_;     // §4.6 document-level on_key body (keyboard events, via post_input)
  std::string pointer_script_; // §4.6 document-level on_pointer body (mouse events, via post_input)
  std::string signal_script_;  // document-level on_signal body (signals, via post_signal)
  // A resident's process and context, and how it has been restarted. A resident that is killed
  // (its per-step cap, a syntax error read inside it) or fails (an exception it didn't catch) is
  // reported once per reason, then restarted on a later drain: at once the first time, then after
  // 1, 2, 4 ... up to kRestartMaxDelay drains while it keeps stopping within kQuickStop drains of
  // starting. After kMaxQuickStops such stops in a row it is given up, with a warning, until its
  // program is set again.
  struct Resident {
    std::shared_ptr<ActionContext> ctx;
    int pid = -1;
    std::uint64_t started = 0;  // the drain it last started on
    int quick_stops = 0;        // stops soon after starting, in a row
    std::uint64_t retry_at = 0; // not restarted before this drain
    bool given_up = false;
    bool remote = false; // SH17c started in its application's own process, which restarts it
  };
  static constexpr std::uint64_t kQuickStop = 100;
  static constexpr int kMaxQuickStops = 8;
  static constexpr std::uint64_t kRestartMaxDelay = 64;
  std::uint64_t drains_ = 0; // drain() calls so far: the restart clock
  Resident tick_resident_, key_resident_, pointer_resident_, signal_resident_;
  // Stop a resident now (a new program, a dropped mount) and forget its restart history.
  void stop_resident(Resident &r);
  // A resident that was killed or failed: report it, reap it, and schedule its restart (or give
  // it up). A no-op for one that is running or parked.
  void retire_if_stopped(cvc::state_exec::async_scheduler &sched, Resident &r,
                         const std::string &lane, const std::string &channel);
  std::string tick_channel() const { return owner_ + "#tick"; }
  std::string key_channel() const { return owner_ + "#key"; }
  std::string pointer_channel() const { return owner_ + "#pointer"; }
  std::string signal_channel() const { return owner_ + "#signal"; }
  // Submit ONE long-lived resident wrapping `body` on `channel`, storing its context/pid in the
  // slots (idempotent — no-op if body is empty or a resident is already running). The wrapper is
  // (while t (let ((event (msg-recv "<channel>"))) <body>)): msg-recv parks the process between
  // deliveries and binds each delivered value as `event`, so an on_key/on_pointer body reads
  // (get-attr event "key") etc. (on:tick's body simply ignores `event`).
  // Not before its restart drain, nor once it has been given up.
  void ensure_resident(const std::string &channel, const std::string &body, Resident &r);
  // The same, chrooted to `chroot` with `functions` (a FunctionScope prelude) defined first: a
  // mount's tick resident. The three-argument form is the document's (prefix, doc_functions).
  void ensure_resident(const std::string &channel, const std::string &body, Resident &r,
                       const std::string &chroot, const std::string &functions);
  void ensure_tick_resident();   // submit the tick resident (woken by the coalesced post_tick)
  void post_tick();              // wake the tick resident once this drain
  // ARIADNE_CANVAS.md 13.6 a game's clock and keys: before each drain's ticks, the frame's index,
  // the seconds since the document's first tick and since the last one, at ariadne.frame.* (the
  // document's and each mount's with an on_tick:), and the keys held now at ariadne.input.keys.
  void write_frame_clock();
  uint64_t frame_index_ = 0;
  double frame_started_ = -1.0, frame_last_ = 0.0;
  std::mutex keys_held_mutex_;
  std::vector<std::string> keys_held_; // on_key:'s names, in the order pressed (post_input)
  bool keys_held_changed_ = false;
  std::string keys_held_text_ = "[]"; // what ariadne.input.keys last got
  void note_key_held(const InputEvent &ev);
  // ARIADNE_CANVAS_CV10.md 5.4 each gamepad slot's readings now as JSON ("" for none; post_pad,
  // under keys_held_mutex_), and what each scope's leaves were last written: a scope with every
  // slot empty is not in the map, so one that never takes a gamepad is never written.
  using PadTexts = std::array<std::string, Runtime::kPadSlots>;
  PadTexts pads_held_;
  std::map<std::string, PadTexts> pads_written_;
  bool window_focused_ = true; // the host's window has the system's focus (post_focus_lost)
  // Writes ariadne.input.pads.<slot> and ariadne.input.pad, beside the keys.
  void write_pads();
  void ensure_input_residents(); // submit the key + pointer residents (woken by post_input)
  // Deliver one input event: serialize it to a dict and post_message it (NO coalesce — a burst in
  // one frame must all arrive) onto the key channel (keyboard) or pointer channel (mouse), and
  // queue it for the tap when it takes that kind.
  void deliver_input(const InputEvent &ev);
  // set_event_tap: the kinds it takes (read by post_input and post_signal, on the host thread),
  // and the events queued for it until the next drain hands them over (deliver_tapped).
  std::atomic<unsigned> tap_kinds_{0};
  Runtime::EventTap tap_;
  std::mutex tapped_mutex_;
  std::vector<std::pair<std::string, cvc::state_exec::value_t>> tapped_;
  void tap(const char *kind, cvc::state_exec::value_t event) {
    std::lock_guard<std::mutex> lock(tapped_mutex_);
    tapped_.emplace_back(kind, std::move(event));
  }
  void deliver_tapped();

  // set_key_bindings. post_input (any thread) queues key downs; drain() (the host thread) rebinds
  // or runs them, so a key's action is queued like a button's.
  std::vector<KeyBinding> key_bindings_;
  cvc::state_key key_capture_; // run_key_bindings reads the capture key each frame: kept resolved
  std::atomic<bool> have_key_bindings_{false};
  std::mutex pressed_mutex_;
  std::vector<std::string> pressed_keys_;
  std::vector<std::string> pressed_pads_; // post_pad_press, for a gamepad Change
  // The Keys window waits for a key: a Change button named a binding, and the window is open (a
  // capture left over in a closed window is cleared by the next drain).
  bool key_capture_pending() const {
    return !read_or<std::string>(app, resolve_bind(prefix, kKeyCapture), "").empty() &&
           read_bool_or(app, resolve_bind(prefix, kKeysWindowOpen), 0) != 0;
  }
  void run_key_bindings();

  // forget_layout(): applied at the next render. Each window's and grid's first frame after it
  // (by its tree.<id>.geometry / .tracks / .columns path) seeds only what the document authored.
  bool forget_layout_pending = false;
  // The frame clock (Runtime::frame_clock): seconds since clock_epoch, read at each render(), or
  // the host's pinned time (set_frame_clock).
  std::chrono::steady_clock::time_point clock_epoch = std::chrono::steady_clock::now();
  std::optional<double> pinned_clock;
  double frame_t = 0.0;
  // §5.22 the tray's clock: the host's default (Runtime::set_clock), the document's `clock:`
  // (WindowsMenuPlan::clock_setting), and the time it reads (set_wall_clock; empty: the system
  // clock).
  bool clock_default = false;
  std::function<std::chrono::system_clock::time_point()> wall_clock;
  bool notify_default = true; // §5.24 set_notifications
  // §5.24 each mount's composed prefix and its name relative to the document's (its `as:`), as the
  // walk last met it: what the feed's entries are named by.
  std::map<std::string, std::string> mount_names;
  std::map<std::string, std::string> mount_functions; // each mount's functions: (prelude)
  std::string notify_source(const std::string &path) const;
  NotifyScope notify_scope(const std::string &scope) const; // on the host thread
  // §5.24 the Notifications window ("Show all..." in the bell's menu), rebuilt when the feed
  // changes, and the built-in events the bell and it raise (handled by drain, not a document).
  static constexpr const char *kNotifyEvent = "\x1F"
                                              "notify.";
  static constexpr const char *kNotifyWindowId = "_notifications";
  static constexpr const char *kBudgetWindowId = "_budgets"; // ARIADNE_SHELL.md 4.11
  Widget notify_window;
  Widget budget_window; // ARIADNE_SHELL.md 4.11 the Budgets window, made each frame it shows
  std::uint64_t notify_window_rev = ~std::uint64_t(0);
  void emit_notify_window();
  bool builtin_event(const QueuedAction &a);
  // Whether bare-name action `a` may reach what its name names (§7.5, §11.8): the Runtime's own
  // events, or a host handler (Runtime::on). Refused, it is named in a warning and, for a
  // sandboxed scope, on the feed.
  bool bare_event_allowed(const QueuedAction &a);
  void bind_notify_verbs(const std::shared_ptr<cvc::state_exec::environment> &env,
                         const NotifyScope &ns) const;
  bool windows_forgotten = false;
  std::set<std::string> laid_out;

  // §12: the active mount scope during emit. Empty stack = the document prefix; each entry is
  // a composed sub-prefix pushed when the walk enters a mounted subtree (Widget::scope) and
  // popped on exit. current_prefix() is what binds and read-lane reads resolve against.
  std::vector<std::string> scope_stack;
  const std::string &current_prefix() const {
    return scope_stack.empty() ? prefix : scope_stack.back();
  }
  // §6.6 the function scopes the walk is inside (the root's, then each mount's), parallel to
  // scope_stack, and the document's own (the root's, from set_root) for the programs no widget
  // starts: residents, key bindings, run_program. A program runs its scope's prelude first.
  std::vector<const FunctionScope *> fn_stack;
  std::string doc_functions;
  const std::string &current_functions() const {
    return fn_stack.empty() ? doc_functions : fn_stack.back()->prelude;
  }

  // §12 load: sub-prefixes whose parent-scope holes (link:) have been planted, so we wire each
  // mount's link nodes ONCE (idempotent, but findDescendant+linkTo per hole per frame is waste).
  // Cleared on a reconcile (the swapped-in tree may mount different fragments).
  std::set<std::string> wired_mounts;
  // §12 load: the state paths of every hole planted for the CURRENT tree. On a reconcile these
  // are torn down (clearLink) BEFORE the new tree re-wires — otherwise a fragment re-mounted at
  // the same sub-prefix (same `as`) would inherit the previous tree's grants it was never given,
  // defeating default-deny (a hole node persists in cvc::state; clearing wired_mounts alone only
  // re-plants, never removes).
  std::vector<std::string> planted_holes;
  // Plant the transparent link-node holes for a mount: for each, a node at <sub_prefix>.<name>
  // links to `target` resolved against the mount's PARENT scope (leading '/' = app root).
  void wire_holes(const std::string &parent_prefix, const std::string &sub_prefix,
                  const std::vector<LinkHole> &links);

  // §12 load: sub-prefixes whose mounted fragment's init: has already run. Init is a ONE-SHOT
  // seed, so unlike wired_mounts this is NOT cleared on a reconcile — the fragment's init runs
  // once when the mount first appears, never re-running when the tree is rebuilt.
  std::set<std::string> ran_inits;
  // Run a mounted fragment's init: once at its sub-prefix (chrooted there by run_init); any error
  // is surfaced as a one-time runtime warning rather than thrown into the frame.
  // `fns`: its scope's functions, run ahead of `script` (FunctionScope::prelude).
  void run_mount_init(const std::string &sub_prefix, const std::string &fns,
                      const std::string &script);

  // §12 load: a mounted fragment's on_tick: — one resident per mount sub-prefix, chrooted there
  // with the mount's functions, on its own channel, woken by post_tick like the document's. Started
  // as the mount is first drawn (after its init:), so a module in a closed tab starts when the tab
  // opens; it then runs whether or not the mount is drawn, until a reconcile drops it
  // (drop_mount_ticks) or the Runtime goes (kill_owner: it carries owner_). A repeated mount's
  // instance also stops when its repeat's count drops below it (sweep_repeated_ticks).
  struct MountTick {
    std::string body;      // the on_tick: body
    std::string functions; // and the mount's prelude, defined before its loop
    std::string channel;
    Resident resident;
    const Widget *repeat = nullptr; // the outermost repeat: template it was emitted under, if any
    int instance = -1;              // and that repeat's instance index
    std::string key;                // ... and its key (a child's name under repeat: {children:})
  };
  std::map<std::string, MountTick> mount_ticks_; // by sub-prefix
  // The outermost repeat: template being emitted and the instance index (a template in `root`,
  // whose address holds until the next reconcile; an inner one is copied per frame).
  const Widget *emitting_repeat_ = nullptr;
  int emitting_instance_ = -1;
  std::string emitting_key_; // and its key
  // §12 a repeated mount's instances, made once from its template (in `root`, whose address holds
  // until the next reconcile, which clears them) rather than copied each frame: an instance is a
  // whole loaded document, and its copy each frame cost as much as drawing it. By key, so under
  // repeat: {children: key} an instance stays itself as its siblings come and go; one whose key
  // is gone is dropped (begin_repeat).
  std::map<std::pair<const Widget *, std::string>, Widget> mount_instances_;
  // §3 a repeat's instances this frame: `count` of them, and under repeat: {children: key} the
  // children's names, in name order (a count's keys are its indices).
  struct RepeatInstances {
    int count = 0;
    bool keyed = false;
    std::vector<std::string> keys;
    InstanceTokens tokens(int i) const {
      std::string idx = std::to_string(i);
      return {idx, keyed ? keys[static_cast<std::size_t>(i)] : idx};
    }
    bool has(int index, const std::string &key) const {
      return keyed ? std::binary_search(keys.begin(), keys.end(), key) : index < count;
    }
  };
  // `w`'s instances, its count or its key worked out in the current scope (a key's children are
  // read at `scope` when it is given).
  RepeatInstances eval_repeat(const Widget &w, const std::string *scope = nullptr);
  // §5.25 a mount's `name:`, worked out in the current scope: a key's value, or an expression's;
  // "" when it has none or it comes out empty.
  std::string mount_name_of(const std::string &spec) {
    if (spec.empty())
      return {};
    return is_expr(spec) ? eval_text(spec) : read_string(app, resolve(spec));
  }
  void ensure_mount_tick(const std::string &sub_prefix, const Widget &w);
  // On a reconcile: stop every mount tick the new tree does not have at the same sub-prefix with
  // the same program (a repeated mount's restart at their next frame).
  void drop_mount_ticks();
  // A repeat of `tmpl` made `live` this frame: stop the ticks of the ones it no longer has (past
  // its count, or a child no longer there), and drop those mounts' instances.
  void sweep_repeated_ticks(const Widget *tmpl, const RepeatInstances &live);

  // Resolve a widget bind path to an absolute cvc::state path. Delegates to the
  // shared rule (bind.h) so widget binds and scene `visible:` binds collide on the
  // same key for the same relative path — against the active mount scope (§12).
  std::string resolve(const std::string &bind) const { return resolve_at(current_prefix(), bind); }
  // A document's bind written at `scope`, as resolve_bind makes it, except that a sandboxed
  // document's app-root key ('/...') stays in its own scope (ARIADNE_SHELL.md 4.12): it names the
  // node its programs reach by the same key (their chroot's "/..." child), never the shell's. The
  // refusal is posted once.
  std::string resolve_at(const std::string &scope, const std::string &bind) const {
    if (bind.empty() || bind[0] != '/' || scope.empty())
      return resolve_bind(scope, bind);
    const ScopePrincipal who = scope_principal(app, scope);
    if (who.local())
      return resolve_bind(scope, bind);
    sandbox_notify(app, scope, "Refused " + sandbox_root_refusal(who.principal, bind, "bind"));
    return scope + cvc::state::SEPARATOR + bind;
  }

  // Lazily build the read-lane engine (a UI with no reactive fields pays nothing), then point
  // it at the active mount scope so a mounted fragment's predicates read its own sub-prefix,
  // matching where its binds resolve. Every reactive helper goes through here.
  ReactiveEngine &ensure_reactive() {
    if (!reactive) {
      // A grant token holds per mount: the walk's scope is the one the engine reads.
      reactive = std::make_unique<ReactiveEngine>(app, prefix, [this](const std::string &n) {
        return is_grant_token(n) ? grant_holds(current_prefix(), n) : has(n);
      });
      for (const auto &[name, fn] : read_functions)
        reactive->bind_read_function(name, fn);
      reactive->begin_frame(reactive_budget); // made mid-frame: this frame's budget is the host's
    }
    reactive->set_root_path(app, current_prefix());
    reactive->set_event(menu_event ? &menu_event->dict : nullptr); // §5.30 inside a menu's items
    return *reactive;
  }

  void enqueue(const std::string &event) {
    if (!event.empty()) {
      queued_events.push_back({event, current_prefix()}); // capture the mount scope for a program
      queued_events.back().functions = current_functions(); // and its functions
      if (menu_event) // §5.30 a right-click menu's item: its program gets the menu's `event`
        queued_events.back().event_values = menu_event->fields;
    }
  }

  // §5.30 right-click menus. Each open menu's `event`, taken when it opened and kept while it
  // stays open, by the menu's instance key, with the walk that last drew it (one no walk drew is
  // closed, and goes); the menu whose items the walk is emitting, whose event their visible_when:
  // reads and the programs they run get; the host's pick in the main view (set_main_view_pick).
  struct MenuEvent {
    std::vector<std::pair<std::string, cvc::state_exec::value_t>> fields;
    cvc::state_exec::value_t dict;
    std::uint64_t walk = 0;
  };
  std::unordered_map<std::string, MenuEvent> menu_events; // nodes stay put (menu_event points in)
  const MenuEvent *menu_event = nullptr;
  std::uint64_t walk_no = 0;
  Runtime::ContextPick main_view_pick;
  // `extra`: fields of the menu's own after the standard ones (a table's row, a tree's node).
  MenuEvent context_event(const Widget &w, ContextMenuOver over, const ContextMenuOpen &o,
                          const Runtime::ContextPick &pick, const EventValues &extra = {}) const;
  void emit_context_menu(const Widget &w, ContextMenuOver over, const Runtime::ContextPick &pick,
                         const EventValues &extra = {});
  std::string context_id(const Widget &w) const { return "ctx:" + item_id(w); }
  // Enqueue a handler whose program gets an `event` dict of these values (a table's row, a tree's
  // node).
  void enqueue_values(const std::string &event, EventValues values) {
    if (!event.empty()) {
      queued_events.push_back({event, current_prefix()});
      queued_events.back().functions = current_functions();
      queued_events.back().event_values = std::move(values);
    }
  }
  // Kind::Table / Kind::Tree: where each instance's Shift range starts (selection_click's anchor),
  // by its instance key.
  std::unordered_map<std::string, std::string> select_anchors;
  // A table's rows this frame, when they select, activate or have a menu (begin_table): each row's
  // key, the selection, and the row a menu was asked for on (-1 none).
  struct TableRowsLive {
    std::vector<std::string> keys;
    std::vector<std::string> selected;
    std::unordered_set<std::string> selected_set;
    std::string selection_path;
    std::string anchor_key; // select_anchors' key
    bool menu = false;      // the table has a context menu (an area around its grid)
    int menu_row = -1;
  };
  // One row of such a table (Op::TableRows): begin_table_row, and what the user did to it.
  void table_row(TableRowsLive &live, const Widget &w, int row);
  // A table row's `event` fields: `row` (its index, -1 none) and `key` (what names it).
  static EventValues table_row_fields(const TableRowsLive &live, int row) {
    namespace se = cvc::state_exec;
    const bool ok = row >= 0 && row < static_cast<int>(live.keys.size());
    EventValues f;
    f.emplace_back("row", se::value_t(static_cast<int64_t>(ok ? row : -1)));
    f.emplace_back("key", se::value_t(ok ? live.keys[static_cast<std::size_t>(row)] : ""));
    return f;
  }
  // Kind::Tree: drawn (emit_tree), and its context menu after it.
  bool emit_tree_widget(const Widget &w, bool dis); // true: its menu is on the walk
  // §4.6: enqueue a widget POINTER handler carrying its event data (a program gets an `event`
  // dict).
  void enqueue_event(const std::string &event, float x, float y, float dx, float dy, int button) {
    if (!event.empty()) {
      queued_events.push_back({event, current_prefix(), true, x, y, dx, dy, button});
      queued_events.back().functions = current_functions();
    }
  }
  // As enqueue_fields, but only the latest for `key` (a message field's draft path) waits for the
  // drain (on_change: a burst of keys between two drains runs it once, with the draft as it is).
  void enqueue_latest(const std::string &key, const std::string &event,
                      std::vector<std::pair<std::string, std::string>> fields) {
    if (event.empty())
      return;
    for (QueuedAction &q : queued_events)
      if (q.coalesce == key && q.event == event) {
        q.event_fields = std::move(fields);
        return;
      }
    enqueue_fields(event, std::move(fields));
    queued_events.back().coalesce = key;
  }
  // Enqueue a heatmap's handler: its program gets the cell as `event` (row, col and v as numbers,
  // v nil for a cell with no value; text, row_label and col_label; mark 1 or 0).
  void enqueue_cell(const std::string &event, const HeatmapCellEvent &cell) {
    if (event.empty())
      return;
    namespace se = cvc::state_exec;
    enqueue_fields(
        event, {{"text", cell.text}, {"row_label", cell.row_label}, {"col_label", cell.col_label}});
    std::vector<std::pair<std::string, se::value_t>> &v = queued_events.back().event_values;
    v.emplace_back("row", se::value_t(static_cast<int64_t>(cell.row)));
    v.emplace_back("col", se::value_t(static_cast<int64_t>(cell.col)));
    v.emplace_back("v", cell.has_value ? se::value_t(cell.v) : se::value_t());
    v.emplace_back("mark", se::value_t(static_cast<int64_t>(cell.mark ? 1 : 0)));
  }
  // Enqueue a canvas's handler: its program gets the pointer as `event` (ARIADNE_CANVAS.md 3.7):
  // x, y, dx, dy and button as every widget's; cx, cy, dcx, dcy, lx and ly in canvas units; shape,
  // parents (a list, innermost first), index, link and href.
  void enqueue_canvas(const std::string &event, const CanvasPointerEvent &p) {
    if (event.empty())
      return;
    namespace se = cvc::state_exec;
    enqueue_fields(event, {{"shape", p.shape}, {"href", p.href}});
    std::vector<std::pair<std::string, se::value_t>> &v = queued_events.back().event_values;
    v.emplace_back("x", se::value_t(static_cast<double>(p.x)));
    v.emplace_back("y", se::value_t(static_cast<double>(p.y)));
    v.emplace_back("dx", se::value_t(static_cast<double>(p.dx)));
    v.emplace_back("dy", se::value_t(static_cast<double>(p.dy)));
    v.emplace_back("button", se::value_t(static_cast<int64_t>(p.button)));
    v.emplace_back("cx", se::value_t(p.cx));
    v.emplace_back("cy", se::value_t(p.cy));
    v.emplace_back("dcx", se::value_t(p.dcx));
    v.emplace_back("dcy", se::value_t(p.dcy));
    v.emplace_back("lx", se::value_t(p.lx));
    v.emplace_back("ly", se::value_t(p.ly));
    std::vector<se::value_t> parents;
    parents.reserve(p.parents.size());
    for (const std::string &g : p.parents)
      parents.emplace_back(g);
    v.emplace_back("parents", se::make_list(std::move(parents)));
    v.emplace_back("index", se::value_t(static_cast<int64_t>(p.index)));
    v.emplace_back("link", se::value_t(static_cast<int64_t>(p.link)));
  }
  // Enqueue a handler whose program gets an `event` dict of FIELDS (strings).
  void enqueue_fields(const std::string &event,
                      std::vector<std::pair<std::string, std::string>> fields) {
    if (!event.empty()) {
      queued_events.push_back({event, current_prefix()});
      queued_events.back().functions = current_functions();
      queued_events.back().event_fields = std::move(fields);
    }
  }
  // As enqueue_fields, in the document's own scope (its prefix and functions) wherever the walk
  // is, as the programs no widget owns run (a scene node's on_pick:, on_key:).
  void enqueue_document_fields(const std::string &event,
                               std::vector<std::pair<std::string, std::string>> fields) {
    if (!event.empty()) {
      queued_events.push_back({event, prefix});
      queued_events.back().functions = doc_functions;
      queued_events.back().event_fields = std::move(fields);
    }
  }

  // The walk. Nothing in it recurses: a container's children, and what the container does after
  // them (its end_*s, pop_ids and scope pops, in the order a recursive walk did them), go on walk_,
  // a work stack on the heap, and run_walk steps it until it is back where it started. So a
  // document nested any depth draws in the same native stack (ariadne_deep_nesting_test runs it on
  // a 256 KiB one). The begin_* and emit_* below that take a widget start its work and return: what
  // is left of it is on walk_, for the run_walk they were called under.
  struct WalkFrame {
    enum class Op : std::uint8_t {
      Children,    // emit_children: `w`'s children (context_items, when `items`) from `next`
      Cells,       // a grid's children from `next`, each instance a cell (emit_container)
      Instances,   // a repeat's instances from `next` (begin_repeat), as cells when `cell`
      TableRows,   // a table's cells from `next`, row after row, `count` rows (begin_table)
      Container,   // emit_container after the children: end_grid and its writes, the scope pops
      Node,        // emit_node after a container's children, by w->kind and `stage`
      ContextMenu, // emit_context_menu after its items
      Then,        // `then`, run once the work above it is done
    };
    Op op = Op::Then;
    std::uint8_t stage = 0;
    bool items = false;     // Children: the context menu's items
    bool cell = false;      // Instances: as a grid's cells
    bool outermost = false; // Instances: the outermost repeat (emitting_repeat_ is its template)
    bool open_item = false; // Instances, TableRows: an instance's (a row's) id and instance_path
                            // entry are pushed
    bool scoped = false;    // Container: a mount pushed its scope
    bool fns = false;       // Container: and its functions
    bool grid = false;      // Container: begin_grid opened one
    bool dis = false;       // Node: begin_disabled is open
    bool flag = false;      // Node: Window open, Menu merges the Windows menu, Group inner click
    bool backdrop = false;  // Node: a backdrop is open (Window, Group)
    bool item = false;      // Node(Group): an item group is open
    std::size_t next = 0;   // Children, Cells, Instances, TableRows: the next index
    int count = 0; // Instances, TableRows: how many; Node(Group): clicks_fired before its children
    std::size_t columns = 0; // TableRows: how many columns this frame (its own, or from state)
    const Widget *w = nullptr;
    std::unique_ptr<std::optional<Widget>> inst; // Instances, TableRows: the instance drawn now
    std::vector<std::string> keys;    // Instances: the children's names (repeat: {children: key})
    std::string path, path2;          // Container: tracks, columns; Node(Window): its open path
    std::string fit_path;             // Container: a table that fills its window, tree.<id>.fit
    const MenuEvent *outer = nullptr; // ContextMenu: the menu event it took the place of
    // Children: these in place of w's children (what a contributes: adds, ARIADNE_SHELL.md 4.7)
    const std::vector<Widget> *list = nullptr;
    std::function<void()> then;
    // TableRows, and Node(Table): its rows' selection this frame (null when they do not select,
    // activate or have a menu).
    std::shared_ptr<TableRowsLive> rows;
  };
  std::vector<WalkFrame> walk_;
  void push_then(std::function<void()> then);
  template <class Start> void run_walk(Start &&start);
  void step_walk();
  void leave_node(WalkFrame &f);
  void emit_node_tail(const Widget &w, bool dis, bool inner_click);
  // §10.2 `text` as the last item's tooltip, with the widget's options (`tooltip:` as a map)
  // resolved for this frame: its colours read, its picture published. None: the text alone.
  void emit_tooltip(const Widget &w, const std::string &text);

  void emit(const Widget &w);       // repeat + visibility gates (§4), then emit_node (runs a walk)
  void begin_emit(const Widget &w); // as emit, on the walk running now
  void emit_node(const Widget &w);  // draw the widget assuming it is visible (on the walk)
  // §3 repetition: each instance of `w`, once (i == -1) for a plain widget, or N times (i=0..N-1,
  // `{i}` substituted) for a `repeat` template: drawn by begin_emit, or as a grid's cells.
  void begin_repeat(const Widget &w, bool cell);
  void begin_cells(const Widget &c); // a grid's child: its instances, each in a cell
  // Kind::Table: its grid, its header row, then its rows on the walk (Op::TableRows). False when
  // nothing of it is drawn (no columns, or the grid did not open).
  bool begin_table(const Widget &w, bool dis);
  // A grid's identity (emit_container, begin_table): its id:, else its label, else its place.
  std::string grid_id(const Widget &w) const;
  // §11.4 a grid's persisted track sizes at `path` (none on a forget_layout()'s first frame).
  std::vector<float> persisted_sizes(const std::string &path);
  // Out of emit_node, so its frame (the stack one step of the walk takes) stays small:
  void emit_mounts(const Widget &w);      // ARIADNE_SHELL.md 4.2 a mounts: slot's mounts
  bool menu_item_action(const Widget &w); // a menu item, its label an expression or not
  // ARIADNE_SHELL.md 4.7 (SH19c) a binding of the document's, or of a mount between it and
  // `target`, has `key`: the key is theirs and never reaches the application at `target`.
  bool key_bound_above(const std::string &target, const std::string &key) const;
  // ARIADNE_SHELL.md 4.9 how a menu item's icon: draws this frame: the picture it names, the icon
  // of its set that fits the backend's menu line, or for a set with none its label's first letter.
  MenuItemLook menu_look(const Widget &w, const std::string &shown);
  void emit_children(const Widget &w);
  void emit_container(const Widget &w); // lay children out per w.layout (§3.0.3b)
  void render();

  // §5.9 the built-in Windows menu: a checkable item per window, bound to its tree.<id>.open, so
  // a closed window can be opened again. Worked out once per tree (plan_windows_menu, when a new
  // root is swapped in) and drawn at most once a frame.
  struct WindowsMenuPlan {
    bool on = true; // a `windows_menu: false` turns it off
    std::string title = "Windows";
    bool placed = false; // the document's menubar places it itself (a windows_menu entry)
    bool has_menubar = false;
    bool any_closable = false;
    // The menubar already has a menu of this title (fem_gallery.ari's own "Windows"): the items go
    // at the end of that one, after a separator, rather than in a second menu of the same name.
    bool merged = false;
    // The windows no menu item of the document already toggles: title, resolved open-state and
    // raise paths.
    struct Item {
      std::string title, open_path, raise_path;
      // Listed only while this key is "1": a mount's scene window (ARIADNE_SHELL.md 4.3), at
      // <sub>.ariadne.scene, which only a host that drew its scene sets. Elsewhere (ari's
      // terminals, a scene adapter that draws no mounted scene) the window never shows.
      std::string when_path;
    };
    std::vector<Item> items;
    // The windows a `repeat:` makes (conference_roster's per-peer cameras): their template in
    // `root` and the scope it resolves in. How many there are changes, so each frame's menu lists
    // that frame's instances, each under its own title.
    std::vector<std::pair<const Widget *, std::string>> repeated;
    // The windows in a repeated mount (`repeat:` on a load:, nicotina's client per site; #1683's
    // comment): the mount's template, the scope it sits in, and its windows, each with the scope
    // inside an instance it resolves in ("" the instance's own, includes.<as> a static load:'s).
    struct MountWindows {
      const Widget *mount = nullptr;
      std::string scope;
      std::vector<std::pair<const Widget *, std::string>> windows;
    };
    std::vector<MountWindows> repeated_mounts;
    std::set<std::string> toggled; // the open-state paths a menu item of the document toggles
    // §5.22 the tray's clock: the document's `clock:` (-1 none, 0 off, 1 on), and whether a
    // `- clock` entry in a menubar places it (else it goes last, at the bar's right end).
    int clock_setting = -1;
    bool clock_placed = false;
    // §5.24 the tray's bell: the document's `notifications:` and whether `- bell` places it.
    int bell_setting = -1;
    bool bell_placed = false;
    bool bell_always = false; // `notifications: always`: shown with an empty feed too
    // §5.25 the loaded documents with a menubar of their own, in tree order: each is one menu of
    // the outer bar, its bar is not drawn where it is, and its tray icons join the outer tray.
    struct App {
      const Widget *mount = nullptr;
      const Widget *bar = nullptr;
      std::string name;  // its meta.name, else its mount id
      std::string scope; // its composed prefix
      const FunctionScope *functions = nullptr;
      // A repeated mount (`repeat:`): its template, and the scope the template sits in. Its
      // instances are worked out each frame (plan_frame_apps), one application each.
      const Widget *repeat = nullptr;
      std::string parent_scope;
      // The load: node's `name:` (Widget::app_name_bind), worked out each frame in parent_scope:
      // when not empty, the application's name (an instance's, `{i}` filled in).
      std::string name_bind;
      // ARIADNE_SHELL.md 4.9 (SH19) the application it sits in, as an index into frame_apps (-1
      // for none): its menu is drawn in that one's, not in the bar. Worked out each frame.
      int parent = -1;
    };
    std::vector<App> apps;
    // ARIADNE_SHELL.md 4.9 (SH19) where the applications' menus go, the document's `app_menus:`:
    // the bar (today's), none, or the menu of the bar titled app_menus_title; and whether the
    // document's bar has that menu (else one is made for them, after the bar's menus).
    enum class AppMenus { Bar, None, InMenu } app_menus = AppMenus::Bar;
    std::string app_menus_title;
    bool app_menus_host = false;
    // ARIADNE_SHELL.md 4.7, 4.14 the mounts whose contributes: adds something, in tree order (a
    // mounts: entry's after its slot), each with its composed prefix and the prefix of the document
    // that loads it: app_settings: draws their pages, SH9 their menus and right-click menus.
    struct Contributor {
      const Widget *mount = nullptr;
      std::string scope;
      std::string parent_scope;
    };
    std::vector<Contributor> contributors;
  };
  WindowsMenuPlan windows_menu;
  int menubar_depth = 0;           // > 0 while a menubar's items are being drawn
  int menu_depth = 0;              // > 0 while a menu's items are being drawn
  bool windows_menu_drawn = false; // this frame
  // §5.25 the applications (loaded documents with a menubar): drawn once a frame, in the first bar
  // that is the document's own; the ones the user quit (by prefix), kept for the run.
  bool apps_drawn = false;
  // ARIADNE_SHELL.md 4.9 (SH19) the applications an app_menu: row has placed this frame
  std::set<std::size_t> apps_placed_;
  void emit_hosted_apps(); // the ones not placed, in the menu that holds them
  // The first of the document's bars this frame has been drawn: the clock and the bell were its.
  bool first_bar_drawn = false;
  // This frame's applications: the plan's, with each repeated one expanded into its instances
  // (their bars per-instance copies, kept here for the frame).
  std::vector<WindowsMenuPlan::App> frame_apps;
  std::deque<Widget> frame_app_bars;
  void plan_frame_apps();
  bool is_app_scope(const std::string &scope) const;
  std::set<std::string> quit_apps;
  int app_menu_depth = 0; // > 0 while an application's menu is being drawn
  void emit_app_menus();
  // ARIADNE_SHELL.md 4.9 (SH19) the running applications whose parent is `parent` (-1: the
  // top-level ones), in frame order, and their menus pushed on the walk in that order.
  std::vector<std::size_t> app_children(int parent) const;
  void push_app_menus(int parent);
  // frame_apps[k]'s menu, titled `title` ("" its name) with `row`'s icon (an app_menu: row's, else
  // none): its entries, its nested applications, ...
  void app_menu(std::size_t k, const std::string &title = std::string(),
                const Widget *row = nullptr);
  void emit_app_bar(const Widget &bar); // ... its bar's entries, its role: app menu's spliced in
  void app_commands(const WindowsMenuPlan::App &a); // ... and its commands, then its end
  std::string app_path_name(std::size_t k) const;   // "nicotina › tx.wtf"
  // The innermost application whose scope holds `scope` (its frame_apps index), or -1.
  int innermost_app(const std::string &scope) const;

  // ---- what a document adds to the one that loads it: contributes: (ARIADNE_SHELL.md 4.7) ----
  // One part of a menu a contributes: adds: its items, drawn in its document's scope with its
  // functions, under its name ("" for the document's own, alone).
  struct Contribution {
    const std::vector<Widget> *items = nullptr;
    std::string scope;
    const FunctionScope *functions = nullptr;
    std::string name;
  };
  // Made with the plan: the root's own contributed menus its bars have not got (each an empty menu
  // its own items fill, drawn after its first bar's menus), the titles of the menus straight in its
  // bars, and each contributing mount's menus as menus, by its scope, for its own application menu
  // (a title its parent has not got, or all of them without extend.menubar).
  std::vector<Widget> root_contributed_menus_;
  std::set<std::string> root_bar_menus_;
  std::set<std::string> root_bar_menu_ids_; // SH19c
  std::map<std::string, std::vector<Widget>> own_contributed_menus_;
  bool contributed_menus_drawn = false; // this frame
  void emit_root_contributed_menus();
  std::string contributor_name(const WindowsMenuPlan::Contributor &c) const;
  bool contributes_now(const std::string &scope, const char *token) const; // running, granted
  // What joins the top-level menu `title` drawn in the current scope, and the right-click menu
  // over `w` (`over`), in order: the document's own (alone), then each granted mount's.
  // ARIADNE_SHELL.md 4.7 (SH19c) ... and, for a menu with an id, what is added by that id
  std::vector<Contribution> menu_contributions(const std::string &title,
                                               const std::string &id = std::string()) const;
  std::vector<Contribution> context_contributions(const Widget &w, ContextMenuOver over) const;
  // Whether the right-click menu over `w` opens: it has items, of its own or added to it.
  bool context_menu_shown(const Widget &w, ContextMenuOver over) const;
  // On the walk: each part, under a separator (when anything is above it) and its name.
  void emit_contributions(std::vector<Contribution> parts, bool after_items);
  bool parent_has_menu(const std::string &parent, const std::string &title,
                       const std::string &id = std::string()) const;
  std::vector<const Widget *> own_menus_for(const WindowsMenuPlan::App &a) const;
  void push_menus(const std::vector<const Widget *> &menus); // on the walk, in order
  void quit_app(const std::string &scope);
  void restart_app(const std::string &scope);
  bool app_running(const std::string &scope) const;
  // The applications mirrored into the state tree under the document's prefix, as the feed
  // mirrors itself to notify.* (docs/roadmap/ARIADNE_SHELL.md 4.9): ariadne.apps.<key>.{name,
  // scope, running}, and ariadne.name, the document's own meta.name, for a Processes view to read.
  // What was last written, so a frame writes only what changed.
  struct MirroredApp {
    std::string name, scope, principal;
    std::string parent; // ARIADNE_SHELL.md 4.9 (SH19) its parent application's key, "" for none
    bool running = true;
    std::string asked, grants; // ARIADNE_SHELL.md 4.9 comma-separated grant tokens
    // ARIADNE_SHELL.md 4.14 whether it holds the main window, and its request's state there:
    // asked, allowed, or "".
    bool front = false;
    std::string main_view;
    bool attention = false; // ARIADNE_SHELL_SH20.md F2 it waits for the focus
    // ARIADNE_SHELL_SH18b.md 2 its request to change the main window's look: asked (a question
    // waits), allowed, refused (the user did not allow it), or "".
    std::string main_window;
  };
  std::map<std::string, MirroredApp> mirrored_apps;
  std::string mirrored_name;
  bool mirrored_mounted_ = false; // ariadne.mounted written for the document
  void mirror_apps();

  // ---- on-demand mounts (docs/roadmap/ARIADNE_SHELL.md 4.2, 4.11; docs/ARIADNE.md §6.8) ----
  // The host's loader (AppRuntime's, which keeps the loader itself free of state): a mounts:
  // entry's document, parsed as a load: of it would be, its requires: checked against this host.
  Runtime::MountLoader mount_loader_;
  // ARIADNE_SHELL.md 4.13 (SH16) told as each entry opens, so what it kept goes back first.
  std::function<void(const Runtime::KeptApp &)> app_opening_;
  std::function<void(const Runtime::MountEvent &)> mount_hook_; // #1683 the host's relay pool
  // One child of a mounts: slot's key, by its sub-prefix (<the slot's scope>.includes.<as>).
  // ARIADNE_SHELL_SH17.md 4.3, 4.5 (SH17c) an out-of-process application's programs: what the
  // shell has told its process (sandbox_programs.h) and waits for from it. Made as the application
  // opens in its process, gone with the process or the application. Until the process holds the
  // mount's replica (`open`), what it would send waits in `queued`, so the subtree's snapshot
  // comes first.
  struct ProgramLink {
    std::shared_ptr<SandboxProcess> process;
    bool open = false;
    std::vector<cvc::state_exec::value_t> queued;
    // Each scope's description as last sent (its CBOR, to send it again only when it changes),
    // the host verbs offered there (an action's and init:'s), and its functions: (version, text).
    std::map<std::string, std::string> described;
    std::map<std::string, std::set<std::string>> offered;
    // What a description depends on that changes (its principal, its verbs, what its mount holds,
    // the names bound), as last worked out, and when: worked out again when that changes, and at
    // least once a second for the rest (the host's capabilities).
    std::map<std::string, std::pair<std::string, std::chrono::steady_clock::time_point>> signs;
    std::map<std::string, std::pair<std::int64_t, std::string>> defined;
    std::int64_t versions = 0, starts = 0;
    // The programs started there, by start id, until it says each ended.
    struct Pending {
      std::string kind, scope, script;
      std::function<void(const std::string &)> done;
      bool signal = false; // a handler of a signal passed on to it (SH7): finish_signals waits
    };
    std::map<std::int64_t, Pending> pending;
    // Its init:'s start, until it ends or 5 s pass: its windows wait as starting (4.3).
    std::int64_t init_id = 0;
    std::chrono::steady_clock::time_point init_since{};
    // The calls its programs made, each run here as a process of the shell's, by that pid.
    SandboxCallGate gate;
    struct Call {
      std::int64_t id = 0;
      std::string verb;
      std::shared_ptr<ProgramContext> ctx;
      std::vector<std::string> files; // the picked files it names (file-forget lets one go)
    };
    std::map<int, Call> calls;
    // SH17d-5 its rasters, painted there and shown here (sandbox_rasters.h): made at its first
    // raster message once a scope offered it the raster verbs as its own, under the slot that
    // takes its messages; gone with it, and their streams with it.
    bool rasters_offered = false;
    std::unique_ptr<SandboxRasterRelays> rasters;
    // SH17c-3 the picked files it was given (handles, file:N): the only ones its calls may name,
    // let go when the process stops (4.5).
    std::set<std::string> files;
    std::int64_t frame = 0;
    std::map<std::string, Runtime::MountBudget> budgets; // as last sent, by mount scope
    std::map<std::string, std::uint64_t> bytes; // its processes' memory, by mount, its last ack's
  };
  // ARIADNE_SHELL_SH17.md 4.14 (SH17f) a running application moving out of this process into one
  // of its own. `starting`: its new process starts, and it keeps running here until that answers.
  // `trying`: each frame its family (every process of it here) is frozen and checked, and thawed
  // again when it is not eligible, for kMoveTrySeconds. `sent`: its snapshot went to the process,
  // and the family stays frozen here until the process answers (kMoveAckSeconds); what is started
  // under it meanwhile waits (held). On the answer it runs there; on a refusal it runs on here.
  struct MoveOut {
    enum class Phase { starting, trying, sent } phase = Phase::starting;
    std::int64_t id = 0;
    bool by_setting = false; // the setting turned on, not the menu: given up, not tried again
    std::shared_ptr<SandboxProcess> process;
    std::shared_ptr<const ProcessesSpec> processes;
    std::unique_ptr<SandboxReplica> replica; // sent: its state, then its programs
    std::unique_ptr<ProgramLink> link;
    std::chrono::steady_clock::time_point first{}; // the first try, for kMoveTrySeconds
    std::chrono::steady_clock::time_point since{}; // sent: the snapshot, for kMoveAckSeconds
    std::string why;                               // trying: the last refusal
    std::vector<int> pids;                         // sent: the family, frozen here
    std::vector<std::string> key_roots;            // ... its channel keys
    std::unordered_map<std::string, std::size_t> carried;
    // sent: what each member parked on a channel waited for at the snapshot. A frozen receiver
    // still takes a delivery, which its copy there never sees: one taken voids the try.
    std::map<int, std::string> parked;
    std::vector<QueuedAction> held;
  };
  struct MountSlot {
    std::string slot_key;     // the slot's state key, resolved: the entry is <slot_key>.<as>
    std::string parent_scope; // the scope the slot sits in
    std::string as;
    std::string uri; // as the entry gives it
    // 4.13 (SH16) what it is kept under: who it runs as and its URI made absolute, as it opened.
    std::string keep_principal, keep_uri;
    std::vector<std::pair<std::string, std::string>> args;
    bool catalog = false;            // the entry's catalog flag as it opened (4.12)
    std::string canonical;           // where its bytes came from
    std::string principal;           // local, file:<dir> or remote:<origin> (4.12)
    std::string name;                // its application name
    std::unique_ptr<Widget> wrapper; // the mount, as expand_load builds a load:'s; null: refused
    std::string refused;             // why it is not mounted ("" when it is)
    std::vector<std::string> sources;
    std::map<std::string, std::int64_t> stamps;
    bool stale = false; // a source changed: parse it again
    std::shared_ptr<cvc::state_exec::frame_account> account;
    Runtime::MountBudget budget;
    double held_since = -1.0; // the frame clock since which it has been held every frame; -1 not
    bool noticed = false;     // the notice for this stretch at its limit was posted
    bool by_memory = false;   // its memory, not its time, is what holds it
    std::uint64_t opened = 0; // ARIADNE_SHELL.md 4.14 its place in the order the entries opened
    // ARIADNE_SHELL_SH17.md 4.2 its place in the order the entries were asked for (the entry seen,
    // or its process started again), whenever its process answers; whether the walk has drawn it
    // since, and the backend ids of its windows that have a place among the others (opens_behind).
    std::uint64_t asked = 0;
    bool drawn = false;
    std::set<std::string> placed;
    // ARIADNE_SHELL.md 4.5, 4.6 the entry's own grants (picked from the slot's; has_grants: it
    // names any) and argv (has_argv: it has one), as the entry gave them when it opened.
    bool has_grants = false;
    std::vector<std::string> grants;
    bool has_argv = false;
    std::vector<std::string> argv;
    // 4.12 the network origins it holds beyond its principal's (SH11's net_origins).
    std::vector<std::string> net_origins;
    std::vector<TestSpec> tests;                    // its tests: (ari test --mounted)
    std::map<std::string, InputScript> test_inputs; // ... their scripted input (§13)
    std::vector<std::string> warnings;              // what its last parse warned
    // 4.5 asking the user: what its slot puts to the user (picked by the entry, as it opened) and
    // what of it the user had allowed then; what it asks for that has no answer yet, and the
    // required ones among those, which hold it back (status asking, no wrapper) until answered.
    std::set<std::string> asked_tokens, opened_allowed;
    std::vector<std::string> asking, waiting;
    // 4.12 (SH13) a link its document is fetched from: still on its way (asked for again each
    // reconcile), and where it came from (<entry>.source.*).
    bool pending = false;
    MountSource source;
    // 4.12 (SH14) a sandboxed document in a slot with opening:: who asked to open it (the entry's
    // requested_by and from, a request.open's), its badge, and the sheet that holds it back until
    // the user answers (sheet.uri "" when none is up). SH9's ask dialog leaves such an entry to it.
    bool opening = false;
    std::string requested_by, requested_from;
    std::string badge;
    struct Sheet {
      std::string uri;               // the entry's URI it asks for ("" when no sheet is up)
      std::string name, description; // the document's own words (its meta:)
      std::vector<std::string> tokens, verbs; // what it asks for beyond the sandbox, unanswered
      std::set<std::string> required;         // ... the ones it does not open without (tokens and
                                              // verb:<name>)
      std::vector<std::string> origins;       // net.origin's, in words
      std::uint64_t bytes = 0;
      bool trustable = false; // signed: Always trust this publisher is offered
      std::string trust_key;  // where the slot's opening: keeps trusted publishers
      std::string publisher, signer, signature;
    } sheet;
    // ARIADNE_SHELL_SH17.md 4.2, 4.8 (SH17a) a top-level application from a file or the network
    // whose slot's processes: setting runs it in a process of its own: that sandbox process (null
    // while it runs none), the slot's processes: (its limit, read as each process starts), and
    // why its process stopped it (status stopped) until it is opened again. `holding`: opened
    // again after Quit or Restart, it stays quit until its new process answers. `responding` and
    // `hang_notice`: the last reading, and the notice it posted when it stopped answering.
    bool own_process = false;
    bool awaiting_hello = false; // its first process is starting: it opens once that answers
    std::shared_ptr<SandboxProcess> process;
    // SH17b its state across that process's pipe, while the process runs and it is open; and
    // whether it is "not isolated": it asked for a process this shell cannot start (SH17-Q9: it
    // runs here), or its process is one the OS does not confine (4.7: every one until SH17e).
    std::unique_ptr<SandboxReplica> replica;
    // SH17d its data, decoded in that process: the route the data store sends its requests to.
    std::shared_ptr<SandboxDecodeRoute> decodes;
    // SH17d-7b its players' media, decoded in that process: the route its players' feeds ask.
    std::shared_ptr<SandboxPlayerRoute> players;
    bool not_isolated = false;
    // SH17e-6 its slot refuses a document that would run not isolated: checked again at its
    // process's Hello, when that process says whether the OS confines it.
    bool refuse_unconfined = false;
    std::shared_ptr<const ProcessesSpec> processes;
    std::string stopped;
    bool holding = false;
    bool responding = true;
    std::uint64_t hang_notice = 0;
    // SH17c its programs, which run in that process (ProgramLink).
    std::unique_ptr<ProgramLink> link;
    // SH17f moving it out while it runs here (MoveOut); and, after the setting moved it in vain,
    // that it is not tried again until the setting goes off and on.
    std::unique_ptr<MoveOut> move;
    bool move_given_up = false;
  };
  std::map<std::string, MountSlot> mount_slots_;
  // ARIADNE_SHELL_SH17.md 4.2 (SH17a) the sandbox processes' launcher, made at the first one with
  // set_sandbox_options's options; its destructor closes every process it started.
  SandboxOptions sandbox_options_;
  std::unique_ptr<SandboxLauncher> sandboxes_;
  // SH17d-4b (4.6) the decode-only process the Launcher's and the Apps menu's icons are decoded
  // in, made at the first icon sent apart (icons_apart), its route the image cache's apart route.
  std::shared_ptr<SandboxDecodeOnly> decode_only_;
  bool icons_apart(const std::string &scope);
  struct Processes {
    bool own = false;
    bool refuse_unconfined = false;
    int max = kSandboxMaxDefault;
  };
  Processes processes_of(const ProcessesSpec &spec, const std::string &scope) const;
  // SH17e-6 why a document started now would run not isolated before its process answers: this
  // shell starts no process, or the platform confines none ("" when it may start one).
  std::string unconfined_why() const;
  bool wants_own_process(const MountSlot &slot, const Widget &w) const;
  std::string start_sandbox(MountSlot &slot); // "" started, else why not
  // SH17d the launcher every sandbox process starts from (an open's, a move's), made at the first.
  SandboxLauncher &sandbox_launcher();
  // SH17d `p` was refused as from another build and its launcher now starts its fallback: true
  // when its start is to be tried once more (the shell says why, once).
  bool falls_back(const SandboxProcess &p);
  // SH17d its slot's decode and player routes, made the first time, given its slot's process.
  void route_decodes(MountSlot &slot);
  // 4.7 its process answered: "not isolated" unless the OS confines that process.
  void note_confinement(const std::string &sub, MountSlot &slot);
  void open_or_start(MountSlot &slot, const Widget &w);
  void stop_sandboxed(const std::string &sub, MountSlot &slot, const std::string &why);
  void watch_sandboxes();
  // SH17b the replica of each running out-of-process application: made and opened once its process
  // runs and it is open, gone once either ends; what its gate holds it to; the child's writes
  // applied at the drain's start, the shell's sent at its end.
  void sync_replica(const std::string &sub, MountSlot &slot);
  void feed_replica(const std::string &sub, MountSlot &slot);
  void apply_sandboxes();
  void pump_sandboxes();
  // ARIADNE_SHELL_SH17.md 4.14 (SH17f) moving a running application out (MoveOut): whether it
  // can be (a top-level application from a file or the network, running here, in a shell that
  // starts sandbox processes); its start, from its menu or its setting; each frame's step (from
  // watch_sandboxes); one try at its family; the end either way. move_holds: whether `scope` is
  // under an application whose family is frozen for its move (its starts and ticks wait).
  bool can_move_out(const std::string &sub) const;
  void begin_move(const std::string &sub, MountSlot &slot, bool by_setting);
  void move_if_wanted(const std::string &sub, MountSlot &slot, const Widget &w);
  void step_moves();
  std::string try_move(const std::string &sub, MountSlot &slot);
  void finish_move(const std::string &sub, MountSlot &slot);
  // `why` by value: it may be the move's own (MoveOut::why), which they destroy.
  void roll_back_move(const std::string &sub, MountSlot &slot, std::string why);
  void restart_move(const std::string &sub, MountSlot &slot, std::string why);
  bool move_holds(const std::string &scope) const;
  bool hold_for_move(const QueuedAction &action);
  void feed_move_replica(const std::string &sub, MountSlot &slot);
  std::int64_t move_ids_ = 0;
  // ARIADNE_SHELL_SH17.md 4.3-4.5 (SH17c) an out-of-process application's programs. Each program
  // the shell would start under it goes to its process as a start (start_remote), after its scope's
  // description and its functions; each frame a tick, and its budget when it changes; what its
  // programs send comes back each frame (take_programs): its calls go through the call gate and
  // run here (run_call), answered once they end (answer_calls); its ends, acks and ps rows.
  // The link of the out-of-process application `scope` is under, and its scope (`sub`). Null
  // with `held` set when `scope` is under one whose process is not running now (starting again,
  // closing, quit): its programs wait or are dropped, and never run in this process.
  ProgramLink *link_for(const std::string &scope, std::string *sub = nullptr, bool *held = nullptr);
  void link_send(ProgramLink &l, cvc::state_exec::value_t msg);
  void sync_link(const std::string &sub, MountSlot &slot);
  void describe_scope(ProgramLink &l, const std::string &scope);
  std::int64_t start_remote(ProgramLink &l, const std::string &kind, const std::string &scope,
                            const std::string &functions, const std::string &source,
                            std::vector<std::pair<std::string, cvc::state_exec::value_t>> fields,
                            std::function<void(const std::string &)> done = {});
  // The budgets of the mounts under `scope`'s application (its own and its nested ones'), each
  // sent when it changed (ARIADNE_SHELL.md 4.11).
  void send_budgets(ProgramLink &l, const std::string &scope);
  void take_programs();
  void run_call(const std::string &sub, MountSlot &slot, const cvc::state_exec::value_t &msg);
  void answer_calls(MountSlot &slot);
  void pump_programs();
  // 4.4 its processes as its process last pushed them (ps rows), for the shell's own (ps),
  // (inspect) and (kill): shared with the programs, which may outlive the Runtime.
  struct RemoteProcesses {
    std::mutex m;
    struct App {
      std::vector<cvc::state_exec::value_t> rows;
      std::weak_ptr<SandboxProcess> process;
    };
    std::map<std::string, App> apps; // by the application's scope
  };
  std::shared_ptr<RemoteProcesses> remote_ = std::make_shared<RemoteProcesses>();
  void bind_remote_processes(const cvc::state_exec::environment_ptr &env) const;
  // ARIADNE_SHELL.md 4.3 (SH3): the mounts that carry a scene or datasets, as
  // plan_windows_menu last walked the tree: each load: and each open mounts: entry, with what its
  // world does in the background (Runtime::scene_mounts).
  struct ScenePlan {
    std::string scope, name, parent_scope;
    std::shared_ptr<const MountScene> scene;
    std::string entry;                      // a mounts: entry's key (<slot key>.<as>); "" a load:
    std::shared_ptr<const MountsSpec> spec; // ... and its slot's
    // A load: under repeat:: its instances, counted each frame in parent_scope, are each a mount
    // of their own at their instance's scope (scope is ""). Not an application the main view shows.
    const Widget *repeat = nullptr;
    // Its functions (§6.6), for its main canvas's handlers (ARIADNE_CANVAS.md 5.2).
    const FunctionScope *functions = nullptr;
  };
  std::vector<ScenePlan> scene_plan_;
  // The mounts of this tree whose datasets are bound: a load:'s as emit_container first draws
  // it, a mounts: entry's as open_mount opens it.
  std::set<std::string> data_bound_;
  // A mount's data: at its sub-prefix (<sub>.data.<name>), each started as a document's is.
  void bind_mount_data(const std::string &sub, const MountScene &ms);
  // §12 each mount's directory (Widget::base_dir) by sub-prefix, as this runtime last gave it to
  // the app's data store (DataStore::set_base), where its programs' data-load and data-generate
  // find it. note_mount_base gives it a mount's (or forgets it: ""), before its init: runs.
  std::map<std::string, std::string> mount_bases_;
  void note_mount_base(const std::string &sub, const std::string &dir);
  // The slots in the tree, each with the scope it sits in, as plan_windows_menu last walked it
  // (into the open mounts too, for theirs).
  std::vector<std::pair<const Widget *, std::string>> mounts_widgets_;
  // The document's own first slot's key, which (app-open)/(app-close) write: set with the tree
  // (set_root) and by each reconcile, read by the verbs when they are called, on any thread.
  // Shared, so a program that outlives the Runtime still reads valid memory.
  struct SlotKey {
    std::mutex m;
    std::string key;
    void set(const std::string &k) {
      std::lock_guard<std::mutex> lock(m);
      key = k;
    }
    std::string get() {
      std::lock_guard<std::mutex> lock(m);
      return key;
    }
  };
  std::shared_ptr<SlotKey> doc_slot_ = std::make_shared<SlotKey>();
  double mounts_measured_at_ = -1.0; // the frame clock their memory and holds were last read at
  // 4.11/4.12 (SH12) the frame clock a sandboxed mount's state was last weighed at, once a second.
  double mount_state_weighed_at_ = -1.0;
  std::map<std::string, std::uint64_t> mount_state_bytes_; // by sub-prefix
  double mounts_mirrored_at_ = -1.0; // ... and their budgets mirrored at
  static constexpr double kMountHeldNotice = 3.0; // seconds held at the limit before the notice
  static constexpr int kMaxOpenMounts = 256;      // as a document's load: total (kMaxMounts)
  static constexpr int kMaxMountDepth = 32;
  void reconcile_mounts(); // render: open, close, parse again; plans the windows menu after
  bool reconcile_mounts_once();
  void open_mount(MountSlot &slot, const Widget &w);
  // 4.13 (SH16) what the application at `sub` keeps across runs; its pages' keys when `pages`.
  Runtime::KeptApp kept_app(const std::string &sub, const MountSlot &slot, bool pages) const;
  void close_mount(const std::string &sub_prefix, bool forget_init);
  void refuse_mount(MountSlot &slot, const std::string &why);
  void publish_mount_status(const MountSlot &slot);
  // What the loader is asked for an entry: its URI, args, grants and argv (4.2, 4.5, 4.6).
  MountRequest mount_request(const MountSlot &slot, const MountsSpec &spec) const;
  std::vector<std::string> mount_list(const std::vector<std::string> &literal,
                                      const std::string &bind, const std::string &scope) const;
  std::string mount_norm(const std::string &uri, const std::string &base) const;
  std::string mount_principal(const Widget &w, const std::string &scope, const std::string &uri,
                              const std::string &canonical, bool catalog) const;
  Runtime::MountBudget mount_budget(const MountSlot &slot) const;
  void apply_mount_budget(MountSlot &slot);
  // §7.5 the caps an action in `scope` runs under: its outer document's, as below.
  ActionCaps action_caps(const std::string &scope) const;
  void measure_mounts(); // their memory, their time held at the limit, the notice, the mirror
  void emit_budget_window();
  // ---- application settings (docs/roadmap/ARIADNE_SHELL.md 4.14; docs/ARIADNE.md §5.31) ----
  // The main window behind every window: the document's main_window: read once a frame and handed
  // to the backend (emit_main_window), its picture resolved through the cache and the players as
  // a background:'s is.
  void emit_main_window();
  std::string main_window_picture(const MainWindow &mw);
  // ARIADNE_SHELL_SH18b.md 9.2 the scope the look's private source of `kind` (image or video) is
  // fetched in: the document's (`prefix`), unless the look names the principal it is fetched as
  // (<kind>.fetched_as: the application's that set it). That principal is recorded at the look's
  // own `<key>.<kind>`, where no program runs, as a mount's is at its scope, and that scope is
  // returned: so the application's own store is used even after it closes, and after a restart.
  // Recorded and cleared as the look changes, not each frame. `why`: why its network could not
  // be had ("" when it could). Frame thread.
  std::string look_fetch_scope(const std::string &kind, std::string &why);
  // ... and what it recorded for `kind` ("": every kind) cleared, once the main window no longer
  // fetches it (another kind shown, no credential, a colour); with the Runtime too.
  void drop_look_fetch(const std::string &kind);
  struct LookFetch {
    std::string scope;                // where it is recorded ("" nowhere)
    std::optional<ScopePrincipal> as; // what was asked to be recorded there
    std::string why;                  // why it was refused ("" when it was recorded)
  };
  std::map<std::string, LookFetch> look_fetch_; // by kind
  // What the user gave each key this run (Runtime::note_user_value): a text field's committed
  // edit, or what the saved settings brought back. Frame thread.
  std::map<std::string, std::string> user_values;
  // 4.14 how the main window's picture or video is doing, mirrored to ariadne.main_window.status
  // ("", loading, ready, failed) and .error, so the Settings page can say why one does not show.
  void main_window_status(const std::string &status, const std::string &error);
  MainWindow main_look(std::vector<std::string> *warns);
  std::string front_path() const; // the document's front: key, resolved ("" without one)
  // An application that quits or closes leaves the main window: the default comes back.
  void release_front(const std::string &sub);
  // Each frame, whether each application holds request.main_view, for its requests to read.
  void refresh_view_grants();
  // ARIADNE_SHELL_SH18b.md each frame: who holds request.main_window, the questions that no longer
  // stand taken away, the looks granted written (one a second for each application), and the
  // refusals warned. The frame is the one writer of an application's look.
  void refresh_look_gate();
  void write_look(MainViewGate &g, const std::string &sub, MainViewGate::LookAsk &a);
  // The dialog that asks the user for an application's look (in SH9's asking window), and its
  // answers: Allow, Don't allow, the notice's click; and Put back.
  bool emit_look_ask();
  void answer_look(const std::string &sub, const std::string &how);
  // The look an application asks for, as the user would have it: their look with its leaves.
  MainWindow asked_look(const MainViewGate &g, const MainViewGate::LookAsk &a) const;
  // The user changed `path` with a widget: a leaf of the main window's look makes the look theirs
  // again (no application set it: set_by, previous.* and the notice saying it changed go).
  // look_key_ is the look's key as the frame last resolved it, read on the drawing thread.
  void user_wrote(const std::string &path);
  std::string look_key_;
  // The pages the running applications add (app_settings:), each drawn in its own scope.
  void emit_app_settings(const Widget &w);
  // The override gate's state (MainViewGate), shared, so a program that outlives the Runtime
  // still reads valid memory.
  using ViewGate = MainViewGate;
  std::shared_ptr<ViewGate> view_gate_ = std::make_shared<ViewGate>();
  // ---- opening documents from files and the network (docs/roadmap/ARIADNE_SHELL.md 4.12, SH14) --
  // A slot's opening: settings as they stand when an entry opens: the literal block's fields under
  // what its bind: subtree holds, and the publishers the user trusts.
  struct TrustedPublisher {
    std::string publisher, key;
    std::set<std::string> asks; // what it was trusted with: tokens, and host verbs as verb:<name>
  };
  struct Opening {
    bool on = false; // the slot has opening:
    std::string key; // its bind:, resolved ("" for a literal block)
    std::string open = "any";
    bool ask = false;
    bool refuse_unsigned = false;
    std::vector<TrustedPublisher> trusted;
  };
  Opening opening_of(const MountsSpec &spec, const std::string &scope) const;
  // Whether an entry opening as `principal` in a slot with `spec` goes by its opening: (a
  // sandboxed one in a slot that has one).
  static bool uses_opening(const MountsSpec &spec, const std::string &principal);
  // An entry opened by its slot's opening:, once its document is read and before any of it runs:
  // true when it was refused (unsigned, and the shell refuses those) or is held back, by the sheet
  // (what it asks for beyond the sandbox, or every document while the shell asks first) or to be
  // opened again with what a trusted publisher was trusted with. False: it opens now.
  bool open_by_opening(MountSlot &slot, const MountsSpec &spec, const MountResult &r,
                       const std::string &sub);
  std::string sheet_badge(const MountSlot &slot) const; // its origin and how far it is trusted
  void set_badge(const std::string &sub, MountSlot &slot); // the slot's badge, and badges_
  void emit_sheet_window();
  bool sheet_answered(const std::string &sub, const MountSlot &slot) const;
  void answer_sheet(const std::string &sub, const std::string &how);
  // The consent ask: an entry's answers keep the URI the user let open (Allow, Open without them).
  std::string consent_of(const std::string &sub) const;
  Widget sheet_window_;
  std::string sheet_shown_; // the sub-prefix the sheet was last drawn for (raised when it changes)
  bool ask_shown_ = false;  // 4.5 an ask (SH9's, or SH18b's look) was drawn last frame
  // SH20 F0 whom the ask was last raised for ("look:<sub>" for SH18b's): raised, with the focus, as
  // a new application starts asking, as the sheet is.
  std::string ask_raised_for_;
  void raise_ask_for(const std::string &who) {
    if (ask_raised_for_ == who)
      return;
    ask_raised_for_ = who;
    write<std::string>(app, resolve_bind(prefix, std::string("tree.") + kAskWindowId + ".raise"),
                       "1");
  }
  // A sheet or prompt the user is answering: the sheet, an ask, a §5.32 dialog, the file picker or
  // a document's modal window. While one shows, an application a request brings to the front is
  // raised behind it, and the keys stay where they are (transfix/libcvc#2029).
  bool prompt_showing() const;
  // The raise keys (tree.<id>.raise) written for that: the next frame draws each of their windows
  // with Backend::raise_next_window, without the focus, and clears the rest.
  std::set<std::string> raise_behind_;
  // The badge of each open sandboxed application of a slot with opening:, by sub-prefix: its window
  // titles and its menu carry it (4.12).
  std::map<std::string, std::string> badges_;
  std::string window_badge() const; // for the window the walk is drawing: " [<badge>]" or ""
  // request.open: the gate the verbs read and the requests they leave (OpenGate), and the host's
  // prober for what a link names (Runtime::set_link_prober).
  std::shared_ptr<OpenGate> open_gate_ = std::make_shared<OpenGate>();
  Runtime::LinkProber link_prober_;
  void refresh_open_gate();                  // each frame: who may ask, and where their requests go
  void pump_open_requests();                 // each frame: answer what the verbs asked
  void note_input(const std::string &scope); // an action of the user's ran in `scope`
  std::string request_slot(const std::string &sub) const;
  void bind_open_verbs(const cvc::state_exec::environment_ptr &env,
                       cvc::state_exec::async_host &host, const std::string &scope) const;
  std::uint64_t mounts_opened_ = 0; // 4.14 each mounts: entry's place in the order they opened
  std::uint64_t mounts_asked_ = 0;  // SH17.md 4.2 ... and in the order they were asked for
  MountSlot *slot_around(const std::string &scope); // the innermost open mounts: entry, or null
  std::vector<std::string> opens_behind(const std::string &id, const std::string &backend_id,
                                        bool keeps_front);
  std::string main_shown_written;   // 4.14 the kind last mirrored to ariadne.main_window.shows

  // ---- the look (docs/roadmap/ARIADNE_THEMES.md section 4) ----
  struct Appearance {
    std::string system;         // set_system_appearance: dark, light, or "" (the host can't tell)
    std::string override_theme; // set_appearance_override (--appearance): "" for the user's
    std::optional<UiThemeFolders> folders;     // set_ui_theme_folders; the defaults until then
    std::optional<UiThemeCatalogue> catalogue; // read when first needed (4.3, 7.3)
    bool dirty = true;                         // resolve again at the next frame
    const AppearanceSpec *spec = nullptr;      // the root's block it was last resolved for
    std::string bound;                         // its subtree's absolute key, "" for none
    std::uint64_t gen = 0;                     // that subtree's write generation then
    // The theme in use, on its bases (4.1: read again when a file of it changes), by what named it.
    std::string theme_key;
    UiThemeRead theme;
    std::vector<std::pair<std::string, std::string>> stamps; // its files' paths and stamps
    std::chrono::steady_clock::time_point stamps_checked{};
    std::optional<UiLook> look;                 // the look last handed to the backend
    std::map<std::string, std::string> written; // each mirrored leaf's text as last written
  } appearance_;
  void update_appearance();
  const UiThemeCatalogue &ui_catalogue();
  UiThemeRead ui_theme_named(const std::string &want, bool from_user, const std::string &base);
  void mirror_appearance(const std::string &leaf, const std::string &text);
  std::string main_status_written, main_error_written; // and .status, .error (main_window_status)
  // 4.14 the main view's frame rate (the main window's fps leaf): measured on the frame clock
  // every frame, drawn and mirrored to ariadne.main_window.fps while the leaf is on.
  FrameRateMeter frame_rate_;
  std::string frame_rate_written_; // the value last mirrored, "" while off
  void emit_frame_rate();

  // ---- the main view: an application's scene in it (docs/roadmap/ARIADNE_SHELL.md 4.4, SH6) ----
  // The front application's sub-prefix while it can be shown (Runtime::front_scope), and while the
  // host draws it there (front_scene: its <sub>.ariadne.scene is "main").
  std::string front_scope() const;
  std::string front_scene() const;
  // ARIADNE_CANVAS.md 5.2 the front application while it has a main canvas, which the main view
  // shows in place of its scene ("" for none), and its plan entry (null for none); front_shown is
  // what the main view shows of an application: that one, else front_scene's (ARIADNE_SHELL_SH20.md
  // 5.2: the one seam where the focus rules ask it).
  std::string front_canvas() const;
  const ScenePlan *main_canvas_plan(const std::string &sub) const;
  std::string front_shown() const {
    const std::string c = front_canvas();
    return c.empty() ? front_scene() : c;
  }
  // Each frame, with the gate's mutex held: which applications the main view can show (the
  // gate's showable and unshowable), a front: that names one it cannot sent back, said why, and
  // the view: main of what opened since put in front.
  void settle_front(ViewGate &g);
  // A load:'s view: main and a mounts: entry's `view`, already applied: a load:'s once (by its
  // sub-prefix, so a hot reload leaves it where the user put it), an entry's by the value its key
  // held last (a change is a request; the Runtime writes the key back as the application moves).
  std::set<std::string> load_views_applied_;
  std::map<std::string, std::string> entry_views_;
  // Escape held for a second sends the application in front back to its window, whatever anything
  // binds (post_input): whether it is down, since when (the frame clock; -1 until the next render
  // reads it), and whether this hold has sent one back.
  bool escape_down_ = false;
  double escape_since_ = -1.0;
  bool escape_fired_ = false;
  static constexpr double kEscapeHold = 1.0;
  void escape_hold(); // render: a hold long enough sends the front application back
  // A press on the main view (not one the host's UI took, over no window) and a press the host's
  // UI took are recorded by their serials (SH20 F3): the focus, the pointer and the Settings' scene
  // go to the front application (or the document's) for the first, the later of the two winning.
  void note_main_view_input(const InputEvent &ev, std::uint64_t serial);
  // ARIADNE_CANVAS.md 5.1 the pointer over no window, for the main window's canvas, in
  // post_input's units: where it is and whether it is over no window, the press over no window
  // held (its button, where it went down, whether it went past a click), and what happened since
  // the last frame (main_canvas_event takes those).
  struct MainPointer {
    bool over = false;
    float x = 0.0f, y = 0.0f;
    bool down = false;
    int button = 0;
    float x0 = 0.0f, y0 = 0.0f;
    bool moved = false;
    bool started = false, ended = false, clicked = false;
  } main_pointer_;
  CanvasEvent main_canvas_event(const std::array<float, 4> &area);
  // The main window's canvas as a canvas: widget: the block's own (its handlers), with the look's
  // leaves (bind, view, fit, y_up) put in; made again when either changes. What the pointer was
  // over last frame, for the main view's right-click menu.
  Widget main_canvas_w_;
  const Widget *main_canvas_from_ = nullptr;
  MainWindow main_canvas_look_;
  CanvasEmitted main_canvas_got_;
  // The document's own (`plan` null), or the front application's (5.2): its spec, and its handlers
  // run in its scope with its functions.
  void emit_main_canvas(MainWindowDraw &d, const ScenePlan *plan = nullptr);
  // The scene arigl's Settings act on (ariadne.scene_focus): the application whose window last
  // took the focus, when its scene is drawn, or the main view's (the front application's, ""
  // the document's) when the main view was last clicked. Opening a menu moves neither.
  std::string scene_focus_;
  bool mount_scene_drawn(const std::string &sub) const; // its <sub>.ariadne.scene is 1 or main
  std::shared_ptr<cvc::state_exec::frame_account> account_for(const std::string &scope) const;
  void bind_mount_verbs(const cvc::state_exec::environment_ptr &env,
                        const std::string &scope) const;
  bool is_mounts_app(const std::string &scope) const { return mount_slots_.count(scope) != 0; }

  // ---- asks and grants: what a mount holds, its input, signals and command line
  // (docs/roadmap/ARIADNE_SHELL.md 4.5, 4.6) ----
  // The static load:s' mounts as the walk last met them, by sub-prefix, and what each holds (null:
  // a wrapper built without grants, which holds the defaults). The mounts: slots' are on their
  // wrappers. Cleared with the tree.
  std::map<std::string, std::shared_ptr<const MountGrants>> load_grants_;
  // The static mounts whose command line and key defaults are published (publish_command_line,
  // once each since the tree was set, before their init:).
  std::set<std::string> prepared_mounts_;
  MountGrants default_mount_grants_ = hold_grants(default_grant_set(), {});
  // The mount at sub-prefix `sub` (a mounts: slot's open one, or a static load: the walk met):
  // what it holds, or null when there is none there.
  const MountGrants *grants_of(const std::string &sub) const;
  // The innermost mount `scope` is in, its sub-prefix; "" for the document's own scope.
  std::string app_of(const std::string &scope) const;
  // What a program at `scope` holds: its mount's tokens (null: the document's own scope).
  std::shared_ptr<const std::set<std::string>> held_at(const std::string &scope) const;
  // Whether `scope` is inside a load no mount was registered for: deeper in "includes" than the
  // mount app_of finds (an instance of a repeated load:, which plan_windows_menu does not list).
  // held_at can't say what it holds, so the proc-* verbs fail closed there (ARIADNE_STDIO.md 5.10).
  bool unregistered_load(const std::string &scope) const;
  // The lines the proc.run grant of the mount `scope` is under covers (ARIADNE_STDIO.md 5.10), or
  // null: none, or the outermost document's own scope. Host thread (make_action_context).
  std::shared_ptr<const ProcGrant> proc_grant_at(const std::string &scope) const;
  // Whether grant token `name` holds at `scope` (the read lane's has?).
  bool grant_holds(const std::string &scope, const std::string &name) const {
    const std::string sub = app_of(scope);
    if (sub.empty())
      return held_alone(name);
    const MountGrants *g = grants_of(sub);
    return g && g->holds(name) && (name != kRequestOpen || !request_slot(sub).empty());
  }
  // ARIADNE_SHELL.md 4.12 (SH15) request.open holds only where there is a mounts: slot around the
  // holder to open a document in: nicotina on its own holds it from its own document, which grants
  // any token as the outermost one, and has none. Its (has? "request.open") is false there, as it
  // is with no grant, so it copies a link rather than asking (app-open raises, naming the token).
  static constexpr const char *kRequestOpen = "request.open";
  // ... before the user withdrew any of it (Permissions...): its wrapper's.
  const MountGrants *base_grants_of(const std::string &sub) const;
  // 4.5 the user's answers for the application at `sub`, kept for the run under
  // <prefix>.ariadne.grants.<key> (key as ariadne.apps names it): allowed and denied, each a
  // comma-separated list of tokens, and remember (the dialog's Remember, which SH16 saves).
  // Allowed: a token its slot asks the user for is granted. Denied: one asked for is not, and one
  // it holds is withdrawn.
  struct Answers {
    std::set<std::string> allowed, denied;
  };
  std::string grants_key(const std::string &sub) const; // ariadne.grants.<key>, under prefix
  Answers answers(const std::string &sub) const;
  void answer(const std::string &sub, const std::vector<std::string> &tokens, bool allow);
  GrantSet slot_grant_set(const MountSlot &slot, const MountsSpec &spec) const; // picked
  bool asks_answered(const std::string &sub, const MountSlot &slot) const;      // open it again
  // What each application holds with what the user withdrew taken off, by sub-prefix (grants_of
  // answers from it): the tokens, the grants they came off (kept alive, compared by address) and
  // what is left. Made each frame from the answers (refresh_withdrawals).
  struct Withdrawn {
    std::set<std::string> off;
    std::shared_ptr<const MountGrants> keep;
    const MountGrants *base = nullptr;
    std::shared_ptr<const MountGrants> grants;
  };
  std::map<std::string, Withdrawn> withdrawn_;
  void refresh_withdrawals();
  // The dialog that puts a slot's asked tokens to the user, and each application's Permissions...
  // window (runtime-drawn, so every backend has them).
  static constexpr const char *kAskWindowId = "_grants_ask";
  static constexpr const char *kPermissionsWindowId = "_permissions";
  // 4.12 (SH14) the sheet's window, and how a host verb it asks for is kept with the answers
  // (verb:<name>, beside the grant tokens).
  static constexpr const char *kSheetWindowId = "_opening_sheet";
  static constexpr const char *kVerbAsk = "verb:";
  Widget ask_window_, permissions_window_;
  void emit_ask_window();
  void emit_permissions_window();
  // 4.8 each document's shares: by its scope (the root's at prefix, a mount's at its sub-prefix),
  // as the plan last met them, and the host.settings.<name> holes planted in each mount, by its
  // sub-prefix: planted afresh whenever what it holds or what is shared changes, so a withdrawn
  // access.settings takes them away at the next frame.
  std::map<std::string, std::shared_ptr<const Shares>> shares_of_;
  struct SettingsHole {
    std::string name, target;
    bool writable = false;
    bool operator==(const SettingsHole &) const = default;
  };
  std::map<std::string, std::vector<SettingsHole>> settings_holes_;
  void sync_settings_holes(const std::string &parent, const std::string &sub);
  void clear_settings_holes(const std::string &under); // every mount's under `under` ("" all)
  // 4.6 publish a mount's command line at its sub-prefix, before its init: runs.
  void publish_command_line(const std::string &sub, const Widget &wrapper);
  // The keyboard focus (ARIADNE_SHELL_SH20.md, spec §6.1): the focused application (a mount's
  // sub-prefix, "" the document) that keys go to, when it holds delegate.keys, and where the focus
  // is: on the main view, on a window, or on no window (F1's application with no window open).
  std::string focused_app_;
  enum class FocusOn { Main, Window, None };
  FocusOn focus_on_ = FocusOn::Main;
  // A window as the focus rules know it: its backend id (empty until it is drawn), its raise key,
  // its application (focus_app_of: "" the document's), and its own mount (app_of, its innermost
  // mount's sub-prefix), whose scene arigl's Settings follow when the window takes the focus.
  struct FocusWin {
    std::string backend_id, raise_path, app, own;
    std::uint64_t asked = 0; // its mounts: application's MountSlot::asked, 0 for none
  };
  std::optional<FocusWin> focus_window_; // the window the Runtime treats as focused (Window only)
  // F4 the focus history, most recent first (at most kFocusHistory): windows by their raise key,
  // the main view with the application that had the focus there, and an application holding the
  // focus on no window. A window first drawn enters at the tail.
  struct FocusEntry {
    FocusOn on = FocusOn::Main;
    FocusWin win; // on Window: the window; else win.app is the application
  };
  // F4 most recently focused first; it starts with the main view, for no application, which has
  // the focus at start (a window drawn and never focused comes after it).
  std::deque<FocusEntry> focus_history_{FocusEntry{}};
  static constexpr std::size_t kFocusHistory = 32;
  void push_focus(const FocusEntry &e, bool tail = false);
  // The windows drawn this frame, and in the last whole frame, by backend id; this frame's focused
  // window as the backend reported it, and last frame's.
  std::map<std::string, FocusWin> frame_windows_, last_frame_windows_;
  std::optional<FocusWin> frame_reported_, last_reported_;
  bool fullscreen_frame_ = false; // §5.13 this frame's walk was the fullscreen view's
  int focus_wait_frames_ = 0;     // F4a frames the focused window's raise has waited to be drawn
  // F5 the user's act kept while a modal prompt shows, applied when the last one closes: the main
  // view for an application, an application's windows, or a window raised.
  struct PendingAct {
    enum class Kind { Nothing, Main, App, Window } kind = Kind::Nothing;
    std::string what; // the sub-prefix, or the raise key
  };
  PendingAct pending_;
  bool modal_was_ = false; // a modal prompt showed at the last end_frame_focus
  std::map<std::string, std::string> modal_raise_; // a modal window's modal_top_ id: its raise key
  // F1, F2 the front as follow_front last saw it, and the gate's serial then.
  std::string last_front_;
  std::uint64_t last_front_serial_ = 0;
  std::set<std::string> attention_; // F2 the applications waiting for the focus
  // F2 the raise keys the Runtime wrote (exempt), each with the frames it has waited to be drawn.
  std::map<std::string, int> runtime_raises_;
  std::vector<std::string> activations_; // F1 an entry's view: window, for end_frame_focus
  bool main_view_told_ = false;          // this end_frame_focus told the backend: no window
  // F2, F3 the user's input in the order it was posted: a serial for each key-down and press, the
  // newest press on the main view (unmarked, over no window), the newest on a window or the host's
  // UI, the newest press on the main view handled, and the serial the last end_frame_focus saw.
  std::atomic<std::uint64_t> input_serial_{0};
  std::uint64_t last_main_press_ = 0, last_ui_press_ = 0, main_press_handled_ = 0;
  std::uint64_t frame_serial_ = 0;
  std::map<std::string, std::uint64_t> opened_serial_; // F2 (c) input_serial_ as each opened
  std::map<std::string, double> input_at_;             // F2 (b) its own input, on the frame clock
  // F7 the main view's camera takes keys (main_view_has_keys, read from VTK's observer), and the
  // list each ticking mount was last written (ariadne.input.keys).
  std::atomic<bool> main_keys_{true};
  std::map<std::string, std::string> mount_keys_text_;
  std::map<std::string, std::string> focused_written_; // F8 ariadne.focused, by document scope
  std::string focus_on_written_;
  std::string modal_owner() const; // F5 the document of the top modal: window ("" the document's)
  void activate_main(const std::string &sub);
  int activate_app(const std::string &sub);
  bool may_take_focus(const std::string &sub) const;
  // The application a scope's windows count for as the focus moves: app_of's, but a load: with no
  // menubar: of its own (§5.25) and no delegate.keys is a module, part of the application (or
  // document) that loads it. One that holds delegate.keys is its own, so keys go to it while it has
  // the focus (ARIADNE_SHELL.md 4.6).
  std::string focus_app_of(const std::string &scope) const;
  // F2's application for a scope: the nearest that has a menu to mark (a mounts: entry, a load:
  // with a menubar:, or the document). Its input, whether it may take the focus, and its attention
  // mark: a load: with no menubar:, keys or not, is part of the application that loads it here.
  std::string attention_app_of(const std::string &scope) const;
  std::set<std::string> load_components_; // load:s with no menubar: and no delegate.keys
  std::set<std::string> load_unlisted_;   // load:s with no menubar:, keys or not
  bool fullscreen_was_ = false;           // F4 the frame before this one was the fullscreen view's
  void pass_focus_on(const std::string &gone, bool quit);
  void follow_front();
  bool takes_keys_now(const std::string &sub) const;
  // CV10 5.4 whether a scope gets the gamepads' readings: a mount as it gets keys (F7); the
  // document itself, which holds every token, while no application has the focus.
  bool takes_pads_now(const std::string &scope) const;
  bool app_has_window(const std::string &sub) const;
  bool drawn_last(const std::string &raise_path) const; // the window drew in the last whole frame
  void take_focus_window(const FocusWin &w); // F4 a window of the history (or kept) gets it
  void lift_prompt_over();                   // F0 the sheet or the ask back over the windows
  bool is_prompt_raise(const std::string &raise_path) const; // the sheet's or the ask's raise key
  void forget_focus_of(const std::string &sub);
  void write_focus_leaves();
  // ARIADNE_SHELL.md 4.9 (SH19) application `scope`'s open windows raised, as its Bring to front
  // does; the focus is activate_app's. `behind` (4.12): behind the sheet or prompt showing, which
  // the same frame raises again over them (a backend with Capabilities::raise_behind). How many of
  // its windows it raised; `last`, the raise key of the last one.
  int bring_to_front(const std::string &scope, bool behind, std::string *last = nullptr);
  // This frame's, as the walk meets them, and the last whole frame's: the scope of the focused
  // window, of the window the pointer is over, of the text field that holds the keyboard.
  std::optional<std::string> frame_focus_, frame_hover_, frame_keyboard_;
  std::optional<std::string> hover_scope_, keyboard_scope_;
  void note_window(Backend &b, const std::string &backend_id, const std::string &raise_path) {
    const std::string scope = current_prefix();
    FocusWin w{backend_id, raise_path, focus_app_of(scope), app_of(scope)};
    if (const MountSlot *const slot = scope_stack.empty() ? nullptr : slot_around(scope))
      w.asked = slot->asked;
    if (focus_window_ && focus_window_->raise_path == raise_path)
      focus_window_->backend_id = backend_id; // one the Runtime raised before it was drawn
    bool known = false;
    for (FocusEntry &e : focus_history_)
      if (e.on == FocusOn::Window && e.win.raise_path == raise_path) {
        e.win.backend_id = backend_id;
        known = true;
      }
    if (!known)
      push_focus({FocusOn::Window, w}, /*tail=*/true);
    if (b.window_focused()) {
      frame_focus_ = scope;
      frame_reported_ = w;
    }
    if (b.window_hovered())
      frame_hover_ = scope;
    frame_windows_[backend_id] = std::move(w);
  }
  void note_text_field(Backend &b) {
    if (b.item_has_keyboard())
      frame_keyboard_ = current_prefix();
  }
  void end_frame_focus(); // the frame's focus, hover and keyboard become the last whole frame's
  // The input events a mount may take, queued by post_input (any thread) when one could take it,
  // routed by the next drain (route_mount_input): a key to the focused application, the pointer to
  // the one whose window it is over.
  std::mutex mount_input_mutex_;
  // Each with its serial (input_serial_ as it was posted; 0 for neither a key-down nor a press:
  // SH20 F3).
  struct PostedInput {
    InputEvent ev;
    std::uint64_t serial = 0;
  };
  std::vector<PostedInput> mount_input_;
  std::atomic<bool> mount_input_wanted_{false};  // a known mount holds delegate.keys or .pointer
  std::map<std::string, std::string> keys_down_; // a key that went down to an application: its up
  std::string pointer_app_; // the application a button went down over: its moves and up go there
  void want_mount_input();  // mount_input_wanted_ from the mounts as they stand
  void route_mount_input();
  // Run `body` (a mount's on_key:, on_pointer: or on_signal:, or a binding's on:) as an action in
  // the mount at `sub`, with its functions and `event` bound to `fields`.
  void run_in_mount(const std::string &sub, const std::string &body,
                    std::vector<std::pair<std::string, cvc::state_exec::value_t>> fields);
  // 4.6 `signal` to the mounts that hold delegate.signals for it and have an on_signal:: an
  // interrupt to the focused one, a request to end to every one. True when an interrupt reached
  // one (the host then does not apply its default; a request to end always ends the shell).
  bool signal_mounts(const std::string &signal, const std::string &source);
  bool signal_mount(const std::string &sub, const std::string &signal, const std::string &source);
  // (app-focus AS) and (app-signal AS NAME) from the document's programs (any thread), handled by
  // the next drain. Shared, as the slot key is.
  struct AppRequests {
    std::mutex m;
    std::optional<std::string> focus;
    std::vector<std::pair<std::string, std::string>> signals; // as, signal
    // ARIADNE_SHELL.md 4.9 (SH19) (quit) from a program in a mount: the scope it ran in
    std::vector<std::string> quits;
    // ARIADNE_SHELL_SH20.md F1 (app-view AS "window"): the applications to activate in their
    // windows, which a program thread cannot do itself
    std::vector<std::string> windows;
  };
  std::shared_ptr<AppRequests> app_requests_ = std::make_shared<AppRequests>();
  void take_app_requests();
  static constexpr const char *kAppEvent = "\x1F"
                                           "app.";
  // Draw as if inside the mount at `scope` (its prefix and functions), for an application's menus
  // and tray icons drawn in the outer bar. An empty scope changes nothing.
  struct ScopedTo {
    Impl &m;
    bool on;
    bool fns;
    ScopedTo(Impl &impl, const std::string &scope, const FunctionScope *functions)
        : m(impl), on(!scope.empty()), fns(on && functions) {
      if (on)
        m.scope_stack.push_back(scope);
      if (fns)
        m.fn_stack.push_back(functions);
    }
    ~ScopedTo() {
      if (fns)
        m.fn_stack.pop_back();
      if (on)
        m.scope_stack.pop_back();
    }
    ScopedTo(const ScopedTo &) = delete;
    ScopedTo &operator=(const ScopedTo &) = delete;
  };
  // ScopedTo's push and pop, for a scope held across steps of the walk (run_walk pops what is
  // left of them if a step throws). push_scope returns what pop_scope takes off again.
  struct PushedScope {
    bool on = false, fns = false;
  };
  PushedScope push_scope(const std::string &scope, const FunctionScope *functions) {
    PushedScope p{!scope.empty(), !scope.empty() && functions};
    if (p.on)
      scope_stack.push_back(scope);
    if (p.fns)
      fn_stack.push_back(functions);
    return p;
  }
  void pop_scope(PushedScope p) {
    if (p.fns)
      fn_stack.pop_back();
    if (p.on)
      scope_stack.pop_back();
  }
  void plan_windows_menu();
  // One instance of a repeated window, as the Windows menu lists it: its title and open state.
  struct RepeatedWindow {
    std::string id, title, open_path, raise_path;
    std::string own_title; // without its application's name before it, for its group (SH19)
  };
  std::vector<RepeatedWindow> repeated_windows(); // this frame's instances
  bool windows_menu_has_items();                  // anything to list this frame
  bool windows_menu_listed(const WindowsMenuPlan::Item &it); // its when_path, if any, is "1"
  void emit_windows_menu(const std::string &title);
  void emit_windows_menu_items();

  // §5.22 the menubar's tray: its TrayIcon children and the clock, at the bar's right end
  // (Backend::begin_tray). The clock shows while kClockKey is true, seeded from the document's
  // `clock:`, else the host's default.
  static constexpr const char *kClockKey = "ariadne.tray.clock";
  bool clock_on_by_default() const;
  static constexpr const char *kBellKey = "ariadne.tray.bell"; // §5.24
  bool bell_on_by_default() const;
  struct TrayEntry {
    const Widget *w = nullptr; // null for the clock or the bell when no entry places it
    bool clock = false;
    bool bell = false;
    // §5.25 a loaded document's icon: drawn in its mount's scope, with its functions
    std::string scope;
    const FunctionScope *functions = nullptr;
    Backend::TrayIcon spec;
    std::string tip;
  };
  Backend::TrayIcon tray_spec(const Widget &w);
  std::string tray_picture(const Widget &w);
  std::vector<TrayEntry> tray_entries(const Widget &bar); // this frame's, in the bar's order
  // The tray, on the walk: begin_tray, the icons (shown ones and the overflow menu's), end_tray.
  struct TrayWalk {
    std::vector<TrayEntry> icons;
    std::vector<Backend::TrayIcon> specs;
    int hidden = 0; // the icons in the overflow menu, from the first
  };
  void emit_tray(std::vector<TrayEntry> icons);
  void tray_menus(const std::shared_ptr<TrayWalk> &t, int k); // no tray: a menu per icon from k
  void tray_more(const std::shared_ptr<TrayWalk> &t, int k);  // the overflow menu's from k
  void tray_shown(const std::shared_ptr<TrayWalk> &t, int k); // the shown icons from k
  void tray_item(const std::shared_ptr<TrayWalk> &t, int k);  // icon k as an item of a menu
  // A tray icon's backend id: the clock's and the bell's own, else its id:, else its place.
  static std::string tray_id(const TrayEntry &i, int k);
  void emit_tray_items(const TrayEntry &icon); // a tray menu's items: its children, or the bell's
  void emit_bell_items();
  // §5.23 the bar's menus folded into one menu under the "menu" icon, when the document lets them
  // and they do not fit beside the tray (Backend::menus_fit).
  std::vector<std::string> bar_titles(const Widget &bar);
  bool collapse_menus(const Widget &bar, const std::vector<TrayEntry> &tray);

  // §4 read-lane: is `w` shown this frame? True when it has no visible_when; otherwise
  // the predicate's result (fail-safe HIDDEN on a broken predicate).
  bool visible(const Widget &w);
  // A visible_when / enabled_when / disabled_when predicate's value: `dflt` when it is broken
  // (warned once), and last frame's value when this frame's budget ran out before it.
  bool predicate(const std::string &src, bool dflt);
  // §2.1 a read-lane expression the frame's budget skipped is not the document's fault, so it is
  // never a warning: it keeps the value it had last frame, or its fail-safe one where it never
  // ran. These hold each expression's last value; `reactive_skips` counts the skips.
  std::unordered_map<std::string, bool> last_good_predicate;
  std::unordered_map<std::string, std::string> last_good_text;
  std::unordered_map<std::string, std::vector<std::string>> last_good_options;
  std::uint64_t reactive_skips = 0;
  // §4 read-lane: is `w` disabled (greyed, non-interactive) this frame? True when
  // enabled_when is falsy OR disabled_when is truthy. Fail-safe DISABLED on a broken
  // predicate.
  bool disabled(const Widget &w);
  // §4 read-lane: evaluate a computed-value expression `expr` to a display string.
  // Fail-safe EMPTY string on a broken predicate (§4.1 fmt→""); warns once.
  std::string eval_text(const std::string &expr);
  // Like eval_text, but for free-text fields (tooltip): if `expr` does NOT evaluate cleanly it
  // is almost certainly a literal that merely starts with '(' — return it VERBATIM and do NOT
  // warn. A genuinely computed value is returned; a broken one degrades to its own text.
  std::string eval_text_or_literal(const std::string &expr);
  // §4 read-lane: evaluate a computed combo-options expression to a list of strings.
  // Fail-safe EMPTY list on a broken expr; warns once.
  std::vector<std::string> eval_options(const std::string &expr);
  // §5.26 the colours a color: key holds or its expression gives this frame (a ';' list, or an
  // expression's list). Fail-safe none on a broken one, warned once.
  std::vector<ItemColor> eval_colors(const std::string &src);
  std::unordered_map<std::string, std::vector<ItemColor>> last_good_colors;
  std::set<std::string> color_warned; // the color: keys warned about a bad value
  // §5.26 the colour, or on a radio the colours, `w` is drawn in this frame: its color: key's or
  // expression's, else the one the document wrote. Empty: the backend's own.
  std::vector<ItemColor> item_colors(const Widget &w);
  // The one colour of `w` (its first) into `out`; false: the backend's own.
  bool item_color(const Widget &w, float out[3]);
  // §5.26 the next emit_node draws a cell of a grid: a group's fill covers the cell.
  bool next_is_cell = false;
  // §13 scripted input (Runtime::set_widget_ids): each widget with an id: is bracketed for the
  // backend (begin_widget_id, then end_widget_id once its subtree is drawn).
  bool widget_ids = false;
  void open_widget_id(const Widget &w);
  // §3/§4: a repeat count to a non-negative, capped int: a number, a state key holding one
  // (resolved in `scope` when given, else the current one), or a read-lane expression. Fail-safe 0.
  int eval_count(const std::string &expr, const std::string *scope = nullptr);
  void warn_once(const std::string &msg) {
    if (reactive_warned.insert(msg).second) {
      reactive_warnings.push_back(msg);
      // §5.24 to the app's feed too, from where it was raised, so the bell names its document
      cvc::notification n;
      n.text = msg;
      n.level = 1;
      n.path = current_prefix();
      cvc::notify(app, std::move(n));
    }
  }
};

bool Runtime::Impl::predicate(const std::string &src, bool dflt) {
  const ReactiveEngine::Outcome o = ensure_reactive().eval_bool(src, dflt);
  if (cov_) [[unlikely]]
    cov_clean_ = !o.skipped && o.error.empty();
  if (o.skipped) {
    // The frame's budget ran out before it (a slow frame in wasm, a big feed): keep last frame's
    // answer rather than hide or disable the widget for a frame, which flickers it; never ran, the
    // fail-safe one. No warning: the document did nothing wrong.
    ++reactive_skips;
    const auto it = last_good_predicate.find(src);
    return it != last_good_predicate.end() ? it->second : dflt;
  }
  if (!o.error.empty())
    warn_once(o.error);
  else
    last_good_predicate[src] = o.value;
  return o.value;
}

bool Runtime::Impl::visible(const Widget &w) {
  if (w.visible_when.empty())
    return true;
  const bool v = predicate(w.visible_when, /*dflt=*/false);
  if (cov_) [[unlikely]]
    cov_predicate(w, doc_predicate::visible_when, v);
  return v;
}

bool Runtime::Impl::disabled(const Widget &w) {
  if (w.enabled_when.empty() && w.disabled_when.empty())
    return false;
  // enabled_when falsy -> disabled (fail-safe dflt=false: a broken predicate disables).
  if (!w.enabled_when.empty()) {
    const bool on = predicate(w.enabled_when, /*dflt=*/false);
    if (cov_) [[unlikely]]
      cov_predicate(w, doc_predicate::enabled_when, on);
    if (!on)
      return true;
  }
  // disabled_when truthy -> disabled (fail-safe dflt=true: a broken predicate disables).
  if (!w.disabled_when.empty()) {
    const bool off = predicate(w.disabled_when, /*dflt=*/true);
    if (cov_) [[unlikely]]
      cov_predicate(w, doc_predicate::disabled_when, off);
    if (off)
      return true;
  }
  return false;
}

// ACV-5 (PLAN 2.2) a widget the walk reached past its visibility gate. A window, a menu and a
// dialog count when they open (emit_node's cases, emit_dialog_widget), a mounts: slot as a
// document opens in it (open_mount); a context menu's items as it opens and draws them.
void Runtime::Impl::cov_emitted(const Widget &w) {
  switch (w.kind) {
  case Kind::Window:
  case Kind::Menu:
  case Kind::MessageDialog:
  case Kind::FileDialog:
  case Kind::Mounts:
    return;
  default:
    cov_->realized(w.origin);
  }
}

// ACV-5 one arm of a widget's predicate, when it was evaluated (not kept from a frame before, no
// error): the arm it took this time.
void Runtime::Impl::cov_predicate(const Widget &w, doc_predicate which, bool value) {
  if (cov_clean_)
    cov_->predicate(w.origin, which, value);
}

namespace {

// Remember `v` as `key`'s last value, copying only when it changed.
template <class Map, class V> void keep_last(Map &m, const std::string &key, const V &v) {
  auto it = m.find(key);
  if (it == m.end())
    m.emplace(key, v);
  else if (!(it->second == v))
    it->second = v;
}

} // namespace

std::string Runtime::Impl::eval_text(const std::string &expr) {
  const ReactiveEngine::StringOutcome o =
      ensure_reactive().eval_string(expr, /*dflt=*/std::string());
  if (o.skipped) { // last frame's text (none: empty), not a warning
    ++reactive_skips;
    const auto it = last_good_text.find(expr);
    return it != last_good_text.end() ? it->second : std::string();
  }
  if (!o.error.empty())
    warn_once(o.error);
  else
    keep_last(last_good_text, expr, o.value);
  return o.value;
}

std::string Runtime::Impl::eval_text_or_literal(const std::string &expr) {
  const ReactiveEngine::StringOutcome o =
      ensure_reactive().eval_string(expr, /*dflt=*/std::string());
  if (o.skipped) { // last frame's text (none: empty), not the expression's own text
    ++reactive_skips;
    const auto it = last_good_text.find(expr);
    return it != last_good_text.end() ? it->second : std::string();
  }
  // Success -> the computed value; failure -> the literal verbatim (no warning: a tooltip that
  // starts with '(' is far more likely plain text than a broken expression).
  if (!o.error.empty())
    return expr;
  keep_last(last_good_text, expr, o.value);
  return o.value;
}

std::vector<std::string> Runtime::Impl::eval_options(const std::string &expr) {
  const ReactiveEngine::StringListOutcome o = ensure_reactive().eval_string_list(expr);
  if (o.skipped) { // last frame's options (none: empty), not a warning
    ++reactive_skips;
    const auto it = last_good_options.find(expr);
    return it != last_good_options.end() ? it->second : std::vector<std::string>();
  }
  if (!o.error.empty())
    warn_once(o.error);
  else
    keep_last(last_good_options, expr, o.value);
  return o.value;
}

std::vector<ItemColor> Runtime::Impl::eval_colors(const std::string &src) {
  std::vector<ItemColor> out;
  if (!is_expr(src)) { // a key: its value, read each frame
    std::string bad;
    if (!parse_color_list(read_string(app, resolve(src)), out, &bad) &&
        color_warned.insert(src).second)
      warn_once("ari: color: " + src + " holds '" + bad +
                "', which is not r,g,b, [r, g, b], #rrggbb or c0..c7 (drawn in the default "
                "colour)");
    return out;
  }
  const ReactiveEngine::ColorsOutcome o = ensure_reactive().eval_colors(src);
  if (o.skipped) { // last frame's colours (none: the default), not a warning
    ++reactive_skips;
    const auto it = last_good_colors.find(src);
    return it != last_good_colors.end() ? it->second : std::vector<ItemColor>();
  }
  if (!o.error.empty())
    warn_once(o.error);
  else
    keep_last(last_good_colors, src, o.value);
  return o.value;
}

std::vector<ItemColor> Runtime::Impl::item_colors(const Widget &w) {
  if (!w.color_src.empty())
    return eval_colors(w.color_src);
  if (!w.option_colors.empty())
    return w.option_colors;
  if (!w.has_text_color)
    return {};
  ItemColor c;
  c.set = true;
  std::copy(w.text_color, w.text_color + 3, c.rgb);
  return {c};
}

bool Runtime::Impl::item_color(const Widget &w, float out[3]) {
  if (w.color_src.empty()) { // what the document wrote (no list: that is a radio's)
    if (w.has_text_color)
      std::copy(w.text_color, w.text_color + 3, out);
    return w.has_text_color;
  }
  const std::vector<ItemColor> c = eval_colors(w.color_src);
  if (c.empty() || !c.front().set)
    return false;
  std::copy(c.front().rgb, c.front().rgb + 3, out);
  return true;
}

int Runtime::Impl::eval_count(const std::string &expr, const std::string *scope) {
  constexpr int64_t kMaxRepeat = 4096; // a UI with thousands of repeated widgets is pathological
  int64_t n = 0;
  bool good = true; // whether n is a value this frame worked out, not a fail-safe one
  if (!is_expr(expr)) {
    // A number, or a state key holding one (ARIADNE_SPEC.md 10.2), as a scene node's repeat: is
    // read (scene_repeat_count): the key resolved as a bind: is, through a link: hole; a value
    // that is not a number counts 0.
    std::string key = expr; // blanks around it are not part of it
    while (!key.empty() && std::isspace(static_cast<unsigned char>(key.back())))
      key.pop_back();
    std::size_t lead = 0;
    while (lead < key.size() && std::isspace(static_cast<unsigned char>(key[lead])))
      ++lead;
    key.erase(0, lead);
    if (!count_text(key, n) &&
        !count_text(read_string(app, scope ? resolve_bind(*scope, key) : resolve(key)), n))
      n = 0;
  } else {
    const ReactiveEngine::IntOutcome o = ensure_reactive().eval_int(expr, /*dflt=*/0);
    if (o.skipped)
      ++reactive_skips; // the budget's, not the document's: no warning
    else if (!o.error.empty())
      warn_once(o.error);
    if (!o.error.empty()) {
      // The eval fail-safed (budget exhausted / broken). Rather than collapse the repeated list to
      // 0 this frame, reuse the last count this expression yielded successfully (if any) — a
      // transient skip then leaves the roster/peer-window list unchanged instead of blinking
      // empty. With no prior success the fallback is still 0, so a genuinely-never-valid expr
      // behaves as before.
      const auto it = last_good_count.find(expr);
      if (it != last_good_count.end())
        return it->second;
    }
    n = o.value;
    good = o.error.empty();
  }
  if (n < 0)
    n = 0;
  if (n > kMaxRepeat) {
    warn_once("ari: repeat count " + std::to_string(n) + " exceeds the cap (" +
              std::to_string(kMaxRepeat) + ") — clamped");
    n = kMaxRepeat;
  }
  // Remember this frame's good value only when the eval actually succeeded (o.error empty): a
  // fail-safe 0 must never be cached as "last good", or it would pin the list empty.
  if (good && is_expr(expr))
    last_good_count[expr] = static_cast<int>(n);
  return static_cast<int>(n);
}

namespace {
// §5.30 a context menu's items in emit_path: apart from the widget's children (instance keys,
// unnamed ids).
constexpr std::size_t kItemsPath = std::size_t(1) << 30;
// ARIADNE_SHELL.md 4.7 what a contributes: adds to a menu, apart from the menu's own items.
constexpr std::size_t kContribPath = std::size_t(1) << 28;
// ARIADNE_SHELL.md 4.14 an application's settings page in emit_path: apart from the tree's own.
constexpr std::size_t kSettingsPagePath = std::size_t(1) << 29;
// §3 the repeat instances one frame draws, across all its repeats: each repeat is capped on its
// own (kMaxRepeat), but many could still compound into an unbounded walk (an instance's deep copy
// and its emit), which the eval-time budget doesn't see.
constexpr int kMaxFrameInstances = 16384;
} // namespace

void Runtime::Impl::push_then(std::function<void()> then) {
  WalkFrame f;
  f.op = WalkFrame::Op::Then;
  f.then = std::move(then);
  walk_.push_back(std::move(f));
}

// §13 the backend learns which widget the items drawn next are: its end goes on the walk first,
// so it runs once everything the widget pushes after it (its children, its own end) has run.
CVC_ARI_NOINLINE void Runtime::Impl::open_widget_id(const Widget &w) {
  backend->begin_widget_id(w.id.c_str());
  push_then([this] { backend->end_widget_id(); });
}

// Start the work `start` pushes and step walk_ until it is back where it was. Called again from
// inside a step (a registered widget fn's ctx.emit), it steps only what it pushed. If a step
// throws, the work it left is dropped and the scopes, functions and repeat it held are popped, as
// the guards of a recursive walk did when they unwound.
template <class Start> void Runtime::Impl::run_walk(Start &&start) {
  const std::size_t base = walk_.size();
  const std::size_t scopes = scope_stack.size();
  const std::size_t functions = fn_stack.size();
  const std::size_t enters = enter_scopes_.size();
  const Widget *const repeat = emitting_repeat_;
  const int instance = emitting_instance_;
  const std::string key = emitting_key_;
  try {
    start();
    while (walk_.size() > base)
      step_walk();
  } catch (...) {
    walk_.resize(base);
    scope_stack.resize(scopes);
    fn_stack.resize(functions);
    enter_scopes_.resize(enters);
    emitting_repeat_ = repeat;
    emitting_instance_ = instance;
    emitting_key_ = key;
    throw;
  }
}

// ARIADNE_SHELL.md 4.2 on the walk: each mount open in the slot, in the slot's order, under its
// own id. (The slots were reconciled at the top of the frame, so they stay as they are while the
// walk runs.)
CVC_ARI_NOINLINE void Runtime::Impl::emit_mounts(const Widget &w) {
  if (w.bind.empty())
    return;
  const std::string key = resolve(w.bind);
  std::vector<std::pair<std::string, const Widget *>> open;
  for (const auto &[sub, slot] : mount_slots_)
    if (slot.slot_key == key && slot.parent_scope == current_prefix() && slot.wrapper &&
        !(slot.link && slot.link->init_id != 0)) // SH17c held as starting while its init: runs
      open.emplace_back(sub, slot.wrapper.get());
  for (std::size_t k = open.size(); k-- > 0;) // the last first: the first is on top
    push_then([this, k, sub = std::move(open[k].first), wrapper = open[k].second] {
      emit_path.push_back(k);
      backend->push_id(sub.c_str());
      push_then([this, sub] { // after the mount
        backend->pop_id();
        emit_path.pop_back();
        if (const auto s = mount_slots_.find(sub); s != mount_slots_.end() && app_running(sub)) {
          s->second.drawn = true;
          // Its scene in the main view: the window it comes back to is in front, as any new one.
          if (read_string(app, resolve_bind(sub, "ariadne.scene")) == "main")
            s->second.placed.insert(std::string(kSceneWindowId) + "@" + sub);
        }
      });
      begin_emit(*wrapper);
    });
}

// A label that is an expression is worked out each frame on the read lane, as a text's bind is
// (ARIADNE_SHELL.md 4.9: the shell's Apps menu lists its catalog by name).
CVC_ARI_NOINLINE bool Runtime::Impl::menu_item_action(const Widget &w) {
  const bool icon = (!w.button_icon.empty() || w.menu_icons) && backend->capabilities().menu_icon;
  if (!is_expr(w.label) && !icon && w.key_action.empty())
    return backend->menu_item_action(w.label.c_str());
  const std::string shown = is_expr(w.label) ? eval_text_or_literal(w.label) : w.label;
  MenuItemLook look;
  if (icon) // ARIADNE_SHELL.md 4.9; a backend that draws no pictures shows the label alone
    look = menu_look(w, shown);
  // ARIADNE_SHELL.md 4.7 (SH19c) its key: its document's binding of that id, the first of its keys
  // now; shadowed when the shell (a binding above it) or the backend keeps the key.
  const KeyBinding *bound = nullptr;
  const std::string here = current_prefix();
  if (!w.key_action.empty()) {
    const std::vector<KeyBinding> *set = &key_bindings_;
    bool held = true; // a mount's are live only while it holds delegate.keys
    if (here != prefix) {
      const MountGrants *g = grants_of(here);
      held = g && g->holds("delegate.keys");
      set = g ? &g->declared_keys : nullptr;
    }
    if (set)
      for (const KeyBinding &b : *set)
        if (b.id == w.key_action)
          bound = &b;
    if (!bound) {
      warn_once("ari: menu_item '" + shown + "': key: '" + w.key_action +
                "' is none of its document's keys: bindings");
    } else {
      const std::vector<std::string> keys = split_keys(read_or<std::string>(
          app, resolve_bind(here, key_binding_path(*bound)), join_keys(bound->keys)));
      if (!keys.empty()) {
        look.shortcut = keys.front();
        look.shortcut_shadowed = !held || reserved_key(look.shortcut) ||
                                 (here != prefix && key_bound_above(here, look.shortcut));
      }
    }
  }
  const bool hit = !look.icon.empty() || !look.letter.empty() || !look.shortcut.empty()
                       ? backend->menu_item_with(shown.c_str(), look)
                       : backend->menu_item_action(shown.c_str());
  // With no on: of its own, picking it does what its key does.
  if (hit && bound && w.on.empty() && !bound->on.empty()) {
    if (here == prefix) {
      queued_events.push_back({bound->on, prefix});
      queued_events.back().functions = doc_functions;
    } else {
      run_in_mount(here, bound->on, {});
    }
  }
  return hit;
}

MenuItemLook Runtime::Impl::menu_look(const Widget &w, const std::string &shown) {
  MenuItemLook look;
  const int px = std::max(1, backend->menu_icon_px()); // a line of the menu, in device px
  std::string src;
  bool apart = false;
  if (w.menu_icons) {
    // The set: as written, then what a program wrote at its key (KEY.0, KEY.1, ...).
    std::vector<AppIcon> set = w.menu_icons->list;
    if (!w.menu_icons->bind.empty()) {
      const std::string key = resolve(w.menu_icons->bind);
      const std::string sep = cvc::state::SEPARATOR;
      for (int i = 0; i < 64; ++i) {
        const std::string at = key + sep + std::to_string(i) + sep;
        AppIcon a;
        a.src = read_string(app, at + "src");
        if (a.src.empty() || a.src == "<unset>")
          break;
        a.size = std::atoi(read_string(app, at + "size").c_str());
        set.push_back(std::move(a));
      }
    }
    const AppIcon *chosen = choose_icon(set, px);
    if (!chosen) { // an application with no icon: its name's first letter
      look.letter = icon_letter(shown);
      return look;
    }
    src = chosen->src;
    // SH17d-4b one a program wrote (an application's meta.icons, (app-info)) is another
    // document's picture: decoded apart when this document runs such documents in processes.
    apart = chosen >= set.data() + w.menu_icons->list.size();
  } else {
    src = is_expr(w.button_icon) ? eval_text(w.button_icon) : w.button_icon;
  }
  if (src.empty())
    return look;
  if (!media::is_uri(src)) {
    look.icon = src; // a host-published picture
  } else if (!media::is_video_uri(src)) {
    // Fetched and kept as a button's picture is, scaled to the line (the cache keeps the sharper
    // copy a dense screen wants). Until it is ready, and if it fails, a set shows its letter.
    media::ImageRequest rq;
    rq.uri = src;
    rq.scope = current_prefix(); // fetched as its principal (ARIADNE_SHELL.md 4.12)
    rq.auth = w.media_auth;
    rq.w = px;
    rq.decode_apart = apart && icons_apart(rq.scope);
    media::ImageView v;
    const std::string name = media_picture(rq, v);
    if (v.status == media::LoadStatus::Ready)
      look.icon = name;
    else if (w.menu_icons)
      look.letter = icon_letter(shown);
  }
  return look;
}

// One step of the walk: the top frame does what the recursive walk did next for it. A step never
// holds a reference into walk_ across a call that can push to it.
void Runtime::Impl::step_walk() {
  using Op = WalkFrame::Op;
  WalkFrame &f = walk_.back();
  switch (f.op) {
  case Op::Then: {
    const std::function<void()> then = std::move(f.then);
    walk_.pop_back();
    then();
    return;
  }
  case Op::Children: {
    const std::vector<Widget> &list = f.list    ? *f.list
                                      : f.items ? f.w->context_items
                                                : f.w->children;
    if (f.next > 0)
      emit_path.pop_back(); // the child before is done
    if (f.next == list.size()) {
      walk_.pop_back();
      return;
    }
    const std::size_t k = f.next++;
    emit_path.push_back(f.items ? kItemsPath + k : k);
    begin_emit(list[k]);
    return;
  }
  case Op::Cells: {
    if (f.next > 0)
      emit_path.pop_back();
    if (f.next == f.w->children.size()) {
      walk_.pop_back();
      return;
    }
    const std::size_t k = f.next++;
    const Widget &c = f.w->children[k];
    emit_path.push_back(k);
    begin_cells(c);
    return;
  }
  case Op::Instances: {
    if (f.open_item) { // the instance before is done
      f.open_item = false;
      instance_path.pop_back();
      backend->pop_id();
    }
    if (f.next < static_cast<std::size_t>(f.count) && frame_instances >= kMaxFrameInstances) {
      warn_once("ari: too many repeated widget instances this frame (cap " +
                std::to_string(kMaxFrameInstances) + ") — remaining instances skipped");
      f.next = static_cast<std::size_t>(f.count);
    }
    if (f.next >= static_cast<std::size_t>(f.count)) {
      if (f.outermost) {
        emitting_repeat_ = nullptr;
        emitting_instance_ = -1;
        emitting_key_.clear();
      }
      walk_.pop_back();
      return;
    }
    const int i = static_cast<int>(f.next++);
    ++frame_instances;
    // Its tokens: `{i}` its place, `{key}` the child it is under repeat: {children: key}.
    InstanceTokens tok{std::to_string(i), std::string()};
    tok.key = f.keys.empty() ? tok.idx : f.keys[static_cast<std::size_t>(i)];
    if (f.outermost) {
      emitting_instance_ = i;
      emitting_key_ = tok.key;
    }
    const Widget *inst = nullptr;
    if (f.outermost && !f.w->scope.empty()) { // a repeated mount: its instance, made once
      auto it = mount_instances_.find({f.w, tok.key});
      if (it == mount_instances_.end()) {
        Widget made = substitute_index(*f.w, tok);
        made.repeat.clear();
        made.repeat_children = false;
        it = mount_instances_.emplace(std::make_pair(f.w, tok.key), std::move(made)).first;
      }
      inst = &it->second;
    } else {
      // The instance before is no longer drawn: this one is made in its place.
      if (!f.inst)
        f.inst = std::make_unique<std::optional<Widget>>();
      Widget &made = f.inst->emplace(*f.w);
      substitute_index_in(made, tok);
      made.repeat.clear(); // the instance renders once
      made.repeat_children = false;
      inst = &made;
    }
    if (f.cell) {
      // Visibility is decided before the cell advances, so a hidden instance takes no cell.
      if (!visible(*inst))
        return; // the next instance, at the next step
      backend->grid_next_cell();
      backend->push_id(tok.key.c_str());
      instance_path.push_back(tok.key);
      walk_.back().open_item = true;
      autofocus(*inst, &tok.key);
      next_is_cell = true; // §5.26 a group's fill covers its cell
      emit_node(*inst);
      return;
    }
    // Per-instance identity: its key, so a child's instance keeps its backend state as its
    // siblings come and go (a count's key is its index, as before).
    backend->push_id(tok.key.c_str());
    instance_path.push_back(tok.key);
    f.open_item = true;
    if (visible(*inst)) { // §4: a falsy visible_when hides it + subtree
      autofocus(*inst, &tok.key);
      emit_node(*inst);
    }
    return;
  }
  case Op::TableRows: {
    // Row i is under push_id(i), its cells one per column, each a copy of the column's cell with
    // {i} the row, or with cells: {bind: key} the text at <key>.<i>.<j>. A hidden cell, or one the
    // table has no cell for, is drawn empty: it keeps its place, so the columns stay in line.
    const std::size_t cols = f.columns;
    const std::size_t total = static_cast<std::size_t>(f.count) * cols;
    if (f.next > 0)
      emit_path.pop_back(); // the cell before is done
    if (f.next < total && frame_instances >= kMaxFrameInstances) {
      warn_once("ari: too many repeated widget instances this frame (cap " +
                std::to_string(kMaxFrameInstances) + ") — the table's remaining rows skipped");
      f.next = total;
    }
    if (f.open_item && (f.next % cols == 0 || f.next >= total)) { // the row before is done
      f.open_item = false;
      if (f.rows)
        backend->end_table_row();
      instance_path.pop_back();
      backend->pop_id();
    }
    if (f.next >= total) {
      walk_.pop_back();
      return;
    }
    const std::size_t k = f.next % cols;
    // The row: its index is its key too, as a counted repeat's instance's is.
    const int row_index = static_cast<int>(f.next / cols);
    const std::string row = std::to_string(row_index);
    ++f.next;
    if (k == 0) {
      backend->push_id(row.c_str());
      instance_path.push_back(row);
      f.open_item = true;
    }
    emit_path.push_back(k);
    backend->grid_next_cell();
    if (k == 0 && f.rows) // a row that selects: drawn so, before its first cell's widgets
      table_row(*f.rows, *f.w, row_index);
    const std::string &cells_bind = f.w->table->cells_bind;
    if (cells_bind.empty() && k >= f.w->children.size())
      return; // fewer cells than columns: this one is empty
    ++frame_instances;
    if (!f.inst)
      f.inst = std::make_unique<std::optional<Widget>>();
    if (!cells_bind.empty()) { // the text there, "" where there is none
      Widget &made =
          f.inst->emplace(text_bound(std::string(), cells_bind + cvc::state::SEPARATOR + row +
                                                        cvc::state::SEPARATOR + std::to_string(k)));
      next_is_cell = true;
      emit_node(made);
      return;
    }
    Widget &made = f.inst->emplace(f.w->children[k]);
    substitute_index_in(made, InstanceTokens{row, row});
    made.repeat.clear();
    made.repeat_children = false;
    if (!visible(made))
      return; // hidden: its cell stays, empty
    autofocus(made, &row);
    next_is_cell = true; // §5.26 a group's fill covers its cell
    emit_node(made);
    return;
  }
  case Op::Container: {
    // Nothing here pushes to walk_, so the frame is popped once it is done with.
    if (f.grid) {
      Backend &b = *backend;
      b.end_grid();
      if (!f.path.empty()) { // a resizable row split: its pane sizes, as dragged
        const std::vector<float> cur = b.grid_tracks();
        if (!cur.empty())
          write<std::string>(app, f.path, format_tracks(cur));
      }
      if (!f.path2.empty()) { // a resizable table: its column widths
        const std::vector<float> cur = b.grid_columns();
        if (!cur.empty())
          write<std::string>(app, f.path2, format_tracks(cur));
      }
      // A table that fills its window: how many rows fit it, for the document's page (the write
      // fires its observers only when the count changes).
      if (!f.fit_path.empty())
        if (const int fit = b.grid_fit_rows(); fit >= 0)
          write<int>(app, f.fit_path, fit);
    }
    if (f.scoped)
      scope_stack.pop_back();
    if (f.fns)
      fn_stack.pop_back();
    walk_.pop_back();
    return;
  }
  case Op::Node: {
    WalkFrame d = std::move(f);
    walk_.pop_back();
    leave_node(d);
    return;
  }
  case Op::ContextMenu: {
    const MenuEvent *const outer = f.outer;
    walk_.pop_back();
    menu_event = outer;
    if (reactive) // unbound now: the next menu binds its own, even one made where this one was
      reactive->set_event(menu_event ? &menu_event->dict : nullptr);
    backend->end_context_menu();
    return;
  }
  }
}

void Runtime::Impl::emit_children(const Widget &w) {
  if (w.children.empty())
    return;
  WalkFrame f;
  f.op = WalkFrame::Op::Children;
  f.w = &w;
  walk_.push_back(std::move(f));
}

// Lay a container's children out per its layout (§3.0.3b): a Grid/Horizontal
// layout flows them into the backend's sized tracks; anything else is a plain
// vertical stack. Used for both a Window's body and a Group.
void Runtime::Impl::wire_holes(const std::string &parent_prefix, const std::string &sub_prefix,
                               const std::vector<LinkHole> &links) {
  cvc::state &root = cvc::state::instance(app);
  int sandboxed = -1; // not asked yet
  for (const LinkHole &h : links) {
    // ARIADNE_SHELL.md 4.12 a sandboxed parent grants nothing at the app root. Its loader skips
    // such a link, named; this holds wherever the holes came from.
    if (!h.target.empty() && h.target[0] == '/') {
      if (sandboxed < 0)
        sandboxed = !parent_prefix.empty() && !scope_principal(app, parent_prefix).local() ? 1 : 0;
      if (sandboxed)
        continue;
    }
    // The hole node the module sees inside its chroot; the target it grants, resolved against the
    // mount's PARENT scope. A transparent link so a read sees through (bind.h read_effective /
    // state-get read_through_link); setLinkWritable gates the write (rw -> target, ro -> local).
    const std::string hole_path = resolve_bind(sub_prefix, h.name);
    const std::string target = resolve_bind(parent_prefix, h.target);
    // Record the path BEFORE linking, so even if linkTo throws mid-way the node is still torn
    // down on the next reconcile (clearLink is idempotent on a non-link node).
    planted_holes.push_back(hole_path);
    try {
      cvc::state &node = root(hole_path);
      node.linkTo(target, cvc::state::link_mode::transparent);
      node.setLinkWritable(h.writable);
    } catch (const std::exception &) {
      // Never throw into a frame; a hole that cannot be wired simply isn't (the module then
      // reads/writes its own local node — sandboxed, no parent reach).
    }
  }
}

void Runtime::Impl::run_mount_init(const std::string &sub_prefix, const std::string &fns,
                                   const std::string &own_script) {
  const std::string script = fns + own_script;
  std::vector<std::string> errs;
  // (has? ...) and the document's own intrinsics as in its own init: and every action: a module's
  // host is the same host. A grant token answers from what the mount holds (ARIADNE_SHELL.md 4.5).
  const std::shared_ptr<const std::set<std::string>> held = held_at(sub_prefix);
  // ARIADNE_SHELL.md 4.12 a sandboxed mount's init: runs in its sandbox too (SH12). Each context's
  // channel policy is kept as long as the callback, which its children's spawn contexts copy; the
  // init lane runs them all on this thread.
  const ScopePrincipal who = scope_principal(app, sub_prefix);
  auto keep =
      std::make_shared<std::vector<std::shared_ptr<const cvc::state_exec::channel_policy>>>();
  // 4.11/4.12 ... and within its mount's memory cap, as its programs are: the innermost mounts:
  // entry it is under, else its principal's default.
  std::uint64_t max_bytes = 0;
  if (!who.local()) {
    std::size_t deepest = 0;
    max_bytes = Runtime::default_mount_budget(who.principal).memory;
    for (const auto &[sub, slot] : mount_slots_)
      if (sub.size() >= deepest && slot.budget.memory &&
          (sub_prefix == sub ||
           (sub_prefix.size() > sub.size() && sub_prefix.compare(0, sub.size(), sub) == 0 &&
            sub_prefix[sub.size()] == cvc::state::SEPARATOR[0]))) {
        deepest = sub.size();
        max_bytes = slot.budget.memory;
      }
  }
  // ARIADNE_SHELL_SH17.md 4.3 (SH17c) an out-of-process application's init: runs in its process,
  // with the same caps; its windows wait as starting until it ends, or 5 s.
  std::string sub;
  bool waits = false;
  ProgramLink *const l = link_for(sub_prefix, &sub, &waits);
  if (waits) { // its process is not running now: it runs there once one is, never here
    ran_inits.erase(sub_prefix);
    return;
  }
  if (l) {
    // Its scope's functions as an action's are (defined once, run ahead of it there), so its
    // process counts it by its own text.
    const std::int64_t id = start_remote(
        *l, "init", sub_prefix, fns, own_script,
        {{"max_memory", cvc::state_exec::value_t(static_cast<std::int64_t>(max_bytes))}},
        [this, sub_prefix](const std::string &how) {
          if (how.empty())
            return;
          // As run_init words it: a failure's report, else its limit.
          const std::string e = how.rfind("failed: ", 0) == 0
                                    ? how
                                    : std::string("did not complete normally (a resource limit, or "
                                                  "it blocked/looped past the budget)");
          warn_once("ari: mount init at '" + sub_prefix + "': ari: init: script " + e);
        });
    if (sub == sub_prefix) { // the application's own: its windows wait (a nested mount's do not)
      l->init_id = id;
      l->init_since = std::chrono::steady_clock::now();
      if (const auto it = mount_slots_.find(sub); it != mount_slots_.end())
        publish_mount_status(it->second);
    }
    return;
  }
  run_init(
      app, sub_prefix, script, &errs,
      [this, held, who](const std::string &n) {
        if (is_grant_token(n))
          return held ? held->count(n) != 0 : held_alone(n);
        if (!who.local() && !core_names().count(n) && !sandbox_verb_allowed(who, n) &&
            has_function(n))
          return false;
        if (!who.local() &&
            cvc::state_exec::is_isolated_spawn_verb(n)) // refused in a sandbox (sandbox_env, S3d.2)
          return false;
        return has_in_init(n); // not the runtime's verbs, which init: lacks
      },
      [this, sub_prefix, keep](const std::shared_ptr<cvc::state_exec::environment> &env,
                               cvc::state_exec::intrinsics_context &ictx) {
        bind_own_intrinsics(env, ictx, nullptr);
        std::shared_ptr<const cvc::state_exec::channel_policy> policy;
        sandbox_env(env, ictx, sub_prefix, policy);
        if (policy)
          keep->push_back(std::move(policy));
      },
      max_bytes, own_script);
  for (const std::string &e : errs)
    warn_once("ari: mount init at '" + sub_prefix + "': " + e);
}

void Runtime::Impl::emit_container(const Widget &w) {
  Backend &b = *backend;
  // §12: a mount point (Widget::scope) scopes its CHILDREN — the loaded fragment — to a deeper
  // sub-prefix; the mount widget's own reactive fields already evaluated in the parent scope
  // (in emit() before we got here). Push the composed scope for the children walk, pop after
  // (Op::Container; run_walk pops it if a backend throws, so the stack is never left unbalanced).
  const bool scoped = !w.scope.empty();
  if (scoped && !quit_apps.empty() && !app_running(resolve_bind(current_prefix(), w.scope)))
    return; // §5.25 an application the user quit: nothing of it is drawn, nor its tick started
  if (scoped) {
    const std::string parent_prefix = current_prefix(); // before the push
    const std::string sub_prefix = resolve_bind(parent_prefix, w.scope);
    // Plant the mount's parent-scope holes once, BEFORE emitting the fragment that reads them.
    if (!w.links.empty() && wired_mounts.insert(sub_prefix).second)
      wire_holes(parent_prefix, sub_prefix, w.links);
    // ARIADNE_SHELL.md 4.8 ... and the settings the document that loads it shares, as it holds
    // access.settings now (each frame: a withdrawn one goes at once).
    sync_settings_holes(parent_prefix, sub_prefix);
    // ARIADNE_SHELL.md 4.6 a load:'s command line and its keys' defaults, once, before its init:
    // (a mounts: entry's are published as it opens, open_mount).
    if ((w.command_line || w.grants) && !is_mounts_app(sub_prefix) &&
        prepared_mounts_.insert(sub_prefix).second) {
      publish_command_line(sub_prefix, w);
      opened_serial_[sub_prefix] = input_serial_.load(); // SH20 F2 (c) as it opens
    }
    note_mount_base(sub_prefix, w.base_dir); // §12 where its programs' relative URIs resolve
    // ARIADNE_SHELL.md 4.3 its datasets at its sub-prefix, before its init: (which may read their
    // status), as a document's are bound before its own.
    if (w.mount_scene && !w.mount_scene->data.empty() && data_bound_.insert(sub_prefix).second)
      bind_mount_data(sub_prefix, *w.mount_scene);
    // Run the fragment's init: once (after its holes exist, so init may seed through them), its
    // state: seeds (§5.3) just before. Kept in ran_inits, NOT cleared on reconcile — a one-shot
    // seed, never re-run per frame/rebuild.
    if ((!w.state_seeds.empty() || !w.init_script.empty()) && ran_inits.insert(sub_prefix).second) {
      seed_state(app, sub_prefix, w.state_seeds, /*nested=*/true);
      if (!w.init_script.empty())
        run_mount_init(sub_prefix, w.functions ? w.functions->prelude : std::string(),
                       w.init_script);
    }
    if (!w.tick_script.empty())
      ensure_mount_tick(sub_prefix, w); // after its init:, so the first tick sees the seed
    // §5.25 the application's name, as its menu has it: the mount's name:, else the loaded
    // document's, else its mount id (worked out here, in the parent's scope).
    std::string name = mount_name_of(w.app_name_bind);
    if (name.empty())
      name = !w.app_name.empty() ? w.app_name : w.scope.substr(w.scope.rfind('.') + 1);
    mount_names[sub_prefix] = std::move(name);
    if (w.functions)
      mount_functions[sub_prefix] = w.functions->prelude;
    scope_stack.push_back(sub_prefix);
  }
  // §6.6 the root's and a mount's functions are the ones programs started in its subtree get.
  if (w.functions)
    fn_stack.push_back(w.functions.get());
  // §3.0.2 `scroll: true` the children in a region of the room left below, which scrolls them;
  // `max_width:` their line at most that wide, the column centred in a wider room (a feed's cards
  // in a maximized window). Pushed first, so they end after the group's own frame, the region last.
  if (w.scroll) {
    b.begin_scroll(grid_id(w).c_str());
    push_then([this] { backend->end_scroll(); });
  }
  if (w.max_width > 0.0) {
    b.begin_max_width(static_cast<float>(w.max_width));
    push_then([this] { backend->end_max_width(); });
  }
  // After the children (WalkFrame::Op::Container): the grid ended, then these popped. A plain
  // stack that pushed nothing needs no frame.
  WalkFrame after;
  after.op = WalkFrame::Op::Container;
  after.w = &w;
  after.scoped = scoped;
  after.fns = static_cast<bool>(w.functions);

  if (w.layout.kind == LayoutKind::Grid || w.layout.kind == LayoutKind::Horizontal) {
    const std::string id = grid_id(w);
    // §11.4 two-way track edge: a resizable row-split grid persists its dragged pane sizes to
    // tree.<id>.tracks, and a resizable table its column widths to tree.<id>.columns. Seed the
    // backend from the persisted sizes before opening (apply-once on the backend side), then write
    // the post-drag sizes back after closing. A table that is not resizable has nothing to drag,
    // so it neither seeds nor persists.
    const bool split = w.layout.is_row_split();
    const bool table = w.layout.resizable && !split;
    std::string tracks_path, columns_path;
    if (split) {
      tracks_path = resolve("tree." + id + ".tracks");
      const std::vector<float> seed = persisted_sizes(tracks_path);
      if (!seed.empty())
        b.seed_grid_tracks(seed);
    }
    if (table) {
      columns_path = resolve("tree." + id + ".columns");
      const std::vector<float> seed = persisted_sizes(columns_path);
      if (!seed.empty())
        b.seed_grid_columns(seed);
    }
    if (b.begin_grid(w.layout, id.c_str())) {
      // Each child a cell, a `repeat` child a cell per instance (step_walk: Op::Cells,
      // begin_cells), then end_grid and the sizes written back (Op::Container).
      after.grid = true;
      after.path = std::move(tracks_path);
      after.path2 = std::move(columns_path);
      walk_.push_back(std::move(after));
      if (!w.children.empty()) {
        WalkFrame cells;
        cells.op = WalkFrame::Op::Cells;
        cells.w = &w;
        walk_.push_back(std::move(cells));
      }
      return;
    }
  } else {
    if (after.scoped || after.fns)
      walk_.push_back(std::move(after));
    emit_children(w);
    return;
  }
  // No grid opened: nothing of it is drawn.
  if (after.scoped)
    scope_stack.pop_back();
  if (after.fns)
    fn_stack.pop_back();
}

// The grid's identity: its id:, else its label, else where it sits in the tree. Backends key their
// per-grid state by it (ImGui its table, whose column widths it keeps), and so does the persisted
// tree.<id>, so two unnamed grids in one window must not share it. The generated id is one
// state-path segment ("~0_2_1"), so tree.<id>.tracks stays one key.
std::string Runtime::Impl::grid_id(const Widget &w) const {
  std::string id = !w.id.empty() ? w.id : w.label;
  if (id.empty()) {
    id = "~";
    for (std::size_t i = 0; i < emit_path.size(); ++i)
      id += (i ? "_" : "") + std::to_string(emit_path[i]);
  }
  return id;
}

// After forget_layout(), as for a window: the first frame takes no sizes the last document
// persisted.
std::vector<float> Runtime::Impl::persisted_sizes(const std::string &path) {
  const bool fresh = windows_forgotten && laid_out.insert(path).second;
  return fresh ? std::vector<float>{} : parse_tracks(read_string(app, path));
}

// Kind::Table: one grid under the table's id, its column widths seeded and persisted as a resizable
// grid's (tree.<id>.columns), the header row drawn here (emit_table_header), then on the walk the
// rows (Op::TableRows), the grid's end and the widths written back (Op::Container), and the table's
// own end (leave_node). The sort is at its bind, else tree.<id>.sort, as tabs keep tree.<id>.tab.
//
// With columns: {bind: key}, the columns are read from state each frame (table_columns_at) and the
// grid is laid out from them. The grid's backend id carries the column set (its labels and
// widths), so another set is a grid the backend has not drawn, its widths seeded afresh; and the
// labels the persisted widths were drawn for are kept at tree.<id>.column_labels, so widths that
// were another set's are dropped, not applied to these.
CVC_ARI_NOINLINE bool Runtime::Impl::begin_table(const Widget &w, bool dis) {
  if (!w.table)
    return false;
  const TableSpec &spec = *w.table;
  const bool bound = !spec.columns_bind.empty();
  std::vector<TableColumn> from_state;
  if (bound) {
    bool capped = false;
    from_state = table_columns_at(app, resolve(spec.columns_bind), capped);
    if (capped)
      warn_once("ari: table '" + grid_id(w) + "': more than " + std::to_string(kMaxStateColumns) +
                " columns at " + spec.columns_bind + " — the rest dropped");
  }
  const std::vector<TableColumn> &columns = bound ? from_state : spec.columns;
  if (columns.empty())
    return false;
  Backend &b = *backend;
  const std::string id = grid_id(w);
  b.push_id(id.c_str());
  // §5.30 its context menu is over the whole table (a row's is the table's, the row in `event`).
  const bool menu = context_menu_shown(w, ContextMenuOver::Item);
  if (menu)
    b.begin_context_area(context_id(w).c_str(), ContextMenuOver::Item);
  std::string columns_path;
  if (w.layout.resizable) {
    columns_path = resolve("tree." + id + ".columns");
    if (bound) { // widths drawn for another set of columns are not these columns'
      const std::string labels_path = resolve("tree." + id + ".column_labels");
      const std::string labels = table_column_labels(columns);
      bool same = false;
      try {
        cvc::state *kept = read_node(app, labels_path);
        same = kept && kept->value() == labels;
      } catch (const std::exception &) {
      }
      if (!same) {
        write<std::string>(app, columns_path, std::string());
        write<std::string>(app, labels_path, labels);
      }
    }
    const std::vector<float> seed = persisted_sizes(columns_path);
    if (!seed.empty() && (!bound || seed.size() == columns.size()))
      b.seed_grid_columns(seed);
  }
  Layout bound_layout;
  std::string grid = id;
  if (bound) { // the grid these columns make, under an id of their own
    bound_layout = w.layout;
    bound_layout.col_widths.clear();
    for (const TableColumn &c : columns)
      bound_layout.col_widths.push_back(c.width);
    grid += "#" + table_column_set_key(columns);
  }
  if (!b.begin_grid(bound ? bound_layout : w.layout, grid.c_str())) {
    if (menu)
      b.end_context_area();
    b.pop_id();
    return false;
  }
  const std::string sort_path = resolve(!w.bind.empty() ? w.bind : "tree." + id + ".sort");
  TableHeaderContext header{app, b, sort_path, read_string(app, sort_path),
                            [this](const std::string &event) { enqueue(event); }};
  if (emit_table_header(header, columns, w.on)) // a header's click is the table's, not a card's
    ++clicks_fired;
  const int count = spec.rows.empty() ? 0 : eval_count(spec.rows);
  // Rows that select, activate or have a menu: each row's key (row_key: with {i} the row, else
  // its index) and the selection, for the rows' begin_table_row.
  std::shared_ptr<TableRowsLive> live;
  if (spec.select.mode != SelectMode::Off || !spec.select.on_activate.empty() || menu) {
    live = std::make_shared<TableRowsLive>();
    live->menu = menu;
    live->keys.reserve(static_cast<std::size_t>(std::max(0, count)));
    for (int r = 0; r < count; ++r) {
      const std::string idx = std::to_string(r);
      if (spec.row_key.empty()) {
        live->keys.push_back(idx);
        continue;
      }
      const std::string k =
          replace_all(replace_all(spec.row_key, kIndexToken, idx), kKeyToken, idx);
      live->keys.push_back(is_expr(k) ? eval_text(k) : read_string(app, resolve(k)));
    }
    live->selection_path = resolve(!spec.select.selection.empty() ? spec.select.selection
                                                                  : "tree." + id + ".selected");
    live->selected = selection_keys(read_string(app, live->selection_path));
    live->selected_set.insert(live->selected.begin(), live->selected.end());
    live->anchor_key = instance_key();
  }
  WalkFrame leave; // last: its menu, pop_id and the table's tail (leave_node)
  leave.op = WalkFrame::Op::Node;
  leave.w = &w;
  leave.dis = dis;
  leave.rows = live;
  walk_.push_back(std::move(leave));
  WalkFrame after; // then end_grid and the widths written back
  after.op = WalkFrame::Op::Container;
  after.w = &w;
  after.grid = true;
  after.path2 = std::move(columns_path);
  if (w.layout.fill)
    after.fit_path = resolve("tree." + id + ".fit");
  walk_.push_back(std::move(after));
  WalkFrame rows; // first: the rows
  rows.op = WalkFrame::Op::TableRows;
  rows.w = &w;
  rows.count = count;
  rows.columns = columns.size();
  rows.rows = std::move(live);
  walk_.push_back(std::move(rows));
  return true;
}

// A table row that selects, activates or has a menu: the backend draws it (selected or not) and
// says what the user did. A click selects it as selection_click says (writing the key, then
// queueing on_select: with the row); a step of the arrow keys selects the row it went to; a menu
// asked for on a row not selected selects it alone first; a double-click queues on_activate:.
void Runtime::Impl::table_row(TableRowsLive &live, const Widget &w, int row) {
  const RowSelect &sel = w.table->select;
  const int count = static_cast<int>(live.keys.size());
  if (row < 0 || row >= count)
    return;
  TableRowOptions o;
  o.selected = live.selected_set.count(live.keys[static_cast<std::size_t>(row)]) != 0;
  o.select = sel.mode != SelectMode::Off;
  o.multi = sel.mode == SelectMode::Multi;
  o.rows = count;
  const std::string rid = "##row" + std::to_string(row);
  const TableRowEvent e = backend->begin_table_row(rid.c_str(), row, o);
  std::string &anchor = select_anchors[live.anchor_key];
  int acted = -1;
  bool changed = false;
  if (e.clicked) {
    changed = selection_click(sel.mode, live.keys, row, e.ctrl, e.shift, live.selected, anchor);
    acted = row;
  } else if (e.step != 0) {
    const int to = std::clamp(row + e.step, 0, count - 1);
    changed = selection_click(sel.mode, live.keys, to, false, e.shift, live.selected, anchor);
    acted = to;
  }
  if (e.context) {
    if (!o.selected && !changed) {
      changed = selection_click(sel.mode, live.keys, row, false, false, live.selected, anchor);
      acted = row;
    }
    live.menu_row = row;
  }
  if (changed) {
    live.selected_set.clear();
    live.selected_set.insert(live.selected.begin(), live.selected.end());
    write<std::string>(app, live.selection_path, selection_text(live.selected));
    enqueue_values(sel.on_select, table_row_fields(live, acted));
    ++clicks_fired; // a row's click is the table's, not a card's around it
  }
  if (e.activated) {
    enqueue_values(sel.on_activate, table_row_fields(live, row));
    ++clicks_fired;
  }
}

// Kind::Tree: its nodes (emit_tree: the open set at tree.<id>.expanded, the selection at its key,
// else tree.<id>.selected), and with a context_menu: one area around it whose menu gets the node
// it was asked for on (else the first selected) in `event`, after it on the walk. The root is the
// widget's bind; "/" is the app's root.
bool Runtime::Impl::emit_tree_widget(const Widget &w, bool dis) {
  if (!w.tree || w.bind.empty()) // no root: nothing to show (the loader warns)
    return false;
  Backend &b = *backend;
  const TreeSpec &spec = *w.tree;
  const std::string id = grid_id(w);
  const bool menu = context_menu_shown(w, ContextMenuOver::Item);
  if (menu)
    b.begin_context_area(context_id(w).c_str(), ContextMenuOver::Item);
  std::string &anchor = select_anchors[instance_key()];
  TreeContext ctx{
      app,
      b,
      resolve(w.bind), // "/": "", the app's root
      w.bind,
      resolve(!spec.select.selection.empty() ? spec.select.selection : "tree." + id + ".selected"),
      resolve("tree." + id + ".expanded"),
      id,
      anchor,
      [this](const std::string &event, EventValues values) {
        enqueue_values(event, std::move(values));
      },
      [this](const std::string &msg) { warn_once(msg); },
      {}};
  emit_tree(ctx, w);
  if (!menu)
    return false;
  b.end_context_area();
  WalkFrame after; // the rest of the widget after its menu (leave_node)
  after.op = WalkFrame::Op::Node;
  after.w = &w;
  after.dis = dis;
  walk_.push_back(std::move(after));
  emit_context_menu(w, ContextMenuOver::Item, {}, ctx.menu_node);
  return true;
}

// A `repeat` template: the count and the outermost repeat's bookkeeping, then its instances, one a
// step (step_walk, Op::Instances).
void Runtime::Impl::begin_repeat(const Widget &w, bool cell) {
  RepeatInstances live = eval_repeat(w); // capped, fail-safe 0
  // §12 the outermost repeat's instance, for the mount ticks started under it (a nested repeat is
  // a per-frame copy, so its instances are tracked by the outer one's).
  const bool outermost = emitting_repeat_ == nullptr;
  if (outermost && (!mount_ticks_.empty() || !w.scope.empty()))
    sweep_repeated_ticks(&w, live);
  if (outermost)
    emitting_repeat_ = &w; // until its last instance is done (Op::Instances)
  WalkFrame f;
  f.op = WalkFrame::Op::Instances;
  f.w = &w;
  f.count = live.count;
  f.keys = std::move(live.keys);
  f.cell = cell;
  f.outermost = outermost;
  walk_.push_back(std::move(f));
}

Runtime::Impl::RepeatInstances Runtime::Impl::eval_repeat(const Widget &w,
                                                          const std::string *scope) {
  RepeatInstances r;
  if (!w.repeat_children) {
    r.count = eval_count(w.repeat, scope);
    return r;
  }
  // repeat: {children: key}: a child per instance, in name order, read through a link: hole as
  // every read is (a module can repeat over a granted key).
  constexpr std::size_t kMaxRepeat = 4096; // as eval_count's cap
  r.keyed = true;
  const std::string path = scope ? resolve_at(*scope, w.repeat) : resolve(w.repeat);
  try {
    if (cvc::state *n = read_node(app, path))
      r.keys = n->childNames(); // in name order, so has() can look one up
  } catch (const std::exception &e) {
    warn_once("ari: repeat: {children: " + w.repeat + "}: " + e.what());
  }
  if (r.keys.size() > kMaxRepeat) {
    warn_once("ari: repeat: {children: " + w.repeat + "} has " + std::to_string(r.keys.size()) +
              " children, past the cap (" + std::to_string(kMaxRepeat) + ") — clamped");
    r.keys.resize(kMaxRepeat);
  }
  r.count = static_cast<int>(r.keys.size());
  return r;
}

// A grid's child: a plain one is one cell; a `repeat` child a cell per instance. Visibility is
// decided BEFORE the cell advances, so a hidden child or instance takes no cell (else it would
// leave an empty one and shift the siblings after it).
void Runtime::Impl::begin_cells(const Widget &c) {
  if (!c.repeat.empty()) {
    begin_repeat(c, /*cell=*/true);
    return;
  }
  if (!visible(c))
    return;
  backend->grid_next_cell();
  autofocus(c, nullptr);
  next_is_cell = true; // §5.26 a group's fill covers its cell
  emit_node(c);
}

void Runtime::Impl::autofocus(const Widget &inst, const std::string *instance) {
  if (!inst.autofocus)
    return;
  std::string key;
  for (const std::size_t k : emit_path)
    key += std::to_string(k) + ".";
  if (instance)
    key += "#" + *instance;
  if (!autofocus_shown.count(key))
    backend->focus_next_widget();
  autofocus_now.insert(std::move(key));
}

// §5.10 Enter in a form. A scope's end hands an Enter its own default did not take to the group
// around it; a window, a mount and the root keep it, and it ends there unanswered.
void Runtime::Impl::pop_enter_scope() {
  if (enter_scopes_.empty())
    return;
  EnterScope done = std::move(enter_scopes_.back());
  enter_scopes_.pop_back();
  if (!done.pending || done.boundary || enter_scopes_.empty())
    return;
  EnterScope &out = enter_scopes_.back();
  out.pending = true;
  settle_enter(out);
}

void Runtime::Impl::enter_pressed() {
  if (enter_scopes_.empty())
    return;
  EnterScope &e = enter_scopes_.back();
  e.pending = true;
  settle_enter(e); // its default was drawn before the field: it presses now
}

// The button is the first default of every scope around it that has none yet. A scope waiting on
// an Enter presses it, the innermost first; it presses once a walk however many wait.
void Runtime::Impl::default_button_drawn(const Widget &w, bool dis) {
  if (enter_scopes_.empty() || w.on.empty())
    return;
  QueuedAction press{w.on, current_prefix()}; // as enqueue() takes it
  press.functions = current_functions();
  if (menu_event)
    press.event_values = menu_event->fields;
  const bool off = dis || enter_scopes_.back().dis;
  for (auto it = enter_scopes_.rbegin(); it != enter_scopes_.rend(); ++it) {
    if (it->has_default)
      continue;
    it->has_default = true;
    it->default_dis = off;
    it->press = press;
  }
  for (auto it = enter_scopes_.rbegin(); it != enter_scopes_.rend(); ++it)
    settle_enter(*it);
}

void Runtime::Impl::settle_enter(EnterScope &e) {
  if (!e.pending || !e.has_default)
    return;
  e.pending = false;
  if (!e.default_dis) // a disabled default takes the Enter and does nothing, as it takes a click
    queued_events.push_back(e.press);
}

void Runtime::Impl::emit(const Widget &w) {
  run_walk([&] { begin_emit(w); });
}

void Runtime::Impl::begin_emit(const Widget &w) {
  if (!w.repeat.empty()) {
    begin_repeat(w, /*cell=*/false); // each instance under its own id (Op::Instances)
    return;
  }
  if (visible(w)) { // §4: a falsy visible_when hides it + subtree
    autofocus(w, nullptr);
    emit_node(w);
  }
}

// §5.30 a right-click menu's `event`: what it was opened over (`on`: group, viewport, window or
// main, table or tree; a custom widget other than a viewport by its type) and that widget's `id`,
// the menu's `id`, how (`via`) and where (`px`, `py`) it was opened, and the pick at that point
// over a scene view. The pick's fields are always there, empty (hit "0") over a widget that is no
// scene view, so a visible_when: can read them anywhere; they are strings, as a viewport's pick:
// key holds them, but `tags` is a list. Then `extra`: a table's row (`row`, `key`), a tree's node
// (`key`, `path`, `name`, `depth`).
Runtime::Impl::MenuEvent Runtime::Impl::context_event(const Widget &w, ContextMenuOver over,
                                                      const ContextMenuOpen &o,
                                                      const Runtime::ContextPick &pick,
                                                      const EventValues &extra) const {
  namespace se = cvc::state_exec;
  MenuEvent e;
  auto &f = e.fields;
  std::string on = "group";
  if (over == ContextMenuOver::Main)
    on = "main";
  else if (over == ContextMenuOver::Window)
    on = "window";
  else if (w.kind == Kind::Custom)
    on = w.custom_type;
  else if (w.kind == Kind::Table)
    on = "table";
  else if (w.kind == Kind::Canvas)
    on = "canvas";
  else if (w.kind == Kind::Tree)
    on = "tree";
  f.emplace_back("on", se::value_t(on));
  f.emplace_back("id", se::value_t(over == ContextMenuOver::Main                     ? std::string()
                                   : over == ContextMenuOver::Window && w.id.empty() ? w.label
                                                                                     : w.id));
  f.emplace_back("menu", se::value_t(w.context_menu_id));
  f.emplace_back("via", se::value_t(o.via.empty() ? std::string("pointer") : o.via));
  f.emplace_back("px", se::value_t(static_cast<double>(o.x)));
  f.emplace_back("py", se::value_t(static_cast<double>(o.y)));
  std::vector<std::pair<std::string, std::string>> hit;
  if (pick)
    hit = pick();
  const auto field = [&hit](const char *name, const char *dflt) {
    for (const auto &kv : hit)
      if (kv.first == name)
        return kv.second;
    return std::string(dflt);
  };
  for (const char *k : {"node", "x", "y", "z", "i", "j", "k", "value", "axis", "view", "mods"})
    f.emplace_back(k, se::value_t(field(k, "")));
  f.emplace_back("hit", se::value_t(field("hit", "0")));
  std::vector<se::value_t> tags;
  {
    std::istringstream words(field("tags", ""));
    for (std::string t; words >> t;)
      tags.emplace_back(t);
  }
  f.emplace_back("tags", se::make_list(std::move(tags)));
  f.insert(f.end(), extra.begin(), extra.end());
  e.dict = se::make_dict(f);
  return e;
}

void Runtime::Impl::emit_context_menu(const Widget &w, ContextMenuOver over,
                                      const Runtime::ContextPick &pick, const EventValues &extra) {
  // Its instance (a repeated group's menus are apart), and the id the backend keys the popup on.
  const std::string key = instance_key() + (over == ContextMenuOver::Main ? "|main" : "|menu");
  const std::string id = over == ContextMenuOver::Main ? std::string("ctx:main") : context_id(w);
  ContextMenuOpen opened;
  if (!backend->begin_context_menu(id.c_str(), over, opened)) {
    menu_events.erase(key);
    return;
  }
  auto it = menu_events.find(key);
  if (opened.now || it == menu_events.end())
    it = menu_events.insert_or_assign(key, context_event(w, over, opened, pick, extra)).first;
  it->second.walk = walk_no;
  // After its items: the menu event it took the place of back, and end_context_menu
  // (step_walk, Op::ContextMenu).
  WalkFrame after;
  after.op = WalkFrame::Op::ContextMenu;
  after.outer = std::exchange(menu_event, &it->second);
  walk_.push_back(std::move(after));
  // ARIADNE_SHELL.md 4.7 what the granted documents add to it, after its own items.
  emit_contributions(context_contributions(w, over), !w.context_items.empty());
  // Its items, apart from the widget's children in the tree's paths (instance keys, unnamed ids).
  if (!w.context_items.empty()) {
    WalkFrame items;
    items.op = WalkFrame::Op::Children;
    items.items = true;
    items.w = &w;
    walk_.push_back(std::move(items));
  }
}

void Runtime::Impl::emit_node(const Widget &w) {
  if (w.kind == Kind::TrayIcon) // emit_tray draws it, after the bar's menus; not here, where its
    return;                     // tooltip and pointer handlers would land on the item before it
  if (cov_) [[unlikely]]
    cov_emitted(w);
  if (widget_ids && !w.id.empty()) [[unlikely]]
    open_widget_id(w);
  Backend &b = *backend;
  const bool cell = std::exchange(next_is_cell, false); // a grid's cell (§5.26)
  // §4 read-lane: wrap the widget (and its subtree, emitted within the cases) in the
  // backend's disabled scope when a reactive enabled_when/disabled_when says so.
  // §5.32 and a window under a modal one, and the menu bar while one is open.
  const bool dis = disabled(w) || modal_blocked(w);
  // §5.26 the colour scope around one leaf (a button's, a menu item's): drawn in the widget's
  // colour this frame, when it has one.
  const auto tinted = [&](auto &&draw) {
    float rgb[3];
    const bool tint = item_color(w, rgb);
    if (tint)
      b.begin_text_color(rgb);
    const auto r = draw();
    if (tint)
      b.end_text_color();
    return r;
  };
  if (dis)
    b.begin_disabled();
  if (w.font.any()) // ARIADNE_SPEC.md 10.2 its font, over its subtree; closed in emit_node_tail
    b.begin_font(w.font);
  const char *label = w.label.c_str();
  bool inner_click = false; // a group: something inside it took this walk's click
  switch (w.kind) {
  case Kind::Mounts: // ARIADNE_SHELL.md 4.2: each mount open in this slot, in its own scope
    emit_mounts(w);
    break;
  case Kind::AppSettings: // ARIADNE_SHELL.md 4.14: the applications' pages, each in its scope
    emit_app_settings(w);
    break;
  case Kind::Menubar:
    // §5.25 a loaded document's (a repeated one's instance too): one menu of the outer bar
    if (!scope_stack.empty() && is_app_scope(current_prefix()))
      break;
    if (b.begin_main_menu_bar()) {
      ++menubar_depth;
      // §5.22 seed the clock's key before the bar's menus, so a Show clock toggle among them (which
      // seeds with its own default) finds the host's or the document's choice already there.
      read_bool_or_seed(app, resolve(kClockKey), clock_on_by_default() ? 1 : 0);
      read_bool_or_seed(app, resolve(kBellKey), bell_on_by_default() ? 1 : 0); // §5.24
      std::vector<TrayEntry> tray = tray_entries(w);
      const bool collapse = collapse_menus(w, tray);
      // The rest goes on the walk, last first: the bar's own menus, the loaded documents' (§5.25),
      // the Windows menu (§5.9: last unless the document placed it), then the tray, after every
      // menu at the bar's right end, then the bar ends (leave_node).
      WalkFrame after;
      after.op = WalkFrame::Op::Node;
      after.w = &w;
      after.dis = dis;
      walk_.push_back(std::move(after));
      push_then([this, tray = std::move(tray)]() mutable { emit_tray(std::move(tray)); });
      const auto windows_menu_last = [this] {
        if (!windows_menu.placed)
          emit_windows_menu(windows_menu.title);
      };
      // ARIADNE_SHELL.md 4.7 after its own menus, the ones its contributes: adds that it has not
      // got (once a frame, in the document's own first bar).
      const bool contributed = current_prefix() == prefix && !contributed_menus_drawn;
      if (collapse) {
        // §5.23 one menu, its items the bar's menus as submenus. menu_depth stays 0 for it, so a
        // menu titled as the Windows menu still takes the Windows menu's items (§5.9).
        const std::string glyph(icon_glyph("menu", b.unicode_glyphs()));
        if (b.begin_menu(glyph.c_str())) {
          push_then([this] { backend->end_menu(); });
          push_then(windows_menu_last);
          push_then([this] { emit_app_menus(); });
          if (contributed)
            push_then([this] { emit_root_contributed_menus(); });
          emit_children(w);
        }
      } else {
        push_then(windows_menu_last);
        push_then([this] { emit_app_menus(); });
        if (contributed)
          push_then([this] { emit_root_contributed_menus(); });
        emit_children(w);
      }
      return;
    }
    break;

  case Kind::TrayIcon: // drawn by emit_tray, after the bar's menus
    break;

  case Kind::AppMenus: // ARIADNE_SHELL.md 4.9 (SH19) placed in the menu that holds them
    if (menubar_depth > 0 && menu_depth > 0 && app_menu_depth == 0 &&
        windows_menu.app_menus == WindowsMenuPlan::AppMenus::InMenu)
      emit_hosted_apps();
    break;

  case Kind::AppMenu: { // ARIADNE_SHELL.md 4.9 (SH19) one application's menu while it runs
    int k = -1;
    if (!w.bind.empty() && menubar_depth > 0 && app_menu_depth == 0 && !apps_drawn &&
        windows_menu.app_menus == WindowsMenuPlan::AppMenus::InMenu) {
      const std::string id = mount_name_of(w.bind);
      for (std::size_t j : app_children(-1))
        if (!id.empty() && app_id_of(frame_apps[j].scope) == id && !apps_placed_.count(j))
          k = static_cast<int>(j);
    }
    if (k >= 0) {
      apps_placed_.insert(static_cast<std::size_t>(k));
      app_menu(static_cast<std::size_t>(k),
               is_expr(w.label) ? eval_text_or_literal(w.label) : w.label, &w);
    } else if (tinted([&] { return menu_item_action(w); })) {
      enqueue(w.on);
    }
    break;
  }

  case Kind::WindowsMenu: // §5.9: placed here; outside a menubar it is only the document's setting
    if (menubar_depth > 0 && app_menu_depth == 0 && w.bdef)
      emit_windows_menu(w.label.empty() ? windows_menu.title : w.label);
    break;

  case Kind::Menu: {
    // §5.9: a menu straight in the bar with the Windows menu's title takes its items.
    const bool merge = windows_menu.merged && menubar_depth > 0 && menu_depth == 0 &&
                       app_menu_depth == 0 && w.label == windows_menu.title;
    // ARIADNE_SHELL.md 4.7 one of a bar's menus (the document's, or an application's in its menu)
    // takes what the granted documents it loads add to its title, after its own items.
    const bool top = menubar_depth > 0 && menu_depth == 0;
    // ARIADNE_SHELL.md 4.9 (SH19c) a title from state: text that starts with '(' is an expression,
    // computed each frame in the menu's scope, as a menu item's label is (one that fails is shown
    // as written). Under repeat: its {i} is filled in first: a submenu per site, titled by its
    // site.
    const std::string shown = is_expr(w.label) ? eval_text_or_literal(w.label) : w.label;
    if (b.begin_menu(shown.c_str())) {
      ++menu_depth;
      if (cov_) [[unlikely]]
        cov_->realized(w.origin); // ACV-5 a menu: realized when open
      WalkFrame after; // its items, then the Windows menu's when it merges, end_menu (leave_node)
      after.op = WalkFrame::Op::Node;
      after.w = &w;
      after.dis = dis;
      after.flag = merge;
      walk_.push_back(std::move(after));
      if (top)
        emit_contributions(menu_contributions(w.label, w.id), !w.children.empty());
      // ARIADNE_SHELL.md 4.9 (SH19) the menu that holds the applications: theirs after its items
      // (where its `- app_menus` has not placed them), before what is added to it.
      if (top && app_menu_depth == 0 && current_prefix() == prefix &&
          windows_menu.app_menus == WindowsMenuPlan::AppMenus::InMenu &&
          w.label == windows_menu.app_menus_title)
        push_then([this] { emit_hosted_apps(); });
      emit_children(w);
      return;
    }
    if (merge)
      windows_menu_drawn = true; // open or not, it stands for the Windows menu this frame
    break;
  }

  case Kind::MenuItemToggle: {
    const std::string path = resolve(w.bind);
    const bool cur =
        read_bool_or_seed(app, path, w.bdef ? 1 : 0) != 0; // tolerant of "true"/"false"
    const BoolEdit e = tinted([&] { return b.menu_item_toggle(label, cur); });
    if (e.committed) {
      write<int>(app, path, e.value ? 1 : 0);
      if (!w.on.empty())
        enqueue(w.on);
    }
    break;
  }

  case Kind::MenuItemAction:
    if (tinted([&] { return menu_item_action(w); }))
      enqueue(w.on);
    break;

  case Kind::Window: {
    // The stable identity is the id (defaults to the label); the backend keeps a
    // window's geometry keyed on it. Begin/End pair unconditionally.
    const std::string &id = w.id.empty() ? w.label : w.id;
    // The window's open state lives at tree.<id>.open (default open). A closed window is not
    // rendered at all. A `closable:` window's close (X) button (p_open below) flips it, as does a
    // menu_toggle bound to the same key (the built-in Windows menu, §5.9, or the document's own).
    // Only a closable window seeds the key: another is closed only when something set it to 0.
    const std::string open_path = resolve("tree." + id + ".open");
    bool open =
        (w.closable ? read_bool_or_seed(app, open_path, 1) : read_bool_or(app, open_path, 1)) != 0;
    if (!open)
      break; // closed -> skip the geometry seed + body entirely
    // ARIADNE_SHELL_SH20.md F2 its application, and whether that one may take the focus now: a
    // mounted application without the focus, and without the user's recent act, may not (the
    // document's own windows are the window manager's, always). F2 applies as a window opens: one
    // drawn in the last whole frame is showing already.
    const std::string wapp = attention_app_of(current_prefix());
    const bool held_back = !wapp.empty() && !may_take_focus(wapp);
    const std::string backend_id = scope_stack.empty() ? id : id + "@" + current_prefix();
    const bool showing = last_frame_windows_.count(backend_id) != 0;
    if (w.modal && held_back && !showing) { // F2 its modal window waits for its focus to open
      attention_.insert(wapp);
      break;
    }
    if (cov_) [[unlikely]]
      cov_->realized(w.origin); // ACV-5 a window: realized when open
    // §11.4 two-way geometry edge: seed the window from a persisted tree.<id>.geometry (if any)
    // BEFORE opening it, then write the post-interaction geometry back AFTER — so the state node is
    // the authority next frame. The backend never touches cvc::state; it only seeds/reports.
    const std::string geo_path = resolve("tree." + id + ".geometry");
    WindowGeom seed;
    // After forget_layout(), a window's first frame ignores what is persisted: the last document's.
    const bool fresh = windows_forgotten && laid_out.insert(geo_path).second;
    bool have_seed = !fresh && parse_geom(read_string(app, geo_path), seed);
    // §3.0.3b first placement: with no persisted geometry yet, seed the window's INITIAL position
    // from the authored `pos:` (ImGui otherwise stacks every new window at the same default spot,
    // so a declared pos would be dead). Seed as FirstUseEver — the user's drag then persists via
    // tree.<id>.geometry and wins next frame. Authored `size:` already reaches begin_window below;
    // only pos needs this bridge, so a pos-only seed leaves begin_window to apply the size.
    if (!have_seed && w.has_pos) {
      seed.has_pos = true;
      seed.x = w.pos_x;
      seed.y = w.pos_y;
      seed.authored = true;
      have_seed = true;
    }
    if (have_seed)
      b.seed_window_geometry(seed);
    // Raise edge: a one-shot request at tree.<id>.raise (set to "1" by e.g. a "click a user"
    // handler, alongside tree.<id>.open) brings this window to the front this frame. Consume it so
    // it fires once (not every frame). Opening a closed window + raising it = set both keys in the
    // handler.
    const std::string raise_path = resolve("tree." + id + ".raise");
    bool raise = read_string(app, raise_path) == "1";
    bool lift = false; // ARIADNE_SHELL.md 4.12 raised behind a sheet or prompt: without the focus
    bool exempt = wapp.empty(); // SH20 F2 a raise the Runtime wrote, or of the document's window
    if (raise) {
      write<std::string>(app, raise_path, ""); // consume the one-shot
      exempt = runtime_raises_.erase(raise_path) != 0 || exempt;
      if (raise_behind_.erase(raise_path) != 0) {
        lift = true;
        raise = false;
      }
    }
    const bool raised_by_name = raise || lift;
    // A window may BIND its visible title (e.g. a per-peer camera window titled by the peer's
    // name): resolve w.bind as the title when present, else the static label. begin_window uses
    // "title###id", so the title may change each frame while the ###id identity stays stable.
    std::string wtitle = w.label;
    if (!w.bind.empty()) {
      const std::string t = is_expr(w.bind) ? eval_text(w.bind) : read_string(app, resolve(w.bind));
      if (!t.empty())
        wtitle = t;
    }
    // ARIADNE_SHELL.md 4.12 (SH14) a window of a document from a file or the network carries its
    // badge in its title, which the document cannot write (the id stays the backend's identity).
    wtitle += window_badge();
    // §5.9 maximize: tree.<id>.maximized (1: the window fills the screen under the menu bar), and a
    // button in its title bar where the backend has one (`maximizable: false`: none). While it is
    // maximized its geometry is not persisted, so tree.<id>.geometry keeps where it goes back to.
    const std::string max_path = resolve("tree." + id + ".maximized");
    // `maximized: true | phone` is how it starts, until the user (or the document) writes the key.
    const bool start_max =
        w.start_maximized == "true" || (w.start_maximized == "phone" && b.view_is_phone());
    bool maximized = w.maximizable && read_bool_or(app, max_path, start_max ? 1 : 0) != 0;
    const bool can_maximize = w.maximizable && b.next_window_maximize(&maximized);
    if (!can_maximize)
      maximized = false;
    const bool was_maximized = maximized;
    // A window that is maximized now and was not drawn maximized last frame (its button, a double
    // click, or a document writing the key) comes to the front, as it covers the others.
    if (maximized && !maximized_shown.count(max_path)) {
      exempt = exempt && raise; // SH20 F2 a maximize brings it forward as its own raise does
      raise = true;
    }
    // §5.32 a modal window: the backend's modal chrome (before the raise, which its Begin takes),
    // and to the front the frame it opens.
    if (w.modal) {
      const std::string mid = scope_stack.empty() ? id : id + "@" + current_prefix();
      const auto since = modal_since_.find(mid);
      if (since == modal_since_.end())
        raise = true;
      modal_now_[mid] = since == modal_since_.end() ? ++modal_seq_ : since->second;
      modal_raise_[mid] = raise_path; // SH20 F5 activating its owner raises it
      b.next_window_modal();
    }
    // SH20 F2 a raise of a mounted application's window, not the Runtime's, that it may not take
    // the focus with now comes forward without it, and the application asks for attention.
    if (raise && !w.modal && !exempt && held_back) {
      raise = false;
      lift = true;
      attention_.insert(wapp);
    }
    // F5 while a modal prompt shows, a raise of a window that is none comes forward behind it; the
    // user's act (or one F2 lets take the focus) is kept for when the last one closes.
    if (raise && !w.modal && modal_active()) {
      raise = false;
      lift = true;
      pending_ = {PendingAct::Kind::Window, raise_path};
    }
    // F2 a window it opens without the focus opens behind, asking for attention. Its scene's window
    // is the Runtime's (it shows as the application leaves the main view): it asks for nothing.
    if (!raise && held_back && !showing) {
      b.next_window_unfocused();
      if (scope_stack.empty() || id != kSceneWindowId)
        attention_.insert(wapp);
    }
    // F4 the windows coming back after the fullscreen view: the one the Runtime treats as focused
    // takes the focus again, and the others come back without it (a backend would focus each as it
    // appears). F0 the sheet and the ask, drawn after the document's windows, are lifted back over
    // the one that takes it, as when a window takes the focus, and come back without it as well.
    if (!raise && fullscreen_was_ && showing && !w.modal) {
      if (!lift && !modal_active() && focus_on_ == FocusOn::Window && focus_window_ &&
          focus_window_->raise_path == raise_path) {
        raise = true;
        if (!is_prompt_raise(raise_path))
          lift_prompt_over();
      } else {
        b.next_window_unfocused();
      }
    }
    // ARIADNE_SHELL_SH17.md 4.2 it opens with an application that others, asked for later, came
    // before: behind their windows, without the focus, maximized as it starts too.
    if (const std::vector<std::string> behind =
            opens_behind(id, backend_id, w.modal || raised_by_name);
        !behind.empty()) {
      b.next_window_behind(behind);
      b.next_window_unfocused();
    } else if (raise)
      b.focus_next_window();
    else if (lift)
      b.raise_next_window();
    b.next_window_resizable(w.resizable);
    b.next_window_drag_anywhere(w.drag_anywhere); // §5.9
    // The backend's identity for it (backend_id, above): a mounted document's window is its own,
    // apart from the same id in the document or in another mount of the same document (§5.25: one
    // loaded twice).
    const bool visible = b.begin_window(wtitle.c_str(), backend_id.c_str(), w.size, w.frame_border,
                                        w.closable ? &open : nullptr);
    note_window(b, backend_id, raise_path); // ARIADNE_SHELL.md 4.6 the focus and the pointer
    if (can_maximize && maximized != was_maximized)
      write<int>(app, max_path, maximized ? 1 : 0); // its button
    if (maximized)
      maximized_now.insert(max_path);
    // Persist the current geometry. When the backend can't report a size (a collapsed window),
    // back-fill it from the seed so a collapse doesn't clobber the stored content size.
    WindowGeom persist = b.window_geometry();
    if (!persist.has_size && have_seed && seed.has_size) {
      persist.w = seed.w;
      persist.h = seed.h;
      persist.has_size = true;
    }
    if ((persist.has_pos || persist.has_size) && !was_maximized && !maximized)
      write<std::string>(app, geo_path, format_geom(persist));
    if (visible) {
      b.push_id(id.c_str());
      // §5.30 its right-click menu: over its body, inside the window (one with items, its own or
      // added, ARIADNE_SHELL.md 4.7)
      if (context_menu_shown(w, ContextMenuOver::Window))
        b.begin_context_area(context_id(w).c_str(), ContextMenuOver::Window);
      // After its body: the backdrop and context area end, its menu, pop_id, end_window and the
      // open state written (leave_node).
      WalkFrame after;
      after.op = WalkFrame::Op::Node;
      after.w = &w;
      after.dis = dis;
      after.flag = open;
      after.path = open_path;
      after.backdrop = open_backdrop(w, /*window=*/true); // §5.12
      walk_.push_back(std::move(after));
      push_enter_scope(/*boundary=*/true, dis); // §5.10 its fields' Enter stops at it
      emit_container(w); // §3.0.3b: the window body honours w.layout
      return;
    }
    b.end_window();
    if (w.closable)
      write<int>(app, open_path, open ? 1 : 0); // the close (X) button may have cleared `open`
    break;
  }

  case Kind::Group: {
    // A group with an id scopes its children's identities, as a window does: two groups can each
    // hold a "Change" button.
    if (!w.id.empty())
      b.push_id(w.id.c_str());
    // §5.30 its right-click menu is over all of it (the document root's is the main view's, which
    // render() opens after the walk).
    const bool menu = &w != &root && context_menu_shown(w, ContextMenuOver::Item);
    if (menu)
      b.begin_context_area(context_id(w).c_str(), ContextMenuOver::Item);
    // §4.6 a group with pointer handlers of its own, or `hover: highlight`, is one item over its
    // whole area (a feed's card): named by its id:, else by its place in the tree, so two unnamed
    // ones never share a backend id.
    const bool item =
        !w.on_click.empty() || !w.on_hover.empty() || !w.on_hover_end.empty() || w.hover_highlight;
    if (item) {
      ItemGroupOptions o;
      o.focusable = !w.on_click.empty();
      o.highlight = w.hover_highlight;
      b.begin_item_group(item_id(w).c_str(), o);
    }
    // After its children: the backdrop and item group end, its menu, pop_id (leave_node).
    WalkFrame after;
    after.op = WalkFrame::Op::Node;
    after.w = &w;
    after.dis = dis;
    after.item = item;
    after.count = clicks_fired;
    after.backdrop = open_backdrop(w, /*window=*/false, cell); // §5.12, §5.26
    walk_.push_back(std::move(after));
    // §5.10 a form of its own; the root and a mount (a loaded document) keep their Enter inside
    push_enter_scope(&w == &root || !w.scope.empty(), dis);
    emit_container(w); // §3.0.3b: a group honours w.layout (grid / vertical)
    return;
  }

  case Kind::Text:
    if (!w.copy.empty()) // §5.28 its context menu's Copy
      b.next_item_copy(w.copy);
    if (w.has_runs) { // §5.20 rich text: styled runs and links in a paragraph
      emit_rich_text(w, label, inner_click);
      break;
    }
    if (w.literal_text) {
      // §5.11 emoji: the caption's `:name:`s as pictures, where the backend draws them in a line.
      if (!w.emoji.empty() && emit_text_runs(w, "", label, true))
        break;
      // A colour (§5.26: written, or computed this frame) -> the *_colored leaf; else the plain
      // draw.
      float tint[3];
      if (item_color(w, tint))
        b.text_line_colored(label, tint);
      else
        b.text_line(label);
    } else {
      // §4 read-lane (homoiconic): a `bind` that is an s-expression (starts with '(') is a
      // COMPUTED value re-evaluated each frame, not a state path. State paths never start
      // with '(', so this is unambiguous. Read-only, bounded, fail-safe empty.
      const std::string val =
          is_expr(w.bind) ? eval_text(w.bind) : read_string(app, resolve(w.bind));
      if (!w.emoji.empty() && emit_text_runs(w, label, val, false))
        break;
      float tint[3];
      if (item_color(w, tint))
        b.text_value_colored(label, val, tint);
      else
        b.text_value(label, val);
    }
    break;

  case Kind::Separator:
    b.separator();
    break;

  case Kind::MessageDialog: // §5.32 nothing of its own: the Runtime's dialog, while its key is true
  case Kind::FileDialog:
    emit_dialog_widget(w);
    break;

  case Kind::Spinner: {
    // The host's frame clock turns it, whatever the document's programs are doing; disabled, it
    // stands still. A bind (a state path, or a computed expression) is its label.
    const std::string text = w.bind.empty()    ? w.label
                             : is_expr(w.bind) ? eval_text(w.bind)
                                               : read_string(app, resolve(w.bind));
    b.spinner(text.c_str(), dis ? 0.0 : frame_t, w.ascii_glyphs);
    break;
  }

  case Kind::Progress: {
    // Read-only: the number (a state path or a computed expression) placed in [lo, hi].
    const std::string v = is_expr(w.bind) ? eval_text(w.bind) : read_string(app, resolve(w.bind));

    const double x = v.empty() ? w.lo : std::strtod(v.c_str(), nullptr);
    const double span = w.hi - w.lo;
    const double f = span > 0.0 && std::isfinite(x) ? (x - w.lo) / span : 0.0;
    std::string overlay;
    if (!w.overlay.empty())
      overlay = is_expr(w.overlay) ? eval_text(w.overlay) : read_string(app, resolve(w.overlay));
    b.progress_bar(label, static_cast<float>(f < 0.0 ? 0.0 : (f > 1.0 ? 1.0 : f)), overlay);
    break;
  }

  case Kind::Plot: {
    // Read-only: the comma-separated numbers (a state path or a computed expression), oldest
    // first; anything that is not a number is skipped.
    const std::string v = is_expr(w.bind) ? eval_text(w.bind) : read_string(app, resolve(w.bind));
    std::vector<float> values;
    for (std::size_t i = 0; i <= v.size();) {
      const std::size_t j = std::min(v.find(',', i), v.size());
      const std::string item = v.substr(i, j - i);
      char *end = nullptr;
      const double x = std::strtod(item.c_str(), &end);
      if (end != item.c_str() && std::isfinite(x))
        values.push_back(static_cast<float>(x));
      i = j + 1;
    }
    std::string overlay;
    if (!w.overlay.empty())
      overlay = is_expr(w.overlay) ? eval_text(w.overlay) : read_string(app, resolve(w.overlay));
    // Its title: an expression worked out each frame on the read lane, as a menu item's label is
    // (under repeat: its {i} filled in first), else as written. The title as written stays its id.
    const std::string title = is_expr(w.label) ? eval_text_or_literal(w.label) : w.label;
    b.plot_lines(title.c_str(), values, w.lo, w.hi, overlay, w.plot_height, label);
    break;
  }

  case Kind::Chart: {
    ChartContext ctx{app,
                     b,
                     [this](const std::string &bind) { return resolve(bind); },
                     [this](const std::string &expr) { return eval_text(expr); },
                     [this](const std::string &expr) { return eval_text_or_literal(expr); },
                     [this](const std::string &event) { enqueue(event); },
                     [this](const std::string &msg) { warn_once(msg); },
                     chart_caches,
                     chart_hidden,
                     chart_views,
                     chart_frame};
    emit_chart(ctx, w);
    break;
  }

  case Kind::Heatmap: {
    HeatmapContext ctx{app,
                       b,
                       [this](const std::string &bind) { return resolve(bind); },
                       [this](const std::string &expr) { return eval_text_or_literal(expr); },
                       [this](const std::string &path) { return ensure_reactive().written(path); },
                       [this](const std::string &event, const HeatmapCellEvent &cell) {
                         enqueue_cell(event, cell);
                       },
                       [this](const std::string &msg) { warn_once(msg); },
                       heatmap_caches,
                       chart_frame};
    ctx.show_tooltip = [this, &w](const std::string &tip) { emit_tooltip(w, tip); }; // §10.2
    if (emit_heatmap(ctx, w)) // a cell's click is the heatmap's, not a clickable card's around it
      ++clicks_fired;
    break;
  }

  case Kind::Canvas: {
    // ARIADNE_CANVAS.md 3.7: its right-click menu is over all of it, its event naming the shape
    // and the point where it opened.
    const bool shown_menu = context_menu_shown(w, ContextMenuOver::Item);
    if (shown_menu)
      b.begin_context_area(context_id(w).c_str(), ContextMenuOver::Item);
    CanvasEmitted got;
    if (w.bind.empty()) {
      b.text_value(label, "(a canvas with no bind:)");
    } else {
      CanvasContext ctx{app,
                        b,
                        [this](const std::string &bind) { return resolve(bind); },
                        [this](const std::string &expr) { return eval_text(expr); },
                        [this](const std::string &expr) { return eval_text_or_literal(expr); },
                        [this](const std::string &path) { return ensure_reactive().written(path); },
                        [this](const std::string &event, const CanvasPointerEvent &p) {
                          enqueue_canvas(event, p);
                        },
                        [this](const std::string &src, const std::string &auth) {
                          return canvas_picture(src, auth);
                        },
                        [this](const std::string &msg) { warn_once(msg); },
                        canvas_caches,
                        chart_frame};
      ctx.instance = w.id.empty() ? instance_key() : w.id + "@" + instance_key();
      ctx.disabled = dis;
      ctx.show_tooltip = [this, &w](const std::string &tip) { emit_tooltip(w, tip); }; // §10.2
      ctx.has_background = backdrop_of(w, false, false, ctx.background);
      got = emit_canvas(ctx, w);
      if (got.took) // a click on it is the canvas's, not a clickable card's around it
        ++clicks_fired;
    }
    if (shown_menu) {
      b.end_context_area();
      WalkFrame after; // the rest of the widget after its menu (leave_node)
      after.op = WalkFrame::Op::Node;
      after.w = &w;
      after.dis = dis;
      walk_.push_back(std::move(after));
      namespace se = cvc::state_exec;
      EventValues at;
      at.emplace_back("shape", se::value_t(got.over ? got.shape : std::string()));
      at.emplace_back("cx", se::value_t(got.cx));
      at.emplace_back("cy", se::value_t(got.cy));
      emit_context_menu(w, ContextMenuOver::Item, {}, at);
      return;
    }
    break;
  }

  case Kind::Table: // the header row, then its rows on the walk; its end is leave_node's
    if (begin_table(w, dis))
      return;
    break;

  case Kind::Tree: // with a menu, its end is leave_node's
    if (emit_tree_widget(w, dis))
      return;
    break;

  case Kind::Settings: {
    if (!settings_watch) {
      settings_watch = std::make_shared<SettingsWatch>();
      settings_watch_conn = cvc::state::instance(app).childChanged.connect(
          [watch = settings_watch](const std::string &path) { watch->note(path); });
    }
    SettingsContext ctx{app,
                        b,
                        [this](const std::string &bind) { return resolve(bind); },
                        [this](const std::string &event) { enqueue(event); },
                        [this](const std::string &msg) { warn_once(msg); },
                        *settings_watch,
                        settings_caches,
                        chart_frame};
    emit_settings(ctx, w);
    break;
  }

  case Kind::Checkbox: {
    const std::string path = resolve(w.bind);
    const bool cur =
        read_bool_or_seed(app, path, w.bdef ? 1 : 0) != 0; // tolerant of "true"/"false"
    const BoolEdit e = b.checkbox(label, cur);
    if (e.committed) {
      write<int>(app, path, e.value ? 1 : 0);
      user_wrote(path);
      if (!w.on.empty()) // fire AFTER the write so the handler sees the new value in state
        enqueue(w.on);
    }
    break;
  }

  case Kind::SliderInt: {
    const std::string path = resolve(w.bind);
    const int cur = read_or_seed<int>(app, path, w.idef);
    int lo = w.ilo, hi = w.ihi;
    if (w.range_from_key) {
      double klo = lo, khi = hi;
      key_range(app, path, klo, khi);
      lo = static_cast<int>(std::lround(klo));
      hi = std::max(lo, static_cast<int>(std::lround(khi)));
    }
    const IntEdit e = b.slider_int(label, path.c_str(), cur, lo, hi);
    if (e.committed || (e.changed && !w.commit_on_release)) // live while dragged, by default
      write<int>(app, path, e.value);
    if (e.committed && !w.on.empty()) // on: fires once per commit (drag end / key step), not
      enqueue(w.on);                  // every live frame of a drag
    break;
  }

  case Kind::SliderFloat: {
    const std::string path = resolve(w.bind);
    const double cur = read_or_seed<double>(app, path, w.def);
    double lo = w.lo, hi = w.hi;
    if (w.range_from_key)
      key_range(app, path, lo, hi);
    const DoubleEdit e = w.log_scale
                             ? b.slider_double_log(label, path.c_str(), cur, lo, hi, w.fmt.c_str())
                             : b.slider_double(label, path.c_str(), cur, lo, hi, w.fmt.c_str());
    if (e.committed || (e.changed && !w.commit_on_release))
      write<double>(app, path, e.value);
    if (e.committed && !w.on.empty())
      enqueue(w.on);
    break;
  }

  case Kind::Combo:
  case Kind::Radio: {
    // §4 read-lane: options are either a static list or a computed expression re-evaluated
    // each frame. A local holds the computed list so its lifetime spans the emit.
    std::vector<std::string> computed;
    if (!w.options_expr.empty())
      computed = eval_options(w.options_expr);
    const std::vector<std::string> &opts = w.options_expr.empty() ? w.options : computed;
    if (opts.empty())
      break;
    // A `values:` list (validated equal-length at load, static options only) maps each displayed
    // option to the value STORED in the key (e.g. an int); otherwise the key holds the option TEXT.
    const bool mapped =
        !w.values.empty() && w.options_expr.empty() && w.values.size() == opts.size();
    const std::vector<std::string> &store = mapped ? w.values : opts;
    const std::string path = resolve(w.bind);
    const std::string fallback = w.sdef.empty() ? store.front() : w.sdef;
    const std::string cur = read_or_seed<std::string>(app, path, fallback);
    int idx = 0;
    for (std::size_t i = 0; i < store.size(); ++i)
      if (store[i] == cur) { // match the STORED value (or text), display opts[idx]
        idx = static_cast<int>(i);
        break;
      }
    // §5.26 a radio's colour: one for all of it, or one per option.
    const std::vector<ItemColor> tint =
        w.kind == Kind::Radio ? item_colors(w) : std::vector<ItemColor>();
    IndexEdit e;
    if (w.kind != Kind::Radio)
      e = b.combo(label, idx, opts); // DISPLAY the labels
    else if (tint.size() > 1)
      e = b.radio_colored(label, idx, opts, w.radio_row, tint);
    else if (!tint.empty() && tint.front().set) {
      b.begin_text_color(tint.front().rgb);
      e = b.radio(label, idx, opts, w.radio_row);
      b.end_text_color();
    } else
      e = b.radio(label, idx, opts, w.radio_row);
    if (e.changed && e.index >= 0 && e.index < static_cast<int>(store.size())) {
      write<std::string>(app, path, store[e.index]); // store the mapped value (or the text)
      user_wrote(path);
      if (!w.on.empty())
        enqueue(w.on);
    }
    break;
  }

  case Kind::Tabs: {
    // The tabs: the children's titles, or (a bar alone) the options. `bind` holds the selected
    // tab's title (or, with values:, its value); without one the selection is kept per widget.
    std::vector<std::string> computed;
    if (w.children.empty() && !w.options_expr.empty())
      computed = eval_options(w.options_expr);
    const std::vector<std::string> &titles = !w.children.empty()      ? w.tab_titles
                                             : w.options_expr.empty() ? w.options
                                                                      : computed;
    if (titles.empty())
      break;
    const bool mapped = w.children.empty() && !w.values.empty() && w.options_expr.empty() &&
                        w.values.size() == titles.size();
    const std::vector<std::string> &store = mapped ? w.values : titles;
    const std::string id = w.id.empty() ? std::string("tabs:") + w.label : w.id;
    const std::string path = resolve(!w.bind.empty() ? w.bind : "tree." + id + ".tab");
    const std::string fallback = w.sdef.empty() ? store.front() : w.sdef;
    const std::string cur = read_or_seed<std::string>(app, path, fallback);
    int idx = 0;
    for (std::size_t i = 0; i < store.size(); ++i)
      if (store[i] == cur) {
        idx = static_cast<int>(i);
        break;
      }
    b.push_id(id.c_str());
    const IndexEdit e = b.tab_bar(label, id.c_str(), idx, titles);
    if (e.changed && e.index >= 0 && e.index < static_cast<int>(store.size()) && e.index != idx) {
      write<std::string>(app, path, store[e.index]);
      idx = e.index;
      if (!w.on.empty())
        enqueue(w.on);
    }
    if (!w.children.empty()) {
      WalkFrame after; // pop_id after the tab's subtree (leave_node)
      after.op = WalkFrame::Op::Node;
      after.w = &w;
      after.dis = dis;
      walk_.push_back(std::move(after));
      begin_emit(w.children[static_cast<std::size_t>(idx)]); // only the selected tab's subtree
      return;
    }
    b.pop_id();
    break;
  }

  case Kind::List: {
    // Rows of a state array: the count at bind, row i at bind.i, each showing its list_field.
    const std::string path = resolve(w.bind);
    const std::string cur_path =
        w.list_current.empty() ? path + ".current" : resolve(w.list_current);
    constexpr int kMaxRows = 100000;
    int count = 0;
    try {
      count = std::clamp(std::stoi(read_string(app, path)), 0, kMaxRows);
    } catch (...) {
      count = 0;
    }
    std::vector<std::string> items;
    items.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i)
      items.push_back(read_string(app, path + "." + std::to_string(i) + "." + w.list_field));
    int current = -1;
    try {
      current = std::stoi(read_string(app, cur_path));
    } catch (...) {
      current = -1;
    }
    if (current >= count)
      current = count - 1;
    if (current < -1)
      current = -1;
    ListOptions o;
    o.add = w.list_add;
    o.remove = w.list_remove;
    o.rows = w.list_rows;
    const std::string id = w.id.empty() ? std::string("list:") + path : w.id;
    b.push_id(id.c_str());
    const ListEdit e = b.list(label, id.c_str(), current, items, o);
    b.pop_id();
    cvc::state &root = cvc::state::instance(app);
    if (e.selected && e.index >= 0 && e.index < count && e.index != current) {
      write<std::string>(app, cur_path, std::to_string(e.index));
      current = e.index;
      if (!w.on.empty())
        enqueue(w.on);
    }
    if (e.add && w.list_add && count < kMaxRows) {
      // A new last row: the new_item fields ("{n}": its number from 1), then the count, then the
      // selection on it, so a watcher of the count sees the row's fields already there.
      const std::string row = path + "." + std::to_string(count);
      for (const auto &f : w.list_new) {
        std::string v = f.second;
        for (std::size_t at = v.find("{n}"); at != std::string::npos; at = v.find("{n}", at))
          v.replace(at, 3, std::to_string(count + 1));
        write<std::string>(app, row + "." + f.first, v);
      }
      if (w.list_new.empty())
        write<std::string>(app, row + "." + w.list_field, std::to_string(count + 1));
      write<std::string>(app, path, std::to_string(count + 1));
      write<std::string>(app, cur_path, std::to_string(count));
      if (!w.on_add.empty())
        enqueue(w.on_add);
    } else if (e.remove && w.list_remove && current >= 0 && current < count) {
      // The selected row goes: each row after it moves up one (its subtree copied over the one
      // before), the last row's subtree is deleted, and the count drops.
      for (int i = current; i + 1 < count; ++i) {
        cvc::state &dst = root(path + "." + std::to_string(i));
        cvc::state &src = root(path + "." + std::to_string(i + 1));
        const boost::property_tree::ptree values = src.ptree();
        dst.reset(false); // its children destroyed: the next row's fields replace them
        dst.ptree(values);
      }
      root(path).removeChild(std::to_string(count - 1));
      write<std::string>(app, path, std::to_string(count - 1));
      write<std::string>(app, cur_path, std::to_string(std::min(current, count - 2)));
      if (!w.on_remove.empty())
        enqueue(w.on_remove);
    }
    break;
  }

  case Kind::InputText: {
    const std::string path = resolve(w.bind);
    const std::string cur = read_or_seed<std::string>(app, path, w.sdef);
    const StringEdit e = b.input_text(label, path.c_str(), cur, w.password);
    note_text_field(b); // ARIADNE_SHELL.md 4.6 a field being typed into keeps keys from mounts
    if (e.committed) {
      write<std::string>(app, path, e.value);
      user_values[path] = e.value; // the user's own (4.14: a main window link they typed)
      user_wrote(path);
      if (!w.on.empty()) // send-on-commit (e.g. a chat box's Enter) — fire AFTER the write so the
        enqueue(w.on);   // handler sees the committed value in state
    }
    if (e.entered && !dis)
      enter_pressed(); // §5.10 after its own on:, the form's default button
    break;
  }

  case Kind::MessageInput: {
    const std::string path = resolve(w.bind);
    const std::string cur = read_or_seed<std::string>(app, path, w.sdef);
    MessageInputOptions o;
    o.hint = w.hint;
    o.multiline = w.multiline;
    o.max_lines = w.max_lines;
    o.max_length = w.max_length;
    o.send = w.send;
    o.live = w.live || !w.on_change.empty();
    const MessageEdit e = b.message_input(label, path.c_str(), cur, o);
    note_text_field(b);
    if (e.submitted) {
      write<std::string>(app, path, std::string()); // sent: the draft is done with
      enqueue_fields(w.on, {{"text", e.value}});    // a program reads (get-attr event "text")
      enqueue_latest(path, w.on_change, {{"text", std::string()}});
    } else if (o.live && e.changed) {
      write<std::string>(app, path, e.value);                 // live: the draft as it is typed
      enqueue_latest(path, w.on_change, {{"text", e.value}}); // keys between drains: the last
    } else if (e.committed) {
      write<std::string>(app, path, e.value); // focus left: keep the draft
    }
    break;
  }

  case Kind::TextView: {
    // Read-only: the text at a state path, or a computed expression's. The backend keeps its
    // scroll position under the bound path, or the widget's place in the tree for an expression.
    const bool computed = is_expr(w.bind);
    std::string key = computed ? std::string() : resolve(w.bind);
    const std::string text = computed ? eval_text(w.bind) : read_string(app, key);
    if (computed) {
      key = current_prefix() + "#text_view";
      for (const std::size_t k : emit_path)
        key += "." + std::to_string(k);
    }
    TextViewOptions o;
    o.height = static_cast<float>(w.view_height);
    o.follow = w.follow;
    o.wrap = w.wrap;
    const TextViewEvent e = b.text_view(label, key.c_str(), text, o);
    if (e.at_top && !dis && !w.on_top.empty())
      enqueue(w.on_top);
    break;
  }

  case Kind::InputInt: {
    const std::string path = resolve(w.bind);
    const int cur = read_or_seed<int>(app, path, w.idef);
    const StringEdit e = b.input_text(label, path.c_str(), std::to_string(cur), false);
    note_text_field(b);
    if (e.committed) {
      int next = cur; // fail-safe: a non-numeric entry keeps the current value
      try {
        next = std::stoi(e.value);
      } catch (const std::exception &) {
      }
      if (w.ilo != w.ihi) { // clamp only when a real range was authored
        if (next < w.ilo)
          next = w.ilo;
        if (next > w.ihi)
          next = w.ihi;
      }
      write<int>(app, path, next);
      if (!w.on.empty())
        enqueue(w.on);
    }
    if (e.entered && !dis)
      enter_pressed(); // §5.10
    break;
  }

  case Kind::Color: {
    const std::string path = resolve(w.bind);
    const std::string dflt = w.sdef.empty() ? std::string("1,1,1") : w.sdef;
    const std::string cur = read_or_seed<std::string>(app, path, dflt);
    float rgb[3] = {1.0f, 1.0f, 1.0f};
    parse_rgb3(cur, rgb); // leaves the 1,1,1 default on a parse failure
    const ColorEdit e = w.fmt == "hex" ? b.color_hex(label, rgb) : b.color(label, rgb);
    if (!e.drawn) {
      b.text_value(label, cur); // a backend with no colour widget -> show the "r,g,b" value
      break;
    }
    if (e.committed) {
      write<std::string>(app, path, format_rgb3(e.rgb)); // store "r,g,b"
      user_wrote(path);
      if (!w.on.empty())
        enqueue(w.on);
    }
    break;
  }

  case Kind::Video:
  case Kind::Audio:
    emit_player(w, label); // §5.13
    break;

  case Kind::Image: {
    // §5.13 `fullscreen: true`: the picture is one item that takes focus, and a click on it (Enter,
    // in a terminal) shows it alone, filling the window. In that view a click on it leaves.
    const bool opens = w.fullscreen_control && !in_fullscreen && b.capabilities().fullscreen_view;
    if (opens) {
      ItemGroupOptions o;
      o.focusable = true;
      b.begin_item_group(item_id(w).c_str(), o);
    }
    // The image name: a bound key's value (a combo can switch rasters) else the static src. Either
    // may be a computed expression, and either may be a URI (§5.11), which the cache loads.
    const std::string src = is_expr(w.src) ? eval_text(w.src) : w.src;
    const std::string name =
        w.bind.empty() ? src
                       : (is_expr(w.bind) ? eval_text(w.bind)
                                          : read_or<std::string>(app, resolve(w.bind), src));
    if (media::is_video_uri(name)) { // §5.13 a video avatar or picture: a decorative video
      Widget vw = w;
      vw.kind = Kind::Video;
      vw.src = name;
      vw.bind.clear();
      vw.controls = false;
      vw.autoplay = vw.loop = vw.muted = true;
      vw.fullscreen_control = false;         // the picture's, above
      if (vw.img_h <= 0 && vw.img_fill <= 0) // one that fills the width takes its frames' shape
        vw.img_h = media::placeholder_height(static_cast<int>(vw.img_size), 0, vw.img_shape);
      emit_player(vw, label);
    } else if (media::is_uri(name)) {
      emit_media_image(w, name, label);
    } else {
      // A host-published picture: in the fullscreen view, fitted to it; else at its width.
      const bool drew = in_fullscreen
                            ? b.draw_image_fit(name.c_str(), static_cast<float>(w.img_size),
                                               static_cast<float>(w.img_h))
                            : b.draw_image(name.c_str(), static_cast<float>(fill_width(w)));
      if (!drew) // a backend with no image path -> show the name as text
        b.text_value(w.label.empty() ? "image" : w.label.c_str(),
                     name.empty() ? std::string("(no image)") : name);
    }
    if (!media::is_video_uri(name))
      emit_badge(w); // a video URL's player drew its own
    if (opens) {
      b.end_item_group();
      if (b.item_clicked()) {
        open_fullscreen(w);
        ++clicks_fired; // the picture's, not a clickable card's around it
      }
    } else if (in_fullscreen && b.item_clicked()) {
      fullscreen_exit = true;
    }
    break;
  }

  case Kind::Button: {
    // §5.27 a picture in place of the label, and the chosen one of a row drawn pressed in. A plain
    // button goes the way it always has.
    bool hit = false;
    if (w.button_icon.empty() && w.selected.empty()) {
      hit = tinted([&] { return b.button(label); });
    } else {
      ButtonLook look;
      look.icon_h = w.icon_size;
      look.selected = w.selected == "true" || (is_expr(w.selected) && predicate(w.selected, false));
      const std::string icon = is_expr(w.button_icon) ? eval_text(w.button_icon) : w.button_icon;
      if (media::is_uri(icon) && !media::is_video_uri(icon)) {
        // Fetched and kept as an image:'s picture is, at its own shape: the label shows until it is
        // ready, and if it fails. Three times the height it's drawn (a line, about 16 px, unless
        // icon_size: says), so a phone's dense screen gets a sharp one.
        media::ImageRequest rq;
        rq.uri = icon;
        rq.scope = current_prefix(); // fetched as its principal (ARIADNE_SHELL.md 4.12)
        rq.auth = w.media_auth;
        rq.w = 3 * std::max(16, static_cast<int>(std::lround(w.icon_size)));
        media::ImageView v;
        const std::string name = media_picture(rq, v);
        if (v.status == media::LoadStatus::Ready)
          look.icon = name;
      } else if (!icon.empty() && !media::is_uri(icon)) {
        look.icon = icon; // a host-published picture
      }
      hit = tinted([&] { return b.button_with(label, look); });
    }
    if (hit) {
      enqueue(w.on);
      ++clicks_fired; // the click is the button's, not a group's around it (§4.6)
    }
    if (w.default_button)
      default_button_drawn(w, dis); // §5.10 Enter in its form's fields presses it
    break;
  }

  case Kind::TfEditor: {
    TfEditorContext ctx{app,
                        b,
                        [this](const std::string &bind) { return resolve(bind); },
                        [this](const std::string &event) { enqueue(event); },
                        [this](const std::string &msg) { warn_once(msg); },
                        tf_caches,
                        chart_frame};
    ctx.instance = w.id.empty() ? instance_key() : w.id + "@" + instance_key();
    emit_tf_editor(ctx, w);
    break;
  }

  case Kind::Custom: {
    // Three ways a custom widget renders, in priority order:
    //  1. a COMPOSITIONAL fn (register_widget_type) — composes built-ins through a
    //     context that reuses the core's binding; works on every backend;
    //  2. else the BACKEND's novel-primitive escape (custom_widget) — the core reads
    //     the bound value, hands it in, and writes back on the committed edge;
    //  3. else a placeholder (neither knows this type).
    // §5.30 its right-click menu is over all of it; a scene view (a viewport) adds its pick.
    const bool shown_menu = context_menu_shown(w, ContextMenuOver::Item);
    if (shown_menu)
      b.begin_context_area(context_id(w).c_str(), ContextMenuOver::Item);
    Runtime::ContextPick pick;
    if (const WidgetEmitFn fn = lookup_widget(app, w.custom_type)) {
      WidgetEmitContext ctx;
      // A child is drawn where the fn asks for it, between its own calls: a walk of its own, which
      // returns once the child's subtree is drawn. (Only this nests natively, a level per custom
      // widget whose fn draws a custom widget.)
      ctx.emit = [this](const Widget &child) { emit(child); };
      ctx.read = [this](const std::string &bind) { return read_string(app, resolve(bind)); };
      ctx.fire = [this](const std::string &event) { enqueue(event); };
      fn(w, ctx);
    } else {
      const std::string path = w.bind.empty() ? std::string() : resolve(w.bind);
      const std::string cur = w.bind.empty() ? std::string() : read_string(app, path);
      b.set_custom_scope(current_prefix()); // where its bind: resolved, for keys of its own
      CustomEdit e = b.custom_widget(w.custom_type.c_str(), cur, w);
      b.set_custom_scope(std::string());
      if (!e.handled)
        b.text_line(("[" + w.custom_type + "?]").c_str()); // neither composed nor backend-drawn
      else if (e.committed && !w.bind.empty())
        write<std::string>(app, path, e.value);
      if (e.handled && !e.fire.empty()) // an event it raised, with its fields
        enqueue_fields(e.fire, std::move(e.fields));
      for (CustomEdit::Event &ev : e.events) // and any more, in order
        if (e.handled && ev.document)
          enqueue_document_fields(ev.fire, std::move(ev.fields));
        else if (e.handled)
          enqueue_fields(ev.fire, std::move(ev.fields));
      if (e.handled)
        pick = std::move(e.context_pick);
    }
    if (shown_menu) {
      b.end_context_area();
      WalkFrame after; // the rest of the widget after its menu (leave_node)
      after.op = WalkFrame::Op::Node;
      after.w = &w;
      after.dis = dis;
      walk_.push_back(std::move(after));
      emit_context_menu(w, ContextMenuOver::Item, pick);
      return;
    }
    break;
  }
  }
  emit_node_tail(w, dis, inner_click);
}

// §10.2 a tooltip with its options. A colour from a key or an expression is read each frame, as
// §10.2 `color:`'s. The picture is named as an image:'s is (bind: else src:, each text or an
// expression), and is looked up only while the tooltip can show, so a picture by URI is fetched
// when it is wanted, not for every widget that has one. A URI is fitted to a box as wide as the
// tooltip's width: or max_width: in px (512 px with neither), at the display's scale; until it has
// loaded, and when it failed, there is no picture.
void Runtime::Impl::emit_tooltip(const Widget &w, const std::string &text) {
  const TooltipSpec &sp = w.tooltip_spec;
  if (!sp.any()) {
    if (!text.empty())
      backend->set_tooltip(text.c_str());
    return;
  }
  TooltipOptions o = sp.look;
  const auto colour = [&](const std::string &src, ItemColor &c) {
    if (src.empty())
      return;
    const std::vector<ItemColor> v = eval_colors(src);
    c = v.empty() ? ItemColor() : v.front();
  };
  colour(sp.color_src, o.color);
  colour(sp.background_src, o.background);
  colour(sp.border_src, o.border);
  if ((!sp.image_src.empty() || !sp.image_bind.empty()) && backend->item_shows_tooltip()) {
    const std::string src = is_expr(sp.image_src) ? eval_text(sp.image_src) : sp.image_src;
    const std::string name =
        sp.image_bind.empty()
            ? src
            : (is_expr(sp.image_bind) ? eval_text(sp.image_bind)
                                      : read_or<std::string>(app, resolve(sp.image_bind), src));
    if (media::is_uri(name)) {
      media::ImageRequest rq;
      rq.uri = name;
      rq.scope = current_prefix(); // fetched as its principal (ARIADNE_SHELL.md 4.12)
      rq.auth = sp.image_auth;
      const TooltipExtent &box = sp.look.width.set() ? sp.look.width : sp.look.max_width;
      rq.w =
          box.set() && !box.percent ? std::max(1, static_cast<int>(std::lround(box.value))) : 512;
      rq.scale = media::raster_scale(backend->display_scale());
      media::ImageView v;
      const std::string shown = media_picture(rq, v);
      write_media_status(sp.image_status, v);
      if (v.status == media::LoadStatus::Ready) {
        o.image = shown;
        o.image_scale = rq.scale;
      }
    } else {
      o.image = name; // a published image's name ("" none)
    }
  }
  if (text.empty() && o.image.empty())
    return;
  backend->set_tooltip_styled(text.c_str(), o);
}

// What every widget does after it is drawn: its pointer handlers and tooltip, on the item just
// drawn, then the disabled scope ends.
void Runtime::Impl::emit_node_tail(const Widget &w, bool dis, bool inner_click) {
  Backend &b = *backend;
  // §4.6 widget-level on_click: if this widget carries an on_click and the backend reports the item
  // just drawn was clicked, enqueue it — a fire-once action drained + submitted like a Button's on:
  // (a program on: runs through state_exec; a bare name routes to a host handler). Sourced from the
  // backend's per-item click (ImGui::IsItemClicked), so it works wherever ImGui gets input (native
  // VTK-interactor AND wasm) — no raw hit-test. Defaults off on a backend without per-item input.
  // Inside the disabled scope (below), so a disabled widget never fires (IsItemClicked is false).
  // §4.6 widget-level pointer handlers, each fired when the backend reports the matching per-item
  // state (a program runs through state_exec with an `event` dict of the item's pointer coords; a
  // bare name routes to a host handler). on_click is a one-shot edge; on_hover/on_drag are
  // continuous; on_drag_start/on_drag_end are the gesture edges (activate/deactivate). Sourced from
  // the backend's per-item state so it works native (VTK-interactor) AND wasm, no raw hit-test. The
  // backend query is short-circuited when the handler is empty, and a disabled widget fires none
  // (the backend reports false while disabled). item_pointer fills the event coords once per fire.
  auto fire_pointer = [&](const std::string &handler) {
    float x, y, dx, dy;
    int btn;
    b.item_pointer(x, y, dx, dy, btn);
    enqueue_event(handler, x, y, dx, dy, btn);
  };
  // A group's click is the innermost taker's: a widget inside it with an on_click of its own (an
  // avatar opening a profile in a card opening a post), or a button, keeps it.
  // A heatmap's on_click, on_hover and tooltip are per cell, its own (emit_heatmap). A table has
  // none of its own: they go on its cells (the last item drawn is its last cell).
  // A canvas's handlers, its drag ones too, and its tooltip are its own (emit_canvas): with the
  // point in canvas units and the shape under it.
  const bool own_pointer =
      w.kind == Kind::Heatmap || w.kind == Kind::Table || w.kind == Kind::Canvas;
  const bool own_drag = w.kind == Kind::Canvas;
  if (!own_pointer && !w.on_click.empty() && !inner_click && b.item_clicked()) {
    fire_pointer(w.on_click);
    ++clicks_fired;
  }
  if (!own_pointer && !w.on_hover.empty() && b.item_hovered()) {
    fire_pointer(w.on_hover);
    queued_events.back().input = false; // ARIADNE_SHELL.md 4.12 a hover is not the user's input
  }
  // on_hover_end: kept while the item is hovered, run once the walk after it is not (render()).
  if (!w.on_hover_end.empty() && b.item_hovered())
    hovered_now[instance_key()] = HoverEnd{w.on_hover_end, current_prefix(), current_functions()};
  if (!own_drag && !w.on_drag.empty() && b.item_dragged())
    fire_pointer(w.on_drag);
  if (!own_drag && !w.on_drag_start.empty() && b.item_drag_started())
    fire_pointer(w.on_drag_start);
  if (!own_drag && !w.on_drag_end.empty() && b.item_drag_ended())
    fire_pointer(w.on_drag_end);
  // §4 read-lane: attach a hover tooltip to the widget just drawn (the backend's last item).
  // A tooltip is free human text, so — unlike a bind (a dotted state path never begins with
  // '(') — one that merely LOOKS like an expression ("(optional) …", "(beta)") must not be
  // mistaken for one. So: try to evaluate an expr-looking tooltip, but if it does NOT evaluate
  // cleanly, fall back to showing it verbatim (no spurious warning). A genuine computed tooltip
  // still works; a literal that happens to start with '(' is shown as-is.
  if (!own_pointer && (!w.tooltip.empty() || w.tooltip_spec.any())) {
    std::string tip = w.tooltip;
    if (is_expr(w.tooltip))
      tip = eval_text_or_literal(w.tooltip);
    emit_tooltip(w, tip); // §10.2 with its options, when it has any
  }
  if (w.font.any())
    b.end_font();
  if (dis)
    b.end_disabled();
}

// emit_node after a container's children (or a custom widget's menu): what its case did after
// them, then emit_node_tail. A step that opens a context menu comes back at the next stage.
void Runtime::Impl::leave_node(WalkFrame &f) {
  Backend &b = *backend;
  const Widget &w = *f.w;
  bool inner_click = false;
  switch (w.kind) {
  case Kind::Menubar: // its menus, the Windows menu and the tray are drawn
    first_bar_drawn = true;
    --menubar_depth;
    b.end_main_menu_bar();
    break;
  case Kind::Menu:
    --menu_depth;
    if (f.flag && windows_menu.on && !windows_menu_drawn && windows_menu_has_items()) {
      b.separator();
      emit_windows_menu_items();
    }
    b.end_menu();
    if (f.flag)
      windows_menu_drawn = true; // open or not, it stands for the Windows menu this frame
    break;
  case Kind::Window:
    if (f.stage == 0) {
      if (f.backdrop)
        b.end_backdrop();
      if (context_menu_shown(w, ContextMenuOver::Window)) {
        b.end_context_area();
        f.stage = 1;
        walk_.push_back(std::move(f));
        emit_context_menu(w, ContextMenuOver::Window, {});
        return;
      }
    }
    pop_enter_scope();
    b.pop_id();
    b.end_window();
    if (w.closable)
      write<int>(app, f.path, f.flag ? 1 : 0); // the close (X) button may have cleared `open`
    break;
  case Kind::Group:
    if (f.stage == 0) {
      if (f.backdrop)
        b.end_backdrop();
      f.flag = clicks_fired != f.count; // something inside it took this walk's click
      if (f.item)
        b.end_item_group();
      if (&w != &root && context_menu_shown(w, ContextMenuOver::Item)) {
        b.end_context_area();
        f.stage = 1;
        walk_.push_back(std::move(f));
        emit_context_menu(w, ContextMenuOver::Item, {});
        return;
      }
    }
    pop_enter_scope();
    inner_click = f.flag;
    if (!w.id.empty())
      b.pop_id();
    break;
  case Kind::Table: // its rows and its grid are done; then its menu, its row in `event`
    if (f.stage == 0 && f.rows && f.rows->menu) {
      b.end_context_area();
      const TableRowsLive &live = *f.rows;
      // The row it was asked for on, else the first selected row shown, else none.
      int row = live.menu_row;
      for (std::size_t r = 0; row < 0 && r < live.keys.size(); ++r)
        if (live.selected_set.count(live.keys[r]))
          row = static_cast<int>(r);
      const EventValues extra = table_row_fields(live, row);
      f.stage = 1;
      walk_.push_back(std::move(f));
      emit_context_menu(w, ContextMenuOver::Item, {}, extra);
      return;
    }
    b.pop_id();
    break;
  case Kind::Tabs:
    b.pop_id();
    break;
  case Kind::Tree: // after its menu
    break;
  default: // Kind::Custom, after its menu
    break;
  }
  emit_node_tail(w, f.dis, inner_click);
}

namespace {

double steady_seconds() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// A string as a state_exec literal: "..." with \ and " escaped.
std::string program_string(const std::string &s) {
  std::string out = "\"";
  for (char c : s) {
    if (c == '\\' || c == '"')
      out += '\\';
    out += c;
  }
  return out + "\"";
}

} // namespace

namespace {

// A width that fills a line (§5.11 `size: "N%"`) changes while a window is resized; its raster is
// fitted at the next multiple of 64 px up, so a resize refits it every 64 px, not every frame, and
// the backend scales it the rest of the way.
int fill_box(int px) { return std::max(64, (px + 63) / 64 * 64); }

// The width a picture `draw_w` px wide is drawn at when its height follows its shape (`aspect`,
// height / width; 0 unknown) and must stay within `max_h` px (0: no bound): narrower, not cut.
float within_height(float draw_w, float aspect, double max_h) {
  if (!(max_h > 0.0) || !(aspect > 0.0f))
    return draw_w;
  return std::min(draw_w, static_cast<float>(max_h) / aspect);
}

} // namespace

void Runtime::Impl::emit_badge(const Widget &w) {
  if (w.badge.empty() || in_fullscreen)
    return;
  // Free text, like a tooltip: an expression gives it, and one that only looks like one is shown.
  const std::string text = is_expr(w.badge) ? eval_text_or_literal(w.badge) : w.badge;
  if (!text.empty())
    backend->item_badge(text.c_str());
}

int Runtime::Impl::fill_width(const Widget &w) {
  const double own = w.img_size > 0 ? w.img_size : 256.0;
  if (!(w.img_fill > 0.0))
    return std::max(1, static_cast<int>(std::lround(own)));
  const float avail = backend->available_width(static_cast<float>(own * 100.0 / w.img_fill));
  if (!(avail > 0.0f))
    return std::max(1, static_cast<int>(std::lround(own)));
  return std::max(1, static_cast<int>(std::floor(avail * w.img_fill / 100.0)));
}

std::string Runtime::Impl::media_picture(const media::ImageRequest &rq, media::ImageView &v) {
  v = image_cache().image(rq);
  drew_loading = drew_loading || v.status == media::LoadStatus::Loading;
  std::string name;
  if (v.status == media::LoadStatus::Ready) {
    name = v.name;
    if (v.animation) {
      // An animated GIF or WebP: the frame for now on a loop every widget showing it shares, a
      // new one published as it comes (8 a second at most in a terminal).
      const double now =
          std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
              .count();
      const std::size_t i = v.animation->frame_at(now);
      auto it = anim_shown.find(name);
      const double gap = backend->capabilities().terminal ? 1.0 / 8.0 : 0.0;
      if (it == anim_shown.end() || published.count(name) == 0 ||
          (it->second.index != i && now - it->second.at >= gap)) {
        backend->set_image(name, v.animation->frames[i]);
        published[name] = v.gen;
        anim_shown[name] = AnimShown{i, now};
      }
    } else {
      publish_media(v);
    }
  } else {
    // One placeholder per box shape and state, shared by every widget with that box.
    const bool failed = v.status == media::LoadStatus::Failed;
    const int ph = media::placeholder_height(rq.w, rq.h, rq.shape);
    name = std::string("media:placeholder:") + (failed ? "failed:" : "loading:") +
           std::to_string(rq.w) + "x" + std::to_string(ph) +
           (rq.shape == ImageShape::Circle ? ":circle" : "");
    if (!published.count(name)) {
      backend->set_image(name, media::placeholder_image(rq.w, rq.h, rq.shape, failed));
      published[name] = 0;
    }
  }
  return name;
}

// §5.11: draw a picture by URI — the cache's fitted raster once it is ready, else a placeholder
// of the same box — and report its state to the widget's status: path.
void Runtime::Impl::emit_media_image(const Widget &w, const std::string &uri, const char *label) {
  const int draw_w = fill_width(w);
  const bool fill = w.img_fill > 0.0;
  media::ImageRequest rq;
  rq.uri = uri;
  rq.scope = current_prefix(); // fetched as its principal (ARIADNE_SHELL.md 4.12)
  rq.auth = w.media_auth;
  rq.w = fill ? fill_box(draw_w) : draw_w;
  // A box keeps its height however the width is rounded: the raster's is scaled with it.
  rq.h = w.img_h > 0 ? std::max(1, static_cast<int>(std::lround(w.img_h * rq.w / draw_w))) : 0;
  rq.fit = w.img_fit;
  rq.shape = w.img_shape;
  // At the display's scale: twice the box was four times the pixels a 1x screen shows, and a large
  // window of phone photos passed the cache's cap (2026-12-06).
  rq.scale = media::raster_scale(backend->display_scale());
  {
    // Lazy loading, as a browser's loading="lazy": a picture more than about a screen from what
    // its window shows isn't asked for, so it is neither fetched nor decoded, nor kept as one the
    // screen shows. Its room is kept at the shape the cache knows, as drawn below, so nothing
    // moves when it loads: its picture's once that has loaded (in max_aspect:'s box past it), else
    // its placeholder's (the box's; 16:9 for a height that follows the picture).
    const media::ImageView seen = image_cache().peek(rq);
    float aspect = static_cast<float>(media::placeholder_height(rq.w, rq.h, rq.shape)) /
                   static_cast<float>(rq.w);
    if (seen.status == media::LoadStatus::Ready && seen.image.width() > 0 &&
        seen.image.height() > 0) {
      const double a = static_cast<double>(seen.image.height()) / seen.image.width();
      aspect = static_cast<float>(a);
      if (rq.h <= 0 && w.img_max_aspect >= 1.0) {
        const double lo = 1.0 / w.img_max_aspect, hi = w.img_max_aspect;
        if (a < lo || a > hi) { // the box below, as tall as it rounds
          const long box_h = std::max(1L, std::lround(rq.w * std::clamp(a, lo, hi)));
          aspect = static_cast<float>(box_h) / static_cast<float>(rq.w);
        }
      }
    }
    // A height that follows the picture stays within max_height: (narrower); an authored box's
    // doesn't.
    const float width =
        within_height(static_cast<float>(draw_w), w.img_h > 0 ? 0.0f : aspect, w.img_max_h);
    if (!backend->image_near_view(width, aspect)) {
      backend->reserve_image(width, aspect);
      write_media_status(w.media_status, seen);
      return;
    }
  }
  media::ImageView v;
  std::string name = media_picture(rq, v);
  // §5.11 max_aspect: a picture whose shape is past it (a long screenshot, a banner a few px tall)
  // is drawn in the box it allows, fitted by fit:, its placeholder that box's while it loads.
  if (rq.h <= 0 && w.img_max_aspect >= 1.0 && v.status == media::LoadStatus::Ready &&
      v.image.width() > 0 && v.image.height() > 0) {
    const double a = static_cast<double>(v.image.height()) / v.image.width();
    const double lo = 1.0 / w.img_max_aspect, hi = w.img_max_aspect;
    if (a < lo || a > hi) {
      rq.h = std::max(1, static_cast<int>(std::lround(rq.w * std::clamp(a, lo, hi))));
      name = media_picture(rq, v);
    }
  }
  // Its height follows its shape (16:9 until it is known), within max_height:.
  float aspect = 0.0f;
  if (rq.h > 0 && w.img_h <= 0)
    aspect = static_cast<float>(rq.h) / static_cast<float>(rq.w); // max_aspect's box
  else if (rq.h <= 0)
    aspect = v.status == media::LoadStatus::Ready && v.image.width() > 0
                 ? static_cast<float>(v.image.height()) / static_cast<float>(v.image.width())
                 : static_cast<float>(media::placeholder_height(rq.w, 0, rq.shape)) /
                       static_cast<float>(rq.w);
  const float width = within_height(static_cast<float>(draw_w), aspect, w.img_max_h);
  const std::string caption = (label && *label) ? std::string(label) : std::string("image");
  if (!backend->draw_image(name.c_str(), width)) // a backend with no image path: say what it is
    backend->text_value(caption.c_str(),
                        v.status == media::LoadStatus::Ready
                            ? uri
                            : std::string("(") + media::status_name(v.status) + ")");
  else
    offer_save(w, uri, /*video=*/false); // §5.29 Save image... in its context menu
  if (v.status == media::LoadStatus::Failed)
    backend->set_tooltip((caption + ": " + v.error).c_str());
  write_media_status(w.media_status, v);
}

bool Runtime::Impl::expand_emoji(const std::string &value, const std::string &map,
                                 bool pictures_here, std::vector<TextRun> &out, std::string &plain,
                                 bool &pictures, unsigned style, int link) {
  if (value.find(':') == std::string::npos)
    return false;
  // A `:name:` as txwtf, Slack and Mastodon find one: 1-64 of [A-Za-z0-9_+-] between two colons
  // that aren't glued to a word character outside them, so the :50: in 14:50:47 stays a time.
  const auto word = [](char c) {
    const unsigned char u = static_cast<unsigned char>(c);
    return (u < 0x80 && std::isalnum(u)) || c == '_';
  };
  const auto name_char = [&](char c) { return word(c) || c == '+' || c == '-'; };
  const std::size_t first = out.size();
  const std::size_t plain_at = plain.size();
  std::string text; // the run being built
  bool changed = false;
  const auto text_run = [&](std::string t) {
    TextRun r;
    r.text = std::move(t);
    r.style = style;
    r.link = link;
    out.push_back(std::move(r));
  };
  std::size_t i = 0;
  while (i < value.size()) {
    if (value[i] == ':' && (i == 0 || !word(value[i - 1]))) {
      std::size_t j = i + 1;
      while (j < value.size() && j - i <= 65 && name_char(value[j]))
        ++j;
      const std::size_t len = j - i - 1;
      if (j < value.size() && value[j] == ':' && len >= 1 && len <= 64 &&
          (j + 1 == value.size() || !word(value[j + 1]))) {
        const std::string name = value.substr(i + 1, len);
        std::string to = read_or<std::string>(app, map + "." + name, std::string());
        if (to.empty()) { // the map's names are case-insensitive, as txwtf's are
          std::string lower = name;
          for (char &c : lower)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
          if (lower != name)
            to = read_or<std::string>(app, map + "." + lower, std::string());
        }
        if (media::is_uri(to) && pictures_here) {
          std::string pic;
          if (media::is_video_uri(to)) {
            // A short video, as some sites allow for an emoji: silent, looping, playing by itself
            // (a decorative video, §5.13), its frames one line tall. One player per line and URI.
            std::string key = "emoji";
            for (std::size_t k = 0; k < emit_path.size(); ++k)
              key += "_" + std::to_string(emit_path[k]);
            key += "#" + to;
            media::PlayerSource ps;
            ps.uri = to;
            ps.scope = current_prefix(); // fetched as its principal (ARIADNE_SHELL.md 4.12)
            ps.video = true;
            ps.frame_w = ps.frame_h = 64;
            ps.loop = ps.muted = true;
            ps.audio = false;
            PlayerSlot &p = player_slot(key, ps);
            if (p.player && !p.autoplay_done && p.state == media::PlayerState::Ready) {
              p.autoplay_done = true;
              p.player->play();
            }
            if (player_frame(p, 64, 0, ImageFit::Contain, ImageShape::Rect, steady_seconds())) {
              pic = p.frame_name;
            } else {
              const bool failed = p.state == media::PlayerState::Failed;
              pic = std::string("media:placeholder:") + (failed ? "failed:" : "loading:") + "32x32";
              if (!published.count(pic)) {
                backend->set_image(pic, media::placeholder_image(32, 32, ImageShape::Rect, failed));
                published[pic] = 0;
              }
            }
          } else {
            // A picture one line tall: fitted at 32 px wide (64 on a HiDPI screen), its own
            // shape; an animated GIF or WebP moves, as an image:'s does.
            media::ImageRequest rq;
            rq.uri = to;
            rq.scope = current_prefix(); // fetched as its principal (ARIADNE_SHELL.md 4.12)
            rq.w = 32;
            media::ImageView v;
            pic = media_picture(rq, v);
          }
          if (!text.empty())
            text_run(std::move(text));
          text.clear();
          TextRun r;
          r.text = value.substr(i, len + 2);
          r.image = pic;
          r.style = style;
          r.link = link;
          out.push_back(std::move(r));
          plain += value.substr(i, len + 2);
          changed = pictures = true;
          i = j + 1;
          continue;
        }
        if (!to.empty() && !media::is_uri(to)) { // text, such as a unicode emoji's character
          text += to;
          plain += to;
          changed = true;
          i = j + 1;
          continue;
        }
      }
    }
    text += value[i];
    plain += value[i++];
  }
  if (!changed) {
    out.resize(first);
    plain.resize(plain_at);
    return false;
  }
  if (!text.empty())
    text_run(std::move(text));
  return true;
}

bool Runtime::Impl::emit_text_runs(const Widget &w, const char *label, const std::string &value,
                                   bool literal) {
  // A terminal can't put a picture in a line: its pictures aren't fetched (or played) at all.
  const bool pictures_here = !backend->capabilities().terminal;
  std::vector<TextRun> runs;
  std::string plain; // the line with the text the map gives, its pictures as their :name:
  bool pictures = false;
  if (!expand_emoji(value, resolve(w.emoji), pictures_here, runs, plain, pictures, 0u, -1))
    return false;
  float tint[3];
  const float *rgb = item_color(w, tint) ? tint : nullptr; // §5.26
  if (pictures) {
    if (label && *label)
      runs.insert(runs.begin(), TextRun{std::string(label) + ": ", std::string()});
    if (backend->text_runs(runs, rgb))
      return true;
  }
  // No pictures, or a backend that can't put one in a line: the text, the map's text in it.
  if (literal && rgb)
    backend->text_line_colored(plain.c_str(), rgb);
  else if (literal)
    backend->text_line(plain.c_str());
  else if (rgb)
    backend->text_value_colored(label, plain, rgb);
  else
    backend->text_value(label, plain);
  return true;
}

namespace {

// §5.20 the runs a state path holds: a list as state-set-tree writes one (its node holds the
// count, its elements are children 0..n-1, each a dict of text / style / href / tooltip or a
// plain value). A node with no elements holds none: an empty list is a "0" with no children,
// which is not a run of text. Read through links.
std::vector<TextRunSpec> read_runs(cvc::app &app, const std::string &path, std::size_t cap) {
  std::vector<TextRunSpec> out;
  try {
    cvc::state *n = read_node(app, path);
    if (!n || n->numChildren() == 0)
      return out;
    const auto field = [](cvc::state *e, const char *key) {
      cvc::state *f = e->findThroughLinks(key);
      return f ? f->value() : std::string();
    };
    for (std::size_t i = 0; i < cap; ++i) {
      cvc::state *e = n->findThroughLinks(std::to_string(i));
      if (!e)
        break;
      TextRunSpec r;
      if (e->numChildren() == 0) {
        r.text = e->value();
      } else {
        r.text = field(e, "text");
        r.style = field(e, "style");
        r.href = field(e, "href");
        r.tooltip = field(e, "tooltip");
      }
      out.push_back(std::move(r));
    }
  } catch (const std::exception &) {
  }
  return out;
}

} // namespace

std::vector<TextRunSpec> Runtime::Impl::eval_runs(const std::string &expr) {
  const ReactiveEngine::RunsOutcome o = ensure_reactive().eval_runs(expr);
  if (o.skipped) { // last frame's runs (none: empty), not a warning
    ++reactive_skips;
    const auto it = last_good_runs.find(expr);
    return it != last_good_runs.end() ? it->second : std::vector<TextRunSpec>();
  }
  if (!o.error.empty())
    warn_once(o.error);
  else
    keep_last(last_good_runs, expr, o.value);
  return o.value;
}

void Runtime::Impl::emit_rich_text(const Widget &w, const char *label, bool &inner_click) {
  // The document's own list (whose runs may run on_click:), or the runs a state path or an
  // expression gives (data: their links take on_link:).
  const bool literal = w.runs_src.empty();
  std::vector<TextRunSpec> computed;
  if (!literal)
    computed =
        is_expr(w.runs_src) ? eval_runs(w.runs_src) : read_runs(app, resolve(w.runs_src), kMaxRuns);
  const std::vector<TextRunSpec> &specs = literal ? w.runs : computed;
  constexpr std::size_t kMaxBytes = 256 * 1024; // a paragraph's text, all its runs together
  const std::string map = w.emoji.empty() ? std::string() : resolve(w.emoji);
  const bool pictures_here = !backend->capabilities().terminal;
  std::vector<TextRun> runs;
  std::vector<std::size_t> link_spec; // per link: the run it is
  RichTextOptions o;
  if (label && *label)
    runs.push_back(TextRun{std::string(label) + ": ", std::string()});
  std::size_t bytes = 0;
  for (std::size_t i = 0; i < specs.size(); ++i) {
    const TextRunSpec &s = specs[i];
    if (s.text.empty())
      continue;
    if ((bytes += s.text.size()) > kMaxBytes) {
      warn_once("ari: text '" + w.label + "': its runs are over 256 KiB -- the rest is left out");
      break;
    }
    int link = -1;
    if (!s.href.empty() || (literal && !s.on_click.empty())) {
      link = static_cast<int>(link_spec.size());
      link_spec.push_back(i);
      o.link_tips.push_back(s.tooltip.empty() ? s.href : s.tooltip);
    }
    const unsigned style = parse_text_style(s.style);
    std::string plain;
    bool pictures = false;
    if (map.empty() ||
        !expand_emoji(s.text, map, pictures_here, runs, plain, pictures, style, link)) {
      TextRun r;
      r.text = s.text;
      r.style = style;
      r.link = link;
      runs.push_back(std::move(r));
    }
  }
  float tint[3];
  o.rgb = item_color(w, tint) ? tint : nullptr; // §5.26
  o.wrap = w.wrap;
  o.max_lines = w.text_max_lines;
  if (w.size.w.unit == Unit::Px && w.size.w.value > 0.0f)
    o.max_width = w.size.w.value; // size: N
  o.links = static_cast<int>(link_spec.size());
  const RichTextEvent ev = backend->rich_text(runs, o);
  if (ev.missing_glyph != 0 && glyph_warned.insert(current_prefix()).second) {
    char cp[16];
    std::snprintf(cp, sizeof cp, "U+%04X", static_cast<unsigned>(ev.missing_glyph));
    const std::string which = w.label.empty() ? "a text" : "text '" + w.label + "'";
    warn_once("ari: " + which + ": the UI font has no glyph for " + cp +
              ", drawn as a box (said once a document; a font that has it draws it: CVC_UI_FONT)");
  }
  if (ev.clicked < 0 || ev.clicked >= o.links)
    return;
  // The link's: a run's own on_click (the document's list), else the text's on_link, with what
  // the link is in `event`.
  const std::size_t at = link_spec[static_cast<std::size_t>(ev.clicked)];
  const TextRunSpec &s = specs[at];
  const std::string &handler = literal && !s.on_click.empty() ? s.on_click : w.on_link;
  if (handler.empty())
    warn_once("ari: a link in text '" + w.label + "' was activated, but it has no on_link:");
  else
    enqueue_fields(handler, {{"href", s.href},
                             {"text", s.text},
                             {"index", std::to_string(at)},
                             {"link", std::to_string(ev.clicked)}});
  ++clicks_fired; // the link's, not the text's own on_click nor a clickable card's around it
  inner_click = true;
}

void Runtime::Impl::publish_media(const media::ImageView &v) {
  auto it = published.find(v.name);
  if (it == published.end() || it->second != v.gen) {
    backend->set_image(v.name, v.image);
    published[v.name] = v.gen;
  }
}

void Runtime::Impl::write_media_status(const std::string &status_path, const media::ImageView &v) {
  if (status_path.empty())
    return;
  const std::string path = resolve(status_path);
  const std::string st = media::status_name(v.status);
  std::string &seen = media_status_written[path];
  if (seen != st) {
    seen = st;
    write<std::string>(app, path, st);
    write<std::string>(app, path + ".error", v.error);
  }
}

bool Runtime::Impl::backdrop_of(const Widget &w, bool window, bool cell, Backdrop &bd) {
  const Background &bg = w.background;
  if (!bg.any())
    return false;
  bd = Backdrop{};
  bd.fit = bg.fit;
  bd.opacity = bg.opacity;
  bd.terminal = bg.terminal;
  bd.banner_rows = bg.banner_rows;
  bd.window = window;
  bd.size = w.size;
  bd.cell = cell;
  // §5.26 the fill: written in the document, or its key's or expression's this frame.
  if (!bg.color_src.empty()) {
    const std::vector<ItemColor> c = eval_colors(bg.color_src);
    if (!c.empty() && c.front().set) {
      bd.has_fill = true;
      std::copy(c.front().rgb, c.front().rgb + 3, bd.fill);
    }
  } else if (bg.color.set) {
    bd.has_fill = true;
    std::copy(bg.color.rgb, bg.color.rgb + 3, bd.fill);
  }
  if (!bg.has_picture()) {
    if (!bd.has_fill)
      return false; // no colour this frame: the content alone
    return true;
  }
  const std::string src = is_expr(bg.src) ? eval_text(bg.src) : bg.src;
  const std::string ref =
      bg.bind.empty() ? src
                      : (is_expr(bg.bind) ? eval_text(bg.bind)
                                          : read_or<std::string>(app, resolve(bg.bind), src));
  if (media::is_video_uri(ref)) {
    // §5.13 a video background (a banner, a card's back): a silent player looping by itself, its
    // frames at their own shape, fitted by the backend as a picture is.
    std::string key = "bg";
    for (std::size_t i = 0; i < emit_path.size(); ++i)
      key += "_" + std::to_string(emit_path[i]);
    key += "#" + ref;
    media::PlayerSource ps;
    ps.uri = ref;
    ps.scope = current_prefix(); // fetched as its principal (ARIADNE_SHELL.md 4.12)
    ps.auth = bg.auth;
    ps.video = true;
    ps.frame_w = 960;
    ps.frame_h = 540;
    ps.loop = ps.muted = true;
    ps.audio = false;
    PlayerSlot &p = player_slot(key, ps);
    if (p.player && !p.autoplay_done && p.state == media::PlayerState::Ready) {
      p.autoplay_done = true;
      p.player->play();
    }
    if (player_frame(p, 960, 0, ImageFit::Contain, ImageShape::Rect, steady_seconds()))
      bd.image = p.frame_name;
    if (!bg.status.empty()) {
      const std::string path = resolve(bg.status);
      const std::string st = media::player_state_name(p.state);
      std::string &seen = media_status_written[path];
      if (seen != st) {
        seen = st;
        write<std::string>(app, path, st);
        write<std::string>(app, path + ".error", p.error);
      }
    }
  } else if (media::is_uri(ref)) {
    // The picture at its own shape (the backend fits it to the area the content takes), no larger
    // than the cache's cap.
    media::ImageRequest rq;
    rq.uri = ref;
    rq.scope = current_prefix(); // fetched as its principal (ARIADNE_SHELL.md 4.12)
    rq.auth = bg.auth;
    rq.w = std::max(1, image_cache().limits().max_image_px / 2);
    rq.h = 0;
    const media::ImageView v = image_cache().image(rq);
    drew_loading = drew_loading || v.status == media::LoadStatus::Loading;
    if (v.status == media::LoadStatus::Ready) {
      publish_media(v);
      bd.image = v.name;
    }
    write_media_status(bg.status, v);
  } else {
    bd.image = ref; // a host-published image, by name
  }
  return true;
}

bool Runtime::Impl::open_backdrop(const Widget &w, bool window, bool cell) {
  Backdrop bd;
  if (!backdrop_of(w, window, cell, bd))
    return false;
  backend->begin_backdrop(bd);
  return true;
}

CanvasPicture Runtime::Impl::canvas_picture(const std::string &src, const std::string &auth) {
  CanvasPicture p;
  if (!media::is_uri(src) || media::is_video_uri(src)) {
    p.name = src; // a host-published picture, by name (a video's frames are not a canvas's)
    return p;
  }
  // At its own shape, no larger than the cache's cap: a sheet's cells keep their pixels.
  media::ImageRequest rq;
  rq.uri = src;
  rq.scope = current_prefix(); // fetched as its principal (ARIADNE_SHELL.md 4.12)
  rq.auth = auth;
  rq.w = std::max(1, image_cache().limits().max_image_px / 2);
  rq.h = 0;
  media::ImageView v;
  p.name = media_picture(rq, v);
  p.status = media::status_name(v.status);
  p.error = v.error;
  return p;
}

Runtime::Impl::PlayerSlot &Runtime::Impl::player_slot(const std::string &key,
                                                      const media::PlayerSource &ps) {
  PlayerSlot &p = players[key];
  p.drawn_walk = walk_count;
  p.last_drawn = steady_seconds();
  p.hidden_paused = false; // back on screen: it stays paused; the user (or the document) plays it
  // A new source: a new player.
  if (p.uri != ps.uri || p.auth != ps.auth) {
    p.player.reset();
    p.decided = false;
    p.uri = ps.uri;
    p.auth = ps.auth;
    p.have_frame = false;
    p.has_pending = false;
    p.autoplay_done = p.autoplay_owned = p.offscreen_paused = false;
    p.aspect = 0.0f;
    p.error.clear();
    p.frame_name = "media:player:" + std::to_string(std::hash<std::string>()(key));
  }
  if (!p.decided) {
    p.decided = true;
    if (ps.uri.empty()) {
      p.state = media::PlayerState::Idle;
    } else if (!media::have_player_factory(app)) {
      p.state = media::PlayerState::Unsupported;
      p.error = "no player in this host (ari-media and arigl play it)";
    } else if (ps.audio && !media::may_play_here(app)) { // silent pictures play anywhere
      p.state = media::PlayerState::Remote;
      p.error = media::in_ssh_session() && media::play_policy(app) == media::PlayPolicy::Auto
                    ? "not played over SSH (it would play remotely)"
                    : "playing is off here (--media-play never)";
    } else {
      media::PlayerSource src = ps;
      src.base = media_base;
      p.player = media::make_player(app, src);
      p.made_at = steady_seconds();
      p.state = p.player ? media::PlayerState::Loading : media::PlayerState::Unsupported;
      if (!p.player)
        p.error = "this host's player cannot play it";
    }
  }
  if (media::Player *pl = p.player.get()) {
    p.state = pl->state();
    p.error = p.state == media::PlayerState::Failed ? pl->error() : std::string();
  }
  drew_loading = drew_loading || p.state == media::PlayerState::Loading;
  return p;
}

bool Runtime::Impl::player_frame(PlayerSlot &p, int bw, int bh, ImageFit fit, ImageShape shape,
                                 double now) {
  if (media::Player *pl = p.player.get()) {
    cvc::image f;
    if (pl->frame(f, p.frame_gen)) {
      p.pending = media::fit_image(f, bw, bh > 0 ? bh : 0, fit, shape, 1.0);
      p.has_pending = !p.pending.empty();
      if (p.has_pending)
        p.aspect = static_cast<float>(p.pending.height()) / static_cast<float>(p.pending.width());
    }
    // At most 8 frames a second to a terminal (each is a picture sent).
    const double min_gap = backend->capabilities().terminal ? 1.0 / 8.0 : 0.0;
    if (p.has_pending && now - p.last_publish >= min_gap) {
      backend->set_image(p.frame_name, p.pending);
      published[p.frame_name] = ++frame_publish_gen;
      p.have_frame = true;
      p.has_pending = false;
      p.last_publish = now;
    }
  }
  return p.have_frame;
}

void Runtime::Impl::emit_player(const Widget &w, const char *label) {
  Backend &b = *backend;
  const bool video = w.kind == Kind::Video;
  const std::string uri = is_expr(w.src) ? eval_text(w.src) : w.src;
  const std::string caption =
      (label && *label) ? std::string(label) : std::string(video ? "video" : "audio");
  // The instance: its state prefix where it has one (a feed binds each post's own), else where it
  // sits and what it plays.
  std::string key;
  if (!w.bind.empty() && !is_expr(w.bind)) {
    key = resolve(w.bind);
  } else {
    for (std::size_t i = 0; i < emit_path.size(); ++i)
      key += (i ? "_" : "") + std::to_string(emit_path[i]);
    key += "#" + uri;
  }
  const std::string prefix =
      !w.bind.empty() && !is_expr(w.bind)
          ? key
          : resolve("ariadne.media.players.p" +
                    std::to_string(std::hash<std::string>()(key) % 1000000007));
  // The picture's box: its size:, or (§5.11 "N%") as wide as its share of the line, its frames
  // fitted at that width rounded up to 64 px and drawn at the width itself.
  const int draw_w = fill_width(w);
  const int bw = w.img_fill > 0.0 ? fill_box(draw_w) : draw_w;
  const int bh =
      w.img_h > 0 ? std::max(1, static_cast<int>(std::lround(w.img_h * bw / draw_w))) : 0;
  // A decorative picture (controls: false, muted) never makes a sound, so it opens no audio device
  // and plays wherever it can, an SSH session included.
  const bool decorative = !w.controls;
  media::PlayerSource ps;
  ps.uri = uri;
  ps.scope = current_prefix(); // fetched as its principal (ARIADNE_SHELL.md 4.12)
  ps.auth = w.media_auth;
  ps.video = video;
  ps.frame_w = bw;
  ps.frame_h = bh > 0 ? bh : bw;
  // The Loop box's value, once it has one: a new source's player starts as the one before it ends.
  const auto slot = players.find(key);
  const std::string loop_was = slot != players.end() ? slot->second.wrote_loop : std::string();
  ps.loop = loop_was.empty() ? w.loop : (loop_was == "1" || loop_was == "true");
  ps.muted = w.muted;
  ps.audio = !(decorative && w.muted);
  PlayerSlot &p = player_slot(key, ps);
  const double now = steady_seconds();
  media::Player *pl = p.player.get();
  // A new box (the fullscreen view, and back): the frames from now on are decoded for it.
  if (pl && (p.box_w != ps.frame_w || p.box_h != ps.frame_h)) {
    if (p.box_w > 0 || p.box_h > 0)
      pl->set_frame_box(ps.frame_w, ps.frame_h);
    p.box_w = ps.frame_w;
    p.box_h = ps.frame_h;
  }
  double pos = pl ? pl->position() : 0.0;
  const double dur = pl ? pl->duration() : 0.0;

  // What the document wrote to the player's keys since the last frame.
  const auto key_of = [&](const char *k) { return prefix + "." + k; };
  if (pl) {
    const std::string want = read_or<std::string>(app, key_of("playing"), p.wrote_playing);
    if (want != p.wrote_playing &&
        (want == "1" || want == "0" || want == "true" || want == "false")) {
      if (want == "1" || want == "true")
        pl->play();
      else
        pl->pause();
      p.wrote_playing = want;
      p.autoplay_owned = p.offscreen_paused = false; // the document's now, in view or not
    }
    const std::string seek = read_or<std::string>(app, key_of("seek"), std::string());
    if (!seek.empty()) {
      char *end = nullptr;
      const double t = std::strtod(seek.c_str(), &end);
      if (end != seek.c_str() && std::isfinite(t))
        pl->seek(t);
      write<std::string>(app, key_of("seek"), std::string());
    }
    const std::string mute = read_or<std::string>(app, key_of("muted"), p.wrote_muted);
    if (mute != p.wrote_muted && !mute.empty()) {
      pl->set_muted(mute == "1" || mute == "true");
      p.wrote_muted = mute;
    }
  }
  // <bind>.loop: 1 or 0 from the document, read with or without a player (a new one takes it).
  const std::string loop_s = read_or<std::string>(app, key_of("loop"), p.wrote_loop);
  if (loop_s != p.wrote_loop && !loop_s.empty()) {
    p.wrote_loop = loop_s;
    if (pl)
      pl->set_loop(loop_s == "1" || loop_s == "true");
  }
  // §5.13 <bind>.fullscreen: a document writes 1 to show it alone (fullscreen: true), 0 to leave.
  if (video && w.fullscreen_control && !w.bind.empty() && !is_expr(w.bind)) {
    const std::string want = read_or<std::string>(app, key_of("fullscreen"), p.wrote_fullscreen);
    if (want != p.wrote_fullscreen) {
      if (!in_fullscreen && (want == "1" || want == "true"))
        open_fullscreen(w);
      else if (in_fullscreen && (want == "0" || want == "false"))
        fullscreen_exit = true;
    }
  }

  // The picture: the newest frame (at most 8 a second in a terminal), else the poster, else a
  // placeholder of the box. One whose height follows its shape stays within max_height:.
  bool in_view = true;
  if (video) {
    std::string name;
    float aspect = 0.0f; // its height / width, where the box doesn't set it
    if (player_frame(p, bw, bh, w.img_fit, w.img_shape, now)) {
      name = p.frame_name;
      aspect = p.aspect;
    } else if (media::is_uri(w.poster)) {
      media::ImageRequest rq;
      rq.uri = w.poster;
      rq.scope = current_prefix(); // fetched as its principal (ARIADNE_SHELL.md 4.12)
      rq.auth = w.media_auth;
      rq.w = bw;
      rq.h = bh;
      rq.fit = w.img_fit;
      rq.shape = w.img_shape;
      const media::ImageView v = image_cache().image(rq);
      drew_loading = drew_loading || v.status == media::LoadStatus::Loading;
      if (v.status == media::LoadStatus::Ready) {
        publish_media(v);
        name = v.name;
        if (v.image.width() > 0)
          aspect = static_cast<float>(v.image.height()) / static_cast<float>(v.image.width());
      }
    }
    if (name.empty()) {
      const bool failed = p.state == media::PlayerState::Failed;
      const int ph = media::placeholder_height(bw, bh, w.img_shape);
      name = std::string("media:placeholder:") + (failed ? "failed:" : "loading:") +
             std::to_string(bw) + "x" + std::to_string(ph) +
             (w.img_shape == ImageShape::Circle ? ":circle" : "");
      if (!published.count(name)) {
        b.set_image(name, media::placeholder_image(bw, bh, w.img_shape, failed));
        published[name] = 0;
      }
      aspect = static_cast<float>(ph) / static_cast<float>(bw);
    }
    const float width =
        within_height(static_cast<float>(draw_w), bh > 0 ? 0.0f : aspect, w.img_max_h);
    const bool drew = b.draw_image(name.c_str(), width);
    if (!drew)
      b.text_value(caption.c_str(), "(" + std::string(media::player_state_name(p.state)) + ")");
    in_view = b.item_visible();
    // No frame yet: the box says why, over the poster or the placeholder: its error once it fails
    // (with controls, "failed": their line has the error), what the player says keeps the picture
    // away (a browser waiting for a tap), or, loading or playing 3 s with no frame, that state.
    // Not where a badge: of its own is, in a box too small for words (an avatar, an emoji), or in
    // a terminal (a badge there is a line of its own, under the picture).
    if (drew && pl && !p.have_frame && w.badge.empty() && draw_w >= 96 &&
        !b.capabilities().terminal) {
      std::string why;
      if (p.state == media::PlayerState::Failed)
        why = decorative && !p.error.empty() ? p.error : std::string("failed");
      else
        why = pl->notice();
      if (why.empty() &&
          (p.state == media::PlayerState::Loading || p.state == media::PlayerState::Playing) &&
          now - p.made_at >= 3.0)
        why = media::player_state_name(p.state);
      if (!why.empty())
        b.item_badge(why.c_str());
    }
    emit_badge(w);
    if (drew && !decorative) // §5.29 Save video... in its context menu (a decorative one has none)
      offer_save(w, uri, /*video=*/true);
  }

  // autoplay: it starts once it can, and until the user (or the document) plays or pauses it, it
  // plays while its picture is in view: a feed's videos play as they scroll by, not all at once.
  if (pl && w.autoplay) {
    if (!p.autoplay_done && p.state == media::PlayerState::Ready && in_view) {
      p.autoplay_done = p.autoplay_owned = true;
      pl->play();
    } else if (p.autoplay_owned && !in_view && p.state == media::PlayerState::Playing) {
      pl->pause();
      p.offscreen_paused = true;
    } else if (p.autoplay_owned && p.offscreen_paused && in_view &&
               p.state == media::PlayerState::Paused) {
      pl->play();
      p.offscreen_paused = false;
    }
  }

  const bool playing = p.state == media::PlayerState::Playing;
  const bool elsewhere = p.state == media::PlayerState::Remote ||
                         p.state == media::PlayerState::Unsupported ||
                         p.state == media::PlayerState::Failed;
  if (!decorative) {
    // The controls, with the widgets every backend has: play / pause, a seek slider, the time,
    // mute, and "Open" (the user's browser) where it can't play here.
    // Play works while the player loads (it starts once it can), so it is the first stop for
    // autofocus and Tab; only a player that failed, or none, can't take it.
    const bool usable = pl && p.state != media::PlayerState::Failed;
    b.push_id(("player:" + key).c_str());
    Layout row;
    row.kind = LayoutKind::Horizontal;
    if (b.begin_grid(row, ("player:" + key).c_str())) {
      b.grid_next_cell();
      if (!usable)
        b.begin_disabled();
      if (b.button(playing ? "Pause" : "Play") && usable) {
        if (playing)
          pl->pause();
        else
          pl->play();
        p.autoplay_owned = p.offscreen_paused = false; // the user's now, in view or not
      }
      b.grid_next_cell();
      // The slider's value shows as the time line: a format with no conversion prints as it is,
      // in ImGui and the terminal backends alike.
      const std::string times = media::format_time(pos) + " / " + media::format_time(dur);
      const DoubleEdit seek = b.slider_double("", ("seek:" + key).c_str(), pos, 0.0,
                                              std::max({dur, pos, 0.001}), times.c_str());
      if (seek.committed && usable) {
        pl->seek(seek.value);
        pos = seek.value;
      }
      if (!usable)
        b.end_disabled();
      b.grid_next_cell();
      bool muted_now =
          p.wrote_muted.empty() ? w.muted : (p.wrote_muted == "1" || p.wrote_muted == "true");
      const BoolEdit mute = b.checkbox("Mute", muted_now);
      if (mute.committed) {
        muted_now = mute.value;
        if (pl)
          pl->set_muted(muted_now);
        p.wrote_muted = muted_now ? "1" : "0";
        write<std::string>(app, key_of("muted"), p.wrote_muted);
      }
      b.grid_next_cell();
      const bool loop_now =
          p.wrote_loop.empty() ? w.loop : (p.wrote_loop == "1" || p.wrote_loop == "true");
      const BoolEdit loop = b.checkbox("Loop", loop_now);
      if (loop.committed) {
        if (pl)
          pl->set_loop(loop.value);
        p.wrote_loop = loop.value ? "1" : "0";
        write<std::string>(app, key_of("loop"), p.wrote_loop);
      }
      // §5.13 fullscreen: true: the picture alone, filling the window; in that view, the way back.
      if (video && ((w.fullscreen_control && b.capabilities().fullscreen_view) || in_fullscreen)) {
        b.grid_next_cell();
        if (b.button(in_fullscreen ? "Exit full screen" : "Full screen")) {
          if (in_fullscreen)
            fullscreen_exit = true;
          else
            open_fullscreen(w);
          ++clicks_fired;
        }
      }
      if (elsewhere && !uri.empty() && media::is_uri(uri) &&
          (uri.rfind("http://", 0) == 0 || uri.rfind("https://", 0) == 0)) {
        b.grid_next_cell();
        if (b.button("Open")) {
          if (has_function("open-url"))
            enqueue("(open-url " + program_string(uri) + ")");
          else
            warn_once("ari: " + caption + ": this host cannot open a browser; the URL is " + uri);
        }
        b.set_tooltip(!w.media_auth.empty() ? "Open in your browser (it needs its own sign-in)"
                                            : "Open in your browser");
      }
      b.end_grid();
    }
    b.pop_id();
    if (elsewhere && !p.error.empty())
      b.text_line((caption + ": " + p.error).c_str());
  }

  // The state keys, written when they change (position at most 4 times a second while playing).
  const std::string st = media::player_state_name(p.state);
  if (st != p.wrote_state) {
    p.wrote_state = st;
    write<std::string>(app, key_of("state"), st);
  }
  // status: (an image:'s key, on a video it was promoted to): the player's state, and its error.
  if (!w.media_status.empty()) {
    const std::string path = resolve(w.media_status);
    std::string &seen = media_status_written[path];
    if (seen != st) {
      seen = st;
      write<std::string>(app, path, st);
      write<std::string>(app, path + ".error", p.error);
    }
  }
  const std::string playing_s = playing ? "1" : "0";
  if (playing_s != p.wrote_playing) {
    p.wrote_playing = playing_s;
    write<std::string>(app, key_of("playing"), playing_s);
  }
  if (std::fabs(pos - p.wrote_position) > 0.01 && (!playing || now - p.wrote_position_at >= 0.25)) {
    p.wrote_position = pos;
    p.wrote_position_at = now;
    write<double>(app, key_of("position"), pos);
  }
  const std::string dur_s = std::to_string(dur);
  if (dur_s != p.wrote_duration) {
    p.wrote_duration = dur_s;
    write<double>(app, key_of("duration"), dur);
  }
  if (p.error != p.wrote_error) {
    p.wrote_error = p.error;
    write<std::string>(app, key_of("error"), p.error);
  }
  if (p.wrote_loop.empty()) { // its loop: from the start, so a document can read it
    p.wrote_loop = w.loop ? "1" : "0";
    write<std::string>(app, key_of("loop"), p.wrote_loop);
  }
  if (video && w.fullscreen_control) {
    const bool shown = fullscreen.active && !fullscreen_exit && fullscreen.emit_path == emit_path &&
                       fullscreen.instance_path == instance_path;
    const std::string fs = shown ? "1" : "0";
    if (fs != p.wrote_fullscreen) {
      p.wrote_fullscreen = fs;
      write<std::string>(app, key_of("fullscreen"), fs);
    }
  }
}

void Runtime::Impl::open_fullscreen(const Widget &w) {
  if (!backend || !backend->capabilities().fullscreen_view)
    return; // no view to show it in (the tvision desktop): the picture stays where it is
  FullscreenItem &f = fullscreen;
  f = FullscreenItem{};
  f.active = true;
  f.w = w;
  f.emit_path = emit_path;
  f.instance_path = instance_path;
  f.scope_stack = scope_stack;
  if (!fn_stack.empty())
    f.functions = std::make_shared<const FunctionScope>(*fn_stack.back());
  // The window too, where it can (within the click's gesture, which a browser asks for).
  if (backend && backend->capabilities().fullscreen && !backend->is_fullscreen())
    f.made_os = backend->set_fullscreen(true);
}

void Runtime::Impl::close_fullscreen() {
  if (fullscreen.made_os && backend && backend->is_fullscreen())
    backend->set_fullscreen(false);
  fullscreen = FullscreenItem{};
}

bool Runtime::Impl::emit_fullscreen() {
  Backend &b = *backend;
  FullscreenItem &f = fullscreen;
  const FullscreenView v = b.begin_fullscreen_view();
  // Left by Esc, or by the window's own way out (a browser page's Esc never reaches the page).
  const bool os_now = f.made_os && b.is_fullscreen();
  f.saw_os = f.saw_os || os_now;
  bool open = v.shown && !v.exit && !(f.saw_os && !os_now) && v.w > 0.0f && v.h > 0.0f;
  if (open) {
    // Drawn where it was, so a player keeps its slot; boxed to the view, a player's controls under
    // it.
    emit_path = f.emit_path;
    instance_path = f.instance_path;
    scope_stack = f.scope_stack;
    if (f.functions)
      fn_stack.push_back(f.functions.get());
    Widget w = f.w;
    const bool player = (w.kind == Kind::Video || w.kind == Kind::Audio) && w.controls;
    w.img_fill = 0.0;
    w.img_max_h = 0.0;
    w.img_fit = ImageFit::Contain;
    w.img_shape = ImageShape::Rect;
    w.img_size = std::max(1.0, std::floor(static_cast<double>(v.w)));
    w.img_h = std::max(1.0, std::floor(static_cast<double>(v.h - (player ? v.controls_h : 0.0f))));
    w.tooltip.clear();
    in_fullscreen = true;
    fullscreen_exit = false;
    run_walk([&] { emit_node(w); });
    in_fullscreen = false;
    fn_stack.clear();
    scope_stack.clear();
    emit_path.clear();
    instance_path.clear();
    open = !fullscreen_exit;
  }
  b.end_fullscreen_view();
  if (!open && fullscreen.active)
    close_fullscreen();
  return open;
}

void Runtime::Impl::players_end_walk() {
  const double now = steady_seconds();
  for (auto it = players.begin(); it != players.end();) {
    PlayerSlot &p = it->second;
    if (p.drawn_walk != walk_count) {
      // Not drawn this walk (its window closed, scrolled out of a repeat): stop the sound now,
      // and let it go after a while.
      if (p.player && !p.hidden_paused && p.player->state() == media::PlayerState::Playing) {
        p.player->pause();
        p.hidden_paused = true;
        p.offscreen_paused = p.autoplay_owned; // an autoplaying one plays again when it is back
      }
      if (now - p.last_drawn > 5.0) {
        if (backend)
          backend->drop_image(p.frame_name);
        published.erase(p.frame_name);
        it = players.erase(it);
        continue;
      }
    }
    ++it;
  }
  ++walk_count;
}

void Runtime::Impl::render() {
  // Render starts mount ticks and runs mount init:s, and its reconcile kills residents: on the host
  // thread, between pumps (S1.10). A new document is placed before its tree is drawn, so its
  // holes are planted and its mount ticks started where it runs.
  assert_outside_pump(app, group_.get());
  ensure_placement(/*submitting=*/false);
  if (!backend)
    return;
  // §5.11: published pictures belong to the backend they went to; the cache's dropped ones go.
  if (published_to != backend) {
    published.clear();
    published_to = backend;
  }
  drew_loading = false;
  if (images)
    for (const std::string &name : images->take_dropped()) {
      backend->drop_image(name);
      published.erase(name);
    }
  // Reconcile commit boundary (roadmap §11.5.1): a queued tree swap is applied
  // here, at the top of the frame, before any node is emitted — never mid-walk.
  if (has_pending) {
    root = std::move(pending);
    pending = Widget{};
    has_pending = false;
    mount_instances_.clear(); // §12 made from the old tree's templates
    plan_windows_menu(); // §5.9: which windows the built-in Windows menu lists
    // §12: tear down the OLD tree's parent-scope holes before the new tree re-wires its own, so a
    // fragment re-mounted at the same sub-prefix cannot inherit a grant the new manifest omits
    // (clearLink turns the hole back into a plain, sandboxed local node). Re-wiring happens as
    // this same frame walks the new tree, so there is no window where a stale grant is live.
    cvc::state &root_state = cvc::state::instance(app);
    for (const std::string &hole : planted_holes) {
      try {
        if (cvc::state *n = root_state.findDescendant(hole))
          n->clearLink();
      } catch (const std::exception &) {
      }
    }
    planted_holes.clear();
    wired_mounts.clear();
    clear_settings_holes(std::string()); // ARIADNE_SHELL.md 4.8 planted afresh as the walk meets
                                         // each mount
    data_bound_.clear(); // the new tree's load:s bind theirs as they first draw
    drop_mount_ticks(); // §12 the old tree's module ticks the new one does not keep
    // ARIADNE_SHELL.md 4.6 the new tree's load:s publish their command lines again as the walk
    // meets them (plan_windows_menu, above, found them and what they hold).
    prepared_mounts_.clear();
    if (fullscreen.active)
      close_fullscreen(); // §5.13 its widget is the old tree's
  }
  frame_t =
      pinned_clock
          ? *pinned_clock
          : std::chrono::duration<double>(std::chrono::steady_clock::now() - clock_epoch).count();
  escape_hold(); // ARIADNE_SHELL.md 4.4 (SH6) Escape held a second: the front application back
  if (forget_layout_pending) { // a new document: its windows are laid out afresh
    forget_layout_pending = false;
    laid_out.clear();
    windows_forgotten = true;
    backend->reset_layout();
  }
  if (reactive)
    reactive->begin_frame(reactive_budget); // §4: reset the per-frame reactive eval budget
  frame_instances = 0;       // §3: reset the per-frame repeat-expansion budget
  emit_path.clear();
  scope_stack.clear(); // §12: start every frame at the document scope (run_walk keeps it balanced;
                       // this is belt-and-suspenders so one bad frame can't leak into the next)
  enter_scopes_.clear(); // §5.10 likewise
  windows_menu_drawn = false;
  apps_drawn = false;
  apps_placed_.clear();
  first_bar_drawn = false;
  contributed_menus_drawn = false;
  reconcile_mounts();    // ARIADNE_SHELL.md 4.2 the mounts: entries opened, closed or changed
  refresh_withdrawals(); // 4.5 what the user withdrew comes off at this frame
  plan_frame_apps();     // §5.25 the repeated applications' instances this frame
  measure_mounts();      // 4.11 their memory, their time at the limit, the notice
  mirror_apps();
  refresh_view_grants(); // 4.14 who may ask for the main window, as their grants now stand
  refresh_look_gate();   // SH18b who may change its look, the looks granted written
  refresh_open_gate();   // 4.12 (SH14) who may ask to open a document, and where it would open
  // §5.32 who is modal this frame: a Runtime dialog, else the document's modal window opened last.
  modal_runtime_ = !dialogs->stack.empty() || file_pick->composed.active();
  modal_top_.clear();
  {
    std::uint64_t latest = 0;
    for (const auto &[mid, seq] : modal_since_)
      if (seq > latest) {
        latest = seq;
        modal_top_ = mid;
      }
  }
  update_appearance(); // ARIADNE_THEMES.md 4.2 the look, before anything is drawn
  backend->begin_frame();
  clicks_fired = 0;
  instance_path.clear();
  // §5.13 the fullscreen view, when one is open, in place of the whole tree (a frame that draws no
  // window, which moves no focus: SH20 F4).
  fullscreen_frame_ = fullscreen.active && emit_fullscreen();
  if (!fullscreen_frame_) {
    const bool blocked = modal_active(); // §5.32 the main view and a bar of the Runtime's own
    if (blocked)
      backend->begin_disabled();
    emit_main_window(); // ARIADNE_SHELL.md 4.14 behind every window, before the menu bar
    // §5.9: a document with no menubar but a closable window gets a menubar holding just the
    // Windows menu, so a window closed with its X can be opened again.
    // §5.25 and one whose loaded documents have menubars gets one holding theirs.
    if (!windows_menu.has_menubar &&
        (!frame_apps.empty() ||
         (windows_menu.any_closable && windows_menu.on && windows_menu_has_items())) &&
        backend->begin_main_menu_bar()) {
      ++menubar_depth;
      Widget bare;
      bare.kind = Kind::Menubar;
      std::vector<TrayEntry> tray = tray_entries(bare);
      // only the applications' icons: this bar is not the document's, so no clock or bell
      tray.erase(std::remove_if(tray.begin(), tray.end(),
                                [](const TrayEntry &t) { return t.scope.empty(); }),
                 tray.end());
      run_walk([&] {
        push_then([this] {
          --menubar_depth;
          backend->end_main_menu_bar();
        });
        push_then([this, tray = std::move(tray)]() mutable { emit_tray(std::move(tray)); });
        push_then([this] { emit_windows_menu(windows_menu.title); });
        emit_app_menus();
      });
    }
    if (blocked)
      backend->end_disabled();
    emit_frame_rate(); // 4.14 over the main window, under every window and menu
    emit(root);
    // §5.30 the document's own right-click menu, over the main view: after every window, so a
    // window's or a group's menu under the pointer opens instead.
    if (root.repeat.empty() && visible(root) && context_menu_shown(root, ContextMenuOver::Main)) {
      // ARIADNE_CANVAS.md 5.1 over the main window's canvas, the shape and the point it opened at.
      EventValues at;
      if (main_shown_written == "canvas") {
        namespace se = cvc::state_exec;
        const CanvasEmitted &got = main_canvas_got_;
        at.emplace_back("shape", se::value_t(got.over ? got.shape : std::string()));
        at.emplace_back("cx", se::value_t(got.cx));
        at.emplace_back("cy", se::value_t(got.cy));
      }
      run_walk([&] { emit_context_menu(root, ContextMenuOver::Main, main_view_pick, at); });
    }
    runtime_windows_ = true;   // §5.32 none of these is blocked by a modal window
    emit_notify_window();      // §5.24, while Show all... has it open
    emit_budget_window();      // ARIADNE_SHELL.md 4.11, while a notice's click has it open
    emit_ask_window();         // 4.5 while an application asks the user
    emit_permissions_window(); // 4.5 while an application's Permissions... has it open
    emit_sheet_window();       // 4.12 (SH14) while a document waits for the user to open it
    runtime_windows_ = false;
    // §10.8 the Runtime's own "Open file" window, over the document, while a (file-pick) waits
    // on it; under a dialog of §5.32 that opened since, disabled.
    if (file_pick->cancel.exchange(false))
      file_pick->composed.close();
    const bool under = file_pick->composed.active() && !dialogs->stack.empty();
    if (under)
      backend->begin_disabled();
    file_pick->composed.emit(*backend);
    if (under)
      backend->end_disabled();
    emit_dialogs();                // §5.32 the message boxes and file dialogs, over everything
    modal_since_.swap(modal_now_); // the document's modal windows drawn this frame
    modal_now_.clear();
  }
  // ARIADNE_SHELL.md 4.12 a raise behind a sheet or prompt is this frame's: one whose window it did
  // not draw is dropped, so it never takes the focus later.
  for (const std::string &at : raise_behind_)
    if (read_string(app, at) == "1")
      write<std::string>(app, at, "");
  raise_behind_.clear();
  players_end_walk(); // §5.13: a player whose widget this walk did not draw stops
  // §5.30 a menu this walk did not draw (its widget hidden, its window closed) is closed.
  std::erase_if(menu_events, [this](const auto &kv) { return kv.second.walk != walk_no; });
  ++walk_no;
  backend->end_frame();
  end_frame_focus(); // ARIADNE_SHELL.md 4.6 where the keyboard and the pointer were this frame
  autofocus_shown.swap(autofocus_now);
  autofocus_now.clear();
  maximized_shown.swap(maximized_now);
  maximized_now.clear();
  // §4.6 on_hover_end: an item hovered last walk and not this one (the pointer left, or the item
  // went), in its own scope.
  for (const auto &[key, h] : hovered_last)
    if (!hovered_now.count(key)) {
      queued_events.push_back({h.handler, h.prefix});
      queued_events.back().functions = h.functions;
      queued_events.back().input = false; // the pointer leaving is not the user's input
    }
  hovered_last.swap(hovered_now);
  hovered_now.clear();
  if (++chart_frame % 64 == 0) {
    if (!chart_caches.empty())
      sweep_chart_caches(chart_caches, chart_frame);
    if (!heatmap_caches.empty())
      sweep_heatmap_caches(heatmap_caches, chart_frame);
    if (!canvas_caches.empty())
      sweep_canvas_caches(canvas_caches, chart_frame);
    if (!settings_caches.empty())
      sweep_settings_caches(settings_caches, chart_frame);
    if (!tf_caches.empty())
      sweep_tf_editor_caches(tf_caches, chart_frame);
  }
}

void Runtime::Impl::plan_windows_menu() {
  WindowsMenuPlan p;
  std::vector<std::pair<const Widget *, std::string>> mounts; // the mounts: slots met
  std::map<std::string, std::shared_ptr<const MountGrants>> loads; // the load:s' mounts met
  // ARIADNE_SHELL.md 4.8 the documents' shares:, by scope: the root's, then each mount's.
  std::map<std::string, std::shared_ptr<const Shares>> shares;
  if (root.shares)
    shares[prefix] = root.shares;
  std::set<std::string> toggled;   // open-state paths a menu item of the document already toggles
  std::set<std::string> bar_menus; // the titles of the menus straight in a menubar
  std::set<std::string> bar_menu_ids; // ... and their ids (SH19c)
  std::vector<WindowsMenuPlan::Item> windows;
  // ARIADNE_SHELL.md 4.3 the mounts with a scene or datasets (scene_plan_), and the open
  // mounts: entries' wrappers among them (a load: met in the walk is any other mount).
  std::vector<ScenePlan> scene_plan;
  std::set<const Widget *> slot_wrappers;
  // Walk the tree with the scope each node resolves its binds in (a load: mount scopes its
  // children, §12). A repeated widget is made per frame: a repeated window's instances are listed
  // as the menu is drawn (repeated_windows).
  // A node to visit, in tree order (a stack on the heap, not recursion): the scope it resolves in,
  // whether it is in a menubar, and `mount`, the innermost mount it is in (itself, when it is one),
  // null in the document's own tree, with that mount's scope and the scope the mount sits in
  // (`mount_parent`, where its name: is read).
  struct Visit {
    const Widget *w;
    std::string scope;
    bool in_menubar;
    const Widget *mount;
    std::string mount_scope, mount_parent;
    // `w` null: the mounts: entry `slot` has been walked (ARIADNE_SHELL.md 4.9).
    const std::pair<const std::string, MountSlot> *slot = nullptr;
  };
  // A repeated mount's bar: the first menubar in it, in tree order, not in a nested mount.
  const auto first_bar = [](const Widget &m) -> const Widget * {
    std::vector<const Widget *> todo;
    for (auto c = m.children.rbegin(); c != m.children.rend(); ++c)
      todo.push_back(&*c);
    while (!todo.empty()) {
      const Widget &c = *todo.back();
      todo.pop_back();
      if (c.kind == Kind::Menubar)
        return &c;
      if (!c.scope.empty())
        continue; // a nested mount's bar is its own
      for (auto g = c.children.rbegin(); g != c.children.rend(); ++g)
        todo.push_back(&*g);
    }
    return nullptr;
  };
  std::vector<Visit> todo;
  todo.push_back({&root, prefix, false, nullptr, {}, {}});
  while (!todo.empty()) {
    Visit v = std::move(todo.back());
    todo.pop_back();
    if (!v.w) { // a mounts: entry is an application, with a bar or without
      const auto &[sub, slot] = *v.slot;
      bool has_app = false;
      for (const WindowsMenuPlan::App &a : p.apps)
        has_app = has_app || a.mount == slot.wrapper.get();
      if (!has_app) {
        WindowsMenuPlan::App a;
        a.mount = slot.wrapper.get();
        a.name = slot.name;
        a.scope = sub;
        a.functions = slot.wrapper->functions.get();
        a.parent_scope = v.scope;
        p.apps.push_back(std::move(a));
      }
      continue;
    }
    const Widget &w = *v.w;
    const std::string &scope = v.scope;
    bool in_menubar = v.in_menubar;
    {
      if (!w.repeat.empty()) {
        if (w.kind == Kind::Window) {
          p.repeated.emplace_back(&w, scope);
          p.any_closable = p.any_closable || w.closable;
        }
        // ARIADNE_SHELL.md 4.3 a repeated load:'s scene: a scene per instance, each at its
        // instance's scope (Runtime::scene_mounts counts them each frame).
        if (!w.scope.empty() && w.mount_scene)
          scene_plan.push_back(
              {std::string(),
               !w.app_name.empty() ? w.app_name : w.scope.substr(w.scope.rfind('.') + 1), scope,
               w.mount_scene, std::string(), nullptr, &w});
        // §5.25 a repeated mount with a menubar of its own: an application per instance.
        if (!w.scope.empty()) {
          if (const Widget *bar = first_bar(w)) {
            WindowsMenuPlan::App a;
            a.mount = &w;
            a.bar = bar;
            a.name = !w.app_name.empty() ? w.app_name : w.scope.substr(w.scope.rfind('.') + 1);
            a.functions = w.functions.get();
            a.repeat = &w;
            a.parent_scope = scope;
            a.name_bind = w.app_name_bind;
            p.apps.push_back(std::move(a));
          }
          // ... and its windows, listed per instance (repeated_windows): the walk does not go into
          // a repeated widget, whose instances are made as it is drawn.
          WindowsMenuPlan::MountWindows mw{&w, scope, {}};
          std::vector<std::pair<const Widget *, std::string>> in;
          for (auto c = w.children.rbegin(); c != w.children.rend(); ++c)
            in.emplace_back(&*c, std::string());
          while (!in.empty()) {
            auto [c, at] = in.back();
            in.pop_back();
            if (!c->repeat.empty())
              continue; // a repeat within an instance: drawn, not listed
            if (c->kind == Kind::Window && (c->id.empty() ? c->label : c->id) != kSceneWindowId) {
              mw.windows.emplace_back(c, at);
              p.any_closable = p.any_closable || c->closable;
            }
            const std::string inner =
                c->scope.empty() ? at : (at.empty() ? c->scope : at + "." + c->scope);
            for (auto g = c->children.rbegin(); g != c->children.rend(); ++g)
              in.emplace_back(&*g, inner);
          }
          if (!mw.windows.empty())
            p.repeated_mounts.push_back(std::move(mw));
        }
        continue;
      }
      const std::string inner = w.scope.empty() ? scope : resolve_bind(scope, w.scope);
      if (!w.scope.empty()) {
        v.mount = &w;
        v.mount_scope = inner;
        v.mount_parent = scope;
        if (w.contributes) // ARIADNE_SHELL.md 4.7, 4.14 what it adds
          p.contributors.push_back({&w, inner, scope});
        if (w.shares) // 4.8 and what it shares with the documents it loads
          shares[inner] = w.shares;
        // ARIADNE_SHELL.md 4.5 a load:'s mount and what it holds (a mounts: entry's is its slot's)
        if (!is_mounts_app(inner))
          loads[inner] = w.grants;
        if (w.mount_scene && !slot_wrappers.count(&w)) // a load:'s (4.3)
          scene_plan.push_back(
              {inner, !w.app_name.empty() ? w.app_name : w.scope.substr(w.scope.rfind('.') + 1),
               scope, w.mount_scene, std::string(), nullptr, nullptr, w.functions.get()});
      }
      const Widget *const mount = v.mount;
      const std::string &mount_scope = v.mount_scope;
      const std::string &mount_parent = v.mount_parent;
      switch (w.kind) {
      case Kind::Menubar:
        in_menubar = true;
        if (!mount) // SH19c the ids of the document's own menus, for contributions by id
          for (const Widget &c : w.children)
            if (c.kind == Kind::Menu && !c.id.empty())
              bar_menu_ids.insert(c.id);
        if (mount) { // §5.25 a loaded document's: an application, once per mount
          bool seen = false;
          for (const WindowsMenuPlan::App &a : p.apps)
            seen = seen || a.mount == mount;
          if (!seen) {
            WindowsMenuPlan::App a;
            a.mount = mount;
            a.bar = &w;
            a.name = !mount->app_name.empty() ? mount->app_name
                                              : mount->scope.substr(mount->scope.rfind('.') + 1);
            a.scope = mount_scope;
            a.functions = mount->functions.get();
            a.parent_scope = mount_parent;
            a.name_bind = mount->app_name_bind;
            p.apps.push_back(std::move(a));
          }
          break;
        }
        p.has_menubar = true;
        for (const Widget &c : w.children)
          if (c.kind == Kind::Menu)
            bar_menus.insert(c.label);
        break;
      case Kind::MenuItemToggle:
        if (!w.bind.empty() && !is_expr(w.bind))
          toggled.insert(resolve_at(scope, w.bind));
        break;
      case Kind::TrayIcon: // §5.22 the clock, §5.24 the bell: placed in a menubar, else the
                           // document's setting (a loaded document's are its own: ignored)
        if (mount)
          break;
        if (w.tray_clock && in_menubar)
          p.clock_placed = true;
        else if (w.tray_clock)
          p.clock_setting = w.bdef ? 1 : 0;
        else if (w.tray_bell && in_menubar)
          p.bell_placed = true;
        else if (w.tray_bell) {
          p.bell_setting = w.bdef ? 1 : 0;
          p.bell_always = w.bell_always;
        }
        break;
      case Kind::AppMenus: // ARIADNE_SHELL.md 4.9 (SH19) outside a menubar, the document's setting
        if (mount || in_menubar)
          break;
        p.app_menus = !w.bdef           ? WindowsMenuPlan::AppMenus::None
                      : w.label.empty() ? WindowsMenuPlan::AppMenus::Bar
                                        : WindowsMenuPlan::AppMenus::InMenu;
        p.app_menus_title = w.label;
        break;
      case Kind::WindowsMenu:
        if (mount) // a loaded document's Windows menu is the outer document's
          break;
        if (!w.bdef)
          p.on = false;
        else if (in_menubar)
          p.placed = true;
        if (!w.label.empty())
          p.title = w.label;
        break;
      case Kind::Mounts: { // ARIADNE_SHELL.md 4.2: the slot, and each mount open in it
        mounts.emplace_back(&w, scope);
        if (w.bind.empty())
          break;
        const std::string key = resolve_at(scope, w.bind);
        std::vector<const std::pair<const std::string, MountSlot> *> open;
        for (const auto &e : mount_slots_)
          if (e.second.slot_key == key && e.second.parent_scope == scope && e.second.wrapper)
            open.push_back(&e);
        for (auto e = open.rbegin(); e != open.rend(); ++e) { // the first on top: tree order
          todo.push_back({nullptr, scope, false, nullptr, {}, {}, *e}); // then its application
          todo.push_back({(*e)->second.wrapper.get(), scope, false, nullptr, {}, {}});
        }
        for (const auto *e : open) // 4.3 each one's scene and datasets
          if (const Widget *wr = e->second.wrapper.get(); wr->mount_scene) {
            slot_wrappers.insert(wr);
            scene_plan.push_back({e->first, e->second.name, scope, wr->mount_scene,
                                  key + cvc::state::SEPARATOR + e->second.as, w.mounts, nullptr,
                                  wr->functions.get()});
          }
        break;
      }
      case Kind::Window: {
        const std::string &id = w.id.empty() ? w.label : w.id;
        windows.push_back({w.label.empty() ? id : w.label,
                           resolve_bind(scope, "tree." + id + ".open"),
                           resolve_bind(scope, "tree." + id + ".raise")});
        if (mount && id == kSceneWindowId) // the loader's scene window, shown as its scene is
          windows.back().when_path = resolve_bind(scope, "ariadne.scene");
        p.any_closable = p.any_closable || w.closable;
        in_menubar = false;
        break;
      }
      default:
        break;
      }
      for (auto c = w.children.rbegin(); c != w.children.rend(); ++c)
        todo.push_back({&*c, inner, in_menubar, mount, mount_scope, mount_parent});
    }
  }
  for (auto &win : windows)
    if (!toggled.count(win.open_path))
      p.items.push_back(std::move(win));
  p.merged = !p.placed && bar_menus.count(p.title) != 0;
  p.app_menus_host =
      p.app_menus == WindowsMenuPlan::AppMenus::InMenu && bar_menus.count(p.app_menus_title) != 0;
  // §5.25 two mounts of one document share its name: each is told apart by its mount id, among
  // its siblings (ARIADNE_SHELL.md 4.9, SH19: the applications in the same application).
  const auto parent_of = [&p](const WindowsMenuPlan::App &a) {
    std::string best;
    for (const WindowsMenuPlan::App &o : p.apps)
      if (!o.scope.empty() && o.scope.size() > best.size() && a.scope.size() > o.scope.size() &&
          a.scope.compare(0, o.scope.size(), o.scope) == 0 &&
          a.scope[o.scope.size()] == cvc::state::SEPARATOR[0])
        best = o.scope;
    return best;
  };
  std::map<std::pair<std::string, std::string>, int> named; // (a repeated one's instances are
  for (const WindowsMenuPlan::App &a : p.apps)              // numbered instead)
    if (!a.repeat)
      ++named[{parent_of(a), a.name}];
  for (WindowsMenuPlan::App &a : p.apps)
    if (!a.repeat && named[{parent_of(a), a.name}] > 1)
      a.name += " (" + a.mount->scope.substr(a.mount->scope.rfind('.') + 1) + ")";
  p.toggled = std::move(toggled);
  // ARIADNE_SHELL.md 4.7 the root's own contributed menus its bars have not got (empty: its items
  // join as they join any of its menus), and each contributor's menus for its application menu.
  // SH19c a menu named by an id is titled by it, capitalised ("help": Help), where it has no home.
  const auto titled = [](const ContributedMenu &m) {
    Widget w = menu(m.name, {});
    if (is_menu_id(m.name)) {
      w.id = m.name;
      w.label[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(w.label[0])));
    }
    return w;
  };
  std::vector<Widget> root_menus;
  if (root.contributes)
    for (const ContributedMenu &m : root.contributes->menus)
      if (!bar_menus.count(m.name) && !(is_menu_id(m.name) && bar_menu_ids.count(m.name)))
        root_menus.push_back(titled(m));
  std::map<std::string, std::vector<Widget>> own_menus;
  for (const WindowsMenuPlan::Contributor &c : p.contributors)
    for (const ContributedMenu &m : c.mount->contributes->menus) {
      Widget w = titled(m);
      w.children = m.items;
      own_menus[c.scope].push_back(std::move(w));
    }
  root_contributed_menus_ = std::move(root_menus);
  root_bar_menus_ = std::move(bar_menus);
  root_bar_menu_ids_ = std::move(bar_menu_ids);
  own_contributed_menus_ = std::move(own_menus);
  windows_menu = std::move(p);
  mounts_widgets_ = std::move(mounts);
  load_grants_ = std::move(loads);
  // SH20 a load: with no menubar: of its own (§5.25) is a module of the application or document
  // that loads it for F2 (load_unlisted_), and for the focus too unless it takes keys of its own
  // (load_components_; ARIADNE_SHELL.md 4.6: delegate.keys go to the focused application).
  load_components_.clear();
  load_unlisted_.clear();
  for (const auto &[inner, g] : load_grants_) {
    bool listed = false;
    for (const WindowsMenuPlan::App &a : windows_menu.apps)
      listed = listed || a.scope == inner;
    if (listed)
      continue;
    load_unlisted_.insert(inner);
    if (!(g && g->holds("delegate.keys")))
      load_components_.insert(inner);
  }
  shares_of_ = std::move(shares);
  scene_plan_ = std::move(scene_plan);
}

std::vector<Runtime::Impl::RepeatedWindow> Runtime::Impl::repeated_windows() {
  std::vector<RepeatedWindow> out;
  for (const auto &[tmpl, scope] : windows_menu.repeated) {
    // The instances its windows are drawn with this frame.
    const RepeatInstances live = eval_repeat(*tmpl, &scope);
    for (int i = 0; i < live.count; ++i) {
      const InstanceTokens tok = live.tokens(i);
      const auto fill = [&tok](std::string s) {
        replace_in(s, kIndexToken, tok.idx);
        replace_in(s, kKeyToken, tok.key);
        return s;
      };
      RepeatedWindow r;
      r.id = fill(tmpl->id.empty() ? tmpl->label : tmpl->id);
      r.open_path = resolve_bind(scope, "tree." + r.id + ".open");
      r.raise_path = resolve_bind(scope, "tree." + r.id + ".raise");
      if (windows_menu.toggled.count(r.open_path))
        continue;
      // Its title as the window shows it: the bound one (a peer's name), else its label.
      r.title = fill(tmpl->label);
      if (!tmpl->bind.empty()) {
        const std::string bind = fill(tmpl->bind);
        const std::string t =
            is_expr(bind) ? eval_text(bind) : read_string(app, resolve_at(scope, bind));
        if (!t.empty())
          r.title = t;
      }
      out.push_back(std::move(r));
    }
  }
  // #1683's comment: the windows of each instance of a repeated mount, after its application's
  // name ("tx.wtf: Sign in"), so a window behind a maximized one can be brought back.
  for (const WindowsMenuPlan::MountWindows &m : windows_menu.repeated_mounts) {
    RepeatInstances live;
    {
      const ScopedTo in(*this, m.scope, nullptr);
      live = eval_repeat(*m.mount);
    }
    for (int i = 0; i < live.count; ++i) {
      const InstanceTokens tok = live.tokens(i);
      const auto fill = [&tok](std::string s) {
        replace_in(s, kIndexToken, tok.idx);
        replace_in(s, kKeyToken, tok.key);
        return s;
      };
      const std::string inst = resolve_bind(m.scope, instance_scope(m.mount->scope, tok));
      if (!quit_apps.empty() && !app_running(inst))
        continue; // a quit application's windows come back with it
      std::string app_name;
      for (const WindowsMenuPlan::App &a : frame_apps)
        if (a.scope == inst)
          app_name = a.name;
      for (const auto &[w, at] : m.windows) {
        RepeatedWindow r;
        const std::string id = fill(w->id.empty() ? w->label : w->id);
        const std::string scope = at.empty() ? inst : resolve_bind(inst, fill(at));
        r.id = scope + "/" + id;
        r.open_path = resolve_bind(scope, "tree." + id + ".open");
        r.raise_path = resolve_bind(scope, "tree." + id + ".raise");
        if (windows_menu.toggled.count(r.open_path))
          continue;
        r.title = fill(w->label.empty() ? id : w->label);
        r.own_title = r.title;
        if (!app_name.empty())
          r.title = app_name + ": " + r.title;
        out.push_back(std::move(r));
      }
    }
  }
  return out;
}

bool Runtime::Impl::windows_menu_listed(const WindowsMenuPlan::Item &it) {
  return it.when_path.empty() || read_string(app, it.when_path) == "1";
}

bool Runtime::Impl::windows_menu_has_items() {
  return std::any_of(windows_menu.items.begin(), windows_menu.items.end(),
                     [&](const WindowsMenuPlan::Item &it) { return windows_menu_listed(it); }) ||
         !frame_apps.empty() ||
         ((!windows_menu.repeated.empty() || !windows_menu.repeated_mounts.empty()) &&
          !repeated_windows().empty());
}

void Runtime::Impl::emit_windows_menu(const std::string &title) {
  if (!windows_menu.on || windows_menu_drawn || !windows_menu_has_items())
    return;
  windows_menu_drawn = true;
  Backend &b = *backend;
  if (!b.begin_menu(title.c_str()))
    return;
  emit_windows_menu_items();
  b.end_menu();
}

void Runtime::Impl::emit_windows_menu_items() {
  Backend &b = *backend;
  // As a window manager's Windows menu: picking a window shows it, in front. Its tick says it is
  // open; picking an open one raises it rather than closing it (its X closes it).
  // SH20 F1 its raise is the Runtime's own, which takes the focus (behind a modal prompt, kept for
  // when it closes).
  const auto item = [&](const std::string &title, const std::string &open_path,
                        const std::string &raise_path) {
    const bool cur = read_bool_or_seed(app, open_path, 1) != 0;
    if (b.menu_item_toggle(title.c_str(), cur).committed) {
      write<int>(app, open_path, 1);
      if (modal_active()) {
        write<std::string>(app, raise_path, "1");
        runtime_raises_[raise_path] = 0;
        return;
      }
      FocusWin w{std::string(), raise_path, std::string()};
      const std::size_t tree =
          raise_path.rfind(std::string(cvc::state::SEPARATOR) + "tree" + cvc::state::SEPARATOR);
      const std::string scope =
          tree == std::string::npos ? std::string() : raise_path.substr(0, tree);
      w.app = focus_app_of(scope);
      w.own = app_of(scope);
      for (const auto &[id, drawn] : last_frame_windows_)
        if (drawn.raise_path == raise_path)
          w = drawn;
      take_focus_window(w);
    }
  };
  // SH20 F1 Main view: the main view takes the focus, for the front application (or the
  // document), from the keyboard as every menu is.
  if (b.menu_item_action("Main view"))
    activate_main(front_shown());
  b.separator();
  // ARIADNE_SHELL.md 4.9 (SH19) the document's own windows, then each application's under its
  // name (dimmed), its nested ones after it.
  struct Entry {
    std::string id, title, open_path, raise_path;
    int app = -1;
  };
  std::vector<Entry> entries;
  for (const WindowsMenuPlan::Item &it : windows_menu.items)
    if ((quit_apps.empty() || app_running(it.open_path)) && // §5.25 a quit application's come
        windows_menu_listed(it))                            // back with it
      entries.push_back(
          {std::string(), it.title, it.open_path, it.raise_path, innermost_app(it.open_path)});
  for (RepeatedWindow &r : repeated_windows()) {
    const int k = innermost_app(r.open_path);
    entries.push_back({r.id, k >= 0 && !r.own_title.empty() ? r.own_title : r.title, r.open_path,
                       r.raise_path, k});
  }
  const auto list = [&](int k) {
    for (const Entry &e : entries)
      if (e.app == k) {
        if (!e.id.empty())
          b.push_id(e.id.c_str()); // two instances may share a title (the label, before names)
        item(e.title, e.open_path, e.raise_path);
        if (!e.id.empty())
          b.pop_id();
      }
  };
  list(-1);
  bool above =
      std::any_of(entries.begin(), entries.end(), [](const Entry &e) { return e.app < 0; });
  std::vector<std::size_t> order; // the applications, each before its nested ones
  std::function<void(int)> visit = [&](int parent) {
    for (std::size_t k = 0; k < frame_apps.size(); ++k)
      if (frame_apps[k].parent == parent) {
        order.push_back(k);
        visit(static_cast<int>(k));
      }
  };
  visit(-1);
  for (std::size_t k : order) {
    if (std::none_of(entries.begin(), entries.end(),
                     [k](const Entry &e) { return e.app == static_cast<int>(k); }))
      continue;
    b.push_id(("##windows." + frame_apps[k].scope).c_str());
    if (above)
      b.separator();
    b.begin_disabled();
    b.menu_item_action(app_path_name(k).c_str());
    b.end_disabled();
    list(static_cast<int>(k));
    b.pop_id();
    above = true;
  }
  // §5.25 the loaded documents with a menubar: ticked while running; untick to quit one, tick to
  // open it again as it was.
  // ... and, where no menu holds the applications (SH19), each one, ticked while it runs
  if (!frame_apps.empty() && windows_menu.app_menus != WindowsMenuPlan::AppMenus::InMenu) {
    b.separator();
    b.text_line("Applications");
    for (std::size_t k = 0; k < frame_apps.size(); ++k) {
      const WindowsMenuPlan::App &a = frame_apps[k];
      b.push_id(("##app." + a.scope).c_str());
      const bool running = app_running(a.scope);
      // ARIADNE_SHELL.md 4.9 (SH19) a nested one by its path: names are only its siblings' own
      const BoolEdit e = b.menu_item_toggle(app_path_name(k).c_str(), running);
      if (e.committed && e.value != running)
        queued_events.push_back(
            {kAppEvent + std::string(e.value ? "open:" : "quit:") + a.scope, prefix});
      b.pop_id();
    }
  }
}

// A tray icon as the backend draws it this frame: its glyph (a named icon's, cvc/ariadne/icons.h,
// or its label as written), its badge (a text or an expression, as a picture's badge is, §5.11; ""
// and "0" show none) and the badge's tone.
Backend::TrayIcon Runtime::Impl::tray_spec(const Widget &w) {
  Backend::TrayIcon t;
  t.glyph = std::string(icon_glyph(w.label, backend->unicode_glyphs()));
  if (named_icon(w.label))
    t.icon = w.label;
  t.badge = is_expr(w.badge) ? eval_text_or_literal(w.badge) : w.badge;
  if (t.badge == "0")
    t.badge.clear();
  const std::string tone = is_expr(w.tone) ? eval_text(w.tone) : w.tone;
  t.tone = tone == "error" ? 2 : tone == "warn" ? 1 : 0;
  t.menu = !w.children.empty();
  t.picture = tray_picture(w);
  return t;
}

// §5.22 a tray icon's `icon:`: the published name of its picture, round and a little over the
// bar's height (64 px, sharp on a phone's dense screen), or "" while it loads, if it fails, in a
// terminal, or with none. A video URL (an avatar can be one) plays as a decorative video: silent,
// looping, by itself; an animated GIF or WebP moves, as an image:'s does.
std::string Runtime::Impl::tray_picture(const Widget &w) {
  if (w.button_icon.empty() || backend->capabilities().terminal)
    return std::string();
  const std::string icon = is_expr(w.button_icon) ? eval_text(w.button_icon) : w.button_icon;
  if (icon.empty())
    return std::string();
  if (!media::is_uri(icon))
    return icon; // a host-published picture
  constexpr int kPx = 64;
  if (media::is_video_uri(icon)) {
    media::PlayerSource ps;
    ps.uri = icon;
    ps.scope = current_prefix(); // fetched as its principal (ARIADNE_SHELL.md 4.12)
    ps.auth = w.media_auth;
    ps.video = true;
    ps.frame_w = ps.frame_h = kPx;
    ps.loop = ps.muted = true;
    ps.audio = false;
    PlayerSlot &p = player_slot("tray#" + icon, ps);
    if (p.player && !p.autoplay_done && p.state == media::PlayerState::Ready) {
      p.autoplay_done = true;
      p.player->play();
    }
    if (player_frame(p, kPx, kPx, ImageFit::Cover, ImageShape::Circle, steady_seconds()))
      return p.frame_name;
    return std::string();
  }
  media::ImageRequest rq;
  rq.uri = icon;
  rq.scope = current_prefix(); // fetched as its principal (ARIADNE_SHELL.md 4.12)
  rq.auth = w.media_auth;
  rq.w = rq.h = kPx;
  rq.fit = media::Fit::Cover;
  rq.shape = media::Shape::Circle;
  media::ImageView v;
  const std::string name = media_picture(rq, v);
  return v.status == media::LoadStatus::Ready ? name : std::string();
}

namespace {
// `when` in local time, as strftime formats it with `fmt`.
std::string local_time(std::chrono::system_clock::time_point when, const char *fmt) {
  const std::time_t t = std::chrono::system_clock::to_time_t(when);
  std::tm tm{};
#ifdef _WIN32
  if (localtime_s(&tm, &t) != 0)
    return std::string();
#else
  if (!localtime_r(&t, &tm))
    return std::string();
#endif
  char buf[64] = "";
  return std::strftime(buf, sizeof buf, fmt, &tm) ? std::string(buf) : std::string();
}
} // namespace

bool Runtime::Impl::clock_on_by_default() const {
  return windows_menu.clock_setting >= 0 ? windows_menu.clock_setting == 1 : clock_default;
}

namespace {
// `path` is `scope` or under it.
bool path_under(const std::string &path, const std::string &scope) {
  return path == scope ||
         (path.size() > scope.size() && path.compare(0, scope.size(), scope) == 0 &&
          path[scope.size()] == cvc::state::SEPARATOR[0]);
}
} // namespace

// §5.25 this frame's applications: the plan's, a repeated one as many as its repeat: makes now,
// each named "<name> <n>" with its instance's scope and its bar's per-instance copy.
void Runtime::Impl::plan_frame_apps() {
  frame_apps.clear();
  frame_app_bars.clear();
  for (const WindowsMenuPlan::App &a : windows_menu.apps) {
    if (!a.repeat) {
      WindowsMenuPlan::App app_ = a;
      if (!a.name_bind.empty()) { // §5.25 the mount's name:, read in the scope it sits in
        const ScopedTo in(*this, a.parent_scope, nullptr);
        if (std::string n = mount_name_of(a.name_bind); !n.empty())
          app_.name = std::move(n);
      }
      frame_apps.push_back(std::move(app_));
      continue;
    }
    RepeatInstances live;
    {
      const ScopedTo in(*this, a.parent_scope, nullptr);
      live = eval_repeat(*a.repeat);
    }
    for (int i = 0; i < live.count; ++i) {
      const InstanceTokens tok = live.tokens(i);
      const auto fill = [&tok](std::string s) {
        replace_in(s, kIndexToken, tok.idx);
        replace_in(s, kKeyToken, tok.key);
        return s;
      };
      WindowsMenuPlan::App inst = a;
      inst.scope = resolve_bind(a.parent_scope, instance_scope(a.repeat->scope, tok));
      std::string name;
      if (!a.name_bind.empty()) { // this instance's name:, {i} and {key} filled in
        const ScopedTo in(*this, a.parent_scope, nullptr);
        name = mount_name_of(fill(a.name_bind));
      }
      // Else its name, numbered ("Lab 1") or by its child ("Lab tx_wtf"); a name with a token
      // (as: "{key}" makes the mount id one) has it filled in instead.
      if (name.empty())
        name = a.name.find('{') != std::string::npos ? fill(a.name)
               : live.keyed                          ? a.name + " " + tok.key
                                                     : a.name + " " + std::to_string(i + 1);
      inst.name = std::move(name);
      frame_app_bars.push_back(substitute_index(*a.bar, tok));
      inst.bar = &frame_app_bars.back();
      inst.repeat = nullptr;
      frame_apps.push_back(std::move(inst));
    }
  }
  // ARIADNE_SHELL.md 4.9 (SH19) each one's parent: the innermost other application around it.
  for (std::size_t i = 0; i < frame_apps.size(); ++i) {
    int best = -1;
    for (std::size_t j = 0; j < frame_apps.size(); ++j)
      if (j != i && frame_apps[j].scope != frame_apps[i].scope &&
          path_under(frame_apps[i].scope, frame_apps[j].scope) &&
          (best < 0 || frame_apps[j].scope.size() > frame_apps[best].scope.size()))
        best = static_cast<int>(j);
    frame_apps[i].parent = best;
  }
  // Each application's name once among its siblings: a second one a name: gives again is told
  // apart by a number ("tx.wtf 2"), as two menus of one title would be one menu to a terminal's
  // bar. Under different parents two keep one name.
  for (std::size_t i = 0; i < frame_apps.size(); ++i) {
    const auto taken = [&](const std::string &n) {
      for (std::size_t j = 0; j < i; ++j)
        if (frame_apps[j].parent == frame_apps[i].parent && frame_apps[j].name == n)
          return true;
      return false;
    };
    if (!taken(frame_apps[i].name))
      continue;
    for (int k = 2;; ++k)
      if (std::string n = frame_apps[i].name + " " + std::to_string(k); !taken(n)) {
        frame_apps[i].name = std::move(n);
        break;
      }
  }
}

int Runtime::Impl::innermost_app(const std::string &scope) const {
  int best = -1;
  for (std::size_t j = 0; j < frame_apps.size(); ++j)
    if (path_under(scope, frame_apps[j].scope) &&
        (best < 0 || frame_apps[j].scope.size() > frame_apps[best].scope.size()))
      best = static_cast<int>(j);
  return best;
}

std::string Runtime::Impl::app_path_name(std::size_t k) const {
  std::string name = frame_apps[k].name;
  for (int p = frame_apps[k].parent; p >= 0; p = frame_apps[p].parent)
    name = frame_apps[p].name + " \xE2\x80\xBA " + name; // ›
  return name;
}

bool Runtime::Impl::is_app_scope(const std::string &scope) const {
  for (const WindowsMenuPlan::App &a : frame_apps)
    if (a.scope == scope)
      return true;
  return false;
}

bool Runtime::Impl::app_running(const std::string &path) const {
  for (const std::string &q : quit_apps)
    if (path_under(path, q))
      return false;
  return true;
}

namespace {
// §5.25 an application's key under ariadne.apps: its scope from the document's prefix with the
// `includes` segments left out and the rest joined by '_' (includes.fe is fe, a repeated mount's
// includes.cam.0 is cam_0, a nested includes.a.includes.b is a_b).
std::string app_key(const std::string &scope) {
  std::string key;
  std::size_t at = 0;
  while (at <= scope.size()) {
    std::size_t dot = scope.find(cvc::state::SEPARATOR[0], at);
    if (dot == std::string::npos)
      dot = scope.size();
    const std::string segment = scope.substr(at, dot - at);
    if (!segment.empty() && segment != "includes")
      key += (key.empty() ? "" : "_") + segment;
    at = dot + 1;
  }
  return key;
}
} // namespace

// §5.25 this frame's applications, mirrored under the document's prefix
// (docs/roadmap/ARIADNE_SHELL.md 4.9): ariadne.apps.<key>.{name, scope, running}, scope written
// from the prefix as (ps) writes a process's, and ariadne.name. Only what changed is written; an
// application gone from the tree is taken out.
void Runtime::Impl::mirror_apps() {
  if (root.app_name != mirrored_name || !mirrored_mounted_) {
    write<std::string>(app, resolve_bind(prefix, "ariadne.name"), root.app_name);
    mirrored_name = root.app_name;
    // ARIADNE_SHELL.md 4.7 (SH19c) the outermost document is not mounted
    write<std::string>(app, resolve_bind(prefix, "ariadne.mounted"), "0");
    mirrored_mounted_ = true;
  }
  if (frame_apps.empty() && mirrored_apps.empty())
    return;
  const std::string base = resolve_bind(prefix, "ariadne.apps");
  std::map<std::string, MirroredApp> now;
  // 4.14 the application in front, and the requests the gate holds (each frame: both change by
  // the verbs, on the programs' threads).
  const std::string fk = front_path();
  const std::string front = fk.empty() ? std::string() : read_string(app, fk);
  std::map<std::string, std::string> asked;
  {
    std::lock_guard<std::mutex> lock(view_gate_->m);
    for (const auto &[scope, ask] : view_gate_->asks)
      asked[scope] = ask.allowed ? "allowed" : (ask.notice != 0 ? "asked" : "");
  }
  std::set<std::string> look_asked; // SH18b the applications whose look question waits
  {
    std::lock_guard<std::mutex> lock(view_gate_->m);
    for (const auto &[scope, a] : view_gate_->looks)
      if (!a.waiting.empty())
        look_asked.insert(scope);
  }
  // ARIADNE_SHELL.md 4.11 a mounts: application's budget and its share of it, for the Processes
  // view: its last frame's steps and seconds, its memory, each limit, and whether it was held; at
  // most twice a second, as the view polls.
  const bool budgets = mounts_mirrored_at_ < 0.0 || frame_t - mounts_mirrored_at_ >= 0.5 ||
                       frame_t < mounts_mirrored_at_;
  if (budgets)
    mounts_mirrored_at_ = frame_t;
  for (const WindowsMenuPlan::App &a : frame_apps) {
    MirroredApp m;
    m.name = a.name;
    m.scope = cvc::state_exec::process_scope(a.scope, prefix);
    if (a.parent >= 0) // ARIADNE_SHELL.md 4.9 (SH19)
      m.parent = app_key(cvc::state_exec::process_scope(frame_apps[a.parent].scope, prefix));
    m.running = app_running(a.scope);
    m.front = !front.empty() && app_id_of(a.scope) == front;
    m.attention = attention_.count(a.scope) != 0;
    if (const auto it = asked.find(a.scope); it != asked.end())
      m.main_view = it->second;
    // A question that waits shows as asked, unless the user has said no since: the frame takes it
    // away.
    const std::string answered = read_string(app, resolve_bind(prefix, grants_key(a.scope)) +
                                                      cvc::state::SEPARATOR + "main_window");
    if (answered == "denied")
      m.main_window = "refused";
    else if (look_asked.count(a.scope))
      m.main_window = "asked";
    else if (answered == "allowed")
      m.main_window = "allowed";
    const auto slot = mount_slots_.find(a.scope);
    if (slot != mount_slots_.end())
      m.principal = slot->second.principal;
    // ARIADNE_SHELL.md 4.9 what it asked for (its requires:'s grant tokens) and what it holds now
    if (a.mount)
      for (const HostRequirement &req : a.mount->requirements)
        if (is_grant_token(req.name) &&
            (',' + m.asked + ',').find(',' + req.name + ',') == std::string::npos)
          m.asked += (m.asked.empty() ? "" : ",") + req.name;
    if (const MountGrants *g = grants_of(a.scope))
      for (const std::string &t : g->held)
        m.grants += (m.grants.empty() ? "" : ",") + t;
    std::string key = app_key(m.scope);
    if (key.empty())
      key = "app";
    for (int n = 2; now.count(key); ++n) // two scopes that read alike: the later one numbered
      key = app_key(m.scope) + "_" + std::to_string(n);
    const auto was = mirrored_apps.find(key);
    const std::string at = base + cvc::state::SEPARATOR + key + cvc::state::SEPARATOR;
    if (was == mirrored_apps.end() || was->second.name != m.name)
      write<std::string>(app, at + "name", m.name);
    if (was == mirrored_apps.end() || was->second.scope != m.scope)
      write<std::string>(app, at + "scope", m.scope);
    if (was == mirrored_apps.end() || was->second.parent != m.parent)
      write<std::string>(app, at + "parent", m.parent);
    if (was == mirrored_apps.end() || was->second.running != m.running)
      write<int>(app, at + "running", m.running ? 1 : 0);
    if (was == mirrored_apps.end() || was->second.principal != m.principal)
      write<std::string>(app, at + "principal", m.principal);
    if (was == mirrored_apps.end() || was->second.asked != m.asked)
      write<std::string>(app, at + "asked", m.asked);
    if (was == mirrored_apps.end() || was->second.grants != m.grants)
      write<std::string>(app, at + "grants", m.grants);
    if (was == mirrored_apps.end() || was->second.front != m.front)
      write<int>(app, at + "front", m.front ? 1 : 0);
    if (was == mirrored_apps.end() || was->second.main_view != m.main_view)
      write<std::string>(app, at + "main_view", m.main_view);
    if (was == mirrored_apps.end() || was->second.attention != m.attention)
      write<int>(app, at + "attention", m.attention ? 1 : 0);
    if (was == mirrored_apps.end() || was->second.main_window != m.main_window)
      write<std::string>(app, at + "main_window", m.main_window);
    if (slot != mount_slots_.end() && slot->second.account &&
        (budgets || was == mirrored_apps.end())) {
      const cvc::state_exec::frame_account &acc = *slot->second.account;
      const Runtime::MountBudget &b = slot->second.budget;
      const std::string bt = at + "budget" + cvc::state::SEPARATOR;
      write<double>(app, bt + "steps", static_cast<double>(acc.last_steps.load()));
      write<double>(app, bt + "max_steps", static_cast<double>(b.steps));
      write<double>(app, bt + "time", acc.last_seconds.load());
      write<double>(app, bt + "max_time", b.time);
      write<double>(app, bt + "memory", static_cast<double>(acc.memory.load()));
      write<double>(app, bt + "max_memory", static_cast<double>(b.memory));
      write<int>(app, bt + "held", slot->second.held_since >= 0.0 ? 1 : 0);
    }
    now.emplace(std::move(key), std::move(m));
  }
  for (const auto &[key, m] : mirrored_apps)
    if (!now.count(key)) {
      try {
        cvc::state::instance(app)(base).removeChild(key);
      } catch (const std::exception &) {
      }
    }
  mirrored_apps = std::move(now);
}

// §5.25 the loaded documents' menus, each under its name: its menubar's entries (its menus as
// submenus), drawn in its scope with its functions, then Restart <name> and Quit <name>. Once a
// frame, in the first bar that is the document's own. ARIADNE_SHELL.md 4.9 (SH19): only the
// top-level applications here; a nested one is drawn in its parent's menu.
void Runtime::Impl::emit_app_menus() {
  if (apps_drawn || frame_apps.empty() || windows_menu.app_menus == WindowsMenuPlan::AppMenus::None)
    return;
  if (windows_menu.app_menus == WindowsMenuPlan::AppMenus::InMenu) {
    // ARIADNE_SHELL.md 4.9 (SH19) the menu that holds them draws them; a bar without one gets
    // one, here, after its menus.
    if (windows_menu.app_menus_host || app_children(-1).empty())
      return;
    Backend &b = *backend;
    b.push_id("##app_menus");
    if (!b.begin_menu(windows_menu.app_menus_title.c_str())) {
      b.pop_id();
      return;
    }
    push_then([this] {
      backend->end_menu();
      backend->pop_id();
    });
    emit_hosted_apps();
    return;
  }
  apps_drawn = true;
  push_app_menus(-1);
}

// ARIADNE_SHELL.md 4.9 (SH19) in the menu that holds them (at its `- app_menus`, else after its
// items): the top-level applications no app_menu: row placed above.
void Runtime::Impl::emit_hosted_apps() {
  if (apps_drawn)
    return;
  apps_drawn = true;
  const std::vector<std::size_t> ks = app_children(-1);
  for (auto k = ks.rbegin(); k != ks.rend(); ++k)
    if (!apps_placed_.count(*k))
      push_then([this, k = *k] { app_menu(k); });
}

std::vector<std::size_t> Runtime::Impl::app_children(int parent) const {
  std::vector<std::size_t> out;
  for (std::size_t k = 0; k < frame_apps.size(); ++k)
    if (frame_apps[k].parent == parent && app_running(frame_apps[k].scope) &&
        !(frame_apps[k].mount && frame_apps[k].mount->mount_menu == "none"))
      out.push_back(k); // a quit one is reopened from Windows > Applications; a menu: none one
                        // has no menu
  return out;
}

// On the walk, in order. (frame_apps stays as plan_frame_apps made it for the frame.)
void Runtime::Impl::push_app_menus(int parent) {
  const std::vector<std::size_t> ks = app_children(parent);
  for (auto k = ks.rbegin(); k != ks.rend(); ++k)
    push_then([this, k = *k] { app_menu(k); });
}

// One application's menu (ARIADNE_SHELL.md 4.9, SH19), in order: its role: app menu's items, its
// bar's other entries, the menus it contributes that its parent has not got (or all of them,
// without extend.menubar), all in its scope with its functions; then its nested applications'
// menus; then under a separator its commands.
void Runtime::Impl::app_menu(std::size_t k, const std::string &title, const Widget *row) {
  if (k >= frame_apps.size() || !app_running(frame_apps[k].scope))
    return;
  Backend &b = *backend;
  const WindowsMenuPlan::App &a = frame_apps[k];
  // SH19 a load:'s `menu: inline`: its entries straight in its parent's menu, without its own
  // title or commands (its parent's are its).
  const bool inline_ = a.mount && a.mount->mount_menu == "inline" && a.parent >= 0;
  if (!inline_) {
    b.push_id(("##app." + a.scope).c_str());
    const std::string shown = title.empty() ? a.name : title;
    bool open = false;
    const bool attention = attention_.count(a.scope) != 0; // SH20 F2 it waits for the focus
    if (row && (!row->button_icon.empty() || row->menu_icons) && b.capabilities().menu_icon) {
      MenuItemLook look = menu_look(*row, shown); // SH19 its row's icon, as SH10 drew it
      look.attention = attention;
      open = !look.icon.empty() || !look.letter.empty() || attention
                 ? b.begin_menu_with(shown.c_str(), look)
                 : b.begin_menu(shown.c_str());
    } else if (attention) { // its mark beside the label, never in it: the label stays its identity
      MenuItemLook look;
      look.attention = true;
      open = b.begin_menu_with(shown.c_str(), look);
    } else {
      open = b.begin_menu(shown.c_str());
    }
    if (!open) {
      b.pop_id();
      return;
    }
  }
  const std::vector<const Widget *> own = own_menus_for(a);
  const bool nested = !app_children(static_cast<int>(k)).empty();
  // The walk is a stack: what is pushed last is drawn first.
  if (!inline_)
    push_then([this, k] { app_commands(frame_apps[k]); });
  if (!inline_ && ((a.bar && !a.bar->children.empty()) || !own.empty() || nested))
    push_then([this] { backend->separator(); });
  push_app_menus(static_cast<int>(k));
  if (!a.bar && own.empty()) // ARIADNE_SHELL.md 4.9 a mounts: application without a bar
    return;
  const PushedScope in = push_scope(a.scope, a.functions);
  ++app_menu_depth;
  push_then([this, in] {
    --app_menu_depth;
    pop_scope(in);
  });
  push_menus(own);
  if (a.bar)
    emit_app_bar(*a.bar);
}

// An application's bar in its menu: its entries as written, each a submenu, except its role: app
// menu (the first, while shown), whose items come first, straight in the application's menu, with
// what the documents it loads add to that menu's title after them.
void Runtime::Impl::emit_app_bar(const Widget &bar) {
  std::size_t role = bar.children.size();
  for (std::size_t i = 0; i < bar.children.size() && role == bar.children.size(); ++i)
    if (bar.children[i].kind == Kind::Menu && bar.children[i].app_role && visible(bar.children[i]))
      role = i;
  for (std::size_t i = bar.children.size(); i-- > 0;) {
    if (i == role)
      continue;
    push_then([this, &bar, i] {
      emit_path.push_back(i);
      push_then([this] { emit_path.pop_back(); });
      begin_emit(bar.children[i]);
    });
  }
  if (role == bar.children.size())
    return;
  push_then([this, &bar, role] {
    const Widget &m = bar.children[role];
    emit_path.push_back(role);
    ++menu_depth; // its items are in a menu, as they would be under its title
    push_then([this] {
      --menu_depth;
      emit_path.pop_back();
    });
    emit_contributions(menu_contributions(m.label, m.id), !m.children.empty());
    emit_children(m);
  });
}

// The end of an application's menu: where its scene is drawn (ARIADNE_SHELL.md 4.4),
// Permissions..., Restart and Quit, and Close for a mounts: entry's.
void Runtime::Impl::app_commands(const WindowsMenuPlan::App &a) {
  Backend &b = *backend;
  // ARIADNE_SHELL.md 4.9 (SH19) its windows to the front, and the focus
  if (b.menu_item_action("Bring to front"))
    queued_events.push_back({kAppEvent + std::string("front:") + a.scope, prefix});
  // SH6 the main view or its window, the user's choice (whatever the document's override says):
  // offered while the document has a front: key and the application's scene is drawn here.
  if (!front_path().empty() && outer_app_scope(prefix, a.scope) == a.scope &&
      (mount_scene_drawn(a.scope) || main_canvas_plan(a.scope))) {
    const bool in_front = front_shown() == a.scope;
    if (b.menu_item_action(in_front ? "Show in a window" : "Show in the main view"))
      queued_events.push_back(
          {kAppEvent + std::string(in_front ? "view-window:" : "view-main:") + a.scope, prefix});
  }
  // ARIADNE_SHELL.md 4.12 (SH14) a document from a file or the network: its badge, the shell's
  // words (drawn disabled: it never runs), where it comes from and how far it is trusted.
  if (const auto badge = badges_.find(a.scope); badge != badges_.end()) {
    b.begin_disabled();
    b.menu_item_action(badge->second.c_str());
    b.end_disabled();
  }
  // ARIADNE_SHELL.md 4.5, 4.9 what it asked for and holds, each token one the user can withdraw
  if (b.menu_item_action("Permissions..."))
    queued_events.push_back({kAppEvent + std::string("permissions:") + a.scope, prefix});
  if (b.menu_item_action(("Restart " + a.name).c_str()))
    queued_events.push_back({kAppEvent + std::string("restart:") + a.scope, prefix});
  // ARIADNE_SHELL_SH17.md 4.14 (SH17f) a sandboxed application running here, to a process of its
  // own without a restart.
  if (can_move_out(a.scope) && b.menu_item_action("Move to its own process"))
    queued_events.push_back({kAppEvent + std::string("move-out:") + a.scope, prefix});
  if (b.menu_item_action(("Quit " + a.name).c_str()))
    queued_events.push_back({kAppEvent + std::string("quit:") + a.scope, prefix});
  if (is_mounts_app(a.scope) && b.menu_item_action(("Close " + a.name).c_str()))
    queued_events.push_back({kAppEvent + std::string("close:") + a.scope, prefix});
  b.end_menu();
  b.pop_id();
}

// §5.25 Quit: the application's windows, menus and tray icons go, its on_tick: and the programs it
// started stop, and so do the children they spawned or forked, which share its scope (an action
// that has ended leaves its children running). Its state stays, so opening it again (Windows >
// Applications) resumes it.
void Runtime::Impl::quit_app(const std::string &scope) {
  // ARIADNE_SHELL_SH17.md 4.14 (SH17f) a move under way stops first: its family runs here again,
  // and goes below as it would.
  for (auto &[sub, slot] : mount_slots_)
    if (slot.move && (path_under(sub, scope) || path_under(scope, sub)))
      roll_back_move(sub, slot, "it was quit");
  // ARIADNE_SHELL_SH17.md 4.3 (SH17c) a mount inside an out-of-process application: its processes
  // there are killed by scope (the application's own Quit ends the whole process, below).
  {
    std::string sub;
    if (ProgramLink *l = link_for(scope, &sub); l && sub != scope)
      link_send(*l, cvc::state_exec::make_dict({{"k", cvc::state_exec::value_t("kill")},
                                                {"scope", cvc::state_exec::value_t(scope)}}));
  }
  // ARIADNE_SHELL_SH17.md 4.2 (SH17a) Quit ends its sandbox process: close, then a kill 500 ms on.
  for (auto &[sub, slot] : mount_slots_)
    if (slot.process && path_under(sub, scope)) {
      slot.process->close();
      slot.holding = false;
    }
  release_front(scope); // ARIADNE_SHELL.md 4.14 the default main window comes back
  for (auto it = mount_ticks_.begin(); it != mount_ticks_.end();) {
    if (path_under(it->first, scope)) {
      stop_resident(it->second.resident);
      it = mount_ticks_.erase(it);
    } else {
      ++it;
    }
  }
  if (group_ || used_scheduler_) { // where they run: its group's scheduler, else group 0's
    try {
      cvc::state_exec::async_scheduler &sched = current_sched();
      for (const auto &[pid, ac] : live_actions_)
        if (ac && !ac->ended && path_under(ac->scope, scope)) {
          // An action and its forks on its own scheduler: an action group's (S3d), else `sched`.
          cvc::state_exec::exec_group *const in = group_for(ac->ictx.sched);
          cvc::state_exec::async_scheduler &where = in ? in->sched() : sched;
          where.kill(pid);
          for (const int child : ac->children)
            where.kill(child);
        }
      // Every process under it, in the document's group, its action groups (S3d), where an action
      // placed there spawned its children, and its spawn groups (S3b), where a spawn-isolated child
      // keeps its parent's scope: the children still queued there made first (R3b F1).
      apply_queued_spawns(scope);
      const std::string rel = cvc::state_exec::process_scope(scope, prefix);
      std::vector<cvc::state_exec::async_scheduler *> scheds{&sched};
      for (const auto &ag : action_groups_)
        scheds.push_back(&ag->group->sched());
      for (const auto &sg : spawn_groups_)
        scheds.push_back(&sg->group->sched());
      for (cvc::state_exec::async_scheduler *s : scheds)
        for (const cvc::state_exec::process_info &p : s->list_processes())
          if (p.owner == owner_ && !cvc::state_exec::is_finished(p.status) &&
              path_under(p.scope, rel))
            s->kill(p.pid);
    } catch (const std::exception &) {
    }
  }
  // ARIADNE_SHELL_SH17.md SH17d-7c the streams its programs opened, or took, go with them: their
  // producers (a camera, a microphone) stop, and the players draining them. In process and out
  // alike: an application in its own process opens its streams here, at its calls.
  try {
    close_scope_streams(app, &doc_scope_, scope);
  } catch (const std::exception &e) {
    warn_once("ari: quitting '" + scope + "': closing its streams: " + e.what());
  }
  quit_apps.insert(scope);
  // ARIADNE_SHELL_SH20.md F4c the focus passes on, past it and the applications nested in it (a
  // sandboxed one that stops comes here too); it asks for no attention.
  forget_focus_of(scope);
  if (!focused_app_.empty() && path_under(focused_app_, scope))
    pass_focus_on(scope, true);
}

// §5.25 Restart: Quit, then a full reset. Its state is dropped, its notifications too, and it
// starts again as when it was first loaded: its holes planted, its command line and keys' defaults
// published (ARIADNE_SHELL.md 4.6), its data: linked (4.3), its state: written (§5.3), its init:
// run, its on_tick: started.
void Runtime::Impl::restart_app(const std::string &scope) {
  quit_app(scope);
  const std::size_t dot = scope.rfind(cvc::state::SEPARATOR[0]);
  try {
    if (dot == std::string::npos)
      cvc::state::instance(app).removeChild(scope);
    else
      cvc::state::instance(app)(scope.substr(0, dot)).removeChild(scope.substr(dot + 1));
  } catch (const std::exception &) {
  }
  // What the walk writes under a mount once, before its init: (emit_container), it writes again
  // now that its subtree went: for it and every load: inside it.
  for (std::set<std::string> *done : {&wired_mounts, &ran_inits, &prepared_mounts_, &data_bound_})
    for (auto it = done->begin(); it != done->end();)
      it = path_under(*it, scope) ? done->erase(it) : std::next(it);
  // A mounts: entry's command line is published as it opens (open_mount), not by the walk: again
  // here, before the walk runs its init: again.
  if (const auto s = mount_slots_.find(scope); s != mount_slots_.end() && s->second.wrapper)
    publish_command_line(scope, *s->second.wrapper);
  opened_serial_[scope] = input_serial_.load(); // SH20 F2 (c) as it starts again
  clear_settings_holes(scope); // ARIADNE_SHELL.md 4.8 its subtree went: planted again as it draws
  cvc::notify_clear_under(app, scope);
  quit_apps.erase(scope);
}

// ---- on-demand mounts (docs/roadmap/ARIADNE_SHELL.md 4.2, 4.11; docs/ARIADNE.md §6.8) ----------

namespace {
// A mount id as a mounts: entry may give it: one clean state-path segment, [A-Za-z0-9_], not
// starting with a digit (the loader's sanitize_mount_id would rename anything else).
bool clean_mount_id(const std::string &as) {
  if (as.empty() || std::isdigit(static_cast<unsigned char>(as.front())))
    return false;
  return std::all_of(as.begin(), as.end(), [](char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
  });
}

// ARIADNE_SHELL.md 4.5, 4.6 a mounts: entry's list at `path` (its grants, its argv): its children's
// values, in order (numbered children by their number), else its own value split at spaces (and
// at commas, with `commas`). `has` says whether the entry has the key at all.
std::vector<std::string> entry_list(cvc::app &app, const std::string &path, bool &has,
                                    bool commas) {
  std::vector<std::string> out;
  has = false;
  try {
    cvc::state *n = cvc::state::instance(app).findDescendant(path);
    if (!n)
      return out;
    has = true;
    std::vector<std::string> kids = n->childNames();
    if (!kids.empty()) {
      const auto number = [](const std::string &s) {
        return !s.empty() &&
               std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); });
      };
      if (std::all_of(kids.begin(), kids.end(), number))
        std::sort(kids.begin(), kids.end(), [](const std::string &a, const std::string &b) {
          return a.size() != b.size() ? a.size() < b.size() : a < b;
        });
      for (const std::string &k : kids)
        out.push_back(read_string(app, path + cvc::state::SEPARATOR + k));
      return out;
    }
    std::string item;
    for (const char c : read_string(app, path)) {
      if (c == ' ' || c == '\t' || c == '\n' || (commas && c == ',')) {
        if (!item.empty())
          out.push_back(std::move(item));
        item.clear();
      } else {
        item.push_back(c);
      }
    }
    if (!item.empty())
      out.push_back(std::move(item));
  } catch (const std::exception &) {
  }
  return out;
}

// `uri` as an id: its last path segment without its extension, made a clean segment.
std::string mount_id_from_uri(const std::string &uri) {
  std::string s = uri;
  if (const std::size_t q = s.find_first_of("?#"); q != std::string::npos)
    s = s.substr(0, q);
  while (!s.empty() && (s.back() == '/' || s.back() == '\\'))
    s.pop_back();
  if (const std::size_t slash = s.find_last_of("/\\"); slash != std::string::npos)
    s = s.substr(slash + 1);
  if (const std::size_t dot = s.find_last_of('.'); dot != std::string::npos && dot != 0)
    s = s.substr(0, dot);
  std::string out;
  for (const char c : s)
    out.push_back(std::isalnum(static_cast<unsigned char>(c)) || c == '_' ? c : '_');
  if (out.empty())
    out = "app";
  if (std::isdigit(static_cast<unsigned char>(out.front())))
    out.insert(out.begin(), '_');
  return out;
}

// How many mounts deep `sub` is below `prefix` (its "includes" segments).
int mount_depth(const std::string &sub, const std::string &prefix) {
  const std::string rel = cvc::state_exec::process_scope(sub, prefix);
  int n = 0;
  std::size_t at = 0;
  while (at <= rel.size()) {
    std::size_t dot = rel.find(cvc::state::SEPARATOR[0], at);
    if (dot == std::string::npos)
      dot = rel.size();
    if (rel.compare(at, dot - at, "includes") == 0)
      ++n;
    at = dot + 1;
  }
  return n;
}

// A number at `path`, or `def` when there is none (or it is not a number).
double read_number_or(cvc::app &app, const std::string &path, double def) {
  const std::string s = read_string(app, path);
  if (s.empty())
    return def;
  try {
    std::size_t used = 0;
    const double v = std::stod(s, &used);
    return used > 0 && std::isfinite(v) ? v : def;
  } catch (const std::exception &) {
    return def;
  }
}
} // namespace

Runtime::MountBudget Runtime::default_mount_budget(const std::string &principal) {
  // Settled against the shipped examples (docs/ARIADNE.md §6.8): measured mounted in the shell, the
  // busiest one's frame stays far under the local default. A document from a file or the network
  // gets a fifth of the steps and the time, and a quarter of the memory.
  MountBudget b;
  if (principal == "local") {
    b.steps = 100000;
    b.time = 0.025;
    b.memory = std::uint64_t{256} << 20;
  } else {
    b.steps = 20000;
    b.time = 0.005;
    b.memory = std::uint64_t{64} << 20;
  }
  return b;
}

// The URIs a slot lists (allow:, catalog:): its literal list, else the bound key's children's
// values (a list as state-set-tree writes one), else the key's own value.
std::vector<std::string> Runtime::Impl::mount_list(const std::vector<std::string> &literal,
                                                   const std::string &bind,
                                                   const std::string &scope) const {
  if (bind.empty())
    return literal;
  std::vector<std::string> out;
  const std::string key = resolve_at(scope, bind);
  try {
    if (cvc::state *node = cvc::state::instance(app).findDescendant(key)) {
      for (const std::string &c : node->childNames()) {
        const std::string v = read_string(app, key + cvc::state::SEPARATOR + c);
        if (!v.empty())
          out.push_back(v);
      }
      if (out.empty()) {
        const std::string v = read_string(app, key);
        if (!v.empty())
          out.push_back(v);
      }
    }
  } catch (const std::exception &) {
  }
  return out;
}

// A URI as the slot compares it: a local path made absolute against `base` and made canonical the
// way the resolver makes a document's own path (so `base` and the entry's path are in one form:
// on Windows a short name such as RUNNER~1 is spelled out, and a link is followed). A path written
// with a trailing slash keeps it, so an allow: prefix matches only under that directory. Any other
// scheme's as written.
std::string Runtime::Impl::mount_norm(const std::string &uri, const std::string &base) const {
  const Uri u = parse_uri(uri);
  if (u.scheme != "file")
    return uri;
  std::filesystem::path p(u.path);
  if (p.is_relative() && !base.empty())
    p = std::filesystem::path(base) / p;
  std::error_code ec;
  const std::filesystem::path canon = std::filesystem::weakly_canonical(p, ec);
  std::string out = (ec ? p.lexically_normal() : canon).generic_string();
  const bool dir = !u.path.empty() && (u.path.back() == '/' || u.path.back() == '\\');
  if (dir && (out.empty() || out.back() != '/'))
    out += '/';
  return out;
}

// 4.12 who a mount runs as, from where its bytes came: `local` for a cvc:// or state:// document,
// and for a local file the slot's catalog: lists or whose entry's catalog flag is set;
// `remote:<scheme>://<host>` for one fetched from the network, whatever either says;
// `file:<its directory>` for any other local file. The slot's document writes both: a mounted
// document cannot write outside its own scope (§7.4), so it cannot name itself a catalog's.
std::string Runtime::Impl::mount_principal(const Widget &w, const std::string &scope,
                                           const std::string &uri, const std::string &canonical,
                                           bool catalog) const {
  const Uri u = parse_uri(uri);
  if (u.scheme == "cvc" || u.scheme == "state")
    return "local";
  if (u.scheme == "http" || u.scheme == "https")
    return "remote:" + u.scheme + "://" + u.path.substr(0, u.path.find('/'));
  if (catalog)
    return "local";
  const MountsSpec none{}; // a slot without a spec (a local, so no static state)
  const MountsSpec &spec = w.mounts ? *w.mounts : none;
  const std::string mine = mount_norm(uri, spec.base);
  for (const std::string &c : mount_list(spec.catalog, spec.catalog_bind, scope)) {
    const std::string entry = mount_norm(c, spec.base);
    if (entry == mine || (!entry.empty() && entry.back() == '/' && mine.rfind(entry, 0) == 0))
      return "local";
  }
  const std::string path = canonical.empty() ? mine : canonical;
  // A name with no directory (a loader that gave no canonical path, and no base) is in the current
  // one: a principal names a directory, and SH11's store refuses an empty one (4.12).
  const std::string dir = std::filesystem::path(path).parent_path().generic_string();
  return "file:" + (dir.empty() ? std::string(".") : dir);
}

// 4.11 a mount's budget: its principal's default, each part the entry's budget.<part> when set.
Runtime::MountBudget Runtime::Impl::mount_budget(const MountSlot &slot) const {
  Runtime::MountBudget b = Runtime::default_mount_budget(slot.principal);
  const std::string at = slot.slot_key + cvc::state::SEPARATOR + slot.as + cvc::state::SEPARATOR +
                         "budget" + cvc::state::SEPARATOR;
  const double steps = read_number_or(app, at + "steps", -1.0);
  if (steps >= 0.0)
    b.steps = static_cast<std::uint64_t>(steps);
  const double time = read_number_or(app, at + "time", -1.0);
  if (time >= 0.0)
    b.time = time;
  const double memory = read_number_or(app, at + "memory", -1.0);
  if (memory >= 0.0)
    b.memory = static_cast<std::uint64_t>(memory);
  return b;
}

void Runtime::Impl::apply_mount_budget(MountSlot &slot) {
  if (!slot.account)
    return;
  slot.budget = mount_budget(slot);
  slot.account->max_steps.store(slot.budget.steps, std::memory_order_relaxed);
  slot.account->max_seconds.store(slot.budget.time, std::memory_order_relaxed);
  slot.account->max_memory.store(slot.budget.memory, std::memory_order_relaxed);
}

// §7.5 the caps an action in `scope` runs under. Outside every mounts: entry, the application's:
// the settings ariadne.limits.action_max_steps, _time and _memory at the root (the host's, or the
// outermost document's state:). In one, its outer document's, those of the scope its slot is in,
// unless the entry's leaves limits.<cap> give others; and where its leaf limits.own_max.<cap> lets
// it, the entry's own ariadne.limits.<cap> in its scope, held to that most. The entry's leaves are
// under the slot's key, in the outer document's scope, where the entry cannot write. Whatever they
// say, a cap is never more than the outer document's, so no document passes a mount of its own,
// or itself mounted again, more than it has. Read on every submission, as the settings are.
ActionCaps Runtime::Impl::action_caps(const std::string &scope) const {
  cvc::state &root = cvc::state::instance(app);
  const std::string *sub = nullptr;
  const MountSlot *in = nullptr;
  for (const auto &[s, slot] : mount_slots_) // the deepest entry the scope is under
    if (path_under(scope, s) && (!sub || s.size() > sub->size())) {
      sub = &s;
      in = &slot;
    }
  if (!in)
    return {action_max_steps(root), action_max_time(root), action_max_memory(root)};
  const ActionCaps outer = action_caps(in->parent_scope);
  const std::string sep = cvc::state::SEPARATOR;
  const std::string leaves = in->slot_key + sep + in->as + sep + "limits" + sep;
  const std::string most = leaves + "own_max" + sep;
  const std::string own = *sub + sep + "ariadne" + sep + "limits" + sep;
  const auto pick = [&](const char *name, auto outer_cap, auto read) {
    auto cap = read(root, leaves + name).value_or(outer_cap);
    if (const auto allowed = read(root, most + name))
      if (const auto asked = read(root, own + name))
        cap = tighter_cap(*asked, *allowed);
    return tighter_cap(cap, outer_cap);
  };
  return {pick("action_max_steps", outer.steps, count_cap),
          pick("action_max_time", outer.time, seconds_cap),
          pick("action_max_memory", outer.memory, count_cap)};
}

std::shared_ptr<cvc::state_exec::frame_account>
Runtime::Impl::account_for(const std::string &scope) const {
  // The deepest mounts: entry the scope is under: a mount's own nested mounts run on its budget.
  const std::string *best = nullptr;
  std::shared_ptr<cvc::state_exec::frame_account> account;
  for (const auto &[sub, slot] : mount_slots_)
    if (slot.account && path_under(scope, sub) && (!best || sub.size() > best->size())) {
      best = &sub;
      account = slot.account;
    }
  return account;
}

Runtime::Impl::MountSlot *Runtime::Impl::slot_around(const std::string &scope) {
  MountSlot *best = nullptr;
  std::size_t deepest = 0;
  for (auto &[sub, slot] : mount_slots_)
    if (slot.wrapper && sub.size() > deepest && path_under(scope, sub)) {
      deepest = sub.size();
      best = &slot;
    }
  return best;
}

// ARIADNE_SHELL_SH17.md 4.2 the windows that window `id` of the scope being walked (`backend_id`)
// opens behind: those of the applications asked for after its own that are drawn already, because
// its process was slower to start than theirs. Only as it opens with its application: at the walk
// that first draws the application, and its scene's window when its scene is first drawn, which is
// some frames later. A window it opens after that is in front, as any new one is, and so is one
// that `keeps_front` (a modal one, or one raised by name).
std::vector<std::string> Runtime::Impl::opens_behind(const std::string &id,
                                                     const std::string &backend_id,
                                                     bool keeps_front) {
  std::vector<std::string> out;
  MountSlot *const slot = scope_stack.empty() ? nullptr : slot_around(current_prefix());
  if (!slot)
    return out;
  const bool opens =
      slot->placed.insert(backend_id).second && (!slot->drawn || id == kSceneWindowId);
  if (opens && !keeps_front)
    for (const auto *windows : {&last_frame_windows_, &frame_windows_})
      for (const auto &[other, w] : *windows)
        if (w.asked > slot->asked)
          out.push_back(other);
  return out;
}

// The entry's status for the slot's document to show: <slot_key>.<as>.status (open, refused) and
// .error (why it was refused), .principal and .name.
void Runtime::Impl::publish_mount_status(const MountSlot &slot) {
  const std::string at = slot.slot_key + cvc::state::SEPARATOR + slot.as + cvc::state::SEPARATOR;
  try {
    // ARIADNE_SHELL.md 4.12 (SH13) a link still being fetched, and 4.5 asking: held back until
    // the user answers what it requires.
    // 4.12 (SH14) and held back by the sheet, until the user answers it.
    // ARIADNE_SHELL_SH17.md 4.2 (SH17a) and in a process of its own: starting until it answers,
    // stopped (with the reason, in error) once it stopped on its own.
    const bool starting =
        slot.process &&
        (slot.holding || (!slot.wrapper && slot.process->state() == SandboxState::starting) ||
         (slot.link && slot.link->init_id != 0)); // SH17c its init: runs in its process (4.3)
    write<std::string>(app, at + "status",
                       !slot.stopped.empty()                              ? "stopped"
                       : starting                                         ? "starting"
                       : slot.wrapper                                     ? "open"
                       : slot.pending                                     ? "fetching"
                       : !slot.waiting.empty() || !slot.sheet.uri.empty() ? "asking"
                                                                          : "refused");
    write<std::string>(app, at + "badge", slot.wrapper ? slot.badge : std::string());
    // 4.12 (SH13) where a link's document came from, for the shell's badge: source.kind is ""
    // for a document no link named.
    const std::string src = at + "source" + cvc::state::SEPARATOR;
    write<std::string>(app, src + "kind", slot.source.kind);
    write<std::string>(app, src + "url", slot.source.url);
    write<long long>(app, src + "pinned", slot.source.pinned ? 1 : 0);
    write<std::string>(app, src + "sha256", slot.source.sha256);
    write<std::string>(app, src + "signature", slot.source.signature);
    write<std::string>(app, src + "signer", slot.source.signer);
    write<std::string>(app, src + "publisher", slot.source.publisher);
    write<long long>(app, src + "from_cache", slot.source.from_cache ? 1 : 0);
    write<std::string>(app, at + "error", slot.stopped.empty() ? slot.refused : slot.stopped);
    write<std::string>(app, at + "principal", slot.principal);
    write<std::string>(app, at + "name", slot.name);
    // ARIADNE_SHELL.md 4.5 the grant tokens it holds (less what the user withdrew), what it asks
    // the user for, and 4.12 the origins it reaches beyond its principal's, each a comma-separated
    // list ("" when refused).
    std::string holds, origins, asking;
    if (slot.wrapper)
      if (const MountGrants *g = grants_of(resolve_bind(slot.parent_scope, "includes." + slot.as)))
        for (const std::string &t : g->held)
          holds += (holds.empty() ? "" : ",") + t;
    for (const std::string &o : slot.wrapper ? slot.net_origins : std::vector<std::string>{})
      origins += (origins.empty() ? "" : ",") + o;
    for (const std::string &t : slot.asking)
      asking += (asking.empty() ? "" : ",") + t;
    if (!slot.sheet.uri.empty()) { // what the sheet asks for: its tokens and verbs
      asking.clear();
      for (const std::string &t : slot.sheet.tokens)
        asking += (asking.empty() ? "" : ",") + t;
      for (const std::string &v : slot.sheet.verbs)
        asking += (asking.empty() ? "" : ",") + (kVerbAsk + v);
    }
    write<std::string>(app, at + "holds", holds);
    write<std::string>(app, at + "asking", asking);
    write<std::string>(app, at + "net_origins", origins);
  } catch (const std::exception &) {
  }
}

namespace {
// 4.12 the origins a mount holds beyond its principal's default: what it asked for and was granted
// (in the form SH11's net host reads), less a remote principal's own origin, which it reaches
// anyway.
std::vector<std::string> held_origins(const Widget &wrapper, const std::string &principal) {
  std::vector<std::string> out =
      wrapper.grants ? wrapper.grants->net_origins : std::vector<std::string>{};
  const std::string remote = "remote:";
  if (principal.rfind(remote, 0) == 0)
    std::erase(out, policy_origin(principal.substr(remote.size())));
  return out;
}
} // namespace

MountRequest Runtime::Impl::mount_request(const MountSlot &slot, const MountsSpec &spec) const {
  MountRequest rq;
  rq.uri = slot.uri;
  rq.as = slot.as;
  rq.args = slot.args;
  rq.base_dir = spec.base;
  // 4.5 what the entry is granted: its slot's grants: (the defaults without one), picked by its
  // own grants, with the user's answers to what the slot asks them, which the loader bounds by
  // what the document holding the slot holds.
  const Answers ans = answers(resolve_bind(slot.parent_scope, "includes." + slot.as));
  GrantSet granted = answer_asks(slot_grant_set(slot, spec), ans.allowed, ans.denied);
  rq.grants = std::make_shared<const GrantSet>(std::move(granted));
  if (const std::string up = app_of(slot.parent_scope); !up.empty())
    if (const MountGrants *g = grants_of(up))
      rq.held_by = std::make_shared<const MountGrants>(*g);
  // 4.6 and its command line.
  rq.has_argv = slot.has_argv;
  rq.argv = slot.argv;
  return rq;
}

namespace {
// 4.14 the keys a settings page binds or edits, resolved in its application's scope: each
// widget's bind: and a settings: widget's roots, through its children. A bind with a repeat:
// placeholder, or one that leaves the scope, is not the application's own setting.
void page_keys(const Widget &w, const std::string &scope, std::vector<std::string> &out) {
  const auto add = [&](const std::string &bind) {
    if (bind.empty() || bind.find('{') != std::string::npos)
      return;
    const std::string key = resolve_bind(scope, bind);
    if (key.size() > scope.size() && key.compare(0, scope.size(), scope) == 0 &&
        key[scope.size()] == cvc::state::SEPARATOR[0] &&
        std::find(out.begin(), out.end(), key) == out.end())
      out.push_back(key);
  };
  add(w.bind);
  for (const std::string &root : w.settings_roots)
    add(root);
  for (const Widget &c : w.children)
    page_keys(c, scope, out);
}
} // namespace

Runtime::KeptApp Runtime::Impl::kept_app(const std::string &sub, const MountSlot &slot,
                                         bool pages) const {
  Runtime::KeptApp k;
  k.principal = slot.keep_principal;
  k.uri = slot.keep_uri;
  k.scope = sub;
  k.entry = slot.slot_key + cvc::state::SEPARATOR + slot.as;
  k.answers = resolve_bind(prefix, grants_key(sub));
  if (pages && slot.wrapper && slot.wrapper->contributes)
    for (const SettingsPage &p : slot.wrapper->contributes->pages)
      page_keys(p.body, sub, k.pages);
  if (pages && slot.wrapper && slot.wrapper->saved) // #2030 its own saved: keys, under its scope
    for (const std::string &key : *slot.wrapper->saved)
      k.saved.push_back(sub + cvc::state::SEPARATOR + key);
  return k;
}

void Runtime::Impl::refuse_mount(MountSlot &slot, const std::string &why) {
  slot.wrapper.reset();
  slot.account.reset();
  slot.refused = why;
  publish_mount_status(slot);
  // 4.2 a refusal is posted to the feed, by the document that holds the slot.
  cvc::notification n;
  n.text = "Not opened: " + slot.uri + ": " + why;
  n.level = 1;
  n.path = slot.parent_scope;
  n.source = notify_source(slot.parent_scope);
  cvc::notify(app, std::move(n));
}

void Runtime::Impl::open_mount(MountSlot &slot, const Widget &w) {
  slot.name = slot.as;
  // allow: (4.2) — by default any file or link; a list narrows it to its prefixes.
  const MountsSpec none{}; // a slot without a spec (a local, so no static state)
  const MountsSpec &spec = w.mounts ? *w.mounts : none;
  const std::vector<std::string> allow = mount_list(spec.allow, spec.allow_bind, slot.parent_scope);
  if (!allow.empty()) {
    const std::string mine = mount_norm(slot.uri, spec.base);
    const bool ok = std::any_of(allow.begin(), allow.end(), [&](const std::string &a) {
      const std::string pre = mount_norm(a, spec.base);
      return !pre.empty() && mine.rfind(pre, 0) == 0;
    });
    if (!ok)
      return refuse_mount(slot, "it is not in this document's allow: list");
  }
  int open = 0;
  for (const auto &[sub, s] : mount_slots_)
    open += s.wrapper ? 1 : 0;
  if (open >= kMaxOpenMounts)
    return refuse_mount(slot, "too many mounts are open (" + std::to_string(kMaxOpenMounts) + ")");
  if (mount_depth(resolve_bind(slot.parent_scope, "includes." + slot.as), prefix) > kMaxMountDepth)
    return refuse_mount(slot, "it is mounted too deep (" + std::to_string(kMaxMountDepth) + ")");
  if (!mount_loader_)
    return refuse_mount(slot, "this host does not mount documents (it has no loader)");
  // 4.12 (SH12) who it will run as, before the loader reads a byte of it. A mount inside a
  // sandboxed document may open only what that document may read, and runs as its own principal,
  // or as that document's when its own is local: what a document loads cannot raise it.
  ScopePrincipal pre;
  {
    const ScopePrincipal up = scope_principal(app, slot.parent_scope);
    if (const std::string why = sandbox_uri_refusal(up, slot.uri, spec.base); !why.empty())
      return refuse_mount(slot, why);
    pre.principal = mount_principal(w, slot.parent_scope, slot.uri, std::string(), slot.catalog);
    if (pre.local())
      pre = up;
    // 4.12 (SH14) a document from a file or the network, in a slot with opening:: refused before a
    // byte of it is read when the shell opens only its catalog's; answers kept for another
    // document at this id are not this one's.
    slot.opening = uses_opening(spec, pre.principal);
    if (slot.opening) {
      slot.principal = pre.principal; // what the sheet names; settled once it is read
      const Opening op = opening_of(spec, slot.parent_scope);
      if (op.open == "catalog")
        return refuse_mount(slot, "it is not one of this shell's catalog applications, and the "
                                  "shell opens only those (its Open setting)");
      const std::string sub = resolve_bind(slot.parent_scope, "includes." + slot.as);
      if (const std::string was = consent_of(sub); !was.empty() && was != slot.uri) {
        const std::string at = resolve_bind(prefix, grants_key(sub)) + cvc::state::SEPARATOR;
        for (const char *leaf : {"allowed", "denied", "consent"})
          write<std::string>(app, at + leaf, std::string());
      }
    }
  }
  // 4.13 (SH16) what the application kept from an earlier run goes back first: its answers before
  // they are read (mount_request), its budget and its pages' values before its state: and init:.
  // After SH14's clear above, so this document's own saved answers are what mount_request reads.
  slot.keep_principal = pre.principal;
  slot.keep_uri = mount_norm(slot.uri, spec.base);
  if (app_opening_) {
    const std::string at = resolve_bind(slot.parent_scope, "includes." + slot.as);
    try {
      app_opening_(kept_app(at, slot, false));
    } catch (const std::exception &e) {
      warn_once(std::string("ari: what '") + slot.as + "' kept could not be put back: " + e.what());
    }
  }
  MountRequest rq = mount_request(slot, spec);
  rq.principal = pre.principal;
  rq.files_root = pre.files_root;
  MountResult r;
  try {
    r = mount_loader_(rq);
  } catch (const std::exception &e) {
    r.ok = false;
    r.error = e.what();
  }
  if (r.pending) { // 4.12 (SH13) a link still being fetched: shown as fetching, asked again
    if (!slot.pending) {
      slot.pending = true;
      slot.refused.clear();
      slot.source = r.source;
      publish_mount_status(slot);
    }
    return;
  }
  slot.pending = false;
  slot.source = r.source;
  const std::string sub = resolve_bind(slot.parent_scope, "includes." + slot.as);
  for (const std::string &warning : r.warnings) { // its own parse's, named as the mount's
    cvc::notification n;
    n.text = warning;
    n.level = 1;
    n.path = sub;
    n.source = slot.as;
    cvc::notify(app, std::move(n));
  }
  slot.warnings = r.warnings;
  slot.canonical = r.canonical;
  slot.sources = std::move(r.sources);
  slot.stamps = std::move(r.source_stamps);
  if (!r.ok)
    return refuse_mount(slot, r.error.empty() ? "it could not be loaded" : r.error);
  // 4.12 (SH14) opened by its slot's opening:: refused when unsigned and the shell refuses those,
  // or held back by the sheet, before any of its programs runs, its init: included.
  slot.sheet = MountSlot::Sheet{};
  if (slot.opening && open_by_opening(slot, spec, r, sub))
    return;
  // 4.5 what its slot puts to the user: what the user allowed it opens with; what it asks for and
  // has no answer is put to the user (emit_ask_window), and a required one holds it back until
  // then, unrefused (status asking).
  slot.asked_tokens = slot_grant_set(slot, spec).ask;
  slot.opened_allowed.clear();
  for (const std::string &t : answers(sub).allowed)
    if (slot.asked_tokens.count(t))
      slot.opened_allowed.insert(t);
  slot.asking = r.wrapper.grants ? r.wrapper.grants->asking : std::vector<std::string>{};
  slot.waiting = r.wrapper.grants ? r.wrapper.grants->waiting : std::vector<std::string>{};
  if (!slot.waiting.empty()) {
    if (!r.wrapper.app_name.empty())
      slot.name = r.wrapper.app_name;
    slot.wrapper.reset();
    slot.account.reset();
    slot.refused.clear();
    publish_mount_status(slot);
    return;
  }
  slot.principal = mount_principal(w, slot.parent_scope, slot.uri, slot.canonical, slot.catalog);
  // 4.12 the origins it holds beyond its principal's default (its net.origin asks, as granted),
  // recorded with its principal below, where SH11's net host reads them.
  slot.net_origins = held_origins(r.wrapper, slot.principal);
  // 4.12 SH11: what its programs and widgets reach (the network, its credentials, end-to-end keys
  // and sign-ins) is its principal's, recorded under its scope before any of them is built. The
  // entry may give a local application a network of its own (shell.apps.<as>.net_policy,
  // .credential_store, .e2ee_store, as a launcher's flags take them); a host check refuses one
  // that does not open, and a sandboxed principal one at all.
  {
    ScopePrincipal who;
    who.principal = slot.principal;
    who.net_origins = slot.net_origins;
    const std::string entry =
        slot.slot_key + cvc::state::SEPARATOR + slot.as + cvc::state::SEPARATOR;
    who.net_policy = read_string(app, entry + "net_policy");
    who.credential_store = read_string(app, entry + "credential_store");
    who.e2ee_store = read_string(app, entry + "e2ee_store");
    // SH12: the host verbs the shell grants it by name (the entry's verbs:, a list, or one string
    // of names joined by commas), and where its local files are (SH13's fetched set).
    for (const std::string &v : mount_list({}, entry + "verbs", std::string())) {
      std::istringstream names(v);
      for (std::string name; std::getline(names, name, ',');) {
        name.erase(0, name.find_first_not_of(" \t"));
        name.erase(name.find_last_not_of(" \t") + 1);
        if (!name.empty())
          who.host_verbs.push_back(name);
      }
    }
    // 4.12 (SH14) ... and those the user allowed on the sheet.
    if (slot.opening)
      for (const std::string &a : answers(sub).allowed)
        if (a.rfind(kVerbAsk, 0) == 0)
          who.host_verbs.push_back(a.substr(std::strlen(kVerbAsk)));
    // A mount inside a sandboxed document gets no verb that document does not hold: the entry is
    // that document's to write.
    if (const ScopePrincipal up = scope_principal(app, slot.parent_scope); !up.local())
      std::erase_if(who.host_verbs,
                    [&up](const std::string &v) { return !sandbox_verb_allowed(up, v); });
    who.files_root = r.files_root.empty() ? rq.files_root : r.files_root;
    if (const std::string why = sandbox_mount_refusal(r.wrapper, who, slot.parent_scope);
        !why.empty())
      return refuse_mount(slot, why);
    if (const std::string why = set_scope_principal(app, sub, who); !why.empty())
      return refuse_mount(slot, why);
    slot.principal = scope_principal(app, sub).principal; // as the store keys it
  }
  // transfix/libcvc#1683 the host joins its relay: block for it, or shares a connection, as its
  // principal allows (recorded above), before its init: runs, as a document's is joined before
  // its own. A block it cannot join (a wrong key, a sandboxed one's env: token) refuses it.
  if (mount_hook_) {
    try {
      mount_hook_({true, sub, r.wrapper.app_name.empty() ? slot.name : r.wrapper.app_name,
                   slot.canonical, r.wrapper.relay});
    } catch (const std::exception &e) {
      clear_scope_principal(app, sub);
      return refuse_mount(slot, e.what());
    }
  }
  slot.wrapper = std::make_unique<Widget>(std::move(r.wrapper));
  if (cov_) [[unlikely]]
    cov_->realized(w.origin); // ACV-5 a mounts: slot, realized as a document opens in it
  if (!slot.wrapper->app_name.empty())
    slot.name = slot.wrapper->app_name;
  slot.refused.clear();
  set_badge(sub, slot);
  if (slot.opened == 0) // ARIADNE_SHELL.md 4.14 its place in the order (kept when parsed again)
    slot.opened = ++mounts_opened_;
  slot.tests = std::move(r.tests);
  slot.test_inputs = std::move(r.test_inputs);
  slot.account = std::make_shared<cvc::state_exec::frame_account>();
  apply_mount_budget(slot);
  publish_mount_status(slot);
  // As an application runs whether its windows show or not, its state: is written (§5.3), its
  // init: runs and its on_tick: starts as it opens, not as it is first drawn, as a load: module's
  // would. A reopened one resumes: its state: and init: ran already.
  mount_names[sub] = slot.name;
  const std::string fns = slot.wrapper->functions ? slot.wrapper->functions->prelude : "";
  if (!fns.empty())
    mount_functions[sub] = fns;
  const Widget &wrapper = *slot.wrapper;
  publish_command_line(sub, wrapper); // 4.6 its argv and args, before its init: reads them
  opened_serial_[sub] = input_serial_.load();  // SH20 F2 (c) as it opens
  sync_settings_holes(slot.parent_scope, sub); // 4.8 ... and the settings shared with it
  note_mount_base(sub, wrapper.base_dir);      // §12 where its programs' relative URIs resolve
  // 4.3 its datasets before its init:, once: held in data_bound_, so the walk that draws it does
  // not bind them again and undo what that init: did to one.
  if (wrapper.mount_scene && !wrapper.mount_scene->data.empty()) {
    data_bound_.insert(sub);
    bind_mount_data(sub, *wrapper.mount_scene);
  }
  // 4.13 (SH16) what it kept goes over its seeds, before its init: reads it: its pages' values,
  // and its own saved: keys' leaves (#2030), which go back only here, where its keys are known.
  if ((!wrapper.state_seeds.empty() || !wrapper.init_script.empty() || wrapper.saved) &&
      ran_inits.insert(sub).second) {
    // Just before init:, which may override them.
    seed_state(app, sub, wrapper.state_seeds, /*nested=*/true);
    if (app_opening_) {
      Runtime::KeptApp k = kept_app(sub, slot, true);
      k.seeded = true;
      try {
        app_opening_(k);
      } catch (const std::exception &e) {
        warn_once(std::string("ari: what '") + slot.as +
                  "' kept could not be put back: " + e.what());
      }
    }
    if (!wrapper.init_script.empty())
      run_mount_init(sub, fns, wrapper.init_script);
  }
  if (!slot.wrapper->tick_script.empty())
    ensure_mount_tick(sub, *slot.wrapper);
}

// 4.2 Closing: the mount is quit, every process under it killed, and the slot freed with its
// widgets; its state stays under includes.<as>, so the same entry resumes it. `forget_init` runs
// its init: again when it opens next (another document at the same id).
void Runtime::Impl::close_mount(const std::string &sub, bool forget_init) {
  const auto it = mount_slots_.find(sub);
  if (it == mount_slots_.end())
    return;
  if (mount_hook_ && it->second.wrapper) { // #1683 its relay goes with it (or its share of one)
    try {
      mount_hook_({false, sub, it->second.name, it->second.canonical, it->second.wrapper->relay});
    } catch (const std::exception &e) {
      warn_once(std::string("ari: closing '") + it->second.as + "': " + e.what());
    }
  }
  quit_app(sub); // its tick, its actions and every process under it, their children too
  // 4.12: its programs and their children are gone (cleared only now, so none is built in between
  // as the scope's parent); the next open records it again.
  clear_scope_principal(app, sub);
  // SH17d-7c its scope is no process's: a stream opened there keeps its descriptor again.
  cvc::ariadne::stream::stream_registry::for_app(app).set_process_scope(sub, false);
  for (auto e = mount_bases_.begin(); e != mount_bases_.end();) { // §12 and its directory
    if (!path_under(e->first, sub)) {
      ++e;
      continue;
    }
    DataStore::of(app)->set_base(e->first, std::string());
    e = mount_bases_.erase(e);
  }
  clear_settings_holes(sub); // 4.8 what it reached of the shared settings
  for (auto e = badges_.begin(); e != badges_.end();) // 4.12 (SH14) its badge
    e = path_under(e->first, sub) ? badges_.erase(e) : std::next(e);
  for (auto e = withdrawn_.begin(); e != withdrawn_.end();)
    e = path_under(e->first, sub) ? withdrawn_.erase(e) : std::next(e);
  for (auto q = quit_apps.begin(); q != quit_apps.end();)
    q = path_under(*q, sub) ? quit_apps.erase(q) : std::next(q);
  // 4.6 the keyboard focus passes on (SH20 F4c), and the keys held down and the pointer's button
  // go with it.
  forget_focus_of(sub);
  if (!focused_app_.empty() && path_under(focused_app_, sub))
    pass_focus_on(sub, true);
  if (!pointer_app_.empty() && path_under(pointer_app_, sub))
    pointer_app_.clear();
  std::erase_if(keys_down_, [&](const auto &kv) { return path_under(kv.second, sub); });
  for (std::map<std::string, std::string> *m : {&mount_names, &mount_functions})
    for (auto e = m->begin(); e != m->end();)
      e = path_under(e->first, sub) ? m->erase(e) : std::next(e);
  if (forget_init)
    for (auto e = ran_inits.begin(); e != ran_inits.end();)
      e = path_under(*e, sub) ? ran_inits.erase(e) : std::next(e);
  mount_instances_.clear(); // made from templates that may be the mount's
  // Its nested slots' mounts go with it (their slot was in its tree).
  for (auto s = mount_slots_.begin(); s != mount_slots_.end();) {
    if (s->first != sub && path_under(s->first, sub)) {
      const std::string nested = s->first;
      ++s;
      close_mount(nested, forget_init);
      s = mount_slots_.upper_bound(nested);
    } else {
      ++s;
    }
  }
  const auto again = mount_slots_.find(sub);
  if (again != mount_slots_.end()) {
    try {
      if (cvc::state *entry = cvc::state::instance(app).findDescendant(
              again->second.slot_key + cvc::state::SEPARATOR + again->second.as))
        if (cvc::state *st = entry->findDescendant("status"))
          st->value(std::string("closed"));
    } catch (const std::exception &) {
    }
    mount_slots_.erase(again);
  }
}

// ── sandbox processes (docs/roadmap/ARIADNE_SHELL_SH17.md 4.1, 4.2, 4.8; SH17a) ──────────────────
// A top-level application from a file or the network, in a slot whose processes: setting says so,
// runs with a process of its own: it opens only once that process has started and answered, and
// it runs only while the process does. SH17a builds the process and its life; SH17c runs the
// application's programs there (below).

// SH17e-6 (SH17-Q10) own is on by default exactly where the platform confines the processes this
// shell starts: `confined`, the literal's default and a leaf's third value, means that, so a
// platform whose confinement lands (SH17e) turns it on with no setting changed.
Runtime::Impl::Processes Runtime::Impl::processes_of(const ProcessesSpec &spec,
                                                     const std::string &scope) const {
  ProcessesSpec::Own own = spec.own;
  Processes p{false, spec.refuse_unconfined, std::clamp(spec.max, 0, kSandboxSlotsMax)};
  if (!spec.bind.empty()) {
    // As the slot's other keys are read (SH12's rule: a sandboxed document's '/...' stays in its
    // own scope), though only a top-level slot's setting is ever used (wants_own_process).
    const std::string at = resolve_at(scope, spec.bind) + cvc::state::SEPARATOR;
    if (read_string(app, at + "own") == "confined")
      own = ProcessesSpec::Own::confined;
    else if (const int on = read_bool_or(app, at + "own", -1); on >= 0)
      own = on ? ProcessesSpec::Own::on : ProcessesSpec::Own::off;
    p.refuse_unconfined =
        read_bool_or(app, at + "refuse_unconfined", p.refuse_unconfined ? 1 : 0) != 0;
    if (const double max = read_number_or(app, at + "max", -1.0); max >= 0.0)
      p.max = static_cast<int>(std::min(max, static_cast<double>(kSandboxSlotsMax)));
  }
  p.own = own == ProcessesSpec::Own::on ||
          (own == ProcessesSpec::Own::confined && unconfined_why().empty());
  return p;
}

// SH17e-6 SandboxOptions::platform_confines stands for another platform in a build with the tests
// only (CMake defines CVC_SANDBOX_TEST_HOOKS on this file there; coordinator 2026-12-19): any other
// build takes the platform's own answer, so no caller can say a platform confines when it does not.
static bool platform_confines(const SandboxOptions &o) {
#if defined(CVC_SANDBOX_TEST_HOOKS)
  return o.platform_confines;
#else
  (void)o;
  return sandbox_processes_confined();
#endif
}

std::string Runtime::Impl::unconfined_why() const {
  if (!sandbox_options_.available)
    return "this shell starts no process of its own for it";
  if (!platform_confines(sandbox_options_))
    return "this platform does not confine the processes the shell starts";
  return std::string();
}

bool Runtime::Impl::wants_own_process(const MountSlot &slot, const Widget &w) const {
  if (!w.mounts || !w.mounts->processes ||
      !processes_of(*w.mounts->processes, slot.parent_scope).own)
    return false;
  // SH17-Q2 one per top-level application: what a sandboxed document mounts runs where it does.
  if (!scope_principal(app, slot.parent_scope).local())
    return false;
  return sandboxed_principal(
      mount_principal(w, slot.parent_scope, slot.uri, std::string(), slot.catalog));
}

// SH17d-4b (4.6) an application's icons shown at `scope` (its meta.icons, as the Launcher and the
// Apps menu show them) are decoded in the decode-only process when the document there, one of this
// shell's own, runs sandboxed documents in their own processes (a mounts: slot of its scope with
// processes: own) and this shell starts processes; else here, as the document's own pictures are.
bool Runtime::Impl::icons_apart(const std::string &scope) {
  if (!sandbox_options_.available || !scope_principal(app, scope).local())
    return false;
  const bool own = std::any_of(mounts_widgets_.begin(), mounts_widgets_.end(), [&](const auto &m) {
    const auto &[w, at] = m;
    return w->mounts && w->mounts->processes && path_under(scope, at) &&
           processes_of(*w->mounts->processes, at).own;
  });
  if (own && !decode_only_) {
    decode_only_ = std::make_shared<SandboxDecodeOnly>(sandbox_options_);
    image_cache().set_apart_route(SandboxDecodeOnly::picture_route_of(decode_only_));
  }
  return own;
}

// SH17d-7b (SH17-Q17) the launcher this shell's sandbox processes start from, made at the first,
// an application's open or a move's (SH17f): a shell that plays media starts ari-sandbox-media
// where it is installed beside ari-sandbox, so its applications' players decode in their processes;
// else ari-sandbox, whose players fail, saying it plays no media. One of another build than this
// libcvc (a stale build, a libcvc published again without it) falls back on ari-sandbox, so its
// applications start with players that fail as they would without it (falls_back).
SandboxLauncher &Runtime::Impl::sandbox_launcher() {
  if (!sandboxes_) {
    SandboxOptions o = sandbox_options_;
    if (o.binary.empty() && media::have_player_factory(app)) {
      o.binary = sandbox_binary("ari-sandbox-media");
      if (!o.binary.empty()) {
        o.fallback = sandbox_binary();
        o.fallback_args = o.extra_args;
      }
    }
    sandboxes_ = std::make_unique<SandboxLauncher>(o);
  }
  return *sandboxes_;
}

// SH17d its process's Hello named another build (kSandboxAnotherBuild), and its launcher has a
// fallback: the first such refusal switches the launcher to it for good, each start refused so
// is tried once more (a start from the fallback is never tried again), and the log says why.
bool Runtime::Impl::falls_back(const SandboxProcess &p) {
  if (!sandboxes_ || !sandboxes_->fall_back(p))
    return false;
  warn_once("ari: " + p.binary().filename().string() + " is from another build (" +
            p.hello().build_id + "; this shell's libcvc is " + sandbox_build_id() +
            "): its sandbox processes start from " +
            sandboxes_->options().fallback.filename().string() + " instead");
  return true;
}

// SH17d what an application in a process of its own binds is decoded in that process: the store
// sends its scope's requests there, the image cache its widgets' pictures, its scene's nodes the
// files they name (SH17d-6), and its players their media (SH17d-7b). Its slot's routes are made and
// registered for its scope the first time, at its process's start or its move out (SH17f), and
// follow the slot's process from then on. A request takes its process when it is bound, so what
// an application bound before it moved stays decoded here.
void Runtime::Impl::route_decodes(MountSlot &slot) {
  if (!slot.decodes) {
    slot.decodes = std::make_shared<SandboxDecodeRoute>();
    slot.players = std::make_shared<SandboxPlayerRoute>(slot.decodes);
    const std::string scope = resolve_bind(slot.parent_scope, "includes." + slot.as);
    DataStore::of(app)->set_decode_route(scope, SandboxDecodeRoute::route_of(slot.decodes));
    image_cache().set_decode_route(scope, SandboxDecodeRoute::picture_route_of(slot.decodes));
    set_scene_source_route(app, scope, SandboxDecodeRoute::scene_route_of(slot.decodes));
    media::set_player_route(app, scope, SandboxPlayerRoute::route_of(slot.players));
  }
  slot.decodes->set_process(slot.process);
  slot.players->set_process(slot.process);
}

std::string Runtime::Impl::start_sandbox(MountSlot &slot) {
  SandboxLauncher &launcher = sandbox_launcher();
  launcher.set_max_processes(slot.processes ? processes_of(*slot.processes, slot.parent_scope).max
                                            : kSandboxMaxDefault);
  std::string why;
  slot.process = launcher.start(slot.as, &why);
  slot.responding = true;
  route_decodes(slot);
  // SH17d-7c its scope's state is its process's replica: a stream the shell opens for it, at its
  // calls, keeps no descriptor there.
  if (slot.process)
    cvc::ariadne::stream::stream_registry::for_app(app).set_process_scope(
        resolve_bind(slot.parent_scope, "includes." + slot.as), true);
  return slot.process ? std::string() : why;
}

// 4.7 each process it runs in, once that answers (its first, one opened again, the one it moved
// to): where the OS does not confine it (SH17e: a platform not done yet, or the shell's check at
// its Hello did not pass), its badge says "not isolated".
void Runtime::Impl::note_confinement(const std::string &sub, MountSlot &slot) {
  slot.not_isolated = !slot.process || !slot.process->confined();
  if (slot.wrapper)
    set_badge(sub, slot);
}

// SH17e-6 a refusal of a document that would run not isolated: why, then the setting that refused
// it, as the refusal of an unsigned document names its setting.
static std::string refuse_unconfined_text(const std::string &why) {
  return why + ", and the shell refuses documents that would run not isolated (its Refuse "
               "documents that would run not isolated setting)";
}

// 4.1 the first open: its process starts (refused past the limit, naming it), and the application
// waits for it as starting. A process that fails to start, or stops before its Hello, stops the
// application with the reason: it never opens in this process instead (SH17-Q9).
void Runtime::Impl::open_or_start(MountSlot &slot, const Widget &w) {
  if (!slot.stopped.empty())
    return; // stopped before it opened: until its entry is opened again
  const std::string sub = resolve_bind(slot.parent_scope, "includes." + slot.as);
  const bool starts = !slot.process && !slot.wrapper && wants_own_process(slot, w);
  if (starts) {
    // SH17e-6 (SH17-Q9) a slot that refuses documents that would run not isolated refuses it now
    // when it would, and checks its process's confinement at its Hello (below).
    slot.refuse_unconfined =
        processes_of(*w.mounts->processes, slot.parent_scope).refuse_unconfined;
    if (slot.refuse_unconfined)
      if (const std::string why = unconfined_why(); !why.empty())
        return refuse_mount(slot, refuse_unconfined_text(why));
  }
  if (starts && !sandbox_options_.available) {
    // SH17-Q9: a shell that starts no sandbox process (a build without protobuf) runs it here,
    // under SH12's sandbox, and its badge says so.
    slot.not_isolated = true;
  } else if (starts) {
    slot.own_process = true;
    slot.processes = w.mounts->processes;
    if (const std::string why = start_sandbox(slot); !why.empty())
      return refuse_mount(slot, why);
    slot.awaiting_hello = true;
    publish_mount_status(slot); // starting
  }
  if (slot.awaiting_hello) {
    const SandboxState st = slot.process ? slot.process->state() : SandboxState::stopped;
    if (st == SandboxState::starting)
      return;
    if (st == SandboxState::stopped && slot.process && falls_back(*slot.process)) {
      if (const std::string why = start_sandbox(slot); !why.empty()) // again, from the fallback
        return refuse_mount(slot, why);
      return;
    }
    slot.awaiting_hello = false;
    if (st == SandboxState::stopped)
      return stop_sandboxed(sub, slot,
                            slot.process ? slot.process->reason() : std::string("it stopped"));
    // SH17e-6 it answered, but the OS does not confine it (a shell that starts its processes
    // unconfined): in a slot that refuses documents that would run not isolated, it is closed and
    // the document refused, before any of it runs.
    if (slot.refuse_unconfined && slot.process && !slot.process->confined()) {
      const std::string binary = slot.process->binary().stem().string();
      slot.process->close();
      slot.process.reset();
      if (slot.decodes)
        slot.decodes->set_process(nullptr);
      if (slot.players)
        slot.players->set_process(nullptr);
      cvc::ariadne::stream::stream_registry::for_app(app).set_process_scope(sub, false);
      return refuse_mount(slot,
                          refuse_unconfined_text("its process is not confined (" + binary + ")"));
    }
  }
  // SH17c its programs go to its process (sync_link opens the link once its replica is open).
  if (slot.own_process && slot.process && !slot.link) {
    slot.link = std::make_unique<ProgramLink>();
    slot.link->process = slot.process;
  }
  if (slot.own_process && slot.process) // it answered: open_mount badges it
    note_confinement(sub, slot);
  open_mount(slot, w);
  // Refused after all (not fetching, not asking): no application, so no process.
  if (slot.process && !slot.wrapper && !slot.pending && slot.waiting.empty() &&
      slot.sheet.uri.empty()) {
    slot.process->close();
    slot.process.reset();
  }
  sync_replica(sub, slot); // SH17b its state crosses from now, beginning with a snapshot
}

// 4.8 its process stopped on its own (it crashed, exited, or was killed for not reading): the
// application stops with the reason, as Quit stops it (its programs, windows, menus and tray icons
// go; its state stays), and the feed says so. Nothing restarts it by itself (SH17-Q11): opening it
// again (Windows > Applications, or the notice's click) starts another process. Before it opened,
// it is not opened.
void Runtime::Impl::stop_sandboxed(const std::string &sub, MountSlot &slot,
                                   const std::string &why) {
  slot.replica.reset();
  slot.process.reset();
  if (slot.decodes) // a decode in progress fails; what it held stays the store's
    slot.decodes->set_process(nullptr);
  if (slot.players) // SH17d-7b its players fail, saying it stopped
    slot.players->set_process(nullptr);
  slot.holding = false;
  slot.stopped = why.empty() ? std::string("it stopped") : why;
  if (slot.hang_notice != 0)
    cvc::notify_clear(app, slot.hang_notice);
  slot.hang_notice = 0;
  if (slot.wrapper)
    quit_app(sub);
  publish_mount_status(slot);
  cvc::notification n;
  n.level = 1;
  n.path = slot.parent_scope;
  n.source = notify_source(slot.parent_scope);
  if (slot.wrapper) {
    n.text = slot.name + " stopped: " + slot.stopped + ". Click to open it again.";
    n.on = kAppEvent + std::string("open:") + sub;
  } else {
    n.text = "Not opened: " + slot.uri + ": " + slot.stopped;
  }
  cvc::notify(app, std::move(n));
}

// Each frame, before the slots are read: what each open application's process did since.
void Runtime::Impl::watch_sandboxes() {
  step_moves(); // SH17f the applications moving out
  for (auto &[sub, slot] : mount_slots_) {
    if (!slot.own_process || !slot.wrapper)
      continue;
    SandboxProcess *p = slot.process.get();
    const SandboxState st = p ? p->state() : SandboxState::stopped;
    if (p && st == SandboxState::stopped && !p->stopped_by_shell()) {
      if (slot.holding && falls_back(*p)) { // opened again: once more, from the fallback
        if (const std::string why = start_sandbox(slot); !why.empty())
          stop_sandboxed(sub, slot, why);
        continue;
      }
      stop_sandboxed(sub, slot, p->reason());
      continue;
    }
    if (slot.holding) { // opened again: it runs once its new process answers
      if (st == SandboxState::running) {
        slot.holding = false;
        note_confinement(sub, slot);
        quit_apps.erase(sub);
        publish_mount_status(slot);
        mirror_apps();
      }
      continue;
    }
    if (st == SandboxState::stopped) {
      if (!app_running(sub))
        continue; // quit (or stopped): until it is opened again
      // Opened again after Quit or a stop, or restarted: another process, the application held
      // quit until it answers.
      slot.stopped.clear();
      if (const std::string why = start_sandbox(slot); !why.empty()) {
        stop_sandboxed(sub, slot, why);
        continue;
      }
      quit_apps.insert(sub);
      slot.holding = true;
      slot.asked = ++mounts_asked_; // 4.2 asked for now, after those that are open
      slot.drawn = false;
      slot.placed.clear();
      publish_mount_status(slot);
      continue;
    }
    if (st != SandboxState::running)
      continue;
    // 4.8 not answering for 5 s: the feed says so, once, until it answers again.
    if (const bool responding = p->responding(); responding != slot.responding) {
      slot.responding = responding;
      if (!responding) {
        cvc::notification n;
        n.text = slot.name + " is not responding";
        n.level = 1;
        n.path = sub;
        n.source = notify_source(slot.parent_scope);
        slot.hang_notice = cvc::notify(app, std::move(n));
      } else if (slot.hang_notice != 0) {
        cvc::notify_clear(app, slot.hang_notice);
        slot.hang_notice = 0;
      }
    }
  }
  for (auto &[sub, slot] : mount_slots_) // SH17b each one's state, while its process runs
    if (slot.own_process || slot.replica)
      sync_replica(sub, slot);
  if (decode_only_) // SH17d-4b closed once its icons are done
    decode_only_->close_idle();
}

// ── an out-of-process application's state (docs/roadmap/ARIADNE_SHELL_SH17.md 4.5; SH17b) ────────
// The shell's tree stays the tree of record for its subtree; its process holds a replica at the
// same path (sandbox_replica.h). The shell's own writes cross to the replica, and the replica's
// (its programs', SH17c) cross back through the write gate.

void Runtime::Impl::sync_replica(const std::string &sub, MountSlot &slot) {
  const bool want = slot.own_process && slot.process && slot.wrapper && !slot.holding &&
                    slot.process->state() == SandboxState::running && app_running(sub);
  if (!want) {
    slot.replica.reset();
    sync_link(sub, slot); // SH17c its programs' link goes with it
    return;
  }
  // 4.8 one cap, two sides: the OS's limit, its cap plus its base, backs the replica's (SH17e; a
  // process the OS does not confine has none). Set again only when the cap changes.
  slot.process->set_memory_limit(slot.budget.memory);
  if (!(slot.replica && slot.replica->process() == slot.process)) {
    slot.replica = std::make_unique<SandboxReplica>(app, slot.process, sub);
    feed_replica(sub, slot); // its holes before its snapshot
    if (!slot.replica->open())
      slot.replica.reset(); // its process went meanwhile: watch_sandboxes says why next frame
  }
  sync_link(sub, slot); // SH17c ... and its programs follow the snapshot
}

// SH17d-8 the ids of a mount's own windows and tab sets, as the gate takes them
// (MountWriteGate::set_own_windows): those its document's tree gives (its components' included),
// not the loader's scene window, and none of a document it loads, which has a scope of its own.
static void own_windows(const Widget &w, std::vector<std::string> &windows,
                        std::vector<std::string> &tabs) {
  for (const Widget &c : w.children) {
    if (!c.scope.empty())
      continue;
    if (c.kind == Kind::Window) {
      const std::string &id = c.id.empty() ? c.label : c.id;
      if (id != kSceneWindowId)
        windows.push_back(id);
    } else if (c.kind == Kind::Tabs && c.bind.empty()) {
      tabs.push_back(c.id.empty() ? std::string("tabs:") + c.label : c.id);
    }
    own_windows(c, windows, tabs);
  }
}

void Runtime::Impl::feed_replica(const std::string &sub, MountSlot &slot) {
  std::vector<MountWriteGate::Hole> holes;
  if (const auto h = settings_holes_.find(sub); h != settings_holes_.end())
    for (const SettingsHole &one : h->second)
      holes.push_back({resolve_bind(sub, "host.settings." + one.name), one.target, one.writable});
  slot.replica->set_holes(std::move(holes));
  // ARIADNE_SHELL_SH17.md 5.4 the links planted under it (its nested load:s' holes): the replica
  // makes each one that leads inside it in its process too.
  std::vector<std::string> links;
  for (const std::string &hole : planted_holes)
    if (hole.size() > sub.size() && hole.compare(0, sub.size(), sub) == 0 &&
        hole[sub.size()] == cvc::state::SEPARATOR[0])
      links.push_back(hole);
  slot.replica->set_links(std::move(links));
  // SH17d-9 the datasets its documents bound: their status, error and progress in its process.
  std::vector<SandboxDataset> datasets;
  for (const auto &[entry, node] : DataStore::of(app)->entries_under(sub))
    datasets.push_back({entry, node});
  slot.replica->set_datasets(std::move(datasets));
  // 4.5 the world's keys, while a world runs: the mount carries a scene or a world block.
  const std::shared_ptr<const MountScene> &scene = slot.wrapper->mount_scene;
  slot.replica->set_world_running(scene && (scene->has_world || scene->has_scene()));
  // SH17d-8 its own windows' open and tab sets' tab are its document's, as in process.
  std::vector<std::string> windows, tabs;
  own_windows(*slot.wrapper, windows, tabs);
  slot.replica->set_own_windows(std::move(windows), std::move(tabs));
  slot.replica->set_memory_cap(slot.budget.memory);
}

// At the drain's start: what each process wrote since, at most 2000 each, applied where the
// tree's other writes are applied (this thread), so a write that came before the frame is drawn
// in it. The first refusal is posted once.
void Runtime::Impl::apply_sandboxes() {
  for (auto &[sub, slot] : mount_slots_) {
    if (!slot.replica)
      continue;
    slot.replica->apply();
    if (const std::string why = slot.replica->take_notice(); !why.empty()) {
      cvc::notification n;
      n.text = slot.name + ": " + why;
      n.level = 1;
      n.path = sub;
      n.source = notify_source(slot.parent_scope);
      cvc::notify(app, std::move(n));
    }
  }
  // SH17c then what their programs sent: calls, ends, acks, rows. A program's writes came before
  // its end, so they are in the tree when its caller is told it ended, as in process.
  take_programs();
}

// At the drain's end, once this frame's programs and widgets have written: what the shell wrote
// under each mount since, and its holes' new values, to its process.
void Runtime::Impl::pump_sandboxes() {
  for (auto &[sub, slot] : mount_slots_) {
    if (!slot.replica)
      continue;
    feed_replica(sub, slot);
    slot.replica->pump();
  }
  pump_programs(); // SH17c answers, budgets, descriptions and the frame's tick, after the state
}

// ── an out-of-process application's programs (docs/roadmap/ARIADNE_SHELL_SH17.md 4.3-4.5; SH17c)
// ── The shell decides, its process runs (SH17-Q3): each program the shell would start under the
// application goes to its process as a start (sandbox_programs.h), and its host verbs come back as
// calls, which the call gate (sandbox_calls.h) admits and the shell runs bound to its principal.

namespace {
cvc::state_exec::value_t msg_field(const cvc::state_exec::value_t &msg, const char *key) {
  return sandbox_field(msg, key);
}
std::string msg_text(const cvc::state_exec::value_t &msg, const char *key) {
  const cvc::state_exec::value_t v = sandbox_field(msg, key);
  const auto *s = std::get_if<std::string>(&v.v);
  return s ? *s : std::string();
}
std::int64_t msg_int(const cvc::state_exec::value_t &msg, const char *key) {
  const cvc::state_exec::value_t v = sandbox_field(msg, key);
  if (const auto *i = std::get_if<std::int64_t>(&v.v))
    return *i;
  if (const auto *d = std::get_if<double>(&v.v))
    return static_cast<std::int64_t>(*d);
  return 0;
}
double msg_number(const cvc::state_exec::value_t &msg, const char *key) {
  const cvc::state_exec::value_t v = sandbox_field(msg, key);
  if (const auto *d = std::get_if<double>(&v.v))
    return *d;
  if (const auto *i = std::get_if<std::int64_t>(&v.v))
    return static_cast<double>(*i);
  return 0.0;
}
cvc::state_exec::value_t string_list(const std::vector<std::string> &v) {
  std::vector<cvc::state_exec::value_t> out;
  out.reserve(v.size());
  for (const std::string &s : v)
    out.emplace_back(s);
  return cvc::state_exec::make_list(std::move(out));
}
cvc::state_exec::cbor_options cbor_symbols() {
  cvc::state_exec::cbor_options o;
  o.symbols = true;
  return o;
}
// SH17c-3 every picked file's handle (file:N) `v` holds, in its lists and dicts too.
void picked_handles(const cvc::state_exec::value_t &v, std::vector<std::string> &out,
                    int depth = 0) {
  namespace se = cvc::state_exec;
  if (depth > 64)
    return;
  if (const auto *s = std::get_if<std::string>(&v.v)) {
    if (sandbox_file_handle(*s))
      out.push_back(*s);
  } else if (const auto *l = std::get_if<se::list_ptr>(&v.v); l && *l) {
    for (const se::value_t &e : **l)
      picked_handles(e, out, depth + 1);
  } else if (const auto *d = std::get_if<se::dict_ptr>(&v.v); d && *d) {
    for (const auto &[k, e] : **d)
      picked_handles(e, out, depth + 1);
  }
}
} // namespace

Runtime::Impl::ProgramLink *Runtime::Impl::link_for(const std::string &scope, std::string *sub,
                                                    bool *held) {
  // SH17-Q2 one process per top-level application: what it mounts runs in its process too.
  for (auto &[s, slot] : mount_slots_)
    if (slot.own_process && path_under(scope, s)) {
      ProgramLink *l = slot.link.get();
      const bool usable =
          l && l->process && l->process->state() == SandboxState::running && slot.wrapper;
      if (sub)
        *sub = s;
      if (held)
        *held = !usable;
      return usable ? l : nullptr;
    }
  if (sub)
    sub->clear();
  if (held)
    *held = false;
  return nullptr;
}

void Runtime::Impl::link_send(ProgramLink &l, cvc::state_exec::value_t msg) {
  if (!l.open)
    l.queued.push_back(std::move(msg)); // after the replica's open and snapshot
  else if (l.process)
    l.process->send(msg);
}

// Made as the application opens in its process (open_or_start), opened once the process holds the
// mount's replica (what waited is sent then), and gone with either: its programs' callers are told
// they did not complete, and its rows leave the shell's (ps).
void Runtime::Impl::sync_link(const std::string &sub, MountSlot &slot) {
  const bool keep = slot.own_process && slot.process && slot.wrapper && slot.replica &&
                    slot.replica->process() == slot.process;
  if (slot.link && (!keep || slot.link->process != slot.process)) {
    std::unique_ptr<ProgramLink> gone = std::move(slot.link);
    for (auto &[pid, call] : gone->calls) // the calls it made stop with it
      try {
        current_sched().kill(pid);
        current_sched().reap(pid);
      } catch (const std::exception &) {
      }
    for (auto &[id, p] : gone->pending) {
      if (p.kind == "init") // it never finished there: it runs again in the next process
        ran_inits.erase(p.scope);
      if (p.done)
        p.done("did not complete: its application's process stopped");
    }
    for (auto &[s, t] : mount_ticks_) // its residents start again in the next process
      if (path_under(s, sub) && t.resident.remote)
        t.resident = Resident{};
    for (const std::string &h : gone->files) // SH17c-3 the files it was given are let go
      picked_files(app).forget(h);
    forget_moved_place(app, "sandbox:" + sub); // SH17f the pids moved there ended with it
    std::lock_guard<std::mutex> lock(remote_->m);
    remote_->apps.erase(sub);
  }
  if (!keep)
    return;
  if (!slot.link) {
    slot.link = std::make_unique<ProgramLink>();
    slot.link->process = slot.process;
  }
  if (!slot.link->open) {
    slot.link->open = true;
    std::vector<cvc::state_exec::value_t> queued;
    queued.swap(slot.link->queued);
    for (cvc::state_exec::value_t &m : queued)
      slot.process->send(m);
    std::lock_guard<std::mutex> lock(remote_->m);
    remote_->apps[sub].process = slot.process;
  }
}

// Who `scope` runs as and the host verbs a program there may name, and what has? says true for,
// as a program there (and init:) would have it here: sent when it changes, so has? follows a
// grant at once (4.3). An action's verbs are the names bound in an action's env that are not the
// intrinsics'; init:'s, those bound before the host verbs. In the process, the sandbox (confine)
// binds the ones it may not call to SH12's refusal, as here.
void Runtime::Impl::describe_scope(ProgramLink &l, const std::string &scope) {
  namespace se = cvc::state_exec;
  const ScopePrincipal who = scope_principal(app, scope);
  const std::shared_ptr<const std::set<std::string>> held = held_at(scope);
  {
    std::string sign = who.principal + '\n' + who.files_root + '\n' +
                       std::to_string(action_intrinsics_generation(app)) + '\n';
    for (const std::string &v : who.host_verbs)
      sign += v + ',';
    sign += '\n';
    if (held)
      for (const std::string &t : *held)
        sign += t + ',';
    const auto now = std::chrono::steady_clock::now();
    auto &[was, at] = l.signs[scope];
    if (l.described.count(scope) && was == sign && now - at < std::chrono::seconds(1))
      return;
    was = std::move(sign);
    at = now;
  }
  std::set<std::string> action_names, init_only;
  {
    std::lock_guard<std::mutex> lock(names_mutex);
    load_names();
    action_names = names;
    init_only = init_names;
  }
  const std::set<std::string> &core = core_names(), &dsl = programs_.dsl_names();
  std::vector<std::string> verbs, init_verbs; // what the host binds beyond the DSL's own
  std::vector<std::string> own; // SH17d-5 what the process binds itself (sandbox_own_verb)
  for (const std::string &n : action_names)
    if (sandbox_own_verb(n) && (who.local() || sandbox_verb_allowed(who, n)))
      own.push_back(n);
    else if (!dsl.count(n) && n != "has?")
      verbs.push_back(n);
  for (const std::string &n : init_only)
    if (!dsl.count(n) && n != "has?" && !sandbox_own_verb(n))
      init_verbs.push_back(n);
  l.rasters_offered = l.rasters_offered || !own.empty();
  const std::set<std::string> verb_set(verbs.begin(), verbs.end());
  std::set<std::string> universe = action_names;
  universe.insert(init_only.begin(), init_only.end());
  for (const CapabilityToken &t : capability_tokens())
    universe.insert(t.name);
  for (const GrantToken &t : grant_tokens())
    universe.insert(t.name);
  for (const std::string &t : builtin_widget_types())
    universe.insert(t);
  for (const std::string &t : widget_type_names(app))
    universe.insert(t);
  const std::function<bool(const std::string &)> has = program_has(nullptr, held);
  const bool sandboxed = !who.local();
  std::vector<std::string> yes, init_yes;
  for (const std::string &n : universe) {
    // An action's has?: the program's, less what the sandbox refuses (ProgramHost::finish).
    const bool denied =
        (sandboxed && ((verb_set.count(n) && !sandbox_verb_allowed(who, n)) ||
                       cvc::state_exec::is_isolated_spawn_verb(n))) ||
        // ARIADNE_STDIO.md 5.10 proc-*: only with a proc.run grant, as fill binds it
        (is_proc_verb(n) && !(held && held->count("proc.run")));
    if (!denied && has(n))
      yes.push_back(n);
    // init:'s, as run_mount_init answers it.
    bool in_init = false;
    if (is_grant_token(n))
      in_init = held ? held->count(n) != 0 : held_alone(n);
    else if (sandboxed && !core.count(n) && !sandbox_verb_allowed(who, n) && has_function(n))
      in_init = false;
    else if (sandboxed && cvc::state_exec::is_isolated_spawn_verb(n))
      in_init = false;
    else
      in_init = has_in_init(n);
    if (in_init)
      init_yes.push_back(n);
  }
  se::value_t msg = se::make_dict({{"k", se::value_t("scope")},
                                   {"scope", se::value_t(scope)},
                                   {"owner", se::value_t(owner_)},
                                   {"root", se::value_t(prefix)},
                                   {"principal", se::value_t(who.principal)},
                                   {"verbs", string_list(who.host_verbs)},
                                   {"files_root", se::value_t(who.files_root)},
                                   {"names", string_list(verbs)},
                                   {"init_names", string_list(init_verbs)},
                                   {"own", string_list(own)},
                                   {"has", string_list(yes)},
                                   {"init_has", string_list(init_yes)}});
  std::string key;
  try {
    key = se::encode_cbor(msg);
  } catch (const std::exception &) {
  }
  std::string &was = l.described[scope];
  if (!key.empty() && was == key)
    return;
  was = std::move(key);
  std::set<std::string> &offered = l.offered[scope];
  offered = verb_set;
  offered.insert(init_verbs.begin(), init_verbs.end());
  link_send(l, std::move(msg));
}

std::int64_t
Runtime::Impl::start_remote(ProgramLink &l, const std::string &kind, const std::string &scope,
                            const std::string &functions, const std::string &source,
                            std::vector<std::pair<std::string, cvc::state_exec::value_t>> fields,
                            std::function<void(const std::string &)> done) {
  namespace se = cvc::state_exec;
  send_budgets(l, scope); // its budget before its first program, which takes it as it starts
  describe_scope(l, scope);
  std::pair<std::int64_t, std::string> &d = l.defined[scope];
  if (d.first == 0 || d.second != functions) { // its functions:, once per version (4.3)
    d = {++l.versions, functions};
    link_send(l, se::make_dict({{"k", se::value_t("define")},
                                {"scope", se::value_t(scope)},
                                {"version", se::value_t(d.first)},
                                {"prelude", se::value_t(functions)}}));
  }
  const std::int64_t id = ++l.starts;
  fields.emplace_back("k", se::value_t("start"));
  fields.emplace_back("id", se::value_t(id));
  fields.emplace_back("kind", se::value_t(kind));
  fields.emplace_back("scope", se::value_t(scope));
  fields.emplace_back("version", se::value_t(d.first));
  fields.emplace_back("source", se::value_t(source));
  if (cov_) [[unlikely]] // ACV-5 where it is written: its process counts its outcome there
    fields.emplace_back("cov", se::value_t(cov_->origins_text(source)));
  link_send(l, se::make_dict(std::move(fields)));
  if (kind != "tick") // a resident never ends on its own; its process restarts it
    l.pending[id] = ProgramLink::Pending{kind, scope, source, std::move(done)};
  return id;
}

void Runtime::Impl::send_budgets(ProgramLink &l, const std::string &scope) {
  namespace se = cvc::state_exec;
  std::string sub;
  if (link_for(scope, &sub) != &l)
    return;
  for (const auto &[s, other] : mount_slots_)
    if (other.account && path_under(s, sub)) {
      const Runtime::MountBudget &b = other.budget;
      const auto was = l.budgets.find(s);
      if (was != l.budgets.end() && was->second.steps == b.steps && was->second.time == b.time &&
          was->second.memory == b.memory)
        continue;
      l.budgets[s] = b;
      link_send(l, se::make_dict({{"k", se::value_t("budget")},
                                  {"scope", se::value_t(s)},
                                  {"steps", se::value_t(static_cast<std::int64_t>(b.steps))},
                                  {"time", se::value_t(b.time)},
                                  {"memory", se::value_t(static_cast<std::int64_t>(b.memory))}}));
    }
}

// At the drain's start: what each application's programs sent since. A call is admitted or refused
// now, so an admitted one runs in this frame's pump.
void Runtime::Impl::take_programs() {
  namespace se = cvc::state_exec;
  for (auto &[sub, slot] : mount_slots_) {
    if (!slot.link || !slot.process)
      continue;
    for (const se::value_t &msg : slot.process->take_messages()) {
      if (!slot.link)
        break;
      ProgramLink &l = *slot.link;
      const std::string kind = sandbox_kind(msg);
      if (kind == "call") {
        run_call(sub, slot, msg);
      } else if (kind == "ended") {
        const std::int64_t id = msg_int(msg, "id");
        const auto it = l.pending.find(id);
        if (it == l.pending.end())
          continue;
        ProgramLink::Pending p = std::move(it->second);
        l.pending.erase(it);
        const std::string how = msg_text(msg, "how");
        if (p.kind == "init" && l.init_id == id) {
          l.init_id = 0; // 4.3 its windows are shown now
          publish_mount_status(slot);
        }
        if (p.done)
          p.done(how);
        else if (!how.empty())
          warn_once(std::string("ari: on: action program ") + how + program_tag(p.script));
      } else if (kind == "ack") {
        // 4.8 its accounts' readings, where measure_mounts and the Budgets window read them.
        const se::value_t accounts = msg_field(msg, "accounts");
        if (const auto *rows = std::get_if<se::list_ptr>(&accounts.v); rows && *rows)
          for (const se::value_t &r : **rows) {
            const std::string scope = msg_text(r, "scope");
            const auto s = mount_slots_.find(scope);
            if (s == mount_slots_.end() || !s->second.account || !path_under(scope, sub))
              continue;
            cvc::state_exec::frame_account &a = *s->second.account;
            a.last_steps.store(
                static_cast<std::uint64_t>(std::max<std::int64_t>(0, msg_int(r, "last_steps"))));
            a.last_seconds.store(msg_number(r, "last_seconds"));
            a.last_held.store(msg_field(r, "last_held").is_truthy());
            a.held.store(msg_field(r, "held").is_truthy());
            a.holds.store(
                static_cast<std::uint64_t>(std::max<std::int64_t>(0, msg_int(r, "holds"))));
            l.bytes[scope] =
                static_cast<std::uint64_t>(std::max<std::int64_t>(0, msg_int(r, "memory")));
          }
      } else if (kind == "ps") {
        std::vector<se::value_t> rows;
        const se::value_t pushed = msg_field(msg, "rows");
        if (const auto *list = std::get_if<se::list_ptr>(&pushed.v); list && *list)
          for (const se::value_t &r : **list)
            if (std::holds_alternative<se::dict_ptr>(r.v) && rows.size() < 4 * kSandboxMaxProcesses)
              rows.push_back(r);
        std::lock_guard<std::mutex> lock(remote_->m);
        remote_->apps[sub].rows = std::move(rows);
      } else if (kind == "warn") {
        std::string text = msg_text(msg, "text");
        if (text.size() > 512)
          text = text.substr(0, 509) + "...";
        warn_once(text);
      } else if (sandbox_raster_kind(kind)) {
        // SH17d-5 its rasters' frames, each batch answered once taken (sandbox_rasters.h). A
        // refused message is dropped, the first said and the rest counted.
        std::string why;
        if (!l.rasters && l.rasters_offered) {
          l.rasters = std::make_unique<SandboxRasterRelays>(app, sub);
          if (slot.account) { // its memory left, as measure_mounts gives it from then on
            const std::uint64_t cap = slot.account->max_memory.load(std::memory_order_relaxed);
            const std::uint64_t used = slot.account->memory.load(std::memory_order_relaxed);
            l.rasters->set_room(cap == 0 ? ~std::uint64_t{0} : (cap > used ? cap - used : 0));
          }
        }
        if (!l.rasters)
          warn_once("ari: " + sub + ": its process sent a raster, and was offered no raster verbs");
        else if (!l.rasters->take(kind, msg, why) && l.rasters->stats().refused == 1)
          warn_once("ari: " + sub + ": a raster from its process was refused: " + why);
        if (kind == "raster-end")
          link_send(l, se::make_dict({{"k", se::value_t(kSandboxRasterAck)}}));
      }
    }
    if (slot.link && slot.link->rasters) // a key frame for each new subscriber
      slot.link->rasters->poll();
  }
}

// 4.5 a call from its programs: the call gate's checks, then the verb run here, as a program of
// the shell's at the caller's scope (so bound to its principal, as in process), answered once it
// ends (answer_calls).
void Runtime::Impl::run_call(const std::string &sub, MountSlot &slot,
                             const cvc::state_exec::value_t &msg) {
  namespace se = cvc::state_exec;
  ProgramLink &l = *slot.link;
  const std::int64_t id = msg_int(msg, "id");
  const std::string verb = msg_text(msg, "verb"), scope = msg_text(msg, "scope");
  const auto refuse = [&](const std::string &cls, const std::string &message) {
    slot.process->send(se::make_dict(
        {{"k", se::value_t("answer")},
         {"id", se::value_t(id)},
         {"error",
          se::make_dict({{"class", se::value_t(cls)}, {"message", se::value_t(message)}})}}));
  };
  if (!path_under(scope, sub))
    return refuse("PermissionError", verb + ": the scope '" + scope +
                                         "' is not this application's (ARIADNE_SHELL_SH17.md 4.5)");
  const auto offered = l.offered.find(scope);
  if (offered == l.offered.end() || !offered->second.count(verb))
    return refuse("PermissionError", verb + ": not a host verb this application was offered "
                                            "(ARIADNE_SHELL_SH17.md 4.5)");
  const se::value_t raw = msg_field(msg, "args");
  const auto *args = std::get_if<se::bytes_value>(&raw.v);
  if (!args)
    return refuse("TypeError", verb + ": its arguments did not come as CBOR");
  if (args->data.size() > kSandboxCallArgsMax) // the gate refuses it, before it is read
    if (const std::optional<SandboxCallGate::Refusal> no =
            l.gate.admit(scope_principal(app, sub), verb, args->data.size()))
      return refuse(no->cls, no->message);
  std::vector<se::value_t> values;
  try {
    // SH17d-10 a reference to one of its data's outputs reads as the store's payload.
    std::optional<SandboxOutputLookup> outputs;
    se::cbor_options o = cbor_symbols();
    if (slot.replica)
      o.handles = &outputs.emplace(*slot.replica);
    const se::value_t list = se::decode_cbor(args->data, o);
    const auto *items = std::get_if<se::list_ptr>(&list.v);
    if (!items || !*items)
      throw std::invalid_argument("not a list");
    values = **items;
  } catch (const std::exception &e) {
    return refuse("TypeError", verb + ": its arguments are not CBOR it can read: " + e.what());
  }
  // SH17c-3 a picked file is a capability: only the handles it was given (4.5).
  std::vector<std::string> files;
  for (const se::value_t &v : values)
    picked_handles(v, files);
  for (const std::string &h : files)
    if (!l.files.count(h))
      return refuse("PermissionError",
                    verb + ": the file '" + h +
                        "' is not one this application was given (ARIADNE_SHELL_SH17.md 4.5)");
  // ... and a name it gives a file the user saves is cleaned.
  if (verb == "save-url" && values.size() > 1)
    if (const auto *opts = std::get_if<se::dict_ptr>(&values[1].v); opts && *opts) {
      std::vector<std::pair<std::string, se::value_t>> cleaned;
      for (const auto &[k, v] : **opts) {
        const auto *name = k == "name" ? std::get_if<std::string>(&v.v) : nullptr;
        cleaned.emplace_back(k, name ? se::value_t(sandbox_clean_file_name(*name)) : v);
      }
      values[1] = se::make_dict(std::move(cleaned));
    }
  if ((verb == "data-save" || verb == "data-save-files") && values.size() > 1)
    if (const auto *name = std::get_if<std::string>(&values[1].v))
      values[1] = se::value_t(sandbox_clean_file_name(*name));
  // The top-level mount's grants as they are now, for every call from its process (4.3).
  if (const std::optional<SandboxCallGate::Refusal> no =
          l.gate.admit(scope_principal(app, sub), verb, args->data.size()))
    return refuse(no->cls, no->message);
  try {
    cvc::state &root = cvc::state::instance(app);
    std::shared_ptr<ActionContext> ac = make_action_context(scope, action_lock_timeout(root));
    const se::environment_ptr env = se::environment::extend(ac->env);
    std::string program = "(" + verb;
    for (std::size_t i = 0; i < values.size(); ++i) {
      const std::string name = "__sh17_arg" + std::to_string(i);
      env->set(name, values[i]);
      program += " " + name;
    }
    program += ")";
    se::execute_options opts;
    opts.name = "call " + verb;
    opts.env = env;
    opts.owner = owner_;
    own_scope(opts, *ac);
    opts.account = nullptr; // the shell's work on its behalf: the gate's quantities bound it
    const ActionCaps caps = action_caps(scope);
    opts.max_steps = caps.steps;
    opts.max_time = caps.time;
    opts.max_memory = caps.memory;
    const int pid = current_sched().execute(program, opts);
    l.calls[pid] = ProgramLink::Call{id, verb, std::move(ac), std::move(files)};
  } catch (const std::exception &e) {
    l.gate.answered(verb, false);
    refuse("RuntimeError", verb + ": " + e.what());
  }
}

// At the drain's end: each call whose program ended, answered with its value, or its exception's
// class and message.
void Runtime::Impl::answer_calls(MountSlot &slot) {
  namespace se = cvc::state_exec;
  ProgramLink &l = *slot.link;
  if (l.calls.empty())
    return;
  se::async_scheduler &sched = current_sched();
  for (auto it = l.calls.begin(); it != l.calls.end();) {
    const int pid = it->first;
    const std::optional<se::process_info> info = sched.get_process_info(pid);
    if (info && !se::is_finished(info->status)) {
      ++it;
      continue;
    }
    const ProgramLink::Call call = std::move(it->second);
    it = l.calls.erase(it);
    std::vector<std::pair<std::string, se::value_t>> answer{{"k", se::value_t("answer")},
                                                            {"id", se::value_t(call.id)}};
    const auto error = [&](const std::string &cls, const std::string &message) {
      answer.emplace_back(
          "error", se::make_dict({{"class", se::value_t(cls)}, {"message", se::value_t(message)}}));
    };
    bool ok = false;
    if (info && info->status == se::process_status::terminated) {
      const se::value_t result = sched.get_result(pid).value_or(se::value_t());
      // SH17c-3 the picked files it is given: its own from now on, at most kSandboxHandlesMax.
      std::vector<std::string> given;
      picked_handles(result, given);
      std::erase_if(given, [&](const std::string &h) { return l.files.count(h) != 0; });
      if (l.files.size() + given.size() > kSandboxHandlesMax) {
        for (const std::string &h : given)
          picked_files(app).forget(h);
        error("RuntimeError",
              call.verb + ": resource_exhausted: " + std::to_string(kSandboxHandlesMax) +
                  " files held, the most an application may hold; (file-forget H) some first "
                  "(ARIADNE_SHELL_SH17.md 4.5)");
      } else {
        try {
          answer.emplace_back(
              "value", se::value_t(se::bytes_value{se::encode_cbor(result, cbor_symbols())}));
          ok = true;
          l.files.insert(given.begin(), given.end());
          if (call.verb == "file-forget")
            for (const std::string &h : call.files)
              l.files.erase(h);
        } catch (const std::invalid_argument &e) {
          error("TypeError", call.verb + ": its result does not cross to the application: " +
                                 e.what() + " (ARIADNE_SHELL_SH17.md 4.5)");
        }
      }
    } else if (info && info->status == se::process_status::failed) {
      const se::value_t exc = sched.get_exit_exception(pid).value_or(se::value_t());
      const se::dict_ptr cls = se::class_of_instance(exc);
      error(cls ? se::class_name(cls) : std::string("RuntimeError"),
            cls ? se::exception_message(exc) : sched.get_exit_error(pid).value_or("failed"));
    } else {
      error("RuntimeError", call.verb + ": " +
                                (info ? sched.get_exit_error(pid).value_or("it was stopped")
                                      : std::string("it was stopped")));
    }
    if (info)
      sched.reap(pid);
    l.gate.answered(call.verb, ok);
    slot.process->send(se::make_dict(std::move(answer)));
  }
}

// At the drain's end, after the frame's pump: each application's answers, its budgets when they
// changed, its scopes' descriptions again when a grant changed, and the frame's tick (4.8).
void Runtime::Impl::pump_programs() {
  namespace se = cvc::state_exec;
  for (auto &[sub, slot] : mount_slots_) {
    if (!slot.link || !slot.link->open || !slot.process)
      continue;
    ProgramLink &l = *slot.link;
    answer_calls(slot);
    // 4.3 init:'s windows wait at most 5 s, whatever its process says.
    if (l.init_id != 0 &&
        std::chrono::steady_clock::now() - l.init_since >= std::chrono::seconds(5)) {
      l.init_id = 0;
      publish_mount_status(slot);
    }
    send_budgets(l, sub);
    std::vector<std::string> scopes;
    for (const auto &[s, key] : l.described)
      scopes.push_back(s);
    for (const std::string &s : scopes)
      describe_scope(l, s); // sent only when it changed
    link_send(l, se::make_dict({{"k", se::value_t("tick")}, {"frame", se::value_t(++l.frame)}}));
  }
}

// The shell's own (ps), (inspect) and (kill) see and stop the out-of-process applications'
// processes too, from the rows their processes last pushed (4.4). A sandboxed program's env is
// closed again over the intrinsics (confine), so only the shell's own programs get these.
void Runtime::Impl::bind_remote_processes(const cvc::state_exec::environment_ptr &env) const {
  namespace se = cvc::state_exec;
  const std::shared_ptr<RemoteProcesses> remote = remote_;
  const auto core_fn = [&env](const char *name) {
    const se::value_t *v = env->lookup(name);
    return v && std::holds_alternative<se::native_fn>(v->v) ? std::get<se::native_fn>(v->v)
                                                            : se::native_fn();
  };
  // The row of `pid` among the applications', and the process it is in.
  const auto find = [remote](std::int64_t pid, std::shared_ptr<SandboxProcess> *process) {
    std::lock_guard<std::mutex> lock(remote->m);
    for (const auto &[sub, a] : remote->apps)
      for (const se::value_t &row : a.rows) {
        const se::value_t p = sandbox_field(row, "pid");
        if (const auto *n = std::get_if<std::int64_t>(&p.v); n && *n == pid) {
          if (process)
            *process = a.process.lock();
          return std::optional<se::value_t>(row);
        }
      }
    return std::optional<se::value_t>();
  };
  if (se::native_fn ps = core_fn("ps"))
    se::builtins::register_fn(env, "ps", [ps, remote](se::call_args args) {
      se::value_t all = ps(args);
      const se::list_ptr *rows = std::get_if<se::list_ptr>(&all.v);
      if (!rows || !*rows)
        return all;
      std::vector<se::value_t> out = **rows;
      std::lock_guard<std::mutex> lock(remote->m);
      for (const auto &[sub, a] : remote->apps)
        out.insert(out.end(), a.rows.begin(), a.rows.end());
      return se::make_list(std::move(out));
    });
  if (se::native_fn inspect = core_fn("inspect"))
    se::builtins::register_fn(env, "inspect", [inspect, find](se::call_args args) {
      const std::int64_t *n = args.size() == 1 ? std::get_if<std::int64_t>(&args[0].v) : nullptr;
      if (n && (*n >> kSandboxPidShift) > 0)
        if (std::optional<se::value_t> row = find(*n, nullptr))
          return *row;
      return inspect(args);
    });
  if (se::native_fn kill = core_fn("kill"))
    se::builtins::register_fn(env, "kill", [kill, find](se::call_args args) {
      const std::int64_t *n = args.size() == 1 ? std::get_if<std::int64_t>(&args[0].v) : nullptr;
      std::shared_ptr<SandboxProcess> process;
      if (n && (*n >> kSandboxPidShift) > 0 && find(*n, &process))
        return se::value_t(process && process->send(se::make_dict(
                                          {{"k", se::value_t("kill")}, {"pid", se::value_t(*n)}})));
      return kill(args);
    });
}

// ── moving a running application out (docs/roadmap/ARIADNE_SHELL_SH17.md 4.14; SH17f) ──────────
// A sandboxed application running in this process (SH17 was off when it opened, or its user asks)
// moves to a process of its own without a restart. Its family is every process of it here, found
// as quit_app finds them. It is frozen at a step boundary and checked; while it is not eligible (a
// call in flight, data work, a lock held or waited for, an object a process outside it reaches) it
// is thawed and tried again next frame, and after a second the move is given up, saying why. Once
// eligible, one snapshot_family goes to the new process with the mount's state, and the family
// stays frozen here until that process says it restored it, frozen, with the same pids. Then the
// shell kills its copies, routes the application there (its programs, and what it binds from then
// on: route_decodes) and lets it run; on a refusal, or no answer in 5 s, it kills that process and
// thaws its copies. The family never runs on both sides at once.

bool Runtime::Impl::can_move_out(const std::string &sub) const {
  const auto it = mount_slots_.find(sub);
  if (it == mount_slots_.end())
    return false;
  const MountSlot &s = it->second;
  return s.wrapper && !s.own_process && !s.move && sandbox_options_.available &&
         sandboxed_principal(s.principal) && scope_principal(app, s.parent_scope).local() &&
         app_running(sub);
}

void Runtime::Impl::move_if_wanted(const std::string &sub, MountSlot &slot, const Widget &w) {
  if (slot.move)
    return;
  if (!sandbox_options_.available || !wants_own_process(slot, w)) {
    slot.move_given_up = false; // the setting went off: turning it on tries again
    return;
  }
  if (!slot.move_given_up && can_move_out(sub))
    begin_move(sub, slot, true);
}

void Runtime::Impl::begin_move(const std::string &sub, MountSlot &slot, bool by_setting) {
  if (slot.move)
    return;
  auto m = std::make_unique<MoveOut>();
  m->id = ++move_ids_;
  m->by_setting = by_setting;
  for (const auto &[w, scope] : mounts_widgets_) // its slot's processes: setting, for the limit
    if (!w->bind.empty() && w->mounts && resolve_at(scope, w->bind) == slot.slot_key)
      m->processes = w->mounts->processes;
  SandboxLauncher &launcher = sandbox_launcher(); // the binary an open starts (SH17d)
  launcher.set_max_processes(m->processes ? processes_of(*m->processes, slot.parent_scope).max
                                          : kSandboxMaxDefault);
  std::string why;
  m->process = launcher.start(slot.as, &why);
  slot.move = std::move(m);
  if (!slot.move->process)
    roll_back_move(sub, slot, why);
}

bool Runtime::Impl::move_holds(const std::string &scope) const {
  for (const auto &[sub, slot] : mount_slots_)
    if (slot.move && slot.move->phase == MoveOut::Phase::sent && path_under(scope, sub))
      return true;
  return false;
}

// An action under an application whose family is frozen for its move waits, and goes where the
// family runs once the move ends either way (finish_move, roll_back_move).
bool Runtime::Impl::hold_for_move(const QueuedAction &action) {
  for (auto &[sub, slot] : mount_slots_)
    if (slot.move && slot.move->phase == MoveOut::Phase::sent && path_under(action.prefix, sub)) {
      slot.move->held.push_back(action);
      return true;
    }
  return false;
}

// The move's replica gets what feed_replica gives the slot's (its holes, whether a world runs, its
// memory cap): feed_replica reads the slot's, which an application running here does not have.
void Runtime::Impl::feed_move_replica(const std::string &sub, MountSlot &slot) {
  struct Lend {
    MountSlot &slot;
    explicit Lend(MountSlot &s) : slot(s) { std::swap(slot.replica, slot.move->replica); }
    ~Lend() { std::swap(slot.replica, slot.move->replica); }
  } lend{slot};
  feed_replica(sub, slot);
}

void Runtime::Impl::step_moves() {
  namespace se = cvc::state_exec;
  for (auto &[sub, slot] : mount_slots_) {
    if (!slot.move)
      continue;
    MoveOut &m = *slot.move;
    if (!slot.wrapper || !app_running(sub)) {
      roll_back_move(sub, slot, "it closed");
      continue;
    }
    const SandboxState st = m.process->state();
    if (st == SandboxState::stopped && m.phase == MoveOut::Phase::starting &&
        falls_back(*m.process)) {
      std::string why; // once more, from the fallback
      m.process = sandbox_launcher().start(slot.as, &why);
      if (!m.process)
        roll_back_move(sub, slot, why);
      continue;
    }
    if (st == SandboxState::stopped) {
      roll_back_move(sub, slot, "its process stopped: " + m.process->reason());
      continue;
    }
    const auto now = std::chrono::steady_clock::now();
    if (m.phase == MoveOut::Phase::starting) {
      if (st != SandboxState::running)
        continue; // it keeps running here until its process answers
      m.phase = MoveOut::Phase::trying;
      if (m.first == std::chrono::steady_clock::time_point{})
        m.first = now;
    }
    if (m.phase == MoveOut::Phase::trying) {
      m.why = try_move(sub, slot);
      if (!m.why.empty() && now - m.first >= std::chrono::duration<double>(kMoveTrySeconds))
        roll_back_move(sub, slot, m.why);
      continue;
    }
    // sent: its process's answer, and meanwhile the shell's writes under it go there.
    std::optional<std::string> refused;
    for (const se::value_t &msg : m.process->take_messages())
      if (msg_text(msg, "k") == "adopted" && msg_int(msg, "id") == m.id)
        refused = msg_text(msg, "refused");
    if (refused) {
      // A receiver here that took a delivery since the snapshot (frozen, it still takes one): its
      // copy there waits for a message that went to this one. The try is void; the next one
      // carries it.
      std::string woken;
      if (refused->empty() && !m.pids.empty())
        for (const auto &[pid, wait] : m.parked) {
          const std::optional<se::process_info> p = current_sched().get_process_info(pid);
          if (!p || p->waiting_on.value_or("") != wait) {
            woken = "pid " + std::to_string(pid) + " took a message while it crossed";
            break;
          }
        }
      if (!woken.empty())
        restart_move(sub, slot, woken);
      else if (refused->empty())
        finish_move(sub, slot);
      else
        roll_back_move(sub, slot, "its process refused it: " + *refused);
      continue;
    }
    if (now - m.since >= std::chrono::duration<double>(kMoveAckSeconds)) {
      roll_back_move(sub, slot, "its process did not answer in 5 s");
      continue;
    }
    feed_move_replica(sub, slot);
    m.replica->pump();
  }
}

// One try, on the host thread between pumps: "" when the snapshot went, else why not (the family
// thawed again, as it was).
std::string Runtime::Impl::try_move(const std::string &sub, MountSlot &slot) {
  namespace se = cvc::state_exec;
  MoveOut &m = *slot.move;
  cvc::state &root = cvc::state::instance(app);
  const std::string rel = se::process_scope(sub, prefix);
  const auto absolute = [&](const std::string &scope) {
    return scope.empty()          ? prefix
           : scope.front() == '/' ? scope.substr(1)
           : prefix.empty()       ? scope
                                  : prefix + cvc::state::SEPARATOR + scope;
  };
  const auto mine = [&](const se::process_info &p) {
    return p.owner == owner_ && !se::is_finished(p.status) && path_under(p.scope, rel);
  };
  // One scheduler holds the family: a program of it in an action or spawn group (S3d, S3b) waits.
  for (const auto &g : action_groups_)
    for (const se::process_info &p : g->group->sched().list_processes())
      if (mine(p))
        return "a program of it (pid " + std::to_string(p.pid) + ") runs in another group";
  for (const auto &g : spawn_groups_)
    for (const se::process_info &p : g->group->sched().list_processes())
      if (mine(p))
        return "a program of it (pid " + std::to_string(p.pid) + ") runs in another group";
  std::vector<int> pids;
  std::vector<std::string> scopes;
  se::async_scheduler *sched = group_ || used_scheduler_ ? &current_sched() : nullptr;
  std::optional<se::async_scheduler::pump_owner_scope> token;
  if (sched) {
    try {
      token.emplace(*sched); // the document's group's token: nothing pumps it meanwhile
    } catch (const std::exception &) {
      return "its programs' scheduler is being pumped";
    }
    for (const se::process_info &p : sched->list_processes())
      if (mine(p)) {
        pids.push_back(p.pid);
        scopes.push_back(absolute(p.scope));
      }
  }
  // Frozen at this step boundary, all of them, and thawed again on any refusal below.
  std::vector<int> frozen;
  const auto thaw = [&] {
    for (const int pid : frozen)
      sched->thaw(pid);
    frozen.clear();
  };
  for (const int pid : pids) {
    if (!sched->freeze(pid)) {
      thaw();
      return "pid " + std::to_string(pid) + " could not be frozen";
    }
    frozen.push_back(pid);
  }
  // SH17d-7c a stream it holds here (a camera's, a call's) keeps its descriptor in its state, and
  // its producer here: a move does not carry one yet.
  if (const std::vector<std::string> open = scope_streams(&doc_scope_, sub); !open.empty()) {
    thaw();
    return "it has " + std::to_string(open.size()) + (open.size() == 1 ? " stream" : " streams") +
           " open (" + open.front() + "), which a move does not carry yet";
  }
  // Its state crosses as its nodes' values: data on one (state-data-set's) waits (5.6).
  if (cvc::state *top = root.findDescendant(sub))
    if (std::string why = move_state_refusal(*top); !why.empty()) {
      thaw();
      return why;
    }
  // Its keys: everything under its scope (its channels, its nested mounts'), and its residents'
  // tick channels (runtime channels, never scoped).
  std::vector<std::string> keys{sub};
  for (const auto &[s, t] : mount_ticks_)
    if (path_under(s, sub) && !t.channel.empty())
      keys.push_back(t.channel);
  std::string bytes;
  se::family_check check;
  if (sched) {
    const std::string at = std::string("__ari_move") + cvc::state::SEPARATOR + std::to_string(m.id);
    try {
      root.removeChild("__ari_move");
    } catch (const std::exception &) {
    }
    se::family_options opts;
    opts.key_roots = keys;
    try {
      check = sched->snapshot_family(pids, root(at), opts);
      if (check.ok())
        bytes = encode_move_snapshot(root(at));
    } catch (const std::exception &e) {
      check.what = se::move_refusal::unwritable;
      check.message = std::string("snapshot: ") + e.what();
    }
    try {
      root.removeChild("__ari_move");
    } catch (const std::exception &) {
    }
    if (!check.ok()) {
      thaw();
      return check.message;
    }
    if (bytes.size() > kMoveBytesMax) {
      thaw();
      return "its programs' state is " + std::to_string(bytes.size() >> 20) + " MiB, past " +
             std::to_string(kMoveBytesMax >> 20);
    }
  }
  // Its state first: the replica, with the subtree's snapshot.
  m.replica = std::make_unique<SandboxReplica>(app, m.process, sub);
  feed_move_replica(sub, slot);
  if (!m.replica->open()) {
    m.replica.reset();
    thaw();
    return "its process went";
  }
  m.link = std::make_unique<ProgramLink>();
  m.link->process = m.process;
  m.link->open = true;
  send_budgets(*m.link, sub);
  // What each member is, so its process keeps it as the shell kept it.
  std::vector<se::value_t> manifest;
  for (std::size_t i = 0; i < pids.size(); ++i) {
    const int pid = pids[i];
    std::vector<std::pair<std::string, se::value_t>> f{
        {"pid", se::value_t(static_cast<std::int64_t>(pid))}};
    std::string scope = scopes[i];
    for (const auto &[s, t] : mount_ticks_)
      if (t.resident.pid == pid && path_under(s, sub)) {
        scope = s;
        f.emplace_back("kind", se::value_t("tick"));
        f.emplace_back("channel", se::value_t(t.channel));
        f.emplace_back("body", se::value_t(t.body));
        f.emplace_back("prelude", se::value_t(t.functions));
        f.emplace_back("max_step_time", se::value_t(resident_max_step_time(root)));
      }
    if (const auto a = live_actions_.find(pid); a != live_actions_.end() && a->second) {
      // A started program: its end reaches whoever waits for it, by its start id there.
      const ActionContext &ac = *a->second;
      scope = ac.scope;
      const std::int64_t id = ++m.link->starts;
      m.link->pending[id] = ProgramLink::Pending{"action", ac.scope, ac.script, ac.done};
      f.emplace_back("kind", se::value_t("action"));
      f.emplace_back("id", se::value_t(id));
      f.emplace_back("lock_timeout", se::value_t(action_lock_timeout(root)));
    }
    if (f.size() == 1)
      f.emplace_back("kind", se::value_t("child"));
    f.emplace_back("scope", se::value_t(scope));
    describe_scope(*m.link, scope);
    manifest.push_back(se::make_dict(std::move(f)));
  }
  describe_scope(*m.link, sub);
  // The snapshot in parts, the manifest with the last.
  const std::size_t parts =
      std::max<std::size_t>(1, (bytes.size() + kMovePartBytes - 1) / kMovePartBytes);
  for (std::size_t i = 0; i < parts; ++i) {
    const std::size_t from = i * kMovePartBytes;
    std::vector<std::pair<std::string, se::value_t>> f{
        {"k", se::value_t("adopt")},
        {"id", se::value_t(m.id)},
        {"part", se::value_t(static_cast<std::int64_t>(i))},
        {"parts", se::value_t(static_cast<std::int64_t>(parts))},
        {"bytes", se::value_t(se::bytes_value{
                      from < bytes.size() ? bytes.substr(from, kMovePartBytes) : std::string()})}};
    if (i + 1 == parts)
      f.emplace_back("manifest", se::make_list(std::move(manifest)));
    link_send(*m.link, se::make_dict(std::move(f)));
  }
  for (const int pid : pids)
    if (const std::optional<se::process_info> p = sched->get_process_info(pid);
        p && p->waiting_on && p->waiting_on->rfind("msg ", 0) == 0)
      m.parked[pid] = *p->waiting_on;
  m.pids = std::move(pids);
  m.key_roots = std::move(keys);
  m.carried = std::move(check.carried);
  m.phase = MoveOut::Phase::sent;
  m.since = std::chrono::steady_clock::now();
  return std::string();
}

// Its process restored the family, frozen: the shell's copies go, the application is routed there
// (its replica, its link), and its family runs there from now.
void Runtime::Impl::finish_move(const std::string &sub, MountSlot &slot) {
  namespace se = cvc::state_exec;
  MoveOut &m = *slot.move;
  const std::string place = "sandbox:" + sub;
  // A (kill pid) for one of its old pids reaches it there (MC.8).
  set_moved_place(
      app, place,
      [p = std::weak_ptr<SandboxProcess>(m.process)](int pid, const se::control_cmd &c) {
        const std::shared_ptr<SandboxProcess> to = p.lock();
        return c.what == se::control_cmd::kind::kill && to &&
               to->send(se::make_dict({{"k", se::value_t("kill")},
                                       {"pid", se::value_t(static_cast<std::int64_t>(pid))}}));
      });
  if (!m.pids.empty()) {
    se::async_scheduler &sched = current_sched();
    const std::set<int> family(m.pids.begin(), m.pids.end());
    sched.moved_away(m.pids, place);
    // Its bookkeeping here: an action's caller now waits on its end there (the link's pending), a
    // resident is its process's to restart, a child its process's to reap.
    for (auto it = live_actions_.begin(); it != live_actions_.end();) {
      ActionContext &ac = *it->second;
      std::erase_if(ac.children, [&](int pid) { return family.count(pid) != 0; });
      if (family.count(it->first) || (ac.ended && ac.children.empty()))
        it = live_actions_.erase(it);
      else
        ++it;
    }
    for (auto &[s, t] : mount_ticks_)
      if (path_under(s, sub) && family.count(t.resident.pid)) {
        t.resident = Resident{};
        t.resident.remote = true;
        t.resident.started = drains_;
      }
    std::erase_if(spawned_children_, [&](int pid) { return family.count(pid) != 0; });
    for (const int pid : m.pids) {
      try {
        sched.kill(pid);
        sched.reap(pid);
      } catch (const std::exception &) {
      }
    }
    // What was sent on its keys since the snapshot goes on after it.
    for (const se::family_messages &fm : sched.take_pending_messages(m.key_roots, m.carried))
      for (const se::value_t &v : fm.messages) {
        try {
          link_send(*m.link, se::make_dict({{"k", se::value_t("post")},
                                            {"key", se::value_t(fm.key)},
                                            {"value", se::value_t(se::bytes_value{
                                                          se::encode_cbor(v, cbor_symbols())})}}));
        } catch (const std::exception &e) {
          warn_once("ari: '" + slot.as + "' moved: a message on '" + fm.key +
                    "' did not cross: " + e.what());
        }
      }
  }
  slot.process = m.process;
  slot.processes = m.processes;
  slot.replica = std::move(m.replica);
  slot.link = std::move(m.link);
  slot.own_process = true;
  cvc::ariadne::stream::stream_registry::for_app(app).set_process_scope(sub, true); // SH17d-7c
  route_decodes(slot); // SH17d what it binds from now on is decoded there
  slot.responding = true;
  note_confinement(sub, slot); // in process it was not badged
  {
    std::lock_guard<std::mutex> lock(remote_->m);
    remote_->apps[sub].process = slot.process;
  }
  link_send(*slot.link, se::make_dict({{"k", se::value_t("thaw")}, {"id", se::value_t(m.id)}}));
  std::vector<QueuedAction> held = std::move(m.held);
  slot.move.reset();
  publish_mount_status(slot);
  for (const QueuedAction &a : held) // started there now
    submit_action(a);
}

// The move ends without moving it: its family runs on here as it was, and whatever waited for the
// move is started here.
void Runtime::Impl::roll_back_move(const std::string &sub, MountSlot &slot, std::string why) {
  MoveOut &m = *slot.move;
  if (m.phase == MoveOut::Phase::sent && (group_ || used_scheduler_)) {
    cvc::state_exec::async_scheduler &sched = current_sched();
    for (const int pid : m.pids)
      sched.thaw(pid);
  }
  if (m.process)
    m.process->kill("closed: its move was rolled back");
  if (m.by_setting)
    slot.move_given_up = true;
  std::vector<QueuedAction> held = std::move(m.held);
  slot.move.reset();
  const std::string text = slot.name + " was not moved to its own process: " + why;
  warn_once("ari: " + text);
  cvc::notification n;
  n.text = text;
  n.level = 1;
  n.path = sub;
  n.source = notify_source(slot.parent_scope);
  cvc::notify(app, std::move(n));
  for (const QueuedAction &a : held)
    submit_action(a);
}

// A try made void after its snapshot went (restart_move's caller says why): its family runs on
// here, and a new process takes the next try, within the same second as the first.
void Runtime::Impl::restart_move(const std::string &sub, MountSlot &slot, std::string why) {
  MoveOut &m = *slot.move;
  if (std::chrono::steady_clock::now() - m.first >=
      std::chrono::duration<double>(kMoveTrySeconds)) {
    roll_back_move(sub, slot, std::move(why));
    return;
  }
  for (const int pid : m.pids)
    current_sched().thaw(pid);
  m.process->kill("closed: its move is tried again");
  const bool by_setting = m.by_setting;
  const auto first = m.first;
  std::vector<QueuedAction> held = std::move(m.held);
  slot.move.reset();
  begin_move(sub, slot, by_setting);
  if (slot.move) {
    slot.move->first = first;
    slot.move->why = std::move(why);
  }
  for (const QueuedAction &a : held) // the family runs here meanwhile
    submit_action(a);
}

// One pass: read every slot's entries, close what went or changed (and return), else open what is
// new and parse again what changed on disk. True when anything changed: the caller plans the
// windows menu again, which finds the slots of the mounts just opened, and calls again.
bool Runtime::Impl::reconcile_mounts_once() {
  struct Want {
    const Widget *w;
    std::string key, scope, as, uri, sub;
    std::vector<std::pair<std::string, std::string>> args;
    bool catalog = false; // 4.12 <entry>.catalog: the slot's document says it is its catalog's
    bool has_grants = false, has_argv = false; // ARIADNE_SHELL.md 4.5, 4.6
    std::vector<std::string> grants, argv;
  };
  std::vector<Want> want;
  std::set<std::string> wanted;
  std::string doc_key;
  cvc::state &tree = cvc::state::instance(app);
  for (const auto &[w, scope] : mounts_widgets_) {
    if (w->bind.empty())
      continue;
    const std::string key = resolve_at(scope, w->bind);
    if (doc_key.empty() && scope == prefix)
      doc_key = key;
    cvc::state *node = nullptr;
    std::vector<std::string> children;
    try {
      node = tree.findDescendant(key);
      if (node)
        children = node->childNames();
    } catch (const std::exception &) {
      continue;
    }
    for (const std::string &as : children) {
      const std::string entry = key + cvc::state::SEPARATOR + as;
      const std::string uri = read_string(app, entry + cvc::state::SEPARATOR + "uri");
      if (uri.empty())
        continue; // not an entry (yet)
      if (!clean_mount_id(as)) {
        warn_once("ari: mounts: entry '" + as + "' under " + key +
                  " is not an id ([A-Za-z0-9_], not starting with a digit) — not mounted");
        continue;
      }
      Want x{w, key, scope, as, uri, resolve_bind(scope, "includes." + as), {}};
      x.catalog = to_bool_int(read_string(app, entry + cvc::state::SEPARATOR + "catalog"), 0) != 0;
      try {
        if (cvc::state *args = tree.findDescendant(entry + cvc::state::SEPARATOR + "args"))
          for (const std::string &a : args->childNames())
            x.args.emplace_back(a, read_string(app, entry + cvc::state::SEPARATOR + "args" +
                                                        cvc::state::SEPARATOR + a));
      } catch (const std::exception &) {
      }
      // Its own grants (picked from the slot's) and its argv, when it names them.
      x.grants = entry_list(app, entry + cvc::state::SEPARATOR + "grants", x.has_grants, true);
      x.argv = entry_list(app, entry + cvc::state::SEPARATOR + "argv", x.has_argv, false);
      if (!wanted.insert(x.sub).second) {
        warn_once("ari: two mounts: slots mount '" + as + "' in one scope — the first is kept");
        continue;
      }
      want.push_back(std::move(x));
    }
  }
  doc_slot_->set(doc_key);
  // Close the mounts whose entry went, or whose document or args changed, deepest first. One whose
  // catalog flag changed closes too, its state kept, when that changes its principal: it opens
  // again as the new one (4.12). When it does not (catalog: lists it as well), it runs on.
  std::vector<std::pair<std::string, bool>> closing; // sub-prefix, a different document there
  for (auto &[sub, slot] : mount_slots_) {
    const auto x =
        std::find_if(want.begin(), want.end(), [&](const Want &v) { return v.sub == sub; });
    if (x == want.end() || x->key != slot.slot_key) {
      closing.emplace_back(sub, false);
    } else if (x->uri != slot.uri || x->args != slot.args || x->has_argv != slot.has_argv ||
               x->argv != slot.argv) { // another command line: its state: and init: as at a new run
      closing.emplace_back(sub, true);
    } else if (x->has_grants != slot.has_grants || x->grants != slot.grants) {
      closing.emplace_back(sub, false); // other grants: opened again with them, resumed
    } else if (asks_answered(sub, slot)) {
      closing.emplace_back(sub, false); // 4.5 the user allowed what it asked for: again, resumed
    } else if (sheet_answered(sub, slot)) {
      closing.emplace_back(sub, false); // 4.12 (SH14) the sheet answered: opened again with that
    } else if (x->catalog != slot.catalog) {
      if (mount_principal(*x->w, slot.parent_scope, slot.uri, slot.canonical, x->catalog) !=
          slot.principal)
        closing.emplace_back(sub, false);
      else
        slot.catalog = x->catalog;
    }
  }
  if (!closing.empty()) {
    std::sort(closing.begin(), closing.end(),
              [](const auto &a, const auto &b) { return a.first.size() > b.first.size(); });
    for (const auto &[sub, different] : closing)
      close_mount(sub, different);
    return true;
  }
  bool changed = false;
  for (const Want &x : want) {
    const auto it = mount_slots_.find(x.sub);
    if (it == mount_slots_.end()) {
      MountSlot slot;
      slot.slot_key = x.key;
      slot.parent_scope = x.scope;
      slot.as = x.as;
      slot.uri = x.uri;
      slot.args = x.args;
      slot.catalog = x.catalog;
      slot.has_grants = x.has_grants;
      slot.grants = x.grants;
      slot.has_argv = x.has_argv;
      slot.argv = x.argv;
      // ARIADNE_SHELL_SH17.md 4.2 what an application mounts as it opens was asked for with it.
      const MountSlot *const in = slot_around(x.scope);
      slot.asked = in && !in->drawn ? in->asked : ++mounts_asked_;
      MountSlot &s = mount_slots_.emplace(x.sub, std::move(slot)).first->second;
      open_or_start(s, *x.w); // ARIADNE_SHELL_SH17.md 4.2 (SH17a) its own process first
      changed = true;
      continue;
    }
    MountSlot &s = it->second;
    if (s.pending && !s.wrapper) { // 4.12 (SH13) a link being fetched: has it landed?
      open_or_start(s, *x.w);
      changed = changed || !s.pending;
      continue;
    }
    // ARIADNE_SHELL_SH17.md 4.2 (SH17a) its sandbox process starting: has it answered?
    if (s.awaiting_hello) {
      open_or_start(s, *x.w);
      changed = changed || s.wrapper || !s.stopped.empty();
      continue;
    }
    if (s.stale && s.wrapper) {
      // 4.2 Caching: parsed again only now that a file changed. Its nested slots close first
      // (they live in the old tree) and reopen from the new one.
      s.stale = false;
      bool nested = false;
      for (const auto &[sub, o] : mount_slots_)
        nested = nested || (sub != x.sub && path_under(sub, x.sub));
      if (nested) {
        for (auto n = mount_slots_.begin(); n != mount_slots_.end();) {
          if (n->first != x.sub && path_under(n->first, x.sub)) {
            const std::string sub = n->first;
            close_mount(sub, false);
            n = mount_slots_.lower_bound(sub);
          } else {
            ++n;
          }
        }
        mount_slots_.at(x.sub).stale = true; // parsed at the next pass, with the plan made again
        return true;
      }
      const MountsSpec none{}; // a slot without a spec (a local, so no static state)
      const MountRequest rq = mount_request(s, x.w->mounts ? *x.w->mounts : none);
      MountResult r;
      try {
        r = mount_loader_ ? mount_loader_(rq) : MountResult{};
      } catch (const std::exception &e) {
        r.error = e.what();
      }
      s.stamps = r.source_stamps.empty() ? s.stamps : r.source_stamps;
      if (!r.ok) { // a file caught mid-edit: the running mount stays as it was
        warn_once("ari: mount '" + s.as + "' was not reloaded: " + r.error);
        continue;
      }
      s.sources = std::move(r.sources);
      s.canonical = r.canonical;
      s.wrapper = std::make_unique<Widget>(std::move(r.wrapper));
      if (!s.wrapper->app_name.empty())
        s.name = s.wrapper->app_name;
      // 4.5, 4.6 what it holds now, and its command line as the new text has it; its origins also
      // where the net host reads them (4.12), for the programs built from now on.
      s.net_origins = held_origins(*s.wrapper, s.principal);
      if (ScopePrincipal who = scope_principal(app, x.sub); who.net_origins != s.net_origins) {
        who.net_origins = s.net_origins;
        if (const std::string why = set_scope_principal(app, x.sub, std::move(who)); !why.empty())
          warn_once("ari: mount '" + s.as + "' keeps the origins it had: " + why);
      }
      s.tests = std::move(r.tests);
      s.test_inputs = std::move(r.test_inputs);
      publish_mount_status(s);
      publish_command_line(x.sub, *s.wrapper);
      note_mount_base(x.sub, s.wrapper->base_dir);
      if (s.wrapper->mount_scene && !s.wrapper->mount_scene->data.empty())
        bind_mount_data(x.sub, *s.wrapper->mount_scene); // its data: as it is now
      mount_instances_.clear();
      // Its on_tick: resident stays when its program is the same (drop_mount_ticks compares).
      drop_mount_ticks();
      if (!s.wrapper->tick_script.empty())
        ensure_mount_tick(x.sub, *s.wrapper);
      const std::string fns = s.wrapper->functions ? s.wrapper->functions->prelude : "";
      if (!fns.empty())
        mount_functions[x.sub] = fns;
      changed = true;
      continue;
    }
    if (s.wrapper)
      apply_mount_budget(s); // its entry's budget.* may have changed
    if (s.wrapper && !s.own_process) // ARIADNE_SHELL_SH17.md 4.14 (SH17f) the setting turned on
      move_if_wanted(x.sub, s, *x.w);
  }
  return changed;
}

void Runtime::Impl::reconcile_mounts() {
  if (mounts_widgets_.empty() && mount_slots_.empty())
    return;
  watch_sandboxes(); // ARIADNE_SHELL_SH17.md 4.8 (SH17a) what their processes did since
  // A pass per level of nesting: a mount opened in one pass has its own slots found by the plan
  // made after it. Bounded; what is left waits for the next frame.
  for (int pass = 0; pass < 8; ++pass) {
    if (!reconcile_mounts_once())
      break;
    plan_windows_menu();
  }
}

// ── asks and grants: what a mount holds, its input, signals and command line ────────────────────
// (docs/roadmap/ARIADNE_SHELL.md 4.5, 4.6)

const MountGrants *Runtime::Impl::grants_of(const std::string &sub) const {
  const MountGrants *base = base_grants_of(sub);
  if (const auto w = withdrawn_.find(sub);
      base && w != withdrawn_.end() && w->second.base == base && w->second.grants)
    return w->second.grants.get(); // 4.5 less what the user withdrew
  return base;
}

const MountGrants *Runtime::Impl::base_grants_of(const std::string &sub) const {
  if (const auto s = mount_slots_.find(sub); s != mount_slots_.end()) {
    const Widget *w = s->second.wrapper.get();
    return !w ? nullptr : w->grants ? w->grants.get() : &default_mount_grants_;
  }
  if (const auto l = load_grants_.find(sub); l != load_grants_.end())
    return l->second ? l->second.get() : &default_mount_grants_;
  return nullptr;
}

std::string Runtime::Impl::app_of(const std::string &scope) const {
  std::string best;
  for (const auto &[sub, slot] : mount_slots_)
    if (slot.wrapper && sub.size() > best.size() && path_under(scope, sub))
      best = sub;
  for (const auto &[sub, g] : load_grants_)
    if (sub.size() > best.size() && path_under(scope, sub))
      best = sub;
  return best;
}

bool Runtime::Impl::unregistered_load(const std::string &scope) const {
  const std::string sub = app_of(scope);
  return mount_depth(scope, prefix) != (sub.empty() ? 0 : mount_depth(sub, prefix));
}

std::shared_ptr<const std::set<std::string>>
Runtime::Impl::held_at(const std::string &scope) const {
  const std::string sub = app_of(scope);
  if (sub.empty())
    return nullptr;
  const MountGrants *g = grants_of(sub);
  std::set<std::string> held = g ? g->held : std::set<std::string>{};
  if (held.count(kRequestOpen) && request_slot(sub).empty()) // no slot around to open one in
    held.erase(kRequestOpen);
  return std::make_shared<const std::set<std::string>>(std::move(held));
}

// ── what a document adds to the one that loads it; asking the user; withdrawing ─────────────────
// (docs/roadmap/ARIADNE_SHELL.md 4.5, 4.7, 4.8)

namespace {
// A grant token in the words the user decides on (grants.h's table).
std::string token_words(const std::string &token) {
  for (const GrantToken &t : grant_tokens())
    if (token == t.name)
      return t.words;
  return token;
}

// A comma-separated list of tokens, as the answers keep them, and back.
std::set<std::string> token_set(const std::string &list) {
  std::set<std::string> out;
  std::size_t at = 0;
  while (at <= list.size()) {
    std::size_t comma = list.find(',', at);
    if (comma == std::string::npos)
      comma = list.size();
    if (comma > at)
      out.insert(list.substr(at, comma - at));
    at = comma + 1;
  }
  return out;
}
std::string token_list(const std::set<std::string> &tokens) {
  std::string out;
  for (const std::string &t : tokens)
    out += (out.empty() ? "" : ",") + t;
  return out;
}

// The viewport the loader puts in a mount's scene window (loader.cpp scene_window): the shell's
// `scene` right-click menu over the application's scene.
bool is_scene_view(const Widget &w) {
  if (w.kind != Kind::Custom || w.custom_type != "viewport")
    return false;
  for (const auto &e : w.props.entries)
    if (e.first == "scene_window")
      return true;
  return false;
}
} // namespace

std::string Runtime::Impl::contributor_name(const WindowsMenuPlan::Contributor &c) const {
  if (const auto n = mount_names.find(c.scope); n != mount_names.end() && !n->second.empty())
    return n->second;
  if (const auto s = mount_slots_.find(c.scope); s != mount_slots_.end() && !s->second.name.empty())
    return s->second.name;
  return !c.mount->app_name.empty() ? c.mount->app_name : c.scope.substr(c.scope.rfind('.') + 1);
}

bool Runtime::Impl::contributes_now(const std::string &scope, const char *token) const {
  return app_running(scope) && grant_holds(scope, token);
}

std::vector<Runtime::Impl::Contribution>
Runtime::Impl::menu_contributions(const std::string &title, const std::string &id) const {
  std::vector<Contribution> out;
  const std::string &here = current_prefix();
  const auto add = [&](const Contributions *c, const std::string &scope, const FunctionScope *fns,
                       const std::string &name) {
    if (c)
      for (const ContributedMenu &m : c->menus)
        if (m.name == title || (!id.empty() && is_menu_id(m.name) && m.name == id))
          out.push_back({&m.items, scope, fns, name});
  };
  if (here == prefix) // alone, what the document contributes joins its own menus
    add(root.contributes.get(), std::string(), nullptr, std::string());
  for (const WindowsMenuPlan::Contributor &c : windows_menu.contributors)
    if (c.parent_scope == here && contributes_now(c.scope, "extend.menubar"))
      add(c.mount->contributes.get(), c.scope, c.mount->functions.get(), contributor_name(c));
  return out;
}

std::vector<Runtime::Impl::Contribution>
Runtime::Impl::context_contributions(const Widget &w, ContextMenuOver over) const {
  std::vector<Contribution> out;
  // The main view's menu is the shell's `scene` menu over the document's own scene (the front
  // application's is SH6's); any other takes items only when it has an id.
  const std::string id = over == ContextMenuOver::Main ? std::string("scene") : w.context_menu_id;
  if (id.empty())
    return out;
  const std::string &here = current_prefix();
  const auto add = [&](const Contributions *c, const std::string &scope, const FunctionScope *fns,
                       const std::string &name) {
    if (c)
      for (const ContributedMenu &m : c->context_menus)
        if (m.name == id)
          out.push_back({&m.items, scope, fns, name});
  };
  if (here == prefix) // alone, its own menus take what it contributes
    add(root.contributes.get(), std::string(), nullptr, std::string());
  if (over == ContextMenuOver::Main)
    return out;
  // `scene` is over an application's scene: its scene window takes what that application adds.
  // Any other id takes what the documents loaded here add.
  const bool scene = id == "scene";
  if (scene && !is_scene_view(w))
    return out;
  for (const WindowsMenuPlan::Contributor &c : windows_menu.contributors)
    if ((scene ? c.scope == here : c.parent_scope == here) &&
        contributes_now(c.scope, "extend.context_menu"))
      add(c.mount->contributes.get(), c.scope, c.mount->functions.get(), contributor_name(c));
  return out;
}

bool Runtime::Impl::context_menu_shown(const Widget &w, ContextMenuOver over) const {
  if (w.context_menu && !w.context_items.empty())
    return true;
  if (!w.context_menu && over != ContextMenuOver::Main)
    return false;
  return !context_contributions(w, over).empty();
}

void Runtime::Impl::emit_contributions(std::vector<Contribution> parts, bool after_items) {
  for (std::size_t k = parts.size(); k-- > 0;)
    push_then([this, part = std::move(parts[k]), rule = after_items || k > 0, k] {
      Backend &b = *backend;
      b.push_id(("##contributed." + part.scope + "." + std::to_string(k)).c_str());
      if (rule)
        b.separator();
      if (!part.name.empty()) { // who added it: an application never passes its item off as the
        b.begin_disabled();     // parent's
        b.menu_item_action(part.name.c_str());
        b.end_disabled();
      }
      const PushedScope in = push_scope(part.scope, part.functions);
      emit_path.push_back(kContribPath + k);
      push_then([this, in] {
        emit_path.pop_back();
        pop_scope(in);
        backend->pop_id();
      });
      WalkFrame items;
      items.op = WalkFrame::Op::Children;
      items.list = part.items;
      walk_.push_back(std::move(items));
    });
}

bool Runtime::Impl::parent_has_menu(const std::string &parent, const std::string &title,
                                    const std::string &id) const {
  if (parent == prefix)
    return windows_menu.has_menubar &&
           (root_bar_menus_.count(title) != 0 || (!id.empty() && root_bar_menu_ids_.count(id)) ||
            std::any_of(root_contributed_menus_.begin(), root_contributed_menus_.end(),
                        [&](const Widget &m) { return m.label == title; }));
  for (const WindowsMenuPlan::App &p : frame_apps)
    if (p.scope == parent && p.bar)
      for (const Widget &c : p.bar->children)
        if (c.kind == Kind::Menu && (c.label == title || (!id.empty() && c.id == id)))
          return true;
  return false;
}

std::vector<const Widget *> Runtime::Impl::own_menus_for(const WindowsMenuPlan::App &a) const {
  std::vector<const Widget *> out;
  const auto own = own_contributed_menus_.find(a.scope);
  if (own == own_contributed_menus_.end())
    return out;
  const bool extend = grant_holds(a.scope, "extend.menubar");
  for (const Widget &m : own->second)
    if (!extend || !parent_has_menu(a.parent_scope, m.id.empty() ? m.label : std::string(), m.id))
      out.push_back(&m);
  return out;
}

void Runtime::Impl::push_menus(const std::vector<const Widget *> &menus) {
  for (std::size_t k = menus.size(); k-- > 0;)
    push_then([this, k, m = menus[k]] {
      emit_path.push_back(kContribPath + k);
      push_then([this] { emit_path.pop_back(); });
      begin_emit(*m);
    });
}

void Runtime::Impl::emit_root_contributed_menus() {
  if (contributed_menus_drawn)
    return;
  contributed_menus_drawn = true;
  std::vector<const Widget *> menus;
  for (const Widget &m : root_contributed_menus_)
    menus.push_back(&m);
  push_menus(menus);
}

std::string Runtime::Impl::grants_key(const std::string &sub) const {
  const std::string key = app_key(cvc::state_exec::process_scope(sub, prefix));
  return "ariadne.grants." + (key.empty() ? std::string("app") : key);
}

Runtime::Impl::Answers Runtime::Impl::answers(const std::string &sub) const {
  const std::string at = resolve_bind(prefix, grants_key(sub)) + cvc::state::SEPARATOR;
  Answers a;
  a.allowed = token_set(read_string(app, at + "allowed"));
  a.denied = token_set(read_string(app, at + "denied"));
  return a;
}

void Runtime::Impl::answer(const std::string &sub, const std::vector<std::string> &tokens,
                           bool allow) {
  if (tokens.empty())
    return;
  Answers a = answers(sub);
  for (const std::string &t : tokens) {
    (allow ? a.allowed : a.denied).insert(t);
    (allow ? a.denied : a.allowed).erase(t);
  }
  const std::string at = resolve_bind(prefix, grants_key(sub)) + cvc::state::SEPARATOR;
  try {
    write<std::string>(app, at + "allowed", token_list(a.allowed));
    write<std::string>(app, at + "denied", token_list(a.denied));
  } catch (const std::exception &) {
  }
}

GrantSet Runtime::Impl::slot_grant_set(const MountSlot &slot, const MountsSpec &spec) const {
  GrantSet g = spec.grants ? *spec.grants : default_grant_set();
  if (slot.has_grants)
    g = pick_tokens(std::move(g), slot.grants);
  return g;
}

bool Runtime::Impl::asks_answered(const std::string &sub, const MountSlot &slot) const {
  if (slot.asked_tokens.empty())
    return false;
  const Answers a = answers(sub);
  for (const std::string &t : a.allowed)
    if (slot.asked_tokens.count(t) && !slot.opened_allowed.count(t))
      return true;   // allowed since it opened: opened again with it
  if (!slot.wrapper) // held back: an answer to what it waits for settles it, either way
    for (const std::string &t : slot.waiting)
      if (a.allowed.count(t) || a.denied.count(t))
        return true;
  return false;
}

void Runtime::Impl::refresh_withdrawals() {
  std::map<std::string, Withdrawn> next;
  std::vector<std::string> changed;
  const auto visit = [&](const std::string &sub, const std::shared_ptr<const MountGrants> &keep) {
    const MountGrants *base = keep ? keep.get() : &default_mount_grants_;
    std::set<std::string> off;
    for (const std::string &t : answers(sub).denied)
      if (base->holds(t))
        off.insert(t);
    const auto was = withdrawn_.find(sub);
    const bool same =
        was != withdrawn_.end() ? was->second.base == base && was->second.off == off : off.empty();
    if (!same)
      changed.push_back(sub);
    if (off.empty())
      return;
    if (same) {
      next.emplace(sub, std::move(was->second));
      return;
    }
    Withdrawn w;
    w.grants = std::make_shared<const MountGrants>(withdraw_tokens(*base, off));
    w.off = std::move(off);
    w.keep = keep;
    w.base = base;
    next.emplace(sub, std::move(w));
  };
  for (const auto &[sub, slot] : mount_slots_)
    if (slot.wrapper)
      visit(sub, slot.wrapper->grants);
  for (const auto &[sub, g] : load_grants_)
    visit(sub, g);
  withdrawn_ = std::move(next);
  for (const std::string &sub : changed) {
    // Its on_tick: starts again, so its (has? ...) answers as it holds now (a program started from
    // now on reads the new grants as it starts; one already running keeps what it started with).
    if (const auto t = mount_ticks_.find(sub); t != mount_ticks_.end()) {
      stop_resident(t->second.resident);
      mount_ticks_.erase(t);
    }
    const auto s = mount_slots_.find(sub);
    if (s == mount_slots_.end() || !s->second.wrapper)
      continue;
    // 4.12 the origins the net host lets it reach, and what its slot's document shows.
    const MountGrants *g = grants_of(sub);
    const std::vector<std::string> origins =
        g && g->holds("net.origin") ? s->second.net_origins : std::vector<std::string>{};
    if (ScopePrincipal who = scope_principal(app, sub); who.net_origins != origins) {
      who.net_origins = origins;
      if (const std::string why = set_scope_principal(app, sub, std::move(who)); !why.empty())
        warn_once("ari: mount '" + s->second.as + "' keeps the origins it had: " + why);
    }
    publish_mount_status(s->second);
  }
}

void Runtime::Impl::sync_settings_holes(const std::string &parent, const std::string &sub) {
  std::vector<SettingsHole> want;
  const auto shared = shares_of_.find(parent);
  if (shared != shares_of_.end() && shared->second)
    if (const MountGrants *g = grants_of(sub))
      for (const auto &[name, key] : shared->second->settings)
        if (g->reaches_setting(name))
          want.push_back({name, resolve_bind(parent, key), g->writes_setting(name)});
  const auto have = settings_holes_.find(sub);
  if (have == settings_holes_.end() ? want.empty() : have->second == want)
    return;
  // Planted afresh: what it reached before is cut first, so a hole it no longer holds is a plain
  // local node again (as a load:'s link: holes are, §7.4).
  cvc::state &tree = cvc::state::instance(app);
  if (have != settings_holes_.end())
    for (const SettingsHole &h : have->second) {
      try {
        if (cvc::state *n = tree.findDescendant(resolve_bind(sub, "host.settings." + h.name)))
          n->clearLink();
      } catch (const std::exception &) {
      }
    }
  for (const SettingsHole &h : want) {
    try {
      cvc::state &node = tree(resolve_bind(sub, "host.settings." + h.name));
      node.linkTo(h.target, cvc::state::link_mode::transparent);
      node.setLinkWritable(h.writable); // access.settings writes the parent's key; .read cannot
    } catch (const std::exception &) {
    }
  }
  if (want.empty())
    settings_holes_.erase(sub);
  else
    settings_holes_[sub] = std::move(want);
}

void Runtime::Impl::clear_settings_holes(const std::string &under) {
  cvc::state &tree = cvc::state::instance(app);
  for (auto e = settings_holes_.begin(); e != settings_holes_.end();) {
    if (!under.empty() && !path_under(e->first, under)) {
      ++e;
      continue;
    }
    for (const SettingsHole &h : e->second) {
      try {
        if (cvc::state *n = tree.findDescendant(resolve_bind(e->first, "host.settings." + h.name)))
          n->clearLink();
      } catch (const std::exception &) {
      }
    }
    e = settings_holes_.erase(e);
  }
}

// 4.5 the dialog that puts what a slot asks the user for to them, one application at a time: its
// name, each token in words, Allow, Deny and Remember (kept under its answers, which SH16 saves).
void Runtime::Impl::emit_ask_window() {
  for (const auto &[sub, slot] : mount_slots_) {
    if (slot.opening) // 4.12 (SH14) its slot's opening: puts what it asks for on the sheet
      continue;
    if (slot.asking.empty() || (!slot.wrapper && slot.waiting.empty()))
      continue;
    const Answers ans = answers(sub);
    std::vector<std::string> pending;
    for (const std::string &t : slot.asking)
      if (!ans.allowed.count(t) && !ans.denied.count(t))
        pending.push_back(t);
    if (pending.empty())
      continue;
    std::vector<Widget> kids;
    kids.push_back(text(slot.name + " asks to:"));
    for (const std::string &t : pending)
      kids.push_back(text("- " + token_words(t)));
    if (!slot.wrapper)
      kids.push_back(text("It does not open without being allowed."));
    kids.push_back(checkbox("Remember", grants_key(sub) + ".remember"));
    Widget row = group({button("Allow", kAppEvent + std::string("ask-allow:") + sub),
                        button("Deny", kAppEvent + std::string("ask-deny:") + sub)});
    row.layout.kind = LayoutKind::Horizontal;
    kids.push_back(std::move(row));
    Widget w = window(slot.name + " asks", std::move(kids));
    w.id = kAskWindowId;
    raise_ask_for(sub); // SH20 F0 it takes the focus as it opens
    ask_window_ = std::move(w);
    emit(ask_window_);
    ask_shown_ = true;
    return;
  }
  // ARIADNE_SHELL_SH18b.md 3 an application asking to change the main window
  ask_shown_ = emit_look_ask();
  if (!ask_shown_)
    ask_raised_for_.clear();
}

// ARIADNE_SHELL_SH18b.md 3 the question, one application at a time: who asks, the look in words
// and drawn small (a picture through the same cache the main window reads, a colour's or a
// gradient's swatches), whether it waits for the application to leave the main window, Remember
// (its answers', which SH16 saves), Allow and Don't allow.
bool Runtime::Impl::emit_look_ask() {
  std::string sub;
  MainViewGate::LookAsk a;
  MainWindow look;
  bool in_front = false;
  {
    std::lock_guard<std::mutex> lock(view_gate_->m);
    const MainViewGate &g = *view_gate_;
    for (const auto &[s, x] : g.looks)
      if (x.dialog && !x.waiting.empty()) {
        sub = s;
        a = x;
        break;
      }
    if (sub.empty())
      return false;
    look = asked_look(g, a);
  }
  // Its scene in the main view hides the main window (front_scene takes the gate's lock).
  in_front = front_shown() == sub;
  std::string base;
  if (const auto s = mount_slots_.find(sub);
      s != mount_slots_.end() && s->second.source.url.empty() && !s->second.canonical.empty())
    base = std::filesystem::path(s->second.canonical).parent_path().generic_string();
  std::vector<Widget> kids;
  kids.push_back(text(a.name + " asks to change the picture behind your windows"));
  kids.push_back(text("to " + look_words(look, base, a.name)));
  const auto swatch = [](const std::array<float, 3> &c) {
    return with_text_color(text("\xE2\x96\x88\xE2\x96\x88\xE2\x96\x88\xE2\x96\x88"), c[0], c[1],
                           c[2]);
  };
  if (look.show == MainWindowShow::Image && !look.image_src.empty()) {
    Widget p = image_widget(std::string(), look.image_src, 160.0);
    p.media_auth = look.image_auth; // SH18b 9.2: a private file, with the user's sign-in
    kids.push_back(std::move(p));
  } else if (look.show == MainWindowShow::Video && !look.video_src.empty()) {
    Widget v = image_widget(std::string(), look.video_src, 160.0);
    v.media_auth = look.video_auth;
    v.kind = Kind::Video; // its first frame: not playing, no sound, no controls
    v.controls = false;
    v.autoplay = false;
    v.muted = true;
    kids.push_back(std::move(v));
  } else if (look.show == MainWindowShow::Color) {
    kids.push_back(swatch(look.color));
  } else if (look.show == MainWindowShow::Gradient) {
    std::vector<Widget> row;
    for (const auto &c : look.gradient_colors)
      row.push_back(swatch(c));
    Widget g = group(std::move(row));
    g.layout.kind = LayoutKind::Horizontal;
    kids.push_back(std::move(g));
  }
  if (in_front)
    kids.push_back(text("It shows when " + a.name + " leaves the main window."));
  kids.push_back(checkbox("Remember", grants_key(sub) + ".remember"));
  Widget row = group({button("Allow", kAppEvent + std::string("mainwindow-allow:") + sub),
                      button("Don't allow", kAppEvent + std::string("mainwindow-deny:") + sub)});
  row.layout.kind = LayoutKind::Horizontal;
  kids.push_back(std::move(row));
  Widget w = window(a.name + " asks", std::move(kids));
  w.id = kAskWindowId;
  raise_ask_for("look:" + sub); // SH20 F0 it takes the focus as it opens
  ask_window_ = std::move(w);
  emit(ask_window_);
  return true;
}

// 4.5 Permissions...: what the application asked for and what it holds, each a checkbox the user
// unticks to withdraw it (it comes off at the next frame) or ticks to allow it again; one it asked
// for that its slot neither grants nor asks the user for is shown, not offered.
void Runtime::Impl::emit_permissions_window() {
  const std::string open =
      resolve_bind(prefix, std::string("tree.") + kPermissionsWindowId + ".open");
  if (read_bool_or(app, open, 0) == 0)
    return;
  const std::string sub = read_string(app, resolve_bind(prefix, "ariadne.permissions.app"));
  const WindowsMenuPlan::App *a = nullptr;
  for (const WindowsMenuPlan::App &x : frame_apps)
    if (x.scope == sub)
      a = &x;
  std::vector<Widget> kids;
  std::string title = "Permissions";
  if (!a) {
    kids.push_back(text("That application is not open."));
  } else {
    title = a->name + ": Permissions";
    const MountGrants *base = base_grants_of(sub);
    const MountGrants *now = grants_of(sub);
    std::set<std::string> asked, askable;
    if (a->mount)
      for (const HostRequirement &req : a->mount->requirements)
        if (is_grant_token(req.name))
          asked.insert(req.name);
    if (const auto s = mount_slots_.find(sub); s != mount_slots_.end())
      askable = s->second.asked_tokens;
    kids.push_back(text("What " + a->name + " asked for, and what it holds:"));
    const std::span<const GrantToken> tokens = grant_tokens();
    for (std::size_t i = 0; i < tokens.size(); ++i) {
      const std::string name = tokens[i].name;
      const bool held = base && base->holds(name);
      if (!held && !asked.count(name))
        continue;
      const std::string label = std::string(tokens[i].words) + " (" + name + ")";
      const bool offered = asked.count(name) &&
                           (askable.count(name) ||
                            (name == "access.settings.read" && askable.count("access.settings")));
      if (!held && !offered) {
        kids.push_back(text(label + ": asked for, not granted"));
        continue;
      }
      const std::string key = "ariadne.permissions.held." + std::to_string(i);
      const int holds = now && now->holds(name) ? 1 : 0;
      if (read_bool_or(app, resolve_bind(prefix, key), -1) != holds)
        write<int>(app, resolve_bind(prefix, key), holds);
      Widget c = checkbox(label, key);
      // The event says what the click asks for (a click turns over what is shown), so frames drawn
      // before it is handled cannot undo it.
      c.on = kAppEvent + std::string("perm:") + std::to_string(i) + (holds ? ":0:" : ":1:") + sub;
      kids.push_back(std::move(c));
      // ARIADNE_SHELL_SH18b.md 4 its answer to the main window's look, the same leaf the dialog
      // writes: Not allowed refuses its next request, Ask each time asks again.
      if (name == "request.main_window") {
        Widget r = radio("Change the main window", grants_key(sub) + ".main_window",
                         {"Ask each time", "Allowed", "Not allowed"}, "ask");
        r.values = {"ask", "allowed", "denied"};
        kids.push_back(std::move(r));
      }
    }
    // 4.13 (SH16) the same Remember as the asking dialog's: with it, the answers are saved.
    kids.push_back(checkbox("Remember these answers", grants_key(sub) + ".remember"));
  }
  Widget w = window(title, std::move(kids));
  w.id = kPermissionsWindowId;
  w.closable = true;
  permissions_window_ = std::move(w);
  emit(permissions_window_);
}

// ── opening documents from files and the network (docs/roadmap/ARIADNE_SHELL.md 4.12, 4.13) ────
// SH14: a slot with opening: opens a document from a file or a link at once, sandboxed, with its
// badge; the sheet comes first only when it asks for more than the sandbox gives (a token the slot
// puts to the user, a host verb), or when the shell asks before every one. Its settings narrow
// what opens: only the catalog's applications, nothing unsigned. A mounted document holding
// request.open asks its shell to open one, within a second of its own input.

namespace {
// The signature outcomes that name who signed (SH13's aria_signed_name).
bool signed_outcome(const std::string &s) {
  return s == "verified" || s == "retired" || s == "unbound";
}
// The kind a path names by its extension (its query and fragment left out): ari, aria or other.
std::string kind_by_extension(const std::string &uri) {
  std::string path = uri.substr(0, uri.find_first_of("?#"));
  path =
      path.substr(path.find_last_of("/\\") == std::string::npos ? 0 : path.find_last_of("/\\") + 1);
  const std::size_t dot = path.rfind('.');
  std::string ext = dot == std::string::npos ? std::string() : path.substr(dot);
  std::transform(ext.begin(), ext.end(), ext.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return ext == ".ari" ? "ari" : ext == ".aria" ? "aria" : "other";
}
bool is_link(const std::string &uri) {
  const std::string scheme = parse_uri(uri).scheme;
  return scheme == "http" || scheme == "https";
}
// A path on the local disk (no scheme written: parse_uri calls it file).
bool is_local_path(const std::string &uri) { return uri.find("://") == std::string::npos; }
// URI as a request names it: a link or a URI with a scheme as it is, an absolute path as it is, a
// relative one against `base` (a document's directory, or a link's, ending in '/').
std::string request_uri(const std::string &uri, const std::string &base) {
  if (uri.empty() || !is_local_path(uri) || uri.front() == '/' || uri.front() == '\\' ||
      (uri.size() > 1 && uri[1] == ':') || base.empty())
    return uri;
  return base.back() == '/' ? base + uri : base + "/" + uri;
}
std::string size_words(std::uint64_t bytes) {
  if (bytes < 1024)
    return std::to_string(bytes) + " bytes";
  if (bytes < 1024 * 1024)
    return std::to_string((bytes + 1023) / 1024) + " KB";
  return std::to_string((bytes + 1024 * 1024 - 1) / (1024 * 1024)) + " MB";
}
// What a set of files weighs: every file under `root`, else the files themselves.
std::uint64_t files_bytes(const std::string &root, const std::vector<std::string> &files) {
  std::uint64_t n = 0;
  std::error_code ec;
  if (!root.empty()) {
    for (std::filesystem::recursive_directory_iterator f(root, ec), end; !ec && f != end;
         f.increment(ec))
      if (f->is_regular_file(ec))
        n += static_cast<std::uint64_t>(f->file_size(ec));
    return n;
  }
  for (const std::string &f : files) {
    const std::uintmax_t s = std::filesystem::file_size(f, ec);
    if (!ec)
      n += static_cast<std::uint64_t>(s);
  }
  return n;
}
} // namespace

bool Runtime::Impl::uses_opening(const MountsSpec &spec, const std::string &principal) {
  return spec.opening && sandboxed_principal(principal);
}

Runtime::Impl::Opening Runtime::Impl::opening_of(const MountsSpec &spec,
                                                 const std::string &scope) const {
  Opening o;
  if (!spec.opening)
    return o;
  const OpeningSpec &s = *spec.opening;
  o.on = true;
  o.open = s.open;
  o.ask = s.ask;
  o.refuse_unsigned = s.refuse_unsigned;
  if (s.bind.empty())
    return o;
  o.key = resolve_bind(scope, s.bind);
  const std::string at = o.key + cvc::state::SEPARATOR;
  if (const std::string open = read_string(app, at + "open"); open == "any" || open == "catalog")
    o.open = open;
  o.ask = read_bool_or(app, at + "ask", o.ask ? 1 : 0) != 0;
  o.refuse_unsigned = read_bool_or(app, at + "refuse_unsigned", o.refuse_unsigned ? 1 : 0) != 0;
  // trusted.<i>.{publisher, key, asks}, from 0, as many as are set in a row.
  for (int i = 0; i < 256; ++i) {
    const std::string t =
        at + "trusted" + cvc::state::SEPARATOR + std::to_string(i) + cvc::state::SEPARATOR;
    TrustedPublisher p{read_string(app, t + "publisher"), read_string(app, t + "key"),
                       token_set(read_string(app, t + "asks"))};
    if (p.publisher.empty() && p.key.empty())
      break;
    o.trusted.push_back(std::move(p));
  }
  return o;
}

std::string Runtime::Impl::consent_of(const std::string &sub) const {
  return read_string(app,
                     resolve_bind(prefix, grants_key(sub)) + cvc::state::SEPARATOR + "consent");
}

bool Runtime::Impl::open_by_opening(MountSlot &slot, const MountsSpec &spec, const MountResult &r,
                                    const std::string &sub) {
  const std::string entry = slot.slot_key + cvc::state::SEPARATOR + slot.as + cvc::state::SEPARATOR;
  slot.requested_by = read_string(app, entry + "requested_by");
  slot.requested_from = read_string(app, entry + "from");
  const Opening op = opening_of(spec, slot.parent_scope);
  const std::string &sig = r.source.signature;
  if (op.refuse_unsigned && !signed_outcome(sig)) {
    refuse_mount(slot, sig == "unchecked"
                           ? "its signature cannot be checked on this host, and the shell refuses "
                             "unsigned documents (its Refuse unsigned documents setting)"
                           : "it is unsigned, and the shell refuses unsigned documents (its Refuse "
                             "unsigned documents setting)");
    return true;
  }
  // What it asks for beyond the sandbox and has no answer yet: the tokens its slot puts to the
  // user, and the host verbs it may not call without a grant (its entry's verbs: grants some).
  const MountGrants *g = r.wrapper.grants.get();
  std::vector<std::string> tokens = g ? g->asking : std::vector<std::string>{};
  std::set<std::string> required;
  if (g)
    required.insert(g->waiting.begin(), g->waiting.end());
  const Answers ans = answers(sub);
  std::set<std::string> entry_verbs;
  for (const std::string &v : mount_list({}, entry + "verbs", std::string())) {
    std::istringstream names(v);
    for (std::string name; std::getline(names, name, ',');) {
      name.erase(0, name.find_first_not_of(" \t"));
      name.erase(name.find_last_not_of(" \t") + 1);
      entry_verbs.insert(name);
    }
  }
  std::vector<std::string> verbs, origins;
  const bool asks_origins = std::find(tokens.begin(), tokens.end(), "net.origin") != tokens.end();
  for (const HostRequirement &q : r.wrapper.requirements) {
    if (q.name == "net.origin" && asks_origins)
      origins.insert(origins.end(), q.origins.begin(), q.origins.end());
    if (is_capability_token(q.name) || is_grant_token(q.name) || core_names().count(q.name) ||
        !has_function(q.name) || sandbox_safe_verb(q.name) || entry_verbs.count(q.name) ||
        ans.allowed.count(kVerbAsk + q.name) || ans.denied.count(kVerbAsk + q.name) ||
        std::find(verbs.begin(), verbs.end(), q.name) != verbs.end())
      continue;
    verbs.push_back(q.name);
    if (!q.optional)
      required.insert(kVerbAsk + q.name);
  }
  const bool consented = !op.ask || consent_of(sub) == slot.uri;
  if (tokens.empty() && verbs.empty() && consented)
    return false; // it asks for nothing beyond the sandbox: it opens at once
  std::set<std::string> asks(tokens.begin(), tokens.end());
  for (const std::string &v : verbs)
    asks.insert(kVerbAsk + v);
  const std::string at = resolve_bind(prefix, grants_key(sub)) + cvc::state::SEPARATOR;
  // A publisher the user always trusts, asking for no more than it was trusted with, opens without
  // the sheet: its answers are given as they were, and it is opened again with them.
  for (const TrustedPublisher &t : op.trusted) {
    const bool same =
        (sig == "verified" && !t.publisher.empty() && t.publisher == r.source.publisher) ||
        ((sig == "verified" || sig == "unbound") && !t.key.empty() && t.key == r.source.signer);
    if (!same || !std::includes(t.asks.begin(), t.asks.end(), asks.begin(), asks.end()))
      continue;
    answer(sub, std::vector<std::string>(asks.begin(), asks.end()), true);
    write<std::string>(app, at + "consent", slot.uri);
    if (asks.empty())
      return false; // nothing to grant: it opens now
    break;          // held below, answered: the next pass opens it again with them
  }
  MountSlot::Sheet &sh = slot.sheet;
  sh.uri = slot.uri;
  sh.name = r.wrapper.app_name;
  if (const AppInfo info = read_app_info(app, r.canonical); info.ok)
    sh.description = info.meta.description;
  sh.tokens = std::move(tokens);
  sh.verbs = std::move(verbs);
  sh.required = std::move(required);
  for (const std::string &o : origins)
    sh.origins.push_back(o);
  sh.bytes = files_bytes(r.files_root, r.sources);
  sh.publisher = r.source.publisher;
  sh.signer = r.source.signer;
  sh.signature = sig;
  sh.trust_key = op.key;
  sh.trustable = !op.key.empty() && !r.source.signer.empty() && signed_outcome(sig);
  if (!r.wrapper.app_name.empty())
    slot.name = r.wrapper.app_name;
  slot.wrapper.reset();
  slot.account.reset();
  slot.refused.clear();
  slot.asking.clear();
  slot.waiting.clear();
  slot.asked_tokens.clear();
  publish_mount_status(slot);
  return true;
}

bool Runtime::Impl::sheet_answered(const std::string &sub, const MountSlot &slot) const {
  if (slot.wrapper || slot.sheet.uri.empty() || consent_of(sub) != slot.sheet.uri)
    return false;
  const Answers a = answers(sub);
  const auto answered = [&](const std::string &t) {
    return a.allowed.count(t) || a.denied.count(t);
  };
  for (const std::string &t : slot.sheet.tokens)
    if (!answered(t))
      return false;
  for (const std::string &v : slot.sheet.verbs)
    if (!answered(kVerbAsk + v))
      return false;
  return true;
}

void Runtime::Impl::answer_sheet(const std::string &sub, const std::string &how) {
  const auto s = mount_slots_.find(sub);
  if (s == mount_slots_.end() || s->second.wrapper || s->second.sheet.uri.empty())
    return;
  const MountSlot &slot = s->second;
  const MountSlot::Sheet sh = slot.sheet;
  if (how == "cancel") { // nothing of it ran: its entry goes, and nothing opens
    try {
      if (cvc::state *node = cvc::state::instance(app).findDescendant(slot.slot_key))
        node->removeChild(slot.as);
    } catch (const std::exception &) {
    }
    return;
  }
  if (how == "without" && !sh.required.empty())
    return; // offered only when everything it asks for is optional
  std::vector<std::string> asks = sh.tokens;
  for (const std::string &v : sh.verbs)
    asks.push_back(kVerbAsk + v);
  answer(sub, asks, how != "without");
  const std::string at = resolve_bind(prefix, grants_key(sub)) + cvc::state::SEPARATOR;
  write<std::string>(app, at + "consent", sh.uri);
  if (how != "trust" || !sh.trustable)
    return;
  // Always trust this publisher: kept with the shell's settings, with what it was allowed, so the
  // sheet comes back only when its asks grow.
  const std::string list = sh.trust_key + cvc::state::SEPARATOR + "trusted" + cvc::state::SEPARATOR;
  int n = 0;
  while (n < 256 && (!read_string(app, list + std::to_string(n) + ".publisher").empty() ||
                     !read_string(app, list + std::to_string(n) + ".key").empty()))
    ++n;
  const std::string row = list + std::to_string(n) + cvc::state::SEPARATOR;
  write<std::string>(app, row + "publisher",
                     sh.signature == "verified" ? sh.publisher : std::string());
  write<std::string>(app, row + "key", sh.signer);
  write<std::string>(app, row + "asks", token_list(answers(sub).allowed));
  write<std::string>(app, row + "name", sh.publisher.empty() ? sh.signer : sh.publisher);
}

std::string Runtime::Impl::sheet_badge(const MountSlot &slot) const {
  std::vector<std::string> parts;
  const std::string remote = "remote:", file = "file:";
  if (slot.principal.rfind(remote, 0) == 0) {
    const std::string origin = slot.principal.substr(remote.size());
    const std::size_t host = origin.find("://");
    parts.push_back(host == std::string::npos ? origin : origin.substr(host + 3));
    if (!slot.source.kind.empty())
      parts.emplace_back(slot.source.pinned ? "pinned" : "unpinned");
  } else if (slot.principal.rfind(file, 0) == 0) {
    parts.push_back("a file in " + slot.principal.substr(file.size()));
  }
  const std::string &sig = slot.source.signature;
  const std::string &who = slot.source.publisher;
  parts.push_back(sig == "verified"    ? "signed by " + who
                  : sig == "retired"   ? std::string("signed with a retired key")
                  : sig == "unbound"   ? std::string("signed, its publisher not verified")
                  : sig == "unchecked" ? std::string("its signature not checked")
                                       : std::string("unsigned"));
  if (!slot.requested_by.empty())
    parts.push_back("opened from " + slot.requested_by);
  std::string out;
  for (const std::string &p : parts)
    out += (out.empty() ? "" : ", ") + p;
  return out;
}

// 4.12 (SH14) the badge its windows and its menu carry: where it comes from, how far it is trusted,
// and who asked to open it; then ARIADNE_SHELL_SH17.md SH17-Q9, 4.7 "not isolated" when it asked
// for a process of its own and runs here instead, or in one the OS does not confine.
void Runtime::Impl::set_badge(const std::string &sub, MountSlot &slot) {
  slot.badge = slot.opening ? sheet_badge(slot) : std::string();
  if (slot.not_isolated)
    slot.badge += (slot.badge.empty() ? "" : ", ") + std::string("not isolated");
  if (slot.badge.empty())
    badges_.erase(sub);
  else
    badges_[sub] = slot.badge;
}

std::string Runtime::Impl::window_badge() const {
  if (badges_.empty())
    return std::string();
  const std::string &here = current_prefix();
  const std::string *best = nullptr;
  std::size_t len = 0;
  for (const auto &[sub, badge] : badges_)
    if (sub.size() >= len && path_under(here, sub)) {
      best = &badge;
      len = sub.size();
    }
  return best ? " [" + *best + "]" : std::string();
}

// The sheet: the shell's own window, over every other, for one held document at a time.
void Runtime::Impl::emit_sheet_window() {
  for (const auto &[sub, slot] : mount_slots_) {
    if (slot.wrapper || slot.sheet.uri.empty() || sheet_answered(sub, slot))
      continue;
    const MountSlot::Sheet &sh = slot.sheet;
    const std::string name = sh.name.empty() ? slot.as : sh.name;
    std::vector<Widget> kids;
    // Its own words, marked as such: a document names and describes itself as it likes.
    kids.push_back(text("In its own words: \"" + name + "\"" +
                        (sh.description.empty() ? std::string() : " - " + sh.description)));
    // The shell's: where it comes from, who published it, who asked to open it.
    const std::string remote = "remote:", file = "file:";
    if (slot.principal.rfind(remote, 0) == 0)
      kids.push_back(text("From: " + slot.principal.substr(remote.size()) +
                          (slot.source.kind.empty() ? std::string()
                           : slot.source.pinned     ? ", pinned by its link"
                                                    : ", not pinned by its link")));
    else if (slot.principal.rfind(file, 0) == 0)
      kids.push_back(text("From: a file in " + slot.principal.substr(file.size())));
    kids.push_back(text(
        sh.signature == "verified" ? "Published by: " + sh.publisher + " (verified)"
        : sh.signature == "retired"
            ? "Signed with a retired key" +
                  (sh.publisher.empty() ? std::string() : " by " + sh.publisher)
        : sh.signature == "unbound"
            ? "Signed, but no account lists its key" +
                  (sh.publisher.empty() ? std::string() : " (it says " + sh.publisher + ")")
        : sh.signature == "unchecked" ? std::string("Its signature cannot be checked on this host")
                                      : std::string("Unsigned: no one vouches for it")));
    if (!slot.requested_by.empty())
      kids.push_back(
          text("Opened from " + slot.requested_by +
               (slot.requested_from.empty() ? std::string() : ": " + slot.requested_from)));
    if (sh.tokens.empty() && sh.verbs.empty()) {
      kids.push_back(text("It asks for nothing beyond what every document from a file or the "
                          "network gets."));
    } else {
      kids.push_back(text("It asks to:"));
      const auto must = [&](const std::string &ask) {
        return sh.required.count(ask) ? std::string(" (it does not open without this)")
                                      : std::string();
      };
      for (const std::string &t : sh.tokens) {
        std::string line = "- " + token_words(t);
        if (t == "net.origin" && !sh.origins.empty()) {
          line += ":";
          for (const std::string &o : sh.origins)
            line += " " + o;
        }
        kids.push_back(text(line + must(t)));
      }
      for (const std::string &v : sh.verbs)
        kids.push_back(text("- call (" + v + ")" + must(kVerbAsk + v)));
    }
    kids.push_back(text("Size: " + size_words(sh.bytes)));
    const std::string ev = std::string(kAppEvent) + "sheet-";
    std::vector<Widget> buttons{button("Allow", ev + "allow:" + sub)};
    if ((!sh.tokens.empty() || !sh.verbs.empty()) && sh.required.empty())
      buttons.push_back(button("Open without them", ev + "without:" + sub));
    buttons.push_back(button("Cancel", ev + "cancel:" + sub));
    Widget row = group(std::move(buttons));
    row.layout.kind = LayoutKind::Horizontal;
    kids.push_back(std::move(row));
    if (sh.trustable)
      kids.push_back(button("Always trust this publisher", ev + "trust:" + sub));
    Widget w = window("Open " + name + "?", std::move(kids));
    w.id = kSheetWindowId;
    if (sheet_shown_ != sub) { // a new document asks: the sheet comes to the front
      write<std::string>(
          app, resolve_bind(prefix, std::string("tree.") + kSheetWindowId + ".raise"), "1");
      sheet_shown_ = sub;
    }
    sheet_window_ = std::move(w);
    emit(sheet_window_);
    return;
  }
  sheet_shown_.clear();
}

// request.open's slot for application `sub`: the first mounts: slot of the nearest document
// around it that has one ("" when none does).
std::string Runtime::Impl::request_slot(const std::string &sub) const {
  const std::string sep = cvc::state::SEPARATOR;
  const std::string marker = sep + "includes" + sep;
  std::string doc = sub;
  while (true) {
    // The document around `doc`: its prefix with the last includes.<id> taken off.
    const std::size_t at = doc.rfind(marker);
    if (at != std::string::npos)
      doc = doc.substr(0, at);
    else if (doc.rfind("includes" + sep, 0) == 0)
      doc.clear();
    else
      return std::string();
    for (const auto &[w, scope] : mounts_widgets_)
      if (scope == doc && !w->bind.empty())
        return resolve_bind(scope, w->bind);
    if (doc.empty() || doc == prefix)
      return std::string();
  }
}

void Runtime::Impl::refresh_open_gate() {
  std::map<std::string, OpenGate::App> apps;
  const auto add = [&](const std::string &sub, const std::string &name, const std::string &base) {
    OpenGate::App a;
    a.holds = grant_holds(sub, "request.open");
    a.slot_key = a.holds ? request_slot(sub) : std::string();
    a.name = name.empty() ? app_id_of(sub) : name;
    a.base = base;
    apps.emplace(sub, std::move(a));
  };
  for (const auto &[sub, slot] : mount_slots_) {
    if (!slot.wrapper)
      continue;
    std::string base;
    if (!slot.source.url.empty())
      base = slot.source.url.substr(0, slot.source.url.rfind('/') + 1);
    else if (!slot.canonical.empty() && is_local_path(slot.canonical))
      base = std::filesystem::path(slot.canonical).parent_path().generic_string();
    add(sub, slot.name, base);
  }
  for (const auto &[sub, g] : load_grants_) {
    const auto n = mount_names.find(sub);
    add(sub, n == mount_names.end() ? std::string() : n->second, std::string());
  }
  std::lock_guard<std::mutex> lock(open_gate_->m);
  open_gate_->apps.swap(apps);
  for (auto e = open_gate_->input.begin(); e != open_gate_->input.end();)
    e = open_gate_->apps.count(e->first) ? std::next(e) : open_gate_->input.erase(e);
}

void Runtime::Impl::note_input(const std::string &scope) {
  const std::string a = app_of(scope);
  if (a.empty())
    return;
  if (const std::string f = attention_app_of(scope); !f.empty())
    input_at_[f] = frame_t; // SH20 F2 (b), on the frame clock (host thread)
  std::lock_guard<std::mutex> lock(open_gate_->m);
  open_gate_->input[a] = std::chrono::steady_clock::now();
}

void Runtime::Impl::pump_open_requests() {
  namespace se = cvc::state_exec;
  std::vector<OpenGate::Request> todo, later;
  {
    std::lock_guard<std::mutex> lock(open_gate_->m);
    todo.swap(open_gate_->queue);
  }
  for (OpenGate::Request &q : todo) {
    if (q.settled->load() || q.call->cancel_requested())
      continue;
    // What it names: a link's media type, then its extension (the host's prober fetches it); a
    // local document's extension.
    Runtime::LinkProbe probe;
    if (is_link(q.uri) && link_prober_) {
      probe = link_prober_(q.uri);
      if (probe.pending) {
        later.push_back(std::move(q));
        continue;
      }
    } else {
      probe.kind = kind_by_extension(q.uri);
      if (is_local_path(q.uri)) {
        std::error_code ec;
        if (!std::filesystem::exists(q.uri, ec))
          probe.error = "there is no document at '" + q.uri + "'";
        else
          probe.bytes = files_bytes(std::string(), {q.uri});
      }
      probe.entry = probe.error.empty() ? q.uri : std::string();
    }
    if (probe.kind.empty())
      probe.kind = "other";
    se::value_t result;
    if (q.info) {
      // app-info: its meta:, read without running any of it.
      AppInfo info;
      if (probe.kind != "other" && !probe.entry.empty())
        info = read_app_info(app, probe.entry);
      std::vector<se::value_t> icons;
      for (const AppIcon &i : info.meta.icons)
        icons.push_back(se::make_dict(
            {{"src", se::value_t(i.src)}, {"size", se::value_t(static_cast<int64_t>(i.size))}}));
      std::string error = probe.error;
      if (error.empty() && probe.kind == "other")
        error = "'" + q.uri + "' is not an Ariadne document";
      if (error.empty() && !info.ok)
        error = info.error;
      result = se::make_dict({{"ok", se::value_t(error.empty())},
                              {"kind", se::value_t(probe.kind)},
                              {"name", se::value_t(info.meta.name)},
                              {"description", se::value_t(info.meta.description)},
                              {"icons", se::make_list(std::move(icons))},
                              {"origin", se::value_t(probe.origin)},
                              {"pinned", se::value_t(probe.pinned)},
                              {"publisher", se::value_t(probe.publisher)},
                              {"signature", se::value_t(probe.signature)},
                              {"size", se::value_t(static_cast<int64_t>(probe.bytes))},
                              {"error", se::value_t(error)}});
    } else {
      // app-open: an Ariadne document opens as the shell's own application, beside the requester:
      // an entry in the first mounts: slot of the nearest document around it. Its allow:, its
      // opening: settings and the sheet decide from there.
      std::string error = probe.error;
      bool opened = false, front = false;
      const auto app_it = mount_slots_.find(q.requester);
      const std::string slot_key = request_slot(q.requester);
      if (error.empty() && probe.kind != "other") {
        if (slot_key.empty()) {
          error = "there is no mounts: slot around it to open a document in";
        } else if (app_of(q.requester) != q.requester) {
          error = "it is no longer open";
        } else {
          std::string name = app_id_of(q.requester);
          if (app_it != mount_slots_.end() && !app_it->second.name.empty())
            name = app_it->second.name;
          else if (const auto n = mount_names.find(q.requester); n != mount_names.end())
            name = n->second;
          const std::string sep = cvc::state::SEPARATOR;
          cvc::state &tree = cvc::state::instance(app);
          cvc::state *node = nullptr;
          try {
            node = tree.findDescendant(slot_key);
          } catch (const std::exception &) {
          }
          std::string as;
          if (node) // one open on it already is the one asked for
            for (const std::string &c : node->childNames())
              if (read_string(app, slot_key + sep + c + sep + "uri") == q.uri)
                as = c;
          if (as.empty()) {
            const std::string base = mount_id_from_uri(q.uri);
            as = base;
            for (int n = 2; node && !read_string(app, slot_key + sep + as + sep + "uri").empty();
                 ++n)
              as = base + "_" + std::to_string(n);
            const std::string entry = slot_key + sep + as + sep;
            write<std::string>(app, entry + "requested_by", name);
            write<std::string>(app, entry + "from", q.from);
            write<std::string>(app, entry + "uri", q.uri); // last: the entry is whole
          } else {
            // transfix/libcvc#2029 ... and, while its application runs, it comes to the front, as
            // its Bring to front does; behind a sheet or prompt showing, without the keys, where
            // the host raises a window without the focus. `front` only when its windows were.
            for (const auto &[sub, slot] : mount_slots_)
              if (slot.slot_key == slot_key && slot.as == as && slot.wrapper && is_app_scope(sub) &&
                  app_running(sub)) {
                const Capabilities caps = backend ? backend->capabilities() : Capabilities{};
                const bool behind = prompt_showing();
                if (!caps.windows)
                  error = "not raised: this host draws no windows";
                else if (behind && !caps.raise_behind)
                  error = "not raised: a sheet or prompt is showing, and this host cannot raise a "
                          "window behind one";
                else if ((behind ? bring_to_front(sub, true) : activate_app(sub)) > 0)
                  front = true; // SH20 F2 the requester's request: with the focus, or behind
                else
                  error = "not raised: none of its windows is open";
                break;
              }
          }
          opened = true;
        }
      }
      result = se::make_dict({{"opened", se::value_t(opened)},
                              {"kind", se::value_t(probe.kind)},
                              {"error", se::value_t(error)},
                              {"front", se::value_t(front)}});
    }
    if (!q.settled->exchange(true) && q.call->settle(std::move(result), nullptr))
      q.fin.finish(q.call);
  }
  if (!later.empty()) {
    std::lock_guard<std::mutex> lock(open_gate_->m);
    open_gate_->queue.insert(open_gate_->queue.begin(), std::make_move_iterator(later.begin()),
                             std::make_move_iterator(later.end()));
  }
}

// (app-open URI [OPTS]) and (app-info URI), as a mounted document's programs call them: answered
// by its shell, under request.open (4.12). Each parks the program until the shell knows what the
// URI names; app-open returns {opened kind error front}, app-info {ok kind name description icons
// origin pinned publisher signature size error}. A request to open is taken only within a second
// of the requester's own input, counted to when it is called; otherwise it is dropped. Without the
// token both raise a PermissionError, as they did before SH14. The document's own are
// bind_mount_verbs'.
void Runtime::Impl::bind_open_verbs(const cvc::state_exec::environment_ptr &env,
                                    cvc::state_exec::async_host &host,
                                    const std::string &scope) const {
  namespace se = cvc::state_exec;
  if (scope == prefix)
    return;
  const std::weak_ptr<OpenGate> weak = open_gate_;
  cvc::app *const app_ptr = &app;
  se::async_options io; // the wait is the shell's (a fetch), not the program's: one step
  io.io = true;
  const auto verb = [weak, app_ptr, scope, &host](bool info) {
    return [weak, app_ptr, scope, &host,
            info](std::span<const se::value_t> args) -> se::async_work {
      const std::string name = info ? "app-info" : "app-open";
      if (args.empty() || args.size() > (info ? 1u : 2u))
        throw se::dsl_error("TypeError", info ? "app-info: expected (app-info URI)"
                                              : "app-open: expected (app-open URI [OPTS])");
      const auto *uri = std::get_if<std::string>(&args[0].v);
      if (!uri || uri->empty())
        throw se::dsl_error("TypeError", name + ": URI is a string");
      std::string from;
      if (args.size() > 1 && !std::holds_alternative<std::monostate>(args[1].v)) {
        const auto *d = std::get_if<se::dict_ptr>(&args[1].v);
        if (!d || !*d)
          throw se::dsl_error("TypeError", "app-open: OPTS is a dict ({\"from\" TEXT})");
        for (const auto &[k, v] : **d)
          if (k == "from") {
            const se::value_t &value = v;
            const auto *s = std::get_if<std::string>(&value.v);
            from = s ? *s : se::to_string(value);
          }
      }
      const std::shared_ptr<OpenGate> gate = weak.lock();
      if (!gate)
        throw se::dsl_error("RuntimeError", name + ": the document is gone");
      std::string requester;
      OpenGate::App who;
      bool fresh = false;
      {
        std::lock_guard<std::mutex> lock(gate->m);
        for (const auto &[sub, a] : gate->apps)
          if (sub.size() > requester.size() && path_under(scope, sub)) {
            requester = sub;
            who = a;
          }
        if (const auto in = gate->input.find(requester); in != gate->input.end())
          fresh = std::chrono::duration<double>(std::chrono::steady_clock::now() - in->second)
                      .count() <= OpenGate::kInputWindow;
      }
      if (requester.empty() || !who.holds)
        throw se::dsl_error("PermissionError",
                            name + ": a mounted document opens no applications and reads no other "
                                   "document's meta: without request.open "
                                   "(docs/roadmap/ARIADNE_SHELL.md 4.12)");
      // A link, or a document within its own reach, a relative one against its own place.
      const std::string target = request_uri(*uri, who.base);
      std::string refusal;
      if (!is_link(target))
        refusal = sandbox_uri_refusal(scope_principal(*app_ptr, requester), target, who.base);
      if (refusal.empty() && !info && !fresh)
        refusal = "dropped: the shell takes a request to open a document only within a second of "
                  "the requester's own input (a click, a key or a link in its window)";
      se::async_work work;
      work.start = [gate, requester, target, from, info, refusal,
                    fin = host.make_finisher()](const std::shared_ptr<se::async_call> &call) {
        auto settled = std::make_shared<std::atomic<bool>>(false);
        if (!refusal.empty()) {
          settled->store(true);
          se::value_t value = info ? se::make_dict({{"ok", se::value_t(false)},
                                                    {"kind", se::value_t(std::string())},
                                                    {"error", se::value_t(refusal)}})
                                   : se::make_dict({{"opened", se::value_t(false)},
                                                    {"kind", se::value_t(std::string())},
                                                    {"error", se::value_t(refusal)},
                                                    {"front", se::value_t(false)}});
          if (call->settle(std::move(value), nullptr))
            fin.finish(call);
          return;
        }
        call->on_cancel([settled] { settled->store(true); });
        std::lock_guard<std::mutex> lock(gate->m);
        gate->queue.push_back({info, requester, target, from, call, fin, settled});
      };
      return work;
    };
  };
  se::register_async_fn(env, host, "app-open", verb(false), io);
  se::register_async_fn(env, host, "app-info", verb(true), io);
}

void Runtime::Impl::publish_command_line(const std::string &sub, const Widget &wrapper) {
  // ARIADNE_SHELL.md 4.7 (SH19c) it is mounted: ariadne.mounted, before its init: reads it.
  write<std::string>(app, resolve_bind(sub, "ariadne.mounted"), "1");
  // Its keys: bindings' defaults too, where nothing has rebound them yet (keys.h): its keys live at
  // <sub>.keys.<id>, its own, as the document's live at keys.<id>.
  if (wrapper.grants)
    for (const KeyBinding &b : wrapper.grants->keys) {
      const std::string at = resolve_bind(sub, key_binding_path(b));
      try {
        if (!cvc::state::instance(app).findDescendant(at))
          write<std::string>(app, at, join_keys(b.keys));
      } catch (const std::exception &) {
      }
      // SH19c a key the shell or the backend keeps never reaches it: said once, as it opens.
      for (const std::string &k : b.keys)
        if (reserved_key(k) || key_bound_above(sub, k))
          warn_once("ari: " + (wrapper.app_name.empty() ? sub : wrapper.app_name) + ": its key '" +
                    k + "' for '" + b.id + "' is " +
                    (reserved_key(k) ? "the host's" : "the document's that loads it") +
                    "; it never reaches it");
    }
  if (!wrapper.command_line)
    return;
  const MountCommandLine &cl = *wrapper.command_line;
  try {
    publish_document_args(app, sub, cl.argv, cl.has_args_block ? &cl.args : nullptr,
                          cl.has_args_block ? &cl.parsed : nullptr);
  } catch (const std::exception &e) {
    warn_once("ari: mount '" + sub + "': its command line was not published: " + e.what());
  }
}

void Runtime::Impl::end_frame_focus() {
  // ARIADNE_SHELL_SH20.md 5.3, spec §6.1: the focus follows the user's acts and the front, in this
  // order.
  // 1. Hover and keyboard. A frame the fullscreen view replaced the walk draws no window: no window
  // went, and the windows of the last whole frame stand (F4).
  hover_scope_ = std::move(frame_hover_);
  keyboard_scope_ = std::move(frame_keyboard_);
  const bool fullscreen = fullscreen_frame_;
  fullscreen_frame_ = false;
  const bool came_back = fullscreen_was_ && !fullscreen; // the first whole frame after it
  fullscreen_was_ = fullscreen;
  if (!fullscreen) {
    last_frame_windows_ = std::move(frame_windows_);
    frame_windows_.clear();
  }
  const std::optional<FocusWin> reported = std::move(frame_reported_);
  frame_reported_.reset();
  frame_focus_.reset();
  frame_hover_.reset();
  frame_keyboard_.reset();
  const std::uint64_t serial = input_serial_.load();
  const bool reports = backend && backend->reports_focus();
  // main_view_told_: this frame told the backend that no window has the focus (activate_main, in
  // the drain, the walk or below); reset at the end.
  const bool host_said_main = backend && backend->main_view_focused(); // read once a frame
  // 2. A front set since (by the user, the document or a request), and an entry's view: window.
  follow_front();
  for (const std::string &sub : std::exchange(activations_, {}))
    if (app_running(sub) && grants_of(sub))
      activate_app(sub);
  const bool modal = modal_active();
  bool moved_by_press = false;
  if (modal) {
    // 3. A modal prompt holds the focus: its owner is the focused application, and presses move
    // nothing (each user act is kept in pending_).
    focused_app_ = modal_owner();
    focus_on_ = FocusOn::Window;
    main_press_handled_ = std::max(main_press_handled_, last_main_press_);
  } else {
    if (modal_was_) { // the last one closed: the act kept, else what had the focus before
      const PendingAct act = pending_;
      pending_ = PendingAct();
      if (act.kind == PendingAct::Kind::Main) {
        activate_main(act.what);
      } else if (act.kind == PendingAct::Kind::App) {
        activate_app(act.what);
      } else if (act.kind == PendingAct::Kind::Window) {
        FocusWin w{std::string(), act.what, std::string()};
        bool found = false;
        for (const auto &[id, drawn] : last_frame_windows_)
          if (drawn.raise_path == act.what) {
            w = drawn;
            found = true;
          }
        if (found)
          take_focus_window(w);
        else
          pass_focus_on(std::string(), false);
      } else if (!focus_history_.empty() && focus_history_.front().on == FocusOn::Main) {
        const std::string a = focus_history_.front().win.app;
        if (a.empty() || a == front_shown())
          activate_main(a);
        else if (app_running(a) && grants_of(a) && app_has_window(a))
          activate_app(a); // F4b it left the front while the prompt showed
        else
          pass_focus_on(a, false);
      } else {
        pass_focus_on(std::string(), false);
      }
    }
    // F4 the windows came back after the fullscreen view without the focus (the walk); with the
    // focus on none of them, the backend is told so again, as it may pick one once its fullscreen
    // window has gone.
    if (came_back && focus_on_ != FocusOn::Window && backend) {
      if (focus_on_ == FocusOn::None)
        backend->focus_no_window();
      else
        backend->focus_main_view();
      main_view_told_ = true;
    }
    // 4. A press on the main view not routed yet, with no press the host took after it; or the
    // host's own report that its focus went to no window.
    const bool host_main = host_said_main && focus_on_ != FocusOn::Main;
    if ((last_main_press_ > main_press_handled_ && last_ui_press_ < last_main_press_) ||
        host_main) {
      main_press_handled_ = std::max(main_press_handled_, last_main_press_);
      activate_main(front_shown());
      moved_by_press = true;
    }
    // 5. The window the backend reports: taken when it is not the one the Runtime treats as
    // focused, and a press the host took came this frame after the last press on the main view, or
    // the report changed with no later press on the main view. Not while a raise the Runtime wrote
    // waits to be drawn, nor in a frame that told the backend no window has the focus.
    bool raise_waits = false;
    for (auto r = runtime_raises_.begin(); r != runtime_raises_.end();) {
      // One a window never drew (closed meanwhile) waits three frames at most.
      const bool waits = read_string(app, r->first) == "1" && r->second++ < 3;
      raise_waits = raise_waits || waits;
      r = waits ? std::next(r) : runtime_raises_.erase(r);
    }
    bool took = false;
    if (reports && reported && !main_view_told_ && !raise_waits && !moved_by_press) {
      const bool same = focus_on_ == FocusOn::Window && focus_window_ &&
                        focus_window_->backend_id == reported->backend_id;
      const bool ui_now = last_ui_press_ > frame_serial_ && last_ui_press_ > last_main_press_;
      const bool main_now = last_main_press_ > frame_serial_ && last_main_press_ > last_ui_press_;
      const bool changed = !last_reported_ || last_reported_->backend_id != reported->backend_id;
      if (!same && (ui_now || (changed && !main_now))) {
        focus_on_ = FocusOn::Window;
        focus_window_ = *reported;
        focused_app_ = reported->app;
        attention_.erase(attention_app_of(reported->app));
        push_focus({FocusOn::Window, *reported});
        if (!reported->own.empty() && mount_scene_drawn(reported->own))
          scene_focus_ = reported->own; // the Settings follow a window whose scene is drawn
        if (!is_prompt_raise(reported->raise_path))
          lift_prompt_over(); // F0 the sheet or the ask back over the window that took it
        took = true;
      }
    }
    if (reports) // a stale report the frame that dropped it is not a change the next frame
      last_reported_ = reported;
    // 6. F4a the focused window went: the next in the history (not in a fullscreen frame, and not
    // while the Runtime's own raise of it waits to be drawn).
    if (!took && !fullscreen && focus_on_ == FocusOn::Window && focus_window_) {
      bool drawn = false;
      for (const auto &[id, w] : last_frame_windows_)
        drawn = drawn || w.raise_path == focus_window_->raise_path;
      const bool waits = runtime_raises_.count(focus_window_->raise_path) != 0 &&
                         read_string(app, focus_window_->raise_path) == "1" &&
                         ++focus_wait_frames_ < 3;
      if (drawn || waits) {
        if (drawn)
          focus_wait_frames_ = 0;
      } else {
        focus_wait_frames_ = 0;
        pass_focus_on(std::string(), false);
      }
    }
  }
  // 7. A focused application not running (a quit keeps its grants) or gone: the focus passes on.
  if (!focused_app_.empty() && (!grants_of(focused_app_) || !app_running(focused_app_)))
    pass_focus_on(focused_app_, true);
  modal_was_ = modal;
  frame_serial_ = serial;
  // 8. F7 the main view's camera takes keys while the main view has the focus, for the
  // application it shows (or the document's), and no modal prompt shows.
  main_keys_.store(!modal && focus_on_ == FocusOn::Main && focused_app_ == front_shown());
  // The Settings' scene: the main view's (the front application's) or the focused window's.
  if (!scene_focus_.empty() && !mount_scene_drawn(scene_focus_))
    scene_focus_.clear(); // its scene went (closed, quit, its window's mount parsed again)
  {
    const std::string rel = scene_focus_.empty() ? std::string()
                            : prefix.empty()     ? scene_focus_
                            : path_under(scene_focus_, prefix) && scene_focus_ != prefix
                                ? scene_focus_.substr(prefix.size() + 1)
                                : scene_focus_;
    const std::string at = resolve_bind(prefix, "ariadne.scene_focus");
    if (read_or<std::string>(app, at, std::string(1, '\x01')) != rel)
      write<std::string>(app, at, rel);
  }
  // 9. ariadne.focus, ariadne.focus_on, and each document's ariadne.focused (F8).
  write_focus_leaves();
  main_view_told_ = false;
  want_mount_input();
}

void Runtime::Impl::want_mount_input() {
  const auto takes = [this](const std::string &sub) {
    const MountGrants *g = grants_of(sub);
    return g && ((g->holds("delegate.keys") && (!g->on_key.empty() || !g->keys.empty())) ||
                 (g->holds("delegate.pointer") && !g->on_pointer.empty()));
  };
  bool want = false;
  for (const auto &[sub, slot] : mount_slots_)
    want = want || takes(sub);
  for (const auto &[sub, g] : load_grants_)
    want = want || takes(sub);
  mount_input_wanted_.store(want);
}

void Runtime::Impl::run_in_mount(
    const std::string &sub, const std::string &body,
    std::vector<std::pair<std::string, cvc::state_exec::value_t>> fields) {
  QueuedAction a;
  // A handler's body may be several forms, as the document's on_key: is; a binding's on: is a
  // program or a bare event name, as it is as the document's.
  a.event = fields.empty() && !is_expr(body) ? body : "(begin\n" + body + "\n)";
  a.prefix = sub;
  a.event_values = std::move(fields);
  if (const auto fn = mount_functions.find(sub); fn != mount_functions.end())
    a.functions = fn->second;
  queued_events.push_back(std::move(a));
}

namespace {
// An input event as the dict an on_key:/on_pointer: program reads as `event` (deliver_input's).
std::vector<std::pair<std::string, cvc::state_exec::value_t>> input_fields(const InputEvent &ev) {
  namespace se = cvc::state_exec;
  std::vector<std::pair<std::string, se::value_t>> f;
  f.emplace_back("kind", se::value_t(std::string(ev.kind_name())));
  f.emplace_back("key", se::value_t(ev.key));
  f.emplace_back("mods", se::value_t(static_cast<int64_t>(ev.mods)));
  f.emplace_back("repeat", se::value_t(ev.repeat));
  f.emplace_back("x", se::value_t(static_cast<double>(ev.x)));
  f.emplace_back("y", se::value_t(static_cast<double>(ev.y)));
  f.emplace_back("dx", se::value_t(static_cast<double>(ev.dx)));
  f.emplace_back("dy", se::value_t(static_cast<double>(ev.dy)));
  f.emplace_back("button", se::value_t(static_cast<int64_t>(ev.button)));
  f.emplace_back("clicks", se::value_t(static_cast<int64_t>(ev.clicks)));
  return f;
}
} // namespace

// A binding of the document's, or of a mount between it and `target`, that has `key`: the key is
// theirs, and never reaches the application (4.6).
bool Runtime::Impl::key_bound_above(const std::string &target, const std::string &key) const {
  for (const KeyBinding &b : key_bindings_)
    if (key_matches(read_or<std::string>(app, resolve_bind(prefix, key_binding_path(b)), ""), key))
      return true;
  for (std::string up = app_of(target.substr(0, target.rfind('.'))); !up.empty();
       up = app_of(up.substr(0, up.rfind('.'))))
    if (const MountGrants *g = grants_of(up))
      for (const KeyBinding &b : g->keys)
        if (key_matches(read_or<std::string>(app, resolve_bind(up, key_binding_path(b)), ""), key))
          return true;
  return false;
}

void Runtime::Impl::route_mount_input() {
  std::vector<PostedInput> events;
  {
    std::lock_guard<std::mutex> lock(mount_input_mutex_);
    events.swap(mount_input_);
  }
  if (events.empty())
    return;
  const auto bound_above = [this](const std::string &target, const std::string &key) {
    return key_bound_above(target, key);
  };
  const bool capture = key_capture_pending(); // the Keys window waits for a key: it is its
  for (const PostedInput &posted : events) {
    const InputEvent &ev = posted.ev;
    // SH20 F3 a press on the main view gives it the focus at once, so the keys after it in the
    // batch go to the new focus; while a modal prompt shows it only counts as handled.
    if (ev.kind == InputEvent::Kind::MouseButtonDown && !ev.ui && !hover_scope_ &&
        posted.serial > main_press_handled_ && last_ui_press_ < posted.serial) {
      main_press_handled_ = posted.serial;
      if (!modal_active())
        activate_main(front_shown());
    }
    if (ev.is_keyboard()) {
      if (capture)
        continue;
      const std::string key = canonical_key(ev.key);
      if (ev.kind == InputEvent::Kind::KeyUp) { // to the application its key went down to
        const auto it = keys_down_.find(key);
        if (it == keys_down_.end())
          continue;
        const std::string target = it->second;
        keys_down_.erase(it);
        const MountGrants *g = grants_of(target);
        if (g && g->holds("delegate.keys") && !g->on_key.empty())
          run_in_mount(target, g->on_key, input_fields(ev));
        continue;
      }
      // A key goes to the focused application, when it takes keys now (SH20 F7: it holds
      // delegate.keys, no modal prompt but its own shows, no text field outside it has the
      // keyboard), and no binding above it has the key. A key the host's UI took only while one of
      // its own windows has the backend focus (F3).
      const std::string target = focused_app_;
      if (!takes_keys_now(target))
        continue;
      if (ev.ui && !(focus_on_ == FocusOn::Window && focus_window_ && last_reported_ &&
                     last_reported_->backend_id == focus_window_->backend_id &&
                     focus_window_->app == target))
        continue;
      const MountGrants *g = grants_of(target);
      if (bound_above(target, ev.key))
        continue;
      keys_down_[key] = target;
      if (!g->on_key.empty())
        run_in_mount(target, g->on_key, input_fields(ev));
      for (const KeyBinding &b : g->keys)
        if (!b.on.empty() &&
            key_matches(read_or<std::string>(app, resolve_bind(target, key_binding_path(b)), ""),
                        ev.key))
          run_in_mount(target, b.on, {});
      continue;
    }
    // The pointer: to the application whose window it is over, when it holds delegate.pointer, and
    // over the main view (no window) to the application in front (SH6); a button's moves and its
    // release to the one it went down over.
    std::string target = hover_scope_ ? app_of(*hover_scope_) : front_shown();
    if (ev.kind == InputEvent::Kind::MouseButtonDown)
      pointer_app_ = target;
    else if (!pointer_app_.empty() &&
             (ev.kind == InputEvent::Kind::MouseMove || ev.kind == InputEvent::Kind::MouseButtonUp))
      target = pointer_app_;
    if (ev.kind == InputEvent::Kind::MouseButtonUp)
      pointer_app_.clear();
    const MountGrants *g = target.empty() ? nullptr : grants_of(target);
    if (g && g->holds("delegate.pointer") && !g->on_pointer.empty() && app_running(target))
      run_in_mount(target, g->on_pointer, input_fields(ev));
  }
}

bool Runtime::Impl::signal_mount(const std::string &sub, const std::string &signal,
                                 const std::string &source) {
  namespace se = cvc::state_exec;
  const MountGrants *g = grants_of(sub);
  if (!g || g->on_signal.empty() || !g->takes_signal(signal) || !app_running(sub))
    return false;
  run_in_mount(sub, g->on_signal,
               {{"kind", se::value_t(std::string("signal"))},
                {"signal", se::value_t(signal)},
                {"source", se::value_t(source)}});
  return true;
}

bool Runtime::Impl::signal_mounts(const std::string &signal, const std::string &source) {
  const std::string name = signal_name(signal);
  // An interrupt (Ctrl-C, Ctrl-\) is the focused application's, as a terminal's is its foreground
  // program's: taken, it does not end the shell.
  // Not while a modal prompt shows that is not its own (SH20 F5).
  if (name == "SIGINT" || name == "SIGQUIT")
    return !focused_app_.empty() && (!modal_active() || modal_owner() == focused_app_) &&
           signal_mount(focused_app_, signal, source);
  // A request to end goes to every one, so each can save: their handlers run in the next drain,
  // before the host's default ends the shell.
  std::vector<std::string> subs;
  for (const auto &[sub, slot] : mount_slots_)
    if (slot.wrapper)
      subs.push_back(sub);
  for (const auto &[sub, g] : load_grants_)
    subs.push_back(sub);
  for (const std::string &sub : subs)
    signal_mount(sub, signal, source);
  return false;
}

void Runtime::Impl::take_app_requests() {
  // ARIADNE_SHELL_SH20.md spec §6.1 Order: a front a verb or a request set since the last frame
  // takes the focus before this drain routes keys.
  follow_front();
  std::optional<std::string> focus;
  std::vector<std::pair<std::string, std::string>> signals;
  std::vector<std::string> quits, windows;
  {
    std::lock_guard<std::mutex> lock(app_requests_->m);
    focus.swap(app_requests_->focus);
    signals.swap(app_requests_->signals);
    quits.swap(app_requests_->quits);
    windows.swap(app_requests_->windows);
  }
  // ARIADNE_SHELL.md 4.9 (SH19) (quit) in a mounted application quits it, the innermost around
  // the program; in a mount that is no application (a component of the document's) it is the
  // document's own, the host's quit.
  for (const std::string &scope : quits) {
    if (const int k = innermost_app(scope); k >= 0) {
      quit_app(frame_apps[k].scope);
      mirror_apps();
    } else if (const auto h = handlers.find("quit"); h != handlers.end() && h->second) {
      h->second();
    }
  }
  if (!focus && signals.empty() && windows.empty())
    return;
  // The document's own application named AS: an entry of its first mounts: slot, else its load:
  // of that id.
  const std::string key = doc_slot_->get();
  const auto sub_of = [&](const std::string &as) -> std::string {
    for (const auto &[sub, slot] : mount_slots_)
      if (slot.slot_key == key && slot.as == as && slot.wrapper)
        return sub;
    const std::string sub = resolve_bind(prefix, "includes." + as);
    return load_grants_.count(sub) ? sub : std::string();
  };
  // SH20 F1 (app-view AS "window"): its windows come forward with the focus.
  for (const std::string &as : windows)
    if (const std::string sub = sub_of(as); !sub.empty())
      activate_app(sub);
  // ARIADNE_SHELL.md 4.9 (app-focus AS) activates it: its open windows come to the front with the
  // focus, as a window manager's focus raises (the shell's Apps menu, picking an application that
  // is running); in front with no window, the main view; (app-focus "") the main view for no
  // application (SH20 F0, F1).
  if (focus) {
    if (focus->empty())
      activate_main(std::string());
    else if (const std::string sub = sub_of(*focus); !sub.empty())
      activate_app(sub);
  }
  for (const auto &[as, signal] : signals)
    if (const std::string sub = sub_of(as); !sub.empty())
      signal_mount(sub, signal, "app-signal");
}

// 4.11 Each frame: every mount's memory (once every quarter second: the bytes each of its processes
// holds, summed into its account), how long it has been held to its budget, and after
// kMountHeldNotice seconds of it the shell's notice, whose click opens the Budgets window.
void Runtime::Impl::measure_mounts() {
  if (mount_slots_.empty())
    return;
  if (mounts_measured_at_ < 0.0 || frame_t - mounts_measured_at_ >= 0.25 ||
      frame_t < mounts_measured_at_) {
    mounts_measured_at_ = frame_t;
    std::map<std::string, std::uint64_t> bytes; // by sub-prefix
    if (group_ || used_scheduler_) {
      try {
        for (const cvc::state_exec::process_info &p : current_sched().list_processes()) {
          if (p.owner != owner_ || cvc::state_exec::is_finished(p.status))
            continue;
          const std::string abs = p.scope.empty() ? prefix : resolve_bind(prefix, p.scope);
          std::string best;
          for (const auto &[sub, slot] : mount_slots_)
            if (slot.account && path_under(abs, sub) && sub.size() > best.size())
              best = sub;
          if (!best.empty())
            bytes[best] += p.current_memory + p.heap_memory;
        }
      } catch (const std::exception &) {
      }
    }
    // 4.12 (SH12) a sandboxed mount's state counts too: what its programs keep on the tree is
    // memory they hold as much as their heap is. Weighed once a second, and at most
    // kSandboxStateNodes nodes of it: past that it is over any cap (sandbox.h). SH17d adds the
    // buffers its process put there (the write gate's ledger: names and values weigh, data not),
    // what its process decoded for the data store, and what the image cache keeps of the pictures
    // its process decoded.
    if (mount_state_weighed_at_ < 0.0 || frame_t - mount_state_weighed_at_ >= 1.0 ||
        frame_t < mount_state_weighed_at_) {
      mount_state_weighed_at_ = frame_t;
      mount_state_bytes_.clear();
      for (const auto &[sub, slot] : mount_slots_)
        if (slot.account && sandboxed_principal(slot.principal))
          mount_state_bytes_[sub] =
              sandbox_state_bytes(app, sub, slot.budget.memory) +
              (slot.replica ? slot.replica->gate().data_bytes() : 0) +
              (slot.decodes ? slot.decodes->held_bytes() : 0) +
              (images ? images->routed_bytes(sub) : 0) +
              (slot.link && slot.link->rasters ? slot.link->rasters->bytes() : 0);
    }
    for (const auto &[sub, slot] : mount_slots_) // SH17c what their processes' programs hold
      if (slot.link)
        for (const auto &[s, n] : slot.link->bytes)
          bytes[s] += n;
    for (auto &[sub, slot] : mount_slots_)
      if (slot.account) {
        const auto weighed = mount_state_bytes_.find(sub);
        slot.account->memory.store(bytes[sub] +
                                       (weighed == mount_state_bytes_.end() ? 0 : weighed->second),
                                   std::memory_order_relaxed);
        if (slot.decodes || (slot.link && slot.link->rasters)) {
          // SH17d what its process may still decode into the shell, and its rasters hold here
          const std::uint64_t cap = slot.account->max_memory.load(std::memory_order_relaxed);
          const std::uint64_t used = slot.account->memory.load(std::memory_order_relaxed);
          const std::uint64_t room = cap == 0 ? ~std::uint64_t{0} : (cap > used ? cap - used : 0);
          if (slot.decodes)
            slot.decodes->set_room(room);
          if (slot.link && slot.link->rasters)
            slot.link->rasters->set_room(room);
        }
      }
  }
  for (auto &[sub, slot] : mount_slots_) {
    if (!slot.account)
      continue;
    const cvc::state_exec::frame_account &a = *slot.account;
    const bool held = a.last_held.load(std::memory_order_relaxed) ||
                      a.held.load(std::memory_order_relaxed) || a.spent();
    if (!held || !app_running(sub)) {
      slot.held_since = -1.0;
      slot.noticed = false;
      continue;
    }
    slot.by_memory =
        a.max_memory.load(std::memory_order_relaxed) > 0 &&
        a.memory.load(std::memory_order_relaxed) > a.max_memory.load(std::memory_order_relaxed);
    if (slot.held_since < 0.0 || frame_t < slot.held_since)
      slot.held_since = frame_t;
    if (!slot.noticed && frame_t - slot.held_since >= kMountHeldNotice) {
      slot.noticed = true;
      cvc::notification n;
      n.text = slot.name + " is using all the " + (slot.by_memory ? "memory" : "time") +
               " it is allowed. Click for Allow more, Quit or Restart.";
      n.level = 1;
      n.path = sub;
      n.source = notify_source(slot.parent_scope);
      n.on = kAppEvent + std::string("budget:") + sub;
      n.scope = prefix;
      cvc::notify(app, std::move(n));
    }
  }
}

// 4.11 the Budgets window, while tree._budgets.open is 1 (a notice's click sets it): each mount at
// its limit, with Allow more, Quit and Restart.
void Runtime::Impl::emit_budget_window() {
  const std::string open = resolve_bind(prefix, std::string("tree.") + kBudgetWindowId + ".open");
  if (mount_slots_.empty() || read_bool_or_seed(app, open, 0) == 0)
    return;
  std::vector<Widget> kids;
  for (const auto &[sub, slot] : mount_slots_) {
    if (!slot.account || slot.held_since < 0.0)
      continue;
    const cvc::state_exec::frame_account &a = *slot.account;
    std::string line = slot.name + " (" + slot.principal + "): ";
    line += slot.by_memory ? std::to_string(a.memory.load() >> 20) + " of " +
                                 std::to_string(slot.budget.memory >> 20) + " MB"
                           : std::to_string(a.last_steps.load()) + " of " +
                                 std::to_string(slot.budget.steps) + " steps a frame";
    kids.push_back(text(line));
    Widget row = group({button("Allow more##" + sub, kAppEvent + std::string("allow:") + sub),
                        button("Quit##" + sub, kAppEvent + std::string("quit:") + sub),
                        button("Restart##" + sub, kAppEvent + std::string("restart:") + sub)});
    row.layout.kind = LayoutKind::Horizontal;
    kids.push_back(std::move(row));
    kids.push_back(separator());
  }
  if (kids.empty())
    kids.push_back(text("No application is at its limit."));
  Widget w = window("Budgets", std::move(kids));
  w.id = kBudgetWindowId;
  w.closable = true;
  budget_window = std::move(w);
  emit(budget_window);
}

// ---- application settings (docs/roadmap/ARIADNE_SHELL.md 4.14; docs/ARIADNE.md §5.31) ----------

MainWindow Runtime::Impl::main_look(std::vector<std::string> *warns) {
  const MainWindowSpec *spec = root.main_window.get();
  if (!spec)
    return MainWindow{};
  return read_main_window(app,
                          spec->bind.empty() ? std::string() : resolve_bind(prefix, spec->bind),
                          spec->defaults, warns);
}

std::string Runtime::Impl::front_path() const {
  return root.front.empty() ? std::string() : resolve_bind(prefix, root.front);
}

void Runtime::Impl::main_window_status(const std::string &status, const std::string &error) {
  if (status != main_status_written) {
    main_status_written = status;
    write<std::string>(app, resolve_bind(prefix, "ariadne.main_window.status"), status);
  }
  if (error != main_error_written) {
    main_error_written = error;
    write<std::string>(app, resolve_bind(prefix, "ariadne.main_window.error"), error);
  }
}

std::string Runtime::Impl::main_window_picture(const MainWindow &mw) {
  const bool as_video = mw.show == MainWindowShow::Video;
  // As the cache and a player read it, from what the user typed or pasted: a path, a file URI as a
  // browser writes it, in quotes or with a line break after it (main_window_source).
  const std::string ref = main_window_source(as_video ? mw.video_src : mw.image_src);
  // The user's own link (ARIADNE_SHELL.md 4.14): the leaf still holds what the user typed, or what
  // the saved settings brought back. It goes past the allowlist; a program's keeps to it.
  bool user_link = false;
  if (const MainWindowSpec *spec = root.main_window.get(); spec && !spec->bind.empty()) {
    const auto it = user_values.find(resolve_bind(prefix, spec->bind) +
                                     (as_video ? ".video.src" : ".image.src"));
    user_link = it != user_values.end() && it->second == (as_video ? mw.video_src : mw.image_src);
    // ARIADNE_SHELL_SH18b.md 5 (Q12) a look an application set is not the user's link, even when
    // the saved settings bring it back as theirs: set_by says an application's change stands.
    if (user_link)
      user_link = read_string(app, resolve_bind(prefix, spec->bind) + ".set_by").empty();
  }
  if (ref.empty()) {
    drop_look_fetch(std::string());
    main_window_status(std::string(), std::string());
    return std::string();
  }
  // ARIADNE_SHELL_SH18b.md 9.2 a private file: fetched with credential `auth`, only to an origin it
  // is bound to, so never as the user's typed link, and as the principal whose credential it is:
  // the application's that set it (its own store), or the document's. Until that principal holds
  // it (a browser after a reload, before the user signs in again) nothing is fetched: the colour
  // shows, and the page says why.
  const std::string &auth = as_video ? mw.video_auth : mw.image_auth;
  const char *kind = as_video ? "video" : "image";
  std::string scope = prefix; // fetched as the document's principal (ARIADNE_SHELL.md 4.12)
  std::string owner;          // ... or as an application's, whose player is its own
  drop_look_fetch(as_video ? "image" : "video"); // the kind not shown
  if (auth.empty()) {
    drop_look_fetch(kind);
  } else {
    user_link = false;
    std::string why;
    scope = look_fetch_scope(kind, why);
    if (!why.empty()) {
      main_window_status("failed", "credential '" + auth +
                                       "' is the application's that set it, and its network "
                                       "could not be had: " +
                                       why);
      return std::string();
    }
    const std::optional<NetAccess> access = net_host_access(app, scope);
    if (access && scope != prefix)
      owner = access->owner;
    if (const std::optional<cvc::net::Origin> origin = cvc::net::parse_origin(ref)) {
      if (!access || !access->credentials || !access->credentials->has(auth, *origin)) {
        main_window_status("failed", "it needs your sign-in to " + origin->host + " (credential '" +
                                         auth + "'): the colour shows until you sign in");
        return std::string();
      }
    }
  }
  if (as_video || media::is_video_uri(ref)) {
    // A player of its own, as a video background:'s (§5.13): silent and looping unless the leaves
    // say otherwise, its frames at their own shape (the backend fits them), as wide as a display.
    media::PlayerSource ps;
    ps.uri = ref;
    ps.scope = scope; // the document's principal, or the application's whose credential it is
    ps.user_link = user_link;
    ps.auth = auth;
    ps.video = true;
    ps.frame_w = 1920;
    ps.frame_h = 1080;
    ps.loop = as_video ? mw.video_loop : true;
    ps.muted = as_video ? mw.video_muted : true;
    ps.audio = !ps.muted;
    PlayerSlot &p = player_slot(std::string("main_window#") + (user_link ? "user#" : "") +
                                    (auth.empty() ? std::string() : auth + "#") +
                                    (owner.empty() ? std::string() : owner + "#") + ref,
                                ps);
    // It has no controls, so it plays whenever it is shown: once its player is ready, and again
    // when it is back (players_end_walk paused it while it was not drawn, as while another kind
    // was chosen or an application had the main window).
    if (p.player) {
      const media::PlayerState st = p.player->state();
      if (st == media::PlayerState::Ready || st == media::PlayerState::Paused) {
        p.autoplay_done = true;
        p.player->play();
      }
    }
    const bool shows =
        player_frame(p, 1920, 0, ImageFit::Contain, ImageShape::Rect, steady_seconds());
    // No player here, or one that cannot play it (its source refused, not found, not a video).
    const bool failed = p.state == media::PlayerState::Failed ||
                        p.state == media::PlayerState::Unsupported ||
                        p.state == media::PlayerState::Remote;
    main_window_status(shows    ? "ready"
                       : failed ? "failed"
                                : "loading",
                       failed ? p.error : std::string());
    return shows ? p.frame_name : std::string();
  }
  if (media::is_uri(ref)) { // the picture at its own size, up to the cache's cap
    media::ImageRequest rq;
    rq.uri = ref;
    rq.scope = scope; // the cache keys it by that principal too (one's is never another's)
    rq.user_link = user_link;
    rq.auth = auth;
    rq.w = std::max(1, image_cache().limits().max_image_px);
    rq.h = 0;
    const media::ImageView v = image_cache().image(rq);
    drew_loading = drew_loading || v.status == media::LoadStatus::Loading;
    main_window_status(media::status_name(v.status), v.error);
    if (v.status != media::LoadStatus::Ready)
      return std::string();
    publish_media(v);
    return v.name;
  }
  main_window_status("ready", std::string());
  return ref; // a host-published image, by name
}

std::string Runtime::Impl::look_fetch_scope(const std::string &kind, std::string &why) {
  why.clear();
  std::optional<ScopePrincipal> as;
  std::string at;
  if (const MainWindowSpec *spec = root.main_window.get(); spec && !spec->bind.empty()) {
    at = resolve_bind(prefix, spec->bind);
    as = read_fetched_as(app, at, kind);
  }
  if (!as) { // no application's: the document's own, as before
    drop_look_fetch(kind);
    return prefix;
  }
  const std::string scope = at + cvc::state::SEPARATOR + kind;
  LookFetch &f = look_fetch_[kind];
  if (f.scope != scope || f.as != as) {
    if (!f.scope.empty())
      clear_scope_principal(app, f.scope);
    // Refused (a store that does not open, a sandboxed principal naming one), it is not asked
    // again until the look names another: the fetch is not made, and the page says why.
    f = LookFetch{scope, as, set_scope_principal(app, scope, *as)};
  }
  why = f.why;
  return f.scope;
}

void Runtime::Impl::drop_look_fetch(const std::string &kind) {
  for (auto it = look_fetch_.begin(); it != look_fetch_.end();) {
    if (!kind.empty() && it->first != kind) {
      ++it;
      continue;
    }
    if (!it->second.scope.empty())
      clear_scope_principal(app, it->second.scope);
    it = look_fetch_.erase(it);
  }
}

void Runtime::Impl::emit_main_window() {
  const MainWindowSpec *spec = root.main_window.get();
  const std::string front_key = front_path();
  std::vector<std::string> warns;
  const MainWindow look = main_look(&warns);
  for (const std::string &w : warns)
    warn_once(w);
  {
    std::lock_guard<std::mutex> lock(view_gate_->m);
    ViewGate &g = *view_gate_;
    g.spec = root.main_window;
    g.look_key = spec && !spec->bind.empty() ? resolve_bind(prefix, spec->bind) : std::string();
    look_key_ = g.look_key;
    g.front_key = front_key;
    // Set to never: an application a request put in front goes back; one the user put there stays.
    if (look.override == MainWindowOverride::Never && !g.by_request.empty()) {
      const std::string sent_back = g.by_request; // a copy: giving it back clears by_request
      give_back_front(g, app, sent_back);
    }
    settle_front(g); // ARIADNE_SHELL.md 4.4 (SH6) what the main view can show, view: main
  }
  // What this host draws of it, mirrored for a Settings page to say when it is not what was asked.
  const auto shown = [this](const std::string &what) {
    if (what != main_shown_written) {
      main_shown_written = what;
      write<std::string>(app, resolve_bind(prefix, "ariadne.main_window.shows"), what);
    }
    if (what != "image" && what != "video") { // no picture: nothing loading or failed
      if (what != "canvas")                   // a canvas's pictures say (emit_main_canvas)
        main_window_status(std::string(), std::string());
      drop_look_fetch(std::string()); // ... nor fetched as anyone (SH18b 9.2)
    }
  };
  // ARIADNE_CANVAS.md 5.2 an application in front with a main canvas: the main view shows its
  // canvas, over its colour, its handlers in its scope.
  if (const std::string sub = front_canvas(); !sub.empty()) {
    const ScenePlan *plan = main_canvas_plan(sub);
    const MainWindowSpec &own = *plan->scene->main_window;
    std::vector<std::string> own_warns;
    MainWindowDraw fd;
    fd.look = read_main_window(app, own.bind.empty() ? std::string() : resolve_bind(sub, own.bind),
                               own.defaults, &own_warns);
    for (const std::string &w : own_warns)
      warn_once(w);
    fd.look.show = MainWindowShow::Canvas;
    shown("front");
    if (fd.look.canvas_bind.empty()) { // nothing to show: its colour
      fd.look.show = MainWindowShow::Color;
      main_canvas_got_ = CanvasEmitted();
      return backend->draw_main_window(fd);
    }
    return emit_main_canvas(fd, plan);
  }
  // ARIADNE_SHELL.md 4.4 (SH6) an application in front: the main view draws its scene, so the main
  // window draws nothing (and its video pauses: players_end_walk).
  if (!front_scene().empty())
    return shown("front");
  if (!spec)
    return shown(std::string());
  MainWindowDraw d;
  d.look = look;
  // Every host draws what it can (ARIADNE_SHELL.md 4.14), and the colour stands in for the rest,
  // so a document never fails over it: the scene needs gl.scene, a video a window that is not a
  // terminal, a picture real pixels (raster.bitmap) or a colour terminal's half-blocks, a gradient
  // colour; a host without colour draws none of it.
  const Capabilities caps = backend->capabilities();
  MainWindowShow &s = d.look.show;
  if (s == MainWindowShow::Scene && !scene_capable)
    s = MainWindowShow::Color;
  if (s == MainWindowShow::Video && caps.terminal)
    s = MainWindowShow::Color;
  if ((s == MainWindowShow::Image && !caps.bitmap && !caps.color) ||
      (s == MainWindowShow::Gradient && !caps.color))
    s = MainWindowShow::Color;
  // ARIADNE_CANVAS.md 5.1 every host draws a canvas, so only a list to show is needed; on a mono
  // terminal the colour draws nothing either.
  if (s == MainWindowShow::Canvas && (d.look.canvas_bind.empty() || !caps.color))
    s = MainWindowShow::Color;
  if (s == MainWindowShow::Color && !caps.color) {
    main_canvas_got_ = CanvasEmitted();
    return shown("none");
  }
  shown(main_window_show_name(s));
  if (s == MainWindowShow::Canvas)
    return emit_main_canvas(d);
  main_canvas_got_ = CanvasEmitted();
  if (s == MainWindowShow::Image || s == MainWindowShow::Video)
    d.image = main_window_picture(d.look);
  backend->draw_main_window(d);
}

// ARIADNE_CANVAS.md 5.1 the main window's canvas: the block's canvas: widget with the look's leaves
// put in, emitted as a canvas: widget is, drawn by draw_main_window across the main window, its
// pointer what post_input saw over no window. Its handlers run in this document's scope.
void Runtime::Impl::emit_main_canvas(MainWindowDraw &d, const ScenePlan *plan) {
  const MainWindowSpec *spec = plan ? plan->scene->main_window.get() : root.main_window.get();
  const Widget *own = spec ? spec->canvas.get() : nullptr;
  const MainWindow &look = d.look;
  if (main_canvas_w_.kind != Kind::Canvas || own != main_canvas_from_ ||
      look.canvas_bind != main_canvas_look_.canvas_bind ||
      look.canvas_has_view != main_canvas_look_.canvas_has_view ||
      look.canvas_fit != main_canvas_look_.canvas_fit ||
      look.canvas_y_up != main_canvas_look_.canvas_y_up ||
      (look.canvas_has_view && (look.canvas_view.x != main_canvas_look_.canvas_view.x ||
                                look.canvas_view.y != main_canvas_look_.canvas_view.y ||
                                look.canvas_view.w != main_canvas_look_.canvas_view.w ||
                                look.canvas_view.h != main_canvas_look_.canvas_view.h))) {
    main_canvas_w_ = own ? *own : Widget();
    main_canvas_w_.kind = Kind::Canvas;
    if (main_canvas_w_.label.empty())
      main_canvas_w_.label = "main window";
    main_canvas_w_.bind = look.canvas_bind;
    CanvasOptions &o = main_canvas_w_.canvas;
    if (look.canvas_has_view) { // a leaf's view wins over the block's key or expression
      o.view_given = true;
      o.view = look.canvas_view;
      o.view_src.clear();
    }
    o.fit = look.canvas_fit;
    o.y_up = look.canvas_y_up;
    main_canvas_from_ = own;
    main_canvas_look_ = look;
  }
  const std::array<float, 4> area = backend->main_window_area();
  CanvasContext ctx{
      app,
      *backend,
      [this](const std::string &bind) { return resolve(bind); },
      [this](const std::string &expr) { return eval_text(expr); },
      [this](const std::string &expr) { return eval_text_or_literal(expr); },
      [this](const std::string &path) { return ensure_reactive().written(path); },
      [this](const std::string &event, const CanvasPointerEvent &p) { enqueue_canvas(event, p); },
      [this](const std::string &src, const std::string &auth) { return canvas_picture(src, auth); },
      [this](const std::string &msg) { warn_once(msg); },
      canvas_caches,
      chart_frame};
  ctx.instance = plan ? "main_window|" + plan->scope : std::string("main_window");
  ctx.show_tooltip = [this](const std::string &tip) { emit_tooltip(main_canvas_w_, tip); }; // §10.2
  ctx.box_w = area[0];
  ctx.box_h = area[1];
  ctx.draw = [&](const CanvasSpec &cs) {
    std::string warning;
    d.canvas = &cs;
    d.canvas_warning = &warning;
    backend->draw_main_window(d);
    d.canvas = nullptr;
    d.canvas_warning = nullptr;
    CanvasEvent e = main_canvas_event(area);
    if (!(area[0] > 0.0f && area[1] > 0.0f)) // no main window here: nothing to point at
      e = CanvasEvent();
    e.box_w = cs.w; // the box the core sized
    e.box_h = cs.h;
    e.warning = std::move(warning);
    return e;
  };
  if (plan) { // 5.2 its list, its handlers and its pick: are the application's
    const ScopedTo in(*this, plan->scope, plan->functions);
    main_canvas_got_ = emit_canvas(ctx, main_canvas_w_);
    // Its pictures' load state is its own: its main_window.status, not the document's (in the
    // shell's tree, so a sandboxed one's reaches its process as the shell's write).
    const auto mirror = [&](const char *leaf, const std::string &v) {
      const std::string at = resolve_bind(plan->scope, leaf);
      if (read_or<std::string>(app, at, std::string()) != v)
        write<std::string>(app, at, v);
    };
    mirror("ariadne.main_window.status", main_canvas_got_.status);
    mirror("ariadne.main_window.error", main_canvas_got_.error);
    return;
  }
  main_canvas_got_ = emit_canvas(ctx, main_canvas_w_);
  main_window_status(main_canvas_got_.status, main_canvas_got_.error);
}

// ARIADNE_SHELL.md 4.14 the main view's frame rate: the frame clock read at the top of this
// render() (frame_t: the host calls render() once for each frame it draws, or pins the time it
// draws at) is measured every frame, so the number is ready when the user turns it on. While the
// main window's `fps` leaf is on (the user's, beside override and change; never a LOOK's) the
// backend draws it in the top-right corner, and it is mirrored to ariadne.main_window.fps, which
// only the Runtime writes: a value written there by anyone else is put back at the next frame.
void Runtime::Impl::emit_frame_rate() {
  frame_rate_.tick(frame_t);
  if (look_key_.empty() && frame_rate_written_.empty())
    return; // no main_window: bind:, so no leaf to turn it on, and nothing mirrored
  const bool on =
      !look_key_.empty() && read_bool_or(app, look_key_ + cvc::state::SEPARATOR + "fps", 0) != 0;
  const std::string mirror = resolve_bind(prefix, "ariadne.main_window.fps");
  const std::string value = on ? frame_rate_value(frame_rate_) : std::string();
  if (value != frame_rate_written_ || read_string(app, mirror) != value) {
    frame_rate_written_ = value;
    write<std::string>(app, mirror, value);
  }
  if (on)
    backend->draw_frame_rate(frame_rate_text(frame_rate_));
}

// ---- the look (docs/roadmap/ARIADNE_THEMES.md section 4) ---------------------------------------

namespace {
// A theme file's stamp, its time and size, to see it change (4.1); "" for one that is not a file.
std::string theme_file_stamp(const std::string &uri) {
  const Uri u = parse_uri(uri);
  if (u.scheme != "file" || u.path.empty())
    return std::string();
  std::error_code ec;
  const auto t = std::filesystem::last_write_time(u.path, ec);
  if (ec)
    return "gone";
  const auto n = std::filesystem::file_size(u.path, ec);
  // The count's type is the library's (libc++'s is __int128): an int64, as the loader's
  // file_mtime has it, so to_string has one overload to take.
  return std::to_string(static_cast<std::int64_t>(t.time_since_epoch().count())) + ":" +
         std::to_string(ec ? 0 : n);
}
} // namespace

const UiThemeCatalogue &Runtime::Impl::ui_catalogue() {
  Appearance &a = appearance_;
  if (!a.catalogue) {
    a.catalogue = scan_ui_themes(app, a.folders ? *a.folders : default_ui_theme_folders());
    for (const std::string &w : a.catalogue->warnings)
      warn_once("ari: " + w);
  }
  return *a.catalogue;
}

// The theme `want` names, on its bases: an installed id, or (from a document's literal field, or
// the host's --appearance) a theme document's URI, relative to `base`. One that cannot be used is
// `default`, with why in `error` (4.2). The files it was read from are noted with their stamps.
UiThemeRead Runtime::Impl::ui_theme_named(const std::string &want, bool from_user,
                                          const std::string &base) {
  Appearance &a = appearance_;
  std::vector<std::string> files;
  const auto lookup = [this, &files](const std::string &id) -> std::optional<UiThemeSource> {
    std::optional<UiThemeSource> s = ui_catalogue().lookup()(id);
    if (s)
      files.push_back(s->uri);
    return s;
  };
  const auto failed = [](std::string why, std::vector<std::string> warnings = {}) {
    UiThemeRead f;
    f.theme = default_ui_theme();
    f.error = std::move(why) + ": showing Default";
    f.warnings = std::move(warnings);
    return f;
  };
  UiThemeRead r;
  std::string named = want;
  if (is_ui_theme_uri(want)) {
    // Q16: a document names its own look by URI; the user's saved leaf is always an installed id.
    if (from_user)
      return failed("'" + want + "' is not an installed theme's id");
    // A built-in's own file (ari run <prefix>/share/.../themes/sand.ari) is that built-in.
    const std::string stem = std::filesystem::path(parse_uri(want).path).stem().string();
    if (is_builtin_ui_theme(stem))
      if (const UiThemeEntry *e = ui_catalogue().find(stem); e && e->source == "builtin") {
        const UriResult file = cvc::ariadne::resolve(app, want, base);
        std::error_code ec;
        if (file.ok && std::filesystem::equivalent(file.canonical, e->uri, ec))
          named = stem;
      }
  }
  if (named != want) {
    const UiThemeEntry *e = ui_catalogue().find(named);
    files.push_back(e->uri);
    r = e->read.theme.base.empty() ? e->read : resolve_ui_theme_bases(app, e->read, lookup);
  } else if (is_ui_theme_uri(want)) {
    UiThemeReadOptions opt;
    opt.base = base;
    r = read_ui_theme(app, want, opt);
    if (r.ok) {
      files.push_back(r.theme.uri);
      if (!r.theme.base.empty())
        r = resolve_ui_theme_bases(app, std::move(r), lookup);
    }
  } else if (want == "default" && !a.catalogue) {
    r.ok = true; // nothing to read: default is compiled in, and default.ari is exactly it (7.1)
    r.theme = default_ui_theme();
  } else {
    const UiThemeEntry *e = ui_catalogue().find(want);
    if (!e)
      return failed(want + " is not installed");
    files.push_back(e->uri);
    r = e->read.theme.base.empty() ? e->read : resolve_ui_theme_bases(app, e->read, lookup);
  }
  if (!r.ok)
    return failed(r.error.empty() ? want + " cannot be read" : r.error, r.warnings);
  a.stamps.clear();
  for (const std::string &f : files)
    if (std::string st = theme_file_stamp(f); !st.empty())
      a.stamps.emplace_back(f, std::move(st));
  a.stamps_checked = std::chrono::steady_clock::now();
  return r;
}

void Runtime::Impl::mirror_appearance(const std::string &leaf, const std::string &text) {
  const auto it = appearance_.written.find(leaf);
  if (it != appearance_.written.end() && it->second == text)
    return; // written only when it changes
  appearance_.written[leaf] = text;
  write<std::string>(app, resolve_bind(prefix, "ariadne.appearance." + leaf), text);
}

void Runtime::Impl::update_appearance() {
  Appearance &a = appearance_;
  // 4.1 read when it changes: a new document, a write under the bound subtree, the system's mode,
  // the catalogue, the host's --appearance, or a file of the theme in use.
  const AppearanceSpec *spec = root.appearance.get();
  if (spec != a.spec) {
    a.spec = spec;
    a.bound = spec && !spec->bind.empty() ? resolve_bind(prefix, spec->bind) : std::string();
    a.gen = 0;
    a.theme_key.clear();
    a.dirty = true;
  }
  if (!a.bound.empty()) {
    const std::uint64_t g = ensure_reactive().written(a.bound);
    if (g != a.gen) {
      a.gen = g;
      a.dirty = true;
    }
  }
  if (!a.stamps.empty()) {
    const auto now = std::chrono::steady_clock::now();
    if (now - a.stamps_checked >= std::chrono::seconds(1)) {
      a.stamps_checked = now;
      for (const auto &[file, stamp] : a.stamps)
        if (theme_file_stamp(file) != stamp) {
          a.catalogue.reset(); // read again, with what changed
          a.theme_key.clear();
          a.dirty = true;
          break;
        }
    }
  }
  if (!a.dirty)
    return;
  a.dirty = false;

  // The leaves: the subtree's, else the block's literal fields (4.1).
  std::vector<std::string> warns;
  const std::string bound = a.bound;
  const AppearanceChoice c = appearance_from_leaves(
      [this, &bound](std::string_view leaf) {
        return bound.empty() ? std::string() : read_string(app, bound + "." + std::string(leaf));
      },
      [spec](std::string_view leaf) {
        if (spec)
          for (const auto &[k, t] : spec->defaults)
            if (k == leaf)
              return t;
        return std::string();
      },
      &warns);
  for (const std::string &w : warns)
    warn_once("ari: " + w);
  // The theme: the host's --appearance, else the user's (an installed id), else the document's
  // literal field (an id, or a theme document by URI, Q16), else default.
  const bool host = !a.override_theme.empty();
  std::string want = host ? a.override_theme : c.theme;
  if (want.empty())
    want = "default";
  const bool from_user = !host && c.users_theme;
  const std::string base = host || !spec ? std::string() : spec->base;
  const std::string key = want + '\n' + base + (from_user ? "\nuser" : "");
  if (key != a.theme_key) {
    a.theme = ui_theme_named(want, from_user, base);
    a.theme_key = key;
    if (!a.theme.ok)
      warn_once("ari: appearance: " + a.theme.error);
    for (const std::string &w : a.theme.warnings)
      warn_once("ari: appearance: " + w);
  }
  const UiTheme &theme = a.theme.theme;
  UiHostFacts facts;
  if (a.system == "dark")
    facts.system = UiVariant::dark;
  else if (a.system == "light")
    facts.system = UiVariant::light;
  if (c.scale)
    facts.scale = *c.scale;
  // No mode chosen: the theme's own first variant, dark for every built-in (Q2).
  const UiMode mode = c.mode                                     ? *c.mode
                      : theme.first_variant() == UiVariant::dark ? UiMode::dark
                                                                 : UiMode::light;
  UiLook look = resolve_ui_look(theme, mode, host ? UiOverrides{} : c.overrides, facts);
  look.scale_chosen = c.scale.has_value(); // TH3: only a chosen size moves the host's
  for (const std::string &w : look.warnings)
    warn_once("ari: appearance: " + w);
  if (!a.look || *a.look != look) { // once a change, never once a frame
    a.look = look;
    backend->apply_ui_look(look);
  }
  // 4.3 the mirror, for a document that asks about its look (it has an appearance: block) or a
  // host that set it.
  if (!spec && !host)
    return;
  mirror_appearance("theme", theme.id);
  mirror_appearance("variant", ui_variant_name(look.variant));
  mirror_appearance("system", a.system);
  mirror_appearance("status", a.theme.ok ? "ready" : "failed");
  mirror_appearance("error", a.theme.ok ? std::string() : a.theme.error);
  mirror_appearance("terminal", c.terminal_theme ? "theme" : "own");
  for (const auto &[leaf, text] : ui_look_mirror(look))
    mirror_appearance(leaf, text);
  for (const auto &[leaf, text] : ui_support_mirror(backend->ui_look_support()))
    mirror_appearance(leaf, text);
  const MirrorLeaves themes = ui_catalogue_mirror(ui_catalogue());
  std::set<std::string> now;
  for (const auto &[leaf, text] : themes) {
    now.insert(leaf);
    mirror_appearance(leaf, text);
  }
  mirror_appearance("themes.count", std::to_string(ui_catalogue().themes.size()));
  // A theme no longer installed: its leaves emptied.
  std::vector<std::string> gone;
  for (const auto &[leaf, text] : a.written)
    if (leaf.rfind("themes.", 0) == 0 && leaf != "themes.count" && !now.count(leaf) &&
        !text.empty())
      gone.push_back(leaf);
  for (const std::string &leaf : gone)
    mirror_appearance(leaf, std::string());
}

void Runtime::Impl::release_front(const std::string &sub) {
  std::lock_guard<std::mutex> lock(view_gate_->m);
  ViewGate &g = *view_gate_;
  give_back_front(g, app, app_id_of(sub));
  if (const auto it = g.asks.find(sub); it != g.asks.end()) {
    if (it->second.notice != 0)
      cvc::notify_clear(app, it->second.notice);
    g.asks.erase(it);
  }
  g.holds.erase(sub); // opened again, it answers from its new programs until the next frame
  // SH18b its question goes with it; a look already granted is still written (it outlives it).
  if (const auto it = g.looks.find(sub); it != g.looks.end()) {
    if (it->second.notice != 0)
      cvc::notify_clear(app, it->second.notice);
    it->second.notice = 0;
    it->second.dialog = false;
    it->second.waiting.clear();
  }
  g.holds_look.erase(sub);
}

// 4.14 whether each application (the document's mounts, outermost) holds request.main_view, read
// here on the host thread, where the mounts are, for its requests to read on its programs'
// threads. Each frame after the mounts are reconciled, so a grant withdrawn while it runs
// (Permissions...) refuses its next request. The cost is a lookup per open application, and the
// map is written only when an answer changes. An application that loses the grant goes back from
// the main view if a request put it there, as a never override sends it back, and the notice
// asking for it goes: given back, it asks again. Nothing to do for a document without front:.
void Runtime::Impl::refresh_view_grants() {
  if (root.front.empty() && view_gate_->holds.empty())
    return;
  const std::string sep = cvc::state::SEPARATOR;
  const std::string lead =
      prefix.empty() ? std::string("includes") + sep : prefix + sep + "includes" + sep;
  const auto outermost = [&](const std::string &sub) {
    return sub.size() > lead.size() && sub.compare(0, lead.size(), lead) == 0 &&
           sub.find(sep, lead.size()) == std::string::npos;
  };
  const auto holds = [&](const std::string &sub) {
    const MountGrants *g = grants_of(sub);
    return g && g->holds("request.main_view");
  };
  std::lock_guard<std::mutex> lock(view_gate_->m);
  ViewGate &g = *view_gate_;
  std::size_t seen = 0;
  bool same = true;
  const auto check = [&](const std::string &sub) {
    if (!outermost(sub))
      return;
    ++seen;
    const auto it = g.holds.find(sub);
    same = same && it != g.holds.end() && it->second == holds(sub);
  };
  for (const auto &[sub, slot] : mount_slots_)
    if (slot.wrapper)
      check(sub);
  for (const auto &[sub, grants] : load_grants_)
    check(sub);
  if (same && seen == g.holds.size())
    return;
  std::map<std::string, bool> now;
  for (const auto &[sub, slot] : mount_slots_)
    if (slot.wrapper && outermost(sub))
      now[sub] = holds(sub);
  for (const auto &[sub, grants] : load_grants_)
    if (outermost(sub))
      now[sub] = holds(sub);
  for (const auto &[sub, held] : now) {
    const auto was = g.holds.find(sub);
    if (held || was == g.holds.end() || !was->second)
      continue; // it holds it, or it did not before: nothing to take back
    if (const std::string id = app_id_of(sub); g.by_request == id)
      give_back_front(g, app, id);
    if (const auto it = g.asks.find(sub); it != g.asks.end()) {
      if (it->second.notice != 0)
        cvc::notify_clear(app, it->second.notice);
      g.asks.erase(it);
    }
  }
  g.holds = std::move(now);
}

// ---- an application changes the main window's look (docs/roadmap/ARIADNE_SHELL_SH18b.md) ------

void Runtime::Impl::refresh_look_gate() {
  MainViewGate &g = *view_gate_;
  {
    std::lock_guard<std::mutex> lock(g.m);
    if (!root.main_window && g.looks.empty() && g.holds_look.empty() && g.look_warns.empty())
      return;
  }
  const std::string sep = cvc::state::SEPARATOR;
  const std::string lead =
      prefix.empty() ? std::string("includes") + sep : prefix + sep + "includes" + sep;
  const auto outermost = [&](const std::string &sub) {
    return sub.size() > lead.size() && sub.compare(0, lead.size(), lead) == 0 &&
           sub.find(sep, lead.size()) == std::string::npos;
  };
  std::map<std::string, bool> now;
  for (const auto &[sub, slot] : mount_slots_)
    if (slot.wrapper && outermost(sub))
      now[sub] = grant_holds(sub, "request.main_window");
  for (const auto &[sub, grants] : load_grants_)
    if (outermost(sub))
      now[sub] = grant_holds(sub, "request.main_window");
  std::vector<std::pair<std::string, std::string>> warns;
  {
    std::lock_guard<std::mutex> lock(g.m);
    g.holds_look = std::move(now);
    const std::string change =
        g.look_key.empty() ? std::string() : read_string(app, g.look_key + sep + "change");
    const auto t = std::chrono::steady_clock::now();
    const auto second_up = [&](const MainViewGate::LookAsk &a) {
      return !a.changed || std::chrono::duration<double>(t - a.last).count() >= 1.0;
    };
    for (auto it = g.looks.begin(); it != g.looks.end();) {
      const std::string &sub = it->first;
      MainViewGate::LookAsk &a = it->second;
      if (!a.waiting.empty()) {
        // Its question goes when it no longer stands: its token withdrawn, it closed, every
        // application set to Never, or Not allowed in its Permissions...
        const auto h = g.holds_look.find(sub);
        const std::string answered =
            read_string(app, resolve_bind(prefix, grants_key(sub)) + sep + "main_window");
        if (h == g.holds_look.end() || !h->second || change == "never" || answered == "denied") {
          a.waiting.clear();
          a.dialog = false;
          if (a.notice != 0)
            cvc::notify_clear(app, a.notice);
          a.notice = 0;
        }
      }
      if (a.notice != 0 && !notice_up(app, a.notice))
        a.notice = 0; // dismissed: the look stays as it was, and it may ask again
      if (!a.held.empty() && !g.look_key.empty() && second_up(a))
        write_look(g, sub, a);
      if (a.waiting.empty() && a.held.empty() && !a.dialog && a.notice == 0 && second_up(a))
        it = g.looks.erase(it);
      else
        ++it;
    }
    warns.swap(g.look_warns);
  }
  for (auto &[scope, text] : warns) {
    reactive_warnings.push_back(text);
    cvc::notification n;
    n.text = std::move(text);
    n.level = 1;
    n.path = scope;
    cvc::notify(app, std::move(n));
  }
}

// SH18b 4 the change, into the user's own settings as if they had picked it (call with g.m held):
// the look as it was kept in previous.* (once, while no application's change stands), LOOK's
// leaves written (a gradient's colours in LOOK its whole list), set_by, and a notice that says so
// and puts it back. Each credential LOOK names is fetched as the application's principal (9.2:
// <kind>.fetched_as); a source it gives without one is fetched as the shell's again.
void Runtime::Impl::write_look(MainViewGate &g, const std::string &sub, MainViewGate::LookAsk &a) {
  const std::string sep = cvc::state::SEPARATOR;
  const std::string at = g.look_key;
  cvc::state &tree = cvc::state::instance(app);
  if (read_string(app, at + sep + "set_by").empty()) {
    const MainWindow before =
        read_main_window(app, at, g.spec ? g.spec->defaults : MainViewGate::Leaves{});
    if (cvc::state *n = tree.findDescendant(at))
      n->removeChild("previous");
    for (const auto &[leaf, text] : main_window_leaves(before))
      if (leaf != "override")
        write<std::string>(app, at + sep + "previous" + sep + leaf, text);
    for (const char *kind : {"image", "video"})
      write_fetched_as(app, at + sep + "previous", kind, read_fetched_as(app, at, kind));
  }
  std::set<std::string> colors, places;
  for (const auto &[k, v] : a.held) {
    if (const int i = look_gradient_index(k, "colors"); i >= 0)
      colors.insert(std::to_string(i));
    if (const int i = look_gradient_index(k, "at"); i >= 0)
      places.insert(std::to_string(i));
  }
  if (!colors.empty()) {
    drop_children(app, at + sep + "gradient" + sep + "colors", colors);
    drop_children(app, at + sep + "gradient" + sep + "at", places);
  }
  for (const auto &[k, v] : a.held) {
    write<std::string>(app, at + sep + k, v);
    if (k == "image.auth" || k == "video.auth") // read_look writes one with each source
      write_fetched_as(app, at, k.substr(0, 5),
                       v.empty() ? std::nullopt : std::optional<ScopePrincipal>(a.as));
  }
  write<std::string>(app, at + sep + "set_by", a.name);
  a.held.clear();
  a.changed = true;
  a.last = std::chrono::steady_clock::now();
  if (g.changed_notice != 0)
    cvc::notify_clear(app, g.changed_notice);
  cvc::notification n;
  n.text = a.name + " changed the main window. Click to put it back.";
  n.level = 0;
  n.source = a.name;
  n.path = sub;
  n.on = kAppEvent + std::string("putback:") + sub;
  n.scope = prefix;
  g.changed_notice = cvc::notify(app, std::move(n));
}

MainWindow Runtime::Impl::asked_look(const MainViewGate &g, const MainViewGate::LookAsk &a) const {
  const std::string sep = cvc::state::SEPARATOR;
  bool gradient = false;
  for (const auto &[k, v] : a.waiting)
    gradient = gradient || look_gradient_index(k, "colors") >= 0;
  return main_window_from_leaves([&](std::string_view leaf) -> std::string {
    for (const auto &[k, v] : a.waiting)
      if (k == leaf)
        return v;
    if (gradient && (leaf.rfind("gradient.colors.", 0) == 0 || leaf.rfind("gradient.at.", 0) == 0))
      return std::string();
    if (!g.look_key.empty())
      if (std::string v = read_string(app, g.look_key + sep + std::string(leaf)); !v.empty())
        return v;
    if (g.spec)
      for (const auto &[k, v] : g.spec->defaults)
        if (k == leaf)
          return v;
    return std::string();
  });
}

void Runtime::Impl::user_wrote(const std::string &path) {
  const std::string sep = cvc::state::SEPARATOR;
  if (look_key_.empty() || path.size() <= look_key_.size() + 1 ||
      path.compare(0, look_key_.size() + sep.size(), look_key_ + sep) != 0 ||
      !look_leaf(path.substr(look_key_.size() + sep.size())))
    return;
  const std::string leaf = path.substr(look_key_.size() + sep.size());
  // ARIADNE_SHELL_SH18b.md 9.2 a source the user types goes without the credential an
  // application's came with (the user's typed link is fetched with none), and without the
  // principal it was fetched as. Another leaf the user changes keeps both: the source is the same.
  if (leaf == "image.src" || leaf == "video.src")
    if (cvc::state *n =
            cvc::state::instance(app).findDescendant(look_key_ + sep + leaf.substr(0, 5))) {
      n->removeChild("auth");
      n->removeChild("fetched_as");
    }
  if (read_string(app, look_key_ + sep + "set_by").empty())
    return;
  std::lock_guard<std::mutex> lock(view_gate_->m);
  if (cvc::state *n = cvc::state::instance(app).findDescendant(look_key_)) {
    n->removeChild("set_by");
    n->removeChild("previous");
  }
  if (view_gate_->changed_notice != 0)
    cvc::notify_clear(app, view_gate_->changed_notice);
  view_gate_->changed_notice = 0;
}

void Runtime::Impl::answer_look(const std::string &sub, const std::string &how) {
  std::lock_guard<std::mutex> lock(view_gate_->m);
  MainViewGate &g = *view_gate_;
  if (how == "putback") {
    put_back_look(app, g);
    return;
  }
  const auto it = g.looks.find(sub);
  if (it == g.looks.end())
    return;
  MainViewGate::LookAsk &a = it->second;
  if (a.notice != 0)
    cvc::notify_clear(app, a.notice);
  a.notice = 0;
  const auto h = g.holds_look.find(sub);
  if (a.waiting.empty() || h == g.holds_look.end() || !h->second)
    return; // its question went since (its token withdrawn, it closed)
  if (how == "open") {
    a.dialog = true;
    return;
  }
  // The answer, for the run (Q2), and kept by SH16 with Remember; Allow writes the look.
  write<std::string>(app,
                     resolve_bind(prefix, grants_key(sub)) + cvc::state::SEPARATOR + "main_window",
                     how == "allow" ? "allowed" : "denied");
  if (how == "allow")
    a.held = std::move(a.waiting);
  a.waiting.clear();
  a.dialog = false;
}

// ---- the main view: an application's scene in it (docs/roadmap/ARIADNE_SHELL.md 4.4, SH6) ------

std::string Runtime::Impl::front_scope() const {
  const std::string fk = front_path();
  if (fk.empty())
    return std::string();
  const std::string id = read_string(app, fk);
  if (id.empty())
    return std::string();
  std::lock_guard<std::mutex> lock(view_gate_->m);
  const auto it = view_gate_->showable.find(id);
  return it == view_gate_->showable.end() ? std::string() : it->second;
}

std::string Runtime::Impl::front_scene() const {
  const std::string sub = front_scope();
  return !sub.empty() && read_string(app, resolve_bind(sub, "ariadne.scene")) == "main"
             ? sub
             : std::string();
}

std::string Runtime::Impl::front_canvas() const {
  const std::string sub = front_scope();
  return !sub.empty() && main_canvas_plan(sub) ? sub : std::string();
}

const Runtime::Impl::ScenePlan *Runtime::Impl::main_canvas_plan(const std::string &sub) const {
  for (const ScenePlan &p : scene_plan_)
    if (p.scope == sub && !p.repeat && p.scene && p.scene->main_window)
      return &p;
  return nullptr;
}

bool Runtime::Impl::mount_scene_drawn(const std::string &sub) const {
  const std::string v = read_string(app, resolve_bind(sub, "ariadne.scene"));
  return v == "1" || v == "main";
}

void Runtime::Impl::settle_front(ViewGate &g) {
  const std::string sep = cvc::state::SEPARATOR;
  const char *const no_gl = "the main view needs gl.scene, which this host does not provide";
  // Which applications it can show: each open one whose scene this host draws (an application is
  // the document's outermost mount; a nested one's scene is its own application's business).
  g.scene_capable = scene_capable;
  g.showable.clear();
  g.unshowable.clear();
  const auto top = [this](const std::string &scope) {
    return outer_app_scope(prefix, scope) == scope;
  };
  const bool colour = backend && backend->capabilities().color;
  for (const ScenePlan &p : scene_plan_) {
    if (p.repeat || !p.scene || !top(p.scope) || !app_running(p.scope))
      continue;
    // ARIADNE_CANVAS.md 5.2 a main canvas: every host with colour draws one, so it can be in front
    // without gl.scene, in place of its scene where it has one too.
    if (p.scene->main_window) {
      if (colour)
        g.showable[app_id_of(p.scope)] = p.scope;
      else
        g.unshowable[app_id_of(p.scope)] = "this host has no colour to draw its canvas in";
      continue;
    }
    if (!p.scene->has_scene())
      continue;
    if (scene_capable && mount_scenes)
      g.showable[app_id_of(p.scope)] = p.scope;
    else
      g.unshowable[app_id_of(p.scope)] =
          scene_capable ? "this host draws no application's scene (only its own)" : no_gl;
  }
  for (const WindowsMenuPlan::App &a : windows_menu.apps)
    if (top(a.scope))
      g.unshowable.emplace(app_id_of(a.scope), "it has no scene to show in the main view");
  for (const auto &[sub, slot] : mount_slots_)
    if (top(sub))
      g.unshowable.emplace(app_id_of(sub), slot.wrapper ? "it has no scene to show in the main view"
                                                        : "it is not open");
  for (const auto &[id, scope] : g.showable)
    g.unshowable.erase(id);
  // A load:'s view: main, once as it is first planned, and a mounts: entry's `view` when
  // its key changes: the document's choice, as (app-view) is.
  const auto view_named = [&](const std::string &id, const std::string &want) {
    if (want == "window") {
      give_back_front(g, app, id);
    } else if (g.front_key.empty()) {
      warn_once("ari: '" + id + "': view: main needs the document's front: key — in its window");
    } else if (const std::string why = why_not_shown(g, id); !why.empty()) {
      warn_once("ari: '" + id + "' cannot be in the main view: " + why);
    } else {
      set_front(g, app, id, false);
    }
  };
  std::set<std::string> planned;
  for (const ScenePlan &p : scene_plan_) {
    if (p.repeat || !top(p.scope) || !app_running(p.scope))
      continue;
    planned.insert(p.scope);
    if (p.entry.empty()) {
      if (p.scene && p.scene->view == "main" && load_views_applied_.insert(p.scope).second)
        view_named(app_id_of(p.scope), "main");
      continue;
    }
    const std::string v = read_string(app, p.entry + sep + "view");
    std::string &seen = entry_views_[p.scope];
    if (v != seen) {
      const bool moved = !seen.empty(); // not its first sight, as it opens
      seen = v;
      if (v == "main" || v == "window")
        view_named(app_id_of(p.scope), v);
      if (v == "window" && moved) // SH20 F1 its windows take the focus (the gate is held here)
        activations_.push_back(p.scope);
    }
  }
  for (auto it = entry_views_.begin(); it != entry_views_.end();) // closed or quit: forgotten,
    it = planned.count(it->first) ? std::next(it) : entry_views_.erase(it); // so reopened, it asks
  // A front: that names what it cannot show goes back to empty, said why (a program wrote it, or
  // its application lost its scene or closed).
  std::string front = g.front_key.empty() ? std::string() : read_string(app, g.front_key);
  if (!front.empty() && !g.showable.count(front)) {
    std::string why = why_not_shown(g, front);
    if (why.empty())
      why = "no application of that id is open";
    warn_once("ari: '" + front + "' cannot be in the main view: " + why);
    set_front(g, app, std::string(), false);
    front.clear();
  }
  // Each entry's `view` says where it is now.
  for (const ScenePlan &p : scene_plan_) {
    if (p.entry.empty() || !planned.count(p.scope))
      continue;
    const std::string key = p.entry + sep + "view";
    const std::string now = app_id_of(p.scope) == front ? "main" : "window";
    const std::string v = read_string(app, key);
    if (v != now && (now == "main" || !v.empty())) {
      write<std::string>(app, key, now);
      entry_views_[p.scope] = now;
    }
  }
}

void Runtime::Impl::escape_hold() {
  if (!escape_down_)
    return;
  if (escape_since_ < 0.0)
    escape_since_ = frame_t;
  if (escape_fired_ || frame_t - escape_since_ < kEscapeHold)
    return;
  escape_fired_ = true; // one a hold
  const std::string sub = front_shown();
  if (sub.empty())
    return;
  std::lock_guard<std::mutex> lock(view_gate_->m);
  give_back_front(*view_gate_, app, app_id_of(sub)); // the user's: nothing sends it back
}

void Runtime::Impl::note_main_view_input(const InputEvent &ev, std::uint64_t serial) {
  if (ev.is_keyboard() && canonical_key(ev.key) == canonical_key("Escape")) {
    if (ev.kind != InputEvent::Kind::KeyDown) {
      escape_down_ = false;
    } else if (!escape_down_) { // its auto-repeat keeps the hold it started
      escape_down_ = true;
      escape_since_ = -1.0;
      escape_fired_ = false;
    }
  }
  // SH20 F3 a press on the main view (over no window, not the host's UI's), and a press the host's
  // UI took, by their serials: the later one wins.
  if (ev.kind == InputEvent::Kind::MouseButtonDown) {
    if (ev.ui)
      last_ui_press_ = serial;
    else if (!hover_scope_)
      last_main_press_ = serial;
  }
  // ARIADNE_CANVAS.md 5.1 the main window's canvas: the pointer over no window, and a gesture that
  // began there, followed to its end wherever the pointer goes.
  MainPointer &m = main_pointer_;
  switch (ev.kind) {
  case InputEvent::Kind::MouseMove:
    m.over = !ev.ui;
    m.x = ev.x;
    m.y = ev.y;
    if (m.down) {
      const float dx = m.x - m.x0, dy = m.y - m.y0;
      m.moved = m.moved || dx * dx + dy * dy > 9.0f; // 3 px, ImGui's click distance
    }
    break;
  case InputEvent::Kind::MouseButtonDown:
    m.over = !ev.ui;
    m.x = ev.x;
    m.y = ev.y;
    if (!ev.ui && !m.down && ev.button == 1) { // the left button, as a canvas: widget takes
      m.down = true;
      m.button = ev.button;
      m.x0 = ev.x;
      m.y0 = ev.y;
      m.moved = false;
      m.started = true;
    }
    break;
  case InputEvent::Kind::MouseButtonUp:
    if (m.down && ev.button == m.button) {
      m.down = false;
      m.ended = true;
      m.clicked = m.clicked || !m.moved;
    }
    break;
  default:
    break;
  }
}

CanvasEvent Runtime::Impl::main_canvas_event(const std::array<float, 4> &area) {
  MainPointer &m = main_pointer_;
  const float sx = area[2] > 0.0f ? area[2] : 1.0f, sy = area[3] > 0.0f ? area[3] : 1.0f;
  CanvasEvent e;
  e.box_w = area[0];
  e.box_h = area[1];
  e.hovered = m.over;
  e.x = m.x / sx;
  e.y = m.y / sy;
  e.dx = m.down || m.ended ? (m.x - m.x0) / sx : 0.0f;
  e.dy = m.down || m.ended ? (m.y - m.y0) / sy : 0.0f;
  e.clicked = m.clicked;
  e.drag_started = m.started;
  e.dragging = m.down && m.moved;
  e.drag_ended = m.ended;
  e.button = m.down || m.ended || m.clicked ? m.button : 0;
  m.started = m.ended = m.clicked = false;
  return e;
}

// 4.14 app_settings: the pages of its section the running applications add, the document's own
// first (it runs alone, or its own pages sit beside the applications'), then each application's in
// the order it opened (a static load: first, in tree order). A main_window page shows only while
// its application is in front: the document's while no application is.
void Runtime::Impl::emit_app_settings(const Widget &w) {
  const std::string &section = w.bind;
  const std::string fk = front_path();
  const std::string front = fk.empty() ? std::string() : read_string(app, fk);
  struct Item {
    std::string scope, name;
    const SettingsPage *page = nullptr;
    const FunctionScope *functions = nullptr;
    std::uint64_t order = 0;
  };
  std::vector<Item> items;
  const auto add = [&](const Widget &m, const std::string &scope, std::uint64_t order) {
    if (!m.contributes || m.contributes->pages.empty())
      return;
    const bool own = scope == prefix;
    if (!own && (!app_running(scope) || !grant_holds(scope, "extend.settings")))
      return;
    if (section == "main_window" && (own ? !front.empty() : app_id_of(scope) != front))
      return;
    std::string name = own ? root.app_name : std::string();
    if (!own) {
      const auto it = mount_names.find(scope);
      name = it != mount_names.end() && !it->second.empty()
                 ? it->second
                 : (!m.app_name.empty() ? m.app_name : app_id_of(scope));
    }
    for (const SettingsPage &pg : m.contributes->pages)
      if (pg.section == section)
        items.push_back({scope, name, &pg, m.functions.get(), order});
  };
  add(root, prefix, 0);
  for (const WindowsMenuPlan::Contributor &c : windows_menu.contributors) {
    const auto slot = mount_slots_.find(c.scope);
    add(*c.mount, c.scope, slot != mount_slots_.end() ? slot->second.opened : 0);
  }
  std::stable_sort(items.begin(), items.end(),
                   [](const Item &a, const Item &b) { return a.order < b.order; });
  for (std::size_t k = items.size(); k-- > 0;) // the last first: the first is drawn first
    push_then([this, k, it = items[k]] {
      std::string title = it.name;
      if (!it.page->title.empty())
        title += title.empty() ? it.page->title : " — " + it.page->title;
      const std::string id = "app_settings|" + it.scope + "|" + it.page->title;
      if (!backend->begin_section(title.c_str(), id.c_str()))
        return;
      emit_path.push_back(kSettingsPagePath + k);
      backend->push_id(id.c_str());
      // The application's scope and functions (the document's own page needs neither pushed).
      const PushedScope in =
          it.scope != prefix ? push_scope(it.scope, it.functions) : PushedScope{};
      push_then([this, in] { // after the page
        pop_scope(in);
        backend->pop_id();
        emit_path.pop_back();
        backend->end_section();
      });
      begin_emit(it.page->body);
    });
}

// ARIADNE_SHELL.md 4.2 the verbs, on the document that calls them (`scope` its programs' prefix):
//   (app-open URI [AS [ARGS]])  write the entry <slot>.<AS> (uri, and args.<name> from the ARGS
//                               dict) in the document's own first mounts: slot, and return AS;
//                               without AS one is made from the URI's name, and an entry already
//                               open on the same URI is returned as it is
//   (app-close AS)              remove the entry; #t when there was one
// A mounted document's programs get an error from these; its (app-open) and (app-info) are bound
// over them by bind_open_verbs, which its shell answers under request.open (4.12, SH14).
void Runtime::Impl::bind_mount_verbs(const cvc::state_exec::environment_ptr &env,
                                     const std::string &scope) const {
  namespace se = cvc::state_exec;
  const bool own = scope == prefix;
  cvc::app *const on_app = &app;
  const auto check = [own, slot_key = doc_slot_](const char *verb) {
    if (!own)
      throw se::dsl_error("PermissionError",
                          std::string(verb) +
                              ": a mounted document opens and closes no applications without "
                              "a grant (docs/roadmap/ARIADNE_SHELL.md 4.12, request.open)");
    std::string key = slot_key->get();
    if (key.empty())
      throw se::dsl_error("RuntimeError",
                          std::string(verb) + ": this document has no mounts: slot");
    return key;
  };
  se::builtins::register_fn(
      env, "app-open", [on_app, check](std::span<const se::value_t> args) -> se::value_t {
        const std::string key = check("app-open");
        if (args.empty() || args.size() > 3)
          throw se::dsl_error("TypeError", "app-open: expected (app-open URI [AS [ARGS]])");
        const auto *uri = std::get_if<std::string>(&args[0].v);
        if (!uri || uri->empty())
          throw se::dsl_error("TypeError", "app-open: URI is a string");
        // ARGS checked before anything is written, so a bad call leaves the slot as it was.
        const se::dict_ptr *given = nullptr;
        if (args.size() > 2 && !std::holds_alternative<std::monostate>(args[2].v)) {
          given = std::get_if<se::dict_ptr>(&args[2].v);
          if (!given || !*given)
            throw se::dsl_error("TypeError", "app-open: ARGS is a dict");
        }
        cvc::state &tree = cvc::state::instance(*on_app);
        const std::string sep = cvc::state::SEPARATOR;
        std::string as;
        if (args.size() > 1 && !std::holds_alternative<std::monostate>(args[1].v)) {
          const auto *s = std::get_if<std::string>(&args[1].v);
          if (!s)
            throw se::dsl_error("TypeError", "app-open: AS is a string");
          as = *s;
          if (!clean_mount_id(as))
            throw se::dsl_error("ValueError", "app-open: AS '" + as +
                                                  "' is not an id ([A-Za-z0-9_], not starting "
                                                  "with a digit)");
        } else {
          // One already open on this URI is the one asked for (4.9: picking a running one).
          cvc::state *slot = tree.findDescendant(key);
          if (slot)
            for (const std::string &c : slot->childNames())
              if (read_string(*on_app, key + sep + c + sep + "uri") == *uri)
                return se::value_t(c);
          // Taken: an entry with a uri. A child without one (its budget set ahead, say) is free.
          const auto taken = [&](const std::string &id) {
            return slot && !read_string(*on_app, key + sep + id + sep + "uri").empty();
          };
          const std::string base = mount_id_from_uri(*uri);
          as = base;
          for (int n = 2; taken(as); ++n)
            as = base + "_" + std::to_string(n);
        }
        const std::string entry = key + sep + as;
        try {
          if (cvc::state *old = tree.findDescendant(entry))
            old->removeChild("args"); // its args are the ones given now
        } catch (const std::exception &) {
        }
        if (given)
          for (const auto &[name, v] : **given) {
            const se::value_t &value = v;
            const auto *s = std::get_if<std::string>(&value.v);
            write<std::string>(*on_app, entry + sep + "args" + sep + name,
                               s ? *s : se::to_string(value));
          }
        write<std::string>(*on_app, entry + sep + "uri", *uri); // last: the entry is whole
        return se::value_t(as);
      });
  se::builtins::register_fn(
      env, "app-close", [on_app, check](std::span<const se::value_t> args) -> se::value_t {
        const std::string key = check("app-close");
        if (args.size() != 1)
          throw se::dsl_error("TypeError", "app-close: expected (app-close AS)");
        const auto *as = std::get_if<std::string>(&args[0].v);
        if (!as)
          throw se::dsl_error("TypeError", "app-close: AS is a string");
        try {
          if (cvc::state *slot = cvc::state::instance(*on_app).findDescendant(key))
            return se::value_t(slot->removeChild(*as));
        } catch (const std::exception &) {
        }
        return se::value_t(false);
      });
  // ARIADNE_SHELL.md 4.9 (app-info URI): what the shell shows of a document without running any
  // of it, read from its meta: block: {ok, uri, name, description, icons: [{src, size}]}, each
  // icon's src a URI against the document's directory; {ok: #f, error} when it cannot be read. A
  // local document only for now: one from the network is read when it is fetched (SH13).
  se::builtins::register_fn(
      env, "app-info", [on_app, own](std::span<const se::value_t> args) -> se::value_t {
        if (!own)
          throw se::dsl_error("PermissionError",
                              "app-info: a mounted document reads no other document's meta: "
                              "(docs/roadmap/ARIADNE_SHELL.md 4.9)");
        if (args.size() != 1)
          throw se::dsl_error("TypeError", "app-info: expected (app-info URI)");
        const auto *uri = std::get_if<std::string>(&args[0].v);
        if (!uri || uri->empty())
          throw se::dsl_error("TypeError", "app-info: URI is a string");
        const auto failed = [](std::string why) {
          return se::make_dict(
              {{"ok", se::value_t(false)}, {"error", se::value_t(std::move(why))}});
        };
        const std::string scheme = parse_uri(*uri).scheme;
        if (scheme == "http" || scheme == "https")
          return failed("app-info: '" + *uri +
                        "' is on the network; a remote document's meta: is read when it is "
                        "fetched (docs/roadmap/ARIADNE_SHELL.md SH13)");
        const AppInfo info = read_app_info(*on_app, *uri);
        if (!info.ok)
          return failed(info.error);
        std::vector<se::value_t> icons;
        for (const AppIcon &i : info.meta.icons)
          icons.push_back(se::make_dict(
              {{"src", se::value_t(i.src)}, {"size", se::value_t(static_cast<int64_t>(i.size))}}));
        return se::make_dict({{"ok", se::value_t(true)},
                              {"uri", se::value_t(info.canonical)},
                              {"name", se::value_t(info.meta.name)},
                              {"description", se::value_t(info.meta.description)},
                              {"icons", se::make_list(std::move(icons))}});
      });
  // ARIADNE_SHELL.md 4.14 the main window:
  //   (app-request-view "main"|"window")  an application asks to take over the main window
  //                                       (granted, asked or refused, as the document's override
  //                                       and its request.main_view say), or gives it back
  //   (app-view AS "main"|"window")       the document's own: puts application AS in front, or
  //                                       takes it back, whatever the override says (the user's)
  {
    const std::string app_scope = outer_app_scope(prefix, scope);
    // Whether it holds request.main_view as this program starts; a request reads the gate's
    // answer, which the frames keep as its grants stand, once a frame has seen it.
    const bool may_ask = !app_scope.empty() && grant_holds(app_scope, "request.main_view");
    std::string name = app_scope.empty() ? std::string() : app_id_of(app_scope);
    if (const auto it = mount_names.find(app_scope); it != mount_names.end() && !it->second.empty())
      name = it->second;
    std::shared_ptr<ViewGate> gate = view_gate_;
    const std::string doc = prefix;
    const std::string allow_event = std::string(kAppEvent) + "mainview:" + app_scope;
    const auto where = [](std::span<const se::value_t> args, const char *verb, std::size_t at) {
      const auto *s = args.size() > at ? std::get_if<std::string>(&args[at].v) : nullptr;
      if (!s || (*s != "main" && *s != "window"))
        throw se::dsl_error("TypeError", std::string(verb) + ": expected \"main\" or \"window\"");
      return *s;
    };
    se::builtins::register_fn(
        env, "app-request-view",
        [on_app, gate, doc, app_scope, may_ask, name, allow_event,
         where](std::span<const se::value_t> args) -> se::value_t {
          if (args.size() != 1)
            throw se::dsl_error(
                "TypeError", "app-request-view: expected (app-request-view \"main\"|\"window\")");
          const std::string to = where(args, "app-request-view", 0);
          if (app_scope.empty())
            return se::value_t(std::string("granted")); // the document's own main window
          if (to == "window") {
            std::lock_guard<std::mutex> lock(gate->m);
            give_back_front(*gate, *on_app, app_id_of(app_scope));
            return se::value_t(std::string("granted"));
          }
          return se::value_t(
              request_main_view(*on_app, *gate, doc, app_scope, name, may_ask, allow_event));
        });
    se::builtins::register_fn(
        env, "app-view",
        [on_app, gate, own, where,
         requests = app_requests_](std::span<const se::value_t> args) -> se::value_t {
          if (!own)
            throw se::dsl_error("PermissionError",
                                "app-view: a mounted document moves no application; it asks with "
                                "(app-request-view) (docs/roadmap/ARIADNE_SHELL.md 4.14)");
          if (args.size() != 2)
            throw se::dsl_error("TypeError",
                                "app-view: expected (app-view AS \"main\"|\"window\")");
          const auto *as = std::get_if<std::string>(&args[0].v);
          if (!as || as->empty())
            throw se::dsl_error("TypeError", "app-view: AS is a string");
          const std::string to = where(args, "app-view", 1);
          std::lock_guard<std::mutex> lock(gate->m);
          if (gate->front_key.empty())
            throw se::dsl_error("RuntimeError", "app-view: this document has no front: key");
          if (to == "main") {
            // SH6 (4.4): only an application with a scene this host draws, named when it is not.
            const std::string why = why_not_shown(*gate, *as);
            if (!why.empty())
              throw se::dsl_error("RuntimeError", "app-view: '" + *as + "': " + why);
            set_front(*gate, *on_app, *as, false); // SH20 F1 the user's: it takes the focus
          } else {
            give_back_front(*gate, *on_app, *as);
            std::lock_guard<std::mutex> rl(requests->m); // F1 its windows take the focus
            requests->windows.push_back(*as);
          }
          gate->by_request.clear(); // the user's choice, which never is sent back
          return se::value_t(true);
        });
    // ARIADNE_SHELL_SH18b.md 2 the main window's look:
    //   (app-set-main-window [LOOK])  an application asks to change the look to LOOK, a dict of
    //                                 its leaves: granted (written at the next frame), asked (the
    //                                 user is asked) or refused, the reason warned once in its
    //                                 scope. With no LOOK it asks for nothing and answers what a
    //                                 request would get now.
    //   (app-put-back-main-window)    the document's own: the look as it was before an
    //                                 application changed it (#f when none did)
    const bool may_set = !app_scope.empty() && grant_holds(app_scope, "request.main_window");
    const std::string answer_key = app_scope.empty() ? std::string()
                                                     : resolve_bind(prefix, grants_key(app_scope)) +
                                                           cvc::state::SEPARATOR + "main_window";
    // Where its relative paths resolve: its document's directory, or its link's.
    std::string base;
    if (const auto s = mount_slots_.find(app_scope); s != mount_slots_.end()) {
      if (!s->second.source.url.empty())
        base = s->second.source.url.substr(0, s->second.source.url.rfind('/') + 1);
      else if (!s->second.canonical.empty() && s->second.canonical.find("://") == std::string::npos)
        base = std::filesystem::path(s->second.canonical).parent_path().generic_string();
    }
    std::shared_ptr<OpenGate> opens = open_gate_;
    const std::string answer_event = std::string(kAppEvent) + "mainwindow:" + app_scope;
    se::builtins::register_fn(
        env, "app-set-main-window",
        [on_app, gate, opens, doc, app_scope, may_set, name, answer_key, base,
         answer_event](std::span<const se::value_t> args) -> se::value_t {
          if (args.size() > 1)
            throw se::dsl_error("TypeError",
                                "app-set-main-window: expected (app-set-main-window [LOOK])");
          if (app_scope.empty())
            throw se::dsl_error("PermissionError",
                                "app-set-main-window: the document's own programs write its "
                                "main_window: leaves themselves; an application asks "
                                "(docs/roadmap/ARIADNE_SHELL_SH18b.md)");
          const se::dict_ptr *look = nullptr;
          if (!args.empty() && !std::holds_alternative<std::monostate>(args[0].v)) {
            look = std::get_if<se::dict_ptr>(&args[0].v);
            if (!look || !*look)
              throw se::dsl_error("TypeError", "app-set-main-window: LOOK is a dict");
            if ((*look)->empty())
              look = nullptr; // asks for nothing
          }
          // LOOK and its sources are read before the gate is held: the network policy and the
          // sandbox are read on this thread.
          MainViewGate::Leaves leaves;
          std::string why_look;
          if (look)
            why_look = read_look(*on_app, app_scope, base, *look, leaves);
          // 9.2 whose credentials LOOK names, kept as it asks: the look outlives the application.
          ScopePrincipal as = scope_principal(*on_app, app_scope);
          // Within a second of its own input (a click or a key in its window, or in a document
          // it mounts), as request.open counts it.
          bool recent = false;
          {
            std::lock_guard<std::mutex> lock(opens->m);
            const auto now = std::chrono::steady_clock::now();
            for (const auto &[who, when] : opens->input)
              recent = recent || (path_under(who, app_scope) &&
                                  std::chrono::duration<double>(now - when).count() <=
                                      OpenGate::kInputWindow);
          }
          std::lock_guard<std::mutex> lock(gate->m);
          std::string why;
          const std::string answer =
              look_answer(*on_app, *gate, app_scope, may_set, answer_key, why);
          if (!look)
            return se::value_t(answer);
          if (why.empty())
            why = why_look;
          if (!why.empty()) {
            const std::string text = name + ": (app-set-main-window) was refused: " + why;
            if (gate->look_warned.insert(app_scope + '\n' + text).second)
              gate->look_warns.emplace_back(app_scope, text);
            return se::value_t(std::string("refused"));
          }
          MainViewGate::LookAsk &a = gate->looks[app_scope];
          a.name = name;
          a.as = std::move(as);
          if (answer == "granted") {
            a.held = std::move(leaves); // the latest wins; the frame writes it
            return se::value_t(answer);
          }
          // Asked: the latest look waits, and the user is asked once while the question stands:
          // in the dialog at once after its own input, else in a notice whose click opens it.
          a.waiting = std::move(leaves);
          if (a.dialog)
            return se::value_t(answer);
          const bool noticed = notice_up(*on_app, a.notice);
          if (recent) {
            if (noticed)
              cvc::notify_clear(*on_app, a.notice);
            a.notice = 0;
            a.dialog = true;
            return se::value_t(answer);
          }
          if (noticed)
            return se::value_t(answer);
          cvc::notification n;
          n.text = name + " asks to change the main window. Click to answer.";
          n.level = 0;
          n.source = name;
          n.path = app_scope;
          n.on = answer_event;
          n.scope = doc;
          a.notice = cvc::notify(*on_app, std::move(n));
          return se::value_t(answer);
        });
    se::builtins::register_fn(
        env, "app-put-back-main-window",
        [on_app, gate, own](std::span<const se::value_t> args) -> se::value_t {
          if (!own)
            throw se::dsl_error("PermissionError",
                                "app-put-back-main-window: the main window's look is the "
                                "user's; an application asks with (app-set-main-window) "
                                "(docs/roadmap/ARIADNE_SHELL_SH18b.md)");
          if (!args.empty())
            throw se::dsl_error("TypeError",
                                "app-put-back-main-window: expected (app-put-back-main-window)");
          std::lock_guard<std::mutex> lock(gate->m);
          return se::value_t(put_back_look(*on_app, *gate));
        });
  }
  // ARIADNE_SHELL.md 4.6 the document's own applications (its first mounts: slot's entries, else
  // its load:s by id): which one the keys go to, and a signal passed on, both taken by the next
  // drain. A mounted document's programs may do neither: the focus and the signals are its
  // parent's to give.
  const auto mine = [own](const char *verb) {
    if (!own)
      throw se::dsl_error("PermissionError",
                          std::string(verb) + ": a mounted document moves no focus and passes on "
                                              "no signals (docs/roadmap/ARIADNE_SHELL.md 4.6)");
  };
  const auto id_arg = [](const char *verb, const se::value_t &v, bool empty_ok) {
    const auto *s = std::get_if<std::string>(&v.v);
    if (!s)
      throw se::dsl_error("TypeError", std::string(verb) + ": AS is a string");
    if (!(empty_ok && s->empty()) && !clean_mount_id(*s))
      throw se::dsl_error("ValueError", std::string(verb) + ": AS '" + *s +
                                            "' is not an id ([A-Za-z0-9_], not starting with a "
                                            "digit)");
    return *s;
  };
  se::builtins::register_fn(
      env, "app-focus",
      [mine, id_arg, requests = app_requests_](std::span<const se::value_t> args) -> se::value_t {
        mine("app-focus");
        if (args.size() != 1)
          throw se::dsl_error("TypeError", "app-focus: expected (app-focus AS), \"\" for none");
        const std::string as = id_arg("app-focus", args[0], true);
        std::lock_guard<std::mutex> lock(requests->m);
        requests->focus = as;
        return se::value_t(true);
      });
  se::builtins::register_fn(
      env, "app-signal",
      [mine, id_arg, requests = app_requests_](std::span<const se::value_t> args) -> se::value_t {
        mine("app-signal");
        if (args.size() != 2)
          throw se::dsl_error("TypeError", "app-signal: expected (app-signal AS NAME)");
        const std::string as = id_arg("app-signal", args[0], false);
        const auto *name = std::get_if<std::string>(&args[1].v);
        if (!name || signal_name(*name).size() <= 3)
          throw se::dsl_error("TypeError", "app-signal: NAME is a signal's name (\"SIGTERM\")");
        std::lock_guard<std::mutex> lock(requests->m);
        requests->signals.emplace_back(as, signal_name(*name));
        return se::value_t(true);
      });
}

bool Runtime::Impl::bell_on_by_default() const {
  return windows_menu.bell_setting >= 0 ? windows_menu.bell_setting == 1 : notify_default;
}

namespace {
// §5.24 who an entry posted from `path` came from: the mount `path` is in (the deepest) among
// `mounts` (composed prefix -> name), named as the document named it; "" for the document itself
// or the host.
std::string mount_source(const std::map<std::string, std::string> &mounts,
                         const std::string &path) {
  std::string best_prefix, best;
  for (const auto &[p, name] : mounts)
    if ((path == p || (path.size() > p.size() && path.compare(0, p.size(), p) == 0 &&
                       path[p.size()] == cvc::state::SEPARATOR[0])) &&
        p.size() > best_prefix.size()) {
      best_prefix = p;
      best = name;
    }
  return best;
}
} // namespace

std::string Runtime::Impl::notify_source(const std::string &path) const {
  return mount_source(mount_names, path);
}

Runtime::Impl::NotifyScope Runtime::Impl::notify_scope(const std::string &scope) const {
  return NotifyScope{scope, notify_source(scope), mount_names};
}

namespace {
constexpr int kBellShown = 8; // the newest entries the bell's menu lists

std::chrono::system_clock::time_point epoch_time(double seconds) {
  return std::chrono::system_clock::time_point(
      std::chrono::duration_cast<std::chrono::system_clock::duration>(
          std::chrono::duration<double>(seconds)));
}

// An entry as a line: unread mark, level, source, its first line of text (cut at 80 characters),
// how many times it came, and when (`time_fmt`).
std::string notify_line(const cvc::notification_entry &e, const std::string &source, bool unicode,
                        const char *time_fmt) {
  std::string line = e.read ? "  " : (unicode ? "\xE2\x80\xA2 " : "* "); // a bullet: unread
  if (e.level >= 2)
    line += std::string(icon_glyph("error", unicode)) + " ";
  else if (e.level == 1)
    line += std::string(icon_glyph("warning", unicode)) + " ";
  if (!source.empty())
    line += source + ": ";
  std::string text = e.text.substr(0, e.text.find('\n'));
  if (text.size() > 80) {
    std::size_t cut = 77;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
      --cut; // not inside a UTF-8 sequence
    text = text.substr(0, cut) + "...";
  }
  line += text;
  if (e.repeat > 1)
    line += " (x" + std::to_string(e.repeat) + ")";
  line += "  " + local_time(epoch_time(e.time), time_fmt);
  return line;
}
} // namespace

void Runtime::Impl::emit_tray_items(const TrayEntry &icon) {
  if (icon.bell)
    emit_bell_items();
  else if (icon.w)
    emit_children(*icon.w);
}

// §5.24 the bell's menu: the newest entries (a click marks one read and runs its on:), then Mark
// all read, Clear all, and Show all..., which opens the Notifications window.
void Runtime::Impl::emit_bell_items() {
  Backend &b = *backend;
  const std::vector<cvc::notification_entry> all = cvc::notifications(app);
  int shown = 0;
  for (auto it = all.rbegin(); it != all.rend() && shown < kBellShown; ++it, ++shown) {
    const std::string line =
        notify_line(*it, it->source.empty() ? notify_source(it->path) : it->source,
                    b.unicode_glyphs(), "%H:%M");
    b.push_id(("##notify." + std::to_string(it->id)).c_str());
    b.next_item_copy(it->text); // §5.28 a right-click copies the whole message
    if (b.menu_item_action(line.c_str()))
      queued_events.push_back(
          {kNotifyEvent + std::string("open:") + std::to_string(it->id), prefix});
    b.pop_id();
  }
  if (all.size() > static_cast<std::size_t>(kBellShown))
    b.text_line(("and " + std::to_string(all.size() - kBellShown) + " more").c_str());
  b.separator();
  if (b.menu_item_action("Mark all read"))
    queued_events.push_back({kNotifyEvent + std::string("read_all"), prefix});
  if (b.menu_item_action("Clear all"))
    queued_events.push_back({kNotifyEvent + std::string("clear_all"), prefix});
  if (b.menu_item_action("Show all..."))
    queued_events.push_back({kNotifyEvent + std::string("show"), prefix});
}

// §5.24 the Notifications window, while its tree._notifications.open is 1 (Show all... sets it;
// its X clears it): every entry, newest first, under Mark all read and Clear all.
void Runtime::Impl::emit_notify_window() {
  const std::string open = resolve(std::string("tree.") + kNotifyWindowId + ".open");
  if (read_bool_or_seed(app, open, 0) == 0)
    return;
  const cvc::notify_summary s = cvc::notify_status(app);
  if (s.rev != notify_window_rev || notify_window.kind != Kind::Window) {
    std::vector<Widget> kids;
    Widget row = group({button("Mark all read", kNotifyEvent + std::string("read_all")),
                        button("Clear all", kNotifyEvent + std::string("clear_all"))});
    row.layout.kind = LayoutKind::Horizontal;
    kids.push_back(std::move(row));
    kids.push_back(separator());
    const std::vector<cvc::notification_entry> all = cvc::notifications(app);
    if (all.empty())
      kids.push_back(text("No notifications."));
    for (auto it = all.rbegin(); it != all.rend(); ++it) {
      kids.push_back(
          text(notify_line(*it, it->source.empty() ? notify_source(it->path) : it->source,
                           backend->unicode_glyphs(), "%d %b %H:%M:%S")));
      kids.back().copy = it->text; // §5.28 a right-click copies the whole message
    }
    Widget w = window("Notifications", std::move(kids));
    w.id = kNotifyWindowId;
    w.closable = true;
    notify_window = std::move(w);
    notify_window_rev = s.rev;
  }
  emit(notify_window);
}

bool Runtime::Impl::bare_event_allowed(const QueuedAction &a) {
  // The Runtime's own events (kAppEvent's and kNotifyEvent's: an ask's Allow, a Permissions tick,
  // the sheet's answers, an application's Quit) are queued in the document's own scope, by its own
  // windows, menus and notices. From a mount's scope one is text a document wrote, not the user's
  // answer.
  if (!a.event.empty() && a.event.front() == '\x1F') {
    if (a.prefix == prefix)
      return true;
    warn_once("ari: a bare-name action at '" + a.prefix +
              "' names one of the Runtime's own events; it was refused");
    return false;
  }
  // A host handler (Runtime::on): a sandboxed scope reaches one as it would the verb of that name,
  // when it is safe or granted by name (ARIADNE_SHELL.md 4.12, SH12). A name with no handler does
  // nothing either way.
  if (!handlers.count(a.event))
    return true;
  const ScopePrincipal who = scope_principal(app, a.prefix);
  if (sandbox_verb_allowed(who, a.event))
    return true;
  const std::string why = sandbox_verb_refusal(who.principal, a.event);
  warn_once("ari: a bare-name action at '" + a.prefix + "': " + why);
  sandbox_notify(app, a.prefix, "Refused " + why);
  return false;
}

int Runtime::Impl::bring_to_front(const std::string &scope, bool behind, std::string *last) {
  // SH20 F2 the Runtime's own raise takes the focus, and *last is the one that will: a window that
  // drew in the last frame, or the scene's window coming back. One open that does not draw (its
  // visible_when: false) is raised as before, but takes nothing.
  const auto raise = [&](const std::string &at, bool coming_back) {
    write<std::string>(app, at, "1");
    if (behind)
      raise_behind_.insert(at);
    if (!coming_back && !drawn_last(at))
      return;
    if (!behind)
      runtime_raises_[at] = 0;
    if (last)
      *last = at;
  };
  int raised = 0;
  // SH20 F4 its scene's window comes back with it when it leaves the main view: listed again once
  // its scene shows there, so raised now while it still reads main and it is no longer in front.
  const std::string front = front_scope();
  for (const WindowsMenuPlan::Item &it : windows_menu.items) {
    if (!path_under(it.open_path, scope) || read_bool_or(app, it.open_path, 1) == 0)
      continue;
    const bool back =
        !it.when_path.empty() && front != scope && read_string(app, it.when_path) == "main";
    if (windows_menu_listed(it) || back) {
      raise(it.raise_path, back);
      ++raised;
    }
  }
  for (const RepeatedWindow &r : repeated_windows())
    if (path_under(r.open_path, scope) && read_bool_or(app, r.open_path, 1) != 0) {
      raise(r.raise_path, false);
      ++raised;
    }
  // Then the sheet or the ask showing, which the frame draws after every document's window: over
  // them again. A §5.32 dialog, the file picker and a modal window go over the rest every frame.
  if (behind && raised > 0 && !sheet_shown_.empty())
    raise(resolve_bind(prefix, std::string("tree.") + kSheetWindowId + ".raise"), true);
  if (behind && raised > 0 && ask_shown_)
    raise(resolve_bind(prefix, std::string("tree.") + kAskWindowId + ".raise"), true);
  return raised;
}

bool Runtime::Impl::prompt_showing() const {
  const bool dialog = std::any_of(dialogs->stack.begin(), dialogs->stack.end(),
                                  [](const DialogHub::Open &o) { return o.dialog->active(); });
  return !sheet_shown_.empty() || ask_shown_ || dialog || file_pick->composed.active() ||
         !modal_top_.empty();
}

// ---- ARIADNE_SHELL_SH20.md, spec §6.1: the focus follows the front ----

std::string Runtime::Impl::modal_owner() const {
  if (modal_runtime_ || modal_top_.empty())
    return std::string(); // a dialog or the file picker is the reader's: the document's
  const std::size_t at = modal_top_.find('@');
  return at == std::string::npos ? std::string() : app_of(modal_top_.substr(at + 1));
}

void Runtime::Impl::push_focus(const FocusEntry &e, bool tail) {
  std::erase_if(focus_history_, [&](const FocusEntry &x) {
    if (x.on != e.on)
      return false;
    if (e.on == FocusOn::Window)
      return x.win.raise_path == e.win.raise_path;
    return e.on == FocusOn::Main || x.win.app == e.win.app; // one main view; None by application
  });
  if (tail)
    focus_history_.push_back(e);
  else
    focus_history_.push_front(e);
  while (focus_history_.size() > kFocusHistory)
    focus_history_.pop_back();
}

void Runtime::Impl::lift_prompt_over() {
  const auto lift = [&](const char *id) {
    const std::string at = resolve_bind(prefix, std::string("tree.") + id + ".raise");
    write<std::string>(app, at, "1");
    raise_behind_.insert(at);
  };
  if (!sheet_shown_.empty())
    lift(kSheetWindowId);
  if (ask_shown_)
    lift(kAskWindowId);
}

void Runtime::Impl::activate_main(const std::string &sub) {
  if (modal_active()) { // F5 kept for when the last modal prompt closes
    pending_ = {PendingAct::Kind::Main, sub};
    return;
  }
  focus_on_ = FocusOn::Main;
  focused_app_ = sub;
  focus_window_.reset();
  if (backend)
    backend->focus_main_view();
  main_view_told_ = true;
  attention_.erase(attention_app_of(sub));
  if (sub.empty() || mount_scene_drawn(sub))
    scene_focus_ = sub; // arigl's Settings follow the main view's scene
  push_focus({FocusOn::Main, FocusWin{std::string(), std::string(), sub}});
}

void Runtime::Impl::take_focus_window(const FocusWin &w) {
  write<std::string>(app, w.raise_path, "1");
  runtime_raises_[w.raise_path] = 0;
  focus_on_ = FocusOn::Window;
  focus_window_ = w;
  focused_app_ = w.app;
  attention_.erase(attention_app_of(w.app));
  push_focus({FocusOn::Window, w});
  if (!is_prompt_raise(w.raise_path))
    lift_prompt_over(); // F0 the sheet or the ask back over it, not over itself
}

bool Runtime::Impl::is_prompt_raise(const std::string &raise_path) const {
  return raise_path == resolve_bind(prefix, std::string("tree.") + kSheetWindowId + ".raise") ||
         raise_path == resolve_bind(prefix, std::string("tree.") + kAskWindowId + ".raise");
}

int Runtime::Impl::activate_app(const std::string &sub) {
  if (sub.empty()) {
    activate_main(std::string());
    return 0;
  }
  if (modal_active()) {
    // F5 the owner of the top modal window: that window takes the focus; any other comes forward
    // behind the prompt, and takes the focus when it closes.
    if (!modal_runtime_ && modal_owner() == sub) {
      if (const auto r = modal_raise_.find(modal_top_); r != modal_raise_.end()) {
        write<std::string>(app, r->second, "1");
        runtime_raises_[r->second] = 0;
      }
      return 1;
    }
    const int n = bring_to_front(sub, true);
    pending_ = {PendingAct::Kind::App, sub};
    return n;
  }
  std::string last;
  const int raised = bring_to_front(sub, false, &last);
  attention_.erase(attention_app_of(sub));
  if (!last.empty()) { // a window of its that draws takes the focus
    FocusWin w{std::string(), last, sub};
    for (const auto &[id, drawn] : last_frame_windows_)
      if (drawn.raise_path == last)
        w = drawn;
    focus_on_ = FocusOn::Window;
    focus_window_ = w;
    focused_app_ = sub;
    push_focus({FocusOn::Window, w});
    lift_prompt_over();
  } else if (sub == front_shown()) {
    activate_main(sub);
  } else { // F1 no window open, not in front: it holds the focus on no window
    focus_on_ = FocusOn::None;
    focused_app_ = sub;
    focus_window_.reset();
    if (backend)
      backend->focus_no_window();
    main_view_told_ = true;
    push_focus({FocusOn::None, FocusWin{std::string(), std::string(), sub}});
  }
  return raised;
}

bool Runtime::Impl::drawn_last(const std::string &raise_path) const {
  for (const auto &[id, w] : last_frame_windows_)
    if (w.raise_path == raise_path)
      return true;
  return false;
}

// SH20 F4 an open window of `sub`'s that draws: one that drew in the last frame, or its scene's
// window coming back as it leaves the main view.
bool Runtime::Impl::app_has_window(const std::string &sub) const {
  const std::string front = front_scope();
  for (const WindowsMenuPlan::Item &it : windows_menu.items)
    if (path_under(it.open_path, sub) && read_bool_or(app, it.open_path, 1) != 0 &&
        (drawn_last(it.raise_path) ||
         (!it.when_path.empty() && front != sub && read_string(app, it.when_path) == "main")))
      return true;
  for (const RepeatedWindow &r : const_cast<Impl *>(this)->repeated_windows())
    if (path_under(r.open_path, sub) && read_bool_or(app, r.open_path, 1) != 0 &&
        drawn_last(r.raise_path))
      return true;
  return false;
}

bool Runtime::Impl::may_take_focus(const std::string &sub) const {
  if (sub.empty() || (!focused_app_.empty() && path_under(focused_app_, sub)))
    return true; // (a) it has the focus already
  if (const auto t = input_at_.find(sub);
      t != input_at_.end() && frame_t >= t->second && frame_t - t->second <= OpenGate::kInputWindow)
    return true; // (b) its own input within the second, on the frame clock
  if (const auto o = opened_serial_.find(sub);
      o != opened_serial_.end() && o->second == input_serial_.load())
    return true; // (c) no input to anything since it opened
  return focus_on_ == FocusOn::Main && focused_app_.empty() && last_front_.empty(); // (d)
}

namespace {
// The application around `scope` (app_of), past every load: in `modules` to the one that loads it.
template <class AppOf>
std::string app_past(const std::string &scope, const std::set<std::string> &modules,
                     const AppOf &app_of) {
  std::string a = app_of(scope);
  while (!a.empty() && modules.count(a) != 0) {
    const std::size_t dot = a.rfind('.');
    a = dot == std::string::npos ? std::string() : app_of(a.substr(0, dot));
  }
  return a;
}
} // namespace

std::string Runtime::Impl::focus_app_of(const std::string &scope) const {
  return app_past(scope, load_components_, [this](const std::string &s) { return app_of(s); });
}

std::string Runtime::Impl::attention_app_of(const std::string &scope) const {
  return app_past(scope, load_unlisted_, [this](const std::string &s) { return app_of(s); });
}

void Runtime::Impl::pass_focus_on(const std::string &gone, bool quit) {
  const auto in_gone = [&](const std::string &a) {
    return !gone.empty() && !a.empty() && path_under(a, gone);
  };
  const auto to_main = [&] {
    const std::string front = front_shown();
    activate_main(attention_.count(front) ? std::string() : front);
  };
  const std::deque<FocusEntry> order = focus_history_; // taking one reorders the history
  for (const FocusEntry &e : order) {
    const std::string &a = e.win.app;
    if (e.on == FocusOn::Window) {
      if (in_gone(a) || e.win.backend_id.empty() || !last_frame_windows_.count(e.win.backend_id) ||
          (!a.empty() && (!grants_of(a) || !app_running(a))))
        continue;
      take_focus_window(e.win);
      return;
    }
    if (e.on == FocusOn::None) {
      if (a.empty() || in_gone(a) || !grants_of(a) || !app_running(a))
        continue;
      if (a == front_shown()) {
        activate_main(a);
      } else {
        focus_on_ = FocusOn::None;
        focused_app_ = a;
        focus_window_.reset();
        if (backend)
          backend->focus_no_window();
        main_view_told_ = true;
        attention_.erase(attention_app_of(a));
        push_focus(e);
      }
      return;
    }
    if (quit && in_gone(a))
      continue; // the main view it held goes with it
    to_main();
    return;
  }
  to_main();
}

void Runtime::Impl::follow_front() {
  const std::string now = front_scope();
  MainViewGate::FrontBy by = MainViewGate::FrontBy::User;
  std::uint64_t serial = 0;
  {
    std::lock_guard<std::mutex> lock(view_gate_->m);
    by = view_gate_->last_by;
    serial = view_gate_->serial;
  }
  if (now == last_front_ && serial == last_front_serial_)
    return;
  const std::string old = last_front_;
  const bool fresh = serial != last_front_serial_;
  bool took = false;
  if (!now.empty() && (now != old || fresh)) {
    // F1 the user's (or the document's: a program's write to front: bumps no serial); F2 its own
    // request takes the focus only as may_take_focus allows, else it asks for attention. Both go
    // by F2's application (section 9, finding 7): a document's own load: with no menubar: is the
    // document's, which may always take the focus.
    const std::string f2 = attention_app_of(now);
    if (!fresh || by == MainViewGate::FrontBy::User || may_take_focus(f2)) {
      activate_main(now);
      took = true;
    } else {
      attention_.insert(f2);
    }
  }
  if (!old.empty() && old != now) {
    attention_.erase(old);
    // F4b it held the focus on the main view, and nothing took it: its windows take it.
    const bool held = (focus_on_ == FocusOn::Main && focused_app_ == old) ||
                      (pending_.kind == PendingAct::Kind::Main && pending_.what == old);
    if (!took && held) {
      if (pending_.kind == PendingAct::Kind::Main && pending_.what == old)
        pending_ = PendingAct();
      if (app_has_window(old))
        activate_app(old);
      else
        pass_focus_on(old, false);
    }
  }
  last_front_ = now;
  // A grant for an application the main view cannot show yet (one opened this frame): read with its
  // cause once it shows.
  const std::string fk = front_path();
  if (!(now.empty() && fresh && !fk.empty() && !read_string(app, fk).empty()))
    last_front_serial_ = serial;
}

bool Runtime::Impl::takes_keys_now(const std::string &sub) const {
  if (sub.empty() || focused_app_ != sub)
    return false;
  const MountGrants *g = grants_of(sub);
  if (!g || !g->holds("delegate.keys") || !app_running(sub))
    return false;
  if (modal_active() && modal_owner() != sub)
    return false; // F5 a modal prompt that is not its own
  return !keyboard_scope_ || path_under(*keyboard_scope_, sub);
}

bool Runtime::Impl::takes_pads_now(const std::string &scope) const {
  if (scope != prefix)
    return takes_keys_now(scope);
  if (!focused_app_.empty() || (modal_active() && !modal_owner().empty()))
    return false;
  return !keyboard_scope_ || focus_app_of(*keyboard_scope_).empty();
}

void Runtime::Impl::forget_focus_of(const std::string &sub) {
  std::erase_if(attention_, [&](const std::string &a) { return path_under(a, sub); });
  for (std::map<std::string, std::uint64_t>::iterator e = opened_serial_.begin();
       e != opened_serial_.end();)
    e = path_under(e->first, sub) ? opened_serial_.erase(e) : std::next(e);
  for (auto e = input_at_.begin(); e != input_at_.end();)
    e = path_under(e->first, sub) ? input_at_.erase(e) : std::next(e);
  for (auto e = mount_keys_text_.begin(); e != mount_keys_text_.end();)
    e = path_under(e->first, sub) ? mount_keys_text_.erase(e) : std::next(e);
  // CV10 5.4 a gamepad's leaves stay in its state, which a quit keeps: what it last got no longer
  // counts, so the next write_pads writes them again, {} while it does not take them.
  for (auto &[scope, texts] : pads_written_)
    if (path_under(scope, sub))
      for (std::string &t : texts)
        if (!t.empty())
          t = "?";
  // F8 what its ariadne.focused leaves were last written: a restart drops its subtree, and the walk
  // makes it again, so they are written again.
  for (auto e = focused_written_.begin(); e != focused_written_.end();)
    e = path_under(e->first, sub) ? focused_written_.erase(e) : std::next(e);
  if (pending_.kind != PendingAct::Kind::Nothing && pending_.kind != PendingAct::Kind::Window &&
      !pending_.what.empty() && path_under(pending_.what, sub))
    pending_ = PendingAct();
}

void Runtime::Impl::write_focus_leaves() {
  // ariadne.focus: the focused application's scope ("includes.<as>"), as the ariadne.apps mirror
  // names it; ariadne.focus_on: where the focus is.
  const std::string focus = focused_app_.empty() ? std::string()
                            : prefix.empty()     ? focused_app_
                            : path_under(focused_app_, prefix) && focused_app_ != prefix
                                ? focused_app_.substr(prefix.size() + 1)
                                : focused_app_;
  const std::string at = resolve_bind(prefix, "ariadne.focus");
  if (read_or<std::string>(app, at, std::string(1, '\x01')) != focus)
    write<std::string>(app, at, focus);
  const char *on = focus_on_ == FocusOn::Main     ? "main"
                   : focus_on_ == FocusOn::Window ? "window"
                                                  : "none";
  if (focus_on_written_ != on) {
    focus_on_written_ = on;
    write<std::string>(app, resolve_bind(prefix, "ariadne.focus_on"), on);
  }
  // ariadne.focused in each document's own scope: 1 while it is the focused application (the
  // outermost document's: while no application is).
  cvc::state &root = cvc::state::instance(app);
  const auto mark = [&](const std::string &scope, bool on_it) {
    const std::string v = on_it ? "1" : "0";
    const auto w = focused_written_.find(scope);
    if (w != focused_written_.end() && w->second == v)
      return;
    if (!scope.empty() && !root.findDescendant(scope))
      return; // its subtree went: not made again here
    focused_written_[scope] = v;
    write<int>(app, resolve_bind(scope, "ariadne.focused"), on_it ? 1 : 0);
  };
  mark(prefix, focused_app_.empty());
  std::set<std::string> docs;
  for (const auto &[sub, slot] : mount_slots_)
    if (slot.wrapper)
      docs.insert(sub);
  for (const auto &[sub, g] : load_grants_)
    docs.insert(sub);
  for (const std::string &sub : docs)
    if (app_running(sub))
      mark(sub, focused_app_ == sub);
  // One closed or quit is forgotten: written again as it comes back.
  for (auto e = focused_written_.begin(); e != focused_written_.end();)
    e = e->first == prefix || (docs.count(e->first) && app_running(e->first))
            ? std::next(e)
            : focused_written_.erase(e);
}

// §5.24 the bell's and the Notifications window's own events.
bool Runtime::Impl::builtin_event(const QueuedAction &a) {
  const std::string_view app_tag = kAppEvent; // §5.25 an application's Quit, Restart, reopen
  if (a.event.compare(0, app_tag.size(), app_tag) == 0) {
    const std::string what = a.event.substr(app_tag.size());
    const std::size_t colon = what.find(':');
    const std::string verb = what.substr(0, colon);
    const std::string scope = colon == std::string::npos ? std::string() : what.substr(colon + 1);
    // ARIADNE_SHELL.md 4.5 the ask dialog's Allow and Deny, for the application it asks for (one
    // held back while it waits is no application yet): every token it is waiting on an answer for.
    if (verb == "ask-allow" || verb == "ask-deny") {
      if (const auto s = mount_slots_.find(scope); s != mount_slots_.end()) {
        const Answers ans = answers(scope);
        std::vector<std::string> pending;
        for (const std::string &t : s->second.asking)
          if (!ans.allowed.count(t) && !ans.denied.count(t))
            pending.push_back(t);
        answer(scope, pending, verb == "ask-allow");
      }
      return true;
    }
    // ARIADNE_SHELL.md 4.12 (SH14) the sheet's Allow, Open without them, Cancel and Always trust
    // this publisher, for the document it holds back.
    if (verb == "sheet-allow" || verb == "sheet-without" || verb == "sheet-cancel" ||
        verb == "sheet-trust") {
      answer_sheet(scope, verb.substr(6));
      return true;
    }
    // ... and a token ticked or unticked in the Permissions window:
    // perm:<token's index>:<1 allow | 0 withdraw>:<scope>.
    if (verb == "perm") {
      const std::size_t at = scope.find(':');
      const std::span<const GrantToken> tokens = grant_tokens();
      std::size_t i = tokens.size();
      try {
        i = at == std::string::npos ? tokens.size() : std::stoul(scope.substr(0, at));
      } catch (const std::exception &) {
      }
      const bool allow = at != std::string::npos && scope.compare(at + 1, 2, "1:") == 0;
      const std::string sub = at == std::string::npos ? std::string() : scope.substr(at + 3);
      bool open = false;
      for (const WindowsMenuPlan::App &app_ : frame_apps)
        open = open || app_.scope == sub;
      if (i < tokens.size() && open && scope.size() > at + 2 && scope[at + 2] == ':') {
        answer(sub, {tokens[i].name}, allow);
        refresh_withdrawals();
        mirror_apps();
      }
      return true;
    }
    // ARIADNE_SHELL_SH18b.md 3, 4 the look's notice (its click opens the dialog), the dialog's
    // Allow and Don't allow, and Put back on the notice saying it changed.
    if (verb == "mainwindow" || verb == "mainwindow-allow" || verb == "mainwindow-deny" ||
        verb == "putback") {
      answer_look(scope, verb == "mainwindow" ? "open"
                         : verb == "putback"  ? "putback"
                                              : verb.substr(std::string("mainwindow-").size()));
      return true;
    }
    if (verb == "mainview") { // ARIADNE_SHELL.md 4.14 Allow, on the notice that asked
      std::lock_guard<std::mutex> lock(view_gate_->m);
      ViewGate &g = *view_gate_;
      const auto it = g.asks.find(scope);
      // ... while it runs and still holds request.main_view (a grant withdrawn since it asked).
      if (it != g.asks.end() && app_running(scope) && !g.front_key.empty() &&
          grant_holds(scope, "request.main_view")) {
        it->second.allowed = true;
        if (it->second.notice != 0)
          cvc::notify_clear(app, it->second.notice);
        it->second.notice = 0;
        // SH20 F1 the user's own click, so it takes the focus
        set_front(g, app, app_id_of(scope), true, MainViewGate::FrontBy::User);
      }
      return true;
    }
    // ARIADNE_SHELL.md 4.4 (SH6) its menu's Show in the main view / Show in a window: the user's.
    if (verb == "view-main" || verb == "view-window") {
      {
        std::lock_guard<std::mutex> lock(view_gate_->m);
        ViewGate &g = *view_gate_;
        const std::string id = app_id_of(scope);
        if (verb == "view-window")
          give_back_front(g, app, id);
        else if (app_running(scope) && why_not_shown(g, id).empty())
          set_front(g, app, id, false); // SH20 F1 the user's: follow_front gives it the focus
      }
      if (verb == "view-window" && app_running(scope))
        activate_app(scope); // SH20 F1 its windows come forward with the focus
      return true;
    }
    bool known = false;
    for (const WindowsMenuPlan::App &app_ : frame_apps)
      known = known || app_.scope == scope;
    if (!known)
      return true;
    if (verb == "quit") {
      quit_app(scope);
    } else if (verb == "front") { // ARIADNE_SHELL.md 4.9 (SH19) Bring to front
      activate_app(scope);        // SH20 F1 with the focus
    } else if (verb == "restart") {
      restart_app(scope);
      if (const auto s = mount_slots_.find(scope); s != mount_slots_.end())
        s->second.held_since = -1.0; // its stretch at the limit starts again
    } else if (verb == "open") {
      quit_apps.erase(scope);
    } else if (verb == "move-out") { // ARIADNE_SHELL_SH17.md 4.14 (SH17f) its menu's Move
      if (const auto s = mount_slots_.find(scope); s != mount_slots_.end() && can_move_out(scope))
        begin_move(scope, s->second, false);
    } else if (verb == "close") { // ARIADNE_SHELL.md 4.2: a mounts: application's entry goes
      if (const auto s = mount_slots_.find(scope); s != mount_slots_.end())
        try {
          if (cvc::state *slot = cvc::state::instance(app).findDescendant(s->second.slot_key))
            slot->removeChild(s->second.as);
        } catch (const std::exception &) {
        }
    } else if (verb == "allow") { // 4.11 Allow more: twice its budget, kept in its entry
      if (const auto s = mount_slots_.find(scope); s != mount_slots_.end()) {
        MountSlot &m = s->second;
        const std::string at = m.slot_key + cvc::state::SEPARATOR + m.as + cvc::state::SEPARATOR +
                               "budget" + cvc::state::SEPARATOR;
        if (m.budget.steps > 0)
          write<double>(app, at + "steps", static_cast<double>(m.budget.steps) * 2.0);
        if (m.budget.time > 0.0)
          write<double>(app, at + "time", m.budget.time * 2.0);
        if (m.budget.memory > 0)
          write<double>(app, at + "memory", static_cast<double>(m.budget.memory) * 2.0);
        apply_mount_budget(m);
        m.held_since = -1.0;
        m.noticed = false;
      }
    } else if (verb == "budget") { // the notice's click: the window with its three choices
      write<int>(app, resolve_bind(prefix, std::string("tree.") + kBudgetWindowId + ".open"), 1);
      write<std::string>(
          app, resolve_bind(prefix, std::string("tree.") + kBudgetWindowId + ".raise"), "1");
    } else if (verb == "permissions") { // ARIADNE_SHELL.md 4.5 its Permissions window
      write<std::string>(app, resolve_bind(prefix, "ariadne.permissions.app"), scope);
      write<int>(app, resolve_bind(prefix, std::string("tree.") + kPermissionsWindowId + ".open"),
                 1);
      write<std::string>(
          app, resolve_bind(prefix, std::string("tree.") + kPermissionsWindowId + ".raise"), "1");
    }
    mirror_apps(); // its running at once, not at the next frame
    return true;
  }
  const std::string_view tag = kNotifyEvent;
  if (a.event.compare(0, tag.size(), tag) != 0)
    return false;
  const std::string what = a.event.substr(tag.size());
  if (what == "read_all") {
    cvc::notify_read_all(app);
  } else if (what == "clear_all") {
    cvc::notify_clear_all(app);
  } else if (what == "show") {
    write<int>(app, resolve(std::string("tree.") + kNotifyWindowId + ".open"), 1);
    write<std::string>(app, resolve(std::string("tree.") + kNotifyWindowId + ".raise"), "1");
  } else if (what.rfind("open:", 0) == 0) {
    std::uint64_t id = 0;
    try {
      id = std::stoull(what.substr(5));
    } catch (const std::exception &) {
      return true;
    }
    for (const cvc::notification_entry &e : cvc::notifications(app))
      if (e.id == id) {
        cvc::notify_read(app, id);
        if (!e.on.empty()) { // its program, in the scope that posted it, from the next drain
          const std::string scope = e.scope.empty() ? prefix : e.scope;
          queued_events.push_back({e.on, scope});
          const auto fn = mount_functions.find(scope);
          queued_events.back().functions = fn != mount_functions.end() ? fn->second : doc_functions;
        }
        break;
      }
  }
  return true;
}

// §5.24 the feed's verbs, for a program run in `scope`:
//   (notify TEXT [LEVEL [ON]])  post; LEVEL info (the default), warn or error; ON a program run
//                               in this scope when the entry is clicked. Returns its id.
//   (notify-read ID) (notify-clear ID)   mark one read / drop it; #t when there was one
//   (notify-read-all)                    mark every entry read
//   (notify-clear-all)                   drop the entries this scope posted (its own and its
//                                        mounts'); how many
//   (notify-status)                      {count unread worst rev}
//   (notify-list [N])                    the newest N entries (all), newest first, each
//                                        {id text level source time read repeat}
void Runtime::Impl::bind_notify_verbs(const std::shared_ptr<cvc::state_exec::environment> &env,
                                      const NotifyScope &ns) const {
  namespace se = cvc::state_exec;
  cvc::app *const on_app = &app;
  const std::string &scope = ns.scope;
  const std::string &source = ns.source;
  const auto text_arg = [](const se::value_t &v, const char *verb, const char *what) {
    const auto *s = std::get_if<std::string>(&v.v);
    if (!s)
      throw se::dsl_error("TypeError",
                          std::string(verb) + ": " + what + " is a string, not " + v.type_name());
    return *s;
  };
  const auto id_arg = [](std::span<const se::value_t> args, const char *verb) -> std::uint64_t {
    if (args.size() != 1)
      throw se::dsl_error("TypeError", std::string(verb) + ": expected one argument, an id");
    if (const auto *i = std::get_if<int64_t>(&args[0].v))
      return *i > 0 ? static_cast<std::uint64_t>(*i) : 0;
    if (const auto *d = std::get_if<double>(&args[0].v))
      return *d > 0 ? static_cast<std::uint64_t>(*d) : 0;
    throw se::dsl_error("TypeError", std::string(verb) + ": the id is a number");
  };
  se::builtins::register_fn(
      env, "notify",
      [on_app, scope, source, text_arg](std::span<const se::value_t> args) -> se::value_t {
        if (args.empty() || args.size() > 3)
          throw se::dsl_error("TypeError", "notify: (notify TEXT [LEVEL [ON]])");
        cvc::notification n;
        n.text = text_arg(args[0], "notify", "TEXT");
        if (args.size() > 1 && !args[1].is_nil())
          n.level = cvc::notify_level(text_arg(args[1], "notify", "LEVEL"));
        if (args.size() > 2 && !args[2].is_nil())
          n.on = text_arg(args[2], "notify", "ON");
        n.source = source;
        n.path = scope;
        n.scope = scope;
        return se::value_t(static_cast<int64_t>(cvc::notify(*on_app, std::move(n))));
      });
  se::builtins::register_fn(
      env, "notify-read", [on_app, id_arg](std::span<const se::value_t> args) -> se::value_t {
        return se::value_t(cvc::notify_read(*on_app, id_arg(args, "notify-read")));
      });
  se::builtins::register_fn(
      env, "notify-clear", [on_app, id_arg](std::span<const se::value_t> args) -> se::value_t {
        return se::value_t(cvc::notify_clear(*on_app, id_arg(args, "notify-clear")));
      });
  se::builtins::register_fn(
      env, "notify-read-all", [on_app](std::span<const se::value_t> args) -> se::value_t {
        if (!args.empty())
          throw se::dsl_error("TypeError", "notify-read-all: expected no arguments");
        cvc::notify_read_all(*on_app);
        return se::value_t(true);
      });
  se::builtins::register_fn(
      env, "notify-status", [on_app](std::span<const se::value_t> args) -> se::value_t {
        if (!args.empty())
          throw se::dsl_error("TypeError", "notify-status: expected no arguments");
        const cvc::notify_summary s = cvc::notify_status(*on_app);
        return se::make_dict({
            {"count", se::value_t(static_cast<int64_t>(s.count))},
            {"unread", se::value_t(static_cast<int64_t>(s.unread))},
            {"worst", se::value_t(std::string(s.worst < 0 ? "" : cvc::notify_level_name(s.worst)))},
            {"rev", se::value_t(static_cast<int64_t>(s.rev))},
        });
      });
  // The mounts as they are now: a child program may outlive this Runtime, so it keeps a copy.
  se::builtins::register_fn(
      env, "notify-list",
      [on_app, mounts = ns.mounts](std::span<const se::value_t> args) -> se::value_t {
        if (args.size() > 1)
          throw se::dsl_error("TypeError", "notify-list: expected at most one argument, a count");
        std::size_t n = cvc::notify_capacity;
        if (!args.empty()) {
          if (const auto *i = std::get_if<int64_t>(&args[0].v))
            n = *i > 0 ? static_cast<std::size_t>(*i) : 0;
          else
            throw se::dsl_error("TypeError", "notify-list: the count is an int");
        }
        const std::vector<cvc::notification_entry> all = cvc::notifications(*on_app);
        std::vector<se::value_t> out;
        for (auto it = all.rbegin(); it != all.rend() && out.size() < n; ++it)
          out.push_back(se::make_dict({
              {"id", se::value_t(static_cast<int64_t>(it->id))},
              {"text", se::value_t(it->text)},
              {"level", se::value_t(std::string(cvc::notify_level_name(it->level)))},
              {"source",
               se::value_t(it->source.empty() ? mount_source(mounts, it->path) : it->source)},
              {"time", se::value_t(it->time)},
              {"read", se::value_t(it->read)},
              {"repeat", se::value_t(static_cast<int64_t>(it->repeat))},
          }));
        return se::make_list(std::move(out));
      });
  se::builtins::register_fn(
      env, "notify-clear-all", [on_app, scope](std::span<const se::value_t> args) -> se::value_t {
        if (!args.empty())
          throw se::dsl_error("TypeError", "notify-clear-all: expected no arguments");
        return se::value_t(static_cast<int64_t>(cvc::notify_clear_under(*on_app, scope)));
      });
}

// The titles the bar's menus show this frame, in order: its entries (a repeated one once), then the
// Windows menu when it goes last (§5.9).
std::vector<std::string> Runtime::Impl::bar_titles(const Widget &bar) {
  std::vector<std::string> out;
  for (const Widget &c : bar.children) {
    if (c.kind == Kind::TrayIcon || c.kind == Kind::Separator || !visible(c))
      continue;
    if (c.kind == Kind::WindowsMenu) {
      if (c.bdef && windows_menu.on && windows_menu_has_items())
        out.push_back(c.label.empty() ? windows_menu.title : c.label);
      continue;
    }
    out.push_back(c.label);
  }
  if (!apps_drawn) // §5.25 the loaded documents' menus, after the document's
    for (const WindowsMenuPlan::App &a : frame_apps)
      if (app_running(a.scope))
        out.push_back(a.name);
  if (!windows_menu.placed && !windows_menu.merged && windows_menu.on && windows_menu_has_items())
    out.push_back(windows_menu.title);
  return out;
}

// §5.23 whether the bar's menus fold into one: always or never when the document says so, else
// when the backend finds they do not fit beside the whole tray.
bool Runtime::Impl::collapse_menus(const Widget &bar, const std::vector<TrayEntry> &tray) {
  if (bar.collapse == "never")
    return false;
  if (bar.collapse == "always")
    return true;
  const std::vector<std::string> titles = bar_titles(bar);
  if (titles.empty())
    return false;
  std::vector<Backend::TrayIcon> specs;
  for (const TrayEntry &t : tray)
    specs.push_back(t.spec);
  return !backend->menus_fit(titles, specs);
}

// The bar's tray this frame: its TrayIcon children and the clock (§5.22), in the order the bar
// shows them. The clock goes where a `- clock` entry places it, else last, at the right end.
std::vector<Runtime::Impl::TrayEntry> Runtime::Impl::tray_entries(const Widget &bar) {
  using Icon = TrayEntry;
  const bool clock_on =
      !first_bar_drawn && read_bool_or_seed(app, resolve(kClockKey), clock_on_by_default()) != 0;
  const auto clock_icon = [&](const Widget *at) {
    const auto now = wall_clock ? wall_clock() : std::chrono::system_clock::now();
    Icon c;
    c.w = at;
    c.clock = true;
    c.spec.glyph = local_time(now, "%H:%M");
    c.spec.text = true;
    c.tip = local_time(now, "%A %d %B %Y, %H:%M:%S");
    // Joined to a relay: its time too, and how far its clock is from this one's.
    if (const cvc::server_clock_reading sc = cvc::server_clock(app); sc.known) {
      const auto there = now + std::chrono::duration_cast<std::chrono::system_clock::duration>(
                                   std::chrono::duration<double, std::milli>(sc.offset_ms));
      char off[48];
      std::snprintf(off, sizeof off, "%+.2f s, round trip %.0f ms", sc.offset_ms / 1000.0,
                    sc.rtt_ms < 0.0 ? 0.0 : sc.rtt_ms);
      c.tip += "\n" + sc.name + ": " + local_time(there, "%H:%M:%S") + " (" + off + ")";
    }
    c.spec.tooltip = c.tip;
    return c;
  };
  // §5.24 the bell: while the feed has entries (always, for `notifications: always`); its badge the
  // unread, its tone the worst of them.
  const cvc::notify_summary feed = cvc::notify_status(app);
  // The clock and the bell are the document's first bar's (a second bar of its own has neither).
  const bool bell_on = !first_bar_drawn && (feed.count > 0 || windows_menu.bell_always) &&
                       read_bool_or_seed(app, resolve(kBellKey), bell_on_by_default()) != 0;
  const auto bell_icon = [&](const Widget *at) {
    Icon c;
    c.w = at;
    c.bell = true;
    c.spec.icon = "bell";
    c.spec.glyph = std::string(icon_glyph("bell", backend->unicode_glyphs()));
    c.spec.menu = true;
    if (feed.unread > 0) {
      c.spec.badge = std::to_string(feed.unread);
      c.spec.tone = std::max(feed.worst, 0);
      c.tip = std::to_string(feed.unread) +
              (feed.unread == 1 ? " unread notification" : " unread notifications");
    } else {
      c.tip = "Notifications";
    }
    c.spec.tooltip = c.tip;
    return c;
  };
  std::vector<Icon> icons;
  for (const Widget &c : bar.children) {
    if (c.kind != Kind::TrayIcon || !c.repeat.empty() || !visible(c))
      continue;
    if (c.tray_bell) {
      if (bell_on)
        icons.push_back(bell_icon(&c));
      continue;
    }
    if (c.tray_clock) {
      if (clock_on)
        icons.push_back(clock_icon(&c));
      continue;
    }
    Icon i;
    i.w = &c;
    i.spec = tray_spec(c);
    i.tip = is_expr(c.tooltip) ? eval_text_or_literal(c.tooltip) : c.tooltip;
    i.spec.tooltip = i.tip;
    icons.push_back(std::move(i));
  }
  // §5.25 the running loaded documents' icons, after the document's own (in the first bar only),
  // each worked out in its mount's scope.
  if (!apps_drawn)
    for (const WindowsMenuPlan::App &a : frame_apps) {
      if (!app_running(a.scope) || !a.bar)
        continue;
      // ARIADNE_SHELL.md 4.5 only one that holds extend.tray (granted by default; deny: takes it).
      if (!grant_holds(a.scope, "extend.tray"))
        continue;
      const ScopedTo in(*this, a.scope, a.functions);
      for (const Widget &c : a.bar->children) {
        if (c.kind != Kind::TrayIcon || c.tray_clock || c.tray_bell || !c.repeat.empty() ||
            !visible(c))
          continue;
        Icon i;
        i.w = &c;
        i.scope = a.scope;
        i.functions = a.functions;
        i.spec = tray_spec(c);
        i.tip = is_expr(c.tooltip) ? eval_text_or_literal(c.tooltip) : c.tooltip;
        i.spec.tooltip = i.tip;
        icons.push_back(std::move(i));
      }
    }
  if (bell_on && !windows_menu.bell_placed)
    icons.push_back(bell_icon(nullptr));
  if (clock_on && !windows_menu.clock_placed)
    icons.push_back(clock_icon(nullptr));
  return icons;
}

// The bar's tray, right-aligned after the menus. The icons the backend has no room for go, in
// order, into an overflow menu at the tray's left end, whose badge counts what their badges count
// and takes the strongest of their tones. A backend without a tray shows each as an ordinary menu
// at the end of the bar.
// On the walk: each icon's menu items (emit_tray_items: a bar's children) are walked, and what
// follows them is a Then frame, in the order the backend saw it when this recursed.
void Runtime::Impl::emit_tray(std::vector<TrayEntry> icons) {
  if (icons.empty())
    return;
  Backend &b = *backend;
  const auto t = std::make_shared<TrayWalk>();
  t->icons = std::move(icons);
  for (const TrayEntry &i : t->icons)
    t->specs.push_back(i.spec);
  const int n = static_cast<int>(t->icons.size());
  const int fit = b.begin_tray(t->specs);
  if (fit < 0) { // no tray: a menu per icon, at the end of the bar
    tray_menus(t, 0);
    return;
  }
  t->hidden = n - std::min(fit, n);
  push_then([this, t] { tray_shown(t, t->hidden); }); // then the shown icons and end_tray
  if (t->hidden > 0) {
    Backend::TrayIcon more;
    more.glyph = std::string(icon_glyph("more", b.unicode_glyphs()));
    more.menu = true;
    long count = 0;
    for (int k = 0; k < t->hidden; ++k) {
      more.tone = std::max(more.tone, t->specs[k].tone);
      try {
        count += t->specs[k].badge.empty() ? 0 : std::stol(t->specs[k].badge);
      } catch (const std::exception &) {
        ++count; // a badge that is not a number counts once
      }
    }
    if (count > 0)
      more.badge = std::to_string(count);
    b.push_id("##tray.more");
    if (b.begin_tray_menu(more)) {
      push_then([this] {
        backend->end_tray_menu();
        backend->pop_id();
      });
      tray_more(t, 0);
    } else {
      b.pop_id();
    }
  }
}

// No tray: icon k as a menu at the end of the bar (its own items, or itself as an item), then the
// icons after it.
void Runtime::Impl::tray_menus(const std::shared_ptr<TrayWalk> &t, int k) {
  if (k == static_cast<int>(t->icons.size()))
    return;
  push_then([this, t, k] { tray_menus(t, k + 1); });
  Backend &b = *backend;
  const TrayEntry &i = t->icons[k];
  const PushedScope in = push_scope(i.scope, i.functions);
  b.push_id(tray_id(i, k).c_str());
  std::string title = i.spec.glyph;
  if (!i.spec.badge.empty())
    title += " " + i.spec.badge;
  if (b.begin_menu(title.c_str())) {
    push_then([this, in] {
      backend->end_menu();
      backend->pop_id();
      pop_scope(in);
    });
    if (i.spec.menu)
      emit_tray_items(i);
    else
      tray_item(t, k);
    return;
  }
  b.pop_id();
  pop_scope(in);
}

// The overflow menu's items: icon k as an item, then the hidden icons after it.
void Runtime::Impl::tray_more(const std::shared_ptr<TrayWalk> &t, int k) {
  if (k == t->hidden)
    return;
  push_then([this, t, k] { tray_more(t, k + 1); });
  backend->push_id(std::to_string(k).c_str());
  push_then([this] { backend->pop_id(); });
  tray_item(t, k);
}

// The shown icons from k, each a tray menu or a button, then end_tray.
void Runtime::Impl::tray_shown(const std::shared_ptr<TrayWalk> &t, int k) {
  Backend &b = *backend;
  if (k == static_cast<int>(t->icons.size())) {
    b.end_tray();
    return;
  }
  push_then([this, t, k] { tray_shown(t, k + 1); });
  const TrayEntry &i = t->icons[k];
  const PushedScope in = push_scope(i.scope, i.functions);
  b.push_id(tray_id(i, k).c_str());
  if (i.spec.menu) {
    if (b.begin_tray_menu(i.spec)) {
      push_then([this, in] {
        backend->end_tray_menu();
        backend->pop_id();
        pop_scope(in);
      });
      emit_tray_items(i);
      return;
    }
    if (!i.tip.empty())
      b.set_tooltip(i.tip.c_str());
  } else {
    if (b.tray_button(i.spec) && !i.clock && !i.w->on.empty())
      enqueue(i.w->on);
    if (!i.tip.empty())
      b.set_tooltip(i.tip.c_str());
  }
  b.pop_id();
  pop_scope(in);
}

// Icon k as an item of a menu (the overflow menu, or a backend without a tray): its glyph and
// badge, then its tooltip; its own menu as a submenu.
void Runtime::Impl::tray_item(const std::shared_ptr<TrayWalk> &t, int k) {
  Backend &b = *backend;
  const TrayEntry &i = t->icons[k];
  const PushedScope in = push_scope(i.scope, i.functions);
  std::string title = i.spec.glyph;
  if (!i.spec.badge.empty())
    title += " " + i.spec.badge;
  if (!i.tip.empty())
    title += "  " + i.tip;
  if (i.spec.menu) {
    if (b.begin_menu(title.c_str())) {
      push_then([this, in] {
        backend->end_menu();
        pop_scope(in);
      });
      emit_tray_items(i);
      return;
    }
  } else if (b.menu_item_action(title.c_str()) && !i.clock && !i.w->on.empty()) {
    enqueue(i.w->on);
  }
  pop_scope(in);
}

std::string Runtime::Impl::tray_id(const TrayEntry &i, int k) {
  if (i.clock || i.bell)
    return std::string(i.clock ? "##tray.clock" : "##tray.bell");
  const std::string own = i.w->id.empty() ? std::to_string(k) : i.w->id;
  return i.scope.empty() ? own : i.scope + "/" + own; // a loaded document's: its own ids
}

// --------------------------------------------------------------------------

Runtime::Impl::~Impl() {
  // Host thread, outside a pump: the kills below would race a worker on the group, and its
  // destruction abort. Refused in every build, before anything is touched.
  refuse_if_held(app, group_.get(), "tearing down the document at '" + prefix + "'");
  for (const auto &ag : action_groups_) // S3d: its action groups too
    refuse_if_held(app, ag->group.get(), "tearing down the document at '" + prefix + "'");
  for (const auto &sg : spawn_groups_) // S3b: and its spawn groups
    refuse_if_held(app, sg->group, "tearing down the document at '" + prefix + "'");
  // Teardown (S1.10, S1-Q8), each step catching and logging what it throws. First close anything
  // the document left open (a (stream-open) with no (stream-close)), while the app, its state tree
  // and the document's scheduler are still alive: each owned resource's destructor runs here
  // (~stream marks its descriptor closed, releases its state pins and posts to the scheduler its
  // context named) — the non-singleton teardown a process-static owning table could not give (it
  // would run at process exit against a dead app and hang).
  try {
    doc_scope_.clear();
  } catch (const std::exception &e) {
    teardown_note("tearing down", "closing its resources", e.what());
  }
  // ARIADNE_SHELL_SH17.md 4.8 (SH17a) each sandbox process closed (close, then a kill 500 ms on),
  // waited for, and its threads joined.
  try {
    sandboxes_.reset();
    decode_only_.reset(); // SH17d-4b its launcher closes its process
  } catch (const std::exception &e) {
    teardown_note("tearing down", "closing its sandbox processes", e.what());
  }
  // Then reap the document's whole process group, so a parked (await/sleep/msg-recv) action never
  // lingers after its Runtime is gone (kill_and_reap). Group 0 is touched only if this document
  // used it (exec_scheduler() builds it lazily).
  cvc::state_exec::async_scheduler *sched = nullptr;
  try {
    sched = group_ ? &group_->sched() : used_scheduler_ ? &app.exec_scheduler() : nullptr;
  } catch (const std::exception &e) {
    teardown_note("tearing down", "finding its scheduler", e.what());
  }
  // With action groups (S3d) or a spawn set (S3b), the pool's kill_owner first, once (td 4.5):
  // every process of the owner in every group, each group's kill acknowledged before the contexts
  // go, and (S3-Q10) no spawn entry of the owner left in flight. Refused inside a pump
  // (std::logic_error): each group's own kill below does it then.
  if (!action_groups_.empty() || spawn_set_) {
    try {
      if (cvc::exec_pool *pool = app.exec_pool_probe())
        pool->kill_owner(owner_);
    } catch (const std::exception &e) {
      teardown_note("tearing down", "killing its processes in every group", e.what());
    }
  }
  // Then the spawn set (S3-Q12), which owns its groups: closed (a spawn raises), its spawns in
  // flight waited for, unregistered, its groups no longer pumped and destroyed, each one's teardown
  // killing and reaping what is left in it, so its children are gone before their contexts' parts
  // (channel_policy_, the records) are. Then its records.
  spawn_set_.reset();
  spawn_groups_.clear();
  if (sched)
    kill_and_reap(*sched, "tearing down");
  for (const auto &ag : action_groups_)
    kill_and_reap(ag->group->sched(), "tearing down");
  // IO-1: its channels' policies, ends and counts go with it. Its group's go with the group; group
  // 0's would outlive it, for every other document's sends there to look up.
  if (!group_)
    try {
      if (cvc::state_exec::async_scheduler *s0 = app.exec_scheduler_probe())
        s0->release_channels(channel_flow_prefix());
    } catch (const std::exception &e) {
      teardown_note("tearing down", "releasing its channels' state", e.what());
    }
  // Last the groups, which the app's frames stop pumping first: each one's own teardown (S1.5)
  // kills and reaps whatever is left, before channel_policy_ and doc_scope_ go, which its
  // processes' contexts point at; the action groups, then the document's; then any retired group,
  // waiting for its kernels as a teardown does. Each catches and logs what it throws.
  for (const auto &ag : action_groups_)
    ag->frame_handle.reset();
  frame_handle_.reset();
  action_groups_.clear();
  group_.reset();
  retired_groups_.clear();
  // ARIADNE_SHELL.md 4.12 its mounts' principals, which the app keeps by scope, once none of their
  // processes is left: another document at this prefix starts with none.
  try {
    for (const auto &[sub, slot] : mount_slots_)
      clear_scope_principal(app, sub);
    for (const auto &[kind, f] : look_fetch_) // SH18b 9.2 the look's, where none runs
      if (!f.scope.empty())
        clear_scope_principal(app, f.scope);
  } catch (const std::exception &e) {
    teardown_note("tearing down", "clearing its mounts' principals", e.what());
  }
  // §12 ... and their directories, which the app's data store keeps by scope.
  try {
    for (const auto &[sub, dir] : mount_bases_)
      DataStore::of(app)->set_base(sub, std::string());
  } catch (const std::exception &e) {
    teardown_note("tearing down", "clearing its mounts' directories", e.what());
  }
}

void Runtime::Impl::kill_and_reap(cvc::state_exec::async_scheduler &sched,
                                  const char *when) noexcept {
  // kill_owner kills every process of the owner, the children its actions and residents spawned
  // and forked included, and each is reaped, the actions' own processes too (S1-Q8: a killed one
  // left in the table is a record whose context is gone).
  try {
    sched.kill_owner(owner_);
  } catch (const std::exception &e) {
    teardown_note(when, "killing its processes", e.what());
  }
  std::vector<int> pids;
  try {
    pids = own_pids();
  } catch (const std::exception &e) {
    teardown_note(when, "listing its processes", e.what());
  }
  for (const int pid : pids) {
    try {
      sched.reap(pid);
    } catch (const std::exception &e) {
      teardown_note(when, "reaping a process", e.what());
    }
  }
}

void Runtime::Impl::teardown_note(const char *when, const char *step, const char *what) noexcept {
  try {
    app.log(1, std::string("ari: ") + when + " the document at '" + prefix + "': " + step + ": " +
                   what);
  } catch (...) {
  }
}

std::vector<int> Runtime::Impl::own_pids() const {
  std::vector<int> pids;
  for (const auto &[pid, ac] : live_actions_) {
    pids.push_back(pid);
    pids.insert(pids.end(), ac->children.begin(), ac->children.end());
  }
  pids.insert(pids.end(), spawned_children_.begin(), spawned_children_.end());
  for (const auto &ag : action_groups_)
    pids.insert(pids.end(), ag->children.begin(), ag->children.end());
  for (const auto &sg : spawn_groups_) // S3b
    pids.insert(pids.end(), sg->children.begin(), sg->children.end());
  for (const Resident *r : {&tick_resident_, &key_resident_, &pointer_resident_, &signal_resident_})
    if (r->pid >= 0)
      pids.push_back(r->pid);
  for (const auto &[sub_prefix, t] : mount_ticks_)
    if (t.resident.pid >= 0)
      pids.push_back(t.resident.pid);
  return pids;
}

cvc::state_exec::async_scheduler &Runtime::Impl::current_sched() {
  return group_ ? group_->sched() : app.exec_scheduler();
}

std::string Runtime::Impl::channel_flow_prefix() const {
  return prefix.empty() ? std::string() : cvc::state_exec::resolve_channel_key(prefix, "");
}

void Runtime::Impl::declare_flows() {
  if (channel_policy_.flow.empty())
    return;
  // The first policy declared for a key holds. A key the document's group doesn't keep (a
  // global one, when the document has a group of its own) is declared at group 0, which keeps the
  // app root's keys; a key neither keeps is declared by its first use at its home (declare_flow).
  cvc::state_exec::async_scheduler &sched = current_sched();
  for (const auto &[key, policy] : channel_policy_.flow)
    if (!sched.declare_channel(key, policy) && group_)
      app.exec_scheduler().declare_channel(key, policy);
}

cvc::state_exec::exec_group *
Runtime::Impl::group_for(const cvc::state_exec::scheduler_base *sched) const {
  if (!sched)
    return nullptr;
  if (group_ && sched == &group_->sched())
    return group_.get();
  for (const auto &ag : action_groups_)
    if (sched == &ag->group->sched())
      return ag->group.get();
  for (const auto &sg : spawn_groups_) // S3b: a spawn-isolated child's view names its spawn group
    if (sched == &sg->group->sched())
      return sg->group;
  return nullptr;
}

std::vector<int> &Runtime::Impl::children_in(cvc::state_exec::exec_group *group) {
  for (const auto &ag : action_groups_)
    if (group && group == ag->group.get())
      return ag->children;
  for (const auto &sg : spawn_groups_)
    if (group && group == sg->group)
      return sg->children;
  return spawned_children_;
}

cvc::state_exec::exec_group *Runtime::Impl::place_action(const std::string &scope) {
  if (action_groups_.empty() || !scope_principal(app, scope).local())
    return nullptr;
  for (const auto &[sub, slot] : mount_slots_)
    if (path_under(scope, sub))
      return nullptr;
  ActionGroup *best = nullptr;
  std::size_t fewest = 0;
  for (const auto &ag : action_groups_) {
    const cvc::state_exec::async_scheduler *const s = &ag->group->sched();
    std::size_t live = 0;
    for (const auto &[pid, ac] : live_actions_)
      live += ac && !ac->ended && ac->ictx.sched == s ? 1 : 0;
    if (!best || live < fewest) {
      best = ag.get();
      fewest = live;
    }
  }
  return best->group.get();
}

bool Runtime::Impl::nothing_running() const {
  if (!live_actions_.empty() || !spawned_children_.empty())
    return false;
  for (const auto &ag : action_groups_)
    if (!ag->children.empty())
      return false;
  for (const auto &sg : spawn_groups_) // S3b: a child in a spawn group runs too
    if (!sg->children.empty())
      return false;
  for (const Resident *r : {&tick_resident_, &key_resident_, &pointer_resident_, &signal_resident_})
    if (r->pid >= 0)
      return false;
  for (const auto &[sub_prefix, t] : mount_ticks_)
    if (t.resident.pid >= 0)
      return false;
  return true;
}

void Runtime::Impl::ensure_placement(bool submitting) {
  namespace se = cvc::state_exec;
  if (!submitting && !document_set_)
    return;
  if (placement_decided_) {
    // A registration since (a late host verb or provider) may change the answer: decided again
    // only when a move would kill nothing, else at the document's next restart (m3).
    if (!registered_since_placement_ && action_intrinsics_generation(app) == placement_generation_)
      return;
    if (!nothing_running()) {
      if (!late_noted_ && group_ && group_->opts().affinity == se::group_affinity::any) {
        late_noted_ = true;
        app.log(1, "ari: the document at '" + prefix +
                       "' started its programs before a host function or provider was registered: "
                       "it binds once nothing of the document runs, or at its next load (until "
                       "then a host_only one is a NameError in its isolated group)");
      }
      return;
    }
  }
  placement_decided_ = true;
  placement_generation_ = action_intrinsics_generation(app);
  registered_since_placement_ = false;
  late_noted_ = false;
  bool host_affinity = false;
  std::string reason;
  try {
    reason = isolation_verdict(host_affinity);
  } catch (const std::exception &e) { // a provider that throws in the probe, say
    reason = std::string("its eligibility could not be read: ") + e.what();
  }
  const se::group_affinity affinity =
      host_affinity ? se::group_affinity::host : se::group_affinity::any;
  // S3d (S3-Q11): an `any` group gets the action groups the setting asks for; a `host` one none.
  const std::size_t actions_wanted =
      reason.empty() && affinity == se::group_affinity::any
          ? static_cast<std::size_t>(parallel_actions_on(cvc::state::instance(app)))
          : 0;
  // S3b (S3-Q12): so does a spawn set of the groups the setting asks for.
  const std::size_t spawns_wanted =
      reason.empty() && affinity == se::group_affinity::any
          ? static_cast<std::size_t>(spawn_groups_on(cvc::state::instance(app)))
          : 0;
  const bool stays = reason.empty() ? group_ && group_->opts().affinity == affinity &&
                                          action_groups_.size() == actions_wanted &&
                                          spawn_groups_.size() == spawns_wanted
                                    : !group_;
  if (!stays) {
    const bool left_group0 = !group_; // IO-1: its channels' state was kept there
    // Where its programs and streams were (null: nothing ran yet).
    se::async_scheduler *const from = group_            ? &group_->sched()
                                      : used_scheduler_ ? &app.exec_scheduler()
                                                        : nullptr;
    // A move kills and reaps on the group a worker may be pumping, and takes the group away: host
    // thread, outside a pump. Refused in every build, before the kills, while a pump holds it.
    refuse_if_held(app, group_.get(), "moving the document at '" + prefix + "'");
    for (const auto &ag : action_groups_)
      refuse_if_held(app, ag->group.get(), "moving the document at '" + prefix + "'");
    for (const auto &sg : spawn_groups_)
      refuse_if_held(app, sg->group, "moving the document at '" + prefix + "'");
    // What an earlier document runs, killed and reaped where it runs.
    std::vector<std::shared_ptr<ActionContext>> taken = move_out();
    std::unique_ptr<se::exec_group> old_group = std::move(group_);
    std::vector<std::unique_ptr<ActionGroup>> old_actions = std::move(action_groups_);
    action_groups_.clear();
    std::vector<std::unique_ptr<SpawnGroup>> old_spawns = std::move(spawn_groups_);
    spawn_groups_.clear();
    std::unique_ptr<cvc::spawn_set> old_set = std::move(spawn_set_);
    frame_handle_.reset(); // the app's frames stop pumping the old groups now
    for (const auto &ag : old_actions)
      ag->frame_handle.reset();
    // The old spawn set (S3b) retired now: unregistered, so the new placement can make its own at
    // once, and no longer pumped; its groups go with the old group's (spawn_set::retire).
    if (old_set)
      old_set->retire();
    if (!old_group) // group 0's contexts stay with the Runtime (m5)
      retired_contexts_.insert(retired_contexts_.end(), std::make_move_iterator(taken.begin()),
                               std::make_move_iterator(taken.end()));
    if (reason.empty()) {
      try {
        se::exec_group::options o;
        o.name = owner_;
        o.owner = owner_;
        o.affinity = affinity;
        o.app = &app;
        // The home of the keys under its prefix, its channels' among them (S2b, S2.md section 0
        // row 23): the constructor registers it with the app's router, so a message sent on one
        // from another group comes here.
        o.channel_prefixes = {prefix};
        // With action groups (S3d) or a spawn set (S3b), one host family: their programs step at
        // once and write one subtree, so a host_proxied body of any of them (a raw tree walk, a
        // raw pointer into the document scope) runs only while none of them steps (td 4.9;
        // exec_pool.h).
        const std::shared_ptr<const void> family =
            actions_wanted > 0 || spawns_wanted > 0 ? std::make_shared<const int>(0) : nullptr;
        o.host_family = family;
        se::coverage_registry *const cov = cov_ ? &exec_coverage(app)->dsl : nullptr;
        o.coverage = cov; // ACV-2 DSL coverage: each group counts into a shard of its own
        group_ = std::make_unique<se::exec_group>(std::move(o));
        frame_handle_ = app.register_frame_group(*group_);
        // Its action groups (S3d): its options with no prefix, so the prefix's home stays group_,
        // and not islands, so a `/` key reaches group 0. Frame groups too.
        for (std::size_t i = 0; i < actions_wanted; ++i) {
          se::exec_group::options a;
          a.name = owner_ + "/actions." + std::to_string(i);
          a.owner = owner_;
          a.affinity = affinity;
          a.app = &app;
          a.island = false;
          a.host_family = family;
          a.coverage = cov;
          auto ag = std::make_unique<ActionGroup>();
          ag->group = std::make_unique<se::exec_group>(std::move(a));
          ag->frame_handle = app.register_frame_group(*ag->group);
          action_groups_.push_back(std::move(ag));
        }
        // Its spawn set (S3b, S3-Q12): `any` groups of the owner with no prefix that are not
        // islands (spawn_set.h), so a child's channel keys reach group_ (the document's) or group
        // 0 (a `/` key); frame groups of the app; in the host family, since its children write
        // the document's subtree too. The child's context is the parent's spawn_context on a view
        // (spawn_child): the set is given none. Its records are made before any child can be.
        if (spawns_wanted > 0) {
          cvc::spawn_set::options s;
          s.groups = static_cast<int>(spawns_wanted);
          s.how = cvc::spawn_set::drive::frame;
          s.host_family = family;
          auto set = std::make_unique<cvc::spawn_set>(app, owner_, std::move(s));
          for (se::exec_group *g : set->groups()) {
            if (cov) [[unlikely]] // ACV-2 as group_'s, before any child is spawned into it
              g->sched().set_coverage(cov);
            auto sg = std::make_unique<SpawnGroup>();
            sg->group = g;
            spawn_groups_.push_back(std::move(sg));
          }
          spawn_set_ = std::move(set);
        }
      } catch (const std::exception &e) {
        spawn_set_.reset();
        spawn_groups_.clear();
        for (const auto &ag : action_groups_)
          ag->frame_handle.reset();
        action_groups_.clear();
        frame_handle_.reset();
        group_.reset();
        reason = std::string("its group could not be made: ") + e.what();
      }
    }
    // The streams it owns post where its programs run from now on (M1: by owner, whatever their
    // scope; no other owner's). If they cannot be re-pointed they are closed: none may be left
    // naming the old place.
    if (from) {
      try {
        se::async_scheduler *const to = group_ ? &group_->sched() : &app.exec_scheduler();
        retarget_document_streams(&doc_scope_, from, to);
        for (const auto &ag : old_actions) // and those its actions opened in an action group (S3d)
          retarget_document_streams(&doc_scope_, &ag->group->sched(), to);
      } catch (const std::exception &e) {
        teardown_note("moving", "re-pointing its streams (they are closed)", e.what());
        try {
          close_document_streams(&doc_scope_);
        } catch (const std::exception &e2) {
          teardown_note("moving", "closing its streams (its resources are dropped)", e2.what());
          doc_scope_.clear();
        }
      }
    }
    // The spawn groups (S3b) own no stream: a spawn-isolated child's context has no document scope
    // (the set's view keeps the parent's only when it is shared across threads, and the Runtime's
    // is not), so its (stream-open) and (raster-open) are refused there.
    // The old group is retired, with the contexts taken from it, its action groups and its spawn
    // set, until their kernels end (m1). Each leaves the router now, after the new group registered
    // the prefix (S2b): nothing pumps them, so the messages and waits the old group is the home of
    // go to the new home, and what an action or spawn group holds goes to its keys' homes.
    if (old_group || old_set) {
      if (old_group)
        retire_from_router(*old_group);
      for (const auto &ag : old_actions)
        retire_from_router(*ag->group);
      for (const auto &sg : old_spawns)
        retire_from_router(*sg->group);
      retired_groups_.push_back(RetiredGroup{std::move(old_group), std::move(taken),
                                             std::move(old_actions), std::move(old_spawns),
                                             std::move(old_set)});
    }
    // IO-1: its channels' policies and ends are kept at its home. What it had in group 0 goes
    // when it leaves (an old group's goes with that group), and its policies are declared at the
    // new home before anything runs there.
    try {
      if (left_group0 && group_)
        if (se::async_scheduler *s0 = app.exec_scheduler_probe())
          s0->release_channels(channel_flow_prefix());
      declare_flows();
    } catch (const std::exception &e) {
      teardown_note("moving", "declaring its channels' policies at its new home", e.what());
    }
  }
  // Why a document stays in group 0 is logged when the reason changes (a new document's, or a
  // first), and only when the setting asks for isolation; one reason is logged once. Not before a
  // document is set: a process a first load starts (a guest's ari_init, an init: call) is placed
  // before its channels are known, and the load decides again once they are (set_root).
  if (document_set_) {
    if (!reason.empty() && reason != logged_reason_ &&
        isolate_documents_on(cvc::state::instance(app)))
      app.log(1, "ari: the document at '" + prefix + "' runs in group 0: " + reason);
    logged_reason_ = reason;
  }
  isolation_reason_ = reason;
  if (!stays) {
    std::lock_guard<std::mutex> lock(names_mutex);
    names_valid = false; // has? and requires: see the providers as the group installs them
  }
  snapshot_has();
}

std::vector<std::shared_ptr<Runtime::Impl::ActionContext>> Runtime::Impl::move_out() {
  std::vector<std::shared_ptr<ActionContext>> taken;
  cvc::state_exec::async_scheduler *sched = group_            ? &group_->sched()
                                            : used_scheduler_ ? &app.exec_scheduler()
                                                              : nullptr;
  if (!sched)
    return taken; // nothing ran yet
  // With a spawn set (S3b, S3-Q12), the pool's kill_owner first: the children in its groups, and
  // (S3-Q10) no spawn entry of the owner left in flight, before the set is retired. Refused inside
  // a pump (std::logic_error): each group's own kill below does it then.
  if (spawn_set_) {
    try {
      if (cvc::exec_pool *pool = app.exec_pool_probe())
        pool->kill_owner(owner_);
    } catch (const std::exception &e) {
      teardown_note("moving", "killing its processes in every group", e.what());
    }
  }
  kill_and_reap(*sched, "moving");
  for (const auto &ag : action_groups_) // S3d: and in its action groups
    kill_and_reap(ag->group->sched(), "moving");
  for (const auto &sg : spawn_groups_) // S3b: and in its spawn groups, so no child is left there
    kill_and_reap(sg->group->sched(), "moving");
  // Its records go; their contexts go with the place they ran in (the caller keeps them), for a
  // process a failed kill left there.
  for (auto &[pid, ac] : live_actions_) {
    if (!ac->ended && ac->done) // run_program: told how it ended
      ac->done("did not complete: the document moved to another group");
    taken.push_back(ac);
  }
  live_actions_.clear();
  spawned_children_.clear();
  for (const auto &ag : action_groups_)
    ag->children.clear();
  for (const auto &sg : spawn_groups_) // S3b: dead and reaped
    sg->children.clear();
  for (Resident *r : {&tick_resident_, &key_resident_, &pointer_resident_, &signal_resident_}) {
    if (r->ctx)
      taken.push_back(r->ctx);
    *r = Resident{}; // started again where the document goes, at the next drain
  }
  for (auto &[sub_prefix, t] : mount_ticks_) {
    if (t.resident.ctx)
      taken.push_back(t.resident.ctx);
    t.resident = Resident{};
  }
  used_scheduler_ = false;
  return taken;
}

void Runtime::Impl::destroy_idle_retired_groups() {
  std::erase_if(retired_groups_, [](const RetiredGroup &r) {
    if (r.group && r.group->host().in_flight() != 0)
      return false;
    for (const auto &ag : r.action_groups) // S3d: its action groups' kernels too
      if (ag->group && ag->group->host().in_flight() != 0)
        return false;
    for (const auto &sg : r.spawn_groups) // S3b: and its spawn groups'
      if (sg->group->host().in_flight() != 0)
        return false;
    return true; // its kernels have ended: it goes now
  });
}

void Runtime::Impl::retire_from_router(cvc::state_exec::exec_group &g) noexcept {
  // As its teardown leaves (exec_router.h, "Teardown and rehoming"), holding its token, which is
  // free: no pump_all holds the group (refuse_if_held) and the frames pump it no more. The
  // teardown leaves again later and finds nothing to send. If the token is held elsewhere (a host
  // attached the group and a worker pumps it), only its prefix goes now, and what it holds goes at
  // its teardown.
  try {
    cvc::state_exec::async_scheduler::pump_owner_scope token(g.sched());
    g.sched().leave_router();
    return;
  } catch (const std::exception &e) {
    teardown_note("moving", "leaving the router", e.what());
  } catch (...) {
    teardown_note("moving", "leaving the router", "an unknown exception");
  }
  try {
    app.exec_router().unregister(g.route());
  } catch (...) {
  }
}

std::string Runtime::Impl::isolation_verdict(bool &host_affinity) const {
  namespace se = cvc::state_exec;
  host_affinity = false;
  if (!isolate_documents_on(cvc::state::instance(app)))
    return "ariadne.exec.isolate_documents is off";
  // S1-Q6's rules, in order, but its channel rules (S2-Q16): its channels no longer keep it in
  // group 0, since one outside its prefix (a `/` channel, global: true or not) is homed at group 0
  // or another document's group and routed (S2b). A '#' key is never routed, so oidc still does.
  if (prefix.empty())
    return "it has no prefix (it runs at the app root)";
  // The programs it runs as written: its lanes, its key bindings, its functions and every program
  // in its tree (a mount's init:, on_tick: and functions too).
  const Widget &tree = has_pending ? pending : root;
  std::vector<const std::string *> programs = {&tick_script_, &key_script_, &pointer_script_,
                                               &signal_script_, &doc_functions};
  for (const KeyBinding &b : key_bindings_)
    programs.push_back(&b.on);
  for (const std::string &p : document_programs_) // its init: and tests:, run elsewhere
    programs.push_back(&p);
  for (std::vector<const Widget *> todo{&tree}; !todo.empty();) { // tree order, no recursion
    const Widget &w = *todo.back();
    todo.pop_back();
    for (const std::string *p : {&w.on, &w.on_click, &w.on_hover, &w.on_drag, &w.on_drag_start,
                                 &w.on_drag_end, &w.on_top, &w.init_script, &w.tick_script})
      programs.push_back(p);
    if (w.functions)
      programs.push_back(&w.functions->prelude);
    for (auto c = w.children.rbegin(); c != w.children.rend(); ++c)
      todo.push_back(&*c);
  }
  std::string oidc_use;
  for (const std::string *p : programs) {
    if (!oidc_use.empty())
      break;
    if (!is_expr(*p))
      continue;
    std::vector<std::string> channels;
    try {
      static_channels(se::parse(*p), channels);
    } catch (const std::exception &) {
      continue; // its parse error shows when it runs
    }
    for (const std::string &c : channels)
      // oidc's completions go to "oidc#NAME" on group 0 (oidc_host.cpp)
      if (oidc_use.empty() && c.rfind("oidc#", 0) == 0)
        oidc_use = "it waits on oidc's channel '" + c + "'";
    if (oidc_use.empty())
      for (const std::string &name : free_heads(*p))
        if (name.rfind("oidc-", 0) == 0) {
          oidc_use = "it uses oidc (" + name + ")";
          break;
        }
  }
  if (!oidc_use.empty())
    return oidc_use;
  // A writable link: hole whose target leaves the prefix would write outside it from the group's
  // thread. A hole's target resolves against its mount's parent scope ('/' is the app root).
  const std::string inside = prefix + cvc::state::SEPARATOR;
  std::string hole;
  std::vector<std::pair<const Widget *, std::string>> todo{{&tree, prefix}}; // node, its scope
  while (!todo.empty()) {
    const auto [w, scope] = std::move(todo.back());
    todo.pop_back();
    std::string inner = scope;
    if (!w->scope.empty()) {
      inner = resolve_bind(scope, w->scope);
      for (const LinkHole &h : w->links) {
        const std::string target = resolve_bind(scope, h.target);
        if (hole.empty() && h.writable && target != prefix && target.rfind(inside, 0) != 0)
          hole = "the mount at '" + inner + "' grants '" + h.name + "' writable to '" + h.target +
                 "', outside its prefix";
      }
    }
    for (auto c = w->children.rbegin(); c != w->children.rend(); ++c)
      todo.emplace_back(&*c, inner);
  }
  if (!hole.empty())
    return hole;
  // Eligible. Its group is pumped on the host thread when its host declared a thread-affine
  // subscriber at or under its prefix (S1.11), when its programs run host code inline
  // (require_host_thread: a scripting engine's activations), or when a host_only provider binds
  // anything in its env, which an `any` group would leave out.
  for (const std::string &p : thread_affine_)
    if (p == prefix || p.rfind(inside, 0) == 0 || p.empty() ||
        prefix.rfind(p + cvc::state::SEPARATOR, 0) == 0) // at, under or above: a write under the
      host_affinity = true; // document emits childChanged on every ancestor (S-M2)
  if (!host_thread_why_.empty())
    host_affinity = true;
  if (!host_affinity)
    host_affinity = host_only_bindings();
  return std::string();
}

void Runtime::Impl::probe_env(
    const std::function<void(const cvc::state_exec::environment_ptr &,
                             cvc::state_exec::intrinsics_context &)> &fill) const {
  namespace se = cvc::state_exec;
  // The env an action runs in (submit_action), never executed: only its bindings are read. The
  // context mirrors a real action's, so a provider that reads it while binding sees what it would.
  se::scheduler sched;
  se::async_host probe_host(&sched); // inline, never called: a provider registers on *ictx.host
  se::memory_tracker tracker;
  auto proc = se::make_process();
  proc->pid = 1;
  proc->status = se::process_status::ready;
  se::intrinsics_context ictx;
  ictx.sched = &sched;
  ictx.host = &probe_host;
  ictx.tracker = &tracker;
  ictx.proc = proc;
  ictx.pid = 1;
  se::apply_chroot(ictx, cvc::state::instance(app), prefix);
  ictx.channels = const_cast<se::channel_policy *>(&channel_policy_);
  ictx.document = const_cast<se::document_scope *>(&doc_scope_);
  se::environment_ptr env = se::builtins::make_default_environment();
  se::register_intrinsics(env, &ictx);
  fill(env, ictx);
}

bool Runtime::Impl::host_only_bindings() const {
  namespace se = cvc::state_exec;
  bool bound = false;
  probe_env([&](const se::environment_ptr &env, se::intrinsics_context &ictx) {
    // The app's, then the document's own (add_program_intrinsics), as a program gets them.
    for (const std::vector<registered_provider> &list :
         {action_intrinsics_snapshot(app), own_snapshot()})
      for (const registered_provider &p : list) {
        if (!p.provider)
          continue;
        if (p.affinity != se::provider_affinity::host_only) {
          p.provider(env, ictx);
          continue;
        }
        const se::environment_ptr scratch = se::environment::extend(env);
        p.provider(scratch, ictx);
        bound = bound || !scratch->bindings.empty();
        for (auto &[name, value] : scratch->bindings)
          env->set(name, std::move(value));
      }
  });
  return bound;
}

void Runtime::Impl::snapshot_has() {
  if (!group_ || group_->opts().affinity != cvc::state_exec::group_affinity::any)
    return;
  const HostFacts f = facts();
  std::lock_guard<std::mutex> lock(names_mutex);
  load_names();
  facts_snapshot_ = f;
}

bool Runtime::Impl::has_snapshot(const std::string &name) const {
  if (is_capability_token(name)) {
    std::lock_guard<std::mutex> lock(names_mutex);
    return capability_holds(name, facts_snapshot_);
  }
  if (name == kProcAnyToken) // the app's slot, behind its own lock: safe on any thread
    return proc_allows_any(app) && scope_principal(app, prefix).local();
  if (cvc::state_exec::stackless_evaluator::all_special_forms().count(name))
    return true;
  {
    std::lock_guard<std::mutex> lock(names_mutex);
    if (names.count(name))
      return true;
  }
  return is_builtin_widget_type(name) || has_widget_type(app, name);
}

std::function<bool(const std::string &)>
Runtime::Impl::program_has(cvc::state_exec::exec_group *group,
                           std::shared_ptr<const std::set<std::string>> held) {
  const bool snapshot = group && group->opts().affinity == cvc::state_exec::group_affinity::any;
  return [this, snapshot, held](const std::string &n) {
    if (is_grant_token(n)) // ARIADNE_SHELL.md 4.5: the mount's own, fixed when it was made
      return held ? held->count(n) != 0 : held_alone(n);
    return snapshot ? has_snapshot(n) : has(n);
  };
}

std::shared_ptr<Runtime::Impl::ActionContext>
Runtime::Impl::make_action_context(const std::string &scope_prefix,
                                   std::optional<double> lock_default_timeout,
                                   cvc::state_exec::exec_group *in, bool guest) {
  namespace se = cvc::state_exec;
  // Not again when `in` is given: submit_action placed the document and chose `in` from it, and a
  // second decision (a provider registered meanwhile) could retire `in` (S3d.R3a m3).
  if (!in)
    ensure_placement(/*submitting=*/true);
  assert(!in || (group_for(&in->sched()) == in && in != group_.get()));
  se::exec_group *const group = in ? in : group_.get();
  se::async_scheduler &sched = group ? group->sched() : app.exec_scheduler();
  if (!group)
    used_scheduler_ = true;
  // Its group's host (S1.9, S1.10), its notify scope, under a mounts: entry its frame budget, and
  // what its mount holds (ARIADNE_SHELL.md 4.5), each taken here on the host thread.
  return programs_.make_context(
      scope_prefix, sched, group ? group->host() : app.exec_async_host(), lock_default_timeout,
      std::make_shared<const NotifyScope>(notify_scope(scope_prefix)), account_for(scope_prefix),
      held_at(scope_prefix), group, guest || unregistered_load(scope_prefix),
      proc_grant_at(scope_prefix));
}

std::shared_ptr<const ProcGrant> Runtime::Impl::proc_grant_at(const std::string &scope) const {
  const MountGrants *g = grants_of(app_of(scope));
  if (!g || !g->holds("proc.run"))
    return nullptr;
  return std::make_shared<const ProcGrant>(ProcGrant{g->every_program, g->proc_programs});
}

void Runtime::Impl::finish_context(ActionContext &ac, cvc::state_exec::exec_group *group) {
  programs_.finish(ac, group);
}

ProgramHost::Hooks Runtime::Impl::program_hooks() {
  ProgramHost::Hooks hooks;
  // Host program-lane intrinsics (nav verbs, …), AFTER the standard ones (add or override): the
  // app's, then this document's own, each by its kind; then the host verbs.
  hooks.fill = [this](ProgramContext &ac, cvc::state_exec::exec_group *group) {
    install_providers(app, ac.env, ac.ictx, group);
    bind_own_intrinsics(ac.env, ac.ictx, group);
    install_host_verbs(ac.env, group, *ac.ictx.host, *ac.notify, ac.ictx.root_path, ac.ictx);
    // ARIADNE_STDIO.md 5.10 (IO-9a) proc-run, where the host turned programs on: the outermost
    // document's own programs (`held` is null for them: no mount's) with every line the host
    // allows; a mount's, only the lines its proc.run grant covers. Only a local document's, its
    // own scope's principal checked too, so a sandboxed scope never has it (SH17's calls from a
    // sandbox child run in such a context; a sandbox's grant of lines is IO-9c). None where it
    // runs no program (no_programs: a guest's activation, a load whose mount was never registered,
    // such as a repeated load:'s instance, which has a null `held` too, and their children).
    if (!ac.no_programs && scope_principal(app, prefix).local() &&
        scope_principal(app, ac.scope).local()) {
      if (!ac.held)
        bind_proc_verbs(app, ac.env, *ac.ictx.host, ac.ictx.root_path);
      else if (ac.held->count("proc.run") && ac.proc_grant) // taken on the host thread
        bind_proc_verbs(app, ac.env, *ac.ictx.host, ac.ictx.root_path, ac.proc_grant);
    }
    bind_remote_processes(ac.env); // SH17c the out-of-process applications' processes too
  };
  hooks.has = [this](const ProgramContext &ac, cvc::state_exec::exec_group *group) {
    std::function<bool(const std::string &)> has = program_has(group, ac.held);
    // The document's names include proc-run when the host allows programs (load_names probes the
    // outermost document's env); a mount's programs have it only with a proc.run grant, as
    // program_hooks' fill binds it, and never proc.any. One that runs no program has none of it,
    // nor proc.run's token.
    if (ac.no_programs)
      return std::function<bool(const std::string &)>([has](const std::string &n) {
        return !is_proc_verb(n) && n != kProcAnyToken && n != "proc.run" && has(n);
      });
    if (ac.held) {
      const bool runs = ac.held->count("proc.run") && ac.proc_grant &&
                        scope_principal(app, prefix).local() &&
                        scope_principal(app, ac.scope).local();
      return std::function<bool(const std::string &)>([has, runs](const std::string &n) {
        if (is_proc_verb(n))
          return runs && has(n);
        return n != kProcAnyToken && has(n);
      });
    }
    return has;
  };
  return hooks;
}

std::string Runtime::Impl::sandbox_mount_refusal(const Widget &wrapper, const ScopePrincipal &own,
                                                 const std::string &parent_scope) {
  ScopePrincipal who = own;
  if (who.local())
    if (const ScopePrincipal up = scope_principal(app, parent_scope); !up.local())
      who = up;
  if (who.local())
    return std::string();
  std::string denied;
  for (const HostRequirement &q : wrapper.requirements)
    if (!q.optional && !is_capability_token(q.name) && !is_grant_token(q.name) &&
        !core_names().count(q.name) && !sandbox_verb_allowed(who, q.name) && has_function(q.name))
      denied += (denied.empty() ? "" : ", ") + q.name;
  if (!denied.empty())
    return "it requires what a sandboxed document (" + who.principal +
           ") may not call without a grant: " + denied +
           " (ARIADNE_SHELL.md 4.12; the shell entry's verbs: grants one by name)";
  // Its datasets and scene, and those of every document it load:s.
  std::vector<const Widget *> todo{&wrapper};
  while (!todo.empty()) {
    const Widget *x = todo.back();
    todo.pop_back();
    if (x->mount_scene)
      if (std::string why = sandbox_scene_refusal(*x->mount_scene, who); !why.empty())
        return why;
    for (const Widget &c : x->children)
      todo.push_back(&c);
  }
  return std::string();
}

std::set<std::string>
Runtime::Impl::sandbox_env(const cvc::state_exec::environment_ptr &env,
                           cvc::state_exec::intrinsics_context &ictx, const std::string &scope,
                           std::shared_ptr<const cvc::state_exec::channel_policy> &keep) {
  return programs_.confine(env, ictx, scope, keep);
}

void Runtime::Impl::install_host_verbs(const cvc::state_exec::environment_ptr &env,
                                       cvc::state_exec::exec_group *group,
                                       cvc::state_exec::async_host &host, const NotifyScope &notify,
                                       const std::string &scope,
                                       cvc::state_exec::intrinsics_context &ictx) const {
  namespace se = cvc::state_exec;
  // print and eprint (the ariadne-stdio design, IO-Q10, IO-2): a process whose stdout or stderr
  // is bound (spawn-opts) sends its line there; any other prints to the Runtime's print queue
  // while the host captures it, its full-screen UI owning the terminal, else to stdout or stderr
  // as the builtins write. Thread-safe, so they bind as they are in every group; they are core
  // names, so a sandboxed program keeps them.
  const auto queued = [q = print_queue](se::print_sink otherwise) -> se::print_sink {
    return [q, otherwise = std::move(otherwise)](std::string line) {
      if (!q->on.load(std::memory_order_relaxed)) {
        otherwise(std::move(line));
        return;
      }
      const std::lock_guard<std::mutex> lock(q->m);
      q->lines.push_back(std::move(line));
      if (q->lines.size() > Runtime::kPrintLines) {
        q->lines.pop_front();
        ++q->dropped;
      }
    };
  };
  se::builtins::register_fn(
      env, "print", se::make_stdio_print(&ictx, se::stdio_name::out, queued([](std::string line) {
        se::print_to_stdout(std::move(line));
      })));
  se::builtins::register_fn(
      env, "eprint", se::make_stdio_print(&ictx, se::stdio_name::err, queued([](std::string line) {
        se::print_to_stderr(std::move(line));
      })));
  // The file verbs bind into the env as they are, in every group (bind_file_verbs): (file-info)
  // and (file-forget) are thread-safe, and (file-pick) is async, which a host_proxied wrapper
  // could not park; it opens its picker on the host thread itself.
  bind_file_verbs(env, group, host, scope);
  // The backend's verbs drive its window and clipboard, which are the host thread's: they are
  // host_proxied (S1-Q7). In an `any` group each native runs on the pump_all caller's thread
  // (exec_group::install), as install_providers binds a host_proxied provider; in group 0, in a
  // host-affinity group and in the init lane they bind as they are. The notify verbs (§5.24) go
  // the same way: cvc::notify mirrors the app's feed into its notify.* subtree raw, on the
  // caller's thread.
  if (!group || group->opts().affinity != se::group_affinity::any) {
    bind_backend_verbs(env);
    bind_notify_verbs(env, notify);
    bind_mount_verbs(env, notify.scope); // ARIADNE_SHELL.md 4.2 (app-open), (app-close)
    bind_open_verbs(env, host, notify.scope);
    return;
  }
  const se::environment_ptr scratch = se::environment::extend(env);
  bind_backend_verbs(scratch);
  bind_notify_verbs(scratch, notify);
  bind_mount_verbs(scratch, notify.scope);
  for (auto &[name, value] : scratch->bindings) {
    if (auto *fn = std::get_if<se::native_fn>(&value.v))
      group->install(env, name, std::move(*fn), se::provider_affinity::host_proxied);
    else
      env->set(name, std::move(value));
  }
  // ARIADNE_SHELL.md 4.12 (SH14) a mounted document's (app-open) and (app-info), which its shell
  // answers under request.open, over bind_mount_verbs' (which raise for a mount): async, so bound
  // as they are, as (file-pick) is, in every group.
  bind_open_verbs(env, host, notify.scope);
}

void Runtime::Impl::bind_backend_verbs(
    const std::shared_ptr<cvc::state_exec::environment> &env) const {
  namespace se = cvc::state_exec;
  const std::weak_ptr<Backend *> ref = backend_ref;
  // Where the backend is now, if there still is one (a child may outlive the Runtime).
  const auto live = [ref]() -> Backend * {
    const std::shared_ptr<Backend *> b = ref.lock();
    return b ? *b : nullptr;
  };
  cvc::app *const on_app = &app;
  if (backend && backend->capabilities().clipboard)
    se::builtins::register_fn(
        env, "clipboard-set", [live, on_app](std::span<const se::value_t> args) -> se::value_t {
          if (args.size() != 1)
            throw se::dsl_error("TypeError", "clipboard-set: expected one argument, the text");
          const auto *text = std::get_if<std::string>(&args[0].v);
          if (!text)
            throw se::dsl_error("TypeError",
                                "clipboard-set: the text is a string, not " + args[0].type_name());
          Backend *b = live();
          return se::value_t(b && b->set_clipboard(*on_app, *text));
        });
  se::builtins::register_fn(
      env, "fullscreen", [live](std::span<const se::value_t> args) -> se::value_t {
        if (args.size() > 1)
          throw se::dsl_error("TypeError", "fullscreen: expected at most one argument, on or off");
        Backend *b = live();
        const bool can = b && b->capabilities().fullscreen;
        if (args.empty())
          return se::value_t(can && b->is_fullscreen());
        return se::value_t(can && b->set_fullscreen(args[0].is_truthy()));
      });
}

namespace {

// {handle name size type}: a picked file as a program sees it; never its path or its bytes.
cvc::state_exec::value_t file_dict(const std::string &handle, const FileSource &f) {
  namespace se = cvc::state_exec;
  return se::make_dict({
      {"handle", se::value_t(handle)},
      {"name", se::value_t(f.name())},
      {"size", se::value_t(static_cast<int64_t>(f.size()))},
      {"type", se::value_t(f.type())},
  });
}

std::string trimmed(const std::string &s) {
  const std::size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
  return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

// (file-pick [OPTS])'s options: accept (a list of ".ext" / "type/sub" / "type/*", or one string of
// them joined by commas, as an <input accept> is), multiple, title, dir.
FilePickRequest file_pick_request(std::span<const cvc::state_exec::value_t> args,
                                  const std::string &verb = "file-pick") {
  namespace se = cvc::state_exec;
  FilePickRequest req;
  if (args.size() > 1)
    throw se::dsl_error("TypeError", verb + ": expected at most one argument, an options dict");
  if (args.empty() || args[0].is_nil())
    return req;
  const se::dict_ptr *d = std::get_if<se::dict_ptr>(&args[0].v);
  if (!d)
    throw se::dsl_error("TypeError", verb + ": the options are a dict, not " + args[0].type_name());
  const auto text = [&verb](const se::value_t &v, const char *key) {
    const std::string *s = std::get_if<std::string>(&v.v);
    if (!s)
      throw se::dsl_error("TypeError", verb + ": '" + key + "' is a string");
    return *s;
  };
  for (const auto &[key, v] : **d) {
    if (key == "accept") {
      std::vector<std::string> parts;
      if (const se::list_ptr *l = std::get_if<se::list_ptr>(&v.v)) {
        for (const se::value_t &e : **l)
          parts.push_back(text(e, "accept"));
      } else {
        const std::string all = text(v, "accept");
        for (std::size_t at = 0; at <= all.size();) {
          const std::size_t comma = std::min(all.find(',', at), all.size());
          parts.push_back(all.substr(at, comma - at));
          at = comma + 1;
        }
      }
      for (const std::string &raw : parts) {
        const std::string p = trimmed(raw);
        if (p.empty())
          continue;
        if (p[0] != '.' && p.find('/') == std::string::npos)
          throw se::dsl_error("ValueError", verb +
                                                ": an 'accept' entry is \".ext\", "
                                                "\"type/subtype\" or \"type/*\", not \"" +
                                                p + "\"");
        req.accept.push_back(p);
      }
    } else if (key == "multiple") {
      req.multiple = v.is_truthy();
    } else if (key == "title") {
      req.title = text(v, "title");
    } else if (key == "dir") {
      req.dir = text(v, "dir");
    } else {
      throw se::dsl_error("ValueError",
                          verb + ": no option '" + key + "' (accept, multiple, title, dir)");
    }
  }
  return req;
}

// (save-url URL [OPTS])'s arguments (§5.29): the URL, an http(s), file, cvc or state URI, and the
// options name (the file's name), mime (its type) and auth (a credential name, as image:'s).
MediaSave save_url_request(std::span<const cvc::state_exec::value_t> args) {
  namespace se = cvc::state_exec;
  if (args.empty() || args.size() > 2)
    throw se::dsl_error("TypeError", "save-url: (save-url URL [OPTS])");
  const std::string *url = std::get_if<std::string>(&args[0].v);
  if (!url)
    throw se::dsl_error("TypeError", "save-url: the URL is a string, not " + args[0].type_name());
  if (!media::is_uri(*url))
    throw se::dsl_error("ValueError",
                        "save-url: \"" + *url + "\" is not an http(s), file, cvc or state URI");
  MediaSave m;
  m.url = *url;
  if (args.size() < 2 || args[1].is_nil())
    return m;
  const se::dict_ptr *d = std::get_if<se::dict_ptr>(&args[1].v);
  if (!d)
    throw se::dsl_error("TypeError",
                        "save-url: the options are a dict, not " + args[1].type_name());
  for (const auto &[key, v] : **d) {
    const std::string *s = std::get_if<std::string>(&v.v);
    if (key != "name" && key != "mime" && key != "auth")
      throw se::dsl_error("ValueError", "save-url: no option '" + key + "' (name, mime, auth)");
    if (!s)
      throw se::dsl_error("TypeError", "save-url: '" + key + "' is a string");
    (key == "name" ? m.name : key == "mime" ? m.mime : m.auth) = *s;
  }
  return m;
}

// §5.32 (message-box TEXT [OPTS])'s arguments: its text, and the options title, kind (info,
// warning, error, question), buttons (a list, or one comma-separated text), input (a state key the
// text field edits: `input_key`, as written) and password.
MessageBoxRequest message_box_request(std::span<const cvc::state_exec::value_t> args,
                                      std::string &input_key) {
  namespace se = cvc::state_exec;
  if (args.empty() || args.size() > 2)
    throw se::dsl_error("TypeError", "message-box: (message-box TEXT [OPTS])");
  const std::string *text = std::get_if<std::string>(&args[0].v);
  if (!text)
    throw se::dsl_error("TypeError",
                        "message-box: the text is a string, not " + args[0].type_name());
  MessageBoxRequest req;
  req.text = *text;
  if (args.size() < 2 || args[1].is_nil())
    return req;
  const se::dict_ptr *d = std::get_if<se::dict_ptr>(&args[1].v);
  if (!d)
    throw se::dsl_error("TypeError",
                        "message-box: the options are a dict, not " + args[1].type_name());
  const auto str = [](const se::value_t &v, const char *key) {
    const std::string *s = std::get_if<std::string>(&v.v);
    if (!s)
      throw se::dsl_error("TypeError", std::string("message-box: '") + key + "' is a string");
    return *s;
  };
  for (const auto &[key, v] : **d) {
    if (key == "title") {
      req.title = str(v, "title");
    } else if (key == "kind") {
      req.kind = str(v, "kind");
      if (req.kind != "info" && req.kind != "warning" && req.kind != "error" &&
          req.kind != "question")
        throw se::dsl_error("ValueError", "message-box: 'kind' is info, warning, error or "
                                          "question, not \"" +
                                              req.kind + "\"");
    } else if (key == "buttons") {
      std::vector<std::string> parts;
      if (const se::list_ptr *l = std::get_if<se::list_ptr>(&v.v)) {
        for (const se::value_t &e : **l)
          parts.push_back(str(e, "buttons"));
      } else {
        const std::string all = str(v, "buttons");
        for (std::size_t at = 0; at <= all.size();) {
          const std::size_t comma = std::min(all.find(',', at), all.size());
          parts.push_back(trimmed(all.substr(at, comma - at)));
          at = comma + 1;
        }
      }
      for (std::string &b : parts)
        if (!b.empty())
          req.buttons.push_back(std::move(b));
      if (req.buttons.size() > 8)
        throw se::dsl_error("ValueError", "message-box: at most 8 buttons");
    } else if (key == "input") {
      input_key = str(v, "input");
      req.input = !input_key.empty();
    } else if (key == "password") {
      req.password = v.is_truthy();
    } else {
      throw se::dsl_error("ValueError", "message-box: no option '" + key +
                                            "' (title, kind, buttons, input, password)");
    }
  }
  return req;
}

// What (file-pick) and (file-dialog) return for the files picked: a dict for each, each held by
// the app under a new handle.
cvc::state_exec::value_t picked_list(cvc::app &app,
                                     const std::vector<std::shared_ptr<FileSource>> &files,
                                     const std::string &verb) {
  namespace se = cvc::state_exec;
  PickedFiles &table = picked_files(app);
  if (table.size() + files.size() > PickedFiles::kMaxFiles)
    throw std::runtime_error(verb + ": the app holds " + std::to_string(PickedFiles::kMaxFiles) +
                             " files already; (file-forget H) some first");
  std::vector<se::value_t> out;
  for (const std::shared_ptr<FileSource> &f : files)
    if (f)
      out.push_back(file_dict(table.add(f), *f));
  return se::make_list(std::move(out));
}

// §5.32 where a file dialog for programs in `scope` lists: within the document's file access. A
// local document's is anywhere (opts.root ""), and in a browser page its private files; a
// sandboxed one's is its own files (sandbox_files_root), and "" with `why` set when it has none.
FilePickerOptions file_dialog_options(cvc::app &app, const std::string &scope, std::string *why) {
  FilePickerOptions opts;
  opts.id_prefix = "ariadne.file_dialog";
  const ScopePrincipal who = scope_principal(app, scope);
  if (who.local()) {
    opts.browser = true; // falls back to the disk where the page has no private files
    return opts;
  }
  opts.root = sandbox_files_root(who);
  if (opts.root.empty() && why)
    *why = "a document from " + who.principal + " has no files it may read";
  return opts;
}

std::string handle_arg(const char *verb, std::span<const cvc::state_exec::value_t> args) {
  namespace se = cvc::state_exec;
  const std::string *h = args.size() == 1 ? std::get_if<std::string>(&args[0].v) : nullptr;
  if (!h)
    throw se::dsl_error("TypeError",
                        std::string(verb) + ": expected one argument, a handle file-pick returned");
  return *h;
}

} // namespace

void Runtime::Impl::bind_file_verbs(const std::shared_ptr<cvc::state_exec::environment> &env,
                                    cvc::state_exec::exec_group *group,
                                    cvc::state_exec::async_host &host,
                                    const std::string &scope) const {
  namespace se = cvc::state_exec;
  cvc::app *const app_ptr = &app;
  const std::weak_ptr<FilePickHub> weak_hub = file_pick;
  const std::weak_ptr<Backend *> ref = backend_ref;
  // The wait is the user's, not the program's: an I/O call, charged one step however long it is.
  se::async_options io;
  io.io = true;
  // (file-pick [OPTS]) / (file-pick-async ...): ask the user for a file; the program parks until
  // they pick or cancel. A list of {handle name size type}, empty when they cancelled. Bound where
  // there is a backend, so somewhere to ask: (has? "file-pick"). The program parks on its own
  // host (ictx.host: its group's, or the app's in group 0). The call starts on whatever thread
  // pumps the program, a pool worker in an `any` group: it claims the hub there, under its lock,
  // and opens the picker on the host thread (exec_pool::run_on_host for the program's group;
  // inline when this is that thread, or in group 0), where the window and the Runtime's own picker
  // are drawn. The group is the env's, as `host` is: both live as long as its programs. The answer
  // goes through the
  // host's finisher, as the host may be gone by then (an isolated document's group goes with its
  // Runtime).
  if (backend)
    se::register_async_fn(
        env, host, "file-pick",
        [app_ptr, weak_hub, ref, group,
         &host](std::span<const se::value_t> args) -> se::async_work {
          const FilePickRequest req = file_pick_request(args);
          se::async_work work; // no kernel: a program that can't park can't wait for the user
          work.start = [app_ptr, weak_hub, ref, req, group,
                        fin = host.make_finisher()](const std::shared_ptr<se::async_call> &call) {
            const std::shared_ptr<FilePickHub> hub = weak_hub.lock();
            if (!hub || !ref.lock())
              throw std::runtime_error("file-pick: the document is gone");
            {
              std::lock_guard<std::mutex> lock(hub->m);
              if (hub->busy)
                throw std::runtime_error("file-pick: a file picker is open already");
              hub->busy = true;
              hub->cancel = false;
            }
            auto settled = std::make_shared<std::atomic<bool>>(false);
            const std::weak_ptr<FilePickHub> weak = hub;
            FilePickDone done = [app_ptr, fin, call, settled,
                                 weak](std::vector<std::shared_ptr<FileSource>> files,
                                       std::string error) {
              if (settled->exchange(true))
                return;
              if (const std::shared_ptr<FilePickHub> h = weak.lock()) {
                std::lock_guard<std::mutex> lock(h->m);
                h->busy = false;
              }
              if (call->cancel_requested())
                return; // its host may be gone
              se::value_t value;
              std::exception_ptr failure;
              try {
                if (!error.empty())
                  throw std::runtime_error("file-pick: " + error);
                value = picked_list(*app_ptr, files, "file-pick");
              } catch (...) {
                failure = std::current_exception();
              }
              if (call->settle(std::move(value), failure))
                fin.finish(call);
            };
            call->on_cancel([weak, settled] {
              if (settled->exchange(true))
                return;
              if (const std::shared_ptr<FilePickHub> h = weak.lock()) {
                std::lock_guard<std::mutex> lock(h->m);
                h->busy = false;
                h->cancel = true; // render() closes the window
              }
            });
            std::function<void()> open = [weak, ref, req, settled, done] {
              if (settled->load())
                return; // cancelled before the host thread came to it
              const std::shared_ptr<FilePickHub> h = weak.lock();
              const std::shared_ptr<Backend *> drawing = ref.lock();
              if (!h || !drawing) {
                done({}, "the document is gone");
                return;
              }
              h->composed.close(); // one a cancelled program left (busy was clear)
              if (*drawing && (*drawing)->pick_files(req, done))
                return; // the host's own (arigl: the system's file dialog)
              if (browser_pick_files(req, done))
                return; // a browser page's <input type=file>
              if (!*drawing) {
                done({}, "there is no window here to pick a file in");
                return;
              }
              h->composed.open(req, done); // drawn by render() from the next frame
            };
            if (group)
              app_ptr->exec_pool().run_on_host(*group, std::move(open));
            else
              open();
          };
          return work;
        },
        io);
  // (file-info H): {handle name size type} of a file the app holds, or nil.
  se::builtins::register_fn(env, "file-info",
                            [app_ptr](std::span<const se::value_t> args) -> se::value_t {
                              const std::string h = handle_arg("file-info", args);
                              const std::shared_ptr<FileSource> f = picked_files(*app_ptr).find(h);
                              return f ? file_dict(h, *f) : se::value_t();
                            });
  // §5.32 (message-box TEXT [OPTS]) / (message-box-async ...): a message box over the document,
  // modal (every other window takes no input meanwhile). The program parks until the user presses
  // a button, and gets its label, or closes the box, and gets "". With `input` its text field
  // edits that key of the program's scope as the user types. Bound where there is a backend:
  // (has? "message-box"). Opened, drawn and answered on the host thread, as file-pick's window is.
  const std::weak_ptr<DialogHub> weak_dialogs = dialogs;
  const std::string doc_prefix = prefix;
  if (backend)
    se::register_async_fn(
        env, host, "message-box",
        [app_ptr, weak_dialogs, ref, group, &host, scope,
         doc_prefix](std::span<const se::value_t> args) -> se::async_work {
          std::string input;
          const MessageBoxRequest req = message_box_request(args, input);
          // The field's key, in the program's scope; a mounted document's names nothing above it.
          if (!input.empty() && input.front() == '/' && scope != doc_prefix)
            throw se::dsl_error("PermissionError", "message-box: '" + input +
                                                       "' is outside this program's scope "
                                                       "(a leading '/')");
          const std::string key = input.empty() ? std::string() : resolve_bind(scope, input);
          se::async_work work;
          work.start = [app_ptr, weak_dialogs, ref, group, req, key,
                        fin = host.make_finisher()](const std::shared_ptr<se::async_call> &call) {
            if (!weak_dialogs.lock() || !ref.lock())
              throw std::runtime_error("message-box: the document is gone");
            auto cancelled = std::make_shared<std::atomic<bool>>(false);
            auto settled = std::make_shared<std::atomic<bool>>(false);
            const auto answer = [fin, call, settled](std::string button, std::string error) {
              if (settled->exchange(true) || call->cancel_requested())
                return; // its host may be gone
              std::exception_ptr failure;
              if (!error.empty())
                failure = std::make_exception_ptr(std::runtime_error("message-box: " + error));
              if (call->settle(error.empty() ? se::value_t(std::move(button)) : se::value_t(),
                               failure))
                fin.finish(call);
            };
            call->on_cancel([cancelled] { cancelled->store(true); }); // emit_dialogs closes it
            std::function<void()> open = [app_ptr, weak_dialogs, ref, req, key, cancelled, answer] {
              if (cancelled->load())
                return;
              const std::shared_ptr<DialogHub> hub = weak_dialogs.lock();
              const std::shared_ptr<Backend *> drawing = ref.lock();
              if (!hub || !drawing || !*drawing) {
                answer(std::string(), "there is no window here to show it in");
                return;
              }
              MessageBoxField field;
              MessageBoxStore store;
              if (!key.empty()) {
                field = [app_ptr, key] { return read_string(*app_ptr, key); };
                store = [app_ptr, key](const std::string &t) {
                  write<std::string>(*app_ptr, key, t);
                };
              }
              hub->stack.push_back(
                  {std::make_unique<ComposedMessageBox>(
                       req, [answer](std::string b) { answer(std::move(b), std::string()); },
                       ++hub->serial, std::move(field), std::move(store)),
                   cancelled, std::string()});
            };
            if (group)
              app_ptr->exec_pool().run_on_host(*group, std::move(open));
            else
              open();
          };
          return work;
        },
        io);
  // §5.32 (file-dialog [OPTS]) / (file-dialog-async ...): the Runtime's own file dialog, modal,
  // listing within the document's file access (file_dialog_options): a local document's disk, or
  // in a browser page its private files and the page's picker; a sandboxed one's own files. It
  // never shows the system's dialog (that is file-pick's). file-pick's options and answer: a list
  // of {handle name size type}, empty when the user cancelled. Bound where there is a backend:
  // (has? "file-dialog").
  if (backend)
    se::register_async_fn(
        env, host, "file-dialog",
        [app_ptr, weak_dialogs, ref, group, &host,
         scope](std::span<const se::value_t> args) -> se::async_work {
          const FilePickRequest req = file_pick_request(args, "file-dialog");
          se::async_work work;
          work.start = [app_ptr, weak_dialogs, ref, group, req, scope,
                        fin = host.make_finisher()](const std::shared_ptr<se::async_call> &call) {
            if (!weak_dialogs.lock() || !ref.lock())
              throw std::runtime_error("file-dialog: the document is gone");
            auto cancelled = std::make_shared<std::atomic<bool>>(false);
            auto settled = std::make_shared<std::atomic<bool>>(false);
            FilePickDone done = [app_ptr, fin, call,
                                 settled](std::vector<std::shared_ptr<FileSource>> files,
                                          std::string error) {
              if (settled->exchange(true) || call->cancel_requested())
                return;
              se::value_t value;
              std::exception_ptr failure;
              try {
                if (!error.empty())
                  throw std::runtime_error("file-dialog: " + error);
                value = picked_list(*app_ptr, files, "file-dialog");
              } catch (...) {
                failure = std::current_exception();
              }
              if (call->settle(std::move(value), failure))
                fin.finish(call);
            };
            call->on_cancel([cancelled] { cancelled->store(true); });
            std::function<void()> open = [app_ptr, weak_dialogs, ref, req, scope, cancelled, done] {
              if (cancelled->load())
                return;
              const std::shared_ptr<DialogHub> hub = weak_dialogs.lock();
              const std::shared_ptr<Backend *> drawing = ref.lock();
              if (!hub || !drawing || !*drawing) {
                done({}, "there is no window here to show it in");
                return;
              }
              std::string why;
              const FilePickerOptions opts = file_dialog_options(*app_ptr, scope, &why);
              if (!why.empty()) {
                done({}, why);
                return;
              }
              auto picker = std::make_unique<ComposedFilePicker>();
              picker->open(req, done, opts);
              hub->stack.push_back({std::move(picker), cancelled, std::string()});
            };
            if (group)
              app_ptr->exec_pool().run_on_host(*group, std::move(open));
            else
              open();
          };
          return work;
        },
        io);
  // (file-forget H): let go of a picked file; #t when the app held it.
  se::builtins::register_fn(
      env, "file-forget", [app_ptr](std::span<const se::value_t> args) -> se::value_t {
        return se::value_t(picked_files(*app_ptr).forget(handle_arg("file-forget", args)));
      });
  // §5.29 (save-url URL [OPTS]) / (save-url-async ...): save what URL names to a file the user
  // keeps, as a context menu's Save image... does. The program parks until it is saved, the user
  // cancelled the dialog, or it failed: {ok cancelled name size error}, never the path. Bound where
  // there is a backend: (has? "save-url"). The call hands the save to the Runtime's hub, under its
  // lock, from wherever its program runs; drain() starts it on the drawing thread.
  const std::weak_ptr<SaveHub> weak_saves = saves;
  if (backend)
    se::register_async_fn(
        env, host, "save-url",
        [weak_saves, &host, scope](std::span<const se::value_t> args) -> se::async_work {
          MediaSave m = save_url_request(args);
          m.scope = scope; // fetched as its program's principal (ARIADNE_SHELL.md 4.12)
          se::async_work work;
          work.start = [weak_saves, m,
                        fin = host.make_finisher()](const std::shared_ptr<se::async_call> &call) {
            const std::shared_ptr<SaveHub> hub = weak_saves.lock();
            if (!hub)
              throw std::runtime_error("save-url: the document is gone");
            auto settled = std::make_shared<std::atomic<bool>>(false);
            SaveJob job;
            job.save = m;
            job.done = [call, fin, settled](const SaveOutcome &o) {
              if (settled->exchange(true) || call->cancel_requested())
                return; // its host may be gone
              se::value_t value = se::make_dict({
                  {"ok", se::value_t(o.ok)},
                  {"cancelled", se::value_t(o.cancelled)},
                  {"name", se::value_t(o.name)},
                  {"size", se::value_t(static_cast<int64_t>(o.size))},
                  {"error", se::value_t(o.error)},
              });
              if (call->settle(std::move(value), nullptr))
                fin.finish(call);
            };
            call->on_cancel([settled] { settled->store(true); });
            hub->ask(std::move(job));
          };
          return work;
        },
        io);
}

// ---- §5.32 dialogs and modal windows ------------------------------------------------------------

bool Runtime::Impl::modal_blocked(const Widget &w) {
  if (runtime_windows_ || !modal_active())
    return false;
  if (w.kind == Kind::Menubar)
    return true;
  if (w.kind != Kind::Window)
    return false;
  if (modal_runtime_)
    return true; // a dialog of the Runtime's is over every window of the document's
  const std::string &id = w.id.empty() ? w.label : w.id;
  return (scope_stack.empty() ? id : id + "@" + current_prefix()) != modal_top_;
}

void Runtime::Impl::emit_dialogs() {
  DialogHub &h = *dialogs;
  // A program gone since closes its dialog unanswered; one answered last frame goes.
  for (DialogHub::Open &o : h.stack)
    if (o.cancelled && o.cancelled->load() && o.dialog->active())
      o.dialog->close();
  std::erase_if(h.stack, [](const DialogHub::Open &o) { return !o.dialog->active(); });
  // Bottom to top, each under the next disabled. An answer may open another (a widget's on: runs
  // at the next drain, a program's next pump), so the count is taken now.
  const std::size_t n = h.stack.size();
  for (std::size_t i = 0; i < n; ++i) {
    ComposedDialog *d = h.stack[i].dialog.get();
    const bool under = i + 1 < n;
    if (under)
      backend->begin_disabled();
    d->emit(*backend);
    if (under)
      backend->end_disabled();
  }
  std::erase_if(h.stack, [](const DialogHub::Open &o) { return !o.dialog->active(); });
}

void Runtime::Impl::emit_dialog_widget(const Widget &w) {
  // One dialog per instance: opened when its show: key turns true, closed unanswered when the key
  // turns false first. An answer writes bind:, clears show: and runs on: in the widget's scope.
  const std::string owner = instance_key();
  DialogHub &h = *dialogs;
  const auto open_one = std::find_if(h.stack.begin(), h.stack.end(), [&](const DialogHub::Open &o) {
    return o.owner == owner && o.dialog->active();
  });
  const std::string show_path = w.dialog.show.empty() ? std::string() : resolve(w.dialog.show);
  const bool show = !show_path.empty() && read_bool_or(app, show_path, 0) != 0;
  if (!show) {
    if (open_one != h.stack.end())
      open_one->dialog->close(); // emit_dialogs drops it
    return;
  }
  if (cov_) [[unlikely]]
    cov_->realized(w.origin); // ACV-5 a dialog: realized while shown
  if (open_one != h.stack.end())
    return;
  const std::string scope = current_prefix();
  const std::string bind = w.bind.empty() ? std::string() : resolve(w.bind);
  const std::string on = w.on, functions = current_functions();
  // Its answer, on the host thread from emit_dialogs: this Runtime's, which outlives its stack.
  const auto answer = [this, show_path, bind, on, scope, functions](const std::string &value) {
    if (!bind.empty())
      write<std::string>(app, bind, value);
    write<int>(app, show_path, 0);
    if (!on.empty()) {
      queued_events.push_back({on, scope});
      queued_events.back().functions = functions;
    }
  };
  if (w.kind == Kind::MessageDialog) {
    MessageBoxRequest req;
    req.text = is_expr(w.label) ? eval_text_or_literal(w.label) : w.label;
    req.title = w.dialog.title;
    req.kind = w.dialog.kind;
    req.buttons = w.options;
    req.input = !w.dialog.input.empty();
    req.password = w.password;
    MessageBoxField field;
    MessageBoxStore store;
    if (req.input) {
      const std::string key = resolve(w.dialog.input);
      field = [this, key] { return read_string(app, key); };
      store = [this, key](const std::string &t) { write<std::string>(app, key, t); };
    }
    h.stack.push_back({std::make_unique<ComposedMessageBox>(
                           req, [answer](std::string b) { answer(b); }, ++h.serial,
                           std::move(field), std::move(store)),
                       nullptr, owner});
    return;
  }
  FilePickRequest req;
  req.accept = w.options;
  req.title = w.label;
  req.dir = w.dialog.dir;
  std::string why;
  const FilePickerOptions opts = file_dialog_options(app, scope, &why);
  if (!why.empty()) {
    warn_once("ari: file_dialog '" + w.label + "': " + why);
    answer(std::string());
    return;
  }
  auto picker = std::make_unique<ComposedFilePicker>();
  picker->open(
      req,
      [this, answer](std::vector<std::shared_ptr<FileSource>> files, const std::string &error) {
        std::string handle;
        if (error.empty() && !files.empty() && files.front()) {
          handle = picked_files(app).add(files.front());
          if (handle.empty())
            warn_once("ari: a file_dialog's file was not kept: the app holds " +
                      std::to_string(PickedFiles::kMaxFiles) +
                      " files already; (file-forget H) some first");
        }
        answer(handle);
      },
      opts);
  h.stack.push_back({std::move(picker), nullptr, owner});
}

// ---- §5.29 saving a picture or a video ----------------------------------------------------------

void Runtime::Impl::pump_saves() {
  std::vector<SaveJob> asked;
  std::vector<SaveHub::Step> steps;
  {
    std::lock_guard<std::mutex> lock(saves->m);
    asked.swap(saves->asked);
    steps.swap(saves->steps);
  }
  if (backend)
    for (Backend::MediaSaveAsk &a : backend->take_media_saves()) {
      if (a.prepare) {
        prepare_save(a.save);
        continue;
      }
      SaveJob job;
      job.save = std::move(a.save);
      job.menu = true;
      start_save(std::move(job));
    }
  for (SaveJob &j : asked)
    start_save(std::move(j));
  for (SaveHub::Step &s : steps)
    s.run();
}

void Runtime::Impl::save_naming(const MediaSave &m, const std::string &bytes, std::string &name,
                                std::string &mime) {
  mime = m.mime;
  if (mime.empty())
    mime = sniff_mime(bytes);
  if (mime.empty()) { // what its name says it is, if anything
    const std::string guess = guess_mime_type(save_file_name(m.url, m.name, "", m.video));
    if (guess != "application/octet-stream")
      mime = guess;
  }
  name = save_file_name(m.url, m.name, mime, m.video);
}

void Runtime::Impl::prepare_save(const MediaSave &m) {
#ifdef __EMSCRIPTEN__
  const std::string key = media_save_key(m);
  const bool fresh = prepared_save && (!prepared_save->staged ||
                                       std::chrono::steady_clock::now() - prepared_save->staged_at <
                                           std::chrono::seconds(100));
  if (prepared_save && ((prepared_save->key == key && fresh) || !prepared_save->waiting.empty()))
    return; // this one's, or one a save waits for
  if (prepared_save && prepared_save->staged)
    browser_save_drop(prepared_save->key);
  prepared_save = std::make_unique<PreparedSave>();
  prepared_save->key = key;
  const long gen = prepared_save->gen = ++prepared_gen;
  const std::weak_ptr<SaveHub> weak = saves;
  image_cache().fetch(m.url, m.auth, m.scope, [this, weak, gen, m](media::FetchResult r) {
    const std::shared_ptr<SaveHub> hub = weak.lock();
    if (!hub)
      return;
    auto got = std::make_shared<media::FetchResult>(std::move(r));
    hub->post({[this, gen, m, got] {
                 if (!prepared_save || prepared_save->gen != gen)
                   return; // another menu's since
                 PreparedSave &p = *prepared_save;
                 std::vector<SaveJob> waiting = std::move(p.waiting);
                 SaveOutcome o;
                 if (got->ok) {
                   std::string name, mime;
                   save_naming(m, got->bytes, name, mime);
                   o.name = name;
                   o.size = got->bytes.size();
                   p.staged = browser_save_stage(p.key, name, mime, got->bytes);
                   p.staged_at = std::chrono::steady_clock::now();
                 }
                 if (!p.staged) { // a failed fetch: a save asked for again fetches again
                   prepared_save.reset();
                   for (SaveJob &j : waiting) {
                     if (got->ok) {
                       start_save(std::move(j));
                       continue;
                     }
                     SaveOutcome f;
                     f.error = got->error;
                     f.name = save_file_name(j.save.url, j.save.name, j.save.mime, j.save.video);
                     finish_save(j, f);
                   }
                   return;
                 }
                 p.outcome = o;
                 if (waiting.empty())
                   return; // staged for the pointer's release, or a Save to come
                 browser_save_commit(p.key);
                 prepared_save.reset();
                 o.ok = o.browser = true;
                 for (SaveJob &j : waiting)
                   finish_save(j, o);
               },
               nullptr});
  });
#else
  (void)m; // natively a Save fetches when it is picked: no click rules to keep
#endif
}

void Runtime::Impl::start_save(SaveJob job) {
  if (!media::is_uri(job.save.url)) {
    SaveOutcome o;
    o.error = "it is not a URL (http(s), file, cvc or state)";
    finish_save(job, o);
    return;
  }
#ifdef __EMSCRIPTEN__
  // A menu's prepared save: downloaded now if its bytes are staged, else when they come.
  if (prepared_save && prepared_save->key == media_save_key(job.save)) {
    if (!prepared_save->staged) {
      prepared_save->waiting.push_back(std::move(job));
      return;
    }
    const bool done = browser_save_commit(prepared_save->key);
    SaveOutcome o = prepared_save->outcome;
    prepared_save.reset();
    if (done) {
      o.ok = o.browser = true;
      finish_save(job, o);
      return;
    } // its page let it go: fetch it again
  }
#endif
  const std::weak_ptr<SaveHub> weak = saves;
  auto held = std::make_shared<SaveJob>(std::move(job));
  const MediaSave &s = held->save;
  image_cache().fetch(s.url, s.auth, s.scope, [this, weak, held](media::FetchResult r) {
    const std::shared_ptr<SaveHub> hub = weak.lock();
    if (!hub) {
      if (held->done) {
        SaveOutcome o;
        o.error = "the document is gone";
        held->done(o);
      }
      return;
    }
    auto got = std::make_shared<media::FetchResult>(std::move(r));
    hub->post({[this, held, got] { save_fetched(std::move(*held), std::move(*got)); },
               [held] {
                 if (held->done) {
                   SaveOutcome o;
                   o.error = "the document is gone";
                   held->done(o);
                 }
               }});
  });
}

void Runtime::Impl::save_fetched(SaveJob job, media::FetchResult r) {
  if (!r.ok) {
    SaveOutcome o;
    o.error = r.error.empty() ? std::string("the fetch failed") : r.error;
    o.name = save_file_name(job.save.url, job.save.name, job.save.mime, job.save.video);
    finish_save(job, o);
    return;
  }
  std::string name, mime;
  save_naming(job.save, r.bytes, name, mime);
  save_deliver(std::move(job), name, mime, std::make_shared<const std::string>(std::move(r.bytes)));
}

void Runtime::Impl::save_deliver(SaveJob job, const std::string &name, const std::string &mime,
                                 std::shared_ptr<const std::string> bytes) {
  // 1. The host's own Save dialog (arigl: the system's), one at a time.
  if (backend && saves->dialog_open) {
    SaveOutcome o;
    o.name = name;
    o.error = "a Save dialog is open already";
    finish_save(job, o);
    return;
  }
  if (backend) {
    SavePathRequest req;
    req.name = name;
    req.mime = mime;
    const std::string major = mime.substr(0, mime.find('/'));
    req.title = major == "image" ? "Save image" : major == "video" ? "Save video" : "Save file";
    const std::weak_ptr<SaveHub> weak = saves;
    auto held = std::make_shared<SaveJob>(job);
    SavePathDone done = [this, weak, held, name, bytes](std::string path, std::string error) {
      const std::shared_ptr<SaveHub> hub = weak.lock();
      if (!hub) {
        if (held->done) {
          SaveOutcome o;
          o.error = "the document is gone";
          held->done(o);
        }
        return;
      }
      hub->post({[this, held, name, bytes, path, error] {
                   saves->dialog_open = false;
                   SaveOutcome o;
                   o.name = name;
                   if (!error.empty()) {
                     o.error = error;
                     finish_save(*held, o);
                   } else if (path.empty()) {
                     o.cancelled = true;
                     finish_save(*held, o);
                   } else {
                     save_write(std::move(*held), path, name, bytes, /*fresh=*/false);
                   }
                 },
                 nullptr});
    };
    if (backend->ask_save_path(req, std::move(done))) {
      saves->dialog_open = true;
      return;
    }
  }
  // 2. A browser page: a download.
  if (browser_save_file(name, mime, *bytes)) {
    SaveOutcome o;
    o.ok = o.browser = true;
    o.name = name;
    o.size = bytes->size();
    finish_save(job, o);
    return;
  }
  // 3. A new file in the Downloads folder (or the host's set_save_dir).
  std::string dir = saves->dir, why;
  if (dir.empty())
    dir = downloads_dir(&why);
  if (dir.empty()) {
    SaveOutcome o;
    o.name = name;
    o.error = why;
    finish_save(job, o);
    return;
  }
  save_write(std::move(job), dir, name, std::move(bytes), /*fresh=*/true);
}

void Runtime::Impl::save_write(SaveJob job, const std::string &path, const std::string &name,
                               std::shared_ptr<const std::string> bytes, bool fresh) {
  // Off the frame: a video can be tens of MiB. `fresh`: a new file in the folder `path`, never
  // over one there; else the file `path` the user chose, replaced.
  const std::weak_ptr<SaveHub> weak = saves;
  auto held = std::make_shared<SaveJob>(std::move(job));
  app.submitPooled([this, weak, held, path, name, bytes, fresh] {
    SaveOutcome o;
    o.name = name;
    o.size = bytes->size();
    std::string error;
    if (fresh) {
      o.path = save_new_file(path, name, *bytes, &error);
      o.ok = !o.path.empty();
    } else {
      o.ok = save_file_at(path, *bytes, &error);
      o.path = path;
    }
    if (o.ok) {
      const std::size_t slash = o.path.find_last_of("/\\");
      o.name = slash == std::string::npos ? o.path : o.path.substr(slash + 1);
    } else {
      o.error = error;
    }
    const std::shared_ptr<SaveHub> hub = weak.lock();
    if (!hub) {
      if (held->done)
        held->done(o); // written, or not, all the same
      return;
    }
    hub->post({[this, held, o] { finish_save(*held, o); },
               [held, o] {
                 if (held->done)
                   held->done(o);
               }});
  });
}

void Runtime::Impl::finish_save(const SaveJob &job, const SaveOutcome &o) {
  // Where a file was written, the user is told where: a terminal shows no download.
  if (o.ok && !o.browser && !o.path.empty()) {
    cvc::notification n;
    n.text = "Saved " + o.name + " to " + o.path;
    n.path = prefix;
    cvc::notify(app, std::move(n));
  } else if (job.menu && !o.ok && !o.cancelled) {
    cvc::notification n;
    n.text = "Could not save " + (o.name.empty() ? std::string("it") : o.name) + ": " + o.error;
    n.level = 2;
    n.path = prefix;
    cvc::notify(app, std::move(n));
  }
  if (job.done)
    job.done(o);
}

namespace {
// A program's process name, as (ps) and the Processes window show it (SDK-9): its lane, then for a
// handler the start of its program on one line, whitespace collapsed, at most 48 bytes cut at a
// character's start ("action (processes-kill \"procs\" 3)").
std::string program_process_name(const std::string &lane, const std::string &program) {
  constexpr std::size_t kMax = 48;
  std::string text;
  bool space = false;
  for (const char c : program) {
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
      space = !text.empty();
      continue;
    }
    if (space)
      text += ' ';
    space = false;
    text += c;
  }
  if (text.size() > kMax) {
    std::size_t cut = kMax;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
      --cut; // not inside a UTF-8 sequence
    text = text.substr(0, cut) + "...";
  }
  return text.empty() ? lane : lane + " " + text;
}

// A resident's process name: on_<what its channel delivers> ("<owner>#tick@<mount>" is on_tick).
std::string resident_process_name(const std::string &channel) {
  const std::size_t hash = channel.rfind('#');
  std::string kind = hash == std::string::npos ? channel : channel.substr(hash + 1);
  if (const std::size_t at = kind.find('@'); at != std::string::npos)
    kind.resize(at);
  return "on_" + kind;
}
} // namespace

cvc::state_exec::spawn_setup
Runtime::Impl::spawn_child(const cvc::state_exec::intrinsics_context &parent,
                           std::shared_ptr<const NotifyScope> notify,
                           std::shared_ptr<const std::set<std::string>> held, bool no_programs,
                           std::shared_ptr<const ProcGrant> proc_grant) {
  namespace se = cvc::state_exec;
  // The document's group its parent runs in, an action group included (S3d); null: group 0. The
  // child is recorded where it runs (S3d: two groups' steps run at once, each writes its own list),
  // so the drain reaps it once it finishes.
  se::exec_group *const group = group_for(parent.sched);
  return programs_.spawn_child(parent, std::move(notify), std::move(held), no_programs,
                               std::move(proc_grant), group, &children_in(group));
}

void Runtime::Impl::submit_action(const QueuedAction &action) {
  namespace se = cvc::state_exec;
  const std::string &action_prefix = action.prefix;
  const std::string &script = action.event;
  if (hold_for_move(action)) // ARIADNE_SHELL_SH17.md 4.14 (SH17f) frozen for its move: it waits
    return;
  // ARIADNE_SHELL_SH17.md 4.3 (SH17c) under an out-of-process application, every program the shell
  // starts goes to its process: a widget's or a menu's handler, a delegated key, pointer event or
  // signal, a notification's click, a host's run_program_in_mount.
  bool held = false;
  ProgramLink *const l = link_for(action_prefix, nullptr, &held);
  if (held) { // its process is not running now (starting again, closing): never here
    if (action.done)
      action.done("did not complete: its application's process is not running");
    return;
  }
  if (l) {
    cvc::state &root = cvc::state::instance(app);
    const ActionCaps caps = action_caps(action_prefix);
    std::vector<std::pair<std::string, se::value_t>> fields{
        {"max_steps",
         se::value_t(static_cast<std::int64_t>(action.max_steps ? *action.max_steps : caps.steps))},
        {"max_time", se::value_t(caps.time)},
        {"max_memory", se::value_t(static_cast<std::int64_t>(caps.memory))},
        {"lock_timeout", se::value_t(action_lock_timeout(root))}};
    std::vector<std::pair<std::string, se::value_t>> event;
    if (action.has_event) {
      event.emplace_back("x", se::value_t(static_cast<double>(action.ex)));
      event.emplace_back("y", se::value_t(static_cast<double>(action.ey)));
      event.emplace_back("dx", se::value_t(static_cast<double>(action.edx)));
      event.emplace_back("dy", se::value_t(static_cast<double>(action.edy)));
      event.emplace_back("button", se::value_t(static_cast<int64_t>(action.ebutton)));
    } else {
      for (const auto &kv : action.event_fields)
        event.emplace_back(kv.first, se::value_t(kv.second));
      for (const auto &kv : action.event_values)
        event.push_back(kv);
    }
    if (!event.empty())
      fields.emplace_back("event", se::make_dict(std::move(event)));
    const std::int64_t id = start_remote(*l, "action", action_prefix, action.functions, script,
                                         std::move(fields), action.done);
    for (const auto &[k, v] : action.event_values) // SH7 a signal passed on: finish_signals waits
      if (const auto *kind = std::get_if<std::string>(&v.v);
          k == "kind" && kind && *kind == "signal")
        if (const auto p = l->pending.find(id); p != l->pending.end())
          p->second.signal = true;
    return;
  }
  // §7.4 per-activation caps, tree settings read on every submission (action_max_steps,
  // action_max_time, action_max_memory): the STEP cap is the deterministic guard on an action's
  // real work, its async calls' included; time (a se::time_budget, which time the thread spends
  // descheduled cannot use up) is a generous anti-hang backstop; memory the §7.4 cap. Full env,
  // writes chrooted to the action's mount prefix.
  try {
    cvc::state &root = cvc::state::instance(app);
    const ActionCaps caps = action_caps(action_prefix);
    const uint64_t max_bytes = caps.memory;
    // Placed first (a move retires the action groups), then put in an action group or the
    // document's group (S3d, S3-Q11: place_action).
    ensure_placement(/*submitting=*/true);
    se::exec_group *const in = place_action(action_prefix); // null: the document's group
    std::shared_ptr<ActionContext> ac =
        make_action_context(action_prefix, action_lock_timeout(root), in);
    se::async_scheduler &sched = in ? in->sched() : current_sched(); // ... else group 0's
    // A child it spawns runs in the document's scope with the action's lock default.
    ac->ictx.spawn_context = [this, notify = ac->notify, held = ac->held, no = ac->no_programs,
                              grant = ac->proc_grant](const se::intrinsics_context &parent) {
      return spawn_child(parent, notify, held, no, grant);
    };
    // §4.6 event scope: a widget pointer handler runs with an `event` dict of the item's local
    // pointer coords, so the program can read (get-attr event "x"/"y"/"dx"/"dy"/"button").
    if (action.has_event) {
      std::vector<std::pair<std::string, se::value_t>> f;
      f.emplace_back("x", se::value_t(static_cast<double>(action.ex)));
      f.emplace_back("y", se::value_t(static_cast<double>(action.ey)));
      f.emplace_back("dx", se::value_t(static_cast<double>(action.edx)));
      f.emplace_back("dy", se::value_t(static_cast<double>(action.edy)));
      f.emplace_back("button", se::value_t(static_cast<int64_t>(action.ebutton)));
      ac->env->set("event", se::make_dict(std::move(f)));
    } else if (!action.event_fields.empty() || !action.event_values.empty()) {
      std::vector<std::pair<std::string, se::value_t>> f;
      for (const auto &kv : action.event_fields)
        f.emplace_back(kv.first, se::value_t(kv.second));
      for (const auto &kv : action.event_values)
        f.push_back(kv);
      ac->env->set("event", se::make_dict(std::move(f)));
    }
    // A child the action forks shares this context: recorded, so the context stays until it ends.
    ac->ictx.on_child = [raw = ac.get()](int pid) { raw->children.push_back(pid); };
    ac->done = action.done;
    ac->script = script;
    if (cov_) [[unlikely]]
      cov_->program_started(ac->cov_text = script);
    se::execute_options opts;
    opts.env = ac->env;
    opts.owner = owner_; // so ~Impl's kill_owner reaps exactly this document's processes
    opts.name = program_process_name("action", script); // SDK-9: (ps) names it
    own_scope(opts, *ac);
    opts.max_steps = action.max_steps ? *action.max_steps : caps.steps;
    opts.max_time = caps.time;
    opts.max_memory = max_bytes;
    // §6.6 its scope's functions first. Throws se::parse_error on a syntax error.
    const int pid = sched.execute(action.functions + script, opts);
    live_actions_[pid] = std::move(ac); // keep the context alive until the process (and the
                                        // children it forked) end
  } catch (const std::exception &e) {
    if (cov_ && dynamic_cast<const se::parse_error *>(&e)) [[unlikely]]
      cov_->program_ended(script, program_end::killed); // ACV-5 a syntax error ended it
    if (action.done)
      action.done(std::string("failed: ") + e.what());
    else
      warn_once(std::string("ari: on: action program failed: ") + e.what() + " [" + script + "]");
  }
}

cvc::state_exec::async_scheduler *Runtime::Impl::scheduler_to_pump() {
  namespace se = cvc::state_exec;
  if (used_scheduler_)
    return &app.exec_scheduler(); // this document's own processes: pumped every drain, as always
  if (!seen_scheduler_)
    seen_scheduler_ = exec_scheduler_probe::built(app);
  if (!seen_scheduler_)
    return nullptr; // nothing ever used it: nothing to pump, and it stays unbuilt
  // Someone else's processes (a scene's overlay tasks, a host verb's): pumped while any is live,
  // and while anything posted waits there (S2.md section 0 row 22): a router entry homed at group
  // 0, such as an isolated document's send or wait on a `/` channel, would wait for a live process
  // there, which may never come. A post while none is live joins its pending messages, in order.
  const se::scheduler_stats s = seen_scheduler_->get_stats();
  const int live = s.total_processes - s.terminated - s.killed - s.failed;
  return live > 0 || seen_scheduler_->has_pending_ingress() ? seen_scheduler_ : nullptr;
}

void Runtime::Impl::sweep_document() {
  if (cvc::state_exec::async_scheduler *sched = group_            ? &group_->sched()
                                                : used_scheduler_ ? &app.exec_scheduler()
                                                                  : nullptr)
    sweep_actions(*sched);
  // S3b (S3-Q12): the children in the spawn groups, each on its group's scheduler, as an action
  // group's are: host thread, between frames, so no pump runs them now.
  for (const auto &sg : spawn_groups_)
    reap_spawned(sg->group->sched(), sg->children);
}

void Runtime::Impl::reap_spawned(cvc::state_exec::async_scheduler &on, std::vector<int> &children) {
  namespace se = cvc::state_exec;
  std::erase_if(children, [&](int pid) {
    const auto info = on.get_process_info(pid);
    if (info && !se::is_finished(info->status))
      return false; // still in flight
    const std::string why = on.get_exit_error(pid).value_or("killed");
    if (info && info->status == se::process_status::killed && why != se::kMovedExitError)
      warn_once("ari: on: spawned program did not complete: " + why); // a moved one goes on
    else if (info && info->status == se::process_status::failed)
      warn_once(std::string("ari: on: spawned program failed: ") +
                failure_report(info->exit_exception, info->exit_error));
    on.reap(pid);
    return true;
  });
}

void Runtime::Impl::apply_queued_spawns(const std::string &scope) noexcept {
  namespace se = cvc::state_exec;
  // The log line from its pieces, put together inside the try: nothing here may throw.
  const auto note = [&](std::initializer_list<std::string_view> parts) noexcept {
    try {
      std::string text = "ari: quitting the application at '" + scope + "': ";
      for (const std::string_view part : parts)
        text += part;
      app.log(1, text);
    } catch (...) {
    }
  };
  const char *const left = "a child still queued there is made there and runs on";
  for (const auto &sg : spawn_groups_) {
    se::exec_group &g = *sg->group;
    se::async_scheduler &s = g.sched();
    if (!s.has_pending_ingress())
      continue;
    // Held by a pump (a pump_all's claim, or this thread's own): its entries are that pump's.
    if (g.pumping_here() || g.pool_link().call.load(std::memory_order_acquire) != nullptr) {
      note({"its spawn group '", g.opts().name, "' is being pumped: ", left});
      continue;
    }
    try {
      se::async_scheduler::pump_owner_scope token(s); // throws while another thread pumps it
      // A drain that throws drops the entry that threw and puts the rest back (exec_router.h's
      // throw rule), so the next round gets further; what posts meanwhile may need a round more.
      constexpr int kRounds = 4;
      for (int round = 0; round < kRounds && s.has_pending_ingress(); ++round) {
        try {
          s.drain_ingress();
        } catch (const std::exception &e) {
          note({"applying its spawn group's queued entries: ", e.what()});
        }
      }
    } catch (const std::exception &e) { // kPumpedElsewhereError
      note({"its spawn group '", g.opts().name, "' is pumped elsewhere (", e.what(), "): ", left});
    } catch (...) {
      note({"its spawn group '", g.opts().name, "': an unknown exception"});
    }
  }
}

bool Runtime::Impl::starts_frame() {
  if (!pump_clock_)
    pump_clock_ = pump_clock_of(app);
  std::lock_guard<std::mutex> lock(pump_clock_->mutex);
  const bool next = pumped_at_ == pump_clock_->frames; // pumped since the last boundary?
  if (next)
    ++pump_clock_->frames;
  pumped_at_ = pump_clock_->frames;
  return next;
}

void Runtime::Impl::pump_frame() {
  namespace se = cvc::state_exec;
  se::async_scheduler *sched = scheduler_to_pump();
  // Group 0's token while it is pumped here, as exec_pump_frame takes it (S1-Q4). Another thread
  // may hold it a moment (pycvc's ExecPool.run_all drains group 0's posts under it, S2b): group 0
  // is skipped for this drain then, and what it has waits for the next.
  std::optional<se::async_scheduler::pump_owner_scope> token;
  if (sched) {
    try {
      token.emplace(*sched);
    } catch (const std::runtime_error &) {
      sched = nullptr;
    }
  }
  if (sched) {
    // Apply any cross-thread post_message() deliveries FIRST, so a delivery that readies a parked
    // (msg-recv …) receiver is seen by sync_run's has_runnable() gate — otherwise, with everything
    // parked, sync_run would skip stepping and never drain the ingress itself.
    sched->drain_ingress();
    // Frame boundary: re-ready any process parked by (await …) in a PRIOR frame. Called here, once
    // per app frame however many Runtimes pump (starts_frame), NOT inside step()/sync_run, so an
    // await crosses exactly one frame.
    if (starts_frame())
      sched->wake_awaiting();
    // Pump a bounded slice: a quick (non-suspending) action completes within THIS drain (so a
    // fire-then-check interaction still sees its effect immediately), while an action that parks
    // on await/sleep/msg-recv yields and resumes on a later frame. Global step + time backstops
    // bound the pump -- se::time_budgets, so on a loaded machine, where the OS deschedules this
    // thread, a quick action still completes within this drain; per-process step caps kill
    // runaways.
    sched->sync_run(kPumpMaxSteps, kPumpMaxSeconds);
  }
  token.reset(); // not held across the document's group's pump
  // An isolated document's group, one pump through the app's pool, as exec_pump_frame() would
  // pump it: a host with one Runtime that opts in may keep calling drain() (td 4.12). Its pump
  // drains, wakes the frame-waiters and runs a slice of the same budget. Its action groups (S3d)
  // and spawn groups (S3b) in the same call, as exec_pump_frame lists them.
  if (group_) {
    std::vector<se::exec_group *> groups{group_.get()};
    for (const auto &ag : action_groups_)
      groups.push_back(ag->group.get());
    for (const auto &sg : spawn_groups_)
      groups.push_back(sg->group);
    app.exec_pool().pump_all(groups, se::pump_budget{kPumpMaxSteps, kPumpMaxSeconds},
                             std::chrono::steady_clock::now() + std::chrono::milliseconds(100));
  }
}

void Runtime::Impl::sweep_actions(cvc::state_exec::async_scheduler &sched) {
  namespace se = cvc::state_exec;
  // Sweep: a finished process is reaped (nothing reads its result), a killed or failed one is
  // reported, and a still-parked one is kept for a later frame. A run_program one's caller is told
  // how it ended instead. Each on the scheduler it runs on (S3d): an action's and its forks' are
  // its context's, an action group's children are its, the rest are `sched`'s (the document's).
  const auto reap_ended = [&](se::async_scheduler &on, int pid, const char *what,
                              const std::string &script = std::string(),
                              const std::function<void(const std::string &)> &done = {}) {
    const auto info = on.get_process_info(pid);
    if (info && !se::is_finished(info->status))
      return false; // ready/running/waiting — still in flight (e.g. parked on await/msg-recv)
    if (done) {     // run_program: its caller reports it
      std::string how;
      if (info && info->status == se::process_status::killed)
        how = "did not complete: " + on.get_exit_error(pid).value_or("killed");
      else if (info && info->status == se::process_status::failed)
        how = "failed: " + failure_report(info->exit_exception, info->exit_error);
      on.reap(pid);
      done(how);
      return true;
    }
    const std::string why = on.get_exit_error(pid).value_or("killed");
    if (info && info->status == se::process_status::killed && why != se::kMovedExitError)
      // The exit error says why: a syntax error (scripts are read inside the process), a runtime
      // error or a resource limit. A moved one goes on where it was restored: no warning.
      warn_once(std::string("ari: on: ") + what + " did not complete: " + why +
                program_tag(script));
    else if (info && info->status == se::process_status::failed)
      // An exception the program didn't catch: its class, message and where it was raised.
      warn_once(std::string("ari: on: ") + what + " failed: " +
                failure_report(info->exit_exception, info->exit_error) + program_tag(script));
    on.reap(pid);
    return true;
  };
  sweeping_actions_ = true;
  for (auto it = live_actions_.begin(); it != live_actions_.end();) {
    ActionContext &ac = *it->second;
    se::exec_group *const in = group_for(ac.ictx.sched);
    se::async_scheduler &where = in ? in->sched() : sched;
    if (cov_ && !ac.ended) [[unlikely]]
      count_program(*cov_, where, it->first, ac);
    if (!ac.ended)
      ac.ended = reap_ended(where, it->first, "action program", ac.script, ac.done);
    // The children it forked share its context, so the context stays until they end too.
    std::erase_if(ac.children,
                  [&](int pid) { return reap_ended(where, pid, "forked program", ac.script); });
    if (ac.ended && ac.children.empty())
      it = live_actions_.erase(it);
    else
      ++it;
  }
  sweeping_actions_ = false;
  for (auto &[pid, ac] : started_in_sweep_)
    live_actions_[pid] = std::move(ac);
  started_in_sweep_.clear();
  // Spawned children, and what they and the residents fork: a finished one's process would keep
  // its context (an environment with every intrinsic) for the app's life.
  std::erase_if(spawned_children_,
                [&](int pid) { return reap_ended(sched, pid, "spawned program"); });
  for (const auto &ag : action_groups_)
    std::erase_if(ag->children,
                  [&](int pid) { return reap_ended(ag->group->sched(), pid, "spawned program"); });
  // A resident never finishes on its own, so one that was killed or failed is reported and
  // restarted (retire_if_stopped).
  retire_if_stopped(sched, tick_resident_, "on_tick:", tick_channel());
  retire_if_stopped(sched, key_resident_, "on_key:", key_channel());
  retire_if_stopped(sched, pointer_resident_, "on_pointer:", pointer_channel());
  retire_if_stopped(sched, signal_resident_, "on_signal:", signal_channel());
  for (auto &[sub_prefix, t] : mount_ticks_)
    retire_if_stopped(sched, t.resident, "on_tick: of mount '" + sub_prefix + "'", t.channel);
}

void Runtime::Impl::retire_if_stopped(cvc::state_exec::async_scheduler &sched, Resident &r,
                                      const std::string &lane, const std::string &channel) {
  namespace se = cvc::state_exec;
  if (r.pid < 0)
    return;
  if (cov_ && r.ctx) [[unlikely]]
    count_program(*cov_, sched, r.pid, *r.ctx);
  const auto info = sched.get_process_info(r.pid);
  if (!info || !se::is_finished(info->status))
    return;
  if (info->status == se::process_status::killed)
    warn_once("ari: " + lane + " resident [" + channel +
              "] stopped: " + sched.get_exit_error(r.pid).value_or("killed"));
  else if (info->status == se::process_status::failed)
    warn_once("ari: " + lane + " resident [" + channel +
              "] failed: " + failure_report(info->exit_exception, info->exit_error));
  sched.reap(r.pid);
  r.pid = -1;
  r.ctx.reset(); // a child it forked keeps the context alive itself (process::keep_alive)
  r.quick_stops = drains_ - r.started < kQuickStop ? r.quick_stops + 1 : 1;
  if (r.quick_stops > kMaxQuickStops) {
    r.given_up = true;
    warn_once("ari: " + lane + " resident [" + channel + "] stopped " +
              std::to_string(kMaxQuickStops) +
              " times in a row soon after starting: not restarted "
              "again");
    return;
  }
  // At once after its first stop, then 1, 2, 4 ... drains later.
  const std::uint64_t delay =
      r.quick_stops <= 1 ? 0 : std::min(kRestartMaxDelay, std::uint64_t{1} << (r.quick_stops - 2));
  r.retry_at = drains_ + delay;
}

void Runtime::Impl::stop_resident(Resident &r) {
  if (r.pid >= 0) { // killed and reaped (S1-Q8): its record goes with it, on a reload too
    cvc::state_exec::async_scheduler &sched = current_sched();
    sched.kill(r.pid);
    sched.reap(r.pid);
  }
  r = Resident{};
}

void Runtime::Impl::ensure_resident(const std::string &channel, const std::string &body,
                                    Resident &r) {
  ensure_resident(channel, body, r, prefix, doc_functions);
}

void Runtime::Impl::ensure_resident(const std::string &channel, const std::string &body,
                                    Resident &r, const std::string &chroot,
                                    const std::string &functions) {
  if (body.empty() || r.pid >= 0 || r.given_up || drains_ < r.retry_at || r.remote)
    return; // nothing to run, already running (residents submit ONCE), or not restarted yet
  if (move_holds(chroot))
    return; // ARIADNE_SHELL_SH17.md 4.14 (SH17f) frozen for its move: started where it ends up
  namespace se = cvc::state_exec;
  // ARIADNE_SHELL_SH17.md 4.3 (SH17c) under an out-of-process application: its process runs it
  // (and restarts it as this would), woken by the frame's tick.
  bool held = false;
  ProgramLink *const l = link_for(chroot, nullptr, &held);
  if (held)
    return; // its process is not running now: started there once one is, never here
  if (l) {
    start_remote(
        *l, "tick", chroot, functions, body,
        {{"channel", se::value_t(channel)},
         {"max_step_time", se::value_t(resident_max_step_time(cvc::state::instance(app)))}});
    r.remote = true;
    r.started = drains_;
    return;
  }
  try {
    // Resident writes confined to its document or mount. A resident has no with-lock default
    // (docs/STATE_EXEC_LOCKS.md 14.2 Q1): a request with no :timeout waits as long as it takes.
    std::shared_ptr<ActionContext> ac = make_action_context(chroot, std::nullopt);
    se::async_scheduler &sched = current_sched(); // the document's: its group's, else group 0's
    // A child it spawns runs in the resident's scope (its document's or its mount's); one it forks
    // shares the resident's context, which lives until the Runtime does. Both are reaped once they
    // end.
    ac->ictx.spawn_context = [this, notify = ac->notify, held = ac->held, no = ac->no_programs,
                              grant = ac->proc_grant](const se::intrinsics_context &parent) {
      return spawn_child(parent, notify, held, no, grant);
    };
    ac->ictx.on_child = [this](int pid) { spawned_children_.push_back(pid); };
    // Park-then-run loop on `channel`: msg-recv parks the process between deliveries and BINDS each
    // delivered value as `event`, so an on_key/on_pointer body reads (get-attr event "key");
    // on:tick simply ignores `event`. The body runs once per delivery, then loops back to park. No
    // total step cap (a resident loops forever; the per-frame pump budget bounds each activation,
    // and the msg-recv guarantees a park every iteration).
    const std::string wrapped = functions + // §6.6 defined once, before the loop
                                "(while t (let ((event (msg-recv \"" + channel + "\"))) " + body +
                                "))";
    se::execute_options opts;
    opts.env = ac->env;
    opts.owner = owner_; // reaped by ~Impl's kill_owner(owner_) on teardown
    opts.name = resident_process_name(channel); // SDK-9: on_tick, on_key ...
    own_scope(opts, *ac);
    opts.max_steps = 0;  // unlimited total — a resident loops forever (see above)
    opts.max_time = 0.0; // unlimited TOTAL run-time; the per-STEP cap below is the hang backstop
    // §13.8 resident per-STEP time cap: a resident has no total budget, so give it a per-step
    // deadline (fresh each step) so a single step that loops in-place (a runaway native builtin)
    // can't HANG the host's per-frame drain — it is aborted + the resident killed. A healthy
    // on:tick/on_key body is far under this, and a per-node DSL loop is bounded by the pump's own
    // per-drain cap; this only bites an in-STEP loop the pump can't interrupt. One it kills is
    // restarted (retire_if_stopped).
    opts.max_step_time = resident_max_step_time(cvc::state::instance(app));
    r.pid = sched.execute(wrapped, opts);
    if (cov_) [[unlikely]]
      cov_->program_started(ac->cov_text = body);
    r.ctx = std::move(ac);
    r.started = drains_;
  } catch (const std::exception &e) {
    r.given_up = true; // its text is what failed: starting it again would fail the same way
    warn_once("ari: resident failed to start [" + channel + "]: " + e.what());
  }
}

void Runtime::Impl::ensure_tick_resident() {
  ensure_resident(tick_channel(), tick_script_, tick_resident_);
  // A mount's starts as the mount is first drawn (ensure_mount_tick); this restarts a stopped one,
  // drawn or not.
  for (auto &[sub_prefix, t] : mount_ticks_)
    ensure_resident(t.channel, t.body, t.resident, sub_prefix, t.functions);
}

namespace {

// A name as a JSON string, appended to `out`.
void append_json_name(std::string &out, const std::string &name) {
  out += '"';
  for (const char ch : name) {
    const auto c = static_cast<unsigned char>(ch);
    if (c == '"' || c == '\\') {
      out += '\\';
      out += ch;
    } else if (c < 0x20) {
      char esc[8];
      std::snprintf(esc, sizeof esc, "\\u%04x", c);
      out += esc;
    } else {
      out += ch;
    }
  }
  out += '"';
}

// A list of names as JSON text: ["Left","Space"]. What (json-parse ...) reads back as a list.
std::string json_names(const std::vector<std::string> &names) {
  std::string out = "[";
  for (std::size_t i = 0; i < names.size(); ++i) {
    if (i)
      out += ',';
    append_json_name(out, names[i]);
  }
  return out + "]";
}

// A gamepad's readings that are not zero as JSON text, by name: {"A":1,"LeftX":-0.5}; "" for none.
// To a thousandth, so a resting stick's noise is not a write a frame; written from integers, so no
// locale's decimal comma gets in.
std::string json_readings(const std::map<std::string, double> &inputs) {
  std::string out;
  for (const auto &[name, reading] : inputs) {
    if (name.empty() || !std::isfinite(reading))
      continue;
    const long n = std::lround(std::clamp(reading, -1.0, 1.0) * 1000.0);
    if (n == 0)
      continue;
    out += out.empty() ? '{' : ',';
    append_json_name(out, name);
    out += n < 0 ? ":-" : ":";
    const long m = std::labs(n);
    if (m == 1000) {
      out += '1';
      continue;
    }
    std::string digits = std::to_string(1000 + m).substr(1); // 3 digits, zero-filled
    digits.erase(digits.find_last_not_of('0') + 1);
    out += "0." + digits;
  }
  return out.empty() ? out : out + '}';
}

} // namespace

void Runtime::Impl::note_key_held(const InputEvent &ev) {
  if (!ev.is_keyboard() || ev.key.empty())
    return;
  std::lock_guard<std::mutex> lock(keys_held_mutex_);
  const auto at = std::find(keys_held_.begin(), keys_held_.end(), ev.key);
  if (ev.kind == InputEvent::Kind::KeyDown) {
    if (at == keys_held_.end() && keys_held_.size() < 64) { // a stuck keyboard is not a list
      keys_held_.push_back(ev.key);
      keys_held_changed_ = true;
    }
  } else if (at != keys_held_.end()) {
    keys_held_.erase(at);
    keys_held_changed_ = true;
  }
}

void Runtime::Impl::write_pads() {
  PadTexts held;
  {
    std::lock_guard<std::mutex> lock(keys_held_mutex_);
    held = pads_held_;
  }
  const PadTexts none;
  if (held == none && pads_written_.empty())
    return;
  cvc::state &root = cvc::state::instance(app);
  const auto write_at = [&](const std::string &scope, bool takes) {
    const PadTexts &want = takes ? held : none;
    const auto had = pads_written_.find(scope);
    const PadTexts last = had == pads_written_.end() ? none : had->second;
    if (want == last)
      return;
    if (!scope.empty() && !root.findDescendant(scope)) { // its subtree was deleted: not made again
      pads_written_.erase(scope);
      return;
    }
    for (std::size_t slot = 0; slot < want.size(); ++slot) {
      if (want[slot] == last[slot])
        continue;
      const std::string text = want[slot].empty() ? "{}" : want[slot];
      write<std::string>(app, resolve_bind(scope, "ariadne.input.pads." + std::to_string(slot)),
                         text);
      if (slot == 0)
        write<std::string>(app, resolve_bind(scope, "ariadne.input.pad"), text);
    }
    if (want == none)
      pads_written_.erase(scope);
    else
      pads_written_[scope] = want;
  };
  // The scopes that stop taking them first, so no two hold a reading at once: one no longer
  // ticking (its on_tick: went) stops too.
  std::vector<std::string> stopped;
  for (const auto &[scope, texts] : pads_written_)
    if (!move_holds(scope) && // SH17f held while frozen for a move, as its keys are
        ((scope != prefix && mount_ticks_.count(scope) == 0) || !takes_pads_now(scope)))
      stopped.push_back(scope);
  for (const std::string &scope : stopped)
    write_at(scope, false);
  if (takes_pads_now(prefix))
    write_at(prefix, true);
  for (const auto &[sub_prefix, t] : mount_ticks_)
    if (takes_pads_now(sub_prefix) && !move_holds(sub_prefix))
      write_at(sub_prefix, true);
}

void Runtime::Impl::write_frame_clock() {
  write_pads();
  // The keys held, for every document whether it ticks or not: a frame's write when they changed.
  std::string keys;
  {
    std::lock_guard<std::mutex> lock(keys_held_mutex_);
    if (keys_held_changed_) {
      keys_held_changed_ = false;
      keys = json_names(keys_held_);
    }
  }
  const bool keys_moved = !keys.empty() && keys != keys_held_text_;
  if (keys_moved)
    keys_held_text_ = keys;
  const bool ticks = tick_resident_.pid >= 0 || !mount_ticks_.empty();
  if (!ticks && !keys_moved)
    return;
  // The clock moves on the frames that tick: the first one's index is 1, its time and dt 0.
  double now = frame_last_, dt = 0.0;
  if (ticks) {
    now = steady_seconds();
    if (frame_started_ < 0.0)
      frame_started_ = frame_last_ = now;
    dt = now - frame_last_;
    frame_last_ = now;
    ++frame_index_;
  }
  cvc::state &root = cvc::state::instance(app);
  // `keys_text`: the list this scope gets, null for none this frame.
  const auto write_at = [&](const std::string &scope, bool clock, const std::string *keys_text) {
    if (!scope.empty() && !root.findDescendant(scope))
      return; // its subtree was deleted: the clock does not make it again
    if (clock && ticks) {
      write<int64_t>(app, resolve_bind(scope, "ariadne.frame.index"),
                     static_cast<int64_t>(frame_index_));
      write<double>(app, resolve_bind(scope, "ariadne.frame.time"), now - frame_started_);
      write<double>(app, resolve_bind(scope, "ariadne.frame.dt"), dt);
    }
    if (keys_text)
      write<std::string>(app, resolve_bind(scope, "ariadne.input.keys"), *keys_text);
  };
  write_at(prefix, tick_resident_.pid >= 0, keys_moved ? &keys_held_text_ : nullptr);
  // ARIADNE_SHELL_SH20.md F7 a mount's: the keys held while it takes keys now, else [] (written
  // once as it stops); each when it differs from what it last got, which starts as [], so a mount
  // that never takes keys is never written.
  const std::string none = "[]";
  for (const auto &[sub_prefix, t] : mount_ticks_) {
    if (move_holds(sub_prefix)) // SH17f held while frozen for a move
      continue;
    const std::string &want = takes_keys_now(sub_prefix) ? keys_held_text_ : none;
    const auto had = mount_keys_text_.find(sub_prefix);
    const bool differs = had == mount_keys_text_.end() ? want != none : had->second != want;
    if (differs)
      mount_keys_text_[sub_prefix] = want;
    write_at(sub_prefix, t.resident.pid >= 0, differs ? &want : nullptr);
  }
}

void Runtime::Impl::post_tick() {
  if (tick_resident_.pid < 0 && mount_ticks_.empty())
    return; // no tick resident registered
  // Wake each tick resident for one activation this frame. Post only when nothing is queued on its
  // channel, so a resident that can't keep up doesn't accrue a backlog of ticks (coalesce). To the
  // document's scheduler, where the residents run, between pumps.
  auto &sched = current_sched();
  const auto wake = [&](const std::string &channel) {
    if (sched.pending_message_count(channel) == 0)
      sched.post_message(channel, cvc::state_exec::value_t(std::string("tick")));
  };
  if (tick_resident_.pid >= 0)
    wake(tick_channel());
  for (const auto &[sub_prefix, t] : mount_ticks_)
    if (t.resident.pid >= 0 && !move_holds(sub_prefix)) // SH17f held while frozen for a move
      wake(t.channel);
}

void Runtime::Impl::ensure_mount_tick(const std::string &sub_prefix, const Widget &w) {
  MountTick &t = mount_ticks_[sub_prefix];
  if (!t.channel.empty())
    return; // started once per mount, not per frame (ensure_tick_resident restarts it)
  t.body = w.tick_script;
  t.functions = w.functions ? w.functions->prelude : std::string();
  t.channel = owner_ + "#tick@" + sub_prefix;
  t.repeat = emitting_repeat_;
  t.instance = emitting_instance_;
  t.key = emitting_key_;
  ensure_resident(t.channel, t.body, t.resident, sub_prefix, t.functions);
}

void Runtime::Impl::drop_mount_ticks() {
  if (mount_ticks_.empty())
    return;
  // The new tree's mounts outside any repeat: (a repeated one is made per frame), by sub-prefix,
  // composed as emit_container composes them.
  std::map<std::string, std::string> kept;
  std::vector<std::pair<const Widget *, std::string>> todo{{&root, prefix}}; // node, its scope
  for (const auto &[sub, slot] : mount_slots_) // ARIADNE_SHELL.md 4.2 a mounts: entry's, kept
    if (slot.wrapper)
      todo.emplace_back(slot.wrapper.get(), slot.parent_scope);
  while (!todo.empty()) {
    auto [w, inner] = std::move(todo.back());
    todo.pop_back();
    if (!w->repeat.empty())
      continue;
    if (!w->scope.empty()) {
      inner = resolve_bind(inner, w->scope);
      if (!w->tick_script.empty())
        kept[inner] = (w->functions ? w->functions->prelude : std::string()) + w->tick_script;
    }
    for (auto c = w->children.rbegin(); c != w->children.rend(); ++c)
      todo.emplace_back(&*c, inner);
  }
  for (auto it = mount_ticks_.begin(); it != mount_ticks_.end();) {
    const auto k = kept.find(it->first);
    if (it->second.repeat || k == kept.end() ||
        k->second != it->second.functions + it->second.body) {
      stop_resident(it->second.resident);
      it = mount_ticks_.erase(it);
    } else {
      ++it;
    }
  }
}

void Runtime::Impl::sweep_repeated_ticks(const Widget *tmpl, const RepeatInstances &live) {
  for (auto it = mount_ticks_.begin(); it != mount_ticks_.end();) {
    if (it->second.repeat == tmpl && !live.has(it->second.instance, it->second.key)) {
      stop_resident(it->second.resident);
      it = mount_ticks_.erase(it);
    } else {
      ++it;
    }
  }
  // A repeated mount's instances it no longer has (a site the user removed): made again if the
  // child comes back. Its state, under its sub-prefix, stays, as a quit application's does.
  for (auto it = mount_instances_.lower_bound({tmpl, std::string()});
       it != mount_instances_.end() && it->first.first == tmpl;) {
    int index = -1;
    if (!live.keyed)
      index = std::atoi(it->first.second.c_str());
    if (!live.has(index, it->first.second))
      it = mount_instances_.erase(it);
    else
      ++it;
  }
}

void Runtime::Impl::ensure_input_residents() {
  ensure_resident(key_channel(), key_script_, key_resident_);
  ensure_resident(pointer_channel(), pointer_script_, pointer_resident_);
}

void Runtime::Impl::deliver_input(const InputEvent &ev) {
  namespace se = cvc::state_exec;
  // Keyboard events feed the on_key resident, mouse events the on_pointer resident, and the tap
  // the ones it takes. Drop the event if nothing takes it (no point queueing events nothing will
  // drain).
  const bool keyboard = ev.is_keyboard();
  const bool resident = (keyboard ? key_resident_ : pointer_resident_).pid >= 0;
  const bool tapped =
      (tap_kinds_.load() & (keyboard ? Runtime::tap_key : Runtime::tap_pointer)) != 0;
  if (!resident && !tapped)
    return;
  // A dict with EVERY field always populated: get-attr throws on a missing key, so an on_* body can
  // read any field of any event kind (unused fields are 0/""). These names are the .ari event
  // contract — (get-attr event "kind"/"key"/"mods"/"x"/"y"/"dx"/"dy"/"button"/"clicks"/"repeat").
  std::vector<std::pair<std::string, se::value_t>> f;
  f.emplace_back("kind", se::value_t(std::string(ev.kind_name())));
  f.emplace_back("key", se::value_t(ev.key));
  f.emplace_back("mods", se::value_t(static_cast<int64_t>(ev.mods)));
  f.emplace_back("repeat", se::value_t(ev.repeat));
  f.emplace_back("x", se::value_t(static_cast<double>(ev.x)));
  f.emplace_back("y", se::value_t(static_cast<double>(ev.y)));
  f.emplace_back("dx", se::value_t(static_cast<double>(ev.dx)));
  f.emplace_back("dy", se::value_t(static_cast<double>(ev.dy)));
  f.emplace_back("button", se::value_t(static_cast<int64_t>(ev.button)));
  f.emplace_back("clicks", se::value_t(static_cast<int64_t>(ev.clicks)));
  if (tapped) // a dict of its own: a program may change the one it gets
    tap(keyboard ? "key" : "pointer", se::make_dict(f));
  // NO coalesce (unlike post_tick): every event must arrive. A burst in one frame FIFO-queues on
  // the channel and the resident drains them one per loop iteration during the pump.
  if (resident)
    current_sched().post_message(keyboard ? key_channel() : pointer_channel(),
                                 se::make_dict(std::move(f)));
}

void Runtime::Impl::deliver_tapped() {
  std::vector<std::pair<std::string, cvc::state_exec::value_t>> events;
  {
    std::lock_guard<std::mutex> lock(tapped_mutex_);
    events.swap(tapped_);
  }
  if (tap_)
    for (const auto &[kind, event] : events)
      tap_(kind, event);
}

Runtime::Runtime(cvc::app &app, std::string prefix) : m_(new Impl(app, std::move(prefix))) {
  // ACV-5 CVC_ARI_COVERAGE, read once per app; or a host that turned coverage on itself.
  if (coverage_tables *t = enable_exec_coverage_from_env(app)) [[unlikely]] {
    m_->cov_ = &t->doc;
    bind_exec_coverage(app); // ACV-2 what the app's exec scheduler runs, counted (DSL layer)
  }
}

Runtime::~Runtime() = default;

cvc::app &Runtime::app() const { return m_->app; }

void Runtime::Impl::load_names() const {
  namespace se = cvc::state_exec;
  const std::uint64_t generation = action_intrinsics_generation(app);
  if (names_valid && names_generation == generation)
    return;
  std::set<std::string> found, init_found;
  const NotifyScope notify = notify_scope(prefix);
  const auto collect = [](const se::environment_ptr &env, std::set<std::string> &into) {
    for (const se::environment *e = env.get(); e; e = e->outer.get())
      for (const auto &kv : e->bindings)
        into.insert(kv.first);
  };
  probe_env([&](const se::environment_ptr &env, se::intrinsics_context &ictx) {
    // As the document's programs get them: by kind in an `any` group, the host verbs too. What
    // init: gets is what is bound before the host verbs (run_scoped_program binds no more).
    install_providers(app, env, ictx, group_.get());
    bind_own_intrinsics(env, ictx, group_.get());
    collect(env, init_found);
    install_host_verbs(env, group_.get(), *ictx.host, notify, ictx.root_path, ictx);
    if (scope_principal(app, prefix).local()) // as program_hooks' fill binds it for the document
      bind_proc_verbs(app, env, *ictx.host, ictx.root_path);
    collect(env, found);
  });
  found.insert("has?"); // bound per program (bind_has), not by a provider
  init_found.insert("has?");
  names = std::move(found);
  init_names = std::move(init_found);
  names_valid = true;
  names_generation = generation;
}

bool Runtime::has_function(const std::string &name) const { return m_->has_function(name); }

std::vector<std::string> Runtime::program_names() const {
  std::lock_guard<std::mutex> lock(m_->names_mutex);
  m_->load_names();
  return {m_->names.begin(), m_->names.end()};
}

void Runtime::set_scene_capable(bool on) { m_->scene_capable = m_->mount_scenes = on; }
void Runtime::set_mount_scenes(bool on) { m_->mount_scenes = on; }
bool Runtime::mount_scenes() const { return m_->mount_scenes; }
bool Runtime::main_window_shows_scene() {
  if (!m_->front_shown().empty())
    return false; // ARIADNE_SHELL.md 4.4 an application's scene (or canvas) is in front
  return !m_->root.main_window || m_->main_look(nullptr).show == MainWindowShow::Scene;
}
void Runtime::set_system_appearance(const std::string &mode) {
  const std::string m = mode == "dark" || mode == "light" ? mode : std::string();
  if (m != m_->appearance_.system) {
    m_->appearance_.system = m;
    m_->appearance_.dirty = true;
  }
}
void Runtime::set_appearance_override(const std::string &theme) {
  if (theme != m_->appearance_.override_theme) {
    m_->appearance_.override_theme = theme;
    m_->appearance_.dirty = true;
  }
}
void Runtime::set_ui_theme_folders(UiThemeFolders folders) {
  m_->appearance_.folders = std::move(folders);
  refresh_ui_themes();
}
void Runtime::refresh_ui_themes() {
  m_->appearance_.catalogue.reset();
  m_->appearance_.theme_key.clear();
  m_->appearance_.dirty = true;
}
UiLook Runtime::ui_look() const {
  return m_->appearance_.look ? *m_->appearance_.look
                              : resolve_ui_look(default_ui_theme(), UiMode::dark, {}, {});
}
std::string Runtime::front_scope() const { return m_->front_scope(); }
std::string Runtime::front_scene() const { return m_->front_scene(); }
std::string Runtime::focus() const { return m_->focused_app_; }
bool Runtime::focus_on_main() const { return m_->focus_on_ == Impl::FocusOn::Main; }
bool Runtime::has_focus(const std::string &scope) const {
  return m_->focused_app_.empty() ? m_->focus_app_of(scope).empty()
                                  : path_under(scope, m_->focused_app_);
}
bool Runtime::main_view_has_keys() const { return m_->main_keys_.load(); }
void Runtime::set_scene_shaders(bool on) { m_->scene_shaders = on; }
void Runtime::set_relay_document(bool on) { m_->relay_document = on; }

void Runtime::set_saved_mounted(bool on) { m_->saved_mounted = on; }

HostFacts Runtime::host_facts() const { return m_->facts(); }

bool Runtime::has(const std::string &name) const { return m_->has(name); }
bool Runtime::has_in_init(const std::string &name) const { return m_->has_in_init(name); }

void Runtime::refresh_program_names() {
  std::lock_guard<std::mutex> lock(m_->names_mutex);
  m_->names_valid = false;
  // A host verb or function registered since the placement may need the host thread (s-m4): the
  // placement is decided again before the next program starts if that kills nothing, else at the
  // document's next restart (R1b skeptic m3).
  m_->registered_since_placement_ = true;
}

void Runtime::add_program_intrinsics(ActionIntrinsicProvider provider) {
  add_program_intrinsics(std::move(provider), cvc::state_exec::provider_affinity::host_only);
}

void Runtime::add_program_intrinsics(ActionIntrinsicProvider provider,
                                     cvc::state_exec::provider_affinity affinity) {
  if (!provider)
    return;
  {
    std::lock_guard<std::mutex> lock(m_->own_mutex);
    m_->own_intrinsics.push_back(registered_provider{std::string(), std::move(provider), affinity});
  }
  std::lock_guard<std::mutex> lock(m_->names_mutex);
  m_->names_valid = false;
  // As a host verb registered late (refresh_program_names): it may need the host thread, so the
  // placement is decided again before the next program starts if that kills nothing, else at the
  // document's next restart.
  m_->registered_since_placement_ = true;
}

ActionIntrinsicProvider Runtime::program_intrinsics() const {
  namespace se = cvc::state_exec;
  const Impl *impl = m_.get();
  // Every kind as it is: run_init builds its env, and its children's, on its own thread.
  return [impl](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
    impl->bind_own_intrinsics(env, ictx, nullptr);
  };
}

void Runtime::register_read_function(const std::string &name, ReadFunction fn) {
  if (m_->reactive)
    m_->reactive->bind_read_function(name, fn);
  m_->read_functions[name] = std::move(fn);
}

void Runtime::set_backend(Backend *backend) {
  m_->backend = backend;
  *m_->backend_ref = backend;
  std::lock_guard<std::mutex> lock(m_->names_mutex);
  m_->names_valid = false; // the host verbs it answers (bind_backend_verbs) are its own
}

bool Runtime::media_busy() const {
  if (m_->images && m_->images->busy())
    return true;
  for (const auto &kv : m_->players) // §5.13 a player still fetching or opening its source
    if (kv.second.player && kv.second.player->state() == media::PlayerState::Loading)
      return true;
  return false;
}
bool Runtime::media_stale() const { return m_->drew_loading || media_busy(); }
const media::ImageCache *Runtime::media_cache() const { return m_->images.get(); }

void Runtime::set_media_base(std::string dir) {
  m_->media_base = std::move(dir);
  if (m_->images)
    m_->images->set_base(m_->media_base);
}

void Runtime::set_save_dir(std::string dir) { m_->saves->dir = std::move(dir); }

void Runtime::set_root(Widget root) {
  if (!m_->cov_) [[likely]] // ACV-5 a host that turned coverage on after making this runtime
    if (coverage_tables *t = exec_coverage(m_->app)) [[unlikely]]
      m_->cov_ = &t->doc;
  // ARIADNE_SHELL.md 4.2 the document's own first mounts: slot (none inside a mount), whose key
  // (app-open) writes: known before the first frame, so a resident started first finds it.
  {
    std::string key;
    std::vector<const Widget *> todo{&root}; // in tree order, on the heap: any depth
    while (!todo.empty()) {
      const Widget &w = *todo.back();
      todo.pop_back();
      if (!w.scope.empty() || !w.repeat.empty())
        continue;
      if (w.kind == Kind::Mounts && !w.bind.empty()) {
        key = resolve_bind(m_->prefix, w.bind);
        break;
      }
      for (auto c = w.children.rbegin(); c != w.children.rend(); ++c)
        todo.push_back(&*c);
    }
    m_->doc_slot_->set(key);
  }
  // Now, not at the swap: a resident submitted in the next drain() runs with these.
  m_->doc_functions = root.functions ? root.functions->prelude : std::string();
  m_->pending = std::move(root);
  m_->has_pending = true;
  m_->document_set_ = true;       // a document to place (ensure_placement)
  m_->placement_decided_ = false; // a new one is placed again, before it runs or is drawn
}

void Runtime::on(std::string event, std::function<void()> handler) {
  m_->handlers[std::move(event)] = std::move(handler);
}

bool Runtime::quit_mounted(const std::string &scope) {
  if (outer_app_scope(m_->prefix, scope).empty())
    return false;
  std::lock_guard<std::mutex> lock(m_->app_requests_->m);
  m_->app_requests_->quits.push_back(scope);
  return true;
}

void Runtime::set_main_view_pick(ContextPick pick) { m_->main_view_pick = std::move(pick); }

// A lane's program and the key bindings are read by the isolation rules (S1-Q6), and the channel
// policy was until S2-Q16: setting one decides the placement again before the next program starts
// (s-m2). Host thread, outside a pump (they kill residents).
void Runtime::set_tick_program(std::string script) {
  assert_outside_pump(m_->app, m_->group_.get());
  // Replacing the program kills any running resident so the new body starts fresh next drain.
  m_->stop_resident(m_->tick_resident_);
  m_->tick_script_ = std::move(script);
  m_->placement_decided_ = false;
}

void Runtime::set_key_program(std::string script) {
  assert_outside_pump(m_->app, m_->group_.get());
  m_->stop_resident(m_->key_resident_);
  m_->key_script_ = std::move(script);
  m_->placement_decided_ = false;
}

void Runtime::set_pointer_program(std::string script) {
  assert_outside_pump(m_->app, m_->group_.get());
  m_->stop_resident(m_->pointer_resident_);
  m_->pointer_script_ = std::move(script);
  m_->placement_decided_ = false;
}

void Runtime::set_signal_program(std::string script) {
  assert_outside_pump(m_->app, m_->group_.get());
  m_->stop_resident(m_->signal_resident_);
  m_->signal_script_ = std::move(script);
  m_->placement_decided_ = false;
}

bool Runtime::has_signal_program() const { return !m_->signal_script_.empty(); }

bool Runtime::post_signal(const std::string &signal, const std::string &source) {
  assert_outside_pump(m_->app, m_->group_.get()); // host thread, outside a pump (S1.10)
  const bool tapped = (m_->tap_kinds_.load() & tap_signal) != 0;
  bool resident = false;
  if (!m_->signal_script_.empty()) {
    // A stopped handler waiting out its restart delay is started now: the signal is for it.
    if (m_->signal_resident_.pid < 0)
      m_->signal_resident_.retry_at = 0;
    m_->ensure_resident(m_->signal_channel(), m_->signal_script_, m_->signal_resident_);
    resident = m_->signal_resident_.pid >= 0; // one that failed to start has warned
  }
  // ARIADNE_SHELL.md 4.6 without an on_signal: of its own (which passes signals on itself, with
  // app-signal), the document passes them on to its applications that hold delegate.signals: an
  // interrupt to the focused one, which takes it over, a request to end to every one.
  const bool taken = !resident && m_->signal_mounts(signal, source);
  if (!resident && !tapped)
    return taken; // no handler (or it failed to start): the host applies the signal's default
  namespace se = cvc::state_exec;
  std::vector<std::pair<std::string, se::value_t>> f;
  f.emplace_back("kind", se::value_t(std::string("signal")));
  f.emplace_back("signal", se::value_t(signal));
  f.emplace_back("source", se::value_t(source));
  if (tapped)
    m_->tap("signal", se::make_dict(f));
  if (resident)
    m_->current_sched().post_message(m_->signal_channel(), se::make_dict(std::move(f)));
  return true;
}

bool Runtime::finish_signals(double seconds) {
  const auto running = [this](const Impl::MountSlot &slot) {
    if (slot.link)
      for (const auto &[id, p] : slot.link->pending)
        if (p.signal)
          return true;
    return false;
  };
  const auto any = [&] {
    for (const auto &[sub, slot] : m_->mount_slots_)
      if (running(slot))
        return true;
    return false;
  };
  const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
  drain(); // the handlers the signal reached start here: sent to their processes
  bool done = !any();
  while (!done && std::chrono::steady_clock::now() < until) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    drain();
    done = !any();
  }
  drain(); // what the last of them wrote, applied before their processes go
  for (auto &[sub, slot] : m_->mount_slots_)
    if (slot.process) {
      if (running(slot))
        slot.process->kill("killed: its handler of a request to end ran past " +
                           std::to_string(seconds) + " s");
      else
        slot.process->close();
    }
  return done;
}

void Runtime::set_event_tap(unsigned kinds, EventTap tap) {
  m_->tap_ = std::move(tap);
  m_->tap_kinds_.store(m_->tap_ ? kinds : 0u);
  if (!m_->tap_kinds_.load()) {
    std::lock_guard<std::mutex> lock(m_->tapped_mutex_);
    m_->tapped_.clear();
  }
}

void Runtime::set_channel_policy(std::vector<std::string> declared, std::vector<std::string> global,
                                 bool strict, bool quiet) {
  // Installed on every action/resident ictx via the &channel_policy_ pointer set in submit_action /
  // submit_resident, so this applies from the next activation on. `strict` is the enforce switch;
  // warn/off pass strict=false (the load-time lint already surfaced those), leaving runtime
  // enforcement disabled. Empty lists + strict=false (the caller's default for an undeclared doc)
  // is fully permissive.
  m_->channel_policy_.declared = std::move(declared);
  m_->channel_policy_.global = std::move(global);
  m_->channel_policy_.enforce = strict;
  m_->channel_policy_.quiet = quiet;
  m_->placement_decided_ = false; // decided again (s-m2); the rules no longer read it (S2-Q16)
}

std::vector<std::string> Runtime::set_channel_flow(std::vector<ChannelFlow> flows) {
  // By scheduler key, as a program's msg-* resolves the name (resolve_channel_key): a global's
  // is its app-root key. Every action and resident context reads it through channel_policy_.
  namespace se = cvc::state_exec;
  // A load: the document's own channels start again, open and undeclared (a reload takes its new
  // policies; a close does not outlive its document), as its unload (~Impl) leaves them. What is
  // queued stays. A global's state is the app's, and stays; a document at the app's root has no
  // prefix, and every key is its own.
  m_->current_sched().release_channels(m_->channel_flow_prefix());
  std::vector<std::pair<std::string, se::channel_flow_policy>> out;
  std::vector<std::string> warnings;
  // IO-1b: a tee: is checked here, once, in the declaring document's scope, as its programs'
  // sends are: a sandboxed document's '/' copy is left out. A program that sends on the channel
  // later, a sandboxed module through a grant included, gets what is kept (declare_flow).
  const se::channel_policy *checks = &m_->channel_policy_;
  se::channel_policy boxed;
  if (const ScopePrincipal who = scope_principal(m_->app, m_->prefix); !who.local()) {
    boxed = m_->channel_policy_;
    boxed.sandbox = who.principal;
    checks = &boxed;
  }
  for (const ChannelFlow &f : flows) {
    se::channel_flow_policy p;
    if (f.capacity != 0)
      p.capacity = f.capacity;
    p.bytes = f.capacity != 0 && f.capacity_bytes;
    if (const std::optional<se::channel_full> full = se::parse_channel_full(f.full))
      p.full = *full;
    std::string key = se::resolve_channel_key(f.global ? std::string() : m_->prefix, f.name);
    // IO-1b: tee:, each copy by its key. A copy is checked as a program's send to it is, with
    // the declaration enforced whatever the lint: one that fails is left out, named.
    for (const std::string &t : f.tee) {
      std::string why;
      std::string to;
      if (t.find('#') != std::string::npos) {
        why = "a runtime channel takes no copies";
      } else {
        why = se::copy_target_refusal(*checks, t);
        if (why.empty())
          to = se::resolve_channel_key(m_->prefix, t);
        if (why.empty() && to == key)
          why = "it is the channel itself";
        if (why.empty() && std::find(p.copies.begin(), p.copies.end(), to) != p.copies.end())
          why = "it is named already";
        if (why.empty() && p.copies.size() >= se::kMaxChannelCopies)
          why = "a channel copies to at most " + std::to_string(se::kMaxChannelCopies);
      }
      if (why.empty())
        p.copies.push_back(std::move(to));
      else
        warnings.push_back("ari: channels: '" + f.name + "' tee: the copy to '" + t +
                           "' is left out: " + why);
    }
    out.emplace_back(std::move(key), std::move(p));
  }
  m_->channel_policy_.flow = std::move(out);
  // Declared now at its home, and again at a new one if the placement moves it (ensure_placement).
  m_->declare_flows();
  return warnings;
}

void Runtime::post_input(const InputEvent &ev) {
  // Submit the input residents on first use so the delivered event is consumed, not dropped, then
  // deliver it. The pump in drain() steps the resident; feed input BEFORE drain() for same-frame
  // delivery (see the header contract). Host thread, outside a pump (S1.10).
  assert_outside_pump(m_->app, m_->group_.get());
  // ARIADNE_SHELL_SH20.md F2, F3 the user's input in the order it was posted: a serial for each
  // key-down and press, the host's UI's or not.
  const bool counted =
      ev.kind == InputEvent::Kind::KeyDown || ev.kind == InputEvent::Kind::MouseButtonDown;
  const std::uint64_t serial = counted ? ++m_->input_serial_ : 0;
  // ARIADNE_SHELL.md 4.4 (SH6) Escape held, and a press on the main view, whoever takes them.
  m_->note_main_view_input(ev, serial);
  // ARIADNE_SHELL.md 4.6 a mounted application that holds delegate.keys or delegate.pointer may
  // take it: the next drain routes it (route_mount_input), after the document's bindings.
  if (m_->mount_input_wanted_.load()) {
    std::lock_guard<std::mutex> lock(m_->mount_input_mutex_);
    if (m_->mount_input_.size() < 1024) // a host that feeds input and never drains
      m_->mount_input_.push_back({ev, serial});
  }
  if (ev.ui)
    return; // the host's UI took it: never the document's own
  if (ev.kind == InputEvent::Kind::KeyDown)
    m_->window_focused_ = true; // a host that reports only the loss (post_focus_gained)
  m_->note_key_held(ev); // ARIADNE_CANVAS.md 13.6 ariadne.input.keys
  m_->ensure_input_residents();
  if (ev.kind == InputEvent::Kind::KeyDown && m_->have_key_bindings_.load()) {
    const bool capture = m_->key_capture_pending();
    {
      std::lock_guard<std::mutex> lock(m_->pressed_mutex_);
      m_->pressed_keys_.push_back(ev.key);
    }
    if (capture)
      return; // a new key for the Keys window, not a key press for the document
  }
  m_->deliver_input(ev);
}

void Runtime::post_focus_lost() {
  // ARIADNE_CANVAS.md 13.6: a key let go in another window sends no release here.
  // ARIADNE_SHELL_SH20.md F6: so each is let go as if released: the document's on_key: and the
  // application its press went to see it (routing passes it on through keys_down_), then the keys
  // the document never saw (the host's UI took their presses), to their applications alone.
  std::vector<std::string> held;
  {
    std::lock_guard<std::mutex> lock(m_->keys_held_mutex_);
    held = m_->keys_held_;
  }
  std::set<std::string> seen;
  for (const std::string &k : held) {
    InputEvent up;
    up.kind = InputEvent::Kind::KeyUp;
    up.key = k;
    seen.insert(canonical_key(k));
    post_input(up);
  }
  std::vector<std::string> theirs;
  for (const auto &[key, target] : m_->keys_down_)
    if (!seen.count(key))
      theirs.push_back(key);
  for (const std::string &k : theirs) {
    InputEvent up;
    up.kind = InputEvent::Kind::KeyUp;
    up.key = k;
    up.ui = true;
    post_input(up);
  }
  {
    std::lock_guard<std::mutex> lock(m_->keys_held_mutex_);
    if (!m_->keys_held_.empty()) {
      m_->keys_held_.clear();
      m_->keys_held_changed_ = true;
    }
    m_->pads_held_ = {}; // CV10 5.4: a gamepad drives nothing behind another window
  }
  m_->escape_down_ = false; // a hold of Escape ends
  m_->escape_since_ = -1.0;
  // A button held stays held (pointer_app_): its release, where the host still hears of it, is the
  // application's the button went down over. A browser page hears nothing of a button let go over
  // another tab, and the next click ends that drag.
  m_->window_focused_ = false; // last: nothing posted above says it has the focus
}

void Runtime::post_focus_gained() { m_->window_focused_ = true; }

bool Runtime::key_capture_pending() const { return m_->key_capture_pending(); }

void Runtime::post_pad_press(const std::string &input) {
  if (input.empty())
    return;
  if (m_->window_focused_)
    ++m_->input_serial_; // SH20 F2 (c) the user's input, as a key-down and a press are
  if (!m_->have_key_bindings_.load())
    return;
  std::lock_guard<std::mutex> lock(m_->pressed_mutex_);
  m_->pressed_pads_.push_back(input);
}

void Runtime::post_pad(int slot, const std::map<std::string, double> &inputs) {
  if (slot < 0 || slot >= kPadSlots)
    return;
  std::string text = json_readings(inputs);
  std::lock_guard<std::mutex> lock(m_->keys_held_mutex_);
  m_->pads_held_[static_cast<std::size_t>(slot)] = std::move(text);
}

void Runtime::forget_layout() { m_->forget_layout_pending = true; }

void Runtime::set_key_bindings(std::vector<KeyBinding> bindings) {
  m_->key_bindings_ = std::move(bindings);
  m_->have_key_bindings_.store(!m_->key_bindings_.empty());
  m_->placement_decided_ = false; // their programs are scanned too (s-m2)
}

void Runtime::Impl::run_key_bindings() {
  std::vector<std::string> keys, pads;
  {
    std::lock_guard<std::mutex> lock(pressed_mutex_);
    keys.swap(pressed_keys_);
    pads.swap(pressed_pads_);
  }
  const std::string capture_path = resolve_bind(prefix, kKeyCapture);
  if (!key_capture_pending() &&
      !read_or<std::string>(kept_key(key_capture_, app, capture_path), "").empty())
    write<std::string>(app, capture_path, ""); // the Keys window closed while it waited
  const std::string pad_capture = kPadCapture;
  const auto waiting_pad = [&](std::string *id) {
    const std::string capture = read_or<std::string>(app, capture_path, "");
    if (!key_capture_pending() || capture.compare(0, pad_capture.size(), pad_capture) != 0)
      return false;
    *id = capture.substr(pad_capture.size());
    return true;
  };
  for (const std::string &key : keys) {
    if (key_capture_pending()) {
      const std::string capture = read_or<std::string>(app, capture_path, "");
      const std::string stored = stored_key_name(key);
      if (stored.empty())
        continue; // a key with no name can't be bound: still waiting
      std::string pad_id;
      if (waiting_pad(&pad_id)) {
        if (canonical_key(key) == "escape") // a gamepad Change takes no key, but Escape
          write<std::string>(app, capture_path, "");
        continue;
      }
      if (canonical_key(key) != "escape")
        for (const KeyBinding &b : key_bindings_)
          if (b.id == capture)
            write<std::string>(app, resolve_bind(prefix, key_binding_path(b)), stored);
      write<std::string>(app, capture_path, "");
      continue;
    }
    for (const KeyBinding &b : key_bindings_)
      if (!b.on.empty() &&
          key_matches(read_or<std::string>(app, resolve_bind(prefix, key_binding_path(b)), ""),
                      key)) {
        queued_events.push_back({b.on, prefix});
        queued_events.back().functions = doc_functions;
      }
  }
  // A gamepad input for the binding whose gamepad Change waits; one pressed otherwise is the
  // host's.
  for (const std::string &input : pads) {
    std::string pad_id;
    if (!waiting_pad(&pad_id))
      continue;
    for (const KeyBinding &b : key_bindings_)
      if (b.id == pad_id && !b.pad_path.empty())
        write<std::string>(app, resolve_bind(prefix, b.pad_path), input);
    write<std::string>(app, capture_path, "");
  }
  // What the Keys window shows for each binding, written only when it changes.
  const std::string waiting =
      key_capture_pending() ? read_or<std::string>(app, capture_path, "") : std::string();
  const auto show = [&](const std::string &path, const std::string &shown) {
    if (read_or<std::string>(app, path, std::string(1, '\x01')) != shown) // \x01: not there yet
      write<std::string>(app, path, shown);
  };
  for (const KeyBinding &b : key_bindings_) {
    show(resolve_bind(prefix, key_shown_path(b)),
         !waiting.empty() && b.id == waiting
             ? std::string(kKeyPrompt)
             : read_or<std::string>(app, resolve_bind(prefix, key_binding_path(b)), ""));
    if (!b.pad_path.empty())
      show(resolve_bind(prefix, pad_shown_path(b)),
           !waiting.empty() && waiting == pad_capture + b.id
               ? std::string(kPadPrompt)
               : read_or<std::string>(app, resolve_bind(prefix, b.pad_path), ""));
  }
}

void Runtime::render() { m_->render(); }

void Runtime::set_frame_clock(std::optional<double> seconds) { m_->pinned_clock = seconds; }
void Runtime::set_clock(bool on) { m_->clock_default = on; }
void Runtime::set_notifications(bool on) { m_->notify_default = on; }
void Runtime::set_wall_clock(std::function<std::chrono::system_clock::time_point()> now) {
  m_->wall_clock = std::move(now);
}
double Runtime::frame_clock() const { return m_->frame_t; }
std::uint64_t Runtime::reactive_skip_count() const { return m_->reactive_skips; }

std::uint64_t Runtime::reactive_eval_count() const {
  return m_->reactive ? m_->reactive->evaluations() : 0;
}

int Runtime::eval_count(const std::string &expr) {
  return m_->eval_count(expr); // outside a walk: the document's own scope
}

bool Runtime::eval_predicate(const std::string &expr, const std::string &mount) {
  if (mount.empty())
    return m_->predicate(expr, false); // outside a walk: the document's own scope
  for (const auto &[sub, slot] : m_->mount_slots_) {
    if (slot.as != mount || !slot.wrapper)
      continue;
    const Impl::PushedScope in = m_->push_scope(sub, slot.wrapper->functions.get());
    const bool v = m_->predicate(expr, false);
    m_->pop_scope(in);
    return v;
  }
  return false;
}

void Runtime::set_widget_ids(bool on) { m_->widget_ids = on; }

void Runtime::set_reactive_frame_budget(double seconds) {
  m_->reactive_budget = seconds > 0.0 ? seconds : 0.0;
}

void Runtime::run_program(std::string script, std::function<void(const std::string &)> done,
                          std::optional<std::uint64_t> max_steps) {
  Impl::QueuedAction a;
  a.event = std::move(script);
  a.prefix = m_->prefix;
  a.done = std::move(done);
  a.functions = m_->doc_functions;
  a.max_steps = max_steps;
  m_->queued_events.push_back(std::move(a));
}

bool Runtime::run_program_in_mount(const std::string &as, std::string script,
                                   std::function<void(const std::string &)> done,
                                   std::optional<std::uint64_t> max_steps) {
  for (const auto &[sub, slot] : m_->mount_slots_) {
    if (slot.as != as || !slot.wrapper)
      continue;
    Impl::QueuedAction a;
    a.event = std::move(script);
    a.prefix = sub;
    a.done = std::move(done);
    a.input = false; // a host's program, not the user's input (ARIADNE_SHELL.md 4.12)
    a.max_steps = max_steps;
    if (slot.wrapper->functions)
      a.functions = slot.wrapper->functions->prelude;
    m_->queued_events.push_back(std::move(a));
    return true;
  }
  return false;
}

int Runtime::start_process(LaneProcess p) {
  namespace se = cvc::state_exec;
  // Host thread, from a step too: an exported script call and an on: hook start their activations
  // from the calling step, which in a document that uses an engine runs on the host thread (its
  // group 0 or host-affinity group, pumped by the frame's caller). So no assert_outside_pump.
  // Natives of its own are host code run inline (a scripting engine's activation): the document
  // stays on the host thread. Decided now when nothing of it runs (ensure_placement), else it is
  // refused until then, since an `any` group's worker would run them.
  if (p.extend) {
    require_host_thread("a host extension's process (" + p.name + ")");
    m_->ensure_placement(/*submitting=*/true);
    if (m_->group_ && m_->group_->opts().affinity == se::group_affinity::any)
      throw std::runtime_error("Runtime::start_process: '" + p.name +
                               "' binds natives of its own, which need the host thread, and the "
                               "document at '" +
                               m_->prefix +
                               "' runs in a group the pool's workers pump: it moves to the host "
                               "thread once nothing of it runs, or at its next load");
  }
  cvc::state &root = cvc::state::instance(m_->app);
  const bool action = p.lane != ProgramLane::resident; // an init process waits as an action does
  // A process's own cap only lowers its lane's; 0 is no cap.
  const auto lower = [](auto lane, auto own) {
    return lane == 0 ? own : own == 0 ? lane : std::min(lane, own);
  };
  // ARIADNE_SHELL_SH17.md 4.3 (SH17c) under an out-of-process application it runs in that
  // application's process, with its lane's caps; its done is told how it ended. It has no pid of
  // the shell's: -1.
  bool held = false;
  Impl::ProgramLink *const l = m_->link_for(p.scope.empty() ? m_->prefix : p.scope, nullptr, &held);
  if (held) { // its process is not running now: never here
    if (p.done)
      p.done("did not complete: its application's process is not running");
    return -1;
  }
  if (l) {
    if (p.extend || !p.allow.empty())
      throw std::runtime_error("Runtime::start_process: '" + p.name +
                               "' runs in its "
                               "application's own process (ARIADNE_SHELL_SH17.md 4.3), which "
                               "natives of its own and an allow: list do not reach");
    std::vector<std::pair<std::string, se::value_t>> fields{{"name", se::value_t(p.name)}};
    const auto cap = [&fields](const char *key, auto v) {
      fields.emplace_back(key, se::value_t(v));
    };
    if (p.lane == ProgramLane::init) {
      cap("max_steps", static_cast<std::int64_t>(lower(uint64_t{10'000'000}, p.max_steps)));
      cap("max_time", lower(5.0, p.max_time));
      cap("max_memory", static_cast<std::int64_t>(p.max_memory));
    } else if (action) {
      const ActionCaps caps = m_->action_caps(p.scope.empty() ? m_->prefix : p.scope);
      cap("max_steps", static_cast<std::int64_t>(lower(caps.steps, p.max_steps)));
      cap("max_time", lower(caps.time, p.max_time));
      cap("max_memory", static_cast<std::int64_t>(lower(caps.memory, p.max_memory)));
    } else {
      cap("max_steps", static_cast<std::int64_t>(p.max_steps));
      cap("max_time", p.max_time);
      cap("max_memory", static_cast<std::int64_t>(p.max_memory));
      cap("max_step_time", resident_max_step_time(root));
    }
    if (action)
      cap("lock_timeout", action_lock_timeout(root));
    m_->start_remote(*l, "process", p.scope, std::string(), p.program, std::move(fields),
                     std::move(p.done));
    return -1;
  }
  std::shared_ptr<Impl::ActionContext> ac = m_->make_action_context(
      p.scope.empty() ? m_->prefix : p.scope,
      action ? std::optional<double>(action_lock_timeout(root)) : std::nullopt, nullptr,
      p.no_programs);
  ac->ictx.spawn_context = [this, notify = ac->notify, held = ac->held, no = ac->no_programs,
                            grant = ac->proc_grant](const se::intrinsics_context &parent) {
    return m_->spawn_child(parent, notify, held, no, grant);
  };
  ac->ictx.on_child = [raw = ac.get()](int pid) { raw->children.push_back(pid); };
  ac->done = std::move(p.done); // without one, the sweep warns of a failure as it does an action's
  ac->script = p.name;
  se::async_scheduler &sched = m_->current_sched(); // as placed: its group's, else group 0's
  se::environment_ptr env = ac->env;
  if (!p.allow.empty()) {
    // Default-deny: a scope of its own with only the allowed names (no parent to reach the rest
    // through), as the read lane's evaluator is made.
    env = std::make_shared<se::environment>();
    for (const std::string &name : p.allow)
      if (const se::value_t *v = ac->env->lookup(name))
        env->set(name, *v);
  }
  if (p.extend) {
    env = se::environment::extend(env);
    p.extend(env, ac->ictx);
  }
  se::execute_options opts;
  opts.name = p.name;
  opts.env = env;
  opts.owner = m_->owner_; // reaped with the document, by ~Impl's kill_owner
  m_->own_scope(opts, *ac);
  opts.priority = p.priority;
  if (p.lane == ProgramLane::init) {
    // run_init's caps (a load-time seed or compute is generous, §7.4).
    opts.max_steps = lower(uint64_t{10'000'000}, p.max_steps);
    opts.max_time = lower(5.0, p.max_time);
    opts.max_memory = p.max_memory;
  } else if (action) {
    const ActionCaps caps = m_->action_caps(p.scope.empty() ? m_->prefix : p.scope);
    opts.max_steps = lower(caps.steps, p.max_steps);
    opts.max_time = lower(caps.time, p.max_time);
    opts.max_memory = lower(caps.memory, p.max_memory);
  } else {
    opts.max_steps = p.max_steps;
    opts.max_time = p.max_time;
    opts.max_memory = p.max_memory;
    opts.max_step_time = resident_max_step_time(root);
  }
  // §6.6 in the document's own scope, its functions first, as an action has them.
  const bool own_scope = p.scope.empty() || p.scope == m_->prefix;
  const int pid = sched.execute(own_scope ? m_->doc_functions + p.program : p.program, opts);
  if (m_->cov_) [[unlikely]]
    m_->cov_->program_started(ac->cov_text = p.program);
  if (m_->sweeping_actions_) // from a done the sweep is calling: not into the map it walks
    m_->started_in_sweep_.emplace_back(pid, std::move(ac));
  else
    m_->live_actions_[pid] = std::move(ac); // swept, and its done told, as an action's is
  return pid;
}

void Runtime::pump() {
  // drain_end's pump and sweep, whatever exec_pump_frame did this frame: group 0 a bounded slice
  // (as scheduler_to_pump says) and the document's group through the app's pool, then the sweep
  // where its processes run. Host thread, outside a pump, which this would re-enter.
  assert_outside_pump(m_->app, m_->group_.get());
  m_->pump_frame();
  m_->sweep_document();
}

std::uint64_t exec_frame(cvc::app &app) {
  const std::shared_ptr<exec_pump_clock> clock = pump_clock_of(app);
  std::lock_guard<std::mutex> lock(clock->mutex);
  return clock->frames;
}

void Runtime::drain() {
  drain_begin();
  drain_end();
}

void Runtime::drain_begin() {
  Impl &m = *m_;
  m.drain_begun_ = true;
  // A frame pump of the app between here and drain_end() pumps this document's processes.
  m.begin_generation_ = m.app.exec_pump_generation();
  // Where its programs run is decided once a document is set, before any of this frame's start;
  // a group a move left goes once its kernels have ended.
  m.ensure_placement(/*submitting=*/false);
  if (!m.retired_groups_.empty())
    m.destroy_idle_retired_groups();
  ++m.drains_; // the residents' restart clock
  // A sign-in in progress (oidc_host.h) takes its step first: a reply, a browser's redirect, a
  // device poll that is due. It writes its status to the state tree on this thread.
  pump_oidc(m_->app);
  // ARIADNE_SHELL_SH17.md 4.5 (SH17b) what the sandbox processes wrote since, through their gates.
  m.apply_sandboxes();
  // Run the queued action events on the host thread, then clear. Never called
  // from inside render() (the deferred intent-buffer discipline, §7.2/§4.7). The keys pressed since
  // the last drain queue theirs first.
  m.run_key_bindings();
  // ARIADNE_SHELL.md 4.6 then the applications': (app-focus) and (app-signal) since, and the input
  // a mounted application holds the token for, each queued as an action in its mount.
  const std::string focus_was = m.focused_app_;
  const Impl::FocusOn focus_on_was = m.focus_on_;
  m.take_app_requests();
  m.route_mount_input();
  m.pump_open_requests(); // ARIADNE_SHELL.md 4.12 (SH14) what request.open's verbs asked since
  m.pump_saves(); // §5.29 the saves asked for since, and the steps of those under way
  if (m.images) // §5.11: a build without threads loads its pictures here, a step per drain
    m.images->pump();
  std::vector<Impl::QueuedAction> events;
  events.swap(m.queued_events);
  for (const Impl::QueuedAction &a : events) {
    // ARIADNE_SHELL.md 4.12 (SH14) the user's own input to an application (a click, a key, a link
    // in its window): a request.open from it counts for a second after.
    if (!a.done && a.input)
      m.note_input(a.prefix);
    // A program action (`on:` starting with '(', like a computed `bind:`/`tooltip:`) runs through
    // state_exec — the north-star lane: a flag toggle or reset is pure .ari, no C++ handler.
    if (a.done || is_expr(a.event)) { // a program on: (whitespace-tolerant, like a computed bind:)
      // SUBMIT it to the document's scheduler (owner-tagged, chrooted to the action's mount
      // prefix) and return — no run-to-completion inside the drain. The frame's pump advances it;
      // a quick action still finishes this frame, while an (await …)/(msg-recv …)/(sleep …) parks
      // and resumes on a later frame instead of blocking the UI thread (§4.7).
      m.submit_action(a);
      continue;
    }
    // ARIADNE_SHELL.md 4.9 (SH19) a mounted application's `on: quit` quits that application (the
    // innermost around it), never the document that loads it.
    if (a.event == "quit" && a.prefix != m.prefix) {
      if (const int k = m.innermost_app(a.prefix); k >= 0) {
        m.quit_app(m.frame_apps[k].scope);
        m.mirror_apps();
        continue;
      }
    }
    if (!m.bare_event_allowed(a)) // a mount's text names no host handler it was not granted
      continue;
    if (m.builtin_event(a)) // §5.24 the bell's own
      continue;
    auto it = m.handlers.find(a.event); // a bare event name -> the host C++ handler seam
    if (it != m.handlers.end() && it->second)
      it->second();
  }
  // §7.1 resident on:tick: submit the resident once (idempotent), then post it this frame's tick,
  // after the frame's clock and the keys held (ARIADNE_CANVAS.md 13.6).
  m.ensure_tick_resident();
  // ARIADNE_SHELL_SH20.md F8 the focus as this drain's verbs and commands moved it (a quit, an
  // app-focus), before the keys held are written for it; else the frame's end writes it.
  if (m.focused_app_ != focus_was || m.focus_on_ != focus_on_was)
    m.write_focus_leaves();
  m.write_frame_clock();
  m.post_tick();
  // §4.6 input residents (on_key/on_pointer): ensure they exist (idempotent; post_input also does,
  // but a host that set a program yet fed no input this frame still gets its resident submitted).
  m.ensure_input_residents();
  // The tap's events since the last drain, before the frame's pump: what they start runs in it.
  m.deliver_tapped();
  // has? in an `any` group reads what this thread sees now (S1-Q7).
  m.snapshot_has();
}

void Runtime::drain_end() {
  Impl &m = *m_;
  if (!m.drain_begun_)
    drain_begin(); // drain_end() alone is drain()
  m.drain_begun_ = false;
  // Advance submitted actions + the residents — and anything still-parked from earlier frames — a
  // bounded slice, unless the host's app.exec_pump_frame() did since drain_begin() (one pump a
  // frame for all its Runtimes, td 4.12). Group 0 is pumped every drain once this Runtime has used
  // it, and otherwise whenever any process is live on it: other components run processes there
  // too (a scene's transfer-function overlay tasks, cvc/tf/overlay_tasks.h), and only a pump
  // advances them, whatever host this is. An app nothing has used is not pumped (nor built).
  if (m.app.exec_pump_generation() == m.begin_generation_)
    m.pump_frame();
  // Then sweep the finished ones, where the document's processes run.
  m.sweep_document();
  // ARIADNE_SHELL_SH17.md 4.5 (SH17b) what this frame wrote under each out-of-process mount, to
  // its process, now: its reaction can come back before the next frame's drain.
  m.pump_sandboxes();
}

cvc::state_exec::exec_group *Runtime::isolated_group() const {
  m_->ensure_placement(/*submitting=*/false);
  return m_->group_.get();
}

std::string Runtime::isolation_reason() const {
  m_->ensure_placement(/*submitting=*/false);
  return m_->isolation_reason_;
}

void Runtime::declare_thread_affine_prefix(const std::string &prefix) {
  m_->thread_affine_.push_back(prefix);
  m_->placement_decided_ = false;
}

void Runtime::require_host_thread(const std::string &why) {
  if (!m_->host_thread_why_.empty())
    return;
  m_->host_thread_why_ = why.empty() ? std::string("a host extension") : why;
  // As a late registration (m3): decided again once nothing of the document runs, so a document
  // whose programs run is not moved under them.
  m_->registered_since_placement_ = true;
}

cvc::state_exec::exec_group *Runtime::current_group() const { return m_->group_.get(); }

std::vector<cvc::state_exec::exec_group *> Runtime::action_groups() const {
  std::vector<cvc::state_exec::exec_group *> out;
  for (const auto &ag : m_->action_groups_)
    out.push_back(ag->group.get());
  return out;
}

std::vector<cvc::state_exec::exec_group *> Runtime::spawn_groups() const {
  std::vector<cvc::state_exec::exec_group *> out;
  for (const auto &sg : m_->spawn_groups_)
    out.push_back(sg->group);
  return out;
}

std::size_t Runtime::retired_calls_in_flight() const {
  std::size_t n = 0;
  for (const Impl::RetiredGroup &r : m_->retired_groups_) {
    if (r.group)
      n += r.group->host().in_flight();
    for (const auto &ag : r.action_groups) // S3d: its action groups'
      n += ag->group->host().in_flight();
    for (const auto &sg : r.spawn_groups) // S3b: its spawn groups'
      n += sg->group->host().in_flight();
  }
  return n;
}

void Runtime::wait_retired_calls() {
  for (Impl::RetiredGroup &r : m_->retired_groups_) {
    if (r.group)
      r.group->host().wait_idle();
    for (const auto &ag : r.action_groups) // S3d: its action groups'
      ag->group->host().wait_idle();
    for (const auto &sg : r.spawn_groups) // S3b: its spawn groups'
      sg->group->host().wait_idle();
  }
}

void Runtime::set_document_programs(std::vector<std::string> programs) {
  m_->document_programs_ = std::move(programs);
  m_->placement_decided_ = false; // read when the document is placed again
}

std::vector<std::string> Runtime::take_reactive_warnings() {
  std::vector<std::string> out;
  out.swap(m_->reactive_warnings); // reactive_warned stays -> still deduped across drains
  return out;
}

void Runtime::set_print_capture(bool on) {
  m_->print_queue->on.store(on, std::memory_order_relaxed);
}

std::vector<std::string> Runtime::take_print_lines(std::size_t *dropped) {
  Impl::PrintQueue &q = *m_->print_queue;
  const std::lock_guard<std::mutex> lock(q.m);
  std::vector<std::string> out(std::make_move_iterator(q.lines.begin()),
                               std::make_move_iterator(q.lines.end()));
  q.lines.clear();
  if (dropped)
    *dropped = q.dropped;
  q.dropped = 0;
  return out;
}

// The same per-document scope submit_action/ensure_resident install on each lane as
// ictx.document — exposed so a scene-bound host can publish a routing handle for its verbs.
cvc::state_exec::document_scope &Runtime::document_scope() { return m_->doc_scope_; }

// ---- on-demand mounts (docs/roadmap/ARIADNE_SHELL.md 4.2) ----

void Runtime::set_mount_loader(MountLoader loader) { m_->mount_loader_ = std::move(loader); }

void Runtime::set_link_prober(LinkProber prober) { m_->link_prober_ = std::move(prober); }

std::vector<Runtime::KeptApp> Runtime::kept_apps() const {
  std::vector<std::pair<std::uint64_t, KeptApp>> open;
  for (const auto &[sub, slot] : m_->mount_slots_)
    if (slot.wrapper && !slot.keep_principal.empty())
      open.emplace_back(slot.opened, m_->kept_app(sub, slot, true));
  std::stable_sort(open.begin(), open.end(),
                   [](const auto &a, const auto &b) { return a.first < b.first; });
  std::vector<KeptApp> out;
  for (auto &[at, k] : open)
    out.push_back(std::move(k));
  return out;
}

void Runtime::note_user_value(const std::string &key, const std::string &value) {
  m_->user_values[key] = value;
}

void Runtime::set_app_opening(std::function<void(const KeptApp &)> fn) {
  m_->app_opening_ = std::move(fn);
}

void Runtime::set_mount_hook(std::function<void(const MountEvent &)> fn) {
  m_->mount_hook_ = std::move(fn);
}

void Runtime::set_sandbox_options(const SandboxOptions &options) { m_->sandbox_options_ = options; }

std::shared_ptr<SandboxProcess> Runtime::sandbox_process(const std::string &scope) const {
  const auto s = m_->mount_slots_.find(scope);
  return s == m_->mount_slots_.end() ? nullptr : s->second.process;
}

SandboxReplica *Runtime::sandbox_replica(const std::string &scope) const {
  const auto s = m_->mount_slots_.find(scope);
  return s == m_->mount_slots_.end() ? nullptr : s->second.replica.get();
}

std::shared_ptr<SandboxDecodeRoute> Runtime::sandbox_decodes(const std::string &scope) const {
  const auto s = m_->mount_slots_.find(scope);
  return s == m_->mount_slots_.end() ? nullptr : s->second.decodes;
}

std::shared_ptr<SandboxPlayerRoute> Runtime::sandbox_players(const std::string &scope) const {
  const auto s = m_->mount_slots_.find(scope);
  return s == m_->mount_slots_.end() ? nullptr : s->second.players;
}

std::shared_ptr<SandboxDecodeOnly> Runtime::sandbox_decode_only() const { return m_->decode_only_; }

std::vector<Runtime::MountState> Runtime::mounts() const {
  std::vector<MountState> out;
  for (const auto &[sub, slot] : m_->mount_slots_) {
    MountState m;
    m.as = slot.as;
    m.scope = sub;
    m.uri = slot.uri;
    m.canonical = slot.canonical;
    m.principal = slot.principal;
    m.refused = slot.refused;
    m.mounted = slot.wrapper != nullptr;
    m.fetching = slot.pending && !slot.wrapper;
    m.budget = slot.budget;
    if (slot.wrapper) {
      const MountGrants &g =
          slot.wrapper->grants ? *slot.wrapper->grants : m_->default_mount_grants_;
      m.grants.assign(g.held.begin(), g.held.end());
      m.net_origins = slot.net_origins;
      m.tests = slot.tests;
      m.test_inputs = slot.test_inputs;
    }
    m.warnings = slot.warnings;
    if (slot.account) {
      m.steps = slot.account->last_steps.load(std::memory_order_relaxed);
      m.time = slot.account->last_seconds.load(std::memory_order_relaxed);
      m.memory = slot.account->memory.load(std::memory_order_relaxed);
      m.held = slot.account->last_held.load(std::memory_order_relaxed) ||
               slot.account->held.load(std::memory_order_relaxed);
      m.holds = slot.account->holds.load(std::memory_order_relaxed);
    }
    out.push_back(std::move(m));
  }
  return out;
}

std::vector<std::string> Runtime::mount_sources() const {
  std::vector<std::string> out;
  for (const auto &[sub, slot] : m_->mount_slots_)
    if (slot.wrapper)
      for (const std::string &f : slot.sources)
        if (std::find(out.begin(), out.end(), f) == out.end())
          out.push_back(f);
  return out;
}

bool Runtime::reload_mounts_if_changed() {
  bool any = false;
  for (auto &[sub, slot] : m_->mount_slots_)
    if (slot.wrapper && !slot.sources.empty() && sources_changed(slot.sources, slot.stamps)) {
      slot.stale = true; // parsed again by the next frame's reconcile
      any = true;
    }
  return any;
}

void Runtime::Impl::bind_mount_data(const std::string &sub, const MountScene &ms) {
  const std::shared_ptr<DataStore> store = DataStore::of(app);
  // ARIADNE_SHELL.md 4.12 a sandboxed mount's requests are a stranger's (DataSpec::sandbox).
  const ScopePrincipal who = scope_principal(app, sub);
  for (DataSpec d : ms.data) {
    if (!who.local())
      d.sandbox = who.principal;
    try {
      store->bind(sub, d);
    } catch (const std::exception &e) {
      warn_once("ari: mount '" + sub + "': data." + d.name + ": " + e.what());
    }
  }
}

void Runtime::Impl::note_mount_base(const std::string &sub, const std::string &dir) {
  const auto at = mount_bases_.find(sub);
  if (at == mount_bases_.end() ? dir.empty() : at->second == dir)
    return; // as the store has it (each frame draws every mount)
  if (dir.empty())
    mount_bases_.erase(at);
  else
    mount_bases_[sub] = dir;
  DataStore::of(app)->set_base(sub, dir);
}

bool Runtime::scene_mounts(std::vector<SceneMount> &out) const {
  if (m_->has_pending)
    return false; // the plan is the old tree's until the next frame swaps the new one in
  out.clear();
  for (const Impl::ScenePlan &p : m_->scene_plan_) {
    if (p.repeat && p.scene) {
      // A repeated load:'s instances, as many as this frame has, each at its instance's scope.
      Impl::RepeatInstances live;
      {
        const Impl::ScopedTo in(*m_, p.parent_scope, nullptr);
        live = m_->eval_repeat(*p.repeat);
      }
      for (int i = 0; i < live.count; ++i) {
        const InstanceTokens tok = live.tokens(i);
        SceneMount s;
        s.scope = resolve_bind(p.parent_scope, instance_scope(p.repeat->scope, tok));
        if (!m_->app_running(s.scope))
          continue;
        s.name = p.name + " " + (live.keyed ? tok.key : std::to_string(i + 1));
        s.scene = p.scene;
        s.hold = p.scene->background == "hold";
        out.push_back(std::move(s));
      }
      continue;
    }
    if (!p.scene || !m_->app_running(p.scope))
      continue; // §5.25 an application the user quit: its scene comes down until Restart
    SceneMount s;
    s.scope = p.scope;
    s.name = p.name;
    s.scene = p.scene;
    // ARIADNE_SHELL.md 4.4: a load:'s in_background:; a mounts: entry's background, else its
    // slot's in_background: (a value, or a key holding hold or a true value).
    std::string bg = p.scene->background;
    if (!p.entry.empty()) {
      bg = read_string(m_->app, p.entry + cvc::state::SEPARATOR + "background");
      if (bg != "run" && bg != "hold") {
        bg.clear();
        if (p.spec && !p.spec->background.empty()) {
          bg = p.spec->background;
        } else if (p.spec && !p.spec->background_bind.empty()) {
          const std::string v =
              read_string(m_->app, m_->resolve_at(p.parent_scope, p.spec->background_bind));
          bg = v == "hold" || v == "1" || v == "true" ? "hold" : "run";
        }
      }
    }
    s.hold = bg == "hold";
    out.push_back(std::move(s));
  }
  return true;
}

// A backend with no list draws the rows as stacked radio buttons (the first shown picked while
// none is) and its buttons under them.
ListEdit Backend::list(const char *label, const char *id, int current,
                       const std::vector<std::string> &items, const ListOptions &o) {
  (void)id;
  ListEdit e;
  if (!items.empty()) {
    const IndexEdit r = radio(label, current < 0 ? 0 : current, items, false);
    if (r.changed && r.index >= 0) {
      e.selected = true;
      e.index = r.index;
    }
  } else if (label && *label) {
    text_line(label);
  }
  if (o.add && button("Add"))
    e.add = true;
  if (o.remove && current >= 0 && button("Remove"))
    e.remove = true;
  return e;
}

} // namespace ariadne
} // namespace cvc

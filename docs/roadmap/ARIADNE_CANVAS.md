# Ariadne canvas: 2D drawing for documents, in a window and as the main window

*Design, 2026-12-19, at master 7f36b8ddf. Nothing here is built. Joe settled each question in
section 10 as its recommended answer, (a), on 2026-12-19, and the design is written to those
answers. Section 13 (2026-12-20) amends it on Joe's word: the chart widgets move onto the canvas
(reopening Q8), rich text, and speed for games and sprites. Joe settled its questions, Q13 to Q20,
as (a) on 2026-12-20. Appendix A drafts the specification's text and appendix B the
schema's: each phase moves its part into [ARIADNE_SPEC.md](../ARIADNE_SPEC.md) and
[`ari.v1.schema.json`](../../src/cvc/ariadne/schema/ari.v1.schema.json) as it builds it, not
before (section 8 says why). Citations: spec §N is ARIADNE_SPEC.md, guide §N is
[ARIADNE.md](../ARIADNE.md), shell 4.N is [ARIADNE_SHELL.md](ARIADNE_SHELL.md), SH17 4.N is
[ARIADNE_SHELL_SH17.md](ARIADNE_SHELL_SH17.md) and SH18b N is
[ARIADNE_SHELL_SH18b.md](ARIADNE_SHELL_SH18b.md). Paths are at 7f36b8ddf; implementers re-check
each before editing.*

## 1. Why

Joe asked three things about the shell's main screen and 2D drawing (2026-12-19):

1. Can the main window show colours, gradients, pictures or video instead of a 3D scene? It can:
   SH18's `main_window:` (shell 4.14, spec §8.4).
2. Is there 2D drawing, on the main window or in a window? There is not. A document gets fixed
   widgets (`plot:`, `chart:`, `heatmap:`, `tf_editor:`) and pictures someone published; it cannot
   draw a line, a shape or a label where it wants, nor ask which shape the pointer is on.
3. Is arirov's transfer-function editor a generic canvas? It is not: it is a one-off on ImGui's
   draw list, though its geometry is well separated from its drawing (section 2).

This design turns that gap into a widget, `canvas:`, that draws a **display list the document
keeps in its state tree**: lines, polylines, paths, rectangles, circles, ellipses, text and
pictures, filled with colours or gradients, under transforms. It redraws when the list changes,
reports the pointer in the canvas's own units with the shape under it, draws on every backend
(vector in ImGui, a picture in a terminal, text where there is neither), and can be what the
shell's main window shows. It fits SH17's out-of-process applications without new machinery.

**What it is for.** Diagrams a program builds and the user edits (a node-link editor, a floor
plan with furniture to drag); annotated pictures (a photo with marked regions); instruments and
dials; small games' boards; a desktop of application icons behind the shell's windows; and, later,
the terminal form of the fixed widgets (section 9).

**The house rules it follows.**

- **The state tree holds the only copy.** A document or program writes the list; the widget reads
  it, keeps only the geometry it derives from it while it draws it, and follows every change
  (data-from-state rule, [DATA_FROM_STATE_TREE.md](DATA_FROM_STATE_TREE.md)).
- **No singletons.** Every cache and gesture lives on the Runtime (one per `cvc::app`) or on the
  backend instance; the geometry layer is pure functions. Each phase's tests run two apps.
- **Every backend.** Each backend draws it in its own form or in a form made of what it has
  (spec §10.5): ImGui natively, FTXUI and tvision as a picture, any backend without pixels or
  colour as text.

## 2. What exists (checked at 7f36b8ddf)

**Fixed-purpose widgets, each its own backend call.** `plot:`, `chart:`, `heatmap:` and
`tf_editor:` (spec §10.3) are `Backend::plot_lines`, `Backend::chart`, `Backend::heatmap` and
`Backend::tf_editor` in [`backend.h`](../../inc/cvc/ariadne/backend.h). The core reads state and
hands each a parsed spec (`ChartSpec`, `HeatmapSpec`, `TfEditorInput`); the backend draws and
returns an event. Their ImGui forms draw straight onto ImGui's window draw list:
`chart_imgui.cpp` (543 lines; retired in CV8a),
`heatmap_imgui.cpp` (253; retired in CV8b) and
`tf_editor_imgui.cpp` (1282; retired in CV8c), each inside an
`ImGui::InvisibleButton` that takes the pointer. Every other backend gets a text form from the base
class (`chart_emit.cpp`, `heatmap_emit.cpp`), or for the transfer-function editor one composed of
sliders and colour pickers.

**The transfer-function editor's split is the model to copy.**
[`inc/cvc/tf/editor.h`](../../inc/cvc/tf/editor.h) and `src/cvc/tf/editor.cpp` hold everything
but drawing, GL-free: the layout (`layout`), mapping both ways (`x_of`, `t_of`, `y_of`, `a_of`),
hit testing with a pick priority (`hit_test`), the drag gesture by identity (`gesture::press`,
`drag`, `release`), every edit, and a CPU raster of the whole canvas (`render_preview`, RGBA8).
The ImGui file only lays out, routes input and draws.
[`tf_editor_emit.cpp`](../../src/cvc/ariadne/tf_editor_emit.cpp) is the core's half: it reads and
writes state, and on a backend that shows pixels (`caps.bitmap || caps.terminal`) publishes the
raster with `Backend::set_image` and draws it with `Backend::draw_image`, re-rendering only when a
signature of what it shows changes. So a terminal already shows a picture the core rasterized.

**Following state without copying.** The read lane keeps write generations
(`written(path)` in [`ariadne.cpp`](../../src/cvc/ariadne/ariadne.cpp), the newest write at or
under a path, or at an ancestor). `emit_heatmap` reads its subtree again only when the generation
moved, keeps the parsed cells in a `HeatmapCache` keyed by its resolved bind and label, reads every
frame while a link was followed (a write to a link's target is signalled under the target's
path), and forgets caches no frame drew for 300 frames (`sweep_heatmap_caches`). More than 4096
writes in one frame (`kMaxPendingWrites`) make every result stale.

**Other ways 2D content reaches a document today.**

- `image:` shows a picture by URI or one published under a name (spec §10.3). A host publishes
  with `AriRuntime::publish_image` (Python `Host.publish_image`). In `ariglx` matplotlib's backend
  [`ariadne_mpl.py`](../../bindings/pycvc/pymod_gl/ariadne_mpl.py) publishes each figure that way:
  a picture, with no shapes to hit.
- `background:` (spec §10.2) draws a picture or a fill behind a window, an overlay, a group or a
  panel.
- The raster verbs (`raster-open`, `raster-fill`, `raster-grid`, `raster-publish`, spec §11.7,
  *Streams and rasters*) paint rectangles and value grids into a pixel buffer a program publishes.
  They are sandbox-safe; their frames cross SH17's pipe as buffers (SH17 4.5, part 4).
- A scene node's `label:` is screen-space text over a 3D node (spec §9.7).
- `custom_widget` (spec §10.4) lets a backend draw a host-registered type in C++: the escape the
  UI roadmap called `custom_drawlist` (CVCGL-UI-DSL-ROADMAP.md §2, §3.8). A document cannot use it
  to draw what it wants.
- `Capabilities::glsl` and the `gl.ui.shaders` token exist for a `shader_canvas` widget that was
  never built.

**The main window.** [`main_window.h`](../../inc/cvc/ariadne/main_window.h) (SH18, shell 4.14):
`show:` is `scene`, `image`, `video`, `color` or `gradient`, read each frame from the leaves of a
bound subtree. Its geometry is pure and reusable: CSS's gradient stops (`gradient_stops`), the
gradient line (`gradient_param`), a colour at a parameter (`gradient_color`), the bands as convex
polygons with a colour at each vertex (`gradient_polygons`), and a picture's quads for each fit
(`image_quads`). `Runtime::Impl::emit_main_window` falls back to the colour for what the backend's
capabilities cannot draw and mirrors what it drew to `ariadne.main_window.shows`.
`ImGuiBackend::draw_main_window` draws on `ImGui::GetBackgroundDrawList()`; FTXUI composes it as
its backdrop (`compose_main_window`, half-blocks or pixels); tvision gets it as its desktop.

**Pointer input.** A widget's pointer handlers (spec §10.2) get `x`, `y` in the item's own px,
`dx`, `dy` and `button`, from `Backend::item_pointer`, `item_clicked`, `item_dragged`,
`item_drag_started` and `item_drag_ended`. FTXUI implements them, converting cells to px by its
nominal cell (8 by 16 px). Over the main view, a host posts `InputEvent`s
(`Runtime::post_input`, [`input.h`](../../inc/cvc/ariadne/input.h)) with window coordinates and
`ui` set when its UI took the event; the document's `on_pointer:` reads those.

**What does not exist.** No widget draws a document's shapes; no shape model, path grammar,
tessellator or shape hit test exists in the core; the main window cannot show anything a document
draws.

## 3. The document's side: a display list in the state tree

### 3.1 The widget

```yaml
windows:
  - window: Floor plan
    children:
      - canvas: Plan
        id: plan
        bind: plan                  # the display list: plan.shapes.<name>.*
        size: [480, 300]            # px; or fill: true, as a viewport fills its window
        view: [0, 0, 16, 10]        # its own units: x, y, width, height (metres, here)
        fit: contain                # contain (default), cover, fill
        background: {color: "#11151c"}  # spec §10.2's background:, behind the shapes
        pick: plan.selected         # a click writes the shape's name here, then runs on:
        pointer: plan.hover         # the shape and point under the pointer, while over it
        on_drag: |
          (if (!= (get-attr event "shape") "")
            (state-set (str-concat "plan.shapes." (get-attr event "shape") ".translate")
                       (str-concat (get-attr event "cx") "," (get-attr event "cy"))))
```

Each piece of furniture is a group drawn about its own origin, placed by its `translate` and hit
as a whole (`hit: whole`), so writing the pointer's point there drags the piece with its centre
under the pointer; the floor, the door and the name have `hit: none` (3.2).

**Keys** (appendix A has each one's full meaning):

| Key | Value | Default |
|---|---|---|
| `canvas:` | its label | |
| `bind:` | the state key of its display list | required; without it the widget warns and draws a text saying so |
| `size:` | `[W, H]` px, or a width (the height follows `view:`'s shape) | `[320, 240]` |
| `fill:` | `true`, or a share (`"N%"`, or 0 to 1) of the room below, as `type: viewport`'s | off |
| `view:` | `[x, y, w, h]` in canvas units, or a key or an expression read each frame whose value is `"x,y,w,h"` | `[0, 0, W, H]`: one unit a px |
| `fit:` | `contain`, `cover`, `fill`: how `view:` maps into the box | `contain` |
| `y_up:` | flag: canvas y grows upward (plots) | false |
| `background:` | spec §10.2's: a picture and/or a fill behind the shapes | none |
| `pick:` | a key: a click writes the shape's name there, its point at `.x`, `.y`, then queues `on:` | none; without it `on:` never runs |
| `pointer:` | a key: the shape and point under the pointer, while it is over the canvas | none |
| `status:` | a key: `loading`, `ready` or `failed` for its pictures, the reason at `.error` | none |
| `terminal:` | `picture` or `text`: what a terminal draws (3.6, section 6) | `picture` |
| the common keys | `id:`, `tooltip:`, `visible_when:`, `repeat:`, `context_menu:`, the pointer handlers (spec §10.2) | |

A document's canvas takes the keyboard nowhere in this design; a document that wants keys reads
them with `on_key:` (spec §8.3). A fixed widget's canvas may (`CanvasSpec::focusable`, CV8b): a
terminal heatmap's arrows move its cell, as they did before it was a canvas.

### 3.2 The display list

The list is the subtree at `bind:`. **Each shape is one named child of `<bind>.shapes`**, and a
shape's fields are its leaves. A shape belongs to a group by naming it in `parent`, so the list is
flat: every shape's leaves sit at `<bind>.shapes.<name>.<leaf>`, at the same depth, whatever its
group (Q1). A document seeds a static list with `state:` (spec §8.3), whose nested maps become the
subtree and whose lists of numbers become comma-separated text:

```yaml
state:
  plan:
    shapes:
      floor: {kind: rect, x: 0, y: 0, w: 16, h: 10, fill: "#1b2230", stroke: "#556", width: 0.05,
              hit: none}
      table: {kind: group, translate: "6,4", hit: whole, tip: Table}
      top:   {kind: rect, parent: table, x: -1, y: -0.5, w: 2, h: 1, r: 0.1,
              fill: "linear-gradient(90deg, #8a6a4a, #6a4a2a)"}
      lamp:  {kind: circle, parent: table, cx: 0.6, cy: -0.2, r: 0.15, fill: "#f0d890"}
      door:  {kind: path, d: "M 7 10 A 1 1 0 0 1 8 9", stroke: "#c84", width: 0.05, hit: none}
      name:  {kind: text, x: 0.2, y: 0.2, text: "Ground floor", size: 14, baseline: top,
              hit: none}
```

A program writes it as any state: `(state-set "plan.shapes.top.fill" "#a07050")` changes one
leaf; `(state-set-tree "plan.shapes" (dict ...))` replaces the whole list, and writes only the
leaves whose text changed (spec §11.5), which matters out of process (section 7).

**The shapes.**

| `kind` | Its geometry leaves |
|---|---|
| `rect` | `x`, `y`, `w`, `h`; `r` rounds its corners |
| `circle` | `cx`, `cy`, `r` |
| `ellipse` | `cx`, `cy`, `rx`, `ry` |
| `line` | `x1`, `y1`, `x2`, `y2` |
| `polyline`, `polygon` | `points`: `"x0,y0,x1,y1,..."`; a polygon closes itself |
| `path` | `d`: SVG path data (`M L H V C S Q T A Z`, absolute and relative, implicit repeats) |
| `text` | `x`, `y` (its anchor), `text`, `size` (px; the UI font's size by default), `anchor` (`start`, `middle`, `end`), `baseline` (`top`, `middle`, `bottom`) |
| `image` | `x`, `y`, `w`, `h` (its box), `src` (a published image's name or a URI, as `image:`'s), `fit` (`contain`, `cover`, `fill`), `auth` (as `image:`'s) |
| `group` | none: its transform, `opacity`, `visible` and `hit` apply to its members |

**What every shape takes.**

| Leaf | Value | Default |
|---|---|---|
| `fill` | a colour, `none`, or `linear-gradient(...)` (below) | `none`; a closed shape with neither `fill` nor `stroke` is filled in the text colour |
| `stroke` | a colour or `none` | `none`; an open shape (a line, a polyline, an open path) with no `stroke` is stroked in the text colour |
| `width` | the stroke's width in canvas units; `0` is a hairline, one px at any scale | `0` |
| `dash` | `"on,off,..."` in canvas units | none |
| `cap`, `join` | `butt`, `round`, `square`; `miter`, `round`, `bevel` | `butt`, `miter` |
| `rule` | `nonzero` or `evenodd`: what a self-crossing or holed path fills | `nonzero` |
| `opacity` | 0 to 1, the whole shape (a group's, its members multiplied) | 1 |
| `parent` | the name of the `group` it belongs to | none: top level |
| `z` | its order among its siblings (3.3) | 0 |
| `visible` | `0` or `false` hides it and its members, and takes them out of hit tests | shown |
| `hit` | `auto` (its fill, else its stroke), `box` (its bounding box) or `none` (the pointer passes through it, and through a group's members); on a group also `whole` (a hit on any member names the group) | `auto` |
| `tip` | its tooltip | none |
| `translate`, `rotate`, `origin`, `scale`, `matrix` | its transform (3.4) | none |

**Colours** are spec §10.2's forms (`"#rrggbb"`, `"#rgb"`, `"r,g,b"` each 0 to 1, `c0` to `c7`),
plus an alpha: `"#rrggbbaa"` and `"r,g,b,a"`. **A gradient** is CSS's
`linear-gradient(<angle>deg, <colour> [<at>%], ...)`, two to 16 colours, over the shape's own
bounding box before its transform: the angle as CSS and the main window take it (0 runs bottom to
top, 90 left to right), placed and blended as SH18's (`gradient_stops`, `gradient_param`,
`gradient_color`). A leaf that does not parse warns once and takes its default; a geometry leaf
that does not parse leaves the shape out, and warns once. A leaf the reader does not know is the
document's own (an application's id or a link beside its icon, say): read by no one, warned about
by no one.

### 3.3 Order

Shapes draw in **tree order**: the top-level shapes (no `parent`) sorted by `z`, lower first, then
by name; each group's members drawn right after the group's place, sorted the same way. A name that
is a whole number sorts as a number, before every other name; other names sort by their bytes. So
`0`, `1`, ... `10` draw in that order, and a program that appends `shapes.<n>` draws on top
(Q2). Hit testing goes the other way: the topmost shape under the pointer wins.

A `parent` that names no group, or a chain of parents that loops or runs deeper than 16, leaves
the shape out, and warns once.

### 3.4 Units and transforms

- **The box** is the widget's size in the document's px (spec §10.5: a terminal converts by its
  nominal cell). **`view:`** is the rectangle of canvas units the box shows, mapped by `fit:`:
  `contain` keeps the aspect and centres it (the background shows around it), `cover` keeps the
  aspect and crops, `fill` stretches. `y_up: true` flips y, so `view: [0, 0, 1, 1]` puts 0,0 at
  the bottom left.
- **A shape's transform** maps its own units into its parent's (a top-level shape's parent is the
  canvas): its `matrix` (`"a,b,c,d,e,f"`, SVG's order) first, then `scale` (`"s"` or `"sx,sy"`) and
  `rotate` (degrees from x toward y: clockwise on screen, counter-clockwise under `y_up`) about
  `origin` (`"x,y"`, 0,0 by default), then `translate` (`"x,y"`). A group's transform applies to
  its members, after theirs.
- **Text is not scaled or rotated** by `view:` or by a transform: its anchor point is moved, and the
  text drawn upright at `size` px, as a scene label is. A plot's labels and a diagram's names stay
  readable at every zoom (Q3).
- **Pictures** are transformed: a rotated group draws its pictures as rotated quads.

### 3.5 What the core hands a backend

The core turns the list into geometry once per change (section 4) and hands the backend a
`CanvasSpec` (new, in `backend.h`):

```cpp
// A canvas's geometry this frame, in the box's px (y down). Each primitive names the shape it
// came from (an index into the canvas's shapes), for a backend's own hover look.
struct CanvasFill {                  // a filled area: triangles with a colour at each vertex
  std::vector<float> xy;             // 2 floats a vertex, 3 vertices a triangle
  std::vector<std::uint32_t> rgba;   // one a vertex
  std::vector<float> outline;        // its outline, for an antialiased edge (may be empty)
  std::uint32_t edge_rgba = 0;
};
struct CanvasStroke {                // a polyline of one width and colour
  std::vector<float> xy;
  bool closed = false;
  float width_px = 1.0f;
  std::uint32_t rgba = 0;
};
struct CanvasText {                  // one line, upright, at its anchor
  float x = 0, y = 0, size_px = 0;
  std::uint32_t rgba = 0;
  CanvasAnchor anchor;               // start/middle/end, top/middle/bottom
  std::string text;
};
struct CanvasImage {                 // a published picture on a quad (rotated, maybe)
  std::string image;
  float quad[8], uv[8];
  float opacity = 1.0f;
};
struct CanvasPrim {
  int shape = -1;
  std::variant<CanvasFill, CanvasStroke, CanvasText, CanvasImage> what;
};
struct CanvasSpec {
  float w = 0, h = 0;                        // the box, px
  const std::vector<CanvasPrim> *prims;      // in drawing order
  std::uint64_t revision = 0;                // moves when, and only when, prims changed
  bool interactive = false;                  // a handler, pick: or pointer: wants the pointer
  std::string raster;                        // a terminal's picture's published name (section 6)
};
struct CanvasEvent {                         // the pointer this frame, in the box's px
  bool hovered = false;
  float x = 0, y = 0, dx = 0, dy = 0;
  bool clicked = false, drag_started = false, dragging = false, drag_ended = false;
  int button = 0;
};
// In Backend: by default the text form (3.6), so every backend has one.
virtual CanvasEvent canvas(const char *label, const CanvasSpec &spec);
```

Curves, arcs, rounded corners and dashes are already flattened; strokes with round or square caps,
or round or bevel joins, are already outlined into fills; fills are already triangulated under
their rule; gradients already split at their stops, so a colour at each vertex is exact. A backend
draws triangles, polylines, upright text and textured quads, and nothing else. Hit testing, the
mapping to canvas units and every handler stay in the core (3.7), so they are the same on every
backend and are tested without GL, as the transfer-function editor's are.

The core asks the backend to measure a text (`Backend::measure_text(text, size_px)`, new; by
default 0.6 em a character by 1.2 em a line) so a text's box, which its anchor and its hit test
need, matches what the backend draws.

### 3.6 Where a backend cannot draw it

- **ImGui** draws the primitives natively (section 6).
- **A terminal** (FTXUI, tvision, `ari.html`) gets a picture: the core rasterizes the primitives
  (its own coverage rasterizer, no GL, section 4.3) at the box's size in the terminal's pixels,
  publishes it, and draws it with `draw_image_fit`, as the transfer-function editor's preview is
  drawn; its texts are drawn as text cells over the picture.
- **The text form**, on a backend with neither pixels nor colour, or with `terminal: text`: the
  label, a line `canvas WxH, N shapes`, then a line for each shape with a `tip` or a `text`
  (`name: tip`), at most 32, then `... and N more`. Where the canvas has a handler or `pick:`,
  each line is an item a click (or Enter) fires on that shape, so a mono terminal can still pick
  shapes. This is also what the base class `Backend::canvas` draws, so every backend has one.

### 3.7 Input

The backend reports the pointer over the box in px (`CanvasEvent`); the core maps it through the
inverse of the box-to-view mapping, hit tests the derived geometry, and queues the handlers.

**The event** a handler gets adds the canvas's fields to spec §10.2's:

| Field | Meaning |
|---|---|
| `x`, `y`, `dx`, `dy`, `button` | as every widget's: px from the box's top left, the drag this gesture, the button from 1 |
| `cx`, `cy` | the pointer in canvas units |
| `dcx`, `dcy` | the drag this gesture in canvas units |
| `shape` | the name of the topmost shape under the pointer; for a drag, the shape the press landed on, for the whole gesture, even once the pointer leaves it; `""` for none |
| `lx`, `ly` | the pointer in that shape's own units (its transform and its groups' undone); `cx`, `cy` when no shape |
| `parents` | the shape's groups, innermost first, as a list |

- `on_click:`, `on_hover:`, `on_hover_end:`, `on_drag:`, `on_drag_start:` and `on_drag_end:` run
  as spec §10.2 says, with that event (`on_hover_end:` gets none).
- **`pick:`** on a click writes `<pick>.x` and `<pick>.y` (canvas units), then `<pick>` (the
  shape's name, `""` on empty space, so a click off every shape deselects), then queues `on:` with
  the event. A shape is hit by its fill (under its rule), else within `max(width/2, 3 px)` of its
  stroke; a text by its measured box; a picture by its quad; `hit: box` by its bounding box. A
  group is hit through its members: with `hit: whole` a hit on any member names the group (the
  outermost such group, when they nest), else it names the member.
- **`pointer:`** is written while the pointer is over the canvas, only when it changes: `<pointer>`
  the shape's name, `.x`, `.y` the point in canvas units. When the pointer leaves, all three are
  emptied.
- **Tooltips.** The widget's `tooltip:` with `{shape}`, `{cx}`, `{cy}` and `{tip}` filled in (then
  computed, when it is an expression, as a heatmap's), else the hovered shape's `tip`, else its
  group's.
- **The right-click menu** (`context_menu:`) over a canvas has `on: canvas`, and its `event` gains
  `shape`, `cx` and `cy`, taken when it opens, as a scene view's gains its pick.
- **Dragging** moves nothing by itself: a program moves the shape by writing its leaves, and the
  next frame draws it there. In process that is one frame behind the pointer; out of process it
  crosses the pipe both ways (section 7). A built-in `drag: move`, the core writing the shape's
  `translate` during the drag with no program, waits until that lag is measured and felt (Q5).

## 4. Redraws: reading the list each frame without copying it

### 4.1 Following writes

Each frame the widget is drawn, the core asks the read lane's write generation for `<bind>`
(`written`, section 2): one lookup when nothing changed. When it moved:

1. it lists the children of `<bind>.shapes` (names only), reads the shapes it has not seen, and
   drops those that are gone;
2. for each shape it has, it asks `written(<bind>.shapes.<name>)`, and reads again only the shapes
   whose generation moved, so a program that moves one shape costs one shape's read;
3. it rebuilds the geometry of the shapes it read, of their groups' members (a group's transform
   moves them), and the drawing order when a `z`, a `parent` or a name changed.

A shape that names a link (spec §7.3) anywhere in its subtree is read every frame, as a heatmap's
is, since a write to the target is signalled under the target's path. Past 4096 writes in a frame
every result is stale (`kMaxPendingWrites`), and the canvas reads its whole list again that frame.

### 4.2 What it keeps, and what "no copy" means here

The state tree holds the only copy of the list. The widget keeps, per drawn instance (keyed by its
resolved bind and its `id:`, as `HeatmapCache` is), the geometry it derived: each shape's parsed
leaves, its flattened, triangulated primitives in canvas units, the drawing order, and the write
generation each was read at. It never writes the list, never hands it to another component, and a
second canvas on the same `bind:` derives its own geometry from the same state. The cache lives on
the Runtime (one per `cvc::app`) and is dropped after 300 frames undrawn
(`sweep_canvas_caches`), so a closed window frees it.

### 4.3 From canvas units to the box

The primitives are kept in canvas units and mapped to box px each frame (one affine per vertex),
so a window being resized costs a transform, not a rebuild. A curve is flattened again only when
the scale changes by more than a factor of 2, since its flatness tolerance is in px (0.25 px).
`revision` moves when the list's geometry or the box's mapping changed; a terminal rasterizes again
only then, as the transfer-function preview re-renders only when its signature changes.

**The tessellator** is libcvc's own (Q9): a scanline sweep over the flattened edges that emits the
trapezoids inside under the fill rule, exact for holes, self-crossings and both rules, two
triangles each; and a coverage rasterizer over the same edges for the terminal's picture. Neither
needs a new dependency, and both are tested without GL (CV1).

### 4.4 Caps

A canvas draws at most what the table allows; past a cap the rest is left out, and the reader warns
once naming the cap. The same caps protect the shell when the list is a sandboxed application's
(section 7). CV1 measures them on llvmpipe and in the browser, and may change them.

| What | Cap |
|---|---|
| shapes in a canvas | 4096 |
| points in a shape (`points`, a path's points) | 16384 |
| path commands in a shape | 16384 |
| vertices in a canvas after flattening | 262144 |
| group depth | 16 |
| a text | 1024 bytes |
| gradient colours | 16 |
| pictures in a canvas | 64 |
| a number | finite, at most 10⁹ in size; another leaves the shape out |

## 5. The main window: `show: canvas`

### 5.1 The outermost document's canvas

`main_window:` gains a sixth kind, `canvas`, which draws a display list behind every window, over
the colour (Q6). The leaves the block reads (shell 4.14's table) gain:

| Leaf | Value | Default |
|---|---|---|
| `show` | adds `canvas` | |
| `canvas.bind` | the state key of the display list, relative to the document's prefix | none: the colour shows |
| `canvas.view`, `canvas.fit`, `canvas.y_up` | as the widget's `view:`, `fit:` and `y_up:` | the main window's px, `contain`, false |

The block's literal `canvas:` map also takes the handlers, which are programs and so never leaves
of the user's settings: `pick:`, `pointer:`, `on:`, `tooltip:` and the six pointer handlers, each
as the widget's, run in the outermost document's scope.

```yaml
main_window:
  bind: desktop.settings.main_window
  show: canvas
  canvas:
    bind: desktop.icons               # desktop.icons.shapes.<id>: a group of an icon and a name
    view: [0, 0, 1920, 1080]
    fit: cover
    on_click: |
      (if (!= (get-attr event "shape") "")
        (app-open (state-get (str-concat "desktop.icons.shapes." (get-attr event "shape") ".uri"))))
```

Each icon is a group with `hit: whole` and a leaf of the document's own, `uri`, that the reader
ignores (3.2).

- **Drawing.** `MainWindowShow::Canvas`; `emit_main_window` hands the backend the canvas's
  `CanvasSpec` in `MainWindowDraw` (a field beside `image`). ImGui draws it on the background draw
  list after the colour, as it draws a picture there today. FTXUI composes it into its backdrop as
  the core's picture, with its texts as cells; tvision gets it as its desktop.
- **Input.** Pointer events the host posts with `ui` unset (`Runtime::post_input`: over no window)
  go to the main window's canvas while it shows: the core maps them, hit tests and queues the
  block's handlers, with the event of 3.7. The document's `on_pointer:` still receives them. The
  main view's right-click menu (spec §10.2, `on: main`) gains `shape`, `cx` and `cy`. In FTXUI, a
  press over no window already reaches the main view's right-click menu
  (`ContextMenuOver::Main`); CV5 routes those presses to the canvas too.
- **Fallback.** Every host draws a canvas (3.6), so a canvas falls back to the colour only on a
  mono terminal, where the colour draws nothing either; `ariadne.main_window.shows` is then
  `none`, else `canvas`. Its pictures' load state goes to `ariadne.main_window.status`, as the
  picture's does.
- **The user's settings.** `canvas.bind` is a key, so a saved look keeps it; the list itself is the
  document's own state (the shell rebuilding its desktop from its application list, say), never a
  setting. The shell's *Main window* page offers `canvas` only when the shell has a list to show;
  `shell.ari` is not changed by this design.
- **`canvas.bind` is never shared.** It decides which subtree the outermost document's own
  handlers act on. An application that could write it (through `shares:` and `access.settings`,
  shell 4.8) could point it at a subtree of its own under `includes.<as>` and have the shell's
  `on_click:` act on leaves the application wrote, such as the `uri` above. So `shares:` refuses an
  entry at or above `canvas.bind`, as it refuses `override` (SH9), and SH18b's LOOK refuses it
  (5.2).

### 5.2 Applications: SH18b's permission, and the front application

Two ways an application could put a canvas behind every window, and how each fits what exists (Q7):

- **Through SH18b's `(app-set-main-window LOOK)`: refused.** SH18b writes an allowed look into the
  user's settings, where it outlives the application (SH18b 4, Q1). A canvas's list is the
  application's state and goes with it, so SH18b's own rule, which already refuses a published
  image's name and a `state://` URI for that reason (SH18b 2), refuses `show: canvas` and every
  `canvas.*` leaf in LOOK, before anyone is asked, with nothing posted and the reason warned once.
- **By taking over the main view: allowed, as a scene is.** An application holding
  `request.main_view` that the user lets into the main view (shell 4.4, 4.14) shows its scene
  there today. With this design a mounted document's `main_window:` that says `show: canvas` is
  read, not ignored (any other kind still warns): it is what the main view shows while that
  application is in front, in place of its scene, with its handlers run in its scope (no
  `delegate.pointer` needed: they are its own widget's handlers over its own drawing; its
  `on_pointer:` still needs the token). SH6's gate (`MainViewGate`, *showable*) admits an
  application whose scene this host draws **or** that has a main canvas, so a canvas application
  can be in front in a terminal too. Escape held, *Show in a window* and the `override` setting
  work as they do for a scene.

## 6. Hosts

| Host | Draws | Input |
|---|---|---|
| arigl (ImGui over VTK) | natively: `canvas_imgui.cpp` | the box's `InvisibleButton` |
| arigl-web (the same ImGui, WebGL2) | the same code | the same |
| `ari` FTXUI, `ari.html` (FTXUI in xterm.js) | the core's picture: half-blocks, or real pixels on a kitty or Sixel terminal; texts as cells | FTXUI's mouse, cells to px (`item_pointer`) |
| `ari` tvision | the same picture, in its window (FTXUI bodies) | the same |
| a mono terminal, `terminal: text`, the base class | the text form (3.6) | its lines, by click or Enter |
| a libcvc without `canvas:` | see below | |

**ImGui** (`src/cvcGL/ariadne/canvas_imgui.cpp`, new): an `InvisibleButton` the box's size (the
UI scale applied, as `chart_imgui.cpp` does with `px()`), a clip rect, then each primitive in
order onto the window draw list: a fill's triangles with `PrimReserve` and `PrimWriteVtx`
unsmoothed, then its outline as an antialiased one-px polyline in its edge colour (so trapezoid
seams never show); a stroke with `AddPolyline`; a text with `AddText(font, size, ...)`; a picture
with `AddImageQuad` from its published texture. It reports the pointer in the box's px. arigl-web
is the same backend in wasm, so the browser needs no code of its own beyond what `image:` already
has for pictures by URI.

**One limit differs in the browser.** cvcGL renders ImGui with the stock `imgui_impl_opengl3`
(`ImGuiOverlay.cpp`). On desktop GL it draws past 65,535 vertices in one window by a base vertex
(`ImGuiBackendFlags_RendererHasVtxOffset`); WebGL2 (OpenGL ES 3.0) has no base-vertex draw, so with
ImGui's default 16-bit `ImDrawIdx` a window's whole draw list must stay under 65,535 vertices, and
a 262,144-vertex canvas would break it. CV4 settles it one of two ways, by measurement: build
ImGui with 32-bit indices everywhere (`#define ImDrawIdx unsigned int`, one line in cvcGL's ImGui
config, more index memory), or draw a canvas whose vertices pass the window's room in the browser
as the core's picture (the terminal path, real pixels). Not checked yet: which `ImDrawIdx` the
cvcpkg ImGui package builds with today.

**Terminals** (CV3): the picture is rasterized at `cells × (1 × 2)` for half-blocks, or at the
terminal's cell size in px for kitty and Sixel (FTXUI's `draw_image_fit` picks the mode, as for
any picture), published as `canvas:<bind>#<id>`, and rasterized again only when `revision` or the
box's cells change. Texts go over it as cells at the cell their anchor falls in, in their colour,
clipped to the box. Over half-blocks that is FTXUI's own composition of text over a backdrop. Over
real pixels it depends on the terminal: kitty can place a picture under the text (a negative
z-index), and a cell written after a Sixel picture should replace that cell's pixels. CV3 checks
both, and a terminal where texts cannot show over the picture gets the half-block picture instead.
A press is mapped from the cell's centre, so a terminal hits at cell resolution: shapes smaller
than a cell are hard to hit there, as everything is.

**A libcvc without the feature.** An older reader does not know `canvas:`: it warns that the map's
first key is no widget type and loads an empty group (spec §10.1), and `main_window: show: canvas`
fails its schema check as an unknown value and keeps the colour. A document that needs a canvas
lists it in `requires:` (`- canvas`, a widget type, spec §8.1), so an older host refuses the load
naming it, or sets `meta.min_libcvc` to the release that ships CV2. `(has? "canvas")` answers at run
time. No capability token is added (Q12): every backend that knows the widget draws it, and the
existing tokens already say how (`raster.bitmap`, `term`, `ui.color`).

## 7. The sandbox: SH17's out-of-process applications

Nothing new crosses the pipe. The design keeps it that way on purpose.

- **The list is state under the mount.** An out-of-process application's programs write it in
  their replica; it reaches the shell as `Mutation`s through `mount_write_gate` (SH17 4.5, part 1),
  and the shell's canvas reads the shell's copy, as every widget does. The gate's limits shape the
  format: a path of at most 16 segments and 512 bytes (a flat list keeps every leaf at
  `includes.<as>.<bind>.shapes.<name>.<leaf>`, whatever its group), and a value of at most 1 MiB
  (a 16384-point `points` written as text stays under it).
- **Writes are counted.** The shell applies at most 2000 admitted mutations a frame, and closes the
  pipe past a backlog of 10,000 (SH17 4.5, kept as built in SH17b, SH17 5.2). A list is written
  leaf by leaf, so an application must not rewrite thousands of leaves a frame: `state-set-tree`
  writes only the leaves whose text changed, a group's `translate` moves all its members with one
  write, and a whole geometry is one leaf (`points`, `d`, `matrix`, a gradient). The guide says so
  (CV2), and CV2's sandbox test pins a list that animates within the limit.
- **Parsing happens in the shell.** The shell parses a stranger's list (path data, numbers,
  colours) on its frame thread, as it evaluates a stranger's read-lane expressions there today
  (SH17 4.13). So the reader is bounded in every dimension (4.4's caps), takes no recursion from
  the input (groups are walked by a depth-capped loop), and gets a fuzz harness beside
  `fuzz_sh17_pipe` (CV1). A shape past a cap is left out by name; the application keeps running.
- **Hit testing stays in the shell**, which has the geometry; the event names the shape. Handlers
  run in the sandbox process as `start {kind: action, event}`, and pointer moves arriving while one
  runs are coalesced to the latest, one a frame (SH17 4.3). `pick:` and `pointer:` are the shell's
  writes under the mount, sent to the replica as a widget edit's are; no new owner rule is needed.
- **Pictures** follow `image:`'s rules: a published image's frames are decoded in the sandbox
  process and cross as buffers (SH17 4.5, part 4); a URI is fetched as the mount's principal under
  SH12's sandbox (`sandbox_media_refusal`).
- **The main window.** An out-of-process application never sets the shell's main window canvas
  (5.2: refused in LOOK). In front, its own main canvas is drawn from the shell's copy of its list,
  and its handlers run in its sandbox process, as above (CV6).

## 8. Why the drafts are not in the specification yet

[ARIADNE_SPEC.md](../ARIADNE_SPEC.md) describes libcvc as built ("Status: describes libcvc
4.0.21"), and `ariadne_schema_test` checks that §10 has one entry for each widget type the schema
has an entry for, and none for any other. A `canvas:` entry in the spec before
`$defs/w_canvas` exists in the schema would fail that test, and both before the code would make the
spec say what no reader does. So appendix A is the text CV2 (the widget) and CV5 (the main window)
move into the spec, with appendix B's schema entries, in the same PR as the code.

## 9. The fixed widgets: rebuild them on the canvas?

**Not as documents** (Q8). `chart:`, `heatmap:` and `tf_editor:` each have a specified behaviour
(spec §10.3) and tested C++ geometry: a chart's time axis and bands, a heatmap's per-cell events,
the editor's ColorTable2 port with its pick priority and constraints. Rewritten as display lists
written by programs, they would lose the read-lane speed and the tests, and gain nothing a user
sees in ImGui.

**What is worth doing later is sharing the drawing, not the widget.** Once CV1 and CV3 exist, a
fixed widget's core can build a canvas's primitives in C++ (not in state) and hand them to the
same raster and backend paths:

| Widget | Today in a terminal | On the canvas's primitives | Worth it |
|---|---|---|---|
| `chart:` | a 32-column text sparkline per series | a picture of the real chart (half-blocks, kitty, Sixel) | **yes**: the biggest gain, a later phase (CV7) |
| `heatmap:` | a text grid of values | a picture of the cells | marginal: the text grid already reads well, and keeps per-cell focus |
| `tf_editor:` | composed sliders, plus its own `render_preview` picture | the same picture | **no**: it already has one, and its ImGui code is the reference port |

The ImGui forms stay as they are in every case: moving them onto the canvas's primitives would
churn three goldens for no visible change.

*Reopened 2026-12-20:* Joe asked for all four graphics widgets on the canvas, ImGui included.
Section 13.2 is the new design, and its Q13 replaces Q8.

## 10. Questions, settled

Each question had a recommendation, (a). Joe settled all twelve as (a) on 2026-12-19 ("Take all
recommended"), and the design above is written to them. The other options stay as the record of
what was weighed.

- **Q1. Where the list lives.** (a) A state subtree, one named child per shape, flat, groups by a
  `parent` leaf: short paths under SH17's gate, one write re-parents a shape. (b) Groups as nested
  subtrees (`shapes.<g>.shapes.<s>`), closer to SVG, but each level adds two path segments under a
  16-segment gate. (c) One value holding the whole list (JSON or SVG text), parsed when written:
  one mutation a change, but every change reparses and resends the whole list, and a program edits
  text, not keys.
  **Settled: (a), Joe 2026-12-19: 'Take all recommended'.**
- **Q2. Drawing order.** (a) `z`, then the name, whole numbers numerically. (b) The name only. (c)
  An explicit `order` leaf listing the names.
  **Settled: (a), Joe 2026-12-19: 'Take all recommended'.**
- **Q3. Text size.** (a) Px, upright, never scaled by `view:` or transforms (its anchor moves), as
  a scene label. (b) Canvas units, scaled and rotated as SVG text, which ImGui and terminals draw
  poorly.
  **Settled: (a), Joe 2026-12-19: 'Take all recommended'.**
- **Q4. What a terminal draws.** (a) The core's picture (half-blocks, or kitty and Sixel pixels),
  texts as cells; `terminal: text` for the text form. (b) Also `terminal: braille`: strokes as
  braille dots (2 by 4 a cell, one colour a cell) for line art on any terminal, a later phase. (c)
  The text form only.
  **Settled: (a), Joe 2026-12-19: 'Take all recommended'.**
- **Q5. Dragging latency.** (a) Programs move shapes (a frame behind in process, a pipe round trip
  out of it); add `drag: move` only once that lag is measured and felt. (b) `drag: move` now: the
  core writes the shape's `translate` during the drag, a second writer of the list.
  **Settled: (a), Joe 2026-12-19: 'Take all recommended'.**
- **Q6. `main_window: show: canvas`.** (a) Yes: the outermost document's list, with the block's
  handlers and events as the widget's (5.1). (b) Yes, but decorative only, no input. (c) No.
  **Settled: (a), Joe 2026-12-19: 'Take all recommended'.**
- **Q7. An application's canvas behind every window.** (a) Only by taking over the main view: a
  mounted document's `main_window: show: canvas` is what it shows in front, and SH6's gate admits
  it; SH18b's LOOK refuses `show: canvas` (5.2). (b) Also let LOOK set a canvas, the shell copying
  the list into the user's settings (a snapshot that no longer moves). (c) Neither.
  **Settled: (a), Joe 2026-12-19: 'Take all recommended'.**
- **Q8. The fixed widgets.** (a) Not rebuilt; later draw `chart:`'s terminal form through the
  canvas's picture (CV7); `heatmap:` and `tf_editor:` stay (section 9). (b) Port all three's
  drawing onto the canvas's primitives. (c) Leave all three, terminal forms included.
  **Settled: (a), Joe 2026-12-19: 'Take all recommended'.** *Reopened 2026-12-20 by Joe's
  request to move the chart widgets onto the canvas: Q13 (section 13.7) replaces it.*
- **Q9. Tessellation.** (a) libcvc's own scanline sweep and coverage rasterizer (4.3), no new
  dependency. (b) mapbox's earcut (header-only, ISC), which handles holes but not self-crossing
  paths or `evenodd`. (c) libtess2 (SGI Free B), which handles all of it, as a new cvcpkg recipe.
  **Settled: (a), Joe 2026-12-19: 'Take all recommended'.**
- **Q10. Gradients.** (a) Linear only (CSS's `linear-gradient`) in CV1; radial later on request.
  (b) Linear and radial now.
  **Settled: (a), Joe 2026-12-19: 'Take all recommended'.**
- **Q11. Pan and zoom.** (a) Left to documents for now: a drag handler or buttons write the key
  `view:` names. No widget gets the wheel today (spec §10.2's handlers have none), so a wheel zoom
  waits for a built-in `pan_zoom: true` (the view kept at `tree.<id>.view`, as the
  transfer-function editor keeps its zoom), added once documents ask for it. (b) `pan_zoom:` now,
  wheel included. (c) A general `on_wheel:` handler for every widget, and pan and zoom left to
  documents.
  **Settled: (a), Joe 2026-12-19: 'Take all recommended'.**
- **Q12. A capability token.** (a) None: every backend draws a canvas (natively, as a picture or
  as text), `requires: [canvas]` names the widget, and `raster.bitmap`, `term` and `ui.color`
  already say how. (b) Add `ui.canvas` for the native vector form.
  **Settled: (a), Joe 2026-12-19: 'Take all recommended'.**

## 11. Phases

Each phase is one PR from master. CV1 stands alone; CV2 needs CV1; CV3, CV4 and CV5 need CV2 and
not each other; CV6 needs CV5; CV7 needs CV3. Every phase runs its tests in two `cvc::app`s (both
orders, on threads) where it adds state of its own.

**CV1, the geometry layer** (GL-free; no widget yet). `inc/cvc/ariadne/canvas.h`,
`src/cvc/ariadne/canvas.cpp`, `canvas_path.cpp`, `canvas_raster.cpp`: the shape model; reading a
list from the state tree within the caps (`read_canvas`, per shape, with warnings); colours and
`linear-gradient(...)`; the SVG path grammar; transforms, the view's mapping and their inverses;
flattening (Béziers and arcs to 0.25 px, rounded corners), dashes, the stroker (caps and joins),
the fill sweep under both rules, gradients split at their stops; hit testing; the coverage
rasterizer to RGBA8. Tests, `ariadne_canvas_geometry_test.cpp`:

1. The path grammar: each command, absolute and relative, implicit repeats, arc flags packed
   without spaces (`a1 1 0 00 1 1`); a malformed command stops the path there with one warning,
   as SVG does.
2. Transforms: composition order, a group's after its member's, the inverse round trip; `view:`
   under `contain`, `cover`, `fill`, and `y_up`.
3. Fill rules: a pentagram (`nonzero` fills the middle, `evenodd` does not) and a square with a
   square hole, by sampled points.
4. Hit testing: the topmost wins; `hit: none` passes through, also through a group; `hit: whole`
   names the outermost such group; a hidden shape is never hit; a stroke within 3 px; a text by
   its measured box; a rotated picture by its quad; `lx`, `ly` in the named shape's own units.
5. Caps: the 4097th shape left out with one warning; a parent loop and a 17-deep chain left out; a
   number past 10⁹ leaves its shape out.
6. Raster goldens: `src/cvc/tests/data/canvas-goldens/<name>.png`, one per kind, both rules, a
   gradient at 0, 45, 90 and 135 degrees, dashes, each cap and join, opacity, a transformed
   group, compared within 1 per channel; `CVC_UPDATE_GOLDEN=1` writes them, as `cvcgl_ari_golden`
   does.
7. Robustness: `fuzz_canvas_list` in `src/cvc/tests/fuzz/` (`cvc_add_fuzzer`, beside
   `fuzz_sh17_pipe`), which reads a list of shapes whose leaves are the fuzzer's bytes through
   `read_canvas`, flattens, tessellates, hit tests and rasterizes it; its ctest smoke pass
   (`fuzz_canvas_list_smoke`, label `fuzz`) seeds it with every golden's list. A path string or a
   leaf never makes the reader take more than its caps allow.
8. Two apps reading their own lists on two threads.

*As built.* The primitives live in `canvas.h`, in canvas units (`canvas_prims_in_box` maps them
to a box's px); CV2 puts them under `CanvasSpec`. They differ from 3.5's sketch in three ways. A
`CanvasFill` keeps its outlines and rule, and a flat colour or a gradient whose `t` is affine in
position, for the rasterizer, in place of `outline` and `edge_rgba`. Every stroke wider than 0 is
outlined into a fill, so a `CanvasStroke` is a hairline, one px at any scale. A `CanvasImage`'s
quad is its box; `canvas_image_placed` fits the picture into it once its size is known. The
rasterizer leaves texts to its caller (a terminal draws them as cells), so no golden has a text.
A gradient past 16 colours is a style leaf that does not parse: the fill keeps its default, with a
warning. The goldens' lists are in `src/cvc/tests/canvas_cases.h`, which also seeds
`fuzz_canvas_list`; the canvas sources build with `-ffp-contract=off` off MSVC, so a fused
multiply-add cannot move a golden's pixel. 4.4's caps are as its table gives them: measuring them
on llvmpipe and in the browser needs a backend that draws, so it moves to CV3 and CV4.

**CV2, the widget in the core.** `Kind::Canvas` in the loader (after `heatmap` in
`kBuiltinWidgetTypes`), `$defs/w_canvas` (appendix B), the spec's entry and §10.2's additions
(appendix A), the guide's section with an example; `canvas_emit.cpp` (the cache of 4.1 and 4.2,
the handlers, `pick:`, `pointer:`, tooltips, `status:`, pictures through the picture cache);
`Backend::canvas` with the text form as its default; `Backend::measure_text`; the floor plan of
3.1 as `examples/ariadne/documents/canvas_floor_plan.ari`. Tests, `ariadne_canvas_test.cpp`, on a
recording backend as `ariadne_heatmap_test.cpp` uses:

1. It reads the subtree; it reads again only the shape a program wrote (a counting hook), and the
   whole list after a shape is added or deleted; through a link, every frame.
2. A widget not drawn (`visible_when:` false) reads nothing.
3. Handlers get the event of 3.7; `pick:` writes `.x`, `.y`, then the name, then queues `on:`; a
   click on empty space writes `""`; `pointer:` is written only on change and emptied on leaving.
4. A drag keeps its shape after the pointer leaves it; a disabled canvas fires nothing.
5. Two instances in a `repeat:` keep their caches and gestures apart; a mounted fragment's canvas
   binds in its scope.
6. The text form's lines on the base class, and a click on a line picks its shape.
7. The loader's warnings (no `bind:`, a bad `fit:`, `terminal:` or `view:`), and the schema test
   (§10 against `$defs`).
8. Out of process (`ariadne_sandbox_canvas_test.cpp`): a sandboxed program writes a list that the
   shell's canvas draws; a click runs its handler in the sandbox, which moves a shape, drawn on a
   later frame; a 2 MiB `points` is refused by the gate and the shape keeps its last value; a list
   past the caps is drawn up to them and the application keeps running; a list animated by one
   group `translate` a frame stays inside the gate's 2000 a frame.

*As built (CV2, 2026-12-20).* The widget's options are `CanvasOptions` on the `Widget`; the
backend gets a `CanvasSpec` and returns a `CanvasEvent`, whose default (`Backend::canvas`) is the
text form, and `Backend::measure_text`, `canvas_text_size` and `text_rgb` give the builder the
backend's text. `canvas_emit.cpp` keeps a `CanvasCache` an instance (its `id:`, else the walk's
place), swept after 300 frames as the heatmap's: the names are read again on a write under
`<bind>.shapes`, a shape only when a leaf of its own was written (or it follows a link: every
frame), and the geometry is built again only when the list moved, the scale went past 2 either
way, or the text style changed; a frame with none of these hands the backend the last geometry.
The handlers' `event` carries what 3.7 lists, `parents` as a list, through `enqueue_fields` plus
values, which an out-of-process handler gets across the pipe as it gets a table's row. A canvas
takes its own `on_drag*:` (the generic ones are not also fired) and its tooltip; it takes
`background:` (behind the shapes) and `context_menu:`, whose event is `on: canvas` with `shape`,
`cx` and `cy` where it opened. `pick:` writes `.x`, `.y`, `.index` and `.href`, then the name;
`pointer:` writes `.x`, `.y` and `.index`, then the name. A click on a text-form line picks its
shape (at the box's middle in its units) and is not a hover. The schema's `view:` list is four
numbers (its validator has no `prefixItems`); the loader checks that w and h are above 0.

13.6 is in the Runtime. Before a drain's ticks, `ariadne.frame.index`, `.time` and `.dt` are
written in the scope of the document and of each mount with an `on_tick:`; the first ticking
frame is index 1 with time and dt 0, a document with no tick gets no clock, and a scope whose
subtree was deleted gets nothing (the clock does not make it again).
`ariadne.input.keys` is a JSON list text (`["Left","Space"]`) a program reads with `json-parse`,
written in the same scopes when it changes, from `post_input`'s key-downs (not a repeat, not a key
the host's UI took) and key-ups, at most 64. `Runtime::post_focus_lost()` lets every key go,
posting each one's release to the document's `on_key:` and to the application its press went to
(SH20, rule F6). arigl and arigl-web call it when SDL says their window lost the focus or the page
was hidden (CV10's BK2); a terminal reports neither, so a key released in another window stays held
there until it is pressed and released again. The gamepad's readings are state beside the keys,
`ariadne.input.pad` ([ARIADNE_CANVAS_CV10.md](ARIADNE_CANVAS_CV10.md) 5.4). A mount's list follows
the focus (SH20): it is written the held keys as its application starts to take key-downs (it has
the focus and holds `delegate.keys`, no modal prompt but its own shows, and no text field outside
it has the keyboard), then each change, and `[]` once as that stops
([ARIADNE_SHELL_SH20.md](ARIADNE_SHELL_SH20.md), rule F7).

Tests: `ariadne_canvas_test.cpp` (the widget, the loader, the text form, two apps on two threads,
a `repeat:`, a mounted fragment, the context menu, and the clock and keys) and
`ariadne_sandbox_canvas_test.cpp` (8), which builds only with sandbox processes.

**CV3, terminals.** FTXUI and tvision draw the core's picture (section 6), its texts as cells, and
map presses from cells. `ari.html` gets it with FTXUI. Tests: FTXUI's `render_to_string` with ANSI
colours for a small canvas (a rectangle, a circle, a line and a text) against expected text, as
`AriadneHeatmap.FtxuiDrawsColouredCells` does; tvision's window; kitty and Sixel produce their
picture escapes (as `ariadne_term_graphics_test.cpp` checks pictures); a click on a cell over a
shape fires `on_click:` with that shape; the picture is rasterized again only on a change (a
counter); a mono terminal draws the text form.

*As built (CV3, 2026-12-25).* `FtxuiBackend::canvas` draws it, and tvision's windows through it.
- **Units.** A column is `cell_px_w` (8) px and a row as many px as keep a px square on the
  terminal's cell (`cell_h × 8 / cell_w`: 16 on a nominal cell, 19.4 on a 7 × 17 one). The box is
  `lround(w / 8)` columns by `lround(h / row)` rows, reported in `CanvasEvent::box_w`/`box_h`, and
  the core now hits where the backend drew, through the spec's `view:` in that box
  (`CanvasSpec::map_for`), not the box it asked for. A box is cut to 1024 cells a side, and with
  Sixel to the cells whose px fit 4096 (512 × 256 on an 8 × 16 cell), its view kept. `measure_text`
  is a column a character and a row high, and the text size a row over the line height 1.2. On a
  nominal cell these are the px the other terminal widgets' `size:` uses (8 a column, 16 a row); on
  a cell of another shape a canvas row is not 16 px.
- **The picture** is the core's coverage rasterizer (`rasterize_canvas`) at the box's cells × (1 ×
  2) for half-blocks, or at the cells' px for kitty, Sixel and iTerm, at most 4096 a side, with a
  work budget of 2^24 a picture (cut short, it warns once). It is not published under a name as
  section 6 drafted: the backend keeps it a canvas instance (its walk id), swept after 300 frames
  unused, and draws it with its own node. It is rasterized again only when what it shows changed:
  `revision`, the box, the mode, its pictures' generations or its background; and never in an
  event's walk (`feed`), which reuses the last. `revision` is now `canvas_geometry_hash` of the
  primitives, not a count: equal primitives give an equal hash, so a shape that follows a link is
  read every frame but not rasterized again unless its value changed. Kitty's picture goes in tiles
  of 16 cells and only the tiles whose pixels changed are sent again; Sixel's bitmap is encoded
  again only when its pixels changed, though its bytes are written every frame.
- **Cells nothing was drawn in** keep what is under the canvas: a canvas without `background:` is
  transparent. In half-blocks a pixel is drawn where its coverage passes a quarter, in its own
  colour; with real pixels a cell is drawn where any pixel of it does, so a shape's edge cell shows
  black where the shape leaves it uncovered, unless the canvas has a background.
- **Texts** are cells, built once a picture: each line on the row its middle falls in (moved down a
  row if another line took it); runs bold, italic, code on grey 23, links underlined, and a run's
  colour as RGB. The pointer on a text's cell (a press, a hover, a drag) is at the middle of the
  line drawn there, so a line shorter than a row, or moved down, is hit as itself. The builder's
  default text colour (`text_rgb`, a grey of 254, or the theme's `text` under `terminal: theme`)
  draws in the colour of what the canvas is in (the terminal's own, the theme's, a filled group's
  black or white); over the picture it is black or white by the picture's brightness there, and
  code is white on its grey (the theme's `text` on its `code`). Over the picture a text cell's
  background is the picture's colour there. With real pixels the text's cells are left out of the
  picture (kitty placeholders and Sixel's underlay skip them), so section 6's negative z-index and
  its half-block fallback were not needed. A rotated text is drawn upright, though it is hit turned.
- **The pointer** is its cell's middle in box px, or on a text's cell that text's own point there
  (its line's middle, the cell's share of the piece). A press is `clicked` and `drag_started`, a
  move while held `dragging`, the release `drag_ended`; it is over the canvas on its cells. The
  label above them and the width its container gives the leaf past them are not the canvas: a press
  there starts no gesture. A right press opens `context_menu:` with the shape under it. A hairline
  is hit within the core's 3 px, under half a column here.
- **`fill:`** takes the room of a window with a height of its own, from the frame before, as a
  table's fill does, and across the width its layout gave it (its share of a grid's columns), for
  which it asks the layout for `size:`'s width cut at the window's edge, so the room is never its
  own last width; without one it keeps `size:`. The core now hands every backend `size:`'s box and
  keeps the box drawn last only as the default view and the map, so a canvas whose window loses its
  room gets its size back (before, the box it filled once stayed).
- **Mono**, or `terminal: text`: the text form, as before.
- **Speed.** `run()` now sleeps the frame period less the frame's own work, so a document reaches
  its `fps`; a terminal game passes a higher `RunOptions::fps` than the idle default of 20.
  `canvas_bench`'s `raster` case (Release, the median of 20 frames, on a workstation busy with other
  builds, which made the `still` case 2.5 times its CV1b time): 4096 still shapes rasterize in 7.1
  ms at 80 × 48 px (half-blocks on 80 × 24 cells), 24 ms at 800 × 480 (kitty, 10 × 20 px cells) and
  76 ms at 1920 × 1080 (Sixel); a 10,000-instance sprite batch in 10, 58 and 168 ms. Mapping into px
  takes 5 ms for the shapes and 0.2 ms for the batch. A canvas that did not change costs none of it.
- `ari.html` gets it with FTXUI: the ari-wasm lane snapshots `src/ari/tests/canvas_terminal.ari`
  under node, as the ctest `ari_canvas_terminal` does natively, and clicks its text.

Tests: `ariadne_canvas_test.cpp`'s `AriadneCanvasTerminal` cases (half-blocks and texts against
expected lines and colours, a press on a cell, the raster counter through hovers, events and an
unchanged link, mono and `terminal: text`, styled runs in a tvision window, a tall text's lines
where they are hit, two canvases of one label, tvision's window and its press, kitty's tiles, Sixel,
a circle on a 7 × 17 cell, `fill:` in a window, two apps on their own threads, a right press's
menu, only the cells being the canvas, a short line hit where it is drawn, the default text's
colour, a huge size cut, `fill:` in percent columns and in a row cut at the window's edge), and
the core's hit through a reported box, the revision through a link, `fill:`'s box going back to
`size:` and a frame with no box hit in `size:`'s. The ctest `ariadne_canvas_test_no_color` runs the
terminal cases again under `NO_COLOR`: a walk only an event drives takes the colour depth of the
walk last drawn, not FTXUI's (a headless draw sets FTXUI's palette for its own walk only).

**CV4, ImGui and the browser.** `canvas_imgui.cpp` (section 6). Tests: `cvcgl_imgui_canvas.cpp`
(pixels sampled inside and outside shapes of each kind, a gradient's two ends, a hairline at two
scales, a click at a shape's pixel naming the shape); the golden `src/cvcGL/test/golden/canvas.ari`
and `canvas.png` (made under llvmpipe, a `canvas.macos.png` only if the Mac's rasterizer differs
past `cvcgl_ari_golden`'s tolerance); `cvcgl_ari_frame_bench` with a 4096-shape list, its frame time
recorded in the PR; a canvas past 65,535 vertices drawn whole (section 6's browser limit). The
browser: a document `app/canvas.ari` in `src/cvc/tests/data/ariadne_docset`
and `src/arigl/web/test/arigl_web_canvas.mjs` in the arigl-web lane (headless Chrome: a click on a
shape changes a text the page shows; ari's page shows the canvas's cells), with the new paths added
to the lane's change filter in `ci.yml`.

*As built (CV4, 2026-12-25).* `ImGuiBackend::canvas` (`canvas_imgui.cpp`) draws each primitive
straight from canvas units to the screen, one affine a vertex (`spec.map_for` times the UI scale,
plus the box's place), with no copy of the geometry: a fill's triangles by `PrimReserve` in chunks
of 8192, then an antialiased one-px outline in its colour, which only an opaque fill gets (over a
translucent one it drew a darker rim; a gradient's edge goes segment by segment, each in pieces of
at most a 64th of the gradient's run, each piece in the colour at its middle: one colour a segment
drew a long side across the gradient as a flat line); a hairline by `AddPolyline`, in pieces of
16,000 points. An outline is cut
where it turns by more than 60deg: ImGui joins a polyline's segments with a miter of up to ten
half-widths, and a wide stroke's fill keeps its pieces' outlines (each segment's quad, each join's
wedge), which turn back inside every curve and turn square where a quad's side meets its end, so
drawn whole they threw spikes and nubs past the stroke (the golden showed them). A picture by
`AddImageQuad`; a sprite batch with its texture pushed once and its quads written by `PrimQuadUV`,
8192 instances a reserve. ImGui's draw list merges consecutive commands of one texture by itself,
so batching by picture needed no code: 100 pictures of one texture are one draw call, a batch of
2000 sprites is one, and pictures alternating between two textures take one each (the test counts
them through `ImGuiBackend::last_canvas_draw`). `sampling: nearest` asks the renderer for its
nearest sampler through Dear ImGui 1.92.9's standard draw callbacks
(`ImGuiPlatformIO::DrawCallback_SetSamplerNearest` and `..._SetSamplerLinear`, which
`imgui_impl_opengl3` answers with sampler objects on GL 3.3 and WebGL2), only when it changes, and
asks for the linear one again before anything else and at the canvas's end. A text is drawn upright
from its anchor, piece by piece in the faces `rich_text` draws them in (`text_faces`: the font's own
bold and italic where it has them, a `font:` family's included, else bold twice and italic slanted;
code in the monospace font, on a tinted box; a link underlined), then its vertices are turned about
the anchor; ImGui culls glyphs by the draw list's
clip rect, so while a turned text is laid out that rect is opened wide (the commands keep the box's
clip, and a command ImGui starts meanwhile gets it back). A paragraph is laid out with the same
measure it is drawn with: `Backend::measure_styled_text` (new, by default `measure_text`) is
`CanvasBuildOptions::measure_styled`, and ImGui's measures each style in its face.

**16-bit indices** (section 6's question): neither of its two ways, but a third in libcvc alone.
cvcpkg's Dear ImGui is built with the stock `imconfig.h`, so `ImDrawIdx` is 16 bits, natively and in
wasm; 32-bit indices would mean rebuilding cvcpkg's `imgui` and `imgui-w32` for every platform (an
ABI change for every package built on them) and twice the index memory, and the picture fallback
rasterizes on the CPU on every change, too slow for a game. Instead `ImGuiOverlay` sets
`ImGuiBackendFlags_RendererHasVtxOffset` itself on a renderer that does not (WebGL2, GL ES 3), so
ImGui starts a new vertex offset past 65,535 vertices as it does on desktop GL, and before each
frame is drawn `ImGuiVtxSplit` hands the renderer each draw list's run of one vertex offset as a
list of its own, borrowing the vertices and indices (no copy; only a list that uses an offset is
split). `cvcgl_imgui_canvas` draws 4096 small circles (148,208 vertices, 279,396 indices) through
a stand-in renderer with no base vertex: wrong as ImGui hands them, whole once split into 3 lists,
the same pixels as with a base vertex. The split costs 0.2 to 0.4 ms a frame there, as the
machine's load varied (Windows 11, MSVC Release): it reads every index of a split list, for the
vertices its runs reach, but copies nothing.

**Speed** (13.4; recorded, not asserted). `cvcgl_ari_frame_bench`, 1280 x 800 offscreen, the
workstation (Windows 11, MSVC Release, Intel Arc GL; Mesa llvmpipe in brackets), median of
3 x 300 frames with two other builds running on the machine: the docset's `canvas_shapes.ari`
(canvas_bench's 4096 still shapes) 35.9 ms a frame (161.8); `canvas_sprites.ari` (2000 sprites,
their `at` written each tick) 15.3 ms (25.3); `canvas.ari` 14.7 ms (16.9); the same window and
canvas with no shapes 14.3 ms (20.7). So 2000 moving sprites cost about 1 ms a frame over an empty
canvas, and 4096 still shapes about 22 ms, all of it the draw: their list is not read or built
again (4.1), but they are 1,042,918 vertices, and 1024 of the 4096, the stroked circles (r 3.5,
width 1), are 723,000 of them. A stroke is outlined into its pieces' union, which the sweep slices
at every piece's vertex, so such a ring is about 164 triangles (493 vertices, triangles unshared)
and 213 vertices of edge; a rounded rect is 54, a gradient path 51, a text 19. A ring stroked
whole, edged along the union only, is the follow-up if a document needs it. In the browser
(`arigl_web_canvas.mjs` in CI's arigl-web lane, headless Chrome) the lane prints the frame times of
`canvas_sprites.ari` and `canvas.ari`; the PR records them. `canvas_bench` on this branch, the same
machine: 4096 still shapes re-placed in a median 26.2 ms (CV1b's 9.7 ms was on a quiet machine; the
runtime does not re-place an unchanged list), 2000 moved 9.0 ms, a 10,000-instance batch built in
0.67 ms and put into px in 0.14 ms, a 1000-run paragraph laid out in 0.40 ms.

Tests: `cvcgl_imgui_canvas` (a bare ImGui context, its draw data rasterized in the test, the
pictures' textures and the renderer's two sampler callbacks stood in for; the callbacks' bodies
differ, since MSVC's identical-code folding made two empty ones one function, every callback the
nearest); the golden `canvas.ari` and `canvas.png` (llvmpipe); `arigl_web_canvas.mjs` in the
arigl-web lane, with the canvas's files in its change filter. CV4 keeps no state of its own on the
app (the draw counts are the backend's, the split is the overlay's), so it adds no two-app test.

**CV5, the main window.** `show: canvas` and the block's `canvas:` (5.1): `MainWindowShow::Canvas`,
the leaves, `MainWindowDraw`'s canvas, ImGui's background draw list, FTXUI's backdrop and
tvision's desktop, pointer events over no window, the right-click menu's fields, the mirror; the
spec's `main_window:` entry and the schema's `show` and `canvas` (appendices A and B); SH18b's LOOK
refusing `show: canvas` and `canvas.*`; `shares:` refusing `canvas.bind`; a desktop of application
icons as `examples/ariadne/documents/canvas_desktop.ari`. Tests, in
`ariadne_main_window_test.cpp`: the leaves' round trip with `canvas.*`; each host's drawing (the
recording backend gets the canvas, FTXUI's backdrop as text, tvision's desktop); a press over no
window runs the block's `on_click:` with the shape, and a press over a window does not; `shows` is
`canvas`, and `none` on a mono terminal; an application's LOOK naming `show: canvas` is refused
with nothing posted and nothing written; in `ariadne_contributes_test.cpp`, `shares:` refuses an
entry naming `canvas.bind` or a key above it. The golden `canvas_main_window.ari` and `.png` (the
desktop over a gradient).

*As built (CV5, 2026-12-25).* `MainWindowShow::Canvas` and the four leaves (`canvas.bind`,
`canvas.view` as "x,y,w,h", `canvas.fit`, `canvas.y_up`) live on `MainWindow` with the rest, so they
round-trip through `main_window_leaves`, take a user's saved look, and are compared with it. A leaf
that does not parse is kept as the default, with a warning that names what it takes. `canvas.bind`
refuses an expression: the list is the document's own state, read where it is written. The literal
`canvas:` map's handlers (`pick:`, `pointer:`, `on:`, `tooltip:` and the six `on_*`) are loaded by
`parse_widget` as a canvas widget's (`MainWindowSpec::canvas`), so the main window's canvas and a
window's run one code path: `emit_main_canvas` builds a `CanvasContext` like `Kind::Canvas`'s under
the instance `main_window`, with the box `Backend::main_window_area()` (new: the display in the
document's px and how many of the pointer's units make one across and down; ImGui's
`io.DisplaySize` at the UI's scale) and a `draw` hook (new on `CanvasContext`) that hands the spec
to `draw_main_window` in `MainWindowDraw::canvas`, the rasterizer's warning coming back through
`MainWindowDraw::canvas_warning`. ImGui draws it on the background draw list after the colour,
through the same `draw_canvas_on` as a window's canvas.

Input: `note_main_view_input` (the host thread, before the drain) keeps the pointer's state over no
window. A left press with `ui` unset starts a gesture, a move past 3 px makes it a drag, and the
release ends it (a click if it never moved). The next frame's `main_canvas_event` hands those to
`emit_canvas` as the widget's `CanvasEvent`, in the box's px, so hit testing, `pick:` and the
handlers are the widget's. A press a window took (`ui` set) starts nothing. The main view's
right-click menu gets `shape`, `cx` and `cy` while the canvas shows. `shown` mirrors `canvas` (or
the colour's fallback when the block names no `canvas.bind`), and the canvas's pictures' load state
goes to `ariadne.main_window.status` from `CanvasEmitted::status` (new) and is not cleared each
frame.

Refused: SH18b's LOOK refuses `show: canvas` and every `canvas` or `canvas.*` key, nothing posted or
written (`read_look`); `shares:` refuses an entry at or above `<bind>.canvas.bind`, with the reason
in its warning (`parse_shares`'s guarded keys, beside `override` and `change`).

Terminals: FTXUI rasterizes the canvas as a window's canvas is (CV3's `make_canvas`), across the
screen's cells: half-blocks, or Kitty, Sixel and iTerm2 pixels, with its texts as cells over them.
The main window's colour is a floor under the canvas and under its own background (`CanvasSig`'s
`has_floor`), so every cell is drawn. The picture is kept under its own key among the canvases and
is drawn as the backdrop (a `CanvasNode` under everything). It is rasterized again only when what it
shows changed, never in a walk only an event drives. `canvas_sig`, factored out of
`FtxuiBackend::canvas`, builds both signatures. The area is the screen in a canvas's px (a column
`cell_px_w`, a row `canvas_row_px`), and the pointer is `cell_px_w` x `cell_px_h` a cell, hence the
two scales; a mono terminal has none. A press over no window reaches the document unused, as on
ImGui: one in a window's body is the window's. tvision's desktop is the hosted backend's background
body, so it draws the same backdrop. A move over a window is not taken by the UI in a terminal, so
the canvas sees the pointer hover there; a click there is the window's.

Tests: `ariadne_main_window_test` (the leaves' round trip with `canvas.*`; a leaf that does not
parse; LOOK's refusals; the recording backend gets the canvas with the box's px, and a press over no
window runs `on_click:` with the shape and `pick:`'s point while a press a window took does not, a
leaf naming another list showing it; a terminal gets it, a mono terminal shows `none`; FTXUI drawing
the canvas behind a window, its colour, shapes and text as cells, a click over no window naming the
shape at the cell's middle and a click in the window not; tvision's desktop showing it with the
window apart); `ariadne_contributes_test` (`shares:` refusing `canvas.bind` and a key above it,
sharing its view); the golden `canvas_main_window.ari` and `.png` (icons over a gradient sky, behind
a window); `examples/ariadne/documents/canvas_desktop.ari`. CV5 keeps its pointer state on the
runtime's `Impl`, one per runtime, so two apps never share it, and FTXUI keeps its picture on its
own backend: `MainWindowCanvas.TwoAppsEachClickTheirOwnOnTheirOwnThread` runs two `cvc::app`s on two
threads, both orders, each clicking its own shapes.

**CV6, an application's canvas in front** (with Q7 (a)). A mounted document's `main_window: show:
canvas` read, SH6's *showable* extended, its handlers in its scope. Tests: in
`ariadne_main_window_test.cpp`, an application with a main canvas and `request.main_view` goes in
front on a host without `gl.scene` (FTXUI) and draws there; Escape held puts it back; without the
token it is refused; in `ariadne_sandbox_canvas_test.cpp`, the same application out of process,
its canvas drawn from the shell's copy and its click run in the sandbox.

*As built (CV6, 2026-12-25).* The loader reads a mounted document's `main_window:` when it says
`show: canvas` (`mounted_main_canvas`), with `parse_main_window` in the mount's own context, into
the new `MountScene::main_window`. A `MountScene` now exists for that alone, and the scene's
consumers already skip one without a scene. Any other kind still warns that it is ignored, as
`front:` does. SH6's gate (`settle_front`) adds an open top-level application with a main canvas to
*showable* on any host with colour, and on a mono terminal says why not. `why_not_shown` asks
*showable* before `gl.scene`, so on a host without a scene only a canvas application can be in
front, and the verbs' refusals are unchanged for the rest.

While it is in front (`front_canvas`, its `ScenePlan` entry by `main_canvas_plan`),
`emit_main_window` reads its look from its own `bind:` under its sub-prefix and its block's
defaults, mirrors `shows` as `front`, and hands it to `emit_main_canvas` with its plan. The canvas
is built from its block's widget, emitted under `ScopedTo` its scope and functions
(`ScenePlan::functions`, new), so its list, its `pick:` and its handlers are its own, and its
`on_click:` runs in its scope (in its process when it has one, as a window's canvas does). Its
pictures' load state goes to its own `ariadne.main_window.status` and `.error`, never to the
document's: the shell writes them under its scope, so a sandboxed one's reach its process as the
shell's writes do. The right-click menu's `shape` fields stay the document's own canvas's.
`front_shown` (its canvas, else `front_scene`) replaces `front_scene` where the runtime asks what
the main view shows of an application: Escape held, the Windows menu's *Show in a window*, the
press that gives the front application the focus, the pointer routed to it, SH18b's in-front check
and `main_window_shows_scene`. The public `Runtime::front_scene` stays the scene's, for the host's
`sync_front`. An application with a scene and a main canvas has its scene realized in the main view
under the canvas, which covers it.

Tests: in `ariadne_main_window_test`, `MainWindowFrontCanvas`: an application with a main canvas and
`request.main_view` is granted on FTXUI, draws its colour and its square there, and a click over no
window runs its `on_click:` in its scope with its `pick:`; Escape held a second puts it back in its
window and the shell's colour returns. Without the token it is refused. A picture that fails reads
`failed` in its own `ariadne.main_window.status`, with why, and not in the shell's. Two shells on
two threads, both orders, each put their own desk in front and click its own square. In
`ariadne_sandbox_canvas_test`, `ItsMainCanvasInFrontIsDrawnHereAndItsClickRunsThere`: the desk in a
process of its own goes in front by the shell's `front:`, its canvas is drawn from the shell's copy
of its list, and a click is hit tested here and runs there, `pick:` the shell's write.
`ItsMainCanvasPicturesLoadStateReachesItsProcess`: its failed picture's state is written in its
scope and read by a program in its process.

**CV7 and later, each when asked for.** `chart:`'s terminal picture through the canvas (Q8);
`terminal: braille` (Q4 (b)); `drag: move` (Q5 (b)); `pan_zoom:` (Q11 (b)); radial gradients
(Q10 (b)); clipping a group to a shape (not designed here).

## 12. Not in scope

- Rich text in a shape (runs, links, wrapping); a text is one line of one style. *Changed
  2026-12-20: section 13.3 adds it.*
- Clipping paths, masks, filters, blend modes and patterns.
- Keyboard focus on shapes; a canvas takes no keys.
- SVG files: reading one into a list would be a decoder that writes state (`data-load` with an
  `svg` format), designed on its own if wanted. The path grammar here is SVG's, so such a decoder
  would reuse it.
- A GLSL canvas (`shader_canvas`, `gl.ui.shaders`): a different widget, still unbuilt.
- Changing `shell.ari`: a desktop of icons is an example (CV5), not the shell's default.

## 13. Amendment, 2026-12-20: the chart widgets on the canvas, rich text, and speed for games

Joe, 2026-12-20: "once the canvas is done, we should adapt all of the existing charting widgets we
used in demos to plot graphs and other graphics (like the transfer function widget) to be based on
the new canvas component. make sure rich text support is robust and working. also make sure the
canvas is fast and that it can support fast paced 2D gaming type graphics and sprites"

This reopens Q8 (the fixed widgets were not to be rebuilt) and section 12's first item (no rich
text in a shape), and adds two goals the design did not have: a frame budget, and sprites. CV1
(transfix/libcvc#1995) stands: its shape model is extended here, not replaced. Q13 to Q20 (13.7)
each had a recommendation, (a); Joe settled all eight as (a) on 2026-12-20 ("Take all
recommended"), and the design below is written to them.

### 13.1 What exists (checked at 87b9e8087)

- **Four widgets draw graphics**, each through its own backend call (section 2): `plot:`
  (`Backend::plot_lines`; in `coph.ari`, `data_feed.ari`, `form.ari`, `nav.ari`,
  `conference.ari`, `world_physics.ari`, `cars.ari` and `cars_panels.ari`), `chart:`
  (`data_feed.ari` and the four `nav_lab_*.ari` components), `tf_editor:` (`fe_controls.ari`,
  `mesh_tools.ari`, `volume/transfer_function.ari`) and `heatmap:` (specified and tested; no
  document in the repository uses it). Their ImGui drawing is 2078 lines in three files, plus
  `ImGuiBackend::plot_lines`. `progress:` and `spinner:` are controls, not graphics. matplotlib's
  figures reach a document as pictures (`ariadne_mpl.py`).
- **Rich text** is a `text:` with `runs:` (spec §10.3; guide §5.20): bold, italic and code runs,
  links, `emoji:` pictures, `wrap:`, `max_lines:`.
  [`rich_text.h`](../../inc/cvc/ariadne/rich_text.h) lays a paragraph out the same way for every
  backend. ImGui and FTXUI set `Capabilities::rich_text`; tvision does not, so there, and in
  `ari_tvision.html`, a paragraph of runs shows as one line and its links do nothing. ImGui draws
  bold and italic from its one UI font, bold twice a pixel apart and italic slanted
  (`ImGuiBackend.cpp`, near line 2909).
- **A frame-paced program** is a document's `on_tick:`, which gets `"tick"` once a frame, with no
  time; `on_key:` gets each key's events with `repeat`, and nothing records which keys are held.
  Each resident step has a budget of 0.05 s.
- **Write budgets.** SH17's gate drains at most 2000 writes a frame from a sandboxed program, each
  value at most 1 MiB (SH17 4.5). The read lane makes every result stale past 4096 writes in a
  frame (`kMaxPendingWrites`, 4.1). A game that moves 2000 shapes a leaf at a time meets both.

### 13.2 The chart widgets on the canvas (Q13, Q14)

Each widget keeps its specification, its state, its C++ geometry and its tests; what changes is
who draws it. Its core half (`chart_emit.cpp`, `heatmap_emit.cpp`, `tf_editor_emit.cpp`, and
`plot:`'s in `ariadne.cpp`) builds a canvas's primitives (`CanvasPrim`, CV1) in C++ from the spec it
already parses, with no display list in state, and hands them to `Backend::canvas` as a canvas
widget's are. Its hit testing and gestures stay in its core: `tf::editor`'s `hit_test` and
`gesture`, the chart's time axis and bands, the heatmap's cells. `chart_imgui.cpp`,
`heatmap_imgui.cpp`, `tf_editor_imgui.cpp` and the four backend calls are retired as each widget
moves. Every backend then draws the four as it draws a canvas: natively in ImGui and the browser,
as the core's picture in a terminal with its texts as cells (section 6), and as the widget's
present text form where neither can. Axis labels, ticks and legends are text primitives with
coloured runs (13.3), so a legend's swatch and its series' name are one line.

Q8 (a) weighed three goldens' churn against no visible gain in ImGui. With Joe's goal the gains
are one drawing path to keep fast and correct, real charts in terminals and the browser where
today there are sparklines and composed sliders, and charts that look like a document's own
canvases, which can draw over them or beside them with the same primitives. The cost is each
widget's ImGui goldens, regenerated in its PR with before and after shown, and the 2078 lines
rewritten as primitive builders in the core, where they are tested without GL.

`plot:` and `chart:` go first, sharing axes, ticks and the time axis; then `heatmap:`; then the
transfer-function editor, the largest, whose `render_preview` raster becomes the canvas
rasterizer's picture, so a terminal has one path for all four.

### 13.3 Rich text (Q15, Q16, Q20)

**The `text:` widget, robust on every backend** (CV9; it needs no canvas phase and can start now):

1. tvision draws runs: wrapped by `rich_text.h` in cells, bold, italic and code as tvision's
   attributes, links reached by Tab and activated by Enter, as FTXUI does.
2. A conformance document, `src/ari/tests/rich_text_conformance.ari` (beside `rich_text.ari`),
   drawn by every backend with a golden each (`ari snapshot` for FTXUI and tvision, a
   `cvcgl_ari_golden` picture for ImGui): wrapping at several widths, `max_lines:` and its
   ellipsis, a word longer than the line, indents after `\n`, styles changing inside a word, links
   by click and by key, `emoji:` pictures, and the caps (4096 runs, 256 KiB).
3. Unicode: widths and cuts by grapheme cluster, not by byte or code point, so combining marks,
   emoji sequences joined by ZWJ and East Asian wide characters (two cells in a terminal) are
   measured and cut whole; invalid UTF-8 is drawn as U+FFFD, never a crash. A fuzz harness,
   `fuzz_rich_text`, lays out runs from the fuzzer's bytes at random widths.
4. ImGui: real bold, italic and bold-italic faces of the UI font where the font bundle has them,
   the present synthesis where it does not; a glyph missing from the atlas drawn as a box, with one
   warning a document.

Scripts that need shaping or reordering (Arabic, Hebrew in a line of Latin, the Indic scripts) are
drawn unshaped, in logical order (Q20).

**Text in a shape** (CV1b). A text shape gains what a `text:` paragraph has:

- `runs`: a key holding a list of runs, as `text:`'s `runs:` from a key: data, so a run's
  `on_click` never runs, and a link is reported in the canvas's event (`event.href`,
  `event.link`). A shape's runs also take `color` (any colour of 3.2) and `size` (px), which a
  chart's legend and axis titles need. `text` stays: a plain text is one run.
- `wrap` (px, 0 for one line), `max_lines`, `align` (`start`, `middle`, `end`: each line within
  the paragraph's box) and `line_height` (a multiple of the size, 1.2 by default).
- Layout by `rich_text.h` with `Backend::measure_text` for each style, so a shape wraps where a
  `text:` would; its box, hit test and anchor are the paragraph's.
- Rotation (Q16): a text turned by its `rotate` and its groups' where the backend draws vectors
  (ImGui, the browser), upright at its anchor in a terminal. Its size stays px.

### 13.4 Speed (Q18)

What each case costs a frame, and what changes:

- **Nothing changed:** one write-generation lookup (4.1); no geometry work; ImGui redraws the kept
  primitives; a terminal's picture is not rasterized again.
- **A shape moved by `translate`, `rotate` or `scale` alone:** CV1's `build_canvas` rebuilds the
  whole list. CV1b adds an incremental builder that keeps each shape's flattened, triangulated
  geometry in its own units and re-places it (one affine a vertex), and flattens it again only when
  its scale changes by more than 2 (4.3's rule, per shape). A changed shape costs its own vertices.
- **Draw calls:** consecutive primitives with the same picture, or none, are one draw call in
  ImGui and the browser, so a canvas of one sprite sheet draws in one call per run of z order.
- **Writes:** a game moving 2000 shapes a leaf at a time meets both budgets of 13.1. The `sprites`
  kind (13.5) moves a whole batch with one write.
- **The program:** `on_tick:` moving N sprites in the document's language is measured in CV10, in
  process and out (the step budget is 0.05 s); a faster path waits on those numbers.

The targets (Q18 (a)): an unchanged canvas does no geometry work a frame; a 10,000-instance batch
moved by one write costs under 1 ms of core time a frame on the CI's Linux machine; 2000 moving
sprites keep 60 frames a second in ImGui and in the browser on the reference machines CV10 names.
Tests assert work counts (vertices built, shapes re-read, draw calls), which do not vary with the
machine; times are recorded by `canvas_bench` and in the PRs, not asserted.

### 13.5 Sprites (Q17)

- `clip: x, y, w, h` on an image: the part of its picture drawn, in the picture's px, so many
  shapes share one sheet.
- `sheet: cols, rows` and `frame: n`: a sheet of equal cells, frame n counted along its rows. An
  animation is a program writing `frame`.
- `sampling: linear` (the default) or `nearest`, for pixel art. The rasterizer samples nearest
  already; ImGui and the browser choose a sampler per draw.
- **`kind: sprites`:** one picture (`src`, with `sheet` and `clip` as above) drawn many times, each
  instance `w` by `h` canvas units about its centre. The instances are number lists, one entry an
  instance: `at` (x, y pairs; required), and optionally `frames`, `angles` (degrees), `scales` and
  `alphas`, a shorter list repeating its last entry. One write to `at` moves every instance. A hit
  names the shape and sets `event.index` to the instance, the last drawn first.
- **Caps.** At most 16384 instances a batch. Each instance is 4 vertices against the canvas's
  262144 (4.4). The picture cap (64) counts distinct pictures, not image shapes as CV1 does, so any
  number of shapes may use 64 sheets.
- Collisions, physics, sound and key mapping stay the document's, or a kernel the document names
  (`arena:`, [ARIADNE_CANVAS_CV10.md](ARIADNE_CANVAS_CV10.md)), with key mapping through the
  controller API. The canvas draws and hit tests.

### 13.6 A game's clock and keys (Q19)

The reader writes, before each frame's `on_tick:`, `ariadne.frame.index`, `ariadne.frame.time`
(seconds since the document started) and `ariadne.frame.dt` (since the last frame), and keeps
`ariadne.input.keys` as the list of keys held now, by `on_key:`'s names, emptied when the window
loses focus. `on_tick:`'s event stays `"tick"`, so documents that compare it keep working. A
sandboxed mount reads the same keys through its scope.

### 13.7 Questions, settled

- **Q13. How the chart widgets move onto the canvas** (replaces Q8). (a) Their cores build
  canvas primitives in C++ and draw through `Backend::canvas`; specification, state and tests
  unchanged; each widget's ImGui file and backend call retired; ImGui goldens regenerated (13.2).
  (b) Rewrite them as documents: `.ari` components drawing display lists in state, losing the
  read lane's speed and the C++ tests. (c) Only their terminal forms through the canvas's picture
  (Q8 (a), CV7).
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q14. Which widgets.** (a) `plot:`, `chart:`, `heatmap:` and `tf_editor:`, the four that draw
  graphics; `progress:` and `spinner:` stay the backends' own controls; matplotlib's figures stay
  pictures, with a matplotlib backend that draws canvas shapes (vectors, hit testing) later on
  request. (b) Also `progress:` and `spinner:`. (c) Also the matplotlib backend now.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q15. Rich text in a shape.** (a) `text:`'s runs from a key, plus `color` and `size` a run,
  `wrap`, `max_lines`, `align` and `line_height`, laid out by `rich_text.h` (13.3). (b) A markup
  string (a Markdown subset) in `text`, parsed by the core: shorter to write, but a second rich
  text language beside `runs:`. (c) Plain one-line text (section 12 as it was).
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q16. Rotated text** (reopens Q3 in part). (a) A text turns with its `rotate` and its groups'
  where the backend draws vectors, upright in a terminal; size stays px. A chart's vertical axis
  title needs it. (b) Upright everywhere, as Q3 (a) settled.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q17. Sprites.** (a) `clip`, `sheet`, `frame` and `sampling` on images, the `sprites` kind
  with its instance lists, and the picture cap counting distinct pictures (13.5). (b) Image shapes
  only: a shape and its leaves a sprite, so 2000 moving sprites meet the write budgets. (c) (a)
  with the instances in a published float buffer (SH17's buffers) in place of number lists: less
  parsing, but a program writes buffers, not keys.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q18. Speed targets.** (a) 13.4's: work counts asserted in tests, times recorded and not
  asserted, the 10,000-instance and 2000-sprite numbers held by `canvas_bench` and CV10. (b) Frame
  times asserted in CI, which vary with the runner and fail at random. (c) No targets until a game
  needs them.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q19. A game's clock and keys.** (a) The keys of 13.6, `on_tick:`'s event unchanged. (b)
  `on_tick:`'s event becomes `{kind: tick, index, time, dt}`, which breaks a document comparing it
  to `"tick"`. (c) Left to documents: count ticks, and follow `on_key:` to know what is held.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q20. Scripts that need shaping.** (a) Drawn unshaped, in logical order, and said so in the
  specification. (b) HarfBuzz shaping and the Unicode bidirectional algorithm in every backend,
  two new cvcpkg dependencies and a font per script.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**

### 13.8 Phases

These join section 11's, one PR each from master, with the same two-app rule.

**CV1b, the shape model for rich text and sprites** (GL-free; needs CV1). The leaves of 13.3 and
13.5, the `sprites` kind, the picture cap counted by picture, rich text's primitive (a paragraph's
runs, lines and rotation, laid out by `rich_text.h`), and the incremental builder of 13.4. Tests,
in `ariadne_canvas_geometry_test.cpp`: each new leaf's parse and its warnings; a paragraph's lines
at three widths, matching a `text:`'s; a link hit by its run; a sprite hit by its index; a shape
whose transform alone changed re-placed with no vertex built again (a counter); goldens for a sheet
with `clip`, frames and `nearest`. `canvas_bench`, an executable that prints each case's work and
time: 4096 still shapes, 2000 moved shapes, a 10,000-instance batch, a 1000-run paragraph.
`fuzz_canvas_list` seeds the new leaves.

*As built (CV1b, 2026-12-20).* A text's `runs` and the number lists (`points`, `at`, `frames`,
`angles`, `scales`, `alphas`) are read as a value or as a list's elements, state-set-tree's form
(the node's own value, its count, is then ignored); a list ends at its first missing element.
`read_canvas_shape` hands a list over as the dotted leaves `parse_canvas_shape` reads
(`runs.0.text`, `at.3`), so the two read the same, which `fuzz_canvas_list` checks. A paragraph is
measured by `CanvasBuildOptions::measure_styled` (text, size, style) where given, else by
`measure`; a line is `line_height` times its largest size tall, and its pieces sit on one
baseline 0.8 of that size below its half-leading. `CanvasText` carries its pieces, its box from
its anchor, its links with their tooltips (the href where a run has none) and its angle, which
`canvas_prims_in_box` turns into the box's px (a quarter turn in a `y_up` view reads upward).
`canvas_hit` hits a text by the paragraph its build laid out, so its options are now only the
build's; CV1's test that hit a text with another measure builds with that measure. A missing or
empty `at` is a batch of none, drawn as nothing and without a warning, where 13.5 said required:
a program empties a batch so. A clip is held to its picture; a frame past the cells, or below 0,
wraps. The rasterizer samples the nearest texel whatever `sampling` says, and never one outside
the part drawn, so a sheet's cells do not bleed. The picture cap counts distinct `src` names,
images' and batches' together.

The incremental builder is `CanvasBuilder`, an object its caller owns (CV2 keeps one a drawn
canvas on the Runtime), with `CanvasBuildStats` its counts. Every build, `build_canvas`'s too,
makes each shape in its own units and places it, fills and outlined strokes triangulated in the
shape's units (an affine map keeps triangles triangles), and every CV1 golden is unchanged. A
kept shape, by name, is placed when its drawing (every leaf but `transform`, `parent`, `z`, `hit`
and `tip`), its resolved opacity and visibility are as last time and, for a flattened kind, its
scale is within 2 of the one it was flattened at; a change of the text size, the text colour or
`y_up` clears what it keeps. `canvas_bench` on the workstation (Windows 11, MSVC Release, median
of 100 frames): 4096 still shapes 45 ms built, 9.7 ms placed; 2000 moved shapes 4.6 ms; the
10,000-instance batch 0.78 ms a frame (the write 0.01, the read 0.35, the build 0.35, into px
0.08), under 13.4's 1 ms; the 1000-run paragraph 0.28 ms. Placing an unchanged list is mostly
copying into a fresh `CanvasGeometry`; CV2 does not build an unchanged canvas at all (4.1).

**CV2 to CV6** as section 11, with these additions. CV2 reads the new leaves and keeps the clock
and keys of 13.6. CV3 draws a shape's runs as cells. CV4 batches draws by picture, samples per
draw, turns rotated texts, and records `canvas_bench` and a 2000-sprite frame time in ImGui and in
the browser.

**CV8, the chart widgets on the canvas** (needs CV2, CV3 and CV4; Q13, Q14). One PR a step: CV8a
`plot:` and `chart:`, CV8b `heatmap:`, CV8c `tf_editor:`. Each moves the widget's drawing into
its core's primitive builder and retires its ImGui file and backend call. Its present tests pass
unchanged; its ImGui goldens are regenerated, before and after shown in the PR; its terminal form
becomes the picture, its text form stays. CV8a supersedes CV7's first item.

*As built, CV8a (2026-12-25).* `chart_draw.cpp` holds `Backend::chart` and `Backend::plot_lines`.
Each lays its widget out in px for the box the backend gives it and builds it with `build_canvas`,
then calls `Backend::canvas`. The backend asks for the prims through `CanvasSpec::prims_for` once it
knows the box and the pointer, so hovering draws in the same frame. Two fields make a fixed widget's
box: `line_width` (the line's width, as a slider's) and `label_beside` (ImGui puts the label after
it, as a plot always had it). `text_form` is the widget's text form, which `Backend::canvas`'s
default prints (a terminal without colour, a backend with no canvas): the text chart and sparkline
exactly as before. The colours come from `Backend::ui_rgba` (ImGui: its style's, and the look's `c0`
to `c7` for the series; a terminal: its own text and greys), so a theme colours a chart and a
series' own colour still wins; a plot's line from `plot_rgba` (ImGui: its style's `PlotLines`, which
a look sets from `c0` and `default` leaves as it was; a terminal: `c0`); the rounding from
`control_rounding`. ImGui frames a plot as its other controls (a look's `control_border`) and puts
its label on their line. A chart's drawing is kept until its data, box, look, font
(`canvas_text_probe`) or shown series change; the pointer's crosshair and readout are added on top,
each series in the readout beside its swatch and in the text's colour, since a slot's is chosen for
a line and reads too faintly as text; a readout the box has no room for is the backend's tooltip
instead. ImGui's fade of a disabled widget is not applied to these pictures. A top legend is a
canvas of its own above the chart's, and a click on it hides the series in the same frame.
`chart_imgui.cpp`, `ImGuiBackend::chart`, `ImGuiBackend::plot_lines` and `m_chartHidden` are gone.
The two backend calls stay virtual, as seams for tests, and no backend overrides them. The hidden
series live on the Runtime (never swept, so a closed window's chart keeps them). A curve keeps at
most four points a px column, a band's edges the same, and a points series the dots that do not
overlap, so a dense series stays within the builder's caps. A terminal keeps a stroke wider than a
hairline at its share of the raster. The three FTXUI text-chart tests now ask for Mono; their
expected lines are unchanged. The golden `charts.ari` shows both widgets before and after.

*As built, CV8b (2026-12-25).* `heatmap_draw.cpp` holds `Backend::heatmap`. It lays the heatmap out
in px where the backend has pixels (the numbers `heatmap_imgui.cpp` used), or on whole terminal
cells where `capabilities().terminal` is set (the numbers the FTXUI grid used: a cell as wide as
the widest text, 2 to 8 columns, a column apart with a gap; a row label cut at 32 columns), and
calls `Backend::canvas`. Its texts in a terminal are `CanvasText`s built straight on the cells, so
a picked cell's underline spans its spaces. `CanvasFill::edge` (`CanvasEdge`) is new. `Hard`:
ImGui draws the triangles alone, unantialiased, each px the fill's or not by its centre, as
`AddRectFilled` drew the heatmap's cells and bar, so they are sharp at any UI scale and cells that
touch leave no seam; the hovered outline is `Hard` too, so its four pieces show no notch where they
meet. `Smooth`: ImGui fills each contour as it fills a convex polygon (`AddConvexPolyFilled`,
antialiased half a px either side of the edge), as `AddTriangleFilled` and `AddRect` drew the marks
and the picked outline. A shape's fills keep `Line`, their edge a one-px line
along each contour. Three
`CanvasSpec` fields are new: `focusable` (the canvas takes focus and the arrows, Enter and Space,
reported on `CanvasEvent::key`; FTXUI and tvision read them, ImGui ignores it), `bleed` (px the
ImGui clip grows by, so the picked cell's ring can reach past the grid's edge) and `solid_cells`
(the canvas is laid out on whole cells: a terminal draws it as cells whatever its graphics, a cell
of one colour a space on it, not `▀`, and lets it be 4096 cells wide and tall, not 1024, so a
256-column heatmap of wide texts fits; per canvas, since other canvases' tests pin `▀`). Each of
its fills in a terminal is a run of one colour along a row, so the rasterizer's work, a fill's box,
stays small on a big grid. `text_style::underline` is new, for the picked cell. A text on a cell
smaller than a line is drawn as tall as the cell (the ImGui drawing clipped it to the cell). The
core keeps the drawing in `HeatmapCache` (`HeatmapDraw`, one for each bind and label) until the
cells are read again or the look, sizes, legend, focus or the keyboard's or the picked cell
change; where the backend has pixels the hovered cell's outline is added on top. The canvas's
warning is warned once. `heatmap_imgui.cpp`, `ImGuiBackend::heatmap` and `FtxuiBackend::heatmap`
are gone; `Backend::heatmap` stays virtual, as a seam for tests. Without colour a terminal prints
the text grid, which takes no pointer or keys (the FTXUI grid took them in monochrome too). The
pixel layout rounds the row labels' and stops' widths up to whole document px, as `CalcTextSize`
did in screen px, and draws the stops' ticks half a px in, as `AddLine` did: at a UI scale of 1 the
cells, marks, bar, ticks and outlines are the pixels ImGui drew. At another scale the grid may
start a little off where ImGui put it: later by less than a document px (the widths are rounded in
document px, before the scale) plus less than a screen px (ImGui truncated its inner spacing to
whole px), or earlier by less than a screen px; its cells are still whole px. The hovered outline
is a document px wide, so it grows with the UI scale, where ImGui drew it a screen px wide. Small
differences from before: ImGui's disabled fade is not applied to the picture; a column label longer
than its cell is cut at a whole character, where ImGui clipped it mid-glyph; a text sits within a px
of where ImGui put it, some a px higher (the canvas's baseline is 0.8 em down, the font's ascent a
little more); and the picked outline's outer corners are a shade brighter (its sides overlap
there). The golden `heatmap.ari` shows it before and after. In a terminal a cell with no value is
in the terminal's own colours, dimmed, and inverted for the keyboard's cell (`text_style::dim` and
`inverse`), so both show on a light terminal and on one of 16 colours.

CV8b also corrects CV8a in a terminal: the cursor, the markers and the pointer's crosshair of a
`chart:`, and a `plot:`'s crosshair, were a fixed white, which a light terminal does not show. They
are texts in the terminal's own colour now, as the text chart's lines are: a column of `│` (`╎` an
elbow's, `┊` a plateau's or a note's; `|`, `:` and `.` in ASCII), the cursor's with `▼` (`v`) on the
first row no marker's label takes, all but the cursor and the best marker dimmed (tvision has no
dim). `text_style::own` gives such a text its cells, whatever the picture drew there and whatever
the terminal's graphics, so a curve has a gap a cell wide where a rule crosses it; the points the
pointer marks and its readout show through. In one column the cursor goes before the best marker,
that before the others, and the crosshair last. ImGui and the browser draw what they did.

*As built, CV8c (2026-12-26).* `tf_editor_draw.cpp` holds `Backend::tf_editor`. It draws the editor
on three canvases: the zoom strip with the label above it, the editor's canvas (`height:`, 160 px by
default) inside the right-click menu's area, and an axis line under it. The spectrum's legend, the
overlay status and the information table (its rows no longer striped) follow. The canvas stays the
backend's last item (`begin_trailer` and `end_trailer`, new), so a document's tooltip, `on_click`
and `on_hover` after the editor attach to it. The drawing is the old ImGui editor's, ported call by
call: rectangles are `Hard`, outlines are rings of four rectangles, lines are strokes cut to the
canvas, and the ramp's segments are gradient rectangles. The handles overhang the canvas by `bleed`.
The ramp, histogram and overlays are cut at the box (`CanvasPrim::clip_to_box`, new), as ImGui's
clip rect cut them, since a line's width and antialiasing reach past the edge its centre is cut at.

The pointer goes through `tf::hit_test` and `tf::gesture` as before, on one layout for both
canvases. ImGui hands `prims_for` the frame's press, drag, release and key (`CanvasEvent::input`),
so a drag draws in the frame it moves; a terminal's event is applied once the call returns. New on
the canvas:
- `CanvasEvent::clicks`: 2 is a double-click (ImGui's own count; a terminal's second press on the
  same cell within half a second);
- `CanvasEvent::held`: the press that began on the canvas goes on, so a drag lost while the editor
  was hidden is released;
- `CanvasSpec::hover_keys`: Delete and Backspace with the pointer over the canvas, while its window
  has the focus (or the main view, for a canvas in no window). A key typed for another window, or
  for the application in front (SH20), is not the editor's though the pointer rests on it; before
  CV8c it deleted the selected node. The editor asks for them only while a node is selected, since a
  terminal takes the key it is given.

New backend calls, each with a default that draws nothing or falls back:
- `begin_popup`, `end_popup` and `close_popup` (`Capabilities::popups`);
- `color_picker`: ImGui's `ColorPicker4`, the original colour beside the new one;
- `begin_tooltip`, `end_tooltip` and `swatch`;
- `same_line`;
- `ui_seconds` and `hover_delay`: ImGui's clock and delays (a terminal's: the steady clock).

The editor's state between frames (`TfEditorDraw`: its gesture, selection, menu, dialogs and kept
drawings) lives in its `TfEditorCache`, one for each place in the tree its key is drawn at. Each
place gets a slot when it is first drawn and keeps it; the second and later places push it as an
id, so hiding one editor changes no other's ids. A place no frame drew for 300 frames is
forgotten, like a chart's or a heatmap's cache. The strip's bar tip is given right after the strip,
while the strip is the backend's last item, so a terminal shows it over the strip.

In a terminal with colour the picture is laid on cells, and a handle is grabbed half a cell farther
(`tf::layout::grab_x` and `grab_y`). The menu offers what needs no dialog. The core composes the
old rows of sliders, pickers and buttons under the picture (`TfEdit::rows`), so the keyboard
reaches every node. Without colour, and on a backend that draws no canvas, the whole editor is
composed as before.

`tf_editor_imgui.cpp`, `ImGuiBackend::tf_editor` and its sessions are gone; `Backend::tf_editor`
stays virtual, as a seam for tests. ImGui fills a `Hard` rectangle with four vertices, as
`AddRectFilled` does; the canvas, chart and heatmap goldens are unchanged by it. The golden
`tf_editor.ari` shows two editors, one with every overlay, before and after. The canvases match
but for a few antialiased px where a handle's outline or a curve crosses another. Two things
differ: the axis numbers and the legend's names sit a px higher (CV8b's baseline), and the
information table's columns fit their contents, where ImGui stretched them to the window.

Small differences from before:
- a menu or dialog edit shows a frame later;
- the strip's ramp lags a frame while a colour bar is dragged;
- ImGui's disabled fade is not applied;
- the file dialog's field is the default width.

**CV9, rich text on every backend** (needs nothing; Q20). The four items of 13.3's first list.

*As built, CV9a (2026-12-20): items 1 to 3; CV9b has item 4 and the ImGui golden.*

- Item 1: tvision already drew runs. Its window bodies are the FTXUI backend's hosted cells, which
  carry bold, italic, underline and the code background, and its links took Tab and Enter
  (`AriadneFtxuiHosted.RichTextStylesItsCellsAndItsLinksTakeTheKeys`). What it lacked was
  clusters: a cell now holds one, and tvision draws it within the cells the layout gave it
  (`TDrawBuffer::moveStr`'s width). Otherwise a cluster that tvision measures wider (emoji joined
  by ZWJ: six cells by code point) or one longer than its 15-byte cell would shift the rest of the
  row.
- FTXUI printed some clusters wrong. `Screen::ToString`, what a terminal is sent, skips the
  cell after a glyph only when FTXUI's own, older tables make it exactly 2 wide. So it printed a
  space after a ZWJ family (8 wide to FTXUI) or a heart with its emoji selector (1), and a letter
  with a stray ZWJ after it (2) hid the next character. The draw now spreads such a cluster's
  code points over its cells, so that only its bytes are printed (`ftxui_cells`), and
  `render_window` joins them again for tvision.
- Item 2: `src/ari/tests/rich_text_conformance.ari`, with two goldens:
  - FTXUI's `ari snapshot` of it after a click on a link, compared whole
    (`ari_rich_text_conformance`, a new GOLDEN mode of `run_snapshot.cmake`);
  - tvision's window cells with their styles, then its links by Tab and Enter
    (`AriadneTvision.RichTextConformance`).

  `ari snapshot` lays out with FTXUI whatever `--backend` says, and the tvision desktop needs a
  terminal, so tvision's golden is its hosted cells, what its `ContentView` blits. A tmux run of
  the document on Linux (`run_in_tmux_test.sh`) would check the last step, tvision's own drawing;
  it is not in CV9a.
- Item 3: `cvc::text` gains `next_grapheme`, `prev_grapheme`, `grapheme_width`, `joins_previous`
  and `to_valid_utf8`.
  - Its tables are generated from Unicode 17 (`tools/unicode/gen_text_tables.pl`, from Perl's own
    UCD, into `src/cvc/core/text_tables.inc`) in place of the curated ones.
  - The cluster splitter agreed with Perl's `\X` on 200,000 random strings drawn from every break
    class.
  - A cluster's terminal width is the sum of its characters', which is what a terminal that knows
    no clusters moves past, except an emoji sequence, which is 2.
  - In the layout, a cluster split between two runs belongs to the first, a lone `\r` breaks the
    line, and the ellipsis' cut-back finds a piece's clusters once (it was quadratic in
    zero-width ones).
  - `fuzz_rich_text` checks that the pieces are the runs' text in order, cut only between
    clusters.

*As built, CV9b (2026-12-20): item 4 and the ImGui golden.*

- The faces are the UI font's own family's files, found beside it by their usual names
  (`ImGuiOverlay::uiFontFace`): Arial's on Windows, DejaVu's, Liberation's or Noto's on Linux. A
  face is loaded with the UI font's fallbacks merged under it, so an emoji in a bold run is
  Twemoji's still. A style with no face of its own takes the nearest (bold italic: the bold face,
  slanted) and synthesizes the rest as before.
- The bundle gains no faces. Bundling DejaVu Sans Mono's would add about 840 KB to the browser
  builds' download, and the golden harness's pinned font stays Liberation Sans Regular alone.
  Liberation's faces beside it would redraw every golden with bold text. So the conformance
  document's ImGui golden shows the synthesized styles. `cvcgl_imgui_fonts` checks the face
  lookup with copies of the bundled font under a family's names.
- A character the face has no glyph for is a box as wide as ImGui's fallback glyph, which it
  measured. `RichTextEvent::missing_glyph` names the first, and the core warns of one once a
  document. A mark the font lacks is left out, where ImGui drew its fallback glyph. With the
  pinned font alone, the golden's CJK, emoji and Devanagari are boxes.
- ImGui draws glyph by glyph, with no shaping. The golden showed two results of that, both now
  fixed. Liberation Sans has a visible glyph for ZWJ, which ImGui drew between a family's emoji.
  And a decomposed é had its accent two pixels right of the e. `cvc::text` gains two generated
  tables. `default_ignorable` (Default_Ignorable_Code_Point) lists what is never drawn, whatever
  the font has. `compose` holds 961 canonical composition pairs, checked against Perl's NFC, so
  the composition exclusions stay out. A letter and the marks after it that compose are drawn as
  the composed character where the face has it.
- `cvcgl_ari_golden` draws documents from elsewhere in the tree (`kSharedDocuments`), so the
  conformance document has one source for every backend.

**CV10, a game** (needs CV1b, CV4, CV5 and CV6). Replaced 2026-12-25 by
[ARIADNE_CANVAS_CV10.md](ARIADNE_CANVAS_CV10.md): Tierwall, an original co-operative
brick-breaker for one to four players, one lane each, with input through the controller API and
multiplayer on the one-world model; it replaces `canvas_sparks.ari`. CV10's bar stays: measured at
60 frames a second in ImGui and the browser, in process and as a sandboxed copy within the gate's
2000 writes a frame, with the frame times and the reference machines in the PR. What the
measurements show decides whether a faster path for `on_tick:` (Q17 (c)'s buffers, or vector
verbs) is designed next.

---

## Appendix A. Draft specification text

For ARIADNE_SPEC.md, moved by CV2 (A.1, A.2) and CV5 (A.3), adjusted to what each builds.

### A.1 §10.3, after `heatmap:`

> #### `canvas:`
>
> **Schema:** `$defs/w_canvas`.
>
> A drawing of the shapes in the subtree at `bind:`, in a box of its own, with the pointer reported
> in the drawing's own units and the shape under it.
>
> - **The shapes** are the children of `<bind>.shapes`, one each, named; a shape's fields are its
>   leaves. `kind` is `rect` (`x`, `y`, `w`, `h`, `r`), `circle` (`cx`, `cy`, `r`), `ellipse`
>   (`cx`, `cy`, `rx`, `ry`), `line` (`x1`, `y1`, `x2`, `y2`), `polyline` or `polygon` (`points`,
>   comma-separated x, y pairs), `path` (`d`, SVG path data), `text` (`x`, `y`, `text`, `size` in
>   px, `anchor` `start`, `middle` or `end`, `baseline` `top`, `middle` or `bottom`), `image`
>   (`x`, `y`, `w`, `h`, `src` and `auth` as `image:`'s, `fit` `contain`, `cover` or `fill`) or
>   `group`. A shape belongs to the group its `parent` names.
> - **Every shape** takes `fill` (a colour, `none`, or `linear-gradient(<angle>deg, <colour>
>   [<at>%], ...)` with two to 16 colours over its bounding box), `stroke`, `width` (canvas units,
>   `0` a hairline), `dash`, `cap`, `join`, `rule` (`nonzero`, `evenodd`), `opacity`, `z`,
>   `visible`, `hit` (`auto`, `box`, `none`; on a group also `whole`), `tip`, and a transform:
>   `matrix`, then `scale` and `rotate` (degrees) about `origin`, then `translate`. A group's
>   transform, `opacity`, `visible` and `hit: none` apply to its members. A colour is one of
>   §10.2's forms, or `#rrggbbaa`, or `r,g,b,a`. A closed shape with neither `fill` nor `stroke`
>   is filled, and an open one with no `stroke` stroked, in the text colour. A leaf the reader
>   does not know is the document's own, and is ignored without a warning.
> - **Order.** Top-level shapes by `z`, then by name (a whole number as a number, first), each
>   group's members after the group's place, sorted the same way. A `parent` that names no group,
>   a loop, or a chain deeper than 16 leaves the shape out.
> - **Units.** `view:` (`[x, y, w, h]`, or a key or an expression read each frame giving
>   `"x,y,w,h"`; the box in px by default) is what the box shows, mapped by `fit:` (`contain`, the
>   default; `cover`; `fill`); `y_up: true` makes y grow upward. A text is drawn upright at its
>   size in px: only its anchor moves with `view:` and the transforms.
> - **`size:`** is `[W, H]` px or a width (`[320, 240]` by default); `fill:` makes it fill its
>   window's room as a viewport's does. `background:` (§10.2) draws behind the shapes.
> - **It reads** the subtree again only where it was written since the last frame it was drawn,
>   and every frame while a shape follows a link. It keeps no copy of the shapes beyond the
>   geometry it draws, and writes nothing under `bind:`.
> - **The pointer.** Its handlers' `event` adds `cx` and `cy` (the pointer in canvas units),
>   `dcx` and `dcy` (the drag), `shape` (the topmost shape under the pointer, by its fill, its
>   stroke within half its width or 3 px, whichever is more, a text's box or a picture's quad,
>   named as the outermost group around it with `hit: whole` when there is one; for a drag the
>   shape it began on; `""` for none), `lx` and `ly` (in that shape's own units) and `parents`
>   (its groups, innermost first). `pick:` on a click writes `<pick>.x`, `<pick>.y`, then the
>   shape's name (`""` off every shape) to `<pick>`, then queues `on:`; without `pick:`, `on:`
>   never runs. `pointer:` keeps `<pointer>` (the shape), `.x` and `.y` while the pointer is over
>   it, and empties them when it leaves. Its `tooltip:` fills in `{shape}`, `{cx}`, `{cy}` and
>   `{tip}`; without one, the hovered shape's `tip` (else its group's) is the tooltip.
> - `status:` names a key kept `loading`, `ready` or `failed` for its pictures, with the reason
>   at `<key>.error`.
> - **Limits.** 4096 shapes, 16384 points or path commands a shape, 262144 vertices after
>   flattening, 1024 bytes a text, 64 pictures, numbers finite and at most 10⁹ in size; past one,
>   the rest is left out, and the reader warns once.
> - No `bind:` warns, and the widget draws a text saying so. A `fit:`, `terminal:` or `view:` not
>   known warns, and the default applies. A leaf that does not parse warns once and takes its
>   default; a geometry leaf that does not parse leaves its shape out.
> - `terminal:` is `picture` (the default) or `text`. Without a canvas of its own, the backend
>   draws a picture of it where it shows pictures, its texts as text, and otherwise shows the
>   label, `canvas WxH, N shapes`, then a line per shape with a `tip` or a `text`, at most 32;
>   with a handler or `pick:`, each line picks its shape.
>
> **Guide:** §4.

### A.2 §10.2 and §10.5, additions

- `repeat:`'s list of keys `{i}` and `{key}` reach: add "a canvas's `pick:`, `pointer:`,
  `status:` and `view:`".
- *The pointer handlers*: add "A canvas's carry its own fields as well (`canvas:`)."
- `context_menu:`: add `canvas` to the types it is read on, and "over a canvas, `shape`, `cx` and
  `cy`" to its `event`'s fields (`on` is `canvas`).
- `background:`: add the canvas to the types it is read on ("a canvas's fills its box, under its
  shapes").
- §10.5 *What a reader MUST do*: "a canvas as a picture where the backend shows pictures, else as
  text" joins the forms made of what a backend has.

### A.3 §8.4 `main_window:`, amended (CV5; CV6 for the last sentence)

> ... `show:` is `scene` (the default), `image`, `video`, `color`, `gradient` or `canvas`. ... A
> canvas takes `canvas: {bind, view, fit, y_up}` as leaves and, in the block only, the handlers,
> `pick:`, `pointer:`, `on:` and `tooltip:` of a `canvas:` widget (§10.3), run in the document's
> scope with its `event`; pointer events over no window reach it. A reader MUST refuse a `shares:`
> entry at or above `canvas.bind`, as it refuses one at or above `override`. ... Only the
> outermost document's counts: a fragment's warns and is ignored, except a fragment's `show:
> canvas`, which is what the main view shows while that application is in front (`front:`).

---

## Appendix B. Schema notes

For `src/cvc/ariadne/schema/ari.v1.schema.json`, moved by CV2 and CV5.

- **`$defs/w_canvas`** (CV2): a closed object, `allOf: [widget_common]`, with `canvas` (`label`),
  `bind` (`string`), `size` (a number above 0, or an array of two numbers above 0),
  `fill` (`flag`, or a share as `type: viewport`'s), `view` (an array of four numbers, the last
  two above 0, or a `string`: a key or an expression), `fit` (`enum: [contain, cover, fill]`),
  `y_up` (`flag`, or a `string`), `background` (`$ref: background`), `pick`, `pointer`, `status`
  (`string`), `terminal` (`enum: [picture, text]`), `on` (`program`), `context_menu`
  (`$ref: context_menu`, which `w_heatmap` does not take), and the shared `patternProperties`
  (`id`, `type`, `title`, `label`, `widget`, `tab`, the predicates, `tooltip`, `autofocus`,
  `repeat`, the pointer handlers, `hover`, `^x-`) as `w_heatmap` lists them.
- **The widget dispatch** (`$defs/widget_map`): `canvas` joins the `type:` chain
  (`{"if": {"properties": {"type": {"const": "canvas"}}}, "then": {"$ref": "#/$defs/w_canvas"}}`),
  the built-in types' enum, and the short form's chain (`{"if": {"required": ["canvas"]}, ...}`,
  after `heatmap`'s), in `kBuiltinWidgetTypes`' order.
- **`$defs/background`** and **`$defs/context_menu`** need no change: they are referenced from
  `w_canvas`.
- **`$defs/main_window`** (CV5): `show`'s enum gains `canvas`; a property `canvas`, a closed
  object with `bind` (`string`), `view`, `fit`, `y_up` (as `w_canvas`'s), `pick`, `pointer`
  (`string`), `on`, `tooltip` and the pointer handlers (`program`).
- **The display list is not checked by the schema.** It is state, written by `state:` (whose
  `$defs/state_tree` stays open) or by programs, so the reader's own checks (4.4, the warnings in
  A.1) are its check. A `$defs/canvas_shape` for `lint:` to apply to a `state:` seed under a
  canvas's bind is possible later; it is not part of CV2.
- **`$defs/document/properties/requires`** needs no change: `canvas` is a widget type name.

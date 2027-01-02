# Ariadne — the cvcGL UI & scene DSL (Scoping Spec v0.14, for iteration)

Status: **SUBSTANTIALLY LANDED (2026-10). Verify any feature in the code, not this spec — it lags the tree.** Implemented: the `state_exec` engine, widget/layout model, reactive + action lanes, composition/URI, the scene-graph core, the streamed-source zero-copy contract + clipping, Unicode, and the backend-core split + AppRuntime refactor. Also landed despite still reading as open/planned in sections below — `input_text`/`input_int` (§3.5/§6, `loader.cpp`, #636), `RenderView`/`VisibilityMask` (§9.5, `src/cvcGL/RenderView.cpp`), the light scene node (§9.1, `LightNode.cpp`), clipboard (§17.8, `Clipboard*.{cpp,mm}`), `state_exec` async-scheduler parity (§7.1/§7.7, `receive_message`/`sleep`/`yield_frame`), JSON-Schema validator integration (§15), the **tvision** terminal backend (§16.4), the **EGL golden-image harness** (§16.6), and geometry LOD. **Genuinely remaining (verify per-item):** TF editor + `data()`-channel authoring (§10), `state_exec` program modularity `(include/load "uri")` (§19), the full YAML-free s-expr `.ari` *document* dialect (§18), the formal draft-2020-12 JSON Schema + `ari validate` CLI (§15), HTTP response-cache LRU (§13.9), pycvc URI handlers (§14.2), and the activity components, `processes` and `downloads` (§20, planned 2026-11-19). The version history and per-section status below are kept for provenance but are **not** authoritative; see `ARIADNE_CONFERENCE_ROADMAP.md` §13.

Grounded in a full survey of
the ImGui infrastructure (`ImGuiOverlay`, `ImGuiBinding`, `SceneRenderer`,
`RenderView`, `Settings`, `StageLighting`), all 14 cvcGL examples, and the
`cvc::state_exec` subsystem — all on `origin/master` (`4fb4e1198`). **Ariadne** is a
YAML description of the nested ImGui widget tree *and* the VTK scene it overlays —
composable, reusable-with-args, with expressions and actions expressed in `state_exec`
— that can express the existing demo UIs. This document is the thing we iterate on
before writing a loader.

## The name — Ariadne

In the myth, **Daedalus** built the Labyrinth — a structure so intricate its own maker
could barely escape it. **Ariadne** gave Theseus a ball of thread (the *clew*, or *mitos*):
one continuous line, fixed at the door, that let him enter the maze, reach its centre, and
**retrace his path back out**. The thread didn't simplify the Labyrinth; it made it
*navigable*.

cvcGL, VTK, the scene graph, `state_exec`, ImGui — these are the Labyrinth: powerful,
intricate machinery. **Ariadne is the thread.** One continuous declarative document,
anchored at the root, that threads through the widget tree, the scene graph, and the state
tree, and — because every binding is two-way — always lets you *retrace* to the state that
produced any view. The metaphor runs deep, and each layer earns it:

- **The thread is a single line through a nested space** — exactly one document describing
  the whole app's tree of trees.
- **Following and retracing** — the two-way `state_exec` bindings: the state tree is the map,
  and any UI state can be traced back to the value that produced it.
- **The thread as `mitos`** — a literal *thread* of execution: each `on:` handler is a
  resident `state_exec` process, a thread you spin off and follow (§7.1).
- **Ariadne's crown** — after the Labyrinth she was given a crown set among the stars as
  *Corona Borealis*, a real constellation: the overlay that crowns the rendered scene, and a
  quiet nod to the scientific-instrument lineage of the name.

**Conventions this establishes:**

- **File extension `.ari`** — an Ariadne document (YAML syntax). Shortened to **"Ari"** in
  conversation. `ari run city.ari`.
- **C++ namespace `cvc::ariadne`** *(core)* **+ `cvc::gl` backend** — as of **v0.15 (§16)** the
  Ariadne **core is pure libcvc** (`cvc::ariadne`: the `Widget` tree, `Runtime`, reconcile, direct
  `cvc::state` binding, `state_exec`, validation, `load:`/URI — no VTK/ImGui), and **cvcGL provides
  the reference `Backend`** (`cvc::gl::ImGuiBackend`, ImGui-over-VTK) plus a possible pure-terminal
  backend for headless use. It builds on `cvc::state_exec` (the executor + URI resolver) and
  `cvc::net` (HTTP). *(P0 slice 0 landed under `cvc::gl::ariadne`; §16.1 is the module move back to
  `cvc::ariadne` — done while the code is small, to avoid the un-coupling debt.)*
- The loader/CLI is **`ari`**.

*(Naming is settled; the sections below still say "the DSL"/"the loader" in places — read
those as Ariadne / the `ari` loader.)*

> **v0.16 — Unicode / UTF-8 text (§17), a v1 deliverable.** Flags that libcvc has **no text-encoding
> contract and no display-width awareness**, and the reference ImGui backend ships an **ASCII-only
> font** (`AddFontDefaultVector()`) — so non-ASCII (accented Latin, CJK, emoji) renders wrong, and
> *differently* per backend. §17 sets the contract (**UTF-8 everywhere** in libcvc/pycvc), a core
> `cvc::text` codepoint + `wcwidth`-style **display-width** utility (the one place byte-vs-column truth
> lives, shared by every backend), the per-backend rendering duties (ImGui font coverage; FTXUI/ncursesw
> already measure width), codepoint-aware editing, and the pycvc SWIG-`std::string` UTF-8 audit — phased
> so each step is independently useful. Also landed since v0.15: the **FTXUI terminal backend** proving
> the seam (§16.4), the **.ari loader** with the **meta/min_libcvc gate** + **Layer-2 JSON-Schema
> validation** (§15), and the four cvcpkg recipes (ftxui/tvision/nlohmann-json/json-schema-validator).
>
> **v0.15 — Backend architecture (§16).** Splits Ariadne into a **context-agnostic core in pure
> libcvc (`cvc::ariadne`)** and a **pluggable `Backend`** (the "arbitrary UI handler"); **cvcGL
> becomes one backend** (ImGui-over-VTK) and a **pure-terminal backend** becomes possible. Adds
> **first-class GLSL** in `.ari` — scene-node shaders + a `shader_canvas` widget, both **capability-
> gated** and degrading on non-GL backends (§16.3). **Generalizes the root window** (§16.2): the
> *backend* owns/provides the root surface (guest mode: VTK/Qt host it; host mode: a fullscreen TUI
> owns the screen), Ariadne's root *widget* maps onto it — **superseding §1's "root = VTK canvas".**
> Terminal-lib feasibility (§16.4): **FTXUI** the clean, zero-dep, wasm-capable **default**;
> **tvision** an optional native-desktop-metaphor second backend behind legal + terminfo blockers;
> **notcurses** off the roadmap. The **module move is done** (P0 slice 0 → `cvc::ariadne` core +
> `cvc::gl::ImGuiBackend`, §16.1) so the loader/`state_exec`/validation are never written against
> the GL types. **Scope decided (§16.5): both terminal backends are v1 goals — FTXUI *and*
> tvision.** Follow-ons: the C++20 floor is **already satisfied** (libcvc floors at C++20; now made
> firm); tvision's Borland-licensing risk is **accepted with a feature-flag escape** (`CVC_ARIADNE_TVISION`);
> a hermetic ncursesw+terminfo closure remains in-scope work.

> **v0.4:** the scene graph (§9) now makes **`RenderView` + `VisibilityMask` first-class
> from the start** — each view renders a *masked and restyled subset* of one authored scene
> (§9.5), the loader compiling one ownership-tree declaration into both the state tree and a
> generated traversal graph (a bridge, adopted in stages C→B→A). New **§10 Transfer
> functions**: control nodes *or* a raw table, on the `data()` typed channel, 1D wired with
> the nD (2D/3D) shape reserved per the volrover3 roadmap, and a ColorTable2-derived
> `tf_editor` widget. (v0.3 folded in decisions Q1/Q2/Q4 at §4.3/§4.7/§4.8; the minimap is a
> `view_embed`, §9.6.)
>
> **v0.5** resolves the §9.5 details: overrides lower to **duplicated masked branches** (robust,
> no engine change), **last-wins** precedence with `mode: replace|merge`, **dynamic masks** via
> `state_exec` expressions, and **dirty-propagated** incremental regen.
>
> **v0.14** extends sizing (§3.0.3b): **percentage sizes** (`"50%"` of the parent rect, Ari computes px),
> **fixed-or-percent tracks** (`col_widths:`/`row_heights:`), **resizable splitters** (`layout.resizable`,
> default off — native `ImGuiTableFlags_Resizable` for columns, a manual splitter for rows, sizes persisted
> to `tree.<id>`), **cell borders** (`layout.borders` → `ImGuiTableFlags_Borders*` + `TableBorderLight/Strong`
> colors + drag highlight), and **border widths** (`frame.border` → the `*BorderSize` style vars). Track
> sizes may themselves be `state_exec` expressions.
>
> **v0.13** adds **document provenance** (§3.1a — a `meta:` block with a **mandatory `min_libcvc`** semver
> load gate that fires first; flags the stale `CVC_VERSION_STRING` bug to fix), a **formal `.ari` schema +
> `ari validate`** (§15 — a `$ref`-recursive JSON Schema for structure, three validation layers, the C++
> validator recipe gap, the string API `load:`/hot-reload uses), a **shared-memory ring `cvc::ipc::shm_ring`**
> (§9.9.12c — same-host zero-copy large-buffer channel; honest note that shm removes no copy for the ffmpeg
> *CLI* — it wins between our own processes / a sidecar), the **keyboard-routing update** (decision #6 landed
> on master — text entry native + wasm), and the **ImGui-docking answer** (§3.9.2 — buildable as a
> `v1.92.9-docking` drop-in but *not* needed for v1; multi-viewport breaks the single canvas, so docking =
> DockSpace-viewports-off, a later opt-in with zero `.ari` change).
>
> **v0.12** promotes the **root to a first-class widget** (§3.9): the VTK canvas carries a `layout:` — default
> `free` (the desktop metaphor: main menu + draggable sub-windows) or `horizontal`/`grid`/`stack` for a *tiled
> application*, chosen by one field (no ImGui docking in this build → tiling is loader-computed); movability
> defaults **by depth** (root children movable, deeper widgets laid-out). And it settles the **dynamic-DOM
> reconcile discipline** (§11.5): one between-frames commit boundary, edge-gated reloads (the render walk is a
> pure reader and can never trigger one — `cvc::state` has no generation counter, only `signals2`+MTime),
> id-keyed reconciliation preserving transient widget state, and the **"Ari browser"** (a shell that `load:`s
> `.ari` fragments from URIs with a state-held history stack).
>
> **v0.11** names the DSL **Ariadne** (see "The name" above): `.ari` documents, the `ari` loader/CLI,
> and the `cvc::gl::ariadne` C++ namespace (Ariadne is part of cvcGL), threaded through the doc. It also **settles the
> video-decode license boundary** (§9.9.12a/b) as **one RGBA-frame handler** with a per-platform/codec backend:
> *general codecs* → native **LGPL-decode `libav*` linked** (no boundary) / wasm **WebCodecs** (GPU, zero-GPL);
> *GPL/exotic codecs* → **Model 2** on both platforms — a native **ffmpeg subprocess** over a pipe (the *canonical*
> "separate process," which the wasm Worker merely mirrors). `dlopen` of a GPL build is *not* a firewall.
> *(This supersedes the v0.10 "behind a GPL `dlopen` boundary" note below.)*
>
> **v0.10** adds a **built-in C++ `http(s)` client** (§13.6 — `cvc::net` over the already-packaged
> libcurl+OpenSSL, LGPL-clean, wasm→`emscripten_fetch`; web loading needs no Python, which becomes an
> override); a **texture-streaming** path (§9.9.11-13 — the zero-copy pinned-RGBA channel, an ffmpeg
> **video** source behind a GPL `dlopen` boundary, and **render-to-texture** for the "scene-camera → mesh"
> case); and **corrects the zero-copy caveat** (§9.9.3a — an opt-in pinned vertex/color path mirroring the
> texture alias removes the CPU copies; only the VBO re-upload remains).
>
> **v0.9** resolves the **last open item** — the **streamed-source contract** (§9.9): build-once +
> pull-latest-snapshot + `updateVertices` on the render thread, a lock-free atomic-`shared_ptr` handoff
> that coalesces to latest (never a queue), fixed topology or async rebuild, and unification with
> `state://…?data` live sources — with the hard rule that a Python producer never runs on the render
> thread. **Every open question in the spec is now resolved.**
>
> **v0.8** adds a **uniform URI resource model** (§13) behind `load:`/`include:`/`source:` — schemes
> `file`/`http(s)`/`state`/custom via a pluggable registry, with `state://…?value|?data|?children` (live
> or snapshot) letting any of them point at a state node; a **pycvc API** (§14) to register Python
> callables as `state_exec` intrinsics (~already shipped as `Exec.register_fn`) and as URI handlers, with
> the GIL/thread/lifetime contract. It also fleshes out the layout engine (§3.0.3a), the `ui.docs`
> subtree lifecycle (§11.4), and the per-pid observability node (§7.8.6a). Two concrete blockers flagged:
> no temp-file helper and no `bytes` marshaling branch (both needed for binary URI handlers).
>
> **v0.7** unifies the widget model (§3.0 — *everything is a widget, a window is a widget with
> `frame:` chrome*, Qt `layout:`/`size:` semantics for a clean cvcQt port), pins down **where a
> loaded UI's data lives** in the state tree (§11, `ui.docs.<doc>.*`), **how handlers are scoped**
> (§7.8 — chroot is enforced by the `intrinsics_context`, `.`-separators, link-node cross-reach,
> no local uid ACL), and adds **`load:` sub-UI/sub-scene modularization** (§12). It also **fixes a
> path bug** (scene nodes are `<prefix>.graphics.root.children.<name>`, not `cvcgl.nodes.<name>`)
> and corrects the §4.8 `/`-escape to a loader construct.
>
> **v0.6** closes §7: `on:tick`/`on:key` = **resident awaiting processes** (§7.1), a **typed
> intent queue** (§7.2), stdlib-by-default with **reduced-env + per-handler `limits:`** sandboxing
> (§7.3, §7.7), **concrete tunable budgets** (§7.4), **dual error surfacing** (§7.5), and a new
> **`requires:` load-time capability preflight** (§7.6) so a UI that calls a missing intrinsic
> fails at load, not mid-handler. §7 also names the `state_exec` gaps the runtime must close
> (async resident-await port, the frame-aborting missing try/catch, the dead `max_memory` lever)
> — now sequenced in §8. Only the scene streamed-source contract stays open.

### Decisions locked (v0.2)

| # | Decision | Resolution |
|---|---|---|
| 1 | Loader host | **Both** — a C++ core in libcvc + a Python/pycvc_gl entry over the same tree |
| 2 | Non-state binding | **Promote all demo tunables to `cvc::state` paths**; `bind:` is uniformly a state path |
| 3 | Expression / action grammar | **`state_exec`** — expressions are `state_exec` programs; per-frame predicates run sync, actions run on the **async schedulable** executor; authorable as **s-expr *or* nested YAML** |
| 4 | Window-geometry persistence | **Runtime tree persistence LANDED (v0.2 override).** Window pos/size **and** resizable split-pane track sizes persist to `ui.docs.<doc>.tree.<id>.{geometry,tracks}` as a **two-way edge** — the walk seeds `SetNextWindowPos/Size` / pane heights from state before the backend opens the surface (`FirstUseEver`, never re-forced — §16.2) and writes the post-interaction values back after, so the state node is the authority next frame and the sizes survive a reconcile/reload (id-keyed, §11.5.3 rule 5; §11.4). The core owns all of it; the backend only seeds/reports (never touches `cvc::state`). **Still out of scope:** *cross-run* durable persistence (an explicit `save()` codec of `ui.docs.<doc>` — a `json()` dump captures only the `value()` channel, §13 `?data` caveat) |
| 5 | Escape hatches | **`custom:` opaque host nodes** |
| 6 | keyboard | **✅ Event path LANDED on master** — `ImGuiOverlay::intercept()` now translates VTK-interactor key events to ImGui (text entry, editing keys, Ctrl-shortcuts), native **and** wasm (`vtkWebAssemblyRenderWindowInteractor` → ImGui; `io.AddInputCharacter`). **⚠️ Correction (2026-10-10): this is the event _plumbing_ only — the `input_text`/`input_int` _widgets_ are NOT yet implemented** (there is no `ImGui::InputText`/`InputInt` call anywhere in `ImGuiBackend` or the tree). Keyboard events reach `on_key` handlers (§4.6), but no text-field widget consumes them yet. Residual once the widgets exist: the browser canvas must hold focus (`tabindex`) — a deploy detail, verify per deploy |

---

## 1. Reality that shapes the whole design

Facts about the existing code that the schema is built *around*, not against.

1. **The root is the VTK canvas, not an ImGui window.** `cvc::gl::SceneRenderer`
   owns the render window + interactor + named viewer; `ImGuiOverlay(SceneRenderer&)`
   attaches to it and draws *inside* VTK's `RenderEvent` framebuffer (so the UI
   shows up in offscreen/wasm captures too). The DSL "root" is the **overlay host**;
   its children are a menu bar, floating windows, corner overlays, and HUDs drawn
   *on top of* the scene. The root is always present; everything else is a child.
   > **⚠ v0.15 (§16.2) generalizes this.** The root is no longer *the VTK canvas* — it is
   > *the surface the active backend provides.* VTK-owns-the-`vtkRenderWindow` is the **guest-mode
   > reference case** (ImGui draws inside VTK's `RenderEvent` framebuffer); a fullscreen terminal
   > backend is **host mode** (it owns the screen). The rest of §1's ImGui-specific facts describe
   > the **cvcGL reference backend**, not Ariadne core.

2. **ImGui is immediate mode — there is no retained widget tree.** `ImGuiOverlay`
   stores **one** `std::function` draw callback that VTK re-invokes once per
   rendered frame between `NewFrame()` and `Render()`. So the DSL is parsed **once**
   into a tree, and the loader installs **one closure that walks that tree every
   frame**, re-emitting `ImGui::*` / `cvc::gl::ui::*` calls. Consequences: every
   value is re-read each frame (nothing is "set once"); IDs derive from
   label+position, so a unit included twice needs an injected `PushID`; hidden ≠
   collapsed ≠ disabled (three attributes); the walker owns `Begin`/`End` pairing.

3. **State-path binding already exists — and everything binds to it now (decision #2).**
   `ui::SliderDouble/SliderInt/Checkbox/MenuItem/Combo/Text` bind to a `cvc::state`
   string path, auto two-way, with the right commit policy (continuous sliders
   commit one write on `IsItemDeactivatedAfterEdit`; checkboxes/combos immediately;
   combos store option **text**). A `{bind: <path>}` needs no compiled variable. We
   promote the demo-local locals (`uiAgents`, `uiFog`, `followAgent`, …) into state
   so this is uniform.

4. **`state_exec` is homoiconic — the AST *is* a public value type (decision #3).**
   `cvc::state_exec` is a sandboxed Lisp on `cvc::state`. The parser produces
   `value_t` (`value_t parse(const std::string&)`, `parser.h:37`), and **every
   evaluator entry point takes `const value_t&` directly** (`create_state(const
   value_t&, env)`, `run(state, max_steps)→value_t`). `value_t` is a public
   `std::variant` (`types.h:75`, `using value_t = value_tag`) with public
   constructors and `make_list`/`make_dict`. **Therefore a nested-YAML expression
   and an s-expr string compile to the byte-identical program with no text
   round-trip** — this is the whole reason decision #3's dual surface is clean.

5. **Actions must be deferred, and `state_exec` gives us the machinery for free.**
   The draw callback runs mid-render, so side-effectful work (rebuild world, restart
   sim, add/remove nodes, reframe camera) must not happen inline. Every demo
   hand-rolls a `want*`-flag intent buffer today. `state_exec` replaces that with a
   long-lived **scheduler** (`int execute(const value_t&, opts)→pid`; `run(max_steps,
   max_time)→map<pid,exit>`; `pause/resume/kill/sleep`, `scheduler.h`) plus a set of
   **UI-action intrinsics that queue intents** the host drains before `tick()`.

Two more constraints on the widget set:

- **Composites already exist as single-token "includes"** — `ui::SceneMenuItems`,
  `ui::ScenePanel`, `ui::StageLightingPanel`, `ui::CameraMenuItems`.
- **`CVC_ENABLE_IMGUI=OFF`** makes the overlay inert (`enabled()==false`); the whole
  draw walk is skipped and the scene still renders. The `state_exec` scheduler + state
  tree keep running headless (so offscreen/wasm capture scripts still drive actions).

> **Grounding (verified in headers):** `parser.h` `parse`/`parse_all`;
> `stackless_evaluator.h` / `async_stackless_evaluator.h` `create_state(value_t)` +
> `run(state, max_steps)`; `scheduler.h` `execute_options{max_steps,max_time}`,
> `execute(value_t)→pid`, `step()`, `run()`; `intrinsics.h`
> `register_intrinsics(env, intrinsics_context*)`; `builtins.h`
> `register_fn(env, name, native_fn)`; `types.h` `native_fn =
> std::function<value_tag(std::span<const value_tag>)>`.

---

## 2. The closed vocabulary (from the demos, not invented)

**Leaf widgets (21).** `text` (formatted / caption / disabled header), `separator`
(+ `separator_text`), `checkbox`, `slider_int`, `slider_float`, `drag_float`,
`input_int`, `input_text` *(⚠️ not yet implemented as of 2026-10-10 — keyboard event plumbing landed native + wasm, but no `InputText` widget in the backend)*, `combo` (enum-as-text), `radio` / `radio_row` (a combo's keys, every option shown; landed), `button`, `small_button`,
`menu_item` (toggle / fire-once / radio), `collapsing_header`, `tree_node`,
`color_edit3`, `invisible_button` *(C++ escape)*, `custom_drawlist` *(C++ escape)*.
Plus three **modifiers that are attributes, not children**: `tooltip`, `same_line`,
`disabled_when`.

**Window archetypes (7)** — as of v0.7 these are **not** a privileged vocabulary; they are all
just **widget `type:` values + `frame:` variants** under the one widget model (§3.0):
`main_menu_bar` (`type: menubar`); `control_panel` (a `group` + title/collapse/drag/resize
chrome, seeded top-left); `library_own_window_panel` (a composite + close-box);
`dense_collapsing_panel` (sectioned, height-capped); `corner_overlay` (`type: overlay`,
`frame.placement: always`, no background); `minimap_pip` (`type: view_embed`, §9.6);
`vtk_text_hud` (`type: hud` — VTK actors, not ImGui).

**Action kinds (9).** `toggle_bool`, `set_param`, `raise_window`, `switch_scene`,
`sim_control`, `camera_preset`, `reset_regenerate`, `custom_interaction`,
`load_bundle`.

**Reusable units already recurring** (prime include candidates): five are backed by
`ui::` C++ helpers (`scene_menu`, `scene_panel`, `stage_lighting_panel`,
`camera_menu`, plus `fps_hud`/`text_hud`/`touch_gestures`); the rest are demo-local
(`nav_control_panel`, `minimap_pip`, `sim_controls_menu`, `view_menu`,
`instance_ring_controls`, `apply_restart_footer`) — the ones we'd promote into
parameterized YAML units.

---

## 3. The schema — structure

### 3.0 One widget model: everything is a widget; a window is a widget with chrome

**The Qt move (v0.7):** *everything is a widget, widgets embed widgets.* The earlier drafts
had four sibling buckets (`menubar`/`windows`/`overlays`/`huds`) and a separate "window
archetypes" vocabulary (§2). We collapse that to **one node type**. A "window" is not a kind
— it is any widget that carries `frame:` chrome and sits at a document root. This makes the
cvcQt ports (`ColorTable2`→`cvcQt::ColorTable`, the `.ui`-composed dialogs) drop in 1:1,
because a Qt `QWidget` tree *is* this tree.

**The base widget node** (one shape for windows and embedded children):

```yaml
- widget: transfer_editor        # `window:` is sugar: widget + a default frame: block
  type: group                    # container kind OR a leaf type (slider_int, combo, …)
  title: "Transfer Function"     # groupbox/window caption
  frame:                         # PRESENCE of this block ⇒ this widget is a floating window
    chrome: [title, move, resize, collapse, dock, close]   # omitted decorations → ImGui No* flags
    placement: first_use_ever    # first_use_ever | always | system  (§3.3)
    pos: [10, 30]
  layout:                        # how THIS widget arranges its children (§3.0.2)
    kind: vertical               # vertical | horizontal | grid | form | stack | free
    spacing: 6                   # Qt layout spacing (px)
    margins: [11, 11, 11, 11]    # Qt contentsMargins L,T,R,B
  size:                          # this widget's sizing within its PARENT's layout (§3.0.3)
    hint: [300, 0]               # QWidget::sizeHint; 0 = auto that axis
    min:  [200, 0]
    max:  [0, 0]                 # 0 = unbounded (QWIDGETSIZE_MAX)
    policy: [expanding, fixed]   # [horizontal, vertical] — Qt names 1:1
    stretch: 1                   # this item's stretch factor in the parent box/grid cell
  bind: ui.controls.open         # optional two-way state (open/checked/value per type)
  on: ...                        # actions (§4); on_click/on_drag/… (§4.6)
  visible_when: ...              # still an attribute, not a child (§3.5)
  children: [ ... ]              # ordered; each child is another widget node (recursion)
```

`window: X` is pure sugar for `widget: X` + a default `frame:`. There is exactly one schema;
the loader never branches on "is this a window."

**`type:` absorbs the old archetypes and buckets** — nothing is privileged:

| Old thing | Now |
|---|---|
| `main_menu_bar`, a `menu` | `type: menubar` / `type: menu` (containers laid out horizontally / as a popup) |
| `control_panel` / own-window panel / dense panel | `type: group` (or `panel`) + `frame:` chrome variants |
| `corner_overlay` | `type: overlay` (a widget with `frame.placement: always` + no background) |
| `minimap_pip` / `view_embed` (§9.6) | `type: view_embed` |
| `vtk_text_hud` (Fps/ScreenText) | `type: hud` (VTK actors, not ImGui — §3.0.4 caveat) |
| `tf_editor` (§10), `panel: scene`, `panel: stage_lighting` | `type: tf_editor` / `scene_panel` / … (composites) |
| the 21 leaf widgets | unchanged `type:` values (`slider_int`, `combo`, `button`, …) |

`include`/`repeat`/`custom` (§3.7–3.8) are **unchanged and purely additive**: an `include`
expands to a subtree of these nodes; `repeat` emits N sibling widgets per frame; a `custom`
node is a widget whose paint/`measure:` body is a host/`state_exec` closure (this is how a
hand-coded Qt widget like `ColorTable` — a `QFrame` overriding `sizeHint()` — ports).

#### 3.0.2 `layout:` — Qt layout classes, Qt semantics

A container owns exactly one layout that arranges its ordered `children:`. Kinds map 1:1 to
the classes the volrover `.ui` corpus actually uses (QGridLayout 248, QHBoxLayout 86,
QFormLayout 54, QVBoxLayout 38, QTabWidget 34):

| `layout.kind` | Qt class | ImGui realization |
|---|---|---|
| `vertical` | QVBoxLayout | default cursor flow, one child/line, inside `BeginChild` (clip/scroll/margins) |
| `horizontal` | QHBoxLayout | `SameLine()` between children, **or** a 1-row `BeginTable` when any child is `expanding` |
| `grid` | QGridLayout | `BeginTable(cols)`; children carry `at: [row,col]` + `span: [r,c]`; `col_stretch:` → column `WidthStretch` weights |
| `form` | QFormLayout | 2-col `BeginTable`; children are `{label:, field:}`; col0 `WidthFixed`, col1 `WidthStretch` |
| `stack` | QStackedLayout/Widget | build **only** the active child (`active:` bind); `type: tabs` → `BeginTabBar` |
| `free` | absolute | `SetCursorPos(child.pos)` per child; sizes from each child's `size.hint` |

A pure spacer is `- spacer: { orient: horizontal|vertical, policy: expanding }` (Qt's
`QSpacerItem` — the corpus's dominant "push the button row to the edge" idiom; `expanding` →
a `WidthStretch` column or a `GetContentRegionAvail`+`SetCursorPos` spring, `fixed` →
`Dummy`). `spacing:` → `PushStyleVar(ItemSpacing)`; `margins:` → `BeginChild` +
`PushStyleVar(WindowPadding)`.

#### 3.0.3 `size:` — Qt size policy, per axis

`size.policy: [<h>, <v>]` uses Qt names verbatim so a `.ui` `<sizepolicy>` copies straight
across: `fixed` (only `hint`), `preferred` (default; may shrink/grow), `expanding` (grabs
slack → `SetNextItemWidth(-FLT_MIN)` / a stretch column), `minimum` (hint is a floor),
`maximum` (hint is a ceiling), `minexpanding`, `ignored`. Sugar: `auto`==`preferred`,
`fill`==`expanding`. `hint`/`min`/`max` are Qt's `sizeHint`/`minimumSize`/`maximumSize`; a
`custom` widget supplies its own via a `measure:` handler `(lambda () (list w h))` — the
`ColorTable2` case.

**Two-pass sizing** (ImGui is single-pass immediate, so a plain linear cursor can't
distribute `expanding` slack among not-yet-drawn siblings): **(A, default) table-backed** —
express every multi-child layout as `BeginTable`, letting ImGui's table engine do its own
two-pass column measure (Qt-like stretch/fixed distribution for free, at the cost of exact
first-frame pixels); **(B) explicit two-pass** — a measure pass computes each node's
`sizeHint` bottom-up, then an arrange pass assigns rects — only for a `custom` widget that
must reproduce a Qt `sizeHint()` exactly. §3.0.3a is the concrete rule.

#### 3.0.3a Layout engine — the concrete rule

**(A) Table-backed (default for `horizontal`/`grid`/`form`/`stack` + spacers).** `ImGui::TableUpdateLayout`
already runs an internal two-pass over columns — pass 1 sums each column's *last-frame* auto-width +
stretch weight; pass 2 gives `WidthFixed` columns their measured width and splits the rest among
`WidthStretch` columns by weight. **That is Qt's fixed/stretch distribution for free, with no measure
code of ours.** Qt maps directly onto column weights:

| Qt | Table |
|---|---|
| `QHBox` with an `expanding` child | 1-row table; each child a column, `expanding`→`WidthStretch`, else `WidthFixed` |
| `QGrid` | `BeginTable(cols)`, `col_stretch:`→ per-column `WidthStretch` weight |
| `QForm` | 2-col table: col0 `WidthFixed` (labels), col1 `WidthStretch` (fields) |
| `QSpacerItem policy:expanding` | an empty `WidthStretch` column (pushes the row to the edge) |
| `stretch: N` on a child | that column's `StretchWeight = N` |

`QVBox` is **not** a table — plain cursor flow inside `BeginChild`; vertical slack is a trailing
stretch **spacer row** (a `Dummy` spring). The one honest cost of (A): a stretch column's width this
frame was measured *last* frame, so the **first frame (and the frame after a resize)** can be one
frame stale — a visible pop only when a layout appears cold; a sub-16ms transient otherwise.

**(B) Explicit two-pass** — measure `sizeHint` bottom-up, arrange top-down — used **only** when a node
is `custom` with a `measure:`/overridden `sizeHint` (the `ColorTable2` port, which computes its hint
eagerly and so *can* be arranged eagerly), or when `layout.exact: true` (a screenshot-golden / print /
one-shot-modal path with no second frame to settle).

**Nesting** is native: a container child emits its own `BeginTable` inside the parent's cell and
measures against `GetContentRegionAvail` there — the one rule the loader enforces is that a column
hosting a **stretch** child must be `WidthStretch`/`WidthFixed`, never `WidthAuto` (a stretch child in
an auto column has no finite region and collapses to content width). A mode-B `custom` widget composes
fine inside a mode-A table cell (the cell is a hard region boundary). `size.hint` rides the widget's
state node (`ui.docs.<doc>.tree.<id>`, §11.2), propagated one frame behind for (A).

#### 3.0.3b Percentage units, fixed/percent tracks, resizable splitters, cell borders

> **✅ Implemented (increment 1).** The Widget model carries `Size` (per-axis `Extent` = auto|px|percent,
> for hint/min/max), a container `Layout` (kind + `col_widths` tracks + `resizable` + `borders`), and a
> `frame_border` (`inc/cvc/ariadne/widget.h`). The loader parses `size:` (`"50%"`/px/`auto`, `[w,h]` or
> `{hint,min,max}`), `layout:` (`kind`/`col_widths`/`resizable`/`borders{show,color}`), and `frame.border`
> (verified: a window with `size:{hint:["50%","100%"],min:[280,0]}`, a grid `col_widths:[200,"auto","30%"]`,
> `resizable`, inner borders + colour all parse correctly). The `Backend` gains `begin_window(size,
> border)` + `begin_grid/grid_next_cell/end_grid`; the ImGui backend resolves percent against the
> viewport work-area (`SetNextWindowSize` + size constraints), pushes `WindowBorderSize`, and realizes a
> grid as an `ImGui` table (`WidthFixed`/`WidthStretch`/fit per track, `BordersInner/Outer/All`,
> `Resizable` for free); the FTXUI backend degrades — auto-sized windows, a grid as an `hbox` of
> fixed/flex cells with a border box (§16.2).
>
> **✅ Increment 2 (rows + splitters).** `Layout.row_heights` (px|percent|auto) sizes grid rows: the
> ImGui table honours them via `TableNextRow` min-heights, and a **resizable grid with row tracks**
> (`is_row_split()`) is realized as a **vertical split-pane stack with draggable seams** — `BeginChild`
> panes + the classic `SplitterBehavior` idiom, pane heights held in ImGui window storage (seeded from
> the row tracks). The FTXUI backend degrades rows to a `vbox` of fixed/flex cells. Covered by a
> 18-case gtest (`ariadne_loader_test`) that exercises the whole loader incl. row tracks / row-split.
>
> **✅ Increment 3 (runtime persistence).** Dragged pane sizes now persist across a reconcile/reload to
> `tree.<id>.tracks`, alongside window geometry to `tree.<id>.geometry` — the §11.4 **two-way edge**:
> the walk seeds the pane heights / window pos+size from state before the grid/window opens (apply-once
> on the backend — a live drag wins) and writes the post-interaction sizes back after (rounded to px so
> the equality guard suppresses per-frame churn). Backend seam is state-free (`seed_grid_tracks` /
> `grid_tracks`, `seed_window_geometry` / `window_geometry`, all non-pure so FTXUI/mock inherit no-ops);
> the core owns the `cvc::state` round-trip. MockBackend-driven gtests in `ariadne_runtime_test`.
> **Still deferred:** `state_exec` track expressions, thicker-than-1px custom-drawlist borders, mixing
> resizable rows *and* columns in one grid, and *cross-run* durable persistence (decision #4).
>
> **✅ Increment 4 (table columns, 2026-10-19).** A resizable table persists its column widths to
> `tree.<id>.columns` through the same seam (`seed_grid_columns` / `grid_columns`), in px for every
> column; `0` = not set. ImGui seeds a stretch column's weight from its persisted px (proportions survive
> another table width) and reads widths back through `imgui_internal` (`Columns[i].WidthGiven`); FTXUI
> fixes a seeded column and reports only the tracks it holds at a size, which also fixed a row split's
> first walk persisting a natural pane as 16 px. Tests: `ariadne_runtime_test`, `ariadne_ftxui_test`,
> `cvcgl_imgui_table_columns`.
>
> **✅ Increment 5 (windows fit their content, 2026-10-27).** A window with no `size:` used to stay at
> ImGui's 32 px minimum: §11.4 persisted the size it had on its hidden measuring frame and seeded it
> back, which stopped ImGui's auto-fit. In the ImGui backend such a window now fits its widgets every
> frame, up to the view's edge, and takes no size from its persisted geometry; a window with a size
> scrolls both ways; windows with no position stack down the view's left edge in columns instead of
> at ImGui's (60, 60) (`cvcgl_imgui_window_fit`, #820). A labeled combo or colour widget reserves
> room for its label like a slider or an input. The FTXUI backend stops a window at the screen's edge
> and scrolls its body (with a scroll bar) when its content does not fit (`ariadne_ftxui_test`). The
> rule is ARIADNE.md §5.8. The core also has a built-in **Windows menu** (ARIADNE.md §5.9): a ticked
> item per window, bound to `tree.<id>.open`, for the windows the document's own menus (and a host's,
> `AppRuntime::set_host_menus`) don't already toggle, so a closed window can always be opened again;
> every window now honours `tree.<id>.open`. Placed with a `windows_menu` menubar entry, off with a
> top-level `windows_menu: false`. Tests: `cvcgl_imgui_windows_menu`, `ariadne_runtime_test`,
> `ariadne_loader_test`, `ariadne_ftxui_test`.

Four related sizing knobs — all realized on the same table engine (§3.0.3a) whose flags this build ships
(`IMGUI_HAS_TABLE`, confirmed).

**Percentage of the parent.** Any `size.hint`/`min`/`max` value may be a **percentage string** (or the
loader also accepts a `0.0–1.0` fraction), resolved each frame against the parent's content rect
(`GetContentRegionAvail`, or the root's menu-aware `WorkSize` for a root child). So a window can be *half the
parent wide, full height* without hardcoded pixels — Ari computes the absolute placement:

```yaml
- window: Inspector
  size: { hint: ["50%", "100%"], min: [280, 0] }   # 50% of parent width, full height, ≥280px floor
```

Absolute px (`hint: [300, 0]`) and mixed (`["50%", 200]`) both stay valid; a `%` value maps to a
`WidthStretch` weight when the widget sits in a table cell (proportional is *exactly* a percentage), or to a
computed `SetNextItemWidth`/`SetNextWindowSize` pixel value otherwise.

**Fixed *or* percent tracks — `col_widths:` / `row_heights:`.** A `grid`/`horizontal`/`vertical`/`form`
layout sizes its tracks as **fixed units (px)** *or* **percentages/weights**, per track:

```yaml
layout:
  kind: grid
  col_widths:  [200, "auto", "50%"]   # px → WidthFixed ; auto → WidthAuto (fit) ; % → WidthStretch weight
  row_heights: ["30%", "70%"]         # rows: fixed px or % (see the row caveat below)
```

`px` → `TableSetupColumn(WidthFixed, px)`; `%`/weight → `WidthStretch(weight)` (the existing `col_stretch:`
is the pure-weight shorthand); `auto` → `WidthAuto` (fit content). Percentages within an axis are normalized
to the available track space (after fixed/auto tracks are subtracted).

**Resizable splitters — `layout.resizable` (default off).** `layout: { …, resizable: true }` lets the user
**drag the seam between tracks** to change their relative sizes. Columns are native — `ImGuiTableFlags_Resizable`
gives drag-resize + a hover cursor **for free**. **Rows are not** a native table feature, so a resizable
*row* seam is a **manual splitter** (an `InvisibleButton` seam + `IsItemActive` drag adjusting the shared
track sizes — the `SplitterBehavior` idiom / the same `InvisibleButton`-drag the nav minimap already uses).
Either way the dragged track sizes are **persisted to `tree.<id>`** (runtime state, like window geometry,
§11.4) so they survive a reconcile/reload (id-keyed, §11.5.3 rule 5). **Default is off** — a fixed tiled layout doesn't wobble
unless the author opts in.

**Cell boundaries + drag highlight — `layout.borders`.** Show the seams between cells with a color and
highlight the one being dragged:

```yaml
layout:
  kind: grid
  resizable: true
  borders:
    show:      inner        # none (default) | inner | outer | all  → ImGuiTableFlags_BordersInner*/Outer*
    color:     [0.3, 0.3, 0.35, 1.0]   # → ImGuiCol_TableBorderLight (inner) / TableBorderStrong (outer)
    highlight: [0.4, 0.7, 1.0, 1.0]    # the seam being dragged → ImGuiCol_SeparatorHovered/Active
```

`show:` maps to the `ImGuiTableFlags_BordersInnerV|H`/`BordersOuter*` flags; `color` pushes
`ImGuiCol_TableBorderLight`/`TableBorderStrong`; `highlight` colors the active resize handle
(`SeparatorHovered`/`Active`, and the manual row splitter). **Honest caveat:** native table borders are
**1px**; a *thicker* or fancier cell boundary (a gradient, rounded seam) is not a table style var — it's a
`custom` drawlist pass over the cell rects (a v1.x follow-up), so `border_width > 1` on a table falls back to
that path.

**Border widths — `border:`.** A widget/window border thickness maps to the ImGui border style vars:
`frame: { border: 1 }` → `ImGuiStyleVar_WindowBorderSize`; a `group`'s child region → `ChildBorderSize`; a
framed leaf → `FrameBorderSize`. `border: 0` (default for most) is borderless. (This is the *widget* border;
`layout.borders` above is the *inter-cell* seam — distinct knobs.)

All of these are pure loader/`ImGui*` decisions computed from the parent rect and the table flags — **no new
`state_exec`, and the percentages/track sizes may themselves be `state_exec` expressions** (so a layout can
re-proportion live, e.g. `col_widths: [{$: ui.split}, "auto"]`), evaluated in the read-only per-frame lane
(§4.1) like any other computed value.

#### 3.0.4 Root children unify — placement, not buckets

The four root lists collapse to one ordered `root:` of widgets; what used to pick a bucket is
now the widget's `type:` (`menubar`/`overlay`/`hud`) and `frame.placement:`. Two honest
caveats carry over: **HUD widgets are VTK actors** (`type: hud` → the `<prefix>.viewers.<v>.hud`
subtree and the VTK HUD API, *not* the ImGui walk); and `include`/`repeat`/`custom` are
unchanged. The VTK canvas stays the implicit root host (§1) — these draw *on top of* the scene. **(v0.12:
the root is itself promoted to a first-class widget with its own `layout:` — desktop vs tiled — see §3.9;
these four channels become its children arranged by `root.layout`.)**

The subsections below (3.1 document/root, 3.2 menus, 3.3 windows, 3.5 widgets, 3.6 composites)
are the **specifics of particular widget types** under this one model.

### 3.1 Document / root

```yaml
ui: 0.2
viewer: main                # SceneRenderer name; the root overlay host
prefix: auto                # cvc::state prefix; auto = scene.getStatePrefix()
overlay:
  toggle_button: true       # built-in bottom-right show/hide circle
  ui_scale: auto            # auto = 1.0 mouse / 2.0 touch; else a discrete step

units: { ... }              # reusable definitions (see 3.7)

menubar:  [ ... ]           # top strip
windows:  [ ... ]           # floating, user-movable panels
overlays: [ ... ]           # corner overlays (pinned)
huds:     [ ... ]           # VTK text/fps overlays
```

`root` is the canvas (promoted to a first-class widget in §3.9). `menubar`/`windows`/
`overlays`/`huds` are child channels (§3.0.4/§3.9).

### 3.1a Document provenance — the `meta:` block & the `min_libcvc` load gate

Every `.ari` document carries a **`meta:` block**. Exactly one field is mandatory — **`min_libcvc`**, a
hard fail-fast **runtime floor** — and the rest is optional provenance. `meta:` is pure data (no
`state_exec`, no widgets), so the loader parses it **first** and gates on it before trusting the rest.

```yaml
meta:
  min_libcvc: 3.4.0               # REQUIRED — refuse to load on any libcvc < 3.4.0 (semver floor)
  # --- optional provenance ---
  schema:      0.12               # .ari schema revision this doc validates against (default = ui:)
  ari_version: 1.2.0              # the DOCUMENT's own version (author-managed; never gates)
  app:         nav_city_drive     # identity (default = source basename)
  name:        "Austin City Drive"
  author:      "Joe Rivera <joe.rivera@cyberpcangel.com>"
  license:     LGPL-2.1-or-later  # SPDX
  description: "…"
  created: 2026-09-25             # ISO-8601
  updated: 2026-09-25
```

**Why mandatory:** `min_libcvc` is the one compatibility cornerstone that lets an *old* loader safely
**refuse** a *newer* document instead of silently misreading it. It must live in a **frozen preamble
grammar** every future loader can still parse, so a build predating a feature emits a clean "upgrade
libcvc" error rather than choking on syntax deeper in the file. A doc with no `meta.min_libcvc` is a
**load error**, not a warning (a dev-only flag may waive it for scratch; every published `.ari` carries it).

> **Prerequisite bug to fix first (grounded):** the gate compares against libcvc's **runtime** version, but
> `CMakeLists.txt` declares `VERSION 3.4.0` while `inc/cvc/core/types.h` hard-codes a **stale**
> `CVC_VERSION_STRING "3.0.0"` (the string libcvc actually stamps into its HDF5 outputs). If the gate read
> that macro, `min_libcvc: 3.2.0` would **wrongly refuse** a genuine 3.4.0 build. **Blocking cleanup:**
> generate `cvc_version.h` from `${PROJECT_VERSION}`, expose `cvc::version{maj,min,patch}` /
> `cvc::version_string()`, and have the gate read **only** that — never the hand-maintained macro.

**Semver semantics:** a **floor** (`libcvc_runtime >= min_libcvc`), core-triple `MAJOR.MINOR.PATCH` compared
field-by-field (CMake `VERSION_GREATER_EQUAL` semantics); author shorthand zero-fills (`3.4` → `3.4.0`);
build metadata (`+cvc.N`) stripped. Full SemVer pre-release precedence (`3.4.0-rc.1 < 3.4.0`) is a documented
follow-up (v1 compares the core triple, warns on a pre-release tag). No `max_libcvc`/ranges in v1.

**Composes with `requires:` (§7.6) — coarse gate vs fine gate:** `min_libcvc` fires **first** (before schema
validation, one version compare → "upgrade libcvc"); `requires:` fires later (per-intrinsic, against the
assembled env → "this build/host/sandbox lacks `pick.world`"). Necessary-but-not-sufficient: a new-enough
library can still have an intrinsic compiled out. The load pipeline is strictly ordered: **(1)** parse YAML
→ **(2)** validate `meta` against the *frozen preamble schema* → **(3)** `min_libcvc` gate → **(4)** validate
the whole doc against `schema-<ui>` (§15) → **(5)** `requires:` preflight → **(6)** build the tree.

`meta` lands (load-once, read-only) at `ui.docs.<docId>.meta.*` (§11.1, extended) — the authored fields plus
a `libcvc_runtime` audit stamp (what we checked against). A **`load:`'d fragment carries its own `meta`**,
checked at *its* mount (before its `requires:`), so the effective floor for the tree is `max()` of the root
and every fragment.

### 3.2 Menu bar and menus

```yaml
menubar:
  - menu: Sim
    items:
      - menu_item: Paused
        bind: sim.paused                        # tick, two-way to a state bool
      - menu_item: Step one frame
        on: sim.step                            # deferred action (see §4)
        enabled_when: (= (state-get "sim.paused") "true")
      - separator
      - menu_item: Restart
        on: sim.restart
  - menu: Scene
    include: scene_menu
    args: { scene: main, panel_open: ui.scene, lighting_open: null }
  - menu: Camera
    include: camera_menu
    args: { cam: fly, move_speed_max: 400, move_speed_default: 40 }
```

`menu_item` + `bind:` = a tick bound two-way to a state bool. `menu_item` + `on:` =
a deferred action (§4). `group:` makes a mutually-exclusive radio set. A bound widget
(`menu_item` + `bind:`, `checkbox`, `slider_*`, `combo`, `radio`, `input_*`, `color`, `tf_editor`) may
carry an `on:` too: it runs after each committed write (a pick, a toggle, a slider's drag end or
key step), so the handler reads the new value from state.

### 3.3 Windows and placement policy

```yaml
windows:
  - window: Swarm controls
    id: swarm.controls          # stable ImGui id (the `Title###id` trick)
    pos: [10, 30]               # default coordinate...
    size: [300, 0]              # ...height 0 = auto-fit
    placement: first_use_ever   # seed once, user drag then wins
    open_bind: ui.controls      # optional: state bool shows/hides + close-box
    children: [ ... ]
```

Title bar, collapse (**= minimize**), title-bar drag, and corner resize come **free**
from stock `ImGui::Begin`. `placement:` answers "default coordinate *or* system
policy": `first_use_ever` (seed then user wins), `always` (re-pin every frame — used
by corner overlays), `system` (defer to composite self-placement + the
short-side<700px auto-hide). Persistence across runs is out of scope (decision #4).

### 3.4 Corner overlays

```yaml
overlays:
  - overlay: legend
    corner: top_right           # top_left | top_right | bottom_left | bottom_right
    margin: 12
    children:
      - text: "fps %.0f"
        fmt: (str (float (state-get "hud.fps")))
```

Implicit flags (`NoDecoration|NoBackground|NoMove|NoNav|AlwaysAutoResize`) and pivot
derive from `corner:`, mirroring the built-in `floatingCircleToggle`
(`ImGuiOverlay.cpp` ~L178). **Bottom-right is taken by the toggle button** — a BR
overlay implies `overlay.toggle_button: false`.

### 3.5 Leaf widgets, binding, and modifiers

```yaml
children:
  - slider_int: agents
    bind: sim.count                       # bare state path: direct read/write
    lo: 32
    hi: 4000
  - combo: belief
    bind: sim.belief
    options: [shared, grouped, private]   # static list = literal
    visible_when: (= (state-get "sim.fog") "true")
  - checkbox: fog (sensing)
    bind: sim.fog
    tooltip: "toggle range-limited sensing"
  - text: status
    fmt: (str-concat (str (int (state-get "sim.count"))) " agents | " (state-get "sim.belief"))
  - slider_float: avoid strength
    bind: sim.sep_gain
    lo: 0.0
    hi: 5.0
    fmt: "%.1f x rr"
    disabled_when: (not (= (state-get "sim.separate") "true"))
  - button: Apply / Restart
    on: sim.restart
```

**Binding is one of two forms:**

- `bind: <state-path>` — the common case. A **bare path is a direct `cvc::state`
  read/write on the draw thread** (no evaluator — that would be pure overhead): the
  widget seeds from `node->value()` each frame and commits edits via the coalesced
  publisher. Leading `/` = absolute; else spliced onto the resolved `prefix` via the
  canonical helpers, never string-concat.
- `bind: <expression>` — a computed/multi-value read; a `state_exec` program (§4)
  evaluated read-only each frame.

`value: {id, default}` (a loader-owned value store) survives only for genuinely
transient UI with no state home; decision #2 makes it rare.

**Modifiers are attributes, not children** (they depend on ImGui submission order):
`tooltip:`, `same_line:` (bool or `{offset, spacing}`), `disabled_when: <expr>`
(BeginDisabled greying), `enabled_when: <expr>` (sugar for `disabled_when: (not …)`),
`visible_when: <expr>` (don't emit this frame), `start: collapsed|open`. Every
`*_when` / `fmt` / dynamic `options` value is a `state_exec` expression (§4).

### 3.6 Composite drop-ins (single token → whole surface)

```yaml
  - panel: scene            # → ui::ScenePanel
    scene: main
    open_bind: ui.scene
  - panel: stage_lighting   # → ui::StageLightingPanel
    rig: city
    open_bind: ui.lighting
  - menu: camera            # → ui::CameraMenuItems (inside a menubar)
    cam: fly
```

These expand to entire control surfaces with their internal binding handled in C++.

### 3.7 Reusable units: `include` (static) vs `repeat` (dynamic)

**`include` — static expansion at load, with args** (for fixed templates):

```yaml
units:
  nav_control_panel:
    params:
      - { name: title }
      - { name: count_label }
      - { name: count_range, default: [32, 4000] }
      - { name: count_default, default: 800 }
    body:
      - window: "{{title}}"
        id: nav.controls
        pos: [10, 30]
        size: [300, 0]
        children:
          - slider_int: "{{count_label}}"
            bind: sim.count
            lo: "{{count_range[0]}}"
            hi: "{{count_range[1]}}"
          # ...the rest, identical between swarm and drive...

windows:
  - include: nav_control_panel
    args: { title: "Convoy controls", count_label: vehicles,
            count_range: [6, 600], count_default: 60 }
```

Args substitute into labels **and** bind-path prefixes (`{{arg}}`). A **null arg
drops its guarded node**. Includes have a max recursion depth; each instance gets an
auto-`PushID` so two includes of the same unit don't collide.

**`repeat` — runtime per-frame repetition** (lists whose length is only known at
runtime), with a `state_exec` count expression and per-index `PushID`:

```yaml
  - repeat:
      count_bind: { $int: rig.light_count }   # a state_exec expr (nested-YAML form)
      as: i
      body:
        - checkbox: "{{rig.light_name[i]}}"
          bind: "rig.light[{{i}}].enabled"
        - small_button: solo
          on: { rig.solo: [ {$: i} ] }
          same_line: true
```

### 3.8 The escape hatch: `custom:`

The minimap drag / click-to-follow / drawlist dots and app-driven HUD text are
irreducibly imperative. They become opaque, host-implemented nodes registered via
`builtins::register_fn`; a `custom` **draw** leaf runs inside the walk (may touch
ImGui directly, it's on the draw thread), a `custom` **action** queues an intent
like any `on:`. Opaque handles ride as a first-class `data_object` value.

```yaml
  - custom: minimap
    args: { targets: 6 }
```

### 3.9 The root is a first-class widget — desktop metaphor vs tiled application

**This supersedes the "root is the canvas, not a widget" wording in §3.1 and §3.0.4.** §3.0 made
*everything a widget*; the one exception was the root, which §3.1 called "the canvas" with four hard-coded
child channels. We remove that exception. **The root VTK GL context is a widget too, and it carries the
same `layout:`/`size:`/movability semantics as any container** — even though under the hood it is a
`vtkRenderWindow`, not an `ImGui::Begin`. The runtime is unchanged (VTK still owns the canvas + the one GL
context); what changes is that the root now answers the same layout questions a `type: group` does, and
those answers govern how its child windows are placed.

**Why it's coherent though VTK-backed:** the root has a well-defined content rect — the main viewport's
`GetMainViewport()->WorkPos/WorkSize` (fed from `window->GetSize()` each frame), which is **menu-bar-aware**
(`BeginMainMenuBar()` reserves the top strip, so `WorkPos.y` drops below the menu). That rect
`[WorkPos, WorkPos+WorkSize]` **is the root widget's child area**, exactly as a group's
`GetContentRegionAvail` is its. The root's children — the `frame:` windows — are the ImGui windows the
loader *places into* that rect.

**`root.layout.kind`** draws from the same closed set as §3.0.2:

| `root.layout.kind` | Metaphor | Placement of each root-child window |
|---|---|---|
| `free` **(default)** | **Desktop** — main menu + free-floating sub-windows dragged by titlebar | Seed once (`SetNextWindowPos/Size` `ImGuiCond_FirstUseEver` from `tree.<id>.geometry` else authored `pos`); stock `Begin` gives titlebar/drag/collapse/resize free; **user drag then owns geometry** |
| `horizontal`/`vertical` | **Tiled app** — a row/column of panes | Loader **computes** each rect by splitting the content area (honoring `size.policy`/`stretch`, §3.0.3a) + forces `ImGuiCond_Always` + `NoMove\|NoResize` each frame |
| `grid` | **Tiled app** — an R×C grid | Same, rect from `at:[row,col]`/`span:` over a computed grid |
| `stack` | **Tabbed app** | Stock `BeginTabBar` (tabs *are* in this build), one tab per child |

Default is `free`, so **the desktop metaphor is what you get by writing nothing** — a main menu + draggable
sub-windows, exactly today's demos. A **tiled** `root.layout` takes the full §3.0.3b sizing vocabulary —
`col_widths:`/`row_heights:` as fixed px or percentages, `resizable: true` for user-draggable pane seams
(native for columns, a splitter for rows; default off), and `borders:` to render + highlight the pane seams
— so a tiled Ari application can be a resizable, bordered dashboard, not just a static grid.

**Docking is NOT available — tiling is loader-computed (confirmed).** The packaged Dear ImGui is stock
master **1.92.9, not the docking branch** — all in-tree `deps/imgui.h` define `IMGUI_HAS_TABLE`/`_TEXTURES`
but **not `IMGUI_HAS_DOCK`**, and there's zero `DockSpace`/`DockingEnable` anywhere. So a tiled `root.layout`
is realized entirely by the loader computing rects + forcing `ImGuiCond_Always`. Tab *groups* are the one
native primitive (`BeginTabBar`, merged to master long ago), which is why `stack` is first-class.

**Can we build an ImGui *with* docking, and is it necessary?** *(§3.9.2)* **Yes, we can — it's a one-line
recipe swap — but for v1 it is not necessary.** `IMGUI_HAS_DOCK` is a macro the **`docking` feature branch**
defines and master does not (docking has lived on that branch since 2018, still unmerged as of 1.92.x). So
"an ImGui with docking" means compiling from a different source ref — and the docking release tags mirror the
stable tags 1:1, so **`v1.92.9-docking` is a same-version drop-in** (source-ref + `cvc_revision` bump only;
`build.sh`/backends unchanged; one runtime line `io.ConfigFlags |= ImGuiConfigFlags_DockingEnable`). **The
constraint that decides it:** the branch also brings **multi-viewport** (`ImGuiConfigFlags_ViewportsEnable`
→ *multiple OS windows / GL contexts*), which **breaks the one-`vtkRenderWindow`/one-GL-context model that is
mandatory under wasm's single canvas** — so multi-viewport stays **OFF permanently**. What's compatible is
**`DockSpace` with viewports off**: drag-to-dock, splitter resize, drag-to-tab, `imgui.ini` layout
persistence — all confined to the one canvas, native and wasm alike. **But it isn't free** (you still must
seed a `DockBuilder` split from `root.layout` so the app boots pre-arranged — *more* loader code, not less —
and reconcile `imgui.ini` state against the DSL's own `tree.<id>.geometry`), and the headline payoff
(tear-out to OS windows) never arrives. **Recommendation: ship v1 on loader-computed tiling** — it needs no
branch, already works, is the only path that survives wasm, and authors write the identical `.ari`. **Keep
docking as a later opt-in**, staged behind the two seams already reserved for it (the `dock` chrome token and
the `IMGUI_HAS_DOCK` compile detection); adopting it later is a **pure runtime swap with zero `.ari`
change**. The `dock` token in `frame.chrome` is therefore **inert but valid** today (accepted for
forward-compat).

**`ImGuiCond` is the whole arbitration knob:** a **free** child uses `FirstUseEver` (seed, then the user
owns geometry — the loader must *never* re-force `Always` on it); a **tiled** child uses `Always` +
`NoMove|NoResize`, re-pinned from the loader-computed rect every frame. In-tree precedents for forced
`Always`: the floating toggle (`Always`+`NoMove`) and the nav minimap (`Always`+`NoResize`).

**Movability default — by depth** (resolving "fixed by default" vs "movable"): the global rule stays
**fixed by default**, with one depth exception. A **direct child of the root** carrying `frame:` chrome is
an `ImGui::Begin` window → **movable when `root.layout: free`** (titlebar drag + resize + `FirstUseEver`
seed); under a **tiled** root those same children are laid-out/**fixed** (the root layout owns their rects).
A **widget nested inside another widget's box/grid layout is not a window at all** — it's an item emitted
into the parent's `BeginChild`/`BeginTable`, so the parent owns its rect and move/resize simply don't apply
(fixed in the strong sense). So: **movability is a property of `frame:` windows, and only a direct child of
a `free` root defaults movable.** `frame.chrome:` omissions still map to `No*` flags, so an author can pin a
specific root-child even under a free root by dropping `move`/`resize`.

**Reconciling with §3.0.4** — the four channels become root children arranged by `root.layout`: `menubar`
(reserves the top strip → makes `WorkPos` menu-aware), `windows` (the `frame:` children the layout places),
`overlays` (`placement: always`, **outside** the tiling — corner-pinned regardless of `root.layout`), and
`huds` (VTK actors — *not* laid out by `root.layout`, they live on `<prefix>.viewers.<v>.hud`). A
`view_embed`/minimap is orthogonal: an ImGui child window can *host* a `ViewportManager` viewport in its
content rect (the nav minimap precedent).

```yaml
# Desktop metaphor (the default): a main menu + draggable sub-windows
root:
  layout: { kind: free }               # DEFAULT — could be omitted entirely
  children:
    - type: menubar
      children: [ { menu: Sim, items: [ { menu_item: Paused, bind: sim.paused } ] } ]
    - window: Swarm controls           # DIRECT child of a free root ⇒ MOVABLE by default
      frame: { chrome: [title, move, resize, collapse, close], placement: first_use_ever, pos: [24, 40] }
      layout: { kind: vertical }       # its OWN children are laid-out items, not windows
      children: [ { slider_int: Agents, bind: sim.agents, range: [1, 512] } ]
    - type: overlay                     # placement:always ⇒ pinned regardless of root.layout
      corner: top_right
      children: [ { text: "PAUSED", visible_when: (state-get "sim.paused") } ]
```

```yaml
# Tiled application: same child widgets, one field different — no free-floating windows
root:
  layout: { kind: grid, rows: 2, cols: 2, col_stretch: [2, 1], spacing: 4 }   # loader owns every rect
  children:
    - type: menubar
      items: [ { menu: File, items: [ { menu_item: Reload, on: ui.reload } ] } ]
    - window: Main view                 # a PANE, not a float — NoMove|NoResize
      at: [0, 0]
      frame: { chrome: [title] }        # move/resize dropped
      children: [ { view_embed: cvcgl.viewers.main } ]
    - window: Telemetry
      at: [0, 1]
      frame: { chrome: [title] }
      children: [ { include: stats_panel } ]
    - window: Timeline
      at: [1, 0]
      span: [1, 2]                       # spans both columns of the bottom row
      frame: { chrome: [title] }
      children: [ { include: timeline_panel } ]
```

**The only difference between the two apps is `root.layout.kind`** (and dropping `move`/`resize` from the
panes' chrome) — the child widgets are authored identically. That is the payoff of promoting the root to a
widget: an Ari app chooses desktop-vs-tiled by one field, not a different schema.

---

## 4. Expressions & actions = `state_exec`

This is the heart of v0.2. Every `*_when`, `fmt`, dynamic `options`, `repeat.count`,
computed `bind`, and every `on:`/`on_change:` action is a `state_exec` program over
the **same state tree the widgets bind to**.

> **Status — the read-only lane's first field, `visible_when`, is LANDED** (`cvc::ariadne`).
> `Widget::visible_when` is a predicate the walk re-evaluates each
> frame; falsy → the widget and its subtree are skipped (in a grid, a hidden child consumes
> **no** cell). Implementation notes that refine §4.1 below as-built:
> - **Default-deny, on mechanisms not just an allowlist.** The between-steps caps cannot see
>   work that runs to completion *inside one native step*, so the sandbox rests on three
>   hardened evaluator mechanisms rather than a bare scalar allowlist: (1) `values_equal` /
>   `to_string` are **memoized + bounded**, so `=`/`str` over a shared/cyclic structure cost
>   its physical size, never an exponential unfolding; (2) **gateable special forms** —
>   `restrict_special_forms` bars the code-gen / object-graph forms (`defclass`/`defmacro`/
>   `eval`/`root`/`super`) that the environment cannot gate; (3) a **cooperative per-thread
>   deadline** armed by `run()` and inherited by nested evaluators, so an uncapped nested
>   method body or a big generator/`collect` loop aborts at the time budget. With those in
>   place a predicate may safely use compound values, structural equality, `quote`, `let`,
>   `lambda`, loops, and bounded `list`/`dict` construction & access. What stays OUT of the
>   read-lane env: the size-doubling materializers (`str-concat`/`append`/`slice`/`set-*`),
>   the internal-loop / IO / capability builtins (`generator`/`next`/`range`/`collect`,
>   `print`, `apply`, `send`, every writer/scheduler/watch). Per-eval isolation (a fresh child
>   scope) keeps a predicate's `set`/`defun` from leaking across widgets or frames. The
>   `state-data` channel is also hardened for every context: `state-data-set` refuses to store
>   callables, and `state-data-get` returns a deep copy — no smuggled `native_fn`, no mutating
>   node-resident data through a fetched handle.
> - **Three-way bound.** Per-eval **step** cap + per-eval **wall-time** cap + a per-**frame**
>   aggregate wall-time budget (so N reactive widgets can't together stall a frame). A step
>   cap returns `done==false`; a time cap throws `evaluation_timeout`; both → fail-safe hide
>   + one warning. Diagnostics are de-duplicated and drained by `Runtime::take_reactive_warnings()`.
> - **Fail-safe polarity.** A broken/over-budget predicate HIDES the widget (§4.1). (An earlier
>   carve-out SHOWED `visible_when` widgets on builds without state_exec; the `CVC_STATE_EXEC`
>   option was removed in #493, so every build has the evaluator.)
>
> **Also LANDED — `enabled_when` / `disabled_when`** (reactive grey-out, the sibling of
> `visible_when`): a widget stays drawn but non-interactive when `enabled_when` is falsy or
> `disabled_when` is truthy. Realized through a new backend `begin_disabled()`/`end_disabled()`
> scope (non-pure no-op defaults; ImGuiBackend → `ImGui::BeginDisabled/EndDisabled`) wrapping the
> widget and its subtree. Fail-safe DISABLES on a broken predicate. Same hardened engine as
> `visible_when`.
>
> **Also LANDED — computed values + `options` + `tooltip`** (on `ReactiveEngine::eval_string` /
> `eval_string_list`): a Text whose `bind` is an s-expression (starts with `(`) is a computed
> value re-evaluated each frame (homoiconic — state paths never start with `(`); a combo's
> `options:` given as a SCALAR is a computed list (a SEQUENCE stays static); and a widget's
> `tooltip:` is a literal or computed string shown on hover (new no-op-default
> `Backend::set_tooltip`, ImGui → hover-gated `SetTooltip`). All bounded/fail-safe like the
> predicates (a string shows raw, a bool as true/false, computed options capped at 1024).
>
> **Also LANDED — `repeat`** (dynamic widget repetition): a widget with `repeat: <count-expr>`
> is a template emitted N times, N re-evaluated each frame (via `eval_int`, capped 4096,
> fail-safe 0); each instance gets its own backend id and has the `{i}` index token substituted
> into its id/label/bind/on/predicate/tooltip/options strings, so instances address distinct
> state (`bind: items.{i}.on`). The 1-or-N expansion lives in one `each_instance()` shared by
> the normal walk and the grid layout. Single-level for now (a nested `repeat` shares `{i}` —
> a follow-up).
>
> **The §4 read-lane is now feature-complete** for v0.2: `visible_when`, `enabled_when`/
> `disabled_when`, computed values (expr `bind`), computed `options`, `tooltip`, and `repeat`,
> all on one hardened, bounded, fail-safe engine. Remaining niceties: computed `fmt` (niche) and
> an optional load-time predicate lint (parse + reject effectful heads).

### 4.1 One AST, two lanes

Selection is **by slot class, not by expression content** — all evaluators are
result-identical over the same `value_t` AST, so this is a driver choice.

- **Read-only / per-frame lane** — `bind`(expr), `fmt`, `visible_when`,
  `disabled_when`, `enabled_when`, `options`, `tooltip`, `repeat.count`. Evaluated
  **synchronously inside the draw walk** on one long-lived `stackless_evaluator`
  seeded with a **read-only environment** (builtins + state *read* intrinsics + pure
  stdlib; **no** effectful intrinsics bound — a stray write fails at load). Run with
  `run(state, max_steps=CAP)`; if `state.done==false`, **fail-safe per slot**
  (`visible/enabled→false`, `fmt→""`, `options→last-good`) and log once. A frame is
  never blocked.
- **Effectful / action lane** — `on:`, `on_change:`. Compiled to `value_t` at load;
  at fire time **submitted** to a long-lived scheduler (`execute(ast, opts)→pid`),
  never run inline; **stepped/drained off the callback** with a per-frame budget.
  Per-program `max_steps`/`max_time`/`max_memory` auto-kill a runaway handler at a
  step boundary.

### 4.2 Homoiconic dual surface (s-expr *or* nested YAML)

Because the AST is `value_t`, both surfaces build the identical program:

- **s-expr string** → `parse(str)`. Verbatim Lisp:
  `(> (float (state-get "sim.count")) 100)`.
- **nested YAML** → a `yaml_to_value()` builder emits `value_t` via the public
  ctors/helpers (the same recursion the state codec already does), sourced from a
  YAML node. No rendering to text.

Canonical nested-YAML shape (designed to kill the symbol-vs-string ambiguity):

| Nested YAML | s-expr | Meaning |
|---|---|---|
| `{<op>: [a, b]}` | `(<op> a b)` | call; the single key is the operator **symbol** |
| `{do: [s1, s2]}` | `(begin s1 s2)` | statement sequence |
| `{$: p}` | `(state-get "p")` | state read (**string**) |
| `{$int: p}` / `{$float: p}` / `{$bool: p}` | `(int (state-get "p"))` … | typed state read |
| `{set: [p, v]}` | `(state-set "p" (str v))` | state write |
| scalar | literal | int→int64, float→double, bool→bool, null→nil, string→**string literal** |
| `!sym foo` | `foo` | explicit symbol in argument position (rare) |

Equivalence is a unit-test invariant: `values_equal(parse(sexpr),
yaml_to_value(yaml))` for every documented pair.

### 4.3 Two caveats the schema must front (both real footguns)

- **State is string-typed on the flat channel.** `state-get` returns a **string** (or
  nil); `state-set` coerces to string. A promoted int tunable is stored as `"800"`, so
  a numeric predicate must wrap the read in `int`/`float`. **Resolution (Q1): every
  bind-path carries a declared `type:`** (`int`/`float`/`bool`/`string`/`enum`), so the
  widget, `fmt`, and predicate all agree and the loader inserts the right coercion; the
  YAML `{$int:}`/`{$float:}` sugar remains for ad-hoc reads. **Typed/structured
  tunables route through a state_object's typed `data()` channel** (the `state-data-set`
  / `state-data-get` intrinsics + `data_object` value) rather than the flat string
  channel — so a color, vector, or transfer-function tunable round-trips as a real typed
  blob instead of a stringified scalar.
- **Truthiness is Lisp-ish, not C.** Only `nil` and `#f` are falsy; `0`, `0.0`, `""`,
  and the empty list are **all truthy** (and `#f` parses to nil, not bool-false). So a
  bare `(state-get p)` as a bool test is almost always wrong — predicates must be
  explicit comparisons. The loader lints for this.

### 4.4 Host intrinsics — the UI action verbs

Registered on the executor (`register_intrinsics` for the built-in state ops;
`builtins::register_fn` for ours). **Every effectful intrinsic QUEUES an intent**
drained before `tick()` on the correct (sim/render) thread — none mutates GL/camera/
sim directly off-thread (the intrinsics context and state root are not locked; direct
off-thread mutation would corrupt state).

| Intrinsic | Effect |
|---|---|
| `(sim.pause)` / `(sim.resume)` / `(sim.toggle-pause)` | queue pause/resume |
| `(sim.step [n])` | queue n-frame advance (paused only) |
| `(sim.restart)` / `(sim.seed [n])` | queue rebuild / reseed-restart |
| `(scene.regenerate [seed])` | queue world rebuild (heavy; may `await`) |
| `(scene.set "<ref>")` | queue switch-scene / act-jump |
| `(window.raise "id")` / `(window.hide "id")` | queue raise/hide — or just `state-set` the `open_bind` (callback-safe) |
| `(camera.fit)` / `(camera.ortho [b])` / `(camera.chase [target])` | queue reframe / mode change on render thread |
| `(ui.scale <step>)` | queue discrete UI-scale change (also persists via UiSettings) |
| `state-get/-set/-exists/-children` | **existing** — the promoted-tunable bridge; `state-set` is the one effect safe from the callback |
| `state-watch/-unwatch` | **existing** — backs `on_change:` |
| `custom.<name>` | host-registered escape (action or read-only query) |

**Query intrinsics (reads, not effects).** A second, small family that **returns a
value instead of queuing an intent** — so, unlike the verbs above, they are registered in
**both** the read-only predicate env and the action env and are safe to call inline:

| Query intrinsic | Returns |
|---|---|
| `(pick.world "<view>" px py)` | world `(x y)` under a pixel in that view — the generalized `pip_world_at` unproject through the view's camera (needs a rendered frame) |
| `(pick.node "<view>" px py [radius])` | the **name** of the nearest scene node to that pixel (nil if none within `radius`) — the nearest-agent hit-test, generalized |
| `(scene.bounds ["<node>"])` | the `(minx miny minz maxx maxy maxz)` of a node/scene (feeds `camera.fit`/framing) |

`pick.*` take a **view name** (§9.5) so the same pixel resolves differently per viewport —
which is exactly what the minimap needs (a click in the top-down inset unprojects through
the inset's ortho camera, not the main perspective one). They are the first-class
mechanism (decision, §9.8) that makes the minimap's click-to-follow / target-drag ordinary
`on:` actions instead of a `custom` node.

### 4.5 Event model — `on:` is polymorphic; the scheduler replaces `want*`-flags

`on:` dispatches by the **shape** of its value (decided at load):

- **Bare enumerated event** — a scalar naming a registered event (`on: sim.restart`).
  **Fast path**: maps straight to the host handler / directly enqueues the intent. No
  evaluator, no process, zero per-fire allocation. This preserves an audited, closed
  set of event names as the cheap, reviewable common case.
- **Expression / program** — an s-expr string (leading `(`) or a nested-YAML
  `call`/`{do:}` (`on: {do: [{sim.pause: []}, {set: [sim.speed, 1.5]}]}`). **General
  path**: compiled to `value_t`, submitted with `execute(ast, opts)→pid`, run later
  off the callback. Full grammar: `if`/`let`/loops/`(await …)`/any intrinsic.

The same intrinsic symbols back both paths (`sim.restart` is *both* the enumerated
name *and* the intrinsic), so `on: sim.restart` ≡ `on: (sim.restart)`. Authors start
with bare names and reach for programs only when they need logic.

**What replaces the hand-rolled `want*`-flag queue:** three shared pieces owned by the
UI runtime — (a) one long-lived scheduler owning all deferred action programs; (b) one
thread-safe intent queue; (c) the UI-action intrinsics that queue intents. Firing an
action only ever enqueues; the host calls one `drain()` before `tick()`. Simple flag
toggles that used to be `want*`-bools become plain `state-set` writes (callback-safe).
N ad-hoc protocols collapse to one scheduler + one queue + one drain.

**`on_change:`** is a reactive handler over a state path, backed by the scheduler's
watch mechanism (`state-watch`; polled per scheduler step — no `boost::signals2`, so
macOS-safe), same intent discipline.

```yaml
- custom: fog-reactor
  on_change:
    path: sim.fog
    do:
      - { if: [ {$bool: sim.fog}, { camera.chase: [] }, { camera.ortho: [true] } ] }
```

**Input events** (`on:key` — keyboard now routed VTK-interactor→ImGui on native **and** wasm, landed on
master; `on:tick` per-frame) use the same
model: a handler program enqueues intents the tick drains. wasm is single-threaded, so
the handler runs inline in the input pump and the queue discipline keeps it safe.

### 4.6 Pointer & input events (widget-level `on_*` handlers)

Beyond `on:` (fire on activate), a node may carry pointer/input handlers:
`on_click`, `on_drag` (+ `on_drag_start`/`on_drag_end`), `on_hover`, `on_key`, `on_tick`.
These are the general mechanism the minimap (§9.6) uses; they exist for any node.

Each fires the same two-shape `on:` value (enumerated name or program). The trigger's
**payload is written into a per-handler event scope** the program reads by relative path,
rather than a global — so it composes with the chroot (§4.8):

- `event.x` / `event.y` — pointer position, in the node's own coordinate space (for a
  `view_embed`, that is the embedded **view's** pixel space, which is what `pick.*`
  wants; for a plain widget, its content-rect-local pixels).
- `event.dx` / `event.dy` — drag delta since the last frame (drag handlers only).
- `event.button` / `event.key` / `event.mods` — which button/key/modifiers.
- `event.dt` — seconds since last frame (`on_tick` only).

So the minimap's click-to-follow reads `(pick.node "overview" {$int: event.x} {$int:
event.y})` and target-drag reads `(pick.world "overview" …)` — no globals, no `custom`.
Handlers that only write state (`set`) run inline (callback-safe); handlers that call
effectful intrinsics enqueue as usual. **Open (ties to §7.1):** whether a hot `on_tick`
is re-submitted each frame or runs as one resident `await`-ing process — deferred with the
other `on:tick`/`on:key` cadence questions.

> **Widget-level `on_click` / `on_hover` / `on_drag` LANDED** (`ariadne.cpp` `emit_node`, `widget.h`,
> `backend.h`, loader). Each is the same two-shape `on:` value (a name → host handler, or a program
> → state_exec) enqueued by the walk when the backend reports the matching per-item pointer state:
> `Backend::item_clicked` / `item_hovered` / `item_dragged` (ImGui: `IsItemClicked` /
> `IsItemHovered` / `IsItemActive && IsMouseDragging`; a mock/terminal backend defaults false).
> `on_click` is a one-shot edge; **`on_hover` and `on_drag` are CONTINUOUS** (fire every frame the
> item is hovered / being dragged), so a hover body should be idempotent. Sourcing from the
> backend's per-item state means these work wherever the backend has pointer input (native
> VTK-interactor **and** wasm) with no raw hit-test, and a disabled widget fires none of them.
>
> **`on_drag_start` / `on_drag_end` + the per-handler `event.*` scope LANDED** (extends the above):
> `on_drag_start` (`Backend::item_drag_started` / `IsItemActivated`) and `on_drag_end`
> (`item_drag_ended` / `IsItemDeactivated`) are the one-shot gesture EDGES (press begin / release).
> And every widget pointer handler now runs, when it is a **program**, with an `event` dict bound —
> `event.x`/`event.y` (pointer in the item's content-rect-local pixels), `event.dx`/`event.dy` (drag
> delta), `event.button` (1-based) — via `Backend::item_pointer` (ImGui: `GetMousePos -
> GetItemRectMin` + `GetMouseDragDelta`), threaded through the queued action and bound in the action
> env by `submit_action`. So a widget handler reads its own local coordinates directly; the
> **document-level `on_key` / `on_pointer` residents** (§7.1) remain the way to see the raw pointer
> stream (`kind/key/mods/x/y/dx/dy/button/clicks/repeat`). A bare-name handler still routes to a host
> C++ handler and carries no payload.

### 4.7 Executor selection + per-frame lifecycle + degradation

- **Compile (load, once):** parse the document; compile each expression slot to
  `value_t` (s-expr via `parse()`, YAML via `yaml_to_value()`); classify the slot and
  validate against its environment (read-only slots reject effectful symbols at load);
  cache the `value_t` and pool a reusable `evaluator_state` for hot per-frame slots.
- **Per frame (draw callback):** the walk evaluates every read-only slot on the one
  long-lived sync `stackless_evaluator` via `run(state, CAP)`, fail-safe on
  CAP-exceeded. State reads hit `cvc::state` directly; widget writes go through
  `state-set` (coalesced publisher). No scheduler touched on the draw thread.
- **Action fire (during the walk):** never inline. Fast path enqueues an intent;
  general path calls `execute(ast, opts)→pid`.
  > **Program `on:` LANDED** (`ariadne.cpp`): an `on:` value that starts with
  > `(` — an s-expression, exactly like a computed `bind:`/`tooltip:` — is a **state_exec program**
  > run at `Runtime::drain()`, not a bare event name. So a flag toggle / reset is **pure `.ari`**,
  > no C++ handler (`on: (state-set "paused" (if …))`). It shares one bounded runner with the
  > `init:` lane (`run_scoped_program`): the full intrinsics env, writes chrooted to the widget's
  > (mount-aware) prefix, capped per activation by a deterministic **5 000-step** guard (§7.4) plus
  > a generous wall-time + 256 KiB backstop (§7.4's 1 ms is a soft target, not a safe hard kill —
  > wall-time ≠ steps, so a context-switch would flakily trip it on a legit tiny action), fail-safe
  > (a parse/runtime error warns once via `take_reactive_warnings`, never throws, never silently
  > no-ops). A bare `on:` name still routes to the host `Runtime::on(name, fn)` seam for capability
  > verbs. Tests: `AriadneAction.ProgramOn*`, `AriadneLoader.ProgramOnCapturedVerbatim`.
  > *Deferred:* the LONG-LIVED cross-frame async scheduler (a heavy action spreading over frames);
  > today each action runs to completion within its per-activation cap in one drain (like `init:`).
  > *Since landed:* actions and residents now run on the app's long-lived `app.exec_scheduler()`,
  > pumped by every `Runtime::drain()` across frames; only `init:` keeps a private synchronous
  > run-to-completion runner (`run_scoped_program`). See `docs/ARIADNE.md` §2.
  > **Host intrinsics in a program LANDED** (`register_action_intrinsics`): a host binds native fns —
  > e.g. nav verbs `(nav-step)` / `(nav-arrived)` — that a program `on:` (and `init:`) may call, so a
  > program can invoke a host capability AND compute over live host state inline. Applied when each
  > program-lane env is built, after the standard `register_intrinsics` (never the default-deny
  > reactive read lane). A synchronous drain-thread call, so an async-host mutation ENQUEUEs.
  > Test `AriadneAction.HostIntrinsicCallableFromProgram`. (A bare-name `on:` + `Runtime::on` still
  > works for a fire-and-forget verb.)
- **Main loop / `tick()`:** (1) `host.drain()` performs queued imperative work on the
  owning thread **before** tick; (2) sim advances; (3) fresh state published; (4) the
  action scheduler drained with a per-frame budget (`run(max_steps=BUDGET)` or a
  bounded `while(has_runnable() && n++<BUDGET) step()`) so a long action spreads over
  frames. The scheduler is **long-lived across frames** (never rebuilt), so
  `evaluator_state`, sleep timers, watch last-values, and messages survive.
- **Which action driver (Q2 — async is the target):** the action lane is built on the
  **async schedulable executor** (`async_stackless_evaluator` + `async_scheduler`), and
  we invest to make it **fully first-class early** — even where that means *adding the
  missing functionality* today's `async_scheduler` lacks (sleep, inter-process
  messaging, state-configured settings, and true intra-step preemption; today it
  internally steps a sync stackless evaluator and yields only between scheduler steps).
  `await` is therefore available to actions from day one (e.g. a long
  `scene.regenerate` suspends instead of consuming drain budget). The sync scheduler
  stays as a fallback only for a build without the async/coroutine path; the two are
  result-identical over the same `value_t`, so this is a driver choice, not a semantic
  one. **Bringing the async executor to parity is a P0/P1 workstream, not a P4 nicety.**
- **Scheduler instance & isolation (decided — one app-wide, namespaced per document):**
  there is **one** long-lived `async_stackless_evaluator` + `async_scheduler` for the whole
  host (owned by `cvc::app`, or a small service hung off it), **not one per `.ari` document**.
  Every document's program lanes (`init:` / action `on:` / `on:tick`·`on:key` residents /
  spawned processes) schedule on that single cooperative timeline (*as built:* all but `init:`,
  which runs each script to completion on a private synchronous scheduler that shares only the
  app's lock manager; `docs/ARIADNE.md` §2), so cross-document
  coordination (a shared sim world, `spawn`/`msg` between documents) is intrinsic and the
  whole-host state_exec time budget is enforced at **one** per-frame pump — not N pumps that
  each independently claim a full slice. Isolation is preserved by **namespacing on the shared
  scheduler**, not by separate instances: each `Runtime` registers an **owner scope** (a
  process-group tag + its host intrinsics) whose processes are (a) **chrooted per-process** to
  the document's mount prefix (§4.8 / §7.8 — chroot is enforced by the `intrinsics_context`,
  not the scheduler, so it is unaffected by sharing), and (b) evaluated in a **per-document
  child env** over a shared, immutable base (`make_default_environment` + stdlib + host
  intrinsics loaded **once**), so one document's `defun`/`defclass`/vars stay invisible to
  another. Tearing down a `Runtime` **reaps its process group** (`kill` all owned processes,
  drop their inboxes) — the one hazard a shared scheduler adds is that a parked
  `(msg-recv)`/`(await)` from a closed document would otherwise linger forever. The reactive
  **READ lane stays a separate, per-`Runtime`, synchronous `stackless_evaluator`** and is
  **never** placed on the shared scheduler: per-frame predicates must return instantly, so a
  suspended predicate is disallowed by construction (the read lane keeps its default-deny
  special-form gate excluding `await`/`async`/`spawn`/`msg`). **"Schedule everything on the one
  scheduler" therefore means every _program_ lane — not the read lane.** Finally, the
  scheduler's message-delivery / wake path must be **thread-safe**: the pump runs on the
  UI/owning thread, but an external async result (e.g. a nav step on `app.computePool()`)
  resolves an `(await …)` / `(msg-recv …)` by **`msg-send`-ing from a worker thread**, so the
  inbox enqueue + ready-transition must be an MPSC-safe operation, not a bare same-thread
  mutation.
- **Degradation:** `CVC_ENABLE_IMGUI=OFF` → draw walk skipped, no predicate/`fmt`
  evaluated, scene still renders; scheduler + state tree still run headless so
  non-UI-triggered actions keep working. Python host → identical `value_t`/scheduler
  model (both hosts run the *same* libcvc `state_exec`), covers the declarative subset,
  delegates `custom` draw leaves to C++ — no semantic drift.

### 4.8 Sandboxing — per-panel chroot (Q4)

Each panel / included unit runs its programs under an **`apply_chroot` to its own state
subtree**: a unit's expressions and actions see `some.tunable` resolved *relative to that
panel's subtree*, so a reusable unit can't accidentally read or clobber a sibling's
state, and two includes of the same unit are naturally isolated. **Chroots nest** — the
loader chroots an included/loaded unit's handlers to a deeper path (§7.8.7). The full
mechanics — that chroot is enforced by the per-program `intrinsics_context`, not the
scheduler — are in **§7.8**.

Because a chroot hides everything outside the panel's subtree, cross-panel reach is
**explicit**, two ways: (1) the enumerated `window.*`/`scene.*` intrinsics operate on
document-global targets by design; (2) a **leading `/`** on a bind (`/cvcgl…`) reaches
app-root-absolute state. **Correction (grounded):** `/` is **not** a state-path feature —
`state_exec`'s separator is `.` and the intrinsic layer strips leading separators, so a
`/`-path handed to `state-get` still resolves *inside* the chroot (`CannotAccessOutsideChroot`).
The loader therefore realizes a `/`-bind through a **second, un-chrooted resolver** (a `ctx`
at the app root) or a **transparent link node** (`state::linkTo`, the sanctioned cross-subtree
mechanism) — never by passing the string through the chrooted intrinsics (§7.8.2–7.8.3). So
the default is sandboxed and local; reaching outside is possible but must be written
explicitly, never by accident. (Chroot granularity is settled as **per-panel, nestable**.)

---

## 5. Worked examples

### A — `bunny_shadow` (fully declarative)

```yaml
ui: 0.2
viewer: main
prefix: auto
menubar:
  - menu: Scene
    include: scene_menu
    args: { scene: main, panel_open: ui.scene, lighting_open: ui.lighting }
windows:
  - panel: scene
    scene: main
    open_bind: ui.scene
  - panel: stage_lighting
    rig: bunny
    open_bind: ui.lighting
```

~15 lines reproduce the Scene menu, Scene panel, and the full Stage-lighting panel —
all inside the two `ui::` composites.

### B — `nav_city_swarm` **and** `nav_city_drive` from one unit + 8 args

The two demos are byte-identical except **8 parameters**. Each becomes ~10 lines of
`args:` over one shared `nav_scene` unit:

```yaml
# nav_city_drive.ari
ui: 0.2
viewer: main
include: nav_scene
args:
  title: "Convoy controls"
  noun: vehicles
  count_label: vehicles
  count_range: [6, 600]
  count_default: 60
  targets: 6
  status_fmt: "%d vehicles · %d convoys · belief %s"
```

`nav_scene`'s body is the shared UI: `sim_controls_menu` + `view_menu` + `scene_menu`
+ `camera_menu`; the `nav_control_panel` window; a `minimap_pip` (`custom`) with
`targets`; a `text_hud` status line; and the two `panel:` composites.

### C — expressions & actions in action

```yaml
- menu: Sim
  items:
    - menu_item: Paused
      bind: sim.paused
    - menu_item: Step
      on: sim.step
      enabled_when: { "=": [ {$: sim.paused}, "true" ] }     # nested-YAML predicate
    - menu_item: Regenerate world
      on:                                                     # program on the async lane
        do:
          - { if: [ { "=": [ {$: sim.paused}, "true" ] },
                    { await: [ { scene.regenerate: [ {$int: sim.seed} ] } ] },
                    { sim.restart: [] } ] }
- button: Apply / Restart
  on: |                                                       # s-expr form, same result
    (begin (state-set "sim.speed" (str 1.5))
           (state-set "sim.paused" "false")
           (sim.restart))
```

---

## 6. Coverage — honest scope

With the widget DSL alone, ~7 of 10 demos are fully declarative (`bunny_shadow`,
`volren_bunny`, `volslice_bunny`, `terrain_lab`, `lsystem_forest`, `lsystem_coast`) and
the 3 nav demos each need one `custom:` node for the minimap. **Adding the scene-graph
section (§9) closes that gap:** the minimap becomes a declarative `view_embed` over a
mirror viewport, so **all 10 demos are describable.** The only residual host hooks are
narrow and well-fenced — streamed per-frame geometry (`source: stream`) and fully custom
GLSL (`shaders:`). The Python host covers the declarative subset (no C++
`custom_drawlist`/`invisible_button`); the C++ host covers everything.

---

## 7. Open questions — resolved

Prior rounds resolved Q1 (typing, §4.3), Q2 (async driver, §4.7), Q4 (chroot, §4.8). The
five state_exec-specific questions are now closed, plus one new requirement (`requires:`, §7.6).
Each resolution is grounded in the real `state_exec` code — including the **gaps a UI runtime
must close** (flagged inline; they feed §8 phasing).

### 7.1 `on:tick` / `on:key` handlers — one resident awaiting process per handler ✅

Each `on:tick`/`on:key`/`on_*` handler is compiled once and submitted **once** as a single
long-lived process that parks on an event and is woken per fire — *not* re-submitted
(`execute(ast)→pid`) every frame/keystroke. This kills the per-fire allocation/re-parse on the
hottest paths and matches the "long-lived scheduler across frames" contract (§4.7). The body
compiles to an await-loop `(while t (let ((event (msg-recv "ui.ev.<node>.<kind>"))) …))`:
`msg-recv` suspends the process (`scheduler::receive_message` sets `recv_path`, status →
`waiting`; `select_process` skips it — it does **not** poll); the host wakes it by draining the
typed queue (§7.2) into `deliver_to_receivers(path, event)`, which patches the parked result and
marks the process `ready`. The per-fire payload (`event.x`/`event.dt`, §4.6) rides *as the
message value*, so the per-handler event scope falls out of the same mechanism.

> **Gap (P0/P1, not a nicety).** The resident-await pattern is proven on the **sync scheduler**
> (tests `ReceiveMessageSuspendsProcess`, `DeliverToReceiversWakesProcess`, `SleepAndWake`).
> The **async lane §4.7 targets does not have it**: `async_scheduler` lacks
> `receive_message`/`deliver_to_receivers`/`sleep`, and `intrinsics_context.sched` is hard-typed
> `scheduler*` with no shared base, so intrinsics can't even bind to the async lane. Bringing
> residents to the async executor *is* the sleep/messaging/preemption parity work already scoped
> P0/P1 in §4.7 (port `recv_path`/`inbox`/`deliver_to_receivers`; re-type `sched` to a base).
> Until then residents run on the sync fallback — result-identical over the same `value_t`.

### 7.2 Intent transport — a dedicated typed thread-safe queue ✅

A dedicated **typed, thread-safe intent queue**, not request-node writes into state. It carries
`{intent-kind, args (value_t / native handle), origin-pid, origin-path}` records, drained by
`host.drain()` **before** `tick()` (§4.7). Two reasons over state-node writes: (a) imperative
ops legitimately carry **live handles** (a `view*`, a picked node id, a GL resource) that a
`state-set` would have to stringify and reconstitute — lossy/unsafe; the typed queue moves them
by value/pointer; (b) it preserves the ordering/identity of effects that state coalescing would
collapse. Simple flag toggles stay plain `state-set` writes (§4.5). The same queue is the
**wake channel for §7.1** — draining a UI event calls `deliver_to_receivers` for that handler's
resident process — so one mechanism carries both host→handler events and handler→host effects.

### 7.3 Predicate / action env — stdlib by default, reduced env + limits as the safety valve ✅

Expose the **full stdlib (string/math/collections) by default** in *both* the read-only predicate
env and the action env; bound cost/abuse with per-program limits (§7.7) and a **reduced env**,
not a permanently thin surface. `create_state(expr, env)` uses a non-null `execute_options.env`
**directly** with no fallback to the builtins global, so a hand-built env is a true sandbox; a
locked handler gets an env cloned to only whitelisted names (`import_module` also takes a
`specific_fns` subset filter).

> **Caveat that shapes §7.6/§7.7:** special forms (`if`/`let`/`lambda`/`defun`/`eval`/`quote`)
> are name-dispatched **before** any env lookup, so they **cannot be revoked by env pruning**.
> Denying dynamic code (`eval`/`lambda`/`defun`) in a locked handler needs an evaluator-level
> denylist keyed on a "restricted" flag, not a thinner env.

### 7.4 Budgets — concrete but tunable, profiled against the heaviest demos ✅

Two distinct budgets (`scheduler::run(max_steps,max_time)` is the shared per-*tick* advance;
`process.max_*` are per-*handler* ceilings — see §7.7):

| Budget | Where | Provisional default | Tunable via |
|---|---|---|---|
| **CAP** — per-frame read-only walk | `run(state, CAP)` over all predicate/`fmt` slots | **50,000 steps/frame**, ~**2,000/slot**, soft **2 ms** | `state_exec.defaults.frame_cap_steps` |
| **BUDGET** — per-tick action drain | bounded `run(max_steps=BUDGET)` | **20,000 steps/tick**, soft **4 ms** | `state_exec.defaults.tick_budget_steps` |
| **Per-handler / activation** | `execute_options.max_*` | **5,000 steps**, **1 ms**, **256 KiB** *per activation* | `state_exec.schedulers.<id>.*` |

> **As-built (2026-09).** The reactive read lane's caps are the compile-time constants
> `kMaxSteps = 100,000` steps/eval, `kMaxSeconds = 5 ms`/eval, and `kFrameBudgetSeconds = 10 ms`
> aggregate/frame (`src/cvc/ariadne/ariadne.cpp:603-605`) — the per-frame aggregate is **10 ms**,
> not the 2 ms provisional above, and these live in `ReactiveEngine`, so they are **not** yet
> tree-tunable. The per-activation action caps are `kActionMaxSteps = 5,000` / `kActionMaxSeconds =
> 0.1 s` / `kActionMaxBytes = 256 KiB` (`ariadne.cpp:1382-1384`) — the time ceiling is **0.1 s**, not
> the 1 ms provisional above; the action pump is soft-capped at `kPumpMaxSeconds = 0.1 s`
> (`ariadne.cpp:1442`) and each resident step at `kResidentStepSeconds = 0.05 s` (`ariadne.cpp:1497`).
> The `scheduler::load_settings()` tunability below applies to the scheduler's own run budgets, not to
> these `ReactiveEngine` constants.

All numbers are **provisional pending profiling** against **`terrain_lab`** (predicate-dense),
**`lsystem_coast`**, **`nav_city_swarm`**. Tunability is already wired: `scheduler::load_settings()`
resolves `state_exec.schedulers.<id>.<key>` → `state_exec.defaults.<key>` → fallback, so budgets
are hot-adjustable from the state tree. Note `max_steps` counts evaluator **micro-steps**, so a
single native `map`/`reduce` over a big list is one un-preemptible step — a wall-time hazard to
watch in profiling that step-count alone won't bound.

### 7.5 Error surfacing — both silent fail-safe + log AND an in-UI badge ✅

Both, complementary:

- **Silent fail-safe + log (always on).** A limit breach already `kill_process(proc, reason)` →
  `status=killed`, `exit_error` (`max_steps_exceeded`, `time_limit_exceeded`, …); the tick keeps
  running for every other handler. **Required fix:** `execute_process_step` calls `evaluator_.step()`
  with **no try/catch**, so an undefined-symbol / runtime throw from one handler propagates out of
  `run()` and **aborts the whole frame** — wrap it and convert a throw into
  `kill_process(proc, "error: "+what)`. Log `exit_error` once per (handler, reason).
- **In-UI badge (authoring aid, flag-gated).** Behind `ui.debug.badges` / `CVC_UI_DEBUG`, the node
  owning a killed handler renders a small error badge reporting the reason, node/handler id, and
  (for `error:`) the thrown `what()` — read from a typed error record pushed onto the intent queue
  (§7.2, cross-thread-clean) rather than racing `get_process_info` on a just-killed pid. Off by
  default in shipped demos.

### 7.6 `requires:` — capability declaration (load-time preflight)

> **Status (2026-10-20):** the whole-document gate is built, and so are the auto-derived
> warnings (`AppRuntime::load`, `inc/cvc/ariadne/requires.h`, `docs/ARIADNE.md` §5.7).
> Entries may also be §16.3 capability tokens (`gl.scene`, `gl.scene.shaders`, `gl.ui.shaders`, `raster.bitmap`,
> `term.kitty`, …) or widget types, and `{name, optional: true}` warns instead of failing.
> Programs and predicates can ask with `(has? "name")`. **Not yet:** per-program and per-unit
> `requires:`, strict mode, the reduced-env (sandboxed) check, and per-widget `fallback:`
> (§16.3).

**Problem.** Symbols resolve at **eval time**, and an unbound one **throws** (`"undefined symbol:
…"`) — never nil. So a user-extended demo or custom UI that calls an intrinsic missing in *this*
build/host (or pruned out of *this* handler's reduced env) fails **mid-handler on first fire**,
deep in a frame (and, per §7.5, currently aborts the frame). `requires:` moves that to **load**,
fails fast, and names exactly what is missing.

**Contract.** A program / handler / unit may declare `requires: [name, …]`. At load — after the
handler's target env is assembled — the loader checks each name against the **exact env that
handler will run in** (read-only walk env for predicates, action env for `on:`/`on_*`, the
*reduced* env if sandboxed, §7.3): `ok(n) = target_env.lookup(n) != null || is_special_form(n)`.
Checking the *target* env (not the global builtins) also catches "exists in the build but pruned
out of this sandbox." Failures are collected into **one** precise error — name(s), where declared
(document / unit / node id), which env. Preflight is pure lookup: cheap, deterministic.

- **Auto-derive (default when `requires:` absent):** statically walk the compiled `value_t` tree
  for applied head symbols, then subtract to get *free* heads — exclude special forms, **stop at
  `(quote …)`**, subtract `lambda`/`defun`/`let`/`for`/`set` bound names and self-defined
  functions.
- **Explicit `requires:` (authoritative):** the scan is a **lower bound** — blind to
  macro-expanded heads and **indirectly-applied** names (a symbol handed to `apply`/`map`/`send`).
  An explicit list adds what the scan misses; **strict mode** warns when `scanned ⊄ (declared ∪ env)`.
- **Scope:** per-program (one slot), per-unit (an `include`/`repeat` unit, checked in its chroot
  env), and whole-document (a top-level gate: "this custom UI needs intrinsics your build lacks").

```yaml
ui: 0.2
requires: [ state-get, state-set, pick.world, scene.set ]   # whole-doc gate: fail load if build lacks any
windows:
  - custom: minimap_pip
    on_drag:
      requires: [ pick.world ]        # explicit
      do:
        - { set: [ sim.target, { pick.world: [ "overview", {$int: event.x}, {$int: event.y} ] } ] }
    on_hover:                         # no requires: → auto-derived {pick.node}; runs in a reduced read-only env
      do:
        - { set: [ ui.hover.node, { pick.node: [ "overview", {$int: event.x}, {$int: event.y} ] } ] }
```

### 7.7 Per-handler `limits:` & sandboxing

Each handler spawns with an `execute_options` carrying its own ceilings; `check_limits(proc)`
runs **after every micro-step** and, on first breach, `kill_process(proc, reason)` — leaving the
tick running for others (this **is** the §7.5 fail-safe).

| Field (0 = unlimited) | Meaning | Enforcement state |
|---|---|---|
| `max_steps` | evaluator micro-steps | **live** |
| `max_time` (sec) | wall-clock over running slices | **live** |
| `max_memory` (bytes) | per-pid state-write bytes | **DEAD lever — must wire first** |
| `max_messages` / `max_message_bytes` | `msg-send` accounting | live |

Three gaps a UI runtime must close: **(a)** `max_memory` never fires — `memory_tracker::record_write`
has zero production callers, so `state-set` intrinsics must call it before the budget means
anything; **(b)** `check_limits` is **lifetime-cumulative**, so a resident handler (§7.1) would
self-terminate after a few frames under a raw `max_steps` — capture `{steps0,time0}` at each wake
and bound the **per-activation** delta (keep the lifetime limit as a coarse backstop); **(c)** a
bare `scheduler::execute()` bypasses `resource_policy` (defaults/clamps apply only on the
`exec_coordinator::submit` path), so the runtime must submit through the policy or apply §7.4
defaults itself.

```yaml
- custom: expensive_overlay
  on_tick:
    limits: { max_steps: 5000, max_time: 0.001, max_memory: 262144 }   # per activation
    env: read_only               # reduced env: state-get + stdlib; NO state-set/spawn/kill
    requires: [ state-get ]
    do:
      - { set: [ ui.overlay.fps, { fmt: [ "%.1f", {$: sim.fps} ] } ] }
```

Reduced env + limits + `requires:` compose into a real sandbox for an untrusted/user-added
handler: the env is a **capability floor** (the handler literally can't name `state-set`/`spawn`);
a `restricted` flag adds the evaluator-level special-form denylist (§7.3) to deny `eval`/`lambda`/
`defun`; `max_*` are the **cost ceiling**; the try/catch wrap (§7.5) is **fault containment**; and
the kill's `exit_error` feeds both the log and the badge.

**Remaining sub-questions** (fine-grained, not blocking): kill-and-respawn vs deactivate-and-reset
for a resident that overruns its activation; whether `max_memory` wiring is in the first cut or
ships documented-but-inert; and channel-name uniqueness for `ui.ev.<node>.<kind>` across nested
chroots.

### 7.8 How a handler is scoped — chroot root, tree access, uid/gid, where it lives

Grounded in the real `state_exec` code, with one **correction** to the §4.8 model.

**7.8.1 The scoping seam is the `intrinsics_context`, not the scheduler.** `scheduler::execute()`
copies `execute_options.root_path` into `proc.root_path`, but that is a **passive record** (fork
inheritance + migration only); the scheduler **never calls `apply_chroot`**, and its single shared
`evaluator_` has no per-process root. **All chroot lives in a per-program `intrinsics_context`.**
Per handler the loader must: build a fresh `ctx`; `apply_chroot(ctx, tree_root, root_path)`
(re-bases `ctx.root` onto the subtree node, *creating* it); `register_intrinsics(env, &ctx)`
(binds every intrinsic as a closure capturing `&ctx`, which must outlive the eval); pass `env` as
`execute_options.env`. (This is what the chroot integration **test** does; `pycvc_exec.cpp` reuses
one full-tree ctx — a UI must follow the test, one ctx+env per handler.)

**7.8.2 Default access = its own `ui` subtree; no absolute escape at the intrinsic layer.** Wire
each unit's handlers with `root_path = "ui.docs.<doc>.panels.<panelId>"` (or `ui.docs.<doc>`). The
handler then gets the full state-op surface **chroot-gated to its own subtree**
(`state-get/-set/-exists/-children/-delete`, `state-data-get/-set`, `state-watch/-unwatch`, expiry,
messaging) — every path-taking op resolves through `ctx.root`. **There is no `/` escape at the
intrinsic layer:** `SEPARATOR` is `.`, leading separators are stripped, so a `/`-path still
resolves *inside* the chroot (`CannotAccessOutsideChroot`). §4.8's `/` is therefore a **loader
construct** (a second un-chrooted resolver, or a link node), not a state-path feature.

**7.8.3 Cross-subtree reach = link nodes.** `state::linkTo(target)` marks a node as a reference
resolved against the **app root**; `transparent` + `setLinkWritable(true)` route reads/writes
through. Place named holes inside the unit subtree (`ui.docs.d.panels.p.shared → app.shared`) so a
handler touches shared state through **auditable links** while everything else stays sandboxed.

**7.8.4 uid/gid gate nothing locally.** They ride on the process and copy to children, but the
local scheduler enforces **no path ACL** (guide §10 "Local Sovereignty"): the chroot is the
addressing boundary. uid/gid are identity for auditing + the cluster-consensus write boundary +
leader-gated cross-node admin; `resource_policy` (§7.7) bounds cost, not paths. **The UI sandbox is
chroot + reduced env + limits, not uid.**

**7.8.5 Two shared-state footguns.** *Messaging is not chroot-scoped* — `deliver_to_receivers` keys
on the raw path string, so §7.1 event channels must be namespaced per unit
(`ui.docs.<doc>.ev.<nodeId>.<kind>`) or a bare `"clicked"` crosses units. *`state-watch` has one
shared watch root* — mixing handlers of different chroots on one scheduler mis-resolves watched
paths (last-writer-wins); give each chroot its own scheduler, or pin one fixed watch root per doc.

**7.8.6 Where running handlers live — and the observability gap.** Handler bodies are `value_t`
ASTs held only in the scheduler's in-memory `processes_` map — **not in the state tree.** The
tree's only `state_exec` footprint is scheduler *config* (`state_exec.defaults.<key>`,
`state_exec.schedulers.<id>.<key>`). Status is API-only (`get_process_info`/`ps`), and **`exit_error`
is dropped** (`process_info` has no such field) — a UI sees `status==killed` but not why.
**Recommendation (badges §7.5) — a per-pid observability node.** Publish, **outside any unit chroot**,
one node per live process (all keys are `value()` strings — the channel `json()`/`save()`/replication
carry, *not* `data()` which wouldn't survive a viewer hop):

```
state_exec.schedulers.<id>.processes.<pid>.status           spawning|running|blocked|killed|terminated
state_exec.schedulers.<id>.processes.<pid>.exit_error       ""|max_steps_exceeded|time_limit_exceeded|error:<what()>
state_exec.schedulers.<id>.processes.<pid>.step_count       cumulative micro-steps
state_exec.schedulers.<id>.processes.<pid>.{uid, node, kind, last_activation}
```

`node` = the owning `ui.docs.<doc>.tree.<id>` (the loader knows it when it wires the handler); `kind` =
`on_tick|on_key|on_click|action|load-preflight`. **Four write points, nowhere else:** *spawn* (create,
`status=running`, stamp identity); *step* (bump `step_count`/`last_activation` **once per activation
slice**, not per micro-step — badge liveness, not instruction granularity); *kill* (the §7.5 wrap sets
`status=killed` **and** `exit_error=reason` in the same critical section — this is the write that closes
the dropped-`exit_error` gap, durable the instant the kill happens); *terminate* (`status=terminated`,
then `state-expire`). Lifecycle bounded by the process: expired at terminate, a killed node lingers a
few seconds so a once-per-error badge can read it, residents persist for the doc.

**Badge binding.** The node is under `state_exec.*`, not `ui.docs.*`, so a chrooted panel can't name it
(§7.8.2). The loader places a **read-only transparent link** inside the panel chroot
(`ui.docs.<doc>.panels.<p>.badge_src → state_exec…processes.<pid>`, `setLinkWritable(false)`); the badge
then `bind:`/`state-watch`es `badge_src.status`/`.exit_error` **like any widget** (§11.3) — live
re-resolve, so a kill flips the badge the next frame, and the panel can't scribble back. This is the
same **live** (link) vs **snapshot** (decode-once) distinction as `state://` sources (§13); a badge
wants live. *(The `STATE_EXEC_PORTING_PLAN` already stores handler closures as state subtrees —
`__signals__.handlers`, `__watches__` — so this is the sanctioned direction; it needs no new API beyond
writes the scheduler is positioned to make.)*

**7.8.7 One env, no runtime re-chroot.** `fork` inherits `root_path`/`uid`/`gid` + the parent's
`global_env`. There is **no runtime nested-chroot API** — a deeper scope is a fresh `apply_chroot`
to a deeper path *at wire time*. §4.8's "chroots nest" means the loader chroots an included/loaded
unit's handlers to the deeper `ui.docs.<doc>.includes.<id>` path (§12), not in-evaluator nesting.

---

## 8. If we build it — suggested phasing

- **P0 — declarative core + the unified widget model + state binding:** the one widget node
  (§3.0) with `frame:`/`layout:`/`size:`; the **root promoted to a widget** with `root.layout: free`
  (desktop, the default) vs tiled `horizontal`/`grid`/`stack` (loader-computed rects, `ImGuiCond`
  arbitration, movability-by-depth, §3.9); the **table-backed layout engine** (Qt VBox/HBox/grid/form/
  stack → `BeginTable`/`SameLine`/`BeginChild`, size policies, spacers); leaf widgets with
  `bind: <path>`; modifiers; the `ui.docs.<doc>` state-tree layout (§11) and the three bind cases
  (relative / `/`-absolute-via-loader / scene-qualified). Promote the target demos' tunables to
  `cvc::state`. Ship `bunny_shadow`, `terrain_lab`, `lsystem_*`, `volren/volslice` from YAML. C++
  loader in libcvc; `enabled()==false` no-op path. **The dynamic-DOM reconcile boundary** (§11.5.1 —
  one between-frames commit; the walk reads a stable tree) is foundational here. Also foundational: the
  **`meta:` block + `min_libcvc` gate** (§3.1a — *prereq:* generate `cvc_version.h` from `PROJECT_VERSION`,
  fixing the stale `CVC_VERSION_STRING`) and **Layers 1–2 validation** (§15: `yaml-cpp` + the JSON Schema;
  add the `nlohmann-json` + `json-schema-validator` recipes; `ari validate --structural-only` + the
  string API). Layer-3 semantic validation folds into P1/P3 (`requires:`, cycle guard, truthiness lint).
- **P1 — state_exec read-only lane:** `yaml_to_value()` + `parse()` dual surface with
  the round-trip test; `visible_when`/`disabled_when`/`enabled_when`/`fmt`/`options`/
  `repeat.count` on the sync `stackless_evaluator` with `CAP` + fail-safe; the `{$int:}`
  sugar and predicate linter; the **`requires:` preflight** (§7.6) and per-handler
  **`limits:`** (§7.7); the **`execute_process_step` try/catch wrap** so one bad handler
  can't abort the frame (§7.5).
- **P2 — state_exec action lane:** the **typed thread-safe intent queue** (§7.2) + UI
  intrinsics; `on:` fast path (enumerated) and general path (program); `drain()` before
  `tick()`; `on_change:` via watches; **resident awaiting processes** for `on:tick`/`on:key`
  (§7.1) with the **per-activation limit baseline** (§7.7). Standardize the deferred-apply
  that demos hand-roll.
- **P2-prereq — `state_exec` parity (the gaps this review surfaced):** port
  `receive_message`/`deliver_to_receivers`/`sleep` onto `async_scheduler` and re-type
  `intrinsics_context.sched` to a shared base (unblocks residents on the async lane, §7.1);
  wire `memory_tracker::record_write` into the `state-set` intrinsics (activates `max_memory`,
  §7.7); the `restricted`-flag special-form denylist for sandboxed handlers (§7.3). These are
  libcvc `state_exec` changes the DSL depends on — sequence them with P1/P2.
- **P3 — composition + modularization + escape hatches:** `units`/`include` (args, null-drop,
  PushID, recursion guard), `repeat`; the per-handler chroot wiring (one `intrinsics_context` +
  `apply_chroot` + `register_intrinsics` per handler, §7.8) and namespaced `ev.*` channels; the
  **`uri_resolver` + scheme-handler registry** (§13: `file://`/`state://`, the `image_file_io`-style
  registry, the temp-file bridge, the per-pid observability node §7.8.6a); **`load:` URI-based sub-UI /
  sub-scene fragments** (§12, mount prefix + own chroot + cycle guard + hot-reload); the **id-keyed
  dynamic-DOM reconcile** (§11.5: edge-gated reloads, self-echo guards, the max-reconcile budget) and the
  **"Ari browser"** shell (§11.5.4: a `load:` bound to `ui.nav.current`, a state-held history stack,
  back/forward/go actions); `custom:` host nodes. Ship swarm/drive-from-one-unit.
- **P3b — HTTP + pycvc + host handlers (§13.6, §14):** the built-in **`cvc::net` `http(s)` handler**
  over the already-packaged libcurl+OpenSSL (+ the wasm `emscripten_fetch` backend; the Haiku curl/openssl
  recipe entries); expose `Exec.register_intrinsic` (already ~present) + `register_uri_handler` (Python
  *override*); factor the shared PyObject wrapper out; add the `py_to_value` **`bytes` branch** and a
  **temp-file helper** (blockers for binary URI handlers).
- **P4 — scene graph (§9):** the `scene:` block — nodes/sources/materials/lights/chrome bound to state;
  the ownership-tree loader; the **streamed-source contract** (§9.9: build-once + atomic-`shared_ptr`
  latest-snapshot + `updateVertices`-on-render-thread, `{stream:}` and `state://…?data` live, the **opt-in
  pinned zero-copy vertex/color path** §9.9.3a, the **texture channel** + **ffmpeg video** (an **LGPL
  decode-only** ffmpeg build → no license boundary, §9.9.12a; general = linked-libav*/WebCodecs, GPL/exotic =
  ffmpeg subprocess/Worker Model 2, §9.9.12b; the pipe is v1, the **`cvc::ipc::shm_ring`** §9.9.12c is a
  later opt-in with its own A–D phasing — only worth it between our-own processes / a sidecar) +
  **render-to-texture** §9.9.11-13 [frameRGB now, GPU FBO-share follow-up],
  degenerate-collapse LOD, wasm inline fallback). Ship the volume/lsystem/terrain *scenes* — and the nav
  *agent stream* — from YAML.
- **P5 — views + RenderView bridge (§9.5):** `views:` over `ViewportManager`, camera
  modes/framing, `tags:`/`show:`/`hide:`. Stage **C first** (overlay-only `RenderView` per
  viewport — proves the wiring with zero ownership-tree change), then stage **B** (the
  ownership→traversal generator; prerequisite: unify `GeometryShape`/`GeometryNode` onto one
  `vtkPolyData`) and the per-view `override:` table. The `view_embed`/`minimap` widget with
  window↔region coupling + the `pick.world`/`pick.node` intrinsics — retiring the `custom`
  minimap.
- **P6 — transfer functions (§10):** the TF `data()`-channel model (control nodes / raw
  table), on-the-fly 1D LUT regen, wire `VolumeNode.handleStateChanged` to re-read its TF;
  reserve the nD `axes`/`primitives` shape. The `tf_editor` widget follows the ColorTable2
  port.
- **P7 — the `ari` loader/CLI + Python entry** over the `cvc::gl::ariadne` C++ loader; an `ari run
  city.ari` command launching a `.ari` document against a scene. Stage **A** (volumes onto `Shape` subclasses) lands
  as the traversal path matures.

---

## 9. Scene graph in the DSL

Declaring the root VTK scene in the *same* document as the widgets — so one `.ari` document
carries the scene's assets, nodes, lights, views, and the minimap, all bound to the same
state tree the widgets read. This is what makes the minimap a first-class widget instead
of a hand-built C++ escape.

> **Status — increment 1 landed (the parse + realize seam).** The `scene:` block now
> parses into a backend-neutral spec (`cvc::ariadne::Scene`, `inc/cvc/ariadne/scene.h`):
> `nodes:` (geometry/group, with `source.file`, `material` color/ambient/diffuse,
> `transform` position/rotation/scale — scalar scale = uniform — and `visible:` as either
> a literal bool or a state path), nested `children:`, `lights:`
> (kind/pos/target/cone/intensity or a named `rig:`), and `shadows:`. The loader is pure
> libcvc (no VTK); the cvcGL side realizes the spec into a live `SceneGraph` via
> `cvc::gl::ariadne::realize_scene()` (`inc/cvc/gl/ariadne/scene_realize.h`) — geometry
> nodes load their source and get transform + single-color material + initial visibility,
> group nodes are empty hierarchy nodes. Covered by 7 loader gtests
> (`AriadneScene.*`); the realizer is compile-verified against the real cvcGL/VTK headers.
>
> **Status — increment 2 landed (dynamic `visible:` sync).** A bound `visible: <path>` now
> tracks live `cvc::state`. The bind resolution rule is factored into one shared core header
> `inc/cvc/ariadne/bind.h` (`resolve_bind` + `read_or_seed`/`write`) that BOTH the widget
> `Runtime` and the scene binder call — so a widget `bind:` and a scene `visible:` on the
> same relative path provably resolve to one key (a checkbox and the mesh it shows stay in
> lockstep). `realize_scene(sg, scene, bind_prefix, warnings)` now returns a `RealizedScene`
> `{created, visibility}`; for each bound node it resolves the source path, sets the node's own
> initial visibility from the live source (falling back to the node default while the source is
> unset), and records a `cvc::ariadne::SceneVisibilityBinding` `{source_path, target_path,
> default}` — **pure state-path strings, no node pointer**, so a torn-down node can never be
> dangled into. The host calls `cvc::ariadne::sync_scene_visibility(app, realized.visibility)`
> each frame: it mirrors the source value into the node's own `<node>.visible` key, and the
> node's existing `state_object` machinery (`SceneNode::handleStateChanged` → `runOnMainThread`,
> inline on the owner thread) performs the `setVisible`. Visibility flows through the node's own
> state key — `cvc::state` stays authoritative (§9.1), so inspectors/replicated peers/scripts see
> the same value. **The scene `visible:` bind is a pure FOLLOWER** (`read_or`, non-seeding): it
> never seeds the shared source key, so whichever widget owns that key (a checkbox with its own
> `def:`) is the sole seeder and a co-bound widget's default is honored — the node's own default
> is a fallback only while the source is unset. To let a *bound* node still start hidden without a
> widget, `visible:` also accepts a map form `{ bind: <path>, default: <bool> }` (the scalar form
> is either a literal bool or a bind path). Poll (not a boost::signals2 watch) was chosen to match
> the widget layer's existing per-frame convention, avoid the dangling-callback teardown hazard,
> run on the render thread where `setVisible` is safe, and future-proof `visible:` becoming an
> expression. 15 core `AriadneBind.*` gtests (no VTK — resolve rules, read/seed vs non-seeding
> read, the source→node-key mirror, follower/no-seed semantics, and the shared-key property) plus
> a loader test for the map form; realizer + `ariadne_hello` wiring compile-verified against the
> real cvcGL/VTK/ImGui headers. The shipped `hello.ari` demonstrates it end-to-end with **no
> external asset**: a `scene:` node sources `stanford.bunny` (libcvc's embedded Stanford bunny —
> `read_geometry("*.bunny")` returns it, 34835 verts / 69473 tris, verified) with `visible:
> demo.show_mesh`, the same path the "Show mesh" checkbox writes, so the box hides/shows the bunny.
>
> **Status — increment 3 landed (volume nodes + lights + rigs + shadows).** `realize_scene` now
> builds three more kinds. A `type: volume` node loads via the read-on-construct
> `cvc::volume(app, source_file)` and `sg.addGraphics(id, vol)` → `VolumeNode` — which self-applies
> a default grayscale transfer function, so it renders with no config; being a `GraphicsNode` it
> reuses the same transform + `visible:` path as geometry (a `color:` has no single-actor analog on
> a volume, so only `ambient`/`diffuse` map, and only when the node is styled; a `volume:` block now
> adds a transfer function + shading — see increment 6). The `lights:` array
> realizes into `cvc::gl::LightNode`s: `spot`/`fill` use position + target + cone, `directional`
> uses `azimuth`/`elevation` (a compass sun — `SceneLight` gained `color`, `azimuth`, `elevation`),
> all wrapped in `beginLightBatch`/`endLightBatch` — which is a *correctness* fix, not just perf
> (`setPosition` fires `transformChanged`, not `lightsChanged`, and `addLight` applies the light set
> before the move, so the batch's single final `applyLights` is what bakes the right position). A
> `rig:` realizes a `cvc::gl::StageLighting` preset (`three_point`/`overhead`/`dramatic`/`flat`,
> mapped explicitly since `presetName()` is hyphenated), framed to `computeGraphicsBounds()` and
> **owned by `RealizedScene`** (its dtor removes its lights, so it must outlive the loop). `shadows:`
> → `sg.setShadowsEnabled` (guarded — warns if there's no shadow target yet). `hello.ari` gains a
> directional sun + shadows over the bunny. 3 new loader gtests (light color/az/el, defaults,
> volume-node parse); realizer + demo compile-verified against real cvcGL/VTK headers.
>
> **Status — increment 4 landed (local transforms via node nesting).** A node's `transform:` is now
> a **local** transform: children are realized UNDER their declared parent (via
> `parent->createChild<…>(id, data)` for geometry/volume and `createChild(id)` for a group), which
> gives the child the hierarchical state path `{parent}.children.{id}` and composes its transform
> with the parent's world transform (world = parent ∘ local, via `GraphicsNode`'s existing
> local/world split — `m_transform` local, `m_worldMatrix` composed). So a truck at local
> `position: [5,0,0]` under a convoy group at `[100,0,0]` renders at world `[105,0,0]`, and moving
> the convoy moves the trucks. Top-level nodes still go through `sg.addGraphics` (name-map
> registration + null-graphic removal + volume hookup); nested nodes are addressed by their state
> path. Because the child's `.visible` key is under the same subtree, the visibility bind keeps
> working for nested nodes with no change. `realize_node` gained a `parent` param; no public-API or
> schema change (the `transform:` block already carried position/rotation/scale — it is simply
> local now). Loader test `NestedChildCarriesLocalTransform` pins that a child keeps its own
> transform (not pre-composed); the composition itself is a `GraphicsNode` mechanic
> (compile-verified). Nested-volume caveat: a single nested volume renders, but multi-volume
> compositing across a nested volume isn't toggled (`updateVolumeRendering` is private — a follow-up).
>
> **Status — increment 5 landed (volren/volslice + the per-frame tick seam).** `type: volren` and
> `type: volslice` now realize into `cvc::gl::VolRenNode` / `VolSliceNode`. The spec grew backend-neutral
> param structs (`SceneTransferFunction` points/window/auto_domain, `SceneIsosurface`, `SceneVolRenLight`,
> `SceneVolRen`, `SceneVolSlice`) + a `volren:`/`volslice:` loader block; the realizer maps them into
> `cvc::volren::volume_settings`/`render_settings` and `cvc::volslice::render_settings`. There is no
> `sg.addGraphics` overload for these, so they are created via `addGraphicsChild<T>` on the parent (or
> root) + `registerGraphics` for a top-level node, with the volume loaded through `cvc::volume(app, file)`
> in a try/catch (node created only after a successful load). **The tick seam:** these are the only nodes
> that render nothing without per-frame servicing, so `RealizedScene` grew `weak_ptr` ticker lists
> (`volren_ticks`/`volslice_ticks` — the `SceneGraph` stays sole owner; a torn-down node drops out) and a
> new `cvc::gl::ariadne::tick_scene(RealizedScene&, vtkRenderer*)` ticks each one and, for ≥2 slice nodes,
> calls `VolSliceNode::depthSortSliceProps`. `ariadne_hello` calls it each frame between
> `sync_scene_visibility` and `view.render()` — the first per-frame hook that needs the `vtkRenderer`.
> Both configure paths **warn (never throw)** on a blank config (volren with no isosurface + empty TF, or
> shaded with no light and ambient 0; volslice with an empty TF). Being `GeometryNode`s, the nodes reuse
> the transform + `visible:` path (the meaningless mesh/material API is left untouched). Verified at
> runtime by the offscreen test (below): a realized volren raycast **converges** and a volslice builds
> slice planes. `hello.ari` documents the syntax (commented — no embedded volume ships).
>
> **Follow-ups (not yet built):** the `light` *node* type (`SceneNode` lacks the light fields — declare
> lights in `lights:`); a `Scene`-level `rig:` (it's a scene property, not one light); directional-from-
> pos/target derivation; multi-volume compositing across a nested volume (needs `updateVolumeRendering`
> exposed); binding *other* scene props (transform/material/color/TF) to state as visibility now is; and
> views/minimap (§9.5–9.6).
>
> **Realize-side test coverage.** The realize invariants that need VTK are pinned by an offscreen cvcGL
> test, `src/cvcGL/test/cvcgl_ariadne_realize.cpp` (`add_test cvcgl_ariadne_realize`): it realizes
> in-memory `Scene` structs into an offscreen `SceneRenderer` and asserts the light batch bakes a spot's
> moved position (10,20,30) rather than the origin, directional→non-positional vs spot→positional routing,
> that a `three_point` rig adds lights, that a nested child at local `[5,0,0]` under a group at
> `[100,0,0]` resolves to world `(105,0,0)`, and — driving the tick seam — that a realized volren raycast
> converges and a volslice builds slice planes (`planesRendered() > 0`). It runs under the CI
> `llvmpipe`+`Xvfb` cvcGL harness. The core `AriadneBind.*` + loader gtests still cover the pure-state
> mirror and all parsing (incl. volren/volslice params) with no VTK.
>
> **Status — increment 6 landed (transfer function + shading on `type: volume`).** The VTK GPU-mapper
> volume node was the one renderer whose colour couldn't be authored (increment 3 mapped only
> `ambient`/`diffuse`). A `volume:` block closes that: `volume: { shaded: <bool>, transfer_function:
> { points: [{ value, color: [r,g,b,a] }] } }`, reusing the shared `parse_scene_tf` vocabulary
> (`SceneVolume` in `scene.h`). The realizer feeds it to `VolumeNode::setTransferFunction` (colour
> `[s,r,g,b,…]` + opacity `[s,a,…]` tables split from the rgba points) and `setShading`, and now also
> applies the node `material:`'s `specular`/`specular_power` (not just ambient/diffuse). TF point
> values are **absolute scalar values** — the VTK mapper takes the raw domain, so `auto_domain`/`window`
> (which volren/volslice honour) do NOT apply to a volume node; each knob is applied only when stated so
> an unstyled volume keeps VolumeNode's tuned defaults. Parsing is pinned by two loader gtests
> (`VolumeTransferFunctionAndShading`, `VolumeWithoutSettingsKeepsDefaults`); the realize path is pinned
> by `cvcgl_ariadne_realize` (our green channel 0.42 + opacity 0.5 reach the mapper, and `shaded: false`
> flips VolumeNode's default-true shading). This is the first of the reusable DSL capabilities the
> `lsystem_forest` port needs (so the sea/cloud volumes' *rendering* half is declarative); the
> procedural in-memory volume *source* and per-frame field updates are later increments.
>
> **Status — increment 7 landed (procedural heightfield geometry source).** A geometry node can now be
> a displaced grid with no asset: `source: { heightfield: { size, resolution, layers: [...], colors:
> [...] } }`. The height at each grid point is the SUM of composable `layers` — `dome` (radial
> Gaussian: `amplitude·exp(-(r/radius)²)`) and `wave` (travelling sine along `direction`:
> `amplitude·sin(2π·(d·dir)/wavelength + phase)`) — and the realizer (`make_heightfield` in
> scene_realize.cpp) builds the `cvc::geometry`: a res×res grid over `[-size/2, size/2]²`, world→[0,1]²
> UVs, height-gradient normals (central differences), grid triangulation, and — when `colors` is given
> — per-vertex band colours (first band whose `max_height` ≥ the vertex height wins; the node switches
> to per-vertex colour automatically). `SceneHeightfield`/`SceneHeightLayer`/`SceneHeightColorBand` in
> scene.h; parsed under `source:` (precedence over a file/primitive), `fit:` is ignored (already
> centred/sized like a primitive). Mesh-level shape only — fine surface DETAIL (the terrain's
> value-noise bump) is a fragment shader, a later increment. Pinned by the loader `HeightfieldSource`
> gtest and the offscreen `cvcgl_ariadne_realize` (res²  verts/uvs/colours, 2·(res−1)² tris, and the
> centre vertex of a dome reaches its amplitude). The reusable terrain primitive the `lsystem_forest`
> port needs for its island.
>
> **Status — increment 8 landed (geometry textures: `material: { texture }`).** A geometry node can
> now carry an image texture sampled through its UVs: `material: { texture: <uri> }` (or `{ texture: {
> uri|file: <uri> } }`). The realizer resolves the URI through the shared §13.4 bridge
> (`resolve_to_file`), reads it with `cvc::read_image`, and applies it via `GeometryNode::setTexture`;
> an unresolved URI or unreadable image **warns and skips** (never throws), so the rest of the scene
> still realizes, and a mesh with no UVs is simply unaffected. `SceneNode::material_texture` in
> scene.h, parsed in the `material:` block. Pinned by the loader `MaterialTexture` gtest (scalar +
> `{uri}` forms) and the offscreen `cvcgl_ariadne_realize` (a valid texture loads with no warning on a
> UV-bearing heightfield; a bad URI warns but still creates the node). Pairs with the heightfield
> (increment 7) for textured terrain; dynamic/per-frame textures (the forest's cloud-shadow bake)
> remain a custom-node concern via the `custom_ticks` seam.

### 9.1 Which scene model

cvcGL has two trees, and — the key move — **the DSL author writes only one, and the
loader compiles it into both.** They are joined on node identity (a stable `id` + `tags`).

- **Ownership tree** — `SceneGraph` + `GraphicsNode` subclasses; the live tree
  VolRover3/pycvc_gl render. **Every node is a `cvc::state_object`**, so a declared node
  *is* a state subtree and every settable prop is already a reactive state key — loading
  a node == writing its subtree; a widget/expression driving a prop == writing one key.
  **This is the only tree the author writes** (`SceneGraph(app, statePrefix="cvcgl")`;
  `addGraphics(name, geometry|volume|<empty>)`, `addLight(name)`). The scene's node root is
  **`<prefix>.graphics.root`** (a `NullGraphicNode "root"`), and a node's real path is
  **`<prefix>.graphics.root.children.<name>`** (nested `…children.<name>.children.<child>`) —
  see §11 for the full state layout. It keeps state binding, pose publishing, textures/clip/
  shaders, the Python proxies, and lifetime exactly as they are.
- **Traversal tree** — the OpenInventor-shaped render path
  (`Separator`/`Transform`/`Material`/`DrawStyleNode`/`VisibilityMask`/`Shape`, an ordered
  `TraversalState`, and `RenderView`). This is what makes **per-view masked + restyled
  subsets** work: one shared graph, N `RenderView`s each with a 32-bit mask, and a `Shape`
  that keeps **one `vtkProp` per view**. It is **fully implemented and headless
  unit-tested** — but today it is a *parallel* model wired to nothing (only its own
  `.cpp`s and one test reference it; `SceneGraph`/`Viewport`/`ViewportManager`/pycvc_gl do
  not). So making `RenderView`/`VisibilityMask` **first-class from the start is a bridge
  problem, not a build**: the loader *generates* the traversal graph from the ownership
  tree at view-build time (§9.5.4), and each `Viewport` — which already owns a
  `vtkRenderer` — drives a `RenderView` over it. The author never hand-builds a
  `Separator`/`Shape` graph.

### 9.2 The `scene:` block

Top-level, alongside `menubar`/`windows`/`overlays`/`huds`; rooted at the SceneGraph
`prefix` (default `cvcgl`).

```yaml
scene:
  shadows: { enabled: true, resolution: 1024, interval: 1 }   # -> <prefix>.shadows
  chrome:  { grid: false, axis: false, bboxes: false }        # diagnostic chrome
  lights:
    - light: key
      kind: spot            # directional | spot | fill
      pos: [10, 8, 12]
      target: [0, 0, 0]
      cone: 32
      intensity: 1.0
      # or:  rig: stage     # a StageLighting preset rig (paired with stage_lighting_panel)
  nodes:
    - node: bunny
      type: geometry        # geometry | volume | volren | volslice | group | light
      source: { file: bunny.off }
      material: { color: [0.8,0.8,0.9], ambient: 0.2, diffuse: 0.8 }
      transform: { position: [0,0,0], rotation: [0,0,0], scale: 1 }
      visible: sim.show_bunny            # bind visibility to state (or an expression)
      clip: { planes: [ { normal: [1, 0, 0], offset: sim.cut_x } ] }   # §9.10, the node's own coords
      children: [ ... ]                  # real path <prefix>.graphics.root.children.<name> (see §11)
```

Prop names mirror the C++: `GraphicsNode` carries name + transform/pose
(`position`/`rotation`/`scale`/`matrix`, all state-bound) + bbox/label/clip/children;
each subclass adds its own props (§9.3). `visible:` — and any prop — may be a bare state
path or a `state_exec` expression, same binding rules as widgets (§3.5, §4).

### 9.3 Node kinds

| `type:` | C++ | Key props |
|---|---|---|
| `geometry` | GeometryNode | `source` (geometry); `texture` (image via UVs); `render_mode` {points,lines,tris,quads,tets,hexs}; `material` {color,opacity,ambient,diffuse,specular,specular_power,point_size,line_width}; `tubes`/`spheres`; `depth_offset`; `shaders:` (→ `custom`) |
| `volume` | VolumeNode | `source` (volume); `transfer_function` {color:[s,r,g,b,…], opacity:[s,a,…]}; shading/ambient/diffuse/sample_distance |
| `volren` | VolRenNode | one-or-many volumes via the cvc::volren raycaster + `render_settings` (CUDA/software) |
| `volslice` | VolSliceNode | one volume as view-aligned composited slices |
| `group` | empty GraphicsNode | a transform/clip parent for `children` (a `clip:` on a group is a clip region for its subtree, §9.10) |
| `light` | LightNode | parentable, state-bound spot/directional/fill (or use `scene.lights`) |
| — | GridNode / AxisNode | auto chrome, toggled via `scene.chrome` |

### 9.4 Sources

The closed set of `source:` kinds a node draws from:

A `source:` is either a **URI** (`file://` / `http(s)://` / `state://` / custom — resolved through §13,
so a mesh can come from disk, the web, or a live scene node) or one of the structured generators:

| `source:` | Backed by | Params |
|---|---|---|
| a **URI** (`source: file://…` / `state://…?data` / `pkg://…`) | §13 resolver → the existing reader (path/temp-file) or a bound `data_object` | any registered scheme; `state://…?data` binds **live** to a node |
| `{procedural: {gen, …}}` | lsys recipe / `world_model::generate` / navdemo helpers | `lsystem`, `terrain` (occupancy/heightmap), `ground`, `disc`, `pyramid`, `sdf`/`field` volume + their params |
| `{transfer_function: …}` | control-point table over a volume | color + opacity control points (§10) |
| `{texture: {image: <uri>}}` | `setTexture(cvc::image)` | image URI, sampled through the node's UVs |
| `{stream: {handler, …}}` | `updateVertices` per frame (AgentGlyphs) | **imperative** — a fixed-topology shape whose vertex buffer a host handler fills each frame |
| `{inline: …}` | in-memory `cvc::geometry`/`volume` | rare in YAML; prefer procedural |

Streamed/dynamic geometry (thousands of agents) stays a declared *shape* + a host-registered data handler
(registered through the same §13/§14 seam) — the one scene piece that isn't purely declarative, and the
subject of the still-open streamed-source contract (§9.8).

> **Scene enrichments LANDED** (`scene.h` / `loader.cpp` / `scene_realize.cpp`) — the pieces a real
> demo (`bunny_shadow`) needs, declarable with no host C++:
> - **`source: { plane: { size } }`** — a built-in PROCEDURAL primitive (a flat up-normal ground
>   quad, no asset), the first concrete `procedural:` generator; the broader `{procedural: {gen}}`
>   umbrella (`ground`/`disc`/`pyramid`/…) generalizes it.
> - **`fit: { height, up: y|z }`** — bake a "stand this mesh on the ground" normalization into a
>   loaded geometry (optional Y-up→Z-up, center XY, base on z=0, scale tallest extent to `height`) —
>   the general form of a demo's hand-written mesh conditioning, so an arbitrarily-authored mesh
>   places predictably.
> - **material `specular` / `specular_power` / `single_color`** — the highlight + flat-vs-vertex
>   colour the built-in geometry node previously omitted.
> - **`shadows: { resolution, update_interval }`** — shadow-map size + bake cadence, beyond the
>   existing `enabled`.
> - **rig TUNING on a `rig:` light** — `stage: {center, radius}` (a tight cone → crisp map), `key: {intensity,
>   azimuth, elevation, cone}`, `fill` / `back` / `warmth` / `environment` / `ambient`; each gated so
>   an unset knob keeps the preset. The rig's own state keys stay two-way bound, so `.ari` sliders can
>   also drive them live. Plus **`chrome: <bool>`** (strip the SceneGraph diagnostic grid/axis) and
>   **`background:`** — `[r,g,b]` solid or `{ top, bottom }` gradient (a view property the host applies,
>   G15). Tests: `AriadneScene.{PlanePrimitiveSpecularAndFit,
>   RigTuningAndShadowResolution, ChromeToggle, BackgroundSolidAndGradient}` (parse) + `cvcgl_ariadne_realize` §9-enrichments
>   block (realize: quad shape, fit grounds+scales, shadow res applied, tuned rig lights).
>
> **First ported demo LANDED — `bunny_shadow.ari`.** The cvcGL bunny/shadow bench
> (`src/cvcGL/examples/bunny_shadow.cpp`, ~280 lines of C++) reproduced as a `.ari` document
> (`src/cvcGL/examples/bunny_shadow.ari`): the scene (bunny `fit` to the ground + a procedural
> `plane` + a tuned three-point `rig:` + 2048px shadows), the UI (two control windows `import:`ed as
> **reusable `.ari` components** — `components/stage_lighting.ari`, `components/scene_controls.ari`,
> sliders bound to the rig's / SceneGraph's own two-way state keys, NO C++ panel), and a program
> `on:` reset action — all declared, no demo-specific C++. The generic **`ariadne_hello` runner**
> (now frames the camera to the realized scene, navigates via TouchGestures, and captures headless
> with `--offscreen --png`) loads it: `ariadne_hello bunny_shadow.ari`. This is the seed of the
> reusable `.ari` component library to ship with libcvc + pycvc and lean on across demos (the demo
> audit is next). Verified: renders the lit, shadowed bunny on its plane headless.

> **libcvc dependency — URI-native file I/O (partially built: temp-file bridge landed; in-memory
> path pending).** The realizer now resolves any `source:` URI: `loader.cpp` folds a scalar
> `source:`, a `{uri: …}`, and a `{file: …}` into `source_file`, and `scene_realize.cpp:46` calls
> `resolve_to_file(n.source_file)` — so `file://` / `http(s)://` / `state://…` sources **do** resolve
> today, by fetching non-`file` bytes to a temp file (`write_new_file`, `uri.cpp`, closing the former
> "missing temp helper" blocker of §7.8.6a) and handing the resulting path to the existing
> extension-keyed `cvc::read_geometry` / `cvc::read_volume`. What remains is the **no-temp-file**
> in-memory path: the decoders already support bytes (`stbi_load_from_memory`,
> `Magick::Image(Blob)`, `assimp ReadFileFromMemory`), so a `kind::bytes` resolve result feeding
> in-memory read overloads would skip the temp-file round-trip for the schemes that produce bytes
> (§13.4 dispatch-by-kind), falling back to `resolve_to_file` only for formats without an in-memory
> reader (hdf5/vtk). Note the caveat: assimp resolves external textures relative to the file's
> directory, so an in-memory mesh with relative texture refs still needs the temp-file bridge.
> Tracked alongside the §13 URI resource model (§7.8.6a).

### 9.5 Views render a masked, modified subset of the one authored scene

> **Status (2026-11):** node `tags:` and the `viewport` widget are implemented (ARIADNE.md §5.18).
> The widget does the job of the `view_embed` below. Each view is a mirror viewport: its own
> camera, its rect cut out of its window's background, and the props of the nodes its `show:` /
> `hide:` rule out filtered from the mirror (`Viewport::setMirrorFilter`). That is masking without
> the traversal tree or bit allocation (no 32-tag limit). `override:` (§9.5.3) is implemented
> too, by node id, tag or `"*"`, as merge-mode field overrides (drawstyle, opacity, color, line
> width, point size). It is lowered not to duplicated traversal branches but to a twin vtkActor per
> restyled actor over the node's own mapper. `transform:` overrides (in the named node's frame) and
> `mode: replace` are in too, though `merge` stays the default mode: an entry adds to the ones
> before it unless it says replace. Volumes: a `type: volume` node takes opacity and transform, a
> volslice node draws slices swept for a view's own camera, and a volren node is in the main view
> only. Not done: a top-level `views:` block of full-window views, and the mask as a state_exec
> expression (a bound tag list does that job). Named cameras (`scene: cameras:`, a viewport's `camera: <id>` or
> `camera: main`) let several viewports draw from one camera, and every view receives the scene's
> shadows from the main renderer's maps (SceneGraph::makeShadowReceiverPass), or bakes its own
> (`shadows: own`). Several scenes per document: `scenes:` (each a SceneGraph of its own, shown by
> the viewports that name it), `assets:` read once and shared by every scene's nodes, and
> `main_view:` for tagged groups in one scene; an asset's nodes share one set of VTK arrays
> (copy-on-write). This is a simpler cousin of the §12.2 sub-scene mounts: no separate .ari file, no
> own chroot.

One render window hosts **N layered viewports**, each its own camera — this is
`ViewportManager` (`SceneRenderer` is its single-viewport facade and exposes
`viewportManager()`; one GL context, mandatory under wasm). But a view is not just a
camera onto identical content — **each view renders its own masked and restyled subset of
the single authored scene**, via `RenderView` + `VisibilityMask`, which the DSL treats as
**core model from the start** (§9.1). The confirmed per-view gate in the traversal code is
exactly:

```
visible = drawStyle.style != Invisible && (accumulated_mask & view.visibilityMask()) != 0
```

The **root view is implicit**; each view sets its camera and its subset/overrides:

```yaml
views:
  - view: main
    camera: { mode: orbit, frame: bounds }       # orbit | fly | track | map
    show: all
  - view: overview
    region: [0.72, 0.0, 1.0, 0.28]               # normalized, VTK y-up; movable every frame
    layer: 1
    background: { color: [0.02,0.03,0.05], opaque: true }   # opaque => clears => solid inset
    input: false                                 # non-interactive inset; clicks fall through
    camera: { mode: map, frame: { top_down: bounds } }      # frameMap(cx,cy,halfH,halfW)
    show: [ sim, annotation ]                    # masked subset (§9.5.2)
    override:                                     # restyled subset (§9.5.3)
      terrain: { drawstyle: wireframe, material: { opacity: 0.25 } }
```

Camera modes map to `CameraController`: `orbit`/`fly` (3-D), `track` (follow a named node
— `setTrackTarget`), `map` (top-down parallel projection, drag pans / wheel zooms —
`frameMap`; the minimap's camera). Framing: `bounds` (`frameBounds`), `top_down: bounds`
(`frameMap` fit-rect), or explicit `eye`/`focal`/`up`. Each view's camera is state-rooted
at `<prefix>.viewers.<name>.camera`, so a widget or action drives it.

#### 9.5.1 Tagging nodes → mask bits

An author never writes raw bits. A node (or subtree) declares symbolic **`tags:`**; the
compiler assigns each distinct tag one bit of the 32-bit mask and wraps the tagged subtree
in a `VisibilityMask` node (which **AND-narrows** the accumulated mask as traversal
descends).

```yaml
scene:
  nodes:
    - node: terrain    # untagged → shown in EVERY view (visibility is opt-OUT)
      type: geometry
      source: { procedural: { terrain: {...} } }
    - node: agents
      type: geometry
      tags: [ sim ]
      source: { stream: { handler: agent_glyphs } }
    - node: rally_labels
      type: geometry
      tags: [ annotation ]
      source: { procedural: { disc: {...} } }
    - node: nav_field
      type: geometry
      tags: [ sim, debug ]   # OR of both bits on ONE VisibilityMask → shown wherever sim OR debug shows
```

Two compiler rules (the load-bearing footguns): **multiple tags on one subtree OR into a
single mask** (`bit(sim)|bit(debug)`); a *nested* second `VisibilityMask` is emitted only
for an explicit intersection ("only where **both** are on"), because nesting two distinct
bits AND-narrows to `0` and the node draws **nowhere**. And **untagged = shown everywhere**
— "main-only" content needs its own tag the overview omits. (The mask is 32-bit → ≤32 tag
channels; the compiler allocates bits and hard-errors on exhaustion, never silently
reuses.)

#### 9.5.2 A view selects its subset — `show:` / `hide:` / `mask:`

A `RenderView.mask` is the **OR of the bits it shows** (plus the always-on untagged bit):
`show: [A, B]` → `bit(A)|bit(B)`; `hide: [A]` → `~bit(A)`; `mask: 0x…` → raw escape hatch.
Keep this **distinct from a global hide**: a global hide compiles to `DrawStyleNode(Invisible)`
/ `Switch(None)` **in the graph** (gone from all views); a per-view hide compiles to the
**mask** (gone from that view only). Both are independent in the gate above.

**Dynamic masks (decision).** `show:`/`hide:` may also be a **`state_exec` expression** that
returns a list of tag names (or a mask int), re-evaluated **every frame** in the read-only lane
(§4.1) — so a view's subset can follow state (a "layers" checkbox, the sim mode, a debug
toggle) with no rebuild. Tag→bit assignment stays **static at load** (the 32-bit budget is
fixed); only the view's *active* mask is recomputed and re-OR'd each frame — a couple of ALU
ops, well within the per-frame cap. Both surfaces work:

```yaml
  - view: overview
    show: (if (= (state-get "ui.layer") "debug") (list "sim" "debug") (list "sim"))
    # nested-YAML form:  show: { if: [ { "=": [ {$: ui.layer}, "debug" ] }, ["sim","debug"], ["sim"] ] }
```

#### 9.5.3 The *modified* subset — per-view material / drawstyle / transform overrides

Masking hides; overriding **restyles the same geometry per view**. A view's `override:` block
is keyed by node id or tag:

```yaml
  - view: overview
    show: [ sim, annotation ]
    override:                    # the "modified subset"
      terrain: { drawstyle: wireframe, material: { opacity: 0.25 } }
      agents:  { mode: merge, material: { color: [1, 0.9, 0.2] }, transform: { scale: 2 } }
      annotation: { material: { color: [0.2, 0.8, 1.0] } }   # override by TAG hits every node carrying it
```

**Lowering — duplicated masked branches (decision).** Rather than depend on a per-view override
value in `Shape` (which the traversal code does **not** have today), an `override:` compiles to
a **duplicated branch**: the loader generates the overridden node into *that view's* traversal
as `Separator{ Material/DrawStyle/Transform(the override) + a Shape over the node's SHARED
`cvc::geometry` }`, and the original is omitted/masked from that view. This is the **most robust
option** — it uses only traversal primitives that already work (`Material`/`DrawStyleNode`/
`Transform` are implemented; the per-view override table is not), so it needs **no engine
change**. The geometry buffer stays shared (stage-B unify, §9.5.4), so the cost is one extra
lightweight prop per overridden node per view. The `override:` DSL surface is stable, so the
future per-`Shape` override-table can replace this lowering with **zero author-facing change**.
*Caveat:* prefer a separate `only_in:` node over overriding a **streamed** node — a duplicated
branch of a streamed node would need its own stream feed.

**Precedence & mode (decision).** When both a **tag** override and a **node-id** override match
one node, **last declared wins**. Each entry carries a **`mode:`** — default **`replace`** (the
override's `material`/`drawstyle`/`transform` replaces that whole element of the accumulated
`StateFrame`) or **`merge`** (only the fields present override; the rest inherit). So
`mode: merge, material: { opacity: 0.25 }` dims a node while keeping its authored color, whereas
the default `replace` swaps the entire material.

#### 9.5.4 Author once, render per-view — the bridge

The two trees have complementary jobs; the DSL compiles **one declaration into both**, keyed
on node identity:

| Tree | Role | Owns |
|---|---|---|
| **Ownership** (`SceneGraph`/`GraphicsNode`) | authoring, state, lifetime | `state_object` per node, pose publishing, textures/clip/shaders, Python proxies, world-bounds |
| **Traversal** (`Separator`/`Shape`/`VisibilityMask`) | rendering | per-view props, order-dependent state, masks + overrides |

The `scene:` block authors into the ownership tree (unchanged — where `state_object`, `data()`,
and pose publishing live). At view-build time the loader **generates a traversal graph per
view** from it: each `GraphicsNode` → `Separator{ Transform(its matrix) + Material/DrawStyle
(its state, with that view's `override:` folded in per §9.5.3) + a Shape over the node's SHARED
`cvc::geometry` }` wrapped in `VisibilityMask(OR of its tag bits)`. Each `Viewport` **owns a
`RenderView`** over its generated root and calls `renderView.render(root)` per frame instead of
`SceneGraph::setRenderer`; `ViewportManager` composites the N renderers unchanged. Per-view
generation is what lets overrides lower to inline `Material`/`DrawStyle` (no unimplemented
per-`Shape` override table); the shared `cvc::geometry` keeps geometry single-copy, and dynamic
`VisibilityMask` + `RenderView.mask` handle the *dynamic* subset (§9.5.2). None of this edits
the authored ownership graph.

**Incremental regen (decision).** The generator does **not** rebuild on every state change. A
node's edit (pose / material / geometry) **dirty-propagates** to its generated
`Transform`/`Material`/`Shape` in each view's traversal — the same targeted-update contract the
pose-publish path already uses — so a slider drag re-emits one `Transform`, not a graph rebuild.
A structural change (add/remove node, retag) rebuilds only the affected subtree.

**Staged adoption** (so it ships without the full unify): **(C, minimal now)** keep the main
scene on `SceneGraph::setRenderer` and give only overlay/annotation layers their own
`RenderView` per viewport — already delivers "annotations in the overview only" and proves the
`Viewport`-owns-`RenderView` wiring with zero ownership-tree change; **(B, target)** the
generate-from-ownership adapter above, whose one prerequisite is unifying
`GeometryShape.setGeometry` with `GeometryNode.updatePolyData` onto **one** `vtkPolyData` (today
they build duplicate polydata); **(A, later)** retire the one-renderer binding and port
`VolumeNode`/`VolRenNode` onto `Shape` subclasses. **The DSL surface — `tags`, `show`/`hide`,
`override` — is identical across all three stages**, so authors are insulated from which stage
the runtime is at.

### 9.6 The `minimap` widget = a view embedded in a window

The minimap is just a **`view_embed` of a `RenderView`** (§9.5) whose masked/restyled subset
and top-down camera are declared like any other view. The widget binds that view to an ImGui
window whose **content rect drives the view's `region` every frame** (`ViewportManager` already
supports a movable-region viewport; `addMirrorViewport` is the degenerate `show: all` + no
`override:` case):

```yaml
windows:
  - window: Minimap
    id: minimap
    placement: { corner: bottom_right }
    transparent: true                # WindowBg alpha 0; the view shows through
    children:
      - view_embed: overview         # references the view from §9.5
        # loader computes region = window content rect (normalized, y-up), calls
        # view.setRegion(...) before render (one-frame lag invisible), layers above main,
        # opaque background => solid inset.
        markers:                     # PiP-only overlay nodes, attached to THIS view only
          - node: rally_dots
            type: geometry
            source: { stream: { handler: rally_glyphs } }
            only_in: overview
        on_click:                    # click-to-follow, as an action — not custom
          do:
            - { camera.chase: [ { pick.node: [ overview, {$int: event.x}, {$int: event.y} ] } ] }
        on_drag:                     # drag a target dot -> retarget (event.* payload, §4.6)
          do:
            - { set: [ sim.target, { pick.world: [ overview, {$int: event.x}, {$int: event.y} ] } ] }
```

The **window↔region coupling, layering, opaque-clear inset, and non-interactive
fall-through** are exactly the mechanics the hand-rolled nav minimap implements — now
declared. The two genuinely imperative pieces become host query intrinsics:
`pick.world(view, px, py)` (unproject through the view's ortho camera → world x,y — the
`pip_world_at` inverse) and `pick.node(view, px, py)` (nearest-node hit-test). With
those, click-to-follow and target-drag are ordinary `on:` actions that write state.

### 9.7 What this retires

The nav demos' `custom: minimap` node **collapses to a declarative `view_embed` over a
masked/restyled `RenderView` + two `pick.*` intrinsics**. The only remaining non-declarative
scene pieces are (a) streamed per-frame geometry (`source: stream`) and (b) fully custom GLSL
(`shaders:` → `custom`) — both narrow, well-fenced host hooks, not whole hand-built UIs.
**With §9, all 10 demos are describable**, and the nav trio no longer needs a bespoke
C++ minimap.

### 9.8 Open questions (scene-specific)

**Resolved:**
- **`pick.world`/`pick.node`** → ✅ **first-class query intrinsics** (§4.4). Requires
  generalizing the nav demo's `pip_world_at` unproject to any view camera.
- **Scene model** → ✅ commit to the **ownership tree** as the sole authoring surface and
  **generate the traversal graph from it**, so `RenderView`/`VisibilityMask` are first-class
  from the start via the bridge (§9.5.4), adopted in stages C→B→A with an identical DSL
  surface throughout.
- **Transfer functions** → ✅ moved to its own section — see **§10** (control nodes / raw
  table / nD, on the `data()` channel, with a ColorTable2-derived editor widget).
- **Override lowering** → ✅ **duplicated masked branches** (§9.5.3) — the most robust option,
  works on existing traversal primitives with no engine change; the per-`Shape` override table
  is a later drop-in optimization behind the same `override:` surface.
- **Override precedence & mode** → ✅ **last declared wins**; each entry has `mode: replace`
  (default) or `mode: merge` (§9.5.3).
- **Dynamic masks** → ✅ `show:`/`hide:` accept a `state_exec` expression re-evaluated per frame;
  tag→bit assignment stays static (§9.5.2).
- **Incremental regen** → ✅ **dirty-propagate** node edits into the generated traversal (same
  contract as the pose-publish path); structural changes rebuild only the affected subtree
  (§9.5.4).

- **Streamed-source contract** → ✅ **resolved — see §9.9** (build-once + pull-latest-snapshot +
  `updateVertices` on the render thread; lock-free atomic-`shared_ptr` handoff, coalesce-to-latest;
  fixed topology or rebuild; unified with `state://…?data` live sources).

*All scene-graph open questions are now resolved.*

### 9.9 Streamed-source contract

Closes the last open scene item. A node's `source:` may be a URI (§13, incl. `state://<node>?data`
live), a procedural generator, or `{stream: {...}}`. This section defines `{stream:}` and unifies it
with the `state://…?data` live path so both share one consumer discipline.

**9.9.1 Model — build-once, stream-latest.** A streamed source drives a node whose **topology is
fixed for the binding's lifetime**. The mesh is built once (`setGeometry`); thereafter only *attribute*
arrays are overwritten per frame via the topology-preserving fast paths `GeometryNode::updateVertices`
(positions, `[x,y,z,…]` float64), `updateColors` (per-vertex `[r,g,b,…]` uint8), `updateNormals`
(`[nx,ny,nz,…]` float64). Each is a full-array overwrite of the existing `vtkPolyData` buffer +
`Modified()` + `requestRender()`. Positions are the only required channel; colors/normals are opt-in
and require the mesh to have been *built with* those arrays (else the call silently no-ops). This is
the nav demos' `sim_thread → AgentGlyphs → updateVertices` shape, standardized as scene config.

**9.9.2 The `{stream:}` schema.**

```yaml
source:
  stream:
    topology:                                     # fixed-topology declaration (one of)
      instanced: { template: <mesh-ref>, count: <N> }   # merged N×template
      # or: vertices: <point-count>                      # explicit flat count
    channels:
      positions: required                         # xyz float64, 3*point_count
      colors:    optional                         # rgb uint8; needs a per-vertex-colored mesh
      normals:   optional                         # nxyz float64 unit
    handler: <name>                               # a registered §14 handler (C++/Python)
    # OR (mutually exclusive):
    live: state://<node>?data                     # declarative pull-latest source (9.9.6)
    pacing: { hz: <sim-rate>, cap: <max-catchup-ticks> }
    observe: <bool|node-ref>
```

`point_count` is derived once (`count × template.verts`, or `vertices` verbatim) and frozen. Every
frame the source must produce exactly `3*point_count` position elements (+ matching colors/normals per
declared channel); **any other length logs at level 1 and no-ops** — it never resizes or corrupts.
`handler` (imperative host-computed buffer) and `live` (declarative coalesced) are mutually exclusive.

**9.9.3 Buffer ownership & per-frame cost — the default (copy) path.** GeometryNode owns the
`vtkPolyData`; the producer owns a reused allocation-free scratch buffer (the `AgentGlyphs::xyz_` model)
and never mutates a buffer after publishing it; the consumer **copies it in**. Per `updateVertices` for
`n` points: (1) the input vector is captured by value into the `runOnMainThread` lambda (~24n bytes),
(2) copied again into the VTK array (double→float cast; `memcpy` for colors; per-point `SetTuple3` for
normals), (3) a **full-array GPU VBO re-upload** next frame (MTime-driven; no partial/dirty-range
upload). Budget O(n) CPU copy twice + O(n) upload per streamed channel per frame. This is the **default**
because the producer needn't own VBO-typed memory or keep it alive past the call, and topology can vary
via rebuild. The Python write path (`updateVertices(PyObject*)`, a hand-written `%extend`) takes a
C-contiguous float64 buffer-protocol object (a numpy `.ravel()`) and **copies** it.

**An opt-in pinned (zero-copy-to-VTK) path removes the two CPU copies** — see §9.9.3a. It mirrors the
texture channel exactly (`setTexture(zeroCopy=true)` already aliases a pinned RGBA8 buffer via
`vtkUnsignedCharArray::SetArray(save=1)`; points back onto a `vtkFloatArray` and per-vertex colors onto a
`vtkUnsignedCharArray` — the same types). So zero-copy vertex+color is **addable**, not fundamentally
absent; only the VBO re-upload remains.

**9.9.3a Opt-in pinned vertex/color path (zero-copy to VTK).** Add
`setPinnedVertices(shared_array<float>, n)` / `setPinnedColors(shared_array<uint8_t>)` / `setPinnedNormals`
that call `vtkFloatArray/UnsignedCharArray::SetArray(ptr, …, save=1)` once and hold the buffer in a
member (the `m_textureStorage` twin), plus a `vertices_modified()`/`stream_modified()` — the
`texture_modified()` analog that bumps MTime + `requestRender()` with **no copy**. The producer writes
float32/uint8 straight into the aliased buffer.

```yaml
channels:
  positions: { pinned: true }   # SetArray(save=1) alias; float32 producer buffer
  colors:    { pinned: true }   # uint8
```

Honest residual (what pinning does **not** fix): the **full-array VBO re-upload remains** (MTime-driven,
no partial upload) — exactly like the texture path still re-uploads `w*h*4` on `texture_modified()` — so
large `n` at high fps is **UPLOAD-bound, not copy-bound**. The producer buffer must be float32/uint8 (not
`updateVertices`' float64); topology must be fixed (any array growth reallocs and abandons the pin — a
count change is a §9.9.5 rebuild that re-aliases a fresh buffer); the explicit `vertices_modified()` is
mandatory (writing the buffer bypasses VTK, nothing else marks it dirty); and the producer **must not
mutate a pinned buffer mid-frame** — double-buffer the pin, aliasing the *published* immutable snapshot
(§9.9.4) while the next frame builds elsewhere.

**9.9.4 Push vs pull + thread model (the load-bearing rule).** *Producer writes snapshots OFF the
render thread; the consumer PULLS the latest on the render thread and calls `updateVertices` there.*

- **VTK is render-thread-affine.** All three stream calls wrap the mutation in `runOnMainThread` —
  inline on the SceneGraph owner (render/main) thread, or marshaled onto its event queue (drained by
  `processEvents()`, weak_ptr-guarded) from any other thread. So a producer *may* call from any thread,
  but the mutation always lands on the owner thread, deferred to the next `processEvents()` drain.
- **Consumer (pull-latest):** on the render thread, the binding does one atomic load of the latest
  snapshot, **holds that one snapshot for the whole frame** (so body/label/minimap-dot/follow-cam all
  see one consistent frame), packs it into the reused buffer, and calls `updateVertices`.
- **Handoff = lock-free latest-pointer; coalesce-to-latest, never a queue.** The producer builds the
  whole frame into a fresh **immutable** snapshot, publishes it by one `std::atomic_store(&latest_, snap)`;
  the consumer reads by one `std::atomic_load` (the verified `cvc::nav::sim_thread` mechanism). No torn
  frames, no hot-path lock, and **automatic backpressure** — a slow consumer never observes intermediate
  snapshots (published-but-never-read, freed on refcount drop). **Latest-wins is the ONLY delivery
  semantics; never buffer a backlog for a renderer.** (A seqlock is an acceptable POD equivalent.) This
  is the `state_publisher` model (last-value-per-path, background writer, eventually-consistent reader)
  applied to geometry.

**9.9.5 Topology-fixed invariant — stream vs rebuild.** A change in instance/vertex **count is a
REBUILD** (`setGeometry` rebuilds points/cells/colors/tcoords + `ensureNormals`), built **async
off-thread while the old binding keeps streaming**, then hot-swapped in one frame with a size-match
guard (skip a stale-sized snapshot during the swap window). **Bounded per-frame-varying selection stays
a stream** via degenerate-collapse: keep topology fixed and collapse unused slots to a degenerate point
(zero-area, rasterizer-discarded; the `pack_lod` trick). Rule: structural change (count, cell set,
first-time color/normal array) ⇒ rebuild; pose/color/normal of fixed topology ⇒ stream; bounded
selection within capacity ⇒ stream + degenerate-collapse.

**9.9.6 Unification with §13/§14 — one consumer, two producers.**

- **`handler:` (imperative).** The named handler is registered through the §14 seam — a `std::function`
  wrapped from a C++ `native_fn` or a Python callable via `make_python_native_fn` (not a director). It
  produces a fresh buffer every frame in lockstep with the tick. Right when the producer already runs
  per-frame and every frame differs (AgentGlyphs).
- **`live: state://<node>?data` (declarative, coalesced, no handler code).** The §13 resolver decodes
  `node.data()` via the codec registry; the consumer re-reads on `dataChanged` and pulls the latest.
  Some producer writes the node; writes coalesce last-value-per-path on the `state_publisher` cadence,
  so geometry pulls one refresh per flush regardless of write rate. Right when data changes but not every
  frame, when multiple views want the same latest snapshot, or when write rate should be decoupled from
  frame rate. `&snapshot` freezes it to one read.

Both share the pull-latest-on-render-thread consumer (9.9.4). **GIL/thread rule for a Python producer
(both lanes):** pycvc releases no GIL and the scheduler is synchronous, so a Python producer **must not
produce on the render thread** (it would run inline with the GIL held and stall the whole frame) — it
produces a **snapshot on a worker thread** and hands it over (`updateVertices` copies + marshals to the
render thread, whose raw `vtkFloatArray` write needs no GIL). For the `live:` path the §14.3 rule holds:
a Python writer under a `dataChanged` watch may run on a state-writer thread, must `PyGILState_Ensure`
around every crossing, must be thread-safe, and holds its callable as a `shared_ptr<PyObject>` with a
GIL-safe DECREF deleter.

**9.9.7 Pacing / backpressure.** The producer owns a **fixed-dt clock decoupled from render rate**
(SimPacer: accumulate `wall_dt*speed`, emit whole ticks, **cap catch-up and zero the carry on a stall**
— drop time on a hitch, never burst / spiral). Display rate never changes sim speed. Coalesce-to-latest
(9.9.4) *is* the backpressure — faster sim ⇒ skipped snapshots freed; faster render ⇒ re-reads the same
snapshot harmlessly.

**9.9.8 Config/state + observability.** The stream config is a scene-node subtree (`source.stream.*`)
surfaced in `ui.docs` like any node config. With `observe:` set, the binding publishes `fps`,
`last_update`, packed byte count, and the pacer's `behind`/dropped-tick counters to a child telemetry
node (the §7.8.6a mechanism), coalesced — one node write per frame.

**9.9.9 wasm single-threaded fallback.** With no worker thread (wasm without SharedArrayBuffer — gate on
`__EMSCRIPTEN_PTHREADS__`, **never** `__EMSCRIPTEN__` alone), the runtime drops the worker + snapshot +
atomic handoff and **steps the source inline** each render frame into reused buffers on the render
thread, running the identical pack/`updateVertices` path (sim advance then couples to frame rate). The
contract defines the snapshot *shape* and latest-wins semantics abstractly; worker-atomic-handoff vs
inline-step is a runtime choice gated on real thread availability, transparent to the binding.

**9.9.10 Honest caveats.** The default path copies twice; the opt-in **pinned path (§9.9.3a) removes the
CPU copies** (zero-copy to VTK, mirroring the texture channel) — so large `n` at high fps is
**UPLOAD-bound, not copy-bound**: the full-array VBO re-upload is MTime-driven with no dirty-range/partial
upload and no draw-usage hint (a future optimization is a `vtkPolyDataMapper` change, not a DSL change).
Python-on-the-render-thread is **banned** for non-trivial producers. `updateColors`/`updateNormals`
require the mesh to carry those arrays — declaring those channels promises the initial `setGeometry` set
them up, validated at bind time.

**9.9.11 Streaming to a TEXTURE — the pinned-RGBA channel (zero-copy, already shipping).** The fast
per-frame texture update *already exists*: `setTexture(img, zeroCopy=true)` aliases a `cvc::image` RGBA8
buffer via `vtkUnsignedCharArray::SetArray(save=1)`, pins it in `m_textureStorage`, and fixes the
image-vs-VTK origin by **flipping TCoord V** (not copying pixels), so the alias survives (mipmaps forced
off). A producer writes a fresh RGBA8 frame **into the same pinned buffer**, then `texture_modified()`
bumps MTime → VTK re-uploads the whole `w*h*4` texture next frame — **no CPU copy**. Thread discipline
matches the vertex channels (write off-thread; `setTexture`/`texture_modified` marshal the re-upload via
`runOnMainThread`).

```yaml
source:
  stream:
    channels: { texture: { pixel_format: rgba8, pinned: true } }   # aliases setTexture(zeroCopy=true)
    handler: <decoder>
    pacing: { hz: <fps>, cap: <max-catchup> }
```

Zero-copy is **RGBA8 only** — YUV/NV12 must be `sws_scale`'d to RGBA8 on decode (else it falls to the
convert-flip-copy fallback, losing the alias); a native-YUV zero-copy path would need a 3-plane texture +
a YUV→RGB fragment shader (not present today).

**9.9.12 A video source (ffmpeg decoder handler).** A `handler`-lane stream (§9.9.6) registered like any
§14 handler (C++ `native_fn` or Python) that owns an ffmpeg decoder and each tick decodes →
`sws_scale`→RGBA8 → writes the pinned buffer → `texture_modified()` (decode off the render thread).

```yaml
- node: tv_screen
  type: geometry
  source: file://clip.mp4              # or https://… via §13
  stream:
    channels: { texture: { pixel_format: rgba8, pinned: true } }
    handler: video_decode              # backend resolved per platform / codec / license (§9.9.12b)
    pacing: { hz: 30, cap: 2 }
```

**9.9.12a The ffmpeg license boundary — native.** The GPL is **not intrinsic to decode.** The native
cvcpkg `ffmpeg` is GPL for **one** reason: `--enable-gpl --enable-libx264 --enable-libx265`, and x264/x265
are GPL *encoders*. Everything else it links is LGPL/BSD, and FFmpeg's **own H.264/HEVC/MPEG decoders are
LGPL** (VP8/VP9 via BSD libvpx, AV1 via BSD dav1d) — a decode handler loses **nothing** by dropping them.

- **Primary — LGPL decode-only, no boundary at all.** Build ffmpeg without `--enable-gpl`/`libx264`/
  `libx265` (and, for strict LGPL-2.1, without `--enable-version3` + `--enable-openssl`) — via a
  `CVC_FFMPEG_GPL=OFF` knob or an `ffmpeg-lgpl` recipe. The result is LGPL-2.1 `libav*` that links
  **directly into LGPL libcvc with no license boundary**. *This is exactly what the wasm/wasi builds
  already do* (`--disable-everything` + explicit LGPL decoders) — make native match wasm. For a *decode*
  handler you never need more than this.
- **Fallback — GPL only for GPL-only capability (H.264/HEVC encode), and prefer out-of-process.** The
  FSF-clean pattern is a **separate process** — shell out to the GPL `ffmpeg` executable over pipes (what
  `ffmpeg-cli` and downstream video-export tools already do). **`dlopen` of a GPL build is *not* a license firewall:**
  calling the `libav*` C ABI and passing `AVFrame`/`AVCodecContext` in one address space is exactly the
  "intimate, shared-internal-structures" case the FSF treats as a combined work. (The dynamic-linking =
  derivative theory is contested and unsettled in US courts — LGPL exists because of that uncertainty — so
  in-process dlopen of a GPL build is a **counsel judgment, not a safe harbor**.) The handler being
  registered *does* keep base libcvc clean (no ffmpeg symbol unless the backend TU is compiled/registered,
  like the ImageMagick handler), but that's about *optionality*, not about escaping GPL once you link.

> **Recipe defect to fix:** `ffmpeg/build.sh`'s banner comment claims it builds an "LGPL set" with "x264,
> x265 … excluded," while its `CONFIGURE_ARGS` pass `--enable-gpl --enable-libx264 --enable-libx265`.
> `recipe.yaml`'s `license: GPL-2.0-or-later` is correct; the build.sh comment is stale and misleads a
> license audit — correct it.

**9.9.12b The video backend — one RGBA-frame handler across native + wasm (Model 2 *and* WebCodecs; and
yes, Model 2 is native too).** §9.9.12a settled the *linked* case; this settles the *arms-length* case and
makes it symmetric across platforms. The whole thing collapses to **one handler contract** with a
per-platform/per-codec choice of backend:

> **The contract (unchanged from §9.9.11/§9.9.6).** A video backend does exactly one thing: *produce the
> next frame as RGBA8 into the pinned texture buffer, off the render thread, then call `texture_modified()`.*
> Nothing above it knows which decoder ran. The `.ari` scene just names a video source (§9.9.12,
> `handler: video_decode`); the runtime binds the backend by platform, codec, and license — the YAML never
> changes.

**Does Model 2 work in native mode? Yes — natively it is the *original*, not a port.** Model 2's essence is
not "a Web Worker"; it is *"ffmpeg as a fully separate module over a byte channel, no shared `libav*` structs,
no shared symbol table"* — the FSF-clean **separate-programs / mere-aggregation** boundary that §9.9.12a
already prescribes as the native GPL fallback ("prefer out-of-process… shell out to the GPL `ffmpeg`
executable over pipes"). The Web Worker is just the browser stand-in for a subprocess.

- **Native Model 2 = a separate `ffmpeg` *subprocess* over a pipe.** `Popen([ffmpeg, "-i", <src>, "-f",
  "rawvideo", "-pix_fmt", "rgba", "-"])`; a producer thread reads exactly `w*h*4` bytes/frame off `stdout`,
  `memcpy`s into the pinned RGBA8 buffer, then marshals `texture_modified()` to the render thread. The decode
  args are **byte-for-byte identical** to the wasm Worker's. Resolve the binary as the project already does —
  `os.path.join(sys.prefix, "bin", "ffmpeg[.exe]")` (bare `ffmpeg` is deliberately not on `PATH`; the static
  cvcpkg build lives in the active prefix). This reuses the exact out-of-process shape `ffmpeg-cli` and
  downstream video-export tools run — though those are **encode-direction, batch, disk-mediated** (`subprocess.run`, PNG→mp4);
  a *streaming decode* pump (`Popen` + `-f rawvideo`) is net-new code in the same shape.
- **Transport: simple pipe for v1; shm is a later micro-opt.** The pipe costs **one** copy at the boundary
  (kernel pipe → `read()` into the pinned buffer); single-digit-ms, decode-dominated — realtime-adequate. True
  cross-process zero-copy needs POSIX shm (`shm_open`+`mmap`/`memfd`) the pinned buffer aliases, but ffmpeg's
  CLI emits a byte stream to an fd and can't target an arbitrary segment — so shm would need a sidecar you own
  driving `libav*`, which *reintroduces the in-process GPL question*. Pipe wins for v1.
- **Do not reuse `state_transport_ipc` as the frame channel.** Despite the name it is **not shared memory** —
  it's a Unix-domain-socket transport (`AF_UNIX`/`SOCK_STREAM`, length-prefixed `CVCT` frames) and
  state-mutation-specific (HELLO/MUTATION, shard dispatch, journal/backfill). There is no shm frame-ring
  anywhere to reuse; if zero-copy is ever wanted, add a small *dedicated* shm ring.

So the answer is **yes, and it's the canonical form** — cleaner than native `dlopen` (which §9.9.12a warns is
*not* a firewall), symmetric with the wasm Worker, behind the identical handler.

**The general case (your "support WebCodecs") — no separate module for common codecs.**

- **wasm — `WebCodecs VideoDecoder`.** GPU-accelerated, low-latency, `VideoFrame` → RGBA
  (`copyTo({format:"RGBA"})` straight into the §9.9.11 pinned buffer, or WebGPU
  `importExternalTexture(videoFrame)` for the true-zero-copy GPU path). **Zero ffmpeg, zero GPL.** One real
  gap: **WebCodecs decodes elementary streams, it does not demux containers** — a §13 video URL must be
  demuxed in JS first (`fetch` → **mp4box.js** / a WebM parser → `EncodedVideoChunk` + config → decoder →
  `VideoFrame` → RGBA). Reach (Sept 2026): Chrome/Edge since 94, Safari 26 full, Firefox 130+ desktop —
  provide a fallback for old Safari / FF-Android.
- **native — the LGPL decode-only `libav*` linked in-process (§9.9.12a) *is* WebCodecs' native analog.** No
  subprocess, no boundary, and it demuxes containers itself (no demux gap); portable across mac/Linux/Windows.
  Optionally add a platform GPU decoder (VideoToolbox / NVDEC / VA-API / Media Foundation) as an accel backend
  behind the same interface — but LGPL-in-process is the default.

**The GPL / exotic-codec case — arms-length on both platforms (Model 2, symmetric).** wasm = **ffmpeg.wasm in
a Web Worker** (`ffmpegwasm/ffmpeg.wasm`, MEMFS `writeFile`/`exec`/`readFile`, `-pix_fmt rgba -f rawvideo`;
MT core over `SharedArrayBuffer` rides the existing COOP/COEP gate — `examples/wasm/serve.py`,
`CVC_WASM_PTHREADS`; also fills WebCodecs' demux gap). native = **the ffmpeg subprocess** above. Same
separate-programs boundary; needed only for a *GPL-built* binary (shared encode path, or an exotic GPL-only
decoder). *(Model 1 — Emscripten `SIDE_MODULE` + `emscripten_dlopen` — stays documented but **not selected**:
one shared heap/symbol table = no stronger a boundary than native `dlopen`, it ABI-locks both modules to the
same emsdk, and its Asyncify+dlopen bug class collides with the demos' `-sASYNCIFY` loop.)*

**Decision table — which backend fills the handler:**

| codec class | native | wasm |
|---|---|---|
| **general (common codec, realtime)** | LGPL decode-only `libav*` **linked in-process, no boundary** (§9.9.12a); optional GPU decoder (VideoToolbox/NVDEC/VA-API/MF) behind the same interface | **WebCodecs `VideoDecoder`** (GPU, zero-ffmpeg, zero-GPL) + a JS demuxer (mp4box.js) |
| **GPL / exotic codec** | **ffmpeg *subprocess*** — `Popen … -f rawvideo -pix_fmt rgba -`, read `w*h*4`/frame into the pinned buffer (**native Model 2**) | **ffmpeg.wasm in a Web Worker** (**Model 2**), SharedArrayBuffer + COOP/COEP; also covers demux-only |

Every cell satisfies the same one-RGBA-frame contract, so **back-pressure and buffering are identical
everywhere and unchanged from §9.9.4/§9.9.3a/§9.9.7:** the producer **coalesces-to-latest** (keep only the
newest completed frame, publish a lock-free latest-pointer, never queue a backlog); the render thread
pulls-latest on-thread and holds it for the whole frame; **double-buffer the pin** (pin A / pin B) so you
never `memcpy` into the buffer VTK is uploading; pace via the fixed-dt clock + `pacing:{hz,cap}`. Selecting a
backend is a compiled/registered-TU + recipe-knob decision (`CVC_FFMPEG_GPL` / `ffmpeg-lgpl`), never a DSL
change.

**9.9.12c A dedicated shared-memory ring — `cvc::ipc::shm_ring` (fast same-host large-buffer channel).**
§9.9.12b flagged "if zero-copy is ever wanted, add a small *dedicated* shm ring." This is that ring — a
general **same-host large-buffer channel**, the cross-process analog of the §9.9.4 in-process lock-free
latest-pointer. Grounding correction: `state_transport_ipc` is **not** shared memory (it's `AF_UNIX`/
`SOCK_STREAM`, `CVCT`-framed, mutation-specific), and no shm ring exists to reuse — so the ring is a **new
standalone primitive** in a `cvc::ipc` namespace, **not** a `state_transport` subclass (a frame is not a
`state_mutation`; the ring needs none of state_transport's shard/journal/subscription machinery).

- **Layout & publish:** one mapping = a POD header (`magic`, `format_epoch`, `w/h/stride/pix_fmt`,
  `producer_pid`, and `std::atomic<uint64_t> seq` + `atomic latest_index` + `heartbeat`) + N slots sized
  `w*h*4` (RGBA8, §9.9.11). **Triple-buffer + seqlock**: producer writes a free slot then publishes via one
  atomic `latest_index` store; consumer loads `latest_index` and **holds that slot for the whole render
  frame** (§9.9.4). Triple gives the *reader-owns-one* invariant (producer never touches the held slot).
  **Latest-wins is the only semantics** — dropped-by-overwrite, never a backlog (automatic backpressure).
  All atomics asserted lock-free **and address-free** (`ATOMIC_LLONG_LOCK_FREE==2`) so one object is valid
  mapped at two addresses.
- **Lifecycle:** Linux **preferred — `memfd_create` + `SCM_RIGHTS` fd-passing over the existing UDS**: no
  `/dev/shm` name, kernel reaps on last-fd-close → **zero crash-leak**. macOS fallback: named
  `shm_open(O_EXCL, 0600)` `cvc.frame.<pid>.<uuid>` + RAII `shm_unlink` + a startup sweep that unlinks
  segments whose embedded pid is dead. Boost.Interprocess (already header-only in every deps prefix) is the
  portable fallback; **don't** use its mutex/condition (defeats lock-free).
- **The honest ffmpeg caveat — shm removes NO copy for the CLI.** The ffmpeg *CLI* writes a byte stream to
  an fd and **can't** target a shm segment, and the pipe already lands one copy *in the destination* — so
  shm changes *which process owns the one copy*, not the copy count. **The pipe stays the v1 default**
  (§9.9.12b). shm wins in exactly two shapes: **(1)** between **our own** processes — a decode-*pump*
  process → shm slot → renderer process makes that second crossing zero-copy; **(2)** a **sidecar decoder we
  own** driving `libav*` (`sws_scale` straight into the slot). **License follows the sidecar binary, not the
  shared memory** — a separate-program sidecar is the same FSF mere-aggregation boundary a pipe has; GPL
  reappears only if `libav*` is linked *in-process*.
- **wasm:** cross-"process" shm = **SharedArrayBuffer** across a Web Worker under the existing COOP/COEP gate
  (`CVC_WASM_PTHREADS`, `serve.py`); the header+slots+atomic-`latest_index` contract maps 1:1 onto a SAB via
  `Atomics.*`. Single-threaded (no SAB) falls back to `postMessage(transfer)` (one copy) or the §9.9.9
  inline step. POSIX-shm vs SAB vs inline is a runtime choice behind one ring contract — **never a DSL
  change**.

*Phasing:* **A** the primitive (`memfd`+`SCM_RIGHTS` / named `shm_open`, triple-buffer+seqlock, crash-reaper,
a fork-based two-process gtest) — ships independent of any video code; **B** wire into native Model 2 (split
the video backend into a decode-pump process + renderer with `shm_ring` between them); **C** the wasm SAB
backend; **D** an optional `shm_blob_channel` off `state_transport_ipc` for large same-host
`fetch_chunk`/blob payloads (fd over the UDS, `mmap`, bypass the 64 MiB `CVCT` frame path). *(Open: Windows
`CreateFileMapping`/`DuplicateHandle` — dropped for v1 like the UDS; the fd-passing handshake; the macOS
reaper policy.)*

**9.9.13 A render-to-texture source — the "TV connected to a scene camera".** A second camera/view
rendered into a texture another node samples:

```yaml
- node: security_monitor
  type: geometry
  source:
    stream:
      render_to_texture: { view: security_cam, size: [1024, 768] }   # a §9.5 view/camera ref
      pacing: { hz: 30 }
```

Two tiers: **(a) available now — CPU readback:** `ViewportManager::frameRGB()` (a whole-window
`glReadPixels`) → wrap as `cvc::image` → `setTexture(zeroCopy=true)` + `texture_modified()` each frame.
Functional but two full-frame bus trips and it captures the whole window, not one view — bus-bound. **(b)
ideal — GPU FBO-share:** a dedicated `vtkRenderer` renders into an FBO-attached `vtkTextureObject` (the
OceanFFT `vtkOpenGLFramebufferObject` pattern) and the mesh **samples** it GPU-side via the
already-shipping `setShaderTexture(name, vtkTextureObject*)` — **zero readback, zero re-upload**. The
sampling half already exists; only "render a scene into the FBO" (vs OceanFFT's fragment quad) is new.
**Ship (a) now, file (b) as follow-up.** *Rendering a view into a texture is built:* every Ariadne
`viewport` widget draws its view into a texture of its own and shows it as an image
(`Viewport::setTextureSize` / `texture()`, shell phase SH2, ARIADNE.md §5.18). A node sampling such
a texture is still to do.

---

### 9.10 Clipping — `clip:`

*Implemented.* Any node may carry a `clip:` block: half-spaces that cut away part of what it draws.

```yaml
scene:
  nodes:
    - node: region                     # a group as a clip REGION for everything below it
      type: group
      transform: { position: [10, 0, 0] }
      clip:
        box: [-1, -1, -1, 1, 1, 1]     # keep the inside; or box: { min: [..], max: [..] }
        planes:                         # and/or half-spaces, each keeping the side its normal points into
          - { origin: [0, 0, 0.5], normal: [0, 0, -1] }          # keep z <= 0.5
          - { normal: [1, 0, 0], offset: sim.cut_x }             # a live cut: offset bound to state
          - { normal: [0, 1, 0], offset: { bind: sim.cut_y, default: -0.25 } }
      children:
        - node: bunny
          type: geometry
          source: { file: bunny.ply }
          clip: { planes: [ { normal: [0, -1, 0] } ] }           # its own plane, ON TOP of the region's
    - node: head
      type: volume
      source: { file: head.rawiv }
      clip: { children: true }         # clip everything below `head` to head's own volume box
```

**Coordinates.** Every clip coordinate is in the **declaring node's own frame**: the frame its geometry or
volume is defined in, *before* its `transform:`. The clip therefore moves, turns and scales with the node,
like its geometry (it is applied through `GraphicsNode::setClipPlanes`, which re-poses the planes on every
transform change, including the per-frame pose path). A plane inherited from an ancestor stays in that
ancestor's frame.

**Which side is kept.** A plane keeps the side its normal points **into**: with n̂ the unit normal, a point
x survives where n̂·(x − origin) ≥ `offset`, i.e. the plane passes through origin + offset·n̂. `origin`
defaults to the node's origin and `offset` to 0, so `{ normal: [1,0,0], offset: 0.3 }` keeps x ≥ 0.3.
This is VTK's convention and `cvc::volren::cut_plane`'s. A `box:` contributes its six inward faces (keep
the inside).

**Live cuts.** `offset:` may be a number, a bare state path, or `{ bind, default }`. A bound offset
resolves with the same rule as widget binds (§3.5), is read without seeding (the widget that owns the key
seeds it; `default` is only the fallback while it is unset, and a non-number counts as unset), and is
re-read every frame by `tick_scene`. A slider on the same path drags the cut. Moving a plane is cheap:
the plane objects are updated in place, with no re-hand and no shader rebuild.

**What it clips.** A node's `clip:` clips the node **and everything below it**, on top of every
ancestor's: a node is clipped by its own planes first, then its parent's, and so on up.
`children: true` is the other source: everything below the node is clipped to the node's **own
bounds** (the extent of its mesh / volume, refitted when its data changes), and the node itself is not.
Clips are also reactive node state: `<node>.clip_planes` (`px,py,pz,nx,ny,nz` per plane, local frame)
and `<node>.clip_children` (§11), writable from widgets, actions or Python.

**Per renderer.**

| `type:` | clipped by | at most |
|---|---|---|
| `geometry` | VTK's poly-data mapper (shader clip distances) | 6 planes |
| `volume` | VTK's GPU volume mapper | 8 |
| `volren` | `cvc::volren` cut planes (the volume, never its billboard quad) | 8 (the CUDA limit; more falls back to the CPU raycaster) |
| `volslice` | its slice polygons, through the poly-data mapper | 6 |
| `group` | nothing of its own; passes its planes down | — |

Over the cap, the **nearest** planes apply (the node's own, then its parent's, …) and the realizer warns.
**VTK 9.5's low-memory mapper honours no clip planes at all**, and it is the WebGL/GLES default (and what
`CVCGL_LOWMEM_MAPPER=force` selects natively). A clipped node there draws unclipped, and the realizer warns.
A zero normal or an inverted `box:` is warned about and dropped. Clip and `shader:` coexist: the shader
presets leave VTK's `//VTK::Clip::Dec/Impl` markers in place, and an inline `shader:` stage must re-include
any clip marker it replaces.

## 10. Transfer functions

A transfer function is **structured, typed data**, not a stringified scalar — so it rides the
`state_object` **`data()` typed channel** (Q1, §4.3: `state-data-get`/`state-data-set`,
`data_object` value), the same channel a color or vector tunable uses. That gives the TF one
place to live that round-trips as a real typed blob, drives the renderer reactively, and is
what a TF editor widget binds to like any other widget. One TF model already serves every
volume renderer in libcvc: the canonical `cvc::volren::transfer_function` (a sorted vector of
`{value, r,g,b,a}` points, `sample()` piecewise-linear) is shared verbatim by `volren` and
`volslice`, and `VolumeNode` consumes the same two flat arrays into VTK's own
`vtkColorTransferFunction`/`vtkPiecewiseFunction`. Each renderer **bakes** the TF at its own
resolution (`volren` 1024, `volslice` 256, VTK interpolates its points).

### 10.1 Two authoring forms: control **nodes** OR a raw **table**

A node's `transfer_function:` is **either** a set of control nodes the loader interpolates into
a table, **or** a raw baked table supplied directly — both lower to the same per-consumer LUT.

- **Control nodes** (primary, editor-native — the ColorTable2 shape). Two independent,
  position-sorted lists, because color and opacity control points need not coincide:
  **color nodes** (`scalar → rgb`) and **alpha nodes** (`scalar → a`), plus optional
  **isocontour nodes** (`scalar → id`) — which do **not** feed the LUT; they drive live
  isosurface extraction, so they are a separate attachment kept out of the table path.
- **Raw table** — an explicit `table:` of N RGBA entries (e.g. 256) + a domain; the baked form.

**Regeneration contract:** the nodes are the source of truth, the table is a derived cache. On
**any** node change the loader marks the LUT dirty and **regenerates it on the fly** —
piecewise-linear, clamped to [0,1], exact first/last entries at the ends (ColorTable2's proven
boundary rule). 1D regenerates the whole LUT cheaply; higher-D rebakes only the dirty
primitive's bounding box. Reactive edge: `data()` write → dirty → rebake → re-render.

```yaml
# 1D TF, control-node form (the ColorTable2 lift)
nodes:
  - node: skull
    type: volren
    transfer_function:
      dims: 1                              # one axis; see §10.2
      domain: auto                         # follow the volume's [min,max]; or {min, max}
      resolution: 256                      # baked LUT size — a DEFAULT, not hardcoded (the legacy 256 was a bug)
      opacity_cubed: false                 # ColorTable2's v³ low-opacity trick, optional
      color:                               # scalar → rgb (endpoints auto-inserted at 0 and 1)
        - { at: 0.0, rgb: [0,0,0] }
        - { at: 0.5, rgb: [1,0,0] }
        - { at: 1.0, rgb: [0,1,0] }
      alpha:                               # scalar → a, independently placed
        - { at: 0.0, a: 0.0 }
        - { at: 0.25, a: 0.75 }
        - { at: 1.0, a: 1.0 }
      isocontours:                         # optional; drives isosurface extraction, not the LUT
        - { at: 0.6, id: bone }

# 1D TF, raw-table form — a directly supplied 256-entry LUT
transfer_function:
  dims: 1
  domain: { min: 0, max: 255 }
  table: { size: 256, rgba: [ 0,0,0,0,  1,0,0,0.2,  … ] }   # N × RGBA, resampled per consumer
```

Back-compat: the 1D control-node form lowers to the existing split state keys
(`…transfer_function.color` = CSV `value,r,g,b`; `…transfer_function.opacity` = CSV `value,a`;
`merge_ramps()` fuses them), so nothing reading those today breaks; the structured/nD payload
rides `data()` alongside. The legacy `gradient_ramp` (a 1D `|gradient|`→alpha multiplier) and
the separate `isosurfaces` list are declarable as sibling fields.

> **Caveat (tracked):** `volren`/`volslice` are two-way state-bound (state write → re-read →
> re-bake → re-render), but **`VolumeNode`'s TF is one-way today** — `handleStateChanged` does
> not re-read the TF, so a TF editor bound to a VTK `VolumeNode` won't drive it until
> `VolumeNode.handleStateChanged` is extended to consume the TF.

### 10.2 Dimensionality is a runtime property — `dims:` / `axes:` with room for nD

Dimensionality is **one field on one TF type**, not N types — adopting the unified model from
the **volrover3 modernization roadmap §11–§12** (`2026-08-11-volrover3-roadmap.md`, maintained
outside this repository; the `CVC-modernization*.md` trio only records the parity gap
and the `cvcQt` consolidation). A TF is a function of an ordered **tuple of axes**; `dims:` (or
the length of `axes:`) *is* the dimensionality — 1D today, 2D/3D supported, shape open for
nD/4D (a `Time` axis + keyframes).

```yaml
axes:
  - { kind: value,        field: density, domain: auto }                 # axis 0 = today's only axis
  - { kind: gradient_mag, field: "",      domain: { min: 0, max: 1 } }   # axis 1
  # kind ∈ { value, gradient_mag, gradient2, time, custom }; each axis its own domain
```

For 2D+ the point lists give way to **primitives** (brushes in the axis plane —
`tent`/`rectangle`/`gaussian`/`bezier`/`freeform`), the generalization of control nodes:

```yaml
# 2D TF sketch (Kniss value × gradient-magnitude), same node type, +1 axis
transfer_function:
  dims: 2
  axes:
    - { kind: value,        field: density, domain: auto }
    - { kind: gradient_mag, field: "",      domain: { min: 0, max: 1 } }
  resolution: [256, 256]                    # per-axis (128 typical for 3D/4D)
  primitives:
    - { kind: gaussian,  coords: [0.40, 0.20, 0.05, 0.08], rgba: [1, 0.8, 0, 0.8] }
    - { kind: rectangle, coords: [0.70, 0.90, 0.60, 1.00], rgba: [0.2, 0.4, 1, 0.4] }
```

The baked form generalizes cleanly (`baked_transfer_function` is already "flat array + domain";
an nD bake is "flat array of ∏(sizes) + per-axis [lo,hi] + lookup"). **Reality check:** the
*renderers* are 1D today (the only multi-axis precursor is `gradient_ramp`, a separable alpha
multiplier). So **2D/3D declarations will be authorable before the raycaster can consume them**
— the DSL intentionally leads the renderer here; 1D is fully wired, nD reserves the shape.

### 10.3 The editor widget is a first-class DSL widget (ColorTable2 — landed)

> **Status (2026-10):** landed as the built-in `tf_editor` kind, documented in
> [`docs/TRANSFER_FUNCTIONS.md`](../TRANSFER_FUNCTIONS.md). The 1D node model (`cvc::tf::model`),
> the ImGui editor and a composed fallback for every other backend, `.vinay` read/write and `.ctbl`
> export, the histogram / contour spectrum / contour tree layers (the spectrum and the tree ported
> into libcvc from libContour and VolumeRover's `contourtree`, both resumable and computed on the
> state_exec scheduler so single-threaded wasm needs no thread), per-node renderer bindings for
> volren / volslice / the VTK volume / fe_lab, and the shipped `transfer_function` component.
> One deviation from the text below: the model rides the **`value()`** channel as one JSON string,
> not `data()` — `value()` is equality-guarded, persisted and replicated, which `data()` is not, and
> a conference peer or a saved session must carry the transfer function. 2D/nD editing remains
> future work.


The forthcoming editor (the **ColorTable2** Qt widget from VolumeRover2, not yet ported) is a
DSL **widget node** that **binds to a TF's `data()` channel** — the widget is a *view*, the TF
data is the *model*, edits flow model → LUT → renderer as an ordinary reactive edge (ColorTable2's
`changed()` becomes a DSL edge, like a slider's two-way bind). ColorTable2's model is exactly
the node model above (`color_node`/`opacity_node`/`isocontour_node` sets, normalized [0,1],
`getTable(size)` → baked RGBA). One widget family covers all dimensionalities by inspecting
`axes` (1D = the ColorTable2 port `cvcQt::ColorTable`; 2D/3D/4D = `cvcQt::TransferFunctionEditor`
— the two existing widgets reconciled as *views over one model*, per the roadmap).

```yaml
windows:
  - window: Transfer Function
    children:
      - tf_editor: skull_tf
        bind: /cvcgl.graphics.root.children.skull.transfer_function   # the node's TF data() channel (§11.3)
        interactive_updates: true                   # emit-on-drag vs on-release (ColorTable2's flag)
        layers: [ histogram, contour_spectrum ]     # overlays supplied FROM OUTSIDE as generic
                                                     # 1D-function / 2D-geometry layers (no VolMagick
                                                     # knowledge baked in — per ColorTable2's own TODO)
```

Because the TF lives on `data()`, the same editor drives `volren`, `volslice`, and (once
`VolumeNode` re-reads its TF) the VTK path, and round-trips into the scene file. Persistence
targets the roadmap's JSON form (`axes` + `primitives` + optional keyframes + optional baked
LUT); a **load-only importer** (`load_vinay`) reads legacy ColorTable2 `.vinay` text presets.

---

## 11. Where a loaded UI lands in the state tree

There is **one per-app root state** (`cvc::state::instance(app&)`); there is **no `cvcgl` wrapper
above it and no app-id segment**, and `SEPARATOR` is `.` (dot). `cvcgl` (the default `SceneGraph`
prefix) is a *direct child* of the app root, and so are `state_exec` and the UI subtree. The app
root concretely holds:

```
cvcgl.graphics.root.children.<node>.{position,rotation,scale,matrix,show_bbox,clip_planes,clip_children,children.*}   # scene nodes (CSV keys)
cvcgl.shadows.{enabled,resolution,interval}
cvcgl.lighting.{key_intensity,…,stage_x,…,ambient,show_gizmos,…}          # the StageLighting rig
cvcgl.viewers.<v>.{camera.*, ui.*, hud.*, layout.*}                        # per-viewer objects
cvcgl.active_viewport
state_exec.defaults.<key>      state_exec.schedulers.<id>.<key>            # scheduler config (only state_exec footprint)
```

(`cvcgl.viewers.<v>.ui` = `UiSettings` `visible/scale/touch_mode/panels_open/toggle_button`;
`.camera` = `CameraController` mode/pose/settings/keys/track; `.hud` = `FpsHud`; `.layout` =
`ViewportLayout`.) Node keys are flat CSV strings (`position`="x,y,z", `matrix`=16 CSV), published
through the scene's coalesced `state_publisher`.

### 11.1 The UI subtree — `ui.docs.<docId>`, a sibling of `cvcgl`

A loaded UI document deserializes into its **own top-level subtree**, *not* under
`cvcgl.viewers.<v>.ui` (already owned by `ImGuiOverlay`; and a UI routinely spans multiple viewers
and scenes, so it can't nest in one viewer):

```
ui.docs.<docId>.meta                  viewer:, prefix:, source, ui version
ui.docs.<docId>.tree.<id>.*           the widget tree — one state_object per widget (11.2)
ui.docs.<docId>.panels.<panelId>.*    per-panel transient state + the panel's chroot root for its handlers
ui.docs.<docId>.values.<id>           loader value: store for transient widgets with no state home (rare)
ui.docs.<docId>.ev.<nodeId>.<kind>    the msg-send/msg-recv channels for §7.1 resident handlers
ui.docs.<docId>.includes.<as>.*       a load:'d sub-UI's namespaced subtree + chroot (§12)
```

### 11.2 The widget tree mirrors the scene-node idiom

Each widget deserializes into `ui.docs.<doc>.tree.<id>` using the **same `state_object` convention
scene nodes use** — flat CSV keys + `.children.<name>` recursion — so a Qt widget port maps onto a
state subtree the same way a `GraphicsNode` does:

```
ui.docs.<doc>.tree.<id>.geometry      "x,y,w,h"
ui.docs.<doc>.tree.<id>.size_policy    "expanding,fixed"
ui.docs.<doc>.tree.<id>.layout         "vertical"
ui.docs.<doc>.tree.<id>.visible / .enabled / .collapsed
ui.docs.<doc>.tree.<id>.children.<name> …   (recursion, same spelling as GraphicsNode)
```

Spelling the container key `.children.<name>` lets one traversal/bind machinery walk both trees.
(Cross-run persistence stays out of scope, decision #4 — this is the *runtime* tree.)

### 11.3 How `bind: <path>` resolves — three cases

- **Bare relative** (`bind: some.tunable`) → against the widget's **panel/doc chroot root**
  (`ui.docs.<doc>.panels.<panelId>` or `ui.docs.<doc>`). The common case for promoted-local
  tunables (decision #2); two includes of a unit can't clobber each other (§7.8).
- **Leading `/`** (`bind: /cvcgl.graphics.root.children.bunny.show_bbox`) → **app-root-absolute**,
  the *only* way to reach scene-node state (scene nodes live outside any UI chroot). Realized at
  the **loader level** (a second un-chrooted resolver / a link node), not by the intrinsics (§7.8.2).
- **Scene-qualified** → splice onto the doc's `meta.prefix` via the canonical helpers, never concat:
  `<prefix>.graphics.root.children.<node>.<key>`, `<prefix>.shadows.<key>`, `<prefix>.lighting.<key>`,
  `<prefix>.viewers.<v>.camera.<key>`.

A **typed/structured** tunable (color, vector, TF) routes through the `data()` channel at the same
node path (§4.3, §10). A document declares its mount id + bindings in the header:

```yaml
ui: 0.3
doc: nav_city_drive        # → ui.docs.nav_city_drive.*  (mount prefix; default = source basename)
viewer: main               # → meta.viewer ; binds camera/hud/ui host to cvcgl.viewers.main
prefix: cvcgl              # → meta.prefix ; scene-qualified binds splice onto this
chroot: per_panel          # per_panel (default) | per_doc  (the §4.8/§7.8 granularity)
```

Two UIs over one scene get distinct `ui.docs.<docId>` subtrees and both bind (absolute) to the
same `cvcgl.*` scene keys, which two-way binding reconciles.

### 11.4 Lifecycle, coexistence, and runtime persistence

The state subtree **is** the document at runtime — there is no separate in-memory document object —
which is what makes every widget bindable/watchable and lets a second viewer or a `state_observer` see
the whole UI. `meta` is written once at load (`viewer`/`prefix`/`source` URI/`chroot`/`mounts` — the
allocated `<as> → resolved-URI + prefix` table for the cycle guard and hot-reload) and is read-only
after.

**Unload is the mirror of load and must be ordered:** (1) `kill_process` every resident handler in the
doc (so no tick writes into a subtree mid-teardown); (2) `state-unwatch` every watch rooted in it; (3)
`state-expire`/`state-delete` the whole `ui.docs.<docId>`. **Kill-then-delete, never delete-then-kill** —
handler bodies live only in the scheduler's in-memory `processes_` map and still hold `&ctx` into the
nodes, so deleting the subtree first orphans live processes onto freed state (the `intrinsics_context`
must outlive its handlers). A `load:`'d mount unloads the same way scoped to `includes.<as>.*` — hot-reload
(§12) is exactly a scoped unload + reload of one mount.

**Two docs over one scene** share nothing at the UI layer (distinct `ui.docs.<docId>` subtrees); they
meet only where both bind (absolute) the same `cvcgl.*` scene keys, reconciled by the coalesced
publisher. This is *why* the UI subtree is a top-level sibling and not nested under
`cvcgl.viewers.<v>.ui` — a doc routinely spans multiple viewers/scenes.

**Runtime widget geometry/layout/visible/collapsed persist in the tree, not across runs.** A user
drag/resize/collapse writes back to `ui.docs.<doc>.tree.<id>.{geometry,tracks,visible,collapsed}` (the
two-way edge): the walk reads those to seed `SetNextWindowPos/Size/Collapsed` / split-pane heights when
present, then writes the post-interaction values back at end-of-frame, so the state node is the
authority next frame. ✅ **Landed for `geometry` (window pos+size) and `tracks` (split-pane sizes)** —
the ImGui backend seeds with `FirstUseEver` (never re-forced, §16.2) and reports the current geometry
back through a state-free backend seam; the core owns the `cvc::state` read/seed/write and rounds to px
so a static surface no-ops the write. `collapsed` folds into the geometry back-fill (a collapsed window
keeps its stored content size); a distinct `visible`/`collapsed` key is a follow-up.
`layout`/`size_policy` are authored keys a handler *may* rewrite to re-flow live. Cross-run persistence
stays out of scope (decision #4) — and a `save()` of `ui.docs.<doc>` would capture only the `value()`
channel (geometry/visible/collapsed persist; a widget's `data()`-channel typed model does not — the
§13 `?data` caveat), so durable layout would need an explicit codec, not a free `json()` dump.

### 11.5 The dynamic-DOM reconcile discipline — one commit boundary per frame

The retained widget tree (`ui.docs.<doc>.tree`, §11.2) **is the DOM**; the immediate-mode draw walk (§4.1)
**is the renderer** — one closure re-walks the tree every frame re-emitting `ImGui::*`. A "live Ari edit" —
an author, an action, or a remote source changing the tree — is just a state write, and the next walk
reflects it. This section is what keeps that live-edit path from trapping the render loop.

**11.5.1 The one reconcile/commit boundary.** The draw closure runs **mid-render** (inside VTK's
`StartEvent`, `frameOpen==true` its whole duration). So **every structural mutation — add/remove a widget,
change a property, swap a reloaded fragment — is applied while `frameOpen==false`**: after `renderFrame()`
of frame *N*, before `beginFrame()` of *N+1*, in the host drain phase (§4.7). This is the **single commit
boundary per frame**; the walk always reads a **stable tree for the whole frame** (a mid-walk structural
edit would desync the walker's `Begin`/`End` pairing). Model it on the §9.9.4 handoff — *the
`state_publisher` model applied to the DOM*: build the new subtree off the draw path, publish by one atomic
pointer swap (coalesce-to-latest), the **next** frame's walk picks it up. §12.5 hot-reload already does
exactly this (deferred scoped unload+reload of one mount); §11.5 generalizes it to *all* tree edits.

**11.5.2 The change gate — reload only on *actual* change; the render path can never trigger one.** Grounded
correction: **`cvc::state` has no monotonic generation counter and no per-node dirty flag** — only
`boost::signals2` (`valueChanged`/`childChanged`/`dataChanged`) and a per-node **MTime** (`_lastMod`), with
an **edge-gated** setter (`value()` early-returns if unchanged, so `valueChanged` fires only on a real
change). The sanctioned watch (`state-watch`, backing `on_change:`) is deliberately **poll + last-value
string diff** (signals2 segfaults on macOS): `poll_watches()` fires only when `cur != last_value`. So
**"reload only when it actually changed" is gated on a change *edge*/diff, never on re-reading `value()` from
the render path** — the scheme-appropriate edge is exactly §12.5's: `state://`→a `state-watch` diff,
`file://`→mtime/inotify, `http(s)://`→ETag/`poll:<sec>`. **The load-bearing safety property: the render walk
is a pure reader** — read-only slots run on a read-only evaluator env (a stray write *fails at load*), and
actions only *enqueue* intents drained off-callback (§4.7) — so a frame physically cannot cause a change it
reacts to within the same frame. A strict monotonic gate, if wanted, is a per-source generation integer the
**reconciler** (not the walk) bumps on an accepted reload — off the hot path, which also kills per-frame
re-parse.

**11.5.3 The loop-breaking rules** (feedback risk is confined to the action/watch lanes, time-separated from
the walk):

1. **Coalesce-to-latest.** All writes go through `state_publisher` — last-value-per-path, one background
   flush per world-clock tick, eventually-consistent. A write storm collapses to one write/path/flush.
2. **Self-echo guard.** Reuse the existing re-entry guards — `ImGuiOverlay::applyingState` and
   `state_publisher::in_flush()` (a thread-local flush-depth counter) — so a UI-driven write cannot
   synchronously re-invoke the draw.
3. **Max-reconcile-per-frame + debounce.** Cap fragment swaps/re-parses per frame (like §4.7's per-tick
   drain budget) so a burst of remote updates **spreads over frames** instead of stalling one; debounce the
   reload trigger (collapse N changes in a window into one re-parse — what `poll:<sec>` and the flush cadence
   already give).
4. **Structural cycle guard (§12.4).** The visited-set keyed on the fully-resolved URI + max depth catches
   `a → b → a` even through a `state:` indirection; navigation reuses it.
5. **Reconcile keyed on stable node id.** Diff old vs new tree **by `tree.<id>`**, not position — an
   unchanged node keeps its identity, and since `ui.docs.<doc>.tree.<id>` **is** where its transient runtime
   state lives (window geometry, `visible`/`collapsed`, scroll, in-progress drag), it **keeps that state
   across a fragment reload**. Only genuinely changed nodes are touched. (React-style keyed reconciliation
   over the state tree.)

Net: the render path is **read-only + edge-gated**; every write is **coalesced + self-echo-guarded**; reload
is **diff/generation-gated, budgeted, debounced**; structure is **cycle-guarded**; reconciliation is
**id-keyed** so unchanged widgets + their transient state persist. No synchronous write→signal→re-walk cycle
can form.

**11.5.4 The "Ari browser" model.** The discipline above is exactly what makes an Ari app behave like a
**browser**: a shell whose content area `load:`s `.ari` fragments from URIs (§13) and swaps them **as the
user navigates** — each navigation a fragment swap at the §11.5.1 boundary, needing nothing beyond `load:` +
a nav stack:

- **The content mount is a `load:` whose URI is bound to state** (`ui.nav.current`). Navigating = writing a
  new URI to that node; `reload: on_change` performs the §11.4 ordered unload+remount at the reconcile
  boundary (the same swap as §12.5 hot-reload, triggered by navigation). The walk only ever sees a
  fully-built tree — a half-loaded page is never walked.
- **History lives in state** — `ui.nav.stack.*` (visited URIs + a cursor); `nav.back`/`nav.forward`/`nav.go`
  are deferred `state_exec` actions that move the cursor and rewrite `ui.nav.current`. Because history *is*
  state it's inspectable and bindable (a breadcrumb bar = `repeat:` over `ui.nav.stack`).
- **Prefetch + cache (§13.5)** — an early `resolve()` of a likely-next URI off the draw path warms the
  cache; `http(s)` is content-addressed, `file://` honors mtime, `state://` is live.
- **Loop safety carries over verbatim** — remote UI faster than a frame is bounded by the reconcile budget +
  debounce (rule 3); a page that loads back to one on the stack hard-errors via the cycle guard (rule 4);
  returning by Back re-mounts fresh while the shell chrome's scroll/geometry survive by id-keyed reconcile
  (rule 5).

```yaml
# An Ari "browser": address bar + back/forward + a content area that pulls .ari from anywhere §13 resolves
root:
  layout: { kind: vertical }                 # tiled shell: chrome row on top, content fills the rest
  children:
    - window: Nav bar
      at: [0, 0]
      size: { policy: [expanding, fixed], hint: [0, 32] }
      frame: { chrome: [] }                  # shell chrome — no titlebar/move/resize
      layout: { kind: horizontal }
      children:
        - { small_button: "◀", on: nav.back }
        - { small_button: "▶", on: nav.forward }
        - { input_text: url, bind: ui.nav.field }
        - { button: "Go", on: (nav.go (state-get "ui.nav.field")) }
    - window: Content
      at: [1, 0]
      size: { policy: [expanding, expanding] }
      frame: { chrome: [] }
      children:
        - load: state://ui.nav.current?value  # the node HOLDS the fragment URI, re-dispatched (§13.3)
          as: page
          reload: on_change                    # swap at the reconcile boundary when ui.nav.current changes
```

`nav.go`/`nav.back`/`nav.forward` push/pop `ui.nav.stack.*` and write `ui.nav.current`; the mount
re-dispatches to whatever URI the node holds (`file://`, `http(s)://`, or another `state://`). A genuine
browser — address bar, history, a content area pulling fresh `.ari` from anywhere §13 resolves — with the
render path **provably never trapped**, because every swap lands at the one between-frames commit boundary
and every trigger is edge-gated, budgeted, and cycle-guarded.

---

## 12. Loading sub-UIs and sub-scene-graphs (modularization)

> **Status — in-document `include:` AND cross-file `import:` are LANDED** (`cvc::ariadne` loader).
> A top-level `units:` map holds reusable widget templates; `include: <unit>` with `args: {k: v}`
> instantiates one at load time (clone the template, substitute `{k}` tokens into the cloned
> scalar values in a single pass, parse). Units are collected before the body (any-order,
> mutually referential); a self-referential unit — or a fan-out bomb — is refused by a name-based
> expansion-stack guard; an unknown unit warns and renders empty. This is the `include`/`repeat`
> (§3.7) template layer — **shared scope, no fetch**.
>
> A top-level **`import:`** (a URI or list) makes a **cross-file library**: it merges another
> `.ari` file's `units:` into the document, routed through the shared §13 `uri_resolver`,
> relative to the importing file's directory, recursing into a library's own imports and
> dedup/cycle-guarded on the resolved canonical path. Local units override an imported one of the
> same name; import-vs-import collisions warn. A reusable **window** is just a unit whose template
> is a `window`, so `import:` + `include:` gives a reusable library of units AND windows across
> programs. `file://` (+ bare paths) is built in; **`state://` is now LANDED too** (§13.3), so a
> units/window library can live in the state tree and be imported the same way; `http(s)://`
> libraries still need a registered resolver handler.
>
> **The `load:` fragment mount is now LANDED** (`cvc::ariadne`, roadmap §12.1). A `load: <uri>`
> child mounts an external `.ari` fragment as an **isolated module**: its widget subtree, binds,
> reactive predicates, and `init:` are chrooted to `ui.docs.<doc>.includes.<as>` (keyed on the
> mount id `as:`, basename default, sibling duplicates disambiguated), and its `units:` are its
> own (a fresh parse context) — `include:`/`import:` stay shared-scope by contrast. `args:`
> substitute like `include:`. A resolved-URI cycle guard + per-chain depth cap + document-wide
> aggregate mount cap bound recursion/fan-out. Parent-scope access is **default-deny**: a module
> reaches only the scopes a **`link:`** map grants, wired as **transparent link-node holes**
> (`link: { name: target }` = rw; `{ to:, mode: ro|rw }`; `mode` fails closed; a `/`-prefixed name
> is rejected; holes are torn down + re-wired on reconcile so a re-mount can't inherit a stale
> grant), and reads/writes follow the hole to the target (both DSL `state-get` and widget binds).
> A fragment may **`needs:`**-declare the hole names it expects (warns if the mount omits one —
> the `requires:` analogue). Per-mount `init:` runs **once** at the sub-prefix (after its holes),
> never re-running on a rebuild. Remaining: the **`http(s)://` handler** (a networking dependency
> — a registered handler, so addable without core changes), node **`source:`** through the
> resolver (§9/§13.4), and **hot-reload** (§12.5).

`include`/`repeat` (§3.7) template widgets **in-document**. `load:` is the **cross-file module**
primitive: it mounts an **external** `.ari` fragment (a sub-UI or a sub-scene) **as
its own namespaced subtree with its own chroot**. As of v0.8 its argument is a **URI** resolved through
the shared `uri_resolver` (§13), so a fragment can come from a file, a web URL, or a state node — the
same resolver that backs `include:` and node `source:`.

### 12.1 `load:` a sub-UI fragment

```yaml
root:
  - widget: telemetry_dock
    type: group
    layout: { kind: vertical }
    children:
      - load: file://panels/stats_panel.ari    # or state://…  or https://…  (bare = file:, §13)
        as: stats                             # mount id under this parent
        args: { vehicle: 0, max_range: 4000 }    # substituted before parse, like include args
        prefix: null                          # optional scene prefix for the fragment's scene-binds
        reload: on_change                     # off (default) | on_change | poll:<sec>   (hot-reload, §12.5)
```

- **Namespaced state.** The fragment's tree lands at `ui.docs.<doc>.includes.stats.*`, and its
  resident handlers (§7.1) are chrooted to that subtree via a fresh `apply_chroot` (§7.8.1); its
  `ev.*` channels are namespaced `ui.docs.<doc>.ev.stats.<node>.<kind>` (the scheduler queue keys on
  the raw string, §7.8.5). An auto-`PushID` on the mount guards ImGui id collisions.
- **Nested chroot** = the loader chrooting each level's handlers to the deeper path at wire time
  (no in-evaluator nesting, §7.8.7).
- **Binds** resolve against the mount prefix: a bare `bind:` → `ui.docs.<doc>.includes.stats`; `/` →
  app root (loader-realized); scene-qualified → the fragment's `prefix:` arg (default = host's
  `meta.prefix`). A **relative `load:`/`source:` inside the fragment** resolves against the URI it was
  loaded from (its `mount_base`, §13).

### 12.2 `load:` a sub-scene-graph

Because **every scene path is `<prefix>.`-relative**, giving a fragment its own `SceneGraph` prefix
namespaces the whole sub-scene for free:

```yaml
scene:
  nodes:
    - load: scenes/city_block.ari      # a scene fragment
      as: block_a
      prefix: cvcgl.block_a                    # SceneGraph(app, "cvcgl.block_a") — its whole subtree
      transform: { position: [500, 0, 0] }     # host-applied mount transform
```

The fragment's nodes become `cvcgl.block_a.graphics.root.children.*`; its lights/shadows/viewers are
under `cvcgl.block_a.*`. A PiP/minimap over a second scene (§9.6) is exactly a `view_embed` whose
camera is `cvcgl.block_a.viewers.<name>.camera`. Nothing enforces prefix uniqueness, so the loader
**allocates** the prefix (`<parent>.<as>`) and records it in `meta`.

### 12.3 `include:` vs `load:` vs `source:` — one resolver, different isolation

All three route through `uri_resolver` (§13) but differ in **isolation**, not in fetch:

| | routes through §13 | fetches | isolation |
|---|---|---|---|
| `include:` (§3.7) | no — an in-doc `units:` template | nothing external | **shares** the enclosing chroot; in-document template |
| `load:` (sub-UI) | **yes** | file/http/state fragment | **own** `ui.docs.<doc>.includes.<as>` chroot + `ev.*` + PushID |
| `load:` (sub-scene) | **yes** | a `.ari` scene fragment | **own** `<prefix>.*` `SceneGraph` subtree |
| node `source:` (§9.4) | **yes** | file/http/state/stream payload | **none** — the payload is *data* decoded into the owning node; no handlers |

`include` is a **template** (no fetch, shared scope); `load` is a **module mount** (fetch + isolation);
`source` is a **data reference** (fetch, no isolation — it yields a geometry/volume/image/value into an
existing node). `{stream:}` (§9.4) stays a special case but registers through the **same** handler seam.

### 12.4 Recursion / cycle guard

`load:` carries a **max mount depth** and a **visited-set cycle guard keyed on the fully-resolved URI**
(`file://…` canonicalized to an absolute path, `state://a?value` on its resolved node path, `https://…`
on the normalized URL) — `a → b → a` hard-errors with the mount chain. Keying on the *resolved* URI
(not the literal string) catches a `state:` indirection that loops back to a `file:` already on the
stack. Args are substituted before parse, so a fragment is `requires:`-preflighted (§7.6) **in its own
mount chroot env** — a fragment needing an intrinsic this build lacks fails at load, naming the mount.

### 12.5 Hot-reload

`reload: on_change` watches the source and, on change, does a **scoped unload + reload of that one
mount** (§11.4 teardown restricted to `includes.<as>`: kill the mount's handlers → unwatch →
`state-expire includes.<as>.*` → re-resolve the URI → re-mount); the rest of the doc is untouched. The
watch is scheme-appropriate — `file://` mtime/inotify, `state://` a `state-watch` on the target node
(`valueChanged`/`dataChanged`/`childChanged`), `https://` an ETag or `poll:<sec>`.

### 12.6 Message-channel scoping — ✅ LANDED (PRs #463–#465 + runtime policy)

Message channels (`msg-send`/`msg-recv`/`msg-pending` on the app-wide scheduler, §4.7) are **chrooted
per document, exactly like state** — closing an isolation gap where they were previously global (two
documents on one app collided on a channel name, contradicting §4.7's per-document-isolation intent).
The resolution mirrors `resolve_bind`, entirely at the `msg-*` intrinsic boundary (the
`async_scheduler` keying is untouched — it is still an opaque-string map):

- **Private-by-prefix (default):** a bare channel resolves to `<doc-prefix>.channels.<name>`, so a
  document cannot name another's channel — isolation is the inability to spell the key, as with state.
- **`#`-runtime channels** (the framework's own `…#tick`/`#key`/`#pointer` residents) and an **empty
  chroot** resolve verbatim — the backward-compatible identity path (every pre-existing `msg-*` caller
  and the input/tick residents keep working unchanged).
- **`/`-app-root-global escape:** a leading `/` resolves to the app root, but only for a channel the
  document **declared `global: true`** (default-deny — a chrooted sub-document cannot blanket-escape;
  the enclosing scope states which globals are reachable).
- **Cross-scope sharing via the §12 link mechanism:** a mount's `channels:` grant lowers into the
  same transparent-link **hole** as `link:` (planted by `wire_holes` under the reserved `channels.`
  subtree); `resolve_channel` follows the link's `linkTarget()` — a channel key is a *redirect string*,
  not a state value, so the target node need not exist — so a granted child and the parent agree on
  one key. No parallel registry, no scheduler change.

**Authoring surface (`.ari`):** a top-level `channels:` block declares a document's own channels
(`- name`, or `{channel, shared, global}`); a mount `channels:` block grants a parent channel into a
child (`local: parent`, or `{to:, mode: ro|rw}`). Strictness lives in a document-level **`lint:`**
block (a broader lint/correctness effort): `lint: { channels: strict|warn|off, quiet: bool }`, default
**strict** once a `channels:` block is present (a document with no `channels:` block is never
channel-linted, so existing docs are unaffected).

**Enforcement — two layers, both driven by `lint.channels`:**
1. **Load-time lint (fail-fast, static):** the loader parses each program lane (`init`/`on_tick`/
   `on_key`/`on_pointer` + every widget `on:`) and walks the AST for the string-literal channel of a
   `(msg-* "literal")`; an undeclared reference is a hard load error (strict), a warning (warn), or
   skipped (off). Covers the common static case.
2. **Runtime policy (backstop, dynamic):** the Runtime installs a `channel_policy` (declared set +
   globals + strict/quiet) on every action/resident `intrinsics_context`; in strict mode a `msg-*` on
   an undeclared channel is refused (throw, caught **fail-safe** — the pump marks the action killed and
   warns once, never crashing `drain()`). Catches dynamic `(msg-recv (expr))` names the static lint
   can't see. `#`-runtime channels and grant-linked channels are always exempt.

The host wires it after load: `Runtime::set_channel_policy(declared, global, strict, quiet)` fed from
`LoadResult.channels`/`lint` (the generic `.ari` runner does this when a document declares `channels:`).

---

## 13. Resource loading — URIs, schemes, and the handler registry

> **Status — the resolver core is LANDED** (`inc/cvc/ariadne/uri.h` + `src/cvc/ariadne/uri.cpp`):
> `parse_uri` (`scheme://path?query`; a bare/relative path = `file`), a scheme→handler registry
> (`register_uri_handler`/`has_uri_handler`), and `resolve(uri, base) → {content, canonical,
> error}`. The `file` scheme is built in and **app-free** (so the pure-libcvc loader resolves it),
> and `import:` (§12) routes through it today. `state://`/`http(s)://` are registered handlers
> (they need an app / HTTP client the loader lacks); an unknown scheme is a clean error. Still to
> come: the state & http(s) handlers (§13.6's built-in HTTP client), content-addressed caching +
> prefetch (§13.5), and wiring node `source:` (§9.4) through the same resolver.

One resolver backs every external reference: `load:`/`include:` fragments **and** node `source:` data.
Today these are three unrelated filename-only paths (`load()` is SWIG `%extend`s on volume/geometry/image
calling `read(filename)`; there is **no** URI/scheme layer in `state_exec`). §13 specifies the one layer
they share.

**Hard constraints (verified in-tree):** every reader is **filename-only** (`read_geometry(path)`,
`readVolumeFile(app&, vol, path)` — note the required `app&`, `image::load(path)`); **no temp-file helper
exists** under `inc/cvc`; and a `cvc::state` node has **three channels** — `value()` (string; the only one
`json()`/`save()` persist), `data()` (a `boost::any`, in-memory only), and the child subtree — with link
nodes for live indirection. *(v0.10 adds a built-in C++ HTTP client, §13.6 — the earlier "no C++ HTTP
client" constraint is lifted.)*

### 13.1 URI grammar and schemes

```
<scheme>://<path>[?<query>]
bare/relative/path.ari      # no scheme → file:, resolved against the enclosing fragment's mount_base
```

| Scheme | Resolves to | Backed by |
|---|---|---|
| `file://` (+ bare/relative) | a filesystem path | in-process, always available |
| `state://<node.path>[?value\|?data\|?children][&snapshot]` | a node's value / typed `data()` / child subtree | in-process |
| `http(s)://` | fetched bytes (or a cached temp path) | **built-in C++ handler** (`cvc::net` over libcurl+OpenSSL; emscripten `fetch` under wasm) — §13.6; a Python handler may override |
| *custom* (`pkg://`, `s3://`, `mem://`, …) | whatever the handler returns | registered by C++ or pycvc (§14) |

### 13.2 The scheme-handler registry (modeled on `image_file_io`)

A URI is claimed by scheme/pattern — registration-order priority + a `can_open` predicate, like
`image_file_io::can_read`, **not** the extension-keyed `geometry_file_io` map. A handler returns a
`resource` = one of `{bytes}`, `{local_path}` (a real file a reader can open), or `{value}` (a string or
a `value_t` tree), plus a `media_hint`.

```cpp
namespace cvc::gl::ariadne {   // Ariadne lives inside cvcGL; resolve_context bridges to cvc::state_exec
  struct resource { enum class kind { bytes, local_path, value } k; /* bytes | path | value_t */ std::string media_hint; };
  struct resolve_context { cvc::app* app; cvc::state* root; std::string mount_base; int depth;
                           const std::set<std::string>* in_flight; };   // built from the intrinsics_context
  struct uri_resolver {
    static void register_handler(uri_handler::ptr);                     // append; first can_open wins
    static void register_scheme(std::string scheme, std::function<resource(std::string_view, const resolve_context&)>);
    static resource resolve(std::string_view uri, const resolve_context&);
    static void register_default_handlers(cvc::app&);                   // lazy, app-driven — dodges static-init deadlocks (cf. io_handlers.h)
  };
}
```

`resolve_context` is populated from the `intrinsics_context` the evaluator already carries (`root`,
`uid`, `root_path`, …) — no new plumbing — and `mount_base` threads the enclosing fragment's URI so a
relative `source:`/`load:` inside it joins RFC-3986-style (`pkg://austin/scene.ari` + `blocks.off` →
`pkg://austin/blocks.off`).

### 13.3 `state://` — a node's value, data, or subtree

```
state://scene.ui.panel             # ?value (default): node.value() — a string
state://scene.ui.panel?value       #   inline YAML/DSL text  OR  another URI to re-dispatch (indirection)
state://scene.geom.mesh?data       # node.data() — a boost::any; decode by type via state_codec_registry
state://scene.tf.ramp?children     # the child subtree read back as a value_t tree (decode_value)
```

- **`?value`** — the durable, human-editable channel: **inline** (parse the string as a fragment) or
  **indirection** (the string is itself a URI → re-dispatch; this is how `load:` unifies with every scheme).
- **`?data`** — a serialized geometry/volume/image on `node.data()`, decoded via `state_codec_registry`
  keyed on `type_name` (`cvc.geometry.v1`, `cvc.volume.v1`, …); large/remote blobs arrive
  content-addressed (`state_blob_store`) and hydrate lazily (`state_data_hydrator`).
- **`?children`** — a UI/TF fragment authored *as state* (node-by-node editable) rather than opaque text.

**Live vs snapshot** — the key knob. A `state://` reference is **live** by default: if the target is a
link node (`state::linkTo`, transparent) the resolver `resolveLink()`s and the consumer re-reads on
`valueChanged`/`dataChanged` — it *tracks* the object. `&snapshot` instead `decode_value`/codec-decodes
once and drops the reference (frozen, for reproducibility). **A `source:` at a node is the right choice
over `file://` precisely when the data changes at runtime** — the per-pid badge node (§7.8.6a) and the
streamed source are exactly this.

> **Status — `state://…?value` is LANDED** (`cvc::ariadne`, `uri_state.{h,cpp}`; opt-in via
> `register_state_uri_handler(cvc::state& root)` before `load_*`). It resolves to the addressed
> node's **value channel** — `resolvedValue()`, so a transparent link is followed to its target's
> value, with the documented fallback to the node's own value on a broken/cyclic chain — **not**
> the child subtree. This is exactly the load-time `import:`/`include:` path: a units/window
> library authored as a node's value string is imported through the one resolver. `?data`
> (codec-decoded `boost::any`) and `?children` (the subtree as a `value_t` tree) are the **live
> `source:` channels** and are deliberately rejected by this load-time handler with a clear error
> (a host registers a richer handler for them). The **`&snapshot`** knob and node-`source:`
> wiring remain future work; the handler holds `root` by pointer, so a host `unregister`s the
> `state` scheme before the root is destroyed.

### 13.4 How each consumer uses one `resolve()`

- **`include:`/`load:`** — expect text (`value` string or `bytes` as UTF-8) → parse as a fragment.
- **node `source:`** — `local_path` → hand to the existing reader (`read_geometry`/`readVolumeFile(cx.app,…)`/
  `read_image`; `image_file_io` magic-sniff means an extensionless URI still resolves by content); `bytes`
  → **temp-file bridge** (write → read → delete; needs the missing temp helper — the zero-reader-change
  path); `value` holding a `data_object` that is an already-decoded `cvc::geometry`/`image` → bind directly,
  **no reader**. So `source: file://…` and `source: state://…?data` are interchangeable at the node — the
  node declares `kind`, the resolver yields path/bytes/object, dispatch is by kind.

### 13.5 Caching and honest caveats

`state://` results are **never cached** (live by construction); `file://` may cache the path but honors
mtime for the dev loop; `http(s)` handlers own their cache (content-addressed temp files). Provide
`invalidate(uri)`/`clear_cache()`.

- **`state://…?data` does not survive persistence or a process hop by itself** — `boost::any` is in-memory
  only; a persisted/streamed UI referencing `?data` **must** have a registered codec for its `type_name`,
  or fall back to `?value`/`?children` (which persist). The resolver surfaces *"no codec for `<type>`"*,
  never a silent empty `any`.
- **The temp-file bridge is a real dependency** — `kind::bytes` → reader is dead until a temp helper is
  added; until then only handlers that name a real cache path (`kind::local_path`) feed the readers.
- **`http(s)://` is built-in (v0.10, §13.6)** — a native `cvc::net` handler is registered by default, so
  web loading works with **zero Python**; a Python handler can *override* it per-scheme (§13.7).

### 13.6 The native HTTP client — `cvc::net` over libcurl (v0.10)

**Reverses the v0.8 "host-supplied only" posture.** libcvc now ships a C++ `http(s)://` handler, so web
loading works out of the box; Python is an override, not a requirement.

**Chosen: direct libcurl** (curl 8.13.0 + openssl 3.4.1, already in cvcpkg) wrapped in a thin `cvc::net`
RAII facade (`HttpClient`/`HttpRequest`/`HttpResponse`) — **not cpr, not a new recipe.** The stack is
packaged and portability-proven: curl built lean/autotools (HTTP/HTTPS only, `--with-openssl`, exports
`CURL::libcurl`, OpenBSD/NetBSD SONAME+RPATH already solved), OpenSSL 3 (Apache-2.0), and a `ca-bundle`
(Mozilla roots) for hermetic cert verification via `CURLOPT_CAINFO`. cpr is only ergonomic sugar over the
same stack (zero new capability, a recipe to maintain, coarser callbacks than raw `multi` which the §9.9
texture/stream callbacks want) — kept as a documented fallback. cpp-httplib/Beast/POCO each bring their
own socket layer (no wasm) and weaker coverage.

**License fit (libcvc LGPL 2.1):** the `curl` license is MIT/X11-style and OpenSSL 3 is Apache-2.0 — both
LGPL-clean; static **or** dynamic link is fine, notices aside. Do **not** add a second TLS stack (wolfSSL
defaults GPL-2.0 — a trap; GnuTLS is redundant); standardize on OpenSSL 3. *(Separately: the in-tree
`ffmpeg` is GPL-2.0 — see the §9.9.12 boundary.)*

**One handler API, two backends, one TLS story:**

| Target | Backend | TLS / certs |
|---|---|---|
| linux (glibc 2.35/2.39), macOS, Windows/MSVC, FreeBSD, OpenBSD, NetBSD | **libcurl easy+multi** | bundled OpenSSL + `ca-bundle` via `CURLOPT_CAINFO` (hermetic — not SecureTransport/Schannel) |
| **wasm** | **`emscripten_fetch`** (async, CORS-bound) | the browser's TLS |
| **Haiku** | libcurl (packaging gap) | OpenSSL + ca-bundle |

Two packaging gaps to close: **wasm** — curl has no wasm recipe and browser sockets don't exist, so select
`emscripten_fetch` at compile time behind the same `cvc::net::HttpHandler` interface (do **not** try to
build libcurl for wasm); **Haiku** — add `haiku` matrix entries to both the curl and openssl recipes
(upstream builds fine — packaging work aligned with the Haiku self-host effort).

> **LANDED (PR1 of the §13.9 cache work) — the `cvc::net` facade + both backends.**
> `inc/cvc/net/http_client.h` defines the synchronous `cvc::net::{HttpRequest, HttpResponse,
> HttpClient}` with a single blocking `send()`; two configure-time backends implement it — **libcurl**
> (`src/cvc/net/http_client_curl.cpp`, `CVC_NET_HAVE_CURL`) and **Emscripten fetch**
> (`http_client_fetch.cpp`, `CVC_NET_HAVE_FETCH`) — plus a `NullHttpClient` when neither is compiled.
> `cvc::net::send()` dispatches to the process-global client; `set_http_client()` injects a fake for
> tests/hosts; `have_http_backend()` reports the compiled capability. Ariadne's `http(s)://` handler
> (`ariadne/uri_http.cpp`) is now a thin adapter over `send()` — the redirect-safety, byte-cap, and
> Content-Type-default policy live in the adapter, identical on both backends — so the same handler
> works native and in the browser.
>
> **Relationship to §13.8:** `send()` is the synchronous slice — it *is* `fetch_sync`, legal because
> the resolver runs off the draw walk (every `resolve()` caller is synchronous). The async
> `fetch(req)→handle` + libcurl-`multi` I/O-thread model stays future work. The wasm backend's blocking
> `send()` issues an async `emscripten_fetch` and yields via `emscripten_sleep(0)` under the demos'
> existing `-sASYNCIFY` (plus a new `-sFETCH=1` link flag on the wasm executables), so it needs no
> pthreads/COOP-COEP; a non-Asyncify wasm exe would instead run `send()` off the main thread on
> `-pthread`. The facade drops libcurl's `FAILONERROR` and captures response **status + headers**
> (the ETag/Last-Modified/Cache-Control validators the §13.9 cache reads), leaving ">= 400 is an
> error" to each caller — so a cache can act on a `304`.

### 13.7 Registration — C++ default, Python override

`register_default_handlers(app)` installs the native handler for `http`/`https` by default. Because §13.2
registration is **append, first `can_open` wins** with registration-order priority, a later pycvc handler
**overrides** it (`ex.register_uri_handler("https", my_handler)`) — replacing it wholesale (auth/caching/
mocking) or wrap-and-delegating to `cvc::net` for the fetch. The C++ default is never removed from the
build, so unregistering restores it. **The DSL is usable with zero Python** (native + wasm demos, embedded
hosts).

### 13.8 Sync vs async + thread

**A fetch is not on the draw walk.** The handler contract is **async by default**: `fetch(req)` returns a
pending handle; the transfer runs **off the resolver thread**; on completion the `resource` is posted back
onto the resolver's `processEvents()` queue so the binding updates on the resolver thread (no scene state
touched from the I/O thread). Native: one dedicated libcurl `multi` I/O thread services all transfers
(`curl_multi_poll`) and pushes completions back; a `fetch_sync()` exists but is legal **only off the
render/resolver thread**. wasm: `emscripten_fetch` is async-only (no sync on the main thread), so
`fetch_sync()` is unavailable there — the async path is identical across backends. Returns
`resource{kind::bytes|local_path}` to slot into §13.4's dispatch-by-kind.

> **LANDED (first slice) — the async `(http-get-async)` state_exec intrinsic.**
> `ariadne/net_intrinsics.cpp` + `register_net_intrinsics(cvc::app&)` (inc/cvc/ariadne/net_intrinsics.h)
> bind a program-lane verb `(http-get-async URL [HEADERS])` that runs the blocking `cvc::net::send`
> on `app.computePool()` (OFF the scheduler thread) and posts the response to a UNIQUE `#`-suffixed
> reply channel it RETURNS; a program awaits with the existing `(msg-recv <chan>)`, resuming with a
> dict `{ ok status body(bytes) url headers(list) error }`. This is the nav_compute pattern
> (host-intrinsic → `compute_async` → `exec_scheduler().post_message` → parked `msg-recv` woken by
> `drain_ingress`, the delivered value threaded into the enclosing expression). (Since threaded
> Stage 1b the post goes to the scheduler the program parks on, `ictx.host->parking_scheduler()`,
> which is an isolated document's own group, not `exec_scheduler()`; and nav_compute's verb is an
> async function on `*ictx.host`: STATE_EXEC_DEVELOPER_GUIDE.md, "Posting to the caller's group".)
> The verb ALWAYS posts
> a dict (an error dict on failure) so a parked recv never hangs; the body is `bytes` (the §13.9
> precursor bridge). Registered host-level (needs `cvc::net` + the app), not a core builtin. Tests in
> `ariadne_runtime_test` (AriadneNetIntrinsics: full-dict await, error-path resume, and a
> BlockingHttpClient proof that the scheduler is not blocked while the fetch is in flight), offline via
> the PR1 `set_http_client` fake.
>
> **LANDED (async/await core) — transparent `(http-get url)` + proper `await`, ZERO evaluator edits.**
> The suspend/resume-with-value mechanism already existed (`msg-recv` proves it), so the linchpin was
> *factoring* it, not extending the evaluator: `park_on_channel(sched, proc, pid, ch)`
> (`intrinsics.{h,cpp}`) is the one audited "suspend the running process, return a nil placeholder,
> resume with the delivered value in the enclosing expression" primitive `msg-recv`, `await`, and
> `http-get` all share (a host verb self-parks by reaching the scheduler through its captured `&app` —
> `current_pid()`/`receive_message()` — no `intrinsics_context` needed). A top-level-call guard rejects
> a park with no enclosing frame (else a done-and-waiting zombie). `(await x)` is now value-carrying:
> a **future handle** (a tagged dict `{"__future__": chan}`, no new `value_t` alternative) parks and
> resumes with the resolved value; a settled value keeps its one-frame yield. `(http-get-async)` now
> returns a future (so `(await (http-get-async url))` works), and `msg-recv` accepts a future *or* a
> channel string (so the two-step `(msg-recv (http-get-async url))` still works verbatim).
> **`(http-get url)`** is the transparent one-shot: it self-parks and yields the dict straight into the
> enclosing expression — `(get-attr (http-get url) "status")`, no `msg-recv`. Tests: AriadneNetIntrinsics
> gains the transparent-verb + await-future cases; the msg-recv/await refactor is regression-clean
> across the state_exec suites.
>
> **LANDED (generic async resolver) — `(fetch uri)` / `(fetch-async uri)`.** `net_intrinsics.cpp`
> registers a scheme-agnostic async resolver: it runs the synchronous `resolve()` on the compute pool
> (OFF the scheduler thread) and, like `http-get`, either self-parks (`fetch`) or returns a future
> (`fetch-async`), resuming with `{ ok body(bytes) url error }`. So an ari PROGRAM can async-load ANY
> registered scheme — `file`/`state`/`cvc`/`http` — via one primitive: `(get-attr (fetch uri) "body")`.
> It reuses the PR-A launch+park machinery and needs no HTTP backend (only `http-get*` do), so it works
> even in a curl-less build. Tests: AriadneNetIntrinsics fetch-transparent + fetch-async-future over a
> canned custom scheme, offline. **The other ari-generated URI requests stay synchronous by design:**
> `import:`/`load:`/`include:` resolve at LOAD time, off the draw walk (roadmap §13.8 — sync is legal
> there), and scene `source:{uri:}` is a one-shot at scene-setup (not per-frame). So nothing
> ari-generated blocks the render thread today; a DSL program that wants async loading uses `(fetch)`.
> **NOT YET:** chunked/streaming bodies; the dedicated libcurl-`multi` I/O thread (today each in-flight
> fetch blocks one compute-pool worker); an async scene `source:{uri:}` realize (so a large remote
> asset doesn't block scene setup — a follow-up). NATIVE only until the wasm worker/`-sASYNCIFY` fetch
> path is confirmed.
>
> **LANDED (render-pass park safety).** Two layers keep a render-pass program that awaits/parks from
> breaking the render thread. (1) The reactive READ lane (visible_when/computed) is structurally
> park-proof: it evaluates on a private idle scheduler that is never pumped and its allowlist excludes
> `await`/`msg-recv`/`http-get`/`fetch`, so a park verb in a predicate is DENIED (unbound → fail-safe
> hidden, render returns) — asserted by a unit test over both `msg-recv` and `await`. (2) Residents +
> actions run in `drain()`, off the draw walk, bounded by the pump's per-drain cap, so a per-node DSL
> loop degrades but never hangs; and a **per-STEP wall-clock cap** (`process.max_step_time`, wired for
> residents in `ensure_resident` at 50 ms — the same `eval_deadline_guard` an action's `max_time`
> arms, but fresh each step so it never kills a long-lived resident) is the backstop against an
> in-STEP loop (a runaway native builtin) that the pump can't interrupt: it is aborted + the process
> killed. A latent double-count of a parking step's slice into `accumulated_time` (the accrual re-added
> a slice a parking intrinsic already booked) is fixed alongside. **NOT killing a *persistently
> spinning* resident** (vs the pump bounding it each drain) is deferred: the naive per-activation
> budget that would do so false-kills a legitimate input-event burst (buffered events drain sharing one
> budget) and misses a `sleep(0)`/self-wake spin (resets every wake) — distinguishing a genuine
> external wait from a self-spin needs more than a wake-count, so it is left as future work.

> **LANDED (general method verb, options-dict shape) — `(http-request METHOD URL [OPTS])` /
> `(http-request-async …)`, plus `(url-encode s)`/`(url-decode s)`.**
> `net_intrinsics.cpp` generalizes the launcher into `launch_http(app, root, HttpRequest)` (mint reply
> channel → `compute_async` blocking `send` → post the marshalled dict) and adds two verbs on top —
> `http-request` self-parks (transparent), `http-request-async` returns a future — resuming with the SAME
> `{ ok status body(bytes) url headers error }` dict as `http-get`. `METHOD` is any verb
> (`GET`/`PUT`/`POST`/`PATCH`/`DELETE`/…). **`OPTS` is an options dict** (`apply_http_options`) with
> optional keys: `query` (dict → percent-encoded query string appended to the URL), `headers` (dict
> `{Name value}` → `"Name: value"` lines, or a list of verbatim lines for a repeated header), `body`
> (string OR `bytes` → raw body, byte-exact), `form` (dict → `application/x-www-form-urlencoded` body +
> a defaulted `Content-Type` unless the caller set one). `body`+`form` together is an error; unknown keys
> are ignored (forward-compat: `json`/`timeout`/… later). So the encoding the caller used to hand-format
> is under the hood — **an authenticated form POST is**
> `(http-request "POST" url (dict "headers" (dict "Authorization" (str-concat "Bearer " tok)) "form" (dict "grip" 1 "risk" 2)))`
> and a GET with query is `(http-get url (dict "query" (dict "q" "hello world")))`. `http-get` is GET
> sugar over the same launcher; both take the same `OPTS`. `url-encode`/`url-decode` are core
> `state_exec` builtins (RFC 3986; space→`%20`, decode also maps `+`→space) shared with the query/form
> builder so they agree byte for byte.
>
> **Cross-backend parity (adversarial review, 6 findings — all native-vs-wasm divergence — fixed).** The
> facade dispatcher `cvc::net::send()` now NORMALIZES every request so curl and fetch see one canonical
> form: empty method → GET; a GET/HEAD body is dropped (XHR drops it, curl mis-sends it); an out-of-token
> or >31-char verb (the fetch `requestMethod` buffer is 32 bytes) is rejected before dispatch. The curl
> backend sets `CURLOPT_NOBODY` for HEAD (previously `CUSTOMREQUEST="HEAD"` without NOBODY hung ~30s until
> timeout — the one HIGH), and neutralizes curl's implicit `Content-Type`/`Expect: 100-continue` on a body
> so neither backend adds a header the other omits. The fetch backend documents the one gap it cannot
> close: emscripten exposes no redirect control, so `follow_redirects`/`max_redirects` are unenforced on
> wasm (curl honors both). Tests: NetNormalize + NetCurlBackend.HeadRequestReturnsPromptly (a real
> localhost HEAD returns in <3s — would hang without NOBODY); AriadneNetIntrinsics form-POST-with-bearer,
> query-encoded-into-URL, raw-body-no-default-content-type, async-PUT-with-bytes-body; BuiltinsTest url
> encode/decode (reserved/space, malformed-escape-literal, all-byte round trip).

### 13.9 A cvc::app-wide HTTP(s) cache in the state tree (TTL + conditional GET) — *planned*

Repeated `import:`/`load:`/`source:` of the same `http(s)://` URL must not re-fetch every time. The
`http` handler (§13.6) gains an **app-wide cache that lives in the state tree** and revalidates with
HTTP-correct conditional GETs, so a warm entry costs one cheap `304` (or nothing, while fresh)
instead of a full transfer.

- **Where it lives.** Under the app root, `sys.net.http_cache.<key>` where `<key>` is a stable hash
  of the normalized request URL (later extended by the response's `Vary` headers). Keyed on
  `cvc::state::instance(app)`, so the cache is **per-app and app-wide** — every resolver, widget
  `source:`, and DSL fetch in that app shares it — and it rides the existing state machinery
  (observers, replication, expiry). Because it is *state*, a federated/clustered deployment can even
  share cached bodies across nodes via state replication (large bodies via the blob store below).
- **Entry shape.** The node's **value channel** holds the lightweight metadata (ETag,
  `Last-Modified`, `Content-Type`, `fetched_at`, `freshness_ttl`, the effective URL) — all strings, so
  it `json()`/replicates cheaply; the **`data()` channel holds the body bytes** as a blob (kept off
  the value channel, which is for replication-light text).
- **Freshness vs revalidation.** On a fetch: a **fresh** entry (`now < fetched_at + freshness_ttl`)
  returns its body with no network at all. A **stale** entry triggers a **conditional GET**
  (`If-None-Match: <etag>`, `If-Modified-Since: <last-modified>`): a `304 Not Modified` bumps
  `fetched_at` (and any new `max-age`) and returns the cached body; a `200` replaces body +
  validators + TTL. `freshness_ttl` comes from `Cache-Control: max-age` / `Expires`, else a
  configurable default; `no-store` bypasses the cache and `no-cache` forces revalidation every time.
- **Eviction = the state tree's TTL expiry.** Freshness (soft, → revalidate) is distinct from
  **retention** (hard, → evict). The entry node's `expireAt` is set to `fetched_at + retention_ttl`
  (retention ≥ freshness); `sweepExpired()` drops it and frees the blob. So the cache reuses the
  **existing state-expiry functionality** for eviction, and the handler checks the stored
  `freshness_ttl` timestamp for revalidation — two timers, one on the node, one in the metadata.
- **Single-flight.** N concurrent requests for the same URL coalesce to one transfer via a pending
  marker on the entry (aligns with §13.8's async model) — the rest await the one completion.
- **The app seam.** The resolver is app-free (§13.2), so the *cached* handler needs the app for its
  state tree — a `register_cached_http_uri_handler(app)` variant that captures the app and wires the
  cache subtree, exactly as `state://` needs a state root. The uncached §13.6 handler stays for
  app-free use.
- **Blobs — a state `data()` requirement.** The body is an arbitrary-sized blob on `data()`, so
  `cvc::state::data()` must robustly carry **arbitrary blobs of arbitrary size (memory permitting)**.
  Offloading a large/idle body to disk or a remote store is deferred, but the natural home is the
  federated/clustered **`state_blob_store` + `state_data_hydrator`** (content-addressed, hydrate on
  demand) the distributed state system already sketches — the cache is a first, local consumer of
  that path.

> **LANDED (PR2 of the §13.9 work) — the state-tree cache.** `ariadne/uri_http_cache.cpp` +
> `register_cached_http_uri_handler(cvc::app&)` (inc/cvc/ariadne/uri_http_cache.h). Entries at
> `sys.net.http_cache.entries.<key>` (`key = cvc::sha256_hex(normalized-URL)`): body on the entry
> node's `data()` (raw `std::string` → shows as `bytes` in state_exec, serves via `state://…?data`),
> metadata (status/etag/last_modified/content_type/effective_url/fetched_at/freshness_ttl) as child
> value nodes. Freshness (Cache-Control `max-age`, anchored at `now - Age`; else `0`-with-validator
> heuristic; `no-cache`→revalidate; `no-store`→bypass) serves with no network; a stale/miss does a
> conditional GET (`If-None-Match`/`If-Modified-Since`) — 304 refreshes + serves cached, 200 replaces.
> Retention rides node `expireAt` (>= freshness) + `sweepExpired()` on access; a successful store
> invalidates. Concurrency: one process-wide `cache_mutex` serializes all `entries`-subtree work
> (sweep+read+write+invalidate) — held only briefly, released across the network send — because
> `findDescendant`/`operator()` hand back a bare pointer a concurrent `sweepExpired()` can free;
> single-flight coalesces concurrent same-URL fetches. A credentialed request (provider headers or
> URL userinfo) BYPASSES the cache (no cross-principal reuse in a process-global cache). Reviewed
> adversarially (15 findings fixed). Tests: `uri_http_cache_test` (12, offline via the PR1
> `set_http_client` fake). **Deferred to PR3:** the `sys.net.http_cache.policy.*` knobs + a
> max-entries/max-bytes **LRU budget** (today bounded only by per-entry 64 MiB + retention, so a flood
> of distinct fresh URLs grows unbounded), full `Vary`/`private`, `Expires`-based freshness, and
> richer URL normalization (percent-encoding, query-key order). **The transport stays synchronous
> (§13.8's `fetch_sync`); an async/awaitable `(http-get)` intrinsic — chunked, off-thread on the
> compute/I/O pool, parking the state_exec process via the `compute_async → post_message → msg-recv`
> path and returning `bytes` — is a natural later PR the cache rides unchanged.**

### 13.10 The WRITE side — a `store`/PUT capability + URI-aware `state::save`/`restore`

> **Status — core LANDED** (`cvc::ariadne`): `store(uri, content, base)` +
> `register_uri_store_handler`/`unregister_uri_store_handler`/`has_uri_store_handler` in
> `uri.{h,cpp}`, a scheme registry parallel to the read side (a scheme may register a reader, a
> writer, or both), with a try/catch barrier and empty-canonical→raw-uri fallback. The built-in
> **`file` writer is atomic** — a fresh exclusive temp (shared `write_new_file`: `mkstemps`
> `O_CREAT|O_EXCL`, EINTR-safe) in the target's directory, then `rename()` over it. **`state://`**
> registers a writer too (`register_state_uri_handler` now wires read + write;
> `unregister_state_uri_handler` tears down both). URI-aware **`save_state(state&, uri)` /
> `restore_state(state&, uri)`** land in `state_io.{h,cpp}` at the resolver layer — option **(b)**,
> so `cvc::state` stays dependency-free; they mirror `cvc::state::save`/`restore` semantics
> (absolute-path keys, restore at the same/root position), just re-routed through any scheme.
> `state://` serves **both `?value` and `?data`** (a raw string/byte blob on `data()` — the channel
> the §13.9 HTTP cache parks a body on) for read and write, following a transparent link to its
> target on BOTH paths (so a store is never shadowed on a non-writable link). The **file read and
> store byte caps are configurable** — `resolve_file_byte_cap`/`store_file_byte_cap` +
> `set_*` (process-global, default 16 MiB, 0 = unlimited), driven from the state tree by
> `sync_resolver_caps_from_state(root)` reading `sys.ariadne.resolver.read_cap_bytes` /
> `store_cap_bytes` (the resolver stays app-free; the host syncs + can state-watch). Tests:
> `AriadneUri.Store*` / `Configurable{Store,Resolve}Cap`, `AriadneStateUri.Store*` /
> `StoreAndResolveDataChannel` / `StoreThroughNonWritableTransparentLinkRoundTrips` /
> `SyncResolverCapsFromState` / `UnregisterRemovesBothReadAndWrite`,
> `AriadneStateIo.SaveRestoreRoundTripsVia{File,StateScheme}`.
>
> **`http(s)` write + auth headers LANDED** (`uri_http.{h,cpp}`, `CVC_ARIADNE_HAVE_HTTP`):
> `register_http_uri_handler()` now registers BOTH the GET reader and a **PUT/POST writer** (via
> `register_uri_store_handler` for `http`/`https`), sharing one easy-handle setup (bounded timeouts,
> http/https-only for the request AND redirects — the SSRF guard covers the write path too). A store
> defaults to **PUT**, `CURLOPT_COPYPOSTFIELDS` after `POSTFIELDSIZE_LARGE` so the exact bytes
> (embedded NUL included) go with the chosen verb; the response body is bounded and discarded.
> **Auth headers** come from a host-registered **`HttpOptionsProvider`** —
> `set_http_options_provider([](const std::string& url, bool for_write){ return HttpRequestOptions{headers, method}; })`
> — consulted on EVERY resolve (`for_write=false`, default GET) and store (`for_write=true`, default
> PUT, override to POST/PATCH/…). Deliberately **out-of-band, keyed on URL**: a bearer token is never
> sourced from the `.ari` document (on-disk/shared/sandboxed) and a token for host A is never sent to
> host B. The provider is copied under a mutex before each call (set/clear never races a transfer).
> Tests: `AriadneUri.Http{ResolveSendsProviderAuthHeader,StorePutsBodyWithAuthHeader,StoreHonorsPostMethodOverride}`
> over a capturing localhost server (asserts method, header, and full body on the wire).
>
> **Planned next:**
> - **Deprecate `cvc::state::save`/`restore`** in favour of `cvc::ariadne::save_state`/`restore_state`
>   — one persistence path (any scheme, atomic file writes) instead of two, and it keeps `cvc::state`
>   free of even the local-file I/O. Needs a usage audit + migration across the tree first (grl-snam,
>   pycvc, volrover3, …), then a `[[deprecated]]` pass, so it is staged rather than flipped now.
> - **Fold request method + headers into the §13.9 cache key** (when that cache lands): a GET with a
>   validator/auth and a PUT to the same URL must not collide, and a successful `store` must
>   invalidate the cached entry for that URL.

The §13 resolver was **read-only**: `resolve(uri)` *fetches* bytes. So nothing that *writes*
goes through it — notably `cvc::state::save(filename)` / `restore(filename)`, which are plain Boost
`write_json` / `read_json` straight to a local path (verified: `state.cpp` includes no `uri.h`, calls
no `resolve()`). To let a document (or the state tree) round-trip over the *same* scheme set as
`import:`/`load:`/`source:` — `state://`, `http(s)://`, a custom `pkg://`/`s3://` — the resolver needs
a symmetric **write half**, and `save`/`restore` need to route through it.

- **A `store` capability on the handler registry.** Mirror the read side: alongside
  `resolve(uri) → resource`, add `store(uri, bytes, base) → store_result{ok, canonical, error}` and a
  `register_uri_store_handler(scheme, StoreFn)` (a scheme may register a reader, a writer, or both).
  The read/write pair per scheme:
  - **`file`** (built-in, app-free): write the bytes to the resolved path **atomically** — write to a
    sibling temp (the §13.4 `mkstemp` machinery) then `rename()` over the target, so a crash or a
    concurrent reader never sees a half-written file. This is what `state::save` *should* already do.
  - **`state://`** (opt-in, host-registered with the root): `store` writes into the addressed node —
    `?value` sets the value channel, `?data` the typed `data()` blob (the write analogue of §13.3's
    read). So `save("state://scene.snapshot")` parks a serialized subtree on a node, and `restore`
    reads it back — a pure in-tree round-trip, replication-friendly.
  - **`http(s)://`** (optional, **LANDED**): an HTTP `PUT` (default) / `POST` via the same libcurl
    handler, with auth headers from a host-registered `HttpOptionsProvider` (see the status block
    above). Idempotency and the §13.9 cache-invalidate-on-store are the remaining refinements. The
    seam is uniform, so `pkg://`/`s3://`/custom writers are pure registration.
- **URI-aware `state::save` / `restore`.** Add `save(uri)` / `restore(uri)` that serialize
  (`ptree()`/`json()`) then `store(uri, bytes)` / `resolve(uri) → bytes` then re-ingest — the existing
  `filename` overloads become the `file://` case. A bare/relative path stays a local file, exactly as
  now, so no caller breaks.
- **The layering decision (open).** `uri.{h,cpp}` (the *pure* resolver) has **no** `cvc::state`
  dependency — only the separate `uri_state.cpp` TU does — so a header cycle is not the blocker; the
  question is architectural: should low-level `cvc::state` depend up on the resolver, or should the
  resolver-aware save live *beside* the resolver? Two options: **(a)** `state::save(uri)` calls
  `cvc::ariadne::store()` directly (simplest surface, but a layering inversion — state is lower-level
  than the UI resolver); **(b, recommended)** a resolver-layer free function
  `cvc::ariadne::save_state(state&, uri)` / `restore_state(state&, uri)` that operates *on* a `state&`
  and keeps `cvc::state` dependency-free — or, equivalently, `cvc::state` exposes a tiny injected
  byte-sink/source hook the resolver layer registers into. Decide (b) unless a strong reason to invert.
- **Payoff / symmetry.** `store` completes the resolver into a genuine two-way I/O layer: read
  (`resolve`) + write (`store`) across one scheme registry, so `load:`/`source:` (in) and
  `save`/persist (out) are symmetric, a UI can snapshot itself to `state://`/`http(s)://`/custom
  uniformly, and `state::save` finally gains atomic file writes for free. It also gives §18's
  s-expr `.ari` and §19's `(load …)` a natural `(save "uri" …)` counterpart.

---

## 14. pycvc — registering Python intrinsics and Python URI handlers

Two capabilities, **one mechanism**, so a demo or custom UI extends the DSL/resolver in Python exactly as
C++ does. pycvc is **SWIG** (`%module(directors="1") pycvc`), which decides the mechanism: a **director**
fits only a C++→Python *virtual override* (used today for exactly one class, `state_observer`); a **Python
callable stored as a `std::function`** (`native_fn` / a URI handler) needs a **manual PyObject-holding
wrapper** — which the repo already ships and tests as `make_python_native_fn`. Both features reuse it; do
not add a director. (The one refactor: lift the wrapper out of its anonymous namespace so `register_fn`
and `register_uri_handler` share one body.)

### 14.1 Python callable as a state_exec intrinsic — ~90% already shipped

`pycvc.Exec(app).register_fn(name, callable)` already wraps the callable via `make_python_native_fn` and
installs it with `builtins::register_fn(env, name, fn)`, callable from DSL source `(name arg…)` like any
builtin (verified in `test_pycvc_exec.py`). Expose it to the UI DSL as **`register_intrinsic(name,
callable)`** (wrapper identical). Context (pid/scheduler/root) isn't in the `native_fn(span)` signature;
the tested idiom is a Python fn **closing over the `app`** and calling `pycvc.state_get/set/…` — keep that
the default, add a `register_ctx_fn` (prepends a lightweight context arg0) only if a concrete intrinsic
needs scheduler control.

```python
import pycvc, requests
ex = pycvc.Exec(app)
ex.register_intrinsic("kpi", lambda rows, f: sum(r[f] for r in rows))   # DSL: (kpi (state-children "m") "value")
ex.register_uri_handler("https", lambda url: requests.get(url, timeout=10).content)   # bytes → node source
```

### 14.2 Python URI-scheme handler — new surface, same wrapper

As of v0.10 libcvc fetches natively (§13.6), so `http(s)://` works with zero Python — a Python handler is
now an **optional override** (auth/caching/mocking policy) rather than the only path, and custom remote
schemes (`s3://`, `pkg://`, …) are still a natural fit for Python. `Exec.register_uri_handler(scheme,
callable)` (plus an **app-level** variant, since node sources resolve outside any Exec) INCREFs the
callable into a `shared_ptr<PyObject>`
with a GIL-safe DECREF deleter; the lambda does `PyGILState_Ensure` → build the URL `str` → `PyObject_CallObject`
→ convert the return (`str`→string payload, `bytes`→blob, `dict`/`list`→structured) → `Py_DECREF` →
`Release`; a null return is `PyErr_Fetch`'d and thrown → surfaces as a **load error**, not a crash.

> **Gap to fix before shipping binary handlers:** `py_to_value` has **no `bytes` branch** today — a
> Python `bytes` return falls through to `str(o)` (a `b'…'` repr), wrong for a handler returning binary. Add
> a `bytes` → `data_object`/blob branch.

### 14.3 The GIL / thread-affinity / lifetime contract (document on the API)

- **GIL:** every crossing into Python — the call, arg/return marshaling, and **every** refcount change
  including the final DECREF — holds the GIL via `PyGILState_Ensure`/`Release` (from-any-thread), never bare
  `Py_INCREF`/`DECREF`.
- **Thread affinity:** a handler/intrinsic may run on (1) the `Exec.run()` caller thread (the scheduler is
  **synchronous** and `pycvc.i` releases no GIL, so today a Python intrinsic runs **inline with the GIL
  already held** — `PyGILState_Ensure` is a safe recursive acquire, no marshaling needed); (2) a background
  worker if resolution moves off-thread (`async_scheduler`); (3) the **state-writer thread** when a node
  source refreshes under a `childChanged` watch (writer threads may hold no GIL — the `state_observer`
  director proves the pattern). `PyGILState_Ensure` is correct in all three; the callable must be
  thread-safe and must not assume the main interpreter thread.
- **Lifetime:** the `shared_ptr<PyObject>` is captured by the `std::function`, so the callable lives as long
  as the env/registry (Exec/doc/app) that holds it; the deleter re-acquires the GIL because teardown can come
  from a non-Python thread or interpreter shutdown.
- **Exception containment:** a Python exception is fetched, stringified, and thrown as `std::runtime_error`
  so it unwinds through the try/catch-free scheduler; `Exec.run()` reaps the pid on throw.
- **Re-entrancy:** a Python handler that re-enters `Exec.run()` on the **same** Exec is GIL-safe but the
  synchronous scheduler is **not** re-entrant — unsupported, or route to a fresh scheduler.

### 14.4 Symmetry

| Capability | C++ | pycvc |
|---|---|---|
| DSL intrinsic | `builtins::register_fn(env, name, native_fn)` | `Exec.register_intrinsic(name, callable)` |
| URI scheme handler | `uri_resolver::register_scheme(scheme, fn)` | `Exec/app.register_uri_handler(scheme, callable)` |
| C++→Python callback (existing) | virtual interface | `%feature("director")` (`state_observer`) |

Same registries, same marshaling, same GIL discipline — a capability added in either language is
indistinguishable to the DSL and to node sources. (A host that prefers to *subclass* a C++ reader/URI
registry in Python — override `can_open`/`read_bytes` on a `uri_io` class — is the director route instead;
rule of thumb: **`std::function` handlers = wrap-in-`native_fn`, no director; class-based reader Python
overrides = director-subclass**.)

---

## 15. Validation & the `.ari` schema

> **Status (2026-11): landed** as docs/ARIADNE.md §14. The schema is one closed JSON Schema,
> written as JSON rather than YAML, in json-schema-validator's draft-7 subset:
> `src/cvc/ariadne/schema/ari.v1.schema.json`, compiled in (`ari_schema_json()`) and installed
> under `share/libcvc/ariadne/schema/`. Every load checks the document, its imports, fragments
> and include: expansions (`LoadResult::schema_issues`, with line and column);
> `validate_string` / `validate_file` check without loading; `ari validate` (`--structural-only`,
> `--strict`, `--json`; exit 0/1/2/3, 4 without the validator) and `ari schema` are the CLI.
> Not done from the plan below: `meta.schema` version selection (the version is in the file name
> and `$id`), a separate relaxed variant for templates (a unit is checked as instantiated, a token
> only an include site fills skipped), a Python copy of the file, and schema fragments a host
> registers for its custom widget and node types (their own keys stay unchecked).

Ariadne needs an *external contract* — one an author, a `load:`'d fragment, an Ari-browser address bar, or a
hostile web source can be checked against **before** the loader walks a node. It's **three layers**, with a
formal JSON Schema for the middle one. This reuses a shipped in-house precedent: **`cvcpkg validate` already
ships JSON Schemas authored *as YAML*, loads them via `importlib.resources`, and validates with
`jsonschema.Draft202012Validator`** — we adopt that model wholesale.

| Layer | Engine | Catches | Cannot catch |
|---|---|---|---|
| **1 — YAML parse** | `yaml-cpp` / `pyyaml` | malformed YAML, bad anchors — line:col | anything structural |
| **2 — JSON Schema (2020-12)** | typed DOM → validator | doc shape, required fields, closed enums, scalar types, array cardinalities, patterns, the recursive widget-tree grammar | expression *meaning*, name resolution, cross-refs, cycles, capability/version satisfaction |
| **3 — semantic / load-time** | the `cvc::gl::ariadne` loader | `min_libcvc` vs runtime, `requires:` preflight (§7.6), bind resolution (§11.3), cross-refs, `load:` cycle guard (§12.4), tag→bit budget (§9.5.1), truthiness lint (§4.3) | pure YAML/structure (gone by here) |

The split is the honest boundary of what a declarative schema can *prove*: layers 1–2 are pure and need no
live build; layer 3 needs the actual runtime env (its intrinsic set, its state tree, resolved URIs) — which
is exactly why `requires:`/cycle-guarding *belong* there and can't move up.

### 15.1 The formal schema (draft 2020-12), authored as YAML

**One** JSON Schema document, written as YAML (JSON ⊂ YAML, exactly as `cvcpkg/schemas/recipe-schema.yaml`),
`additionalProperties: false` on every closed object, versioned per `ui:`/`meta.schema`. Its spine is a
**`$ref`-recursive widget node** — because §3.0's "everything is a widget, widgets embed widgets" *is* a
recursive grammar (`children:` is `array<#/$defs/widget>`). It closes every high-value enum: `type` (the 21
leaf widgets §2 + `menubar`/`menu`/`overlay`/`hud`/`group`/`panel`/`view_embed`/`tf_editor`/`scene_panel`/
`stage_lighting`/`tabs`/`spacer`/`custom`), `layout.kind`, `size.policy` (Qt names), `frame.chrome` tokens
(incl. the forward-compat `dock`), `frame.placement`, `corner`, node `type` (§9.3), `source` kind (§9.4),
`camera.mode`, TF `axes[].kind`/`primitives[].kind` (§10.2), `root.layout.kind` (§3.9),
`layout.borders.show` (§3.0.3b); cardinalities (`region`=4, `margins`=4, `pos`/`at`/`span`=2, colors=4, tag
mask `maxItems: 32`); the §3.0.3b sizing fields (`layout.col_widths`/`row_heights` — arrays of
number|`"N%"`|`auto`; `layout.resizable` bool; `layout.borders`; `frame.border`; and `size.hint`/`min`/`max`
values as number **or** a `"N%"` percentage string **or** an `expr`); a SemVer pattern on
`meta.min_libcvc`; and the leaf discriminated union (`slider_int` ⇒ `lo`/`hi`; `combo` ⇒ `options`|`bind`)
via `allOf`/`if`/`then`. Every *invented* token (`layuot: vetical`, `type: menubarr`, `drawstyle: wirefame`)
becomes a precise pointer-anchored error at load instead of a silently-ignored key.

### 15.2 What the schema **can't** do — the loader's semantic pass (Layer 3)

The schema validates an expression slot only as "string s-expr **or** nested-YAML object" — the *surface*,
not the contents. It **cannot** prove a `state_exec` expression parses / resolves / type-checks (that's the
parser + the §4.3 truthiness linter), resolve a `bind:` path under its chroot (§11.3), satisfy `requires:`
against *this* build's env (§7.6), check cross-refs (a `view_embed` naming a real `view`, `as:` uniqueness),
chase `load:` cycles on resolved URIs (§12.4), exhaust the 32-tag budget (§9.5.1), or run the `min_libcvc`
*comparison*. Layer 3 is the loader run as a validation pass (no ImGui walk, no scene build), in pipeline
order (§3.1a): `meta.schema` → `min_libcvc` gate → static `include`/`units` expansion + re-validate →
`requires:` preflight → bind/cross-ref resolution → `load:` cycle walk → tag→bit alloc → truthiness lint —
the direct analog of cvcpkg's post-schema "referenced scripts must exist" checks.

### 15.3 The C++ validator — a deps gap to close

**Grounded: there is NO C++ JSON-Schema validator in the 764 deps recipes** (no valijson / nlohmann-json /
json-schema-validator / rapidjson; `nlohmann` only appears vendored privately inside assimp). `yaml-cpp` is
present; Python `jsonschema` is present. So **the Python path is ready today; the C++ path needs a recipe.**
**Recommendation:** add **`nlohmann-json` + pboettch `json-schema-validator`** — parse with `yaml-cpp` →
convert to `nlohmann::json` with YAML-1.2 scalar inference (so `type: integer` fires correctly) → validate.
This makes the C++ path *type-accurate and identical in behavior* to the Python path. **Engine caveat:** the
C++ validators target **draft-7 core** while Python `jsonschema` is full 2020-12 — so keep the one authored
schema to the **portable subset** (`type`/`enum`/`const`/`required`/`properties`/`additionalProperties`/
`items`/`oneOf`/`anyOf`/`allOf`/`$ref`/`$defs`/`pattern`/`min|maxItems`/`minimum`/`maximum`), avoiding
2020-12-only assertions (`unevaluatedProperties`, `prefixItems`); `$ref: "#/$defs/widget"` works on draft-7
(it's a pure JSON-pointer). A CI schema-lint gates the subset. **Template caveat:** JSON Schema can't see
through `{{arg}}` — validate the **static-expanded** doc (post-`include`/`units`) with the strict schema, and
the **raw** doc (+ every `repeat` body, unexpandable) under a **relaxed variant** that permits `"{{…}}"` in
numeric slots.

### 15.4 Schema location, `ari validate`, and the string API

The schema ships **in-package** (the `cvcpkg validate` model): one authored `ari-schema-v<n>.yaml` per
version, **embedded as a compiled-in string** in C++ (so `ari validate` resolves it from any working
directory, even headless/wasm) and byte-identical under `pycvc_gl/schemas/` for Python, with a unit test
asserting the two copies match the repo source. `meta.schema` (default `1`) selects the file; an unknown
version hard-errors. The **`ari validate`** subcommand (alongside `ari run`):

```
ari validate PATH [--schema N] [--strict] [--structural-only] [--format text|json]
ari validate -                    # read an .ari YAML string from stdin
```

`--structural-only` stops after Layer 2 (pure structure — no live build env, what CI / an editor plugin /
a web preflight wants); `--strict` promotes the §7.6/§4.3 lints to errors. **Exit codes:** `0` ok · `1`
schema violation · `2` semantic failure · `3` YAML parse error. The CLI is a thin wrapper over a **library
API taking a YAML string, not just a path** — `ariadne::validate(std::string_view yaml, int schema=-1)` /
`ariadne.validate_string(s)` — the same entry `load:`/hot-reload (§12.5) calls to validate a **fetched
fragment** before mounting it, and what an Ari-browser address bar or a `state://…` fragment uses. Validating
an in-memory string is the primitive; the file path is the convenience.

## 16. Backend architecture — a context-agnostic core with pluggable UI handlers

> **v0.15 — the pivot that keeps the DSL honest.** Ariadne's P0 slice was written straight onto the
> GL stack: the `Runtime` takes an `ImGuiOverlay&`, `install()` sets a VTK draw callback, and the
> per-frame walk calls `cvc::gl::ui::*` (Dear ImGui) directly. That was the right first vertical
> slice — but a `.ari` document is *a retained widget tree bound to `cvc::state`*, and **nothing in
> that idea is GL-specific.** This section splits Ariadne into a **backend-neutral core in pure
> libcvc (`cvc::ariadne`)** and a **pluggable `Backend`** — the "arbitrary UI handler" that renders
> the tree, owns the root surface, realizes layout, and delivers input. **cvcGL (ImGui-over-VTK)
> becomes one concrete backend** (the enabling VTK/ImGui hooks stay in cvcGL); a **pure-terminal
> backend** becomes possible for headless / SSH / CI use. It makes **GLSL a first-class, capability-
> gated citizen of `.ari`** (scene-node shaders + a `shader_canvas` widget). And it **supersedes the
> §1 framing that "the root is the VTK canvas"**: the root is now *the surface the active backend
> provides* — VTK owns it in the GL case, a terminal owns the screen in a TUI case.
>
> **Do the module move now**, while the code is ~480 lines across four files (§16.1), so the YAML
> loader, `state_exec`, and validation are written against `cvc::ariadne` from day one and never
> have to be un-coupled. The one contract expensive to retrofit — `owns_loop` + `root_rect()` +
> `capabilities()` — is locked in the P0 refactor even though the terminal backend itself is
> deferred (§16.5).

### 16.1 The split — `cvc::ariadne` core vs. the `Backend` interface

**Pivot.** Ariadne's P0 slice was written straight onto the GL stack: `Runtime` takes an `ImGuiOverlay&` (`ariadne.h:48`), `install()` sets a VTK draw callback (`ariadne.cpp:174`), and the per-frame walk calls `cvc::gl::ui::*` (Dear ImGui) directly (`ariadne.cpp:69-147`). That is fine as a first vertical slice, but a `.ari` document is *a retained widget tree bound to `cvc::state`* — nothing in that idea is GL-specific. We split Ariadne into a **backend-neutral core in libcvc (`cvc::ariadne`)** and a **pluggable `Backend`** (the "arbitrary UI handler"). cvcGL becomes one concrete backend.

#### Backend-neutral core vs. backend-specific surface

**`cvc::ariadne` core — pure libcvc, zero VTK/ImGui/GL:**
- **`Widget` / `Kind` model** (`widget.h`) — already deliberately ImGui-free (a data struct + builder helpers). Moves verbatim; only the namespace changes. This is the retained "DOM" the YAML loader also builds (§11.2).
- **`Runtime` control surface** — `set_root()` + the `pending -> root` reconcile commit boundary applied at frame top, never mid-walk (§11.5.1); the `on()` handler registry; the intent buffer (`queued_events`) + `drain()` that runs actions off the draw callback on the host thread (§7.2/§4.7). All already backend-neutral today.
- **DIRECT `cvc::state` binding.** Key reclassification: the `cvc::gl::ui::` helpers are ImGui-specific only in their *draw* half. Their *state* half — `read_or_seed()` (read path, coerce from the string channel, seed default if missing; `ImGuiBinding.cpp:31`) and `write()` with commit policy (`:45`) — is pure `cvc::state` logic (`cvc::state::instance(app)(path).value()`). The **core owns that**: it resolves the bind path (`resolve()`: leading `/` = app-root-absolute, else spliced onto the prefix), reads the typed value, hands it to the backend to draw, and applies write-back only when the backend reports `committed`.
- **`state_exec` lanes (§4), `meta:`/`min_libcvc` gate (§3.1a), validation (§15), `load:`/URI resolution (§13), the `ui.docs.<doc>` subtree (§11)** — all operate on `cvc::state` + the AST, never on a surface. They land in the core as they come online (P1+), above the same `Backend` seam.

**`Backend` interface — the arbitrary UI handler:**
- **render the tree** — turn a `Widget` into native draw calls;
- **own the root surface** — the OS window / GL context / terminal screen, and the root *content rect* children are laid into (§3.9);
- **realize layout** — free (desktop) vs tiled/grid/stack;
- **deliver input** — pointer/key into the core's per-handler event scope (§4.6);
- **`capabilities()`** — what this surface can/cannot do (windows, menubar, mouse, keyboard, color, **glsl**, view_embed, **owns_loop**), so the core fail-safes or substitutes.

The current code splits at exactly three GL-coupled points — the `ImGuiOverlay&` ctor, `install()`'s `setDrawCallback`, and `emit()`'s `ui::*` calls — everything else is already neutral. The existing "curated raw immediate-mode subset" (`ImGuiBinding.h:124-177`: `Begin/End`, `BeginMenu`, `Button`, `MenuItemClicked`, value-in/value-out `CheckboxValue`/`SliderFloatValue`/…) is pointer-free and `CVC_ENABLE_IMGUI`-degradable — *exactly* the shape the `Backend` virtuals need. The `IsItemDeactivatedAfterEdit` commit edge (`ImGuiBinding.cpp:98/108/117`) becomes an `EditResult{changed,committed,value}` the backend **reports**; the core owns write-back.

The core `Runtime` becomes surface-free — `Runtime(cvc::app&, std::string prefix)` (no overlay), `set_backend(Backend*)`, `set_root(Widget)`, `on(...)`, `render()` (one walk: `begin_frame -> emit(root) -> end_frame`), `drain()`. `render()` stays a pure reader of `cvc::state` that only *enqueues* intents (§11.5.2 preserved); it owns neither a loop nor a thread nor the root.

#### The ImGui/VTK reference backend (in cvcGL)

`cvc::gl::ImGuiBackend : public cvc::ariadne::Backend` is a thin wrapper over the primitives that already exist: `begin_window -> ui::Begin` (with the `Title###id` stable-id trick, `ariadne.cpp:99-108`), `checkbox -> ui::CheckboxValue`, `slider_double -> ui::SliderFloatValue`, `button -> ui::Button`, `menu_action -> ui::MenuItemClicked`; the `committed` edge from `ImGui::IsItemDeactivatedAfterEdit()`, now reported not acted on. `capabilities()` returns `{windows, mouse, color, glsl:true, view_embed:true, owns_loop:false}`. `root_rect()` returns the ImGui main-viewport `WorkPos/WorkSize`. `install(rt, overlay)` does `overlay.setDrawCallback([&]{ rt.render(); })` — the **only** line coupling Ariadne to VTK's render pass, and it lives in the backend. This is the requested direction: the enabling VTK/ImGui hooks stay in cvcGL; the DSL surface is pure libcvc.

#### The namespace/module move + P0-slice-0 refactor

> **✅ Done (this landed).** The four steps below were executed: `cvc::ariadne` core (`widget.h`,
> `backend.h`, `ariadne.h`, `ariadne/ariadne.cpp`) compiled into libcvc `cvc` with **no VTK/ImGui**;
> `cvc::gl::ImGuiBackend` (`inc/cvc/gl/ariadne/ImGuiBackend.h`, `src/cvcGL/ariadne/ImGuiBackend.cpp`)
> the only ImGui/VTK touch-point; `ariadne_hello` rewritten to `Runtime rt(app, prefix); ImGuiBackend
> b; rt.set_backend(&b); b.install(rt, ui);`. The `cvc::state` read/seed/commit logic was lifted into
> the core (as `read_or_seed`/`write` free functions); the backend reports the commit edge via
> `BoolEdit/IntEdit/DoubleEdit/IndexEdit{changed,committed,value}` and the core writes on `committed`
> — the slider drag still commits once, on release. Verified: core TU compiles imgui-agnostically;
> `ImGuiBackend.cpp` compiles both imgui-off (stub) and imgui-on (raw cache + `IsItemDeactivatedAfterEdit`
> + `BeginCombo`). One refinement vs. the sketch: the continuous-slider **edit cache stayed in the
> backend** (it lives in ImGui window storage, keyed by the passed state path) — the core owns only
> read/seed/write, which is the correct seam.

#### 16.1a How the pure-libcvc core drives `cvc::gl` scene objects (the as-built seam)

A recurring question: *if `cvc::ariadne` is pure libcvc, how does it end up using `cvc::gl` scene-graph
objects like `VolRenNode`/`SceneGraph`?* **It doesn't — not directly.** Verified against the shipped code
(zero `#include <cvc/gl/...>` or `<vtk...>` anywhere under `inc/cvc/ariadne` or `src/cvc/ariadne`; libcvc
links no VTK). The dependency arrow is strictly **core → data → cvcGL**, joined at three points:

1. **Widgets — the abstract `Backend`.** The core walks the `Widget` tree (`Runtime::emit`) calling
   pure-virtual primitives; `cvc::gl::ImGuiBackend` is the one place ImGui/VTK is touched. The core holds
   only a `Backend*` and never names a concrete type.
2. **Scene — backend-neutral data.** The loader parses `scene:` into `cvc::ariadne::Scene` (plain structs;
   `type` is a `std::string`; no VTK). The core stops there. `cvc::gl::ariadne::realize_scene()` (a cvcGL
   free function) *reads* that data and builds the live `SceneGraph`/`VolRenNode`/…. The host app — which
   links both — calls `load_file` (core) then `realize_scene` (cvcGL); the core has no symbol of it.
3. **The rendezvous is `cvc::state`, not a pointer.** A widget `bind: demo.show` and a scene node
   `visible: demo.show` resolve (via the shared `resolve_bind` in `bind.h`) to the *same* string state key;
   `sync_scene_visibility` writes the node's own `.visible` key each frame and the node's `state_object`
   machinery flips the VTK actor. A core-side write drives a VTK actor with **zero core→gl coupling** —
   they meet on a string key. `SceneVisibilityBinding` and the volume tickers hold strings / weak_ptrs,
   never a raw node.

#### 16.1b Extensibility — register new types/blocks without editing the core

Both dispatch surfaces are open via string-keyed registries (modeled on libcvc's
`state_compression_registry`: a mutex-guarded map + a process-global instance; register before `load_*`).
A shared enabler carries custom config: a backend-neutral `cvc::ariadne::Value` (scalar/seq/ordered-map of
strings — no yaml-cpp, `inc/cvc/ariadne/value.h`).

- **Custom scene node types (cvcGL side).** `register_scene_node_type("<type>", realizer)`
  (`inc/cvc/gl/ariadne/scene_realize.h`). When `realize_node` meets a non-built-in `type:`, it calls the
  registered `NodeRealizer`, which reads the node's `props` bag (every key the built-ins didn't consume,
  captured by the loader into `SceneNode::props` as a `Value`), builds a `GraphicsNode`, and — if it needs
  per-frame service — pushes a weak_ptr-capturing closure into `RealizedScene::custom_ticks` (run by
  `tick_scene`). The common transform + `visible:` + children handling then runs on the returned node. The
  registry and all VTK knowledge stay on the cvcGL side; the core only carries the type string + `props`.
- **Custom top-level blocks (core side).** `register_ari_block("<key>", parser)`
  (`inc/cvc/ariadne/loader.h`). A non-built-in top-level key (not
  meta/menubar/windows/overlays/root/children/scene) with a registered parser is handed its content as a
  `Value` and the `LoadResult`; it stashes parsed data into `LoadResult::extras` (or appends to
  `root`/`scene`) and may add warnings.
- **Custom widget types (core, backend-neutral).** `register_widget_type("<type>", emit_fn)`
  (`inc/cvc/ariadne/ariadne.h`). The loader turns an unknown `type:` into a `Kind::Custom` widget carrying
  `custom_type` + a `props` `Value` bag + `children` (this also fixed the old lossy fallback, which dropped
  unknown widgets to an empty group). At `emit()`, the registered `WidgetEmitFn` renders the widget by
  **composing built-in widgets** through a `WidgetEmitContext` (`ctx.emit(child)` — the core still owns all
  `cvc::state` binding; `ctx.read(bind)` for state-dependent structure; `ctx.fire(event)` for actions). It
  exposes no `Backend` and no toolkit, so a custom widget works on **every** backend (ImGui, terminal,
  wasm) with **no `Backend` ABI change** — the chosen design over a per-widget backend virtual. An
  unregistered type draws a `[type?]` placeholder.
- **Novel-primitive custom widgets (backend escape).** For a widget the compositional path can't express
  (a colour wheel, a GLSL canvas), `Backend::custom_widget(type, current, w)` is a generic **non-pure**
  virtual (default `{handled:false}`, so it is NOT a forced override — a backend that doesn't know the type
  just inherits the no-op). `emit()`'s `Kind::Custom` case tries the compositional fn first, else the
  backend escape, else a placeholder; the core still owns the `cvc::state` read/write (the backend gets the
  value as a string and returns a `CustomEdit{handled,changed,committed,value}`, committed = the write
  edge). `cvc::gl::ImGuiBackend::register_widget("type", drawFn)` registers a raw-ImGui draw fn (the fn,
  living in the host TU, does the ImGui work); `custom_widget` dispatches to it. So a novel primitive is
  ImGui-only (a terminal backend inherits the no-op and the core placeholders it) — the deliberate trade
  vs. the backend-neutral compositional path.
  > **Principle — .ari components FIRST, C++ custom widgets only as the escape hatch.** A panel that
  > is sliders/checkboxes/combos over `cvc::state` (StageLighting, the shadow/chrome controls, camera
  > settings — every knob is a two-way-bound state key) belongs in a **reusable `.ari` component**
  > (`units:` fragment `import:`ed by a document), NOT a hardcoded C++ `ScenePanel()`-style composite.
  > The `register_widget`/`custom_widget` escape is for what a widget tree genuinely can't express — a
  > colour wheel, a GLSL canvas, a live readout. `cvc::gl::ariadne::register_scene_panels` (registers
  > the existing rich C++ `ScenePanel`/`StageLightingPanel`/`SceneMenuItems` as `scene_panel` /
  > `stage_lighting_panel` / `scene_menu` custom widgets) is that escape hatch — a bridge for the full
  > C++ panels; the DECLARATIVE library of `.ari` component windows is the primary path, shipped with
  > libcvc + pycvc and leaned on across demos.
  > **Component library + `cvc://` LANDED:** the components live at `src/cvc/ariadne/components/`
  > (first-class, backend-neutral data) and install to `<prefix>/share/libcvc/ariadne/components/`. A
  > document imports one location-independently via the **`cvc://` scheme** —
  > `import: cvc://components/stage_lighting.ari` — resolved by `register_cvc_uri_handler()` against a
  > search list: `$CVC_ARIADNE_PATH` → host-supplied dirs → the compiled-in install datadir
  > (`CVC_ARIADNE_DATA_DIR`) → cwd (first hit wins; a plain relative `import:` still works for a
  > co-located demo). The generic `ariadne_hello` runner registers it (+ a `--component-path` dev
  > flag). `bunny_shadow.ari` now imports its panels via `cvc://`. Tests:
  > `AriadneUri.CvcSchemeResolvesFromSearchPath`, `AriadneModularity.ImportComponentViaCvcScheme`.
  > **Next:** pycvc ships `components/` as package data + registers `cvc://` at its bundled dir; an
  > `INDEX.ari` manifest (units + args + bound state keys) for tooling/discovery; then the net-new
  > components (`camera_controls`, `display_toggles`, …) and the demo ports.
- **Deferred:** per-type JSON-Schema fragments (the base schema is already permissive, so custom types
  validate today; a fragment API would tighten field validation).

**The `customs:` gate — fail fast on a missing custom.** A document pre-declares the custom types it uses
in a top-level `customs:` block, so a load on a system lacking one is caught before rendering (like
`meta.min_libcvc`, and like pre-declaring `state_exec` intrinsics):

```yaml
customs:
  - widget: color_picker      # required: false by default -> a missing one WARNS (placeholder/skip)
  - node: swarm
    required: true            # a missing REQUIRED custom is a hard ERROR (fail fast)
  - block: theme
```

Each entry names one of `widget:`/`node:`/`block:` with an optional `required:` flag (default **false** —
degrade with a warning; `required: true` — fail). Parsed into `LoadResult::customs`
(`cvc::ariadne::CustomRequirement{kind,name,required}`). The check splits by the seam: **widget + block**
customs are checked by the loader at LOAD (their registries are core) — a missing required one makes the
load fail (`ok=false`/`error`, like the version gate); a missing non-required one is a warning. **Node**
customs are checked by `cvc::gl::ariadne::verify_scene_customs(LoadResult, errors)` (their registry is
cvcGL) — the host calls it after load, before `realize_scene`, and skips the scene on a required miss. Both
points are before anything renders.

**The `init:` block — a state_exec script run on load.** An optional top-level `init:` block carries a
`cvc::state_exec` script that runs ONCE at load, for dynamic initialization (seed/compute state before the
first frame). The loader only CAPTURES the text into `LoadResult::init_script` (it has no `cvc::app` and
never runs the DSL); `cvc::ariadne::run_init(app, prefix, script, errors)` runs it — a core seam
(state_exec is core libcvc, so no VTK), which the host calls after load and BEFORE the
first `render()`. It runs the script under a state_exec **chroot at the document prefix**, so
`(state-set "demo.agents" "256")` writes `<prefix>.demo.agents` — the same key a widget `bind: demo.agents`
resolves to (the shared "." separator), and init values win because widget/scene `read_or_seed` only fills
keys init left unset. A parse/runtime error is reported (never thrown), not fatal — init is optional
dynamic seeding, not a hard gate. The run is
**bounded** (a finite step + wall-clock budget on both the process and the run loop, and success requires a
`terminated` status) so a looping or blocking init script is reported rather than hanging the app at load. This is a new
concept beyond the two §4.1 state_exec lanes (per-frame read + effectful action): a run-once init lane.

Verified end-to-end: loader gtests for props capture + a custom block + a custom widget preserved as
`Kind::Custom` (with children) + the `customs:` gate + the `init:` block captured-not-run; run_init gtests
(a script scoped to the prefix writes `<prefix>.key`, a syntax error is reported not thrown, an empty
script is a no-op); the novel-primitive escape (a backend `custom_widget` binds/commits state, an
unhandled type placeholders, an uncommitted edit doesn't write); the `customs:` gate (required-widget miss fails the load, non-required
warns, registered satisfies, node deferred); runtime gtests that a registered widget composes primitives,
its structure depends on state, and it fires events (+ an unregistered type draws a placeholder); and an
offscreen cvcGL test that registers a custom `beacon` node type — its realizer builds a `GraphicsNode`,
reads its `props`, registers a per-frame tick that `tick_scene` runs, a built-in child nests under it with
composed transforms, and `verify_scene_customs` fails/degrades/passes correctly. `ariadne_hello`/`hello.ari`
demonstrate a `labeled` custom widget + a `customs:` declaration live.

Do the move **now**, while the code is ~480 lines across four files, so the YAML loader, `state_exec`, and validation are written against `cvc::ariadne` from day one and never have to be un-coupled.
1. **Headers** — `inc/cvc/gl/ariadne/{widget.h,ariadne.h}` -> `inc/cvc/ariadne/`; add `inc/cvc/ariadne/backend.h`. Namespace `cvc::gl::ariadne -> cvc::ariadne`; drop all ImGui/VTK includes.
2. **Core source** — `src/cvcGL/ariadne/ariadne.cpp` -> `src/cvc/ariadne/ariadne.cpp`, compiled into the core `cvc` library (`add_library(cvc …)`, `src/cvc/CMakeLists.txt:1106`); rewrite `emit()` to call `Backend*` primitives with the core doing `read_or_seed`/`write` against `cvc::state` (lifting that logic out of `ImGuiBinding.cpp`). Links only `cvc::cvc` — no VTK/ImGui.
3. **ImGui backend** — new `src/cvcGL/ariadne/ImGuiBackend.{h,cpp}` (namespace `cvc::gl`), the ONLY place ImGui/VTK is touched. cvcGL already depends on `cvc`, so no new edge.
4. **Demo** — `ariadne_hello` becomes `Runtime rt(app, sg.getStatePrefix()); ImGuiBackend backend(ui); rt.set_backend(&backend); backend.install(rt, ui);` with the same tree literals and the same `rt.drain(); view.render();` loop — proof the widget vocabulary is already backend-neutral.

Scope discipline: this slice migrates only what exists (Widget, Runtime, P0 kinds) and defines the `Backend` interface with just the P0 primitives + `owns_loop`/`root_rect()`/`capabilities()`. The `owns_loop` + `root_rect()` contract is the one thing expensive to retrofit — lock it in P0 even though the terminal backend itself is deferred.

**This SUPERSEDES the §1 framing that "the root is the VTK canvas."** The root is now "the surface the active backend provides": VTK's `vtkRenderWindow` in the GL case, a terminal screen in a TUI case, a `QMainWindow` in a future Qt case. See the root-window section.

### 16.2 The root window across backends

§3.9 already promoted the root to a first-class widget whose `root.layout.kind` picks **free (desktop)** / **tiled** / **stack** — but it did so *assuming VTK owns the canvas and ImGui draws child windows into `GetMainViewport()->WorkPos/WorkSize`*. That assumption now becomes one case of a general contract. **This supersedes §1's "root = VTK canvas": the root is the backend-provided surface.**

#### The rule: Ariadne core never owns/creates the root surface — the backend does

`cvc::ariadne` core owns the *logical* tree (layout, children, menubar, state binding, `state_exec`); it never creates or owns the root *surface*. A backend hands the core three things and nothing more: (1) a **root surface** — a menu-aware content rect, its **units** (pixels for GL, character cells for a terminal), and whether the backend draws the outer chrome; (2) a **per-frame emit hook** — the core walks its tree once and emits into the backend's native primitives; (3) an **input stream + capability set**.

Two attach modes fall out of *who already owns the top-level*:
- **Guest mode** — a host already owns the top-level window and its graphics context; Ariadne draws into a surface the host hands it. **cvcGL is guest mode: VTK owns the `vtkRenderWindow` + the single GL context, and Ariadne draws inside VTK's `RenderEvent` framebuffer** (today's `ImGuiOverlay`). A future Qt `QMainWindow` is guest mode too. Outer OS chrome is the host's; `owns_root_chrome() == false`.
- **Host mode** — no host exists; the backend *is* the application and owns the whole surface. A fullscreen terminal backend is host mode: it owns the terminal screen, so the Ariadne root widget *is* the top-level; `owns_root_chrome() == true`.

This is why the caveat generalizes cleanly: **the core has no "create the root window" call at all.** Every candidate backend already owns its root + event loop exactly as VTK owns the `vtkRenderWindow`/context/interactor — FTXUI's `ScreenInteractive` owns the terminal + `.Loop()`; tvision's `TApplication`/`TDeskTop` own `TScreen` + `run()`; notcurses's context owns the terminal + stdplane. The `Backend` contract therefore makes root + event-loop ownership a backend responsibility, and supports **both** drive models behind one interface: an `owns_loop=false` embedded backend the host pumps (VTK calls `rt.render()` via the overlay callback; the host loop calls `rt.drain()`), and an `owns_loop=true` framework backend whose own loop calls `render()`/`drain()`. That `owns_loop` + `root_rect()` seam is the contract to lock in P0.

#### Portable vs backend-specific semantics

**Portable** (live in core + `.ari`, identical everywhere): a content area (always menubar-aware); a menubar strip + status/footer line; child windows/panes; `free`/`tiled`/`stack`; percent/stretch sizing (§3.0.3b — resolves the same in any unit system); z-order/raise/focus; child identity + persisted geometry (`tree.<id>.geometry`, §11.4).

**Backend-specific** (must NOT leak into `.ari`): pixel geometry vs cell geometry; how a `free` child is *realized* (real draggable window vs emulated pane vs pure tile); who draws the outer chrome; sub-cell drawing / anti-aliasing / color depth; the movability affordance (mouse-drag titlebar vs keyboard focus-cycle).

**Authoring rule:** cross-backend `.ari` uses **percent/auto sizing and `tiled` layout**; absolute px and `free` are GL-first conveniences that degrade. Absolute `pos:[10,30]`/`size:[300,0]` are in the backend's units and round to the nearest cell (lossily) on a terminal.

#### Root-surface ownership matrix (feasibility-checked upstream)

| Backend | Root owner | `owns_root_chrome()` | A `free` child is… | Menubar | Pixel graphics |
|---|---|---|---|---|---|
| **cvcGL (VTK+ImGui)** | VTK owns `vtkRenderWindow` + GL ctx; ImGui is a guest | false | a real draggable `ImGui::Begin` window over the scene | `BeginMainMenuBar` | yes — native GL |
| **tvision** | `TApplication`/`TDeskTop` own `TScreen` (host) | true | a real movable/overlapping `TWindow` — best terminal fit | native `TMenuBar`+`TStatusLine` | no (cells) |
| **FTXUI** | `ScreenInteractive` owns the terminal (host) | true | a draggable `Window`, no z-order manager → degrades toward tiled | composed top `hbox` | no (braille/block) |
| **notcurses** | `notcurses_init` owns terminal + std plane (host) | true | a movable z-ordered `ncplane` + a drawn titlebar shim | native `ncmenu` | Sixel/Kitty/fb + video |
| **(future) Qt** | `QMainWindow` owns top-level (guest) | false | `QMdiSubWindow` / `QDockWidget` | `QMenuBar` | yes |

#### Per-backend degradation of the §3.9 knobs

`root.layout.kind` is a **request**; the backend answers with what it can and degrades the rest — never crashes (the `CVC_ENABLE_IMGUI=OFF` philosophy).
- **`tiled` (horizontal/vertical/grid)** — the portable lowest common denominator; every backend can split its content rect. The recommended cross-backend default.
- **`free` (desktop)** — VTK/ImGui: native windows. tvision: native `TWindow`s (the faithful match). notcurses: movable planes + a titlebar shim. FTXUI: `Window` components with mouse-drag but no desktop manager → degrades to focus-cycled panes, or to tiled. **Any fullscreen terminal with no mouse → `free` silently degrades to `tiled`** (no pointer, no drag); logged once, authoring unchanged. Movable-window capability is a backend **capability flag** (§7.6 `requires:`), and `free -> tiled` degradation follows the §4.7 discipline.
- **`stack` (tabs)** — ImGui `BeginTabBar` native; FTXUI a `Toggle`/tab; tvision/notcurses emulate; universal fallback is "one child visible, switch via the menu."
- **percent/stretch** — fully portable; on a terminal it rounds to whole cells, and a px `min:` floor becomes `ceil(px / cell_w)` cells or is dropped.
- **borders (§3.0.3b)** — ImGui table borders / tvision native frames / notcurses plane boxes / FTXUI `border` decorator; **`border_width > 1` degrades to the native 1-unit frame** everywhere.

#### The contract (sketch)

```cpp
namespace cvc::ariadne {                 // CORE — pure libcvc: no VTK, no GL
  struct root_surface {
    Rect     content_rect() const;       // backend-owned, menubar-aware, in the backend's units
    metrics  units() const;              // px-per-cell + DPI (GL = 1:1)
    bool     owns_root_chrome() const;   // false = guest (VTK/Qt); true = host (fullscreen TUI)
  };
  struct backend {
    Capabilities  capabilities() const;  // the agnosticism seam (windows/menubar/mouse/kbd/color/glsl/view_embed/owns_loop)
    root_surface& root();
    void begin_frame(); void end_frame();
    input_events  drain_input();
    // core emits the walk; the backend realizes into ImGui / FTXUI Elements / a TWindow tree / ncplanes
  };
}
```

### 16.3 GLSL in `.ari` — a gated, degrading GL-backend capability

§9.3 (`geometry` row) and §9.7 currently fence GLSL as `shaders:` → **`custom`** (a C++ escape hatch). This makes GLSL **first-class** at two attach points, both gated by backend `capabilities()`.

All of this rides existing cvcGL API on `GeometryNode` (verified in `inc/cvc/gl/GeometryNode.h`). **Corrected API names — the header verbs are `add*`/`clear*`, not `set*`:** `addVertexShaderReplacement(original, replacement)`, `addFragmentShaderReplacement(original, replacement)`, `clearShaderReplacements()`; plus `setShaderUniformf/i/3f(name, …)`, `setShaderTexture(name, vtkTextureObject*)` (nullptr unbinds; texture NOT owned — caller keeps it alive), and `disableCoordinateShiftScale()`.

#### Attach point (i): first-class scene-node shaders (§9.3 promoted)

A vertex/fragment **replacement** splices GLSL for the first occurrence of a VTK **anchor** (`original`, e.g. `//VTK::Normal::Impl`). **Uniforms** are pushed **every draw** via the mapper's `UpdateShaderEvent` — you must declare the uniform in a replacement; ones optimized out of the linked program are skipped. **Textures** let the mesh sample a live render-to-texture with zero CPU readback. `world_space: true -> disableCoordinateShiftScale()` (needed whenever a shader reads `vertexMC` as world coordinates — bump/terrain).

```yaml
- node: terrain
  type: geometry
  shaders:
    world_space: true                       # -> disableCoordinateShiftScale()
    fragment:
      - at: "//VTK::Normal::Impl"           # the VTK anchor (header's `original`)
        glsl: shader://terrain_bump.frag     # inline block OR a §13 URI
    uniforms:                                # each pushed every draw via setShaderUniform*
      uBumpScale: { type: float, bind: terrain.bump_scale }   # a slider bound here LIVE-drives the shader
      uSunDir:    { type: vec3,  bind: env.sun_dir }
    textures:                                # setShaderTexture(name, vtkTextureObject*)
      uDisplacement: { source: render_to_texture, view: ocean_fft }   # live GPU field, zero readback (§9.9.13)
```

Uniform binding: each uniform names a `state` path, read in the **read-only per-frame lane (§4.1)**, typed via §4.3, dispatched to `setShaderUniform{f,i,3f}` (`float->f`, `int->i`, `vec3->3f`). A slider bound to a uniform drives the shader with **no new machinery**. Textures reuse the FBO render-to-texture path (§9.9.13).

#### Attach point (ii): the `shader_canvas` widget

A leaf widget whose *paint is a fragment shader*, realized as **fragment-shader-into-FBO -> `ImGui::Image`** (the OceanFFT `vtkOpenGLFramebufferObject` pattern of §9.9.13). It reuses the exact FBO + `setShaderTexture` machinery and composes with scene-node textures.

```yaml
- widget: spectrum
  type: shader_canvas
  fragment: shader://plasma.frag             # inline glsl: | OR a §13 URI
  uniforms:
    uTime:  { type: float, bind: sim.t }
    uRes:   { type: vec2,  builtin: resolution }   # loader-provided builtins: resolution/time/mouse
  fallback: { text: "(spectrum unavailable in text mode)" }   # shown on a non-GL backend
```

#### Capability gating and degradation (the critical point)

**GLSL is a GL capability, and it lives in two places: the scene's renderer and the UI backend.** A terminal backend cannot draw GLSL in its UI, but a GL scene adapter behind it still can render the scene (cvcGL's TerminalScene renders offscreen; §16.6). So they are two tokens (built 2026-10-30): **`gl.scene.shaders`** (the scene adapter's renderer compiles a node's `shader:` block; `SceneAdapter::runs_shaders`) and **`gl.ui.shaders`** (the backend draws a `shader_canvas`; `Capabilities::glsl`). **`gl.shaders`** is both. arigl in a window has both; `arigl --terminal` has only `gl.scene.shaders`; ari has neither. The scene `shader:` block carries an **implicit `requires: [gl.scene.shaders]`** and `shader_canvas` an **implicit `requires: [gl.ui.shaders]`** (auto-derived per §7.6; the author may state them). The scene half is built (2026-10-30): on a host whose scene does not run shaders, load warns once and names the shaded nodes, which draw unshaded (`docs/ARIADNE.md` §5.7). The `shader_canvas` half waits for the widget. The loader checks `requires:` against `backend.capabilities()` at **load** — §7.6's preflight, extended from intrinsic-names to backend capabilities. Granularity is the author's choice:
- **per-widget/per-node `requires:`** → degrades just that node: a `shader_canvas` is replaced by its `fallback:` if declared, else omitted (the layout closes the gap + one-time log) while the rest of the doc loads.
- **whole-doc `requires: [gl.ui.shaders]`** → fails the load fast on a terminal build with a precise message.

Never a crash — the `CVC_ENABLE_IMGUI=OFF` philosophy. Nuance: `raster.bitmap != gl.ui.shaders`. notcurses can blit a *video* frame (Sixel) but cannot run a *shader*, so a video texture degrades differently from a shader node on the same backend.

#### Where GLSL lives + two footguns to auto-handle

**Location** — GLSL is just text, sourced **inline** (`glsl: |`) or via any **§13 URI**: `file://terrain.frag`; `pkg://austin/shaders/bump.frag` (shipped in a scene package); `state://ui.shader.src?value` (live-editable GLSL in the state tree — edit in a text widget, hot reload); or an optional **`shader://` convenience scheme** (a new §13.1 registry entry) adding `#include` expansion + a shader cache.

**Two footguns the loader must absorb** (memory: `cvcgl-shader-replacement-consumes-anchor`, `cvcgl-wasm-shader-tcoord-undeclared`, `cvcgl-wasm-custom-shader-texture-units`):
- **The anchor is consumed.** A VTK replacement *eats* the `//VTK::…` anchor, breaking downstream stages. The `at:` field IS the anchor, so the loader **auto-re-emits it** (prepends `at` to the replacement unless the `glsl:` already starts with it) — the author never repeats it.
- **wasm profile/units.** VTK owns `#version` (desktop GL 3.2 core vs WebGL2/GLSL ES 3.00), so author GLSL must be profile-portable (no `#version`; use VTK anchors/macros). Under wasm the low-memory mapper leaves `tcoord` undeclared and reserves texture units 0–5, so `shader_canvas`/shader textures must **reserve units above 5 and re-declare varyings** — encoded as automatic loader guards.

### 16.4 Terminal backend feasibility — FTXUI / tvision / notcurses

When Ariadne moves into libcvc as `cvc::ariadne`, a pure-terminal backend renders the **same retained widget tree** the ImGui/VTK backend renders, for headless/SSH/CI use. Feasibility of three C++ TUI libraries as that backend, checked against upstream (2026-09-25) and the load-bearing constraint (§3.9: the root is a first-class widget; default `root.layout: free` is the desktop metaphor, tiled/grid/stack are the alternatives). libcvc is **LGPL-2.1-or-later**, so license compatibility is the first gate.

| Dimension | **FTXUI** | **tvision** (magiblot) | **notcurses** |
|---|---|---|---|
| License | **MIT** — cleanest | MIT on magiblot's code, but the Borland base is an "AS IS" disclaimer, not a clean grant → **derivative-works cloud** | **Apache-2.0** — OK as a *linked* dep; FSF flags Apache-2.0 vs LGPLv2.1 for source combination, so never vendor into libcvc source |
| C++ std | C++17/20 (verify vs libcvc floor) | C++14 (safest) | C17 core + C++17 bindings |
| External deps | **NONE** (no ncurses/terminfo) | **ncursesw + terminfo** (unix), libgpm optional, clipboard tools; Windows = native Console API | **terminfo + libunistring** hard; optional libgpm/FFmpeg/OpenImageIO — **heaviest closure** |
| Hermetic cvcpkg fit | **Trivial** — one recipe, no data closure; static-link across the fleet | **Medium** — needs a hermetic ncursesw + terminfo-database closure (precedent: libcvc's hermetic X11/GL recipes) | **Heavy** — terminfo + libunistring (+ optional multimedia) |
| wasm / xterm.js | **First-class** emscripten; live gh-pages examples; xterm-pty bridge → matches libcvc's existing wasm demo story | none | none practical (Sixel/Kitty + terminfo) |
| Paradigm | Functional/reactive component tree (React-like), re-rendered on event; fullscreen, **no window/desktop metaphor** | Classic retained OOP Turbo Vision: `TApplication`→`TDeskTop` owns real **movable, overlapping windows**, pull-down menus, dialogs | **Low-level rendering canvas**: z-ordered `ncplane`s composited by explicit `notcurses_render()`, blitters/Sixel/Kitty + video. **Not a widget toolkit** |
| Ariadne fit | Maps 1:1 to **tiled** modes (hbox/vbox/gridbox); `free` degrades to tiled | Maps 1:1 to the default **`free` desktop metaphor** (native windows/menus/dialogs) | Poor — you'd reimplement the whole widget layer on planes |
| Root ownership | `ScreenInteractive` owns terminal + `.Loop()` (`owns_loop=true`) | `TApplication` owns `TScreen` + `run()` (`owns_loop=true`) | context owns terminal + stdplane (`owns_loop` can be false) |
| Maturity | ~10.7k★, very active, widely packaged | ~3.2k★, active | ~4.7k★, very active |

#### Recommendation

- **Default terminal backend: FTXUI.** MIT (cleanest for LGPL-2.1), **zero external dependencies** (a single hermetic cvcpkg recipe with no terminfo data-closure to solve across the glibc-2.35/2.39 + macOS + Windows + BSD fleet), and — decisively — **first-class wasm/emscripten**, so a pure-terminal Ariadne drops straight into libcvc's existing wasm-on-gh-pages demos via xterm.js. Its reactive re-render loop is a natural fit for the per-frame commit-boundary reconcile (§11.5), and it realizes the **tiled** root modes directly. Gaps: confirm C++20 vs libcvc's standard floor, and accept that `free` degrades to tiled (no native desktop).
- **Optional second backend: tvision** — worth supporting purely for the **windowed-desktop feel**. It is the *only* candidate that natively delivers Ariadne's default `free` metaphor (movable/overlapping windows, pull-down menus, dialogs) and the closest terminal analog to the ImGui/VTK desktop, with `TApplication` owning the root exactly as VTK owns the GL context. **Clear two blockers first:** (1) legal sign-off on the Borland derivative-works cloud (MIT covers only magiblot's additions); (2) a hermetic ncursesw + terminfo recipe (the hermetic X11/GL recipes are the precedent). No wasm — native-only.
- **Do NOT roadmap notcurses as the widget backend.** It is a low-level plane/blitter/multimedia canvas, not a retained widget toolkit — adopting it means reimplementing Ariadne's entire widget layer on `ncplane`s. Heaviest dep closure, the only non-MIT license, no wasm. Keep it shelved solely as a future option if a pure-terminal build ever needs inline Sixel/Kitty image or video — a job that overlaps what cvcGL/VTK already do.

> **Status (2026-10-18): the FTXUI backend is interactive** (`cvc::ariadne::FtxuiBackend`, `ari run`). It is
> immediate-mode over FTXUI's DOM (each leaf reflects its on-screen box; mouse events hit-test the last frame
> drawn), so it realizes `free` after all: movable, z-ordered, closable windows placed from `pos:`/`size:` and
> persisted to `tree.<id>.geometry` (`caps.windows = true`), plus menus, combo popups, text entry, sliders, and
> half-block images. Authored px map to cells by a nominal 8 × 16 cell. The document-level `on_signal:` hook
> receives the terminal's Ctrl-C as `SIGINT` and, through host hooks, OS-delivered signals (see `docs/ARIADNE.md`
> §5.3). Grid seams drag (row splits persist to `tree.<id>.tracks`). `ari` ships as its own cvcpkg package.
> **The tvision backend is built too** (`cvc::ariadne::TvisionBackend`, `ari run --backend tvision`): native tvision
> chrome — movable / resizable / overlapping windows, pull-down menus, status line — around window contents laid out
> by the FTXUI backend in its new *hosted* mode, so the two terminal backends share one widget engine. It sits behind
> `CVC_ARIADNE_TVISION` as decided in row 5. The wasm / xterm.js build of the FTXUI backend is transfix/libcvc#710.

**Net:** two backends earn a place — **FTXUI as the portable, hermetic, wasm-capable default**, and **tvision as the native desktop-metaphor option** behind a capability flag. notcurses stays off the roadmap. Design consequence for P0: the `Backend` interface must support both a framework that owns the loop (`owns_loop=true`, the framework calls `render()`) and a primitive renderer the core drives (`owns_loop=false`, like the ImGui path). That `owns_loop` + `root_rect()` seam is the one contract expensive to retrofit — lock it in P0 even though the terminal backend itself is deferred.

### 16.5 Open decisions (scope calls) + risk register

The core/`Backend` split is justified **regardless** of whether a terminal backend ever ships — it
keeps the loader context-agnostic and is the cheapest moment to do it. What still needs a call is
**how far to go**. ⚑ marks the ones that carried a scope/cost or legal/toolchain dependency.

> **Decided (2026-09-25, project lead).** **Both terminal backends are v1 goals — FTXUI *and*
> tvision**, not FTXUI-only and not a reserved-seam-only. So: the `Backend` seam is built now (the
> §16.1 refactor — **done**), and the terminal backends are a committed v1 workstream, not deferred.
> This *activated* three follow-ons, now resolved or in-scope: **(FTXUI C++20 floor) — settled:**
> libcvc **already floors at C++20** (`CMakeLists.txt`: default 20, `std::format` etc.), so FTXUI is
> unblocked; the floor is now made *firm* (a sub-20 `CMAKE_CXX_STANDARD` override is raised to 20 with
> a warning, not honored) — "fully C++20" is committed. **(tvision licensing) — accepted for now:**
> proceed with tvision; if the Borland derivative-works cloud becomes a real legal problem, **feature-
> flag it out** (`CVC_ARIADNE_TVISION` off → the backend is simply not built; `.ari` docs are
> unaffected — they just lose that one terminal renderer). Legal sign-off is still worth getting before
> shipping it broadly, but it does not gate development. **(ncursesw+terminfo closure)** stays in-scope
> packaging work (the hermetic X11/GL recipes are the precedent). Rows 1/5 and the floor row reflect this.

| # | Decision | Resolution | ⚑ |
|---|---|---|---|
| 1 | Is a pure-terminal backend a **v1 deliverable** or a **reserved seam**? | **DECIDED: a v1 deliverable.** Build the `Backend` seam now (`owns_loop`+`root_rect()`+`capabilities()` — done in §16.1) *and* ship real terminal backends in v1 (FTXUI + tvision, row 5). The recipe + wasm + CI scope for FTXUI, and the native ncursesw/terminfo + legal work for tvision, are committed v1 workstreams. | ⚑→ set |
| 2 | How are **GL-only features** surfaced to authors? | Per-widget **implicit `requires:`** (auto-derived, graceful degrade) **+** optional whole-doc `requires:` for fail-fast **+** an `ari lint` that flags px-absolute layout / `view_embed` / shaders as non-portable. An unmarked `shader_canvas` **degrades-and-omits** (shows `fallback:` if present, else the layout closes the gap + a one-time log). | |
| 3 | Is a portable **input model** (`drain_input`) P0 or deferred? | Define `capabilities().mouse/keyboard` + a `drain_input()` **seam** in P0, but keep the ImGui backend's existing VTK-routed input. A portable pointer/key event model lands with the first TUI backend. | |
| 4 | Where does the **`cvc::state` read/seed/commit** logic live once lifted out of `ImGuiBinding.cpp`? | A **free-function set in `cvc::ariadne::detail`** the `Runtime` calls, returning `EditResult{changed,committed,value}`; the backend only reports the commit edge, the core owns write-back. **Audit every ui:: commit policy during the lift** (discrete-immediate vs deactivate-after-edit vs text-entry; `color_edit3` multi-field) so semantics don't silently change. | ⚑ (sharpest refactor risk) |
| 5 | Pursue **tvision** at all? | **DECIDED: yes, in v1**, for the native windowed-desktop terminal feel (movable/overlapping windows, pull-down menus, dialogs) realizing Ariadne's default `free` metaphor, with `TApplication` owning the root as VTK owns the GL context. **Licensing accepted for now** — proceed; if the Borland derivative-works cloud becomes a real problem, **feature-flag it out** (`CVC_ARIADNE_TVISION` off; `.ari` docs unaffected). Legal sign-off worth getting before broad shipping but does not gate dev. Still needs a hermetic ncursesw+terminfo closure. FTXUI stays the portable/wasm default; tvision is the native-desktop option behind a capability flag. | ⚑→ set |
| 6 | Add the **`shader://`** convenience scheme now? | **Defer.** Ship GLSL sourcing with inline / `file://` / `pkg://` / `state://`. The `state://` **live-hot-reload** path is the valuable one (edit GLSL in a text widget, reload on the commit boundary); `#include` expansion + shader cache (`shader://`) only if needed. | |
| 7 | Does **reconcile + intent-drain survive a framework-owned loop**? | **PROVEN with the interactive FTXUI backend** (2026-10-18): `FtxuiBackend::run` drives FTXUI through `ftxui::Loop::RunOnce`, feeds each input to a walk that only reports edits, and calls `AppRuntime::drain()` between iterations on the host thread, so intents never run mid-walk. tvision inherits the same shape. | ✓ |
| — | **FTXUI C++ standard floor** | **RESOLVED — already satisfied.** libcvc floors at **C++20** already (`CMakeLists.txt` defaults `CMAKE_CXX_STANDARD` to 20 for `std::format` etc.; the earlier "core is C++17" note was wrong). FTXUI's C++20 requirement is met with no floor change. The floor is now made **firm**: a sub-20 override is raised to 20 with a warning. | ✓ |

**Risk register (carried, not blocking the scope):**
- **Loop-ownership retrofit** — if the P0 `Backend` bakes in only the host-pumped model (`owns_loop=false`), a framework-owned loop won't fit later without reworking the `Runtime` control surface. *Mitigation: the `owns_loop`+`root_rect()` seam is mandatory in the P0 refactor (decision #1).*
- **State/draw un-entanglement** — lifting the `cvc::state` half out of the ui:: helpers while leaving only value-in/value-out draw in the backend is the most error-prone part of the move; a botched split silently changes write-back/commit policy (e.g. a slider committing every frame instead of on deactivate). *Mitigation: decision #4's audit + a golden-value test on the demo before/after.*
- **"Agnostic" in name only** — GLSL, `view_embed`/render-to-texture, and pixel-precise absolute layout are GL-only; authors who lean on them produce effectively GL-only `.ari` despite the promise. *Mitigation: the `ari lint` non-portability report (decision #2).*
- **Degradation multiplies the tested surface** — every `.ari` doc effectively has a GL rendering and a degraded TUI rendering; silent degradation can mask authoring bugs. *Mitigation: the lint/preflight must **report** what degraded, not degrade silently.*
- **Shader footguns** — the VTK replacement **consumes** the `//VTK::` anchor and wasm reserves texture units 0–5 / leaves `tcoord` undeclared (memories `cvcgl-shader-replacement-consumes-anchor`, `cvcgl-wasm-shader-tcoord-undeclared`, `cvcgl-wasm-custom-shader-texture-units`); the first-class `shaders:` loader must encode these as automatic guards (§16.3).
- **tvision licensing + terminfo closure** — treating tvision as "MIT" on the magiblot header alone would be a mistake; and a hermetic ncursesw+terminfo closure across the glibc-2.35/2.39 + macOS + Windows + BSD fleet is non-trivial. *Mitigation: both gated behind decision #5's sign-off.*

### 16.6 Headless GL rendering — the ImGui/VTK backend in a terminal (EGL → FBO → Sixel/Kitty)

The one thing the ImGui/VTK backend can't do that the terminal backends can is run **without a display**:
its rendering needs a GL context and a window, so it can't be golden-image-tested in CI and can't run over
a bare SSH session. There is a clean path out — render on the GPU headless and rasterize the frames into the
terminal — and it doubles as both a **test harness** and a **product mode**. Worth scoping now because most
of the machinery already exists.

**What we already have.** `cvc::gl::SceneRenderer` renders **offscreen** by default (`offscreen=true`, no
display) and hands back the framebuffer: `frameRGB()` (raw RGB) and `writePNG()`. The `ImGuiOverlay` draws
*inside* VTK's `RenderEvent` framebuffer, so an offscreen capture already includes the ImGui UI (the wasm
demos rely on exactly this). And the VTK in our deps ships **`vtkEGLRenderWindow`** (+ the vtkglad EGL
loader) — an **EGL** context binds a hardware GL context directly to the GPU with **no X11/GLX**, which also
sidesteps the headless-GLX driver-mismatch trap ([[headless-vtk-render-mesa-glx]]). So the missing piece is
only the last hop: pixels → terminal.

**The pipeline.**
1. **EGL headless context** — a `vtkEGLRenderWindow` (device-selectable on multi-GPU; software EGL / OSMesa
   as the no-GPU CI fallback) instead of the onscreen `vtkRenderWindow`. No display server needed.
2. **Render to an FBO** — the existing offscreen path; the scene *and* the ImGui overlay land in one buffer.
3. **Readback** — `frameRGB()` today (a `glReadPixels`); a PBO double-buffer for the interactive mode so the
   read doesn't stall the pipeline.
4. **Terminal rasterizer** — downscale the RGB frame to the terminal's cell grid and emit it, picking the
   best surface the terminal actually supports (a fidelity ladder, detected at startup):
   - **Kitty graphics protocol** — the highest fidelity (true pixels; kitty, wezterm, ghostty).
   - **Sixel** — broad pixel support (xterm, mlterm, foot, wezterm, mintty).
   - **Half-block ANSI** — `▀` with a 24-bit fg (top pixel) + bg (bottom pixel) = **2 pixels per cell** in
     any truecolor terminal; the universal good-enough default. (Quarter-block / braille push density
     further at the cost of colour.)
   - **ASCII luminance ramp** — a last resort for a monochrome/legacy terminal.
   The core produces RGB; the rasterizer is a small, testable pure function (RGB buffer → escape-sequence
   bytes) with one implementation per tier.

**Two payoffs, and they're distinct from §16.4.** The FTXUI/tvision backends draw terminal **widgets** — a
*text UI*, no GPU, the real §16 "arbitrary UI handler" story. This is the opposite: it renders the **actual
GL pixels** (the 3D scene + the ImGui overlay, unchanged) and mirrors them into the terminal. Two
complementary terminal experiences — a native *text UI* vs a *pixel mirror* of the real renderer.
- **(a) Headless test harness (near-term, high value).** Render the ImGui/VTK backend through EGL offscreen,
  capture `frameRGB()`, and assert on pixels / compare against a golden image. This is what closes the gap
  noted with the Ariadne tests — backend RENDERING becomes CI-testable (EGL software-fallback on a
  runner without a GPU), instead of only compile-checked + seam-harnessed. It needs *no* terminal
  rasterizer at all — just EGL + readback + an image-diff — so it lands first.
- **(b) Product mode: "cvcGL in a terminal" — superseded (2026-10-19).** The plan was to mirror the
  real renderer's pixels (the 3D scene + the Ariadne ImGui UI as Sixel/Kitty graphics) into a terminal.
  What shipped instead is better for a terminal: `arigl --terminal` renders only the SCENE offscreen
  and draws it behind native terminal widgets (FTXUI or tvision), so text stays text and input is the
  terminal's own. The pixel mirror is dropped; Sixel/Kitty remain as a sharper way to draw that scene.

**Honest caveats.** Readback is a GPU→CPU stall — fine for a test capture, needs PBO async + a frame cap for
interactive use. Sixel/Kitty bandwidth and terminal latency bound the frame rate (a few fps over SSH is
realistic, not 60). EGL device selection matters on multi-GPU boxes, and CI needs a software-EGL/OSMesa
build for GPU-less runners. Colour fidelity drops per tier (Kitty ≫ Sixel ≫ half-block ≫ ASCII). This is a
*presentation* of the ImGui/VTK backend, not a new backend — no `.ari` or backend-interface change; it slots
in beside the native-window and wasm surfaces as a third way to present the same rendered frames.

> **Status (2026-10-18): a scene in the terminal is built, as a cvcGL extension of the terminal backends.**
> `cvc::gl::ariadne::TerminalScene` renders the document's SCENE offscreen (X / EGL / OSMesa) and the half-block
> rasterizer (tier 3 below) draws it as the terminal backend's background, with the widgets drawn natively over it by
> FTXUI or tvision, rather than mirroring the ImGui overlay's pixels. Background drags / the wheel steer the camera.
> Hosts: `arigl --terminal` (the GL runtime) and the `ariadne_terminal` example; test:
> `cvcgl_terminal_scene`.
>
> **Status (2026-10-19): Kitty and Sixel are built (phasing step 3).** `FtxuiBackend` probes the terminal before FTXUI
> takes it (kitty query, `CSI 16 t`, DA1; `TIOCGWINSZ` for the cell's pixels) and `Options::image_color` `Auto` picks
> Kitty, else Sixel, else half-blocks. Kitty images are sent once, out of band, and shown through Unicode placeholder
> cells, so windows hide them cell-exactly and FTXUI's full repaint redraws them; Sixel bitmaps are re-sent after each
> draw, clipped to the cells nothing covers. Both serve `draw_image` and the background, so `TerminalScene` renders at
> the cells' real pixels. The encoders are pure functions (`term_graphics.h`, `ariadne_term_graphics_test`). Remaining:
> tmux passthrough, Windows / wasm detection (`Auto` stays half-blocks there), and the tvision desktop, which keeps
> half-blocks because tvision owns the output.

**Phasing.** (1) EGL offscreen + `frameRGB` **golden-image test harness** for the ImGui/VTK backend (v1.x —
the testability win). (2) The half-block-ANSI rasterizer (a pure RGB→bytes function + tests — no GPU needed
to test *it*). (3) Sixel, then Kitty. (4) Interactive input + the `cvcgl --terminal` product mode.

## 17. Unicode / UTF-8 text (libcvc + pycvc) — a v1 deliverable

> **v0.16 — the text-encoding gap.** Ariadne can *pass* UTF-8 through today (the FTXUI backend
> already draws box-drawing glyphs, and `std::string` carries multi-byte bytes fine), but libcvc has
> **no defined text-encoding contract and no display-width awareness**, and the reference ImGui
> backend ships an **ASCII-only font**. So "café", "Straße", CJK, or an emoji in a label or a
> state-bound value renders wrong or not at all — and it renders wrong *differently* on each backend.
> To show Unicode correctly **regardless of UI backend**, this has to be sorted at the libcvc/pycvc
> level, not per-backend. Scoping it here as a committed v1 workstream.

### 17.1 The problem (grounded in the current code)

- **No encoding contract.** `cvc::state` values, and every Ariadne string field (`label`, `bind`,
  `title`, combo `options`, …), are `std::string`/`const char*` with no stated encoding. In practice
  they carry whatever bytes the caller put in; nothing says "these are UTF-8."
- **Byte-based width is wrong for non-ASCII.** Any layout/measure/truncate/pad/align that reaches for
  `.size()` or `strlen` counts **bytes**, not display columns: `é` is 2 bytes/1 column, a CJK ideograph
  is 3 bytes/**2** columns, an emoji is 4 bytes/2 columns, a combining mark is bytes/**0** columns. §3.0.3
  sizing, any ellipsis truncation, and a terminal backend's column math all break on multi-byte text.
  libcvc today has **no `wcwidth`/codepoint/UTF-8 utility at all** (verified: the only "unicode" hits are
  stb_image's Windows-filename helper and a Clipboard comment).
- **The ImGui reference backend is ASCII-only.** `ImGuiOverlay` builds the font with
  `io.Fonts->AddFontDefaultVector()` (the stock proggy default) — no glyph ranges beyond Basic Latin and
  no CJK/emoji/extended-Latin glyphs. Even a correctly-encoded UTF-8 value renders as `?`/boxes there.
- **pycvc is implicitly UTF-8, undocumented.** The bindings use SWIG's default `std::string` typemap,
  which on Python 3 encodes/decodes UTF-8 (`str` ⇄ UTF-8 bytes) — so Python→libcvc *probably* round-trips
  today, but it is unverified, unstated, and a non-UTF-8-decodable byte string coming back from C++ would
  raise a `UnicodeDecodeError` at the boundary.

### 17.2 The contract: UTF-8 everywhere

**Every text `std::string` crossing a libcvc or pycvc boundary is UTF-8.** State values, Ariadne fields,
labels, `state_exec` string atoms, log messages, file paths where the OS allows it. This is the single
invariant the whole stack (and every UI backend) can rely on. Documented as a libcvc-wide contract, not
an Ariadne-only one — VolRover3, grl-snam, and the CLI all share `cvc::state`. `char32_t`/`std::u32string`
appear only *inside* algorithms that need codepoints (width, editing); they are never a public boundary
type. (Windows `wchar_t`/UTF-16 stays confined to the Win32 shims — Clipboard, file APIs — converting at
the edge, as the stb/Clipboard code already hints.)

### 17.3 The core utility: `cvc::text` (codepoints + display width)

A small, dependency-light module in libcvc core — the one place the byte-vs-column truth lives, shared by
every backend and by pycvc:
- **decode/iterate**: UTF-8 → codepoints (a forward iterator; malformed bytes → U+FFFD, never a crash).
- **display width**: `display_width(std::string_view)` and `codepoint_width(char32_t)` — an East-Asian-Width
  + combining-mark `wcwidth`-style table (0 for combining/zero-width, 2 for wide/fullwidth/most emoji, 1
  otherwise). This is what §3.0.3 sizing, truncation, and terminal column math call instead of `.size()`.
- **safe truncate/pad**: `truncate_to_width`, `pad_to_width` on column boundaries (never mid-codepoint).
- **codepoint edit ops**: prev/next codepoint boundary, for cursor movement and backspace (§17.5).
Ship the width table as generated data (from Unicode UCD EastAsianWidth + a combining set); a version bump
is a data refresh, not code. No ICU dependency for v1 — the table covers width; full normalization/casing/
BiDi is explicitly out of scope for v1 (a later, ICU- or utf8proc-backed phase if a demo needs it).

*Done with CV9a (docs/roadmap/ARIADNE_CANVAS.md 13.3, 2026-12-20).* The tables are generated from
Unicode 17 by `tools/unicode/gen_text_tables.pl` into `src/cvc/core/text_tables.inc`. `cvc::text` also
splits grapheme clusters (UAX #29) with `next_grapheme` and `prev_grapheme`, measures them with
`grapheme_width`, and turns malformed bytes into U+FFFD with `to_valid_utf8`. `display_width` and
`truncate_to_width` now count and cut by cluster. Still no ICU: a cluster's width is its code points'
sum, except an emoji sequence, which is 2.

### 17.4 Backend responsibilities (the §16.2 width contract)

The core guarantees UTF-8 in and a display-width function; each backend renders it:
- **ImGui/VTK (reference):** load a font that actually covers the ranges — bundle a broad-coverage TTF
  (e.g. a Noto/DejaVu subset) and pass `GetGlyphRangesDefault` + the ranges the app declares (Latin-1,
  CJK, symbols), or enable ImGui's dynamic glyph loading. This is the concrete fix for the ASCII-only
  `AddFontDefaultVector()` gap; ImGui then measures width via the font (which agrees with `cvc::text`
  for layout the core does itself). An `.ari`/app hook to declare needed glyph ranges (so a CJK app pays
  for CJK, an ASCII app does not).
- **FTXUI / terminal:** FTXUI already measures glyph width internally and the terminal renders UTF-8 via
  the emulator + its own `wcwidth`; the core's `display_width` must **agree** with them so Ariadne's
  layout math and the backend's rasterization don't disagree by a column (the classic "CJK misaligns the
  border" bug). tvision (ncursesw) likewise renders wide chars — the ncurses recipe already builds the
  wide (`libncursesw`) variant, so the dep is in place.
- **Capability:** add `Capabilities::unicode` (and, later, a per-backend "supports emoji/wide" nuance) so
  a doc/author can know whether a glyph will show; a backend that can't render a codepoint shows a
  tofu/`?` rather than misaligning.

### 17.5 Text editing (codepoint-aware)

When Ariadne grows an editable text field (and for the FTXUI/tvision interactive backends), cursor
movement, backspace/delete, and selection must step by **codepoint (grapheme, ideally) not byte**, and the
in-progress edit buffer stays valid UTF-8 at every commit boundary. The `cvc::text` boundary ops (§17.3)
are what the widget/backends use; the commit protocol (§16.1 `EditResult`) is unchanged — it already
carries a `std::string` value, now contractually UTF-8. Copy/cut/paste in an editable field goes through
the clipboard (§17.8).

### 17.6 pycvc — ✅ LANDED

- **Encoding boundary — AUDITED.** pycvc wraps `std::string` with the stock `std_string.i` (no custom
  config). Verified on Python 3.12 with a SWIG-4.2 module mirroring pycvc's setup: `str → std::string →
  str` round-trips UTF-8 in **both** directions (café, 日本語, 😀, Straße, Ω≈ç√ all survive). The
  open policy question is **answered by the toolkit**: a C++ `std::string` that is *not* valid UTF-8
  comes back to Python via **`surrogateescape`** (bytes `FF FE 80` → `'\udcff\udcfe\udc80'`) — lossless,
  round-trippable, and it **never raises** at the boundary. So no custom typemap is needed; document
  that pycvc strings are UTF-8 and non-UTF-8 C++ values surface as surrogate-escaped `str`.
- **`cvc::text` EXPOSED.** `bindings/pycvc/pycvc_text.i` (%included by `pycvc.i`) wraps
  `text_display_width` / `text_codepoint_width` / `text_codepoint_count` / `text_is_valid_utf8` /
  `text_truncate_to_width` / `text_pad_to_width`, taking/returning ordinary `str`, so pycvc UIs
  (VolRover3 panels, a pycvc-driven Ariadne) do column math in display columns — not bytes, and not
  Python `len()` which counts codepoints (still wrong for CJK/emoji). Verified from Python against the
  real utility (`display_width('日本語')==6`, `pad_to_width('hi',5)=='hi   '`, `truncate_to_width('日本語',3)`
  keeps the wide glyph whole). The CMake `cvc_swig_interface_deps` scan picks the new `.i` up automatically.

### 17.7 Scope + phasing

A cross-cutting v1 workstream, sequenced so each phase is independently useful:
1. **Contract + `cvc::text`** — declare UTF-8 everywhere; land the codepoint/width utility + tests
   (the enabling layer everything else builds on). **✅ LANDED** — `inc/cvc/core/text.h` +
   `src/cvc/core/text.cpp` in libcvc core (namespace `cvc::text`): `decode`/`encode` (malformed →
   U+FFFD, never crashes), `codepoint_width`/`display_width` (wcwidth-style: 0 combining/zero-width/
   control, 2 East-Asian-wide + emoji, 1 otherwise), `codepoint_count`, `is_valid_utf8`,
   `prev`/`next_codepoint` boundaries, `truncate_to_width` (never splits a wide glyph) and
   `pad_to_width` (display-width-aware). Gtest `text_test` (11 cases) passes. The width table is a
   curated range set for now; generating it from the Unicode UCD (§17.3) is a later data refresh
   (done with CV9a, §17.3).
2. **ImGui font coverage** — replace `AddFontDefaultVector()` with a range-covering font + a glyph-range
   declaration hook (the visible fix for the reference backend). **✅ LANDED** — `ImGuiOverlay` now
   resolves a covering font when it builds its context (`load_ui_font`): `setUiFontMemory()` (wasm /
   embedded) → `setUiFontPath()` → `$CVC_UI_FONT` → a search of common system fonts (DejaVu / Noto /
   Arial Unicode / …) → the ASCII vector face as a logged fallback. ImGui 1.92 bakes glyphs on demand,
   so a loaded covering font needs no glyph-range wrangling. Verified: the old default lacks Cyrillic /
   Greek (`IsGlyphInFont` = 0); DejaVu carries them (= 1). CJK still needs a larger font, supplied
   the same way (`setUiFont*`). **Emoji and the bundled fonts ✅ LANDED** (for nicotina's feed on
   the web page): cvcGL bundles DejaVu Sans Mono and Twemoji Mozilla (`src/cvcGL/fonts`, installed
   to `share/libcvc/fonts`, embedded at `/usr/share/libcvc/fonts` in the browser hosts). DejaVu
   Sans Mono is the UI font where no other resolves (the browser), and under any UI font it supplies
   the symbols the font lacks (`↩ ⇄ ♥`). Emoji draw in colour where cvcGL compiles imgui's FreeType
   loader, which the cvcpkg imgui-w32 package ships as source along with a 32-bit `ImWchar` (a
   16-bit one can't hold a character past U+FFFF; the change in ABI is why it is a package of its
   own, not a revision of imgui). ImGui then rasterises all its text with FreeType;
   `setUiFontFallbacks(false)` keeps stb_truetype and the UI font alone (the golden-image test).
   ImGui doesn't shape text, so a ZWJ sequence (a family, a profession), a flag (two regional
   indicators) or a skin tone shows as its parts.
3. **Layout uses display-width** — route §3.0.3 sizing / truncation / the terminal column math through
   `cvc::text::display_width`. **✅ LANDED.** A codebase-wide audit found the UI/backend text paths are
   **already display-correct by delegation**: the ImGui reference backend measures per-glyph via the
   font (phase 2), and the FTXUI terminal backend both auto-sizes each Element and clips its column
   budget with FTXUI's own wcwidth-style `string_width` — so the Ariadne backends need no change. The
   only genuine byte-based text-layout sites were two `%-Ns` printf column-paddings; both now route
   through `cvc::text::pad_to_width` (the L-system `--stats` "by symbol" table, whose symbol names can
   be multibyte, is the demonstration — a wide `枝` symbol that mis-aligned under `%-10s` now lines up).
   The rule going forward: **any NEW manual measure/truncate/pad/align of text uses `cvc::text`**, never
   `.size()`/`%-Ns`; toolkit-drawn text (ImGui/FTXUI) stays delegated.
4. **Codepoint-aware editing** — when editable text lands (§17.5).
5. **pycvc** — verify/document the typemap; expose the width API (§17.6). **✅ LANDED** — the
   `std::string`↔`str` boundary is UTF-8 both ways with `surrogateescape` for non-UTF-8 C++ values
   (audited, SWIG 4.2 default); `pycvc_text.i` exposes the `cvc::text` width API to Python. §17 is now
   complete through phase 5; the only deferred items are text EDITING (§17.5, lands with editable
   widgets) and UCD-generated width tables (§17.3, a data refresh; done with CV9a).

**Open decisions:** (a) v1 width-only (no normalization/BiDi) vs. pulling in utf8proc/ICU now — recommend
width-only for v1, ICU-class work deferred until a demo needs Arabic/Indic shaping; (b) which font to
bundle for ImGui and how large a default glyph set (size vs. coverage) — recommend a DejaVu/Noto subset
with Latin-1 + symbols by default and CJK opt-in; (c) grapheme-cluster vs. codepoint granularity for
editing — recommend codepoint for v1, grapheme a later refinement.

### 17.8 Clipboard — copy / cut / paste

Editable text (§17.5) needs copy/cut/paste, and that needs a clipboard. Two layers, because the
context-agnostic core cannot assume a system clipboard exists (headless, wasm, a bare terminal), and
because clipboards are the messiest cross-platform surface there is:

**(1) The internal clipboard — core, always works.** A process-local UTF-8 text buffer in the
backend-neutral core (`cvc::ariadne`), the source of truth for cut/copy/paste. It is what §17.5's edit
ops read and write; it works identically on every backend, with no OS/browser access at all. It holds
**UTF-8 text** (§17.2), set/replaced atomically; codepoint-aware slicing (§17.3) is the caller's job. A
tiny API: `set(text)`, `get() -> text`, `clear()`. It lives above the reconcile boundary like the intent
buffer (§7.2) — an edit's cut/copy writes it between frames, a paste reads it, all off the render walk.
(Whether it also mirrors into a `cvc::state` node — so a script or a replicated peer can observe/seed the
clipboard — is an open question below; default is a plain in-process buffer.)

**(2) The system / browser clipboard — a Backend capability, best-effort.** When the active backend can
reach the real clipboard, the internal clipboard **syncs through it**: a copy/cut pushes to the system
clipboard too, and a paste prefers the system clipboard when it can read one synchronously, falling back
to the internal buffer otherwise. This is a `Backend` capability (§16.1), not core:
- `Capabilities::clipboard` gains sub-bits — `can_copy_system`, `can_paste_system` — because the two
  halves are asymmetric on almost every platform (see below). The core greys out / no-ops the half a
  backend lacks rather than lying (mirroring the existing `clipboard::canCopy/canPaste`).
- `Backend::push_clipboard(text)` — best-effort copy to the system clipboard; returns whether it took.
- `Backend::pull_clipboard() -> optional<text>` — a *synchronous* read, or `nullopt` when the platform
  can't read synchronously (then the core uses the internal buffer). Never blocks.

**The ImGui/VTK backend already has most of this.** `cvc::gl::clipboard` (`inc/cvc/gl/Clipboard.h`) is a
working system-clipboard layer — Win32 (Dear ImGui's built-in), X11 (selection owner + request round
trip), macOS NSPasteboard, wasm (`navigator.clipboard.writeText` for copy; paste via the page's real
paste events, since `readText()` is async/secure-context/gesture-gated). Phase-3-of-clipboard wiring is
just to expose it through the `Backend::push/pull_clipboard` seam and let the core internal clipboard sync
with it — not to rewrite it. It moves conceptually from "the thing ImGui uses" to "the ImGui/VTK
backend's clipboard bridge."

**Terminal backends.** FTXUI / tvision reach the clipboard through the terminal, which is copy-biased and
uneven: **OSC 52** lets an app *write* the clipboard through the terminal emulator (widely but not
universally supported, and often disabled for security); *reading* it back is rarely available. tvision
has its own clipboard plumbing (xsel/xclip/wl-clipboard shells on Linux, native on Windows — the recipe
already notes these). So a terminal backend typically reports `can_copy_system=true` (OSC 52 / tvision)
and `can_paste_system=false`, and the internal clipboard carries paste. The user's terminal "Paste"
(bracketed paste) still delivers text as normal input — that path is unaffected.

**Platform reality (the honest matrix), mostly inherited from `cvc::gl::clipboard`:**

| Backend / platform | copy → system | paste ← system | notes |
|---|---|---|---|
| ImGui/VTK · Windows | yes | yes | Dear ImGui's Win32 default |
| ImGui/VTK · X11 | yes | yes | selection dies with the app unless a clipboard manager takes it (X11's model) |
| ImGui/VTK · macOS | yes | yes | NSPasteboard |
| ImGui/VTK · wasm | yes (gesture-gated) | only via a page paste EVENT (async `readText` can't be synchronous) |
| FTXUI / tvision | usually (OSC 52 / tvision) | usually no | terminal-support-dependent; internal buffer carries paste |
| headless / no backend | internal only | internal only | the internal clipboard still works |

**Invariant:** cut/copy/paste **always works within the app** via the internal clipboard, regardless of
backend or platform; the system/browser bridge is an enhancement layered on top when the backend and
platform allow, never a prerequisite. Data is UTF-8 text for v1; richer formats (multiple MIME types, a
clipboard history ring) are out of scope.

**Open questions.** (a) Mirror the internal clipboard into a `cvc::state` node (observable/replicable,
and it would let a headless script prime a paste) vs. a plain in-process buffer — default plain, revisit
if replication wants it. (b) wasm paste ergonomics: the async/gesture-gated `readText()` means the
cleanest UX is to route the browser's native paste event into the internal clipboard (as
`cvc::gl::clipboard` already does), so Ctrl-V in a wasm Ariadne edit pulls from the last real page paste.
(c) OSC 52 is off by default in some terminals — surface `can_copy_system=false` honestly there rather
than silently dropping copies.

---

## 18. YAML-free Ariadne — a pure `state_exec` `.ari` dialect — *planned*

Today an `.ari` document is YAML (yaml-cpp → the Widget/Scene tree); without yaml-cpp the loader is a
stub (§15). But **`state_exec`'s parser and evaluator are core** (no optional dependency), so an `.ari`
can instead be written as a **pure s-expression `state_exec` program that BUILDS the tree** — a
dependency-free second front-end that produces the *same* Widget/Scene tree the YAML path does, so the
backend and everything downstream are unchanged.

**The dialect.** The document is a sequence of `state_exec` forms using a UI/scene intrinsic
vocabulary that mirrors the YAML structure one-for-one:

```lisp
(state-set "demo.n" 256)                         ; plain state, set before it is referenced
(window "Controls"
  (slider-int "Agents" :bind "demo.n" :lo 1 :hi 512)
  (combo "Belief" :bind "demo.belief" :options (list "shared" "grouped" "private"))
  (button "Reset" :on "reset"))
(scene
  (geometry-node "mesh" :source "file://blocks.off"
    :visible-when (= (state-get "demo.show") "1")))
```

Each `window`/`group`/`slider-int`/`geometry-node`/… is an intrinsic that appends a node to a
**document builder carried in the `intrinsics_context`** (the program's side effect *is* building the
tree); the s-expr loader binds those intrinsics, runs the program, and collects the built tree.

**"Code is data", answered.** Top-level forms evaluate **in order, sharing one environment and one
state tree** (a document is an implicit `begin`/sequence — no enclosing `begin` needed). So a
`(state-set "demo.n" 256)` executed *before* a `(window … :bind "demo.n" …)` seeds the very key the
window's bind and reactive expressions later reference — exactly the "set data outside a begin, then
reference it" pattern asked about. It works because there is no phase split: evaluation is sequential,
and a later form sees every earlier form's state, `defun`s, and `set`s.

**Every YAML block has an s-expr form** — and the s-expr form is *strictly more powerful*, because it
is a real language:

| YAML | s-expr |
|---|---|
| `windows:` / `menubar:` / `root:` | `(window …)` / `(menubar (menu …))` / top-level widget forms |
| `scene:` | `(scene (geometry-node …) (volume-node …) …)` |
| `units:` + `include:` | a `(defun make-labeled (label path) (slider-int label :bind path …))` and calls to it — units become **functions with real parameters**, `include` becomes a call |
| `visible_when:` / computed / `repeat:` | the predicate/count *is already* an s-expr; a field takes the form directly, and `repeat` is an ordinary `(for …)` / `(dotimes …)` emitting widgets |
| `init:` | just top-level forms — the whole document *is* the init lane |

**Format detection.** First non-whitespace `(` ⇒ parse as a `state_exec` program (yaml-free path);
otherwise YAML. Both dialects converge on the identical Widget/Scene tree, so `load_file`/`load_string`
pick the path transparently and a host never knows which was used.

**Payoff / why it is worth building.** (a) Ariadne runs with **zero third-party deps** (state_exec is
core) — critical for the minimal/embedded/wasm and self-host (Haiku) builds where yaml-cpp may be
absent. (b) The DSL and its expression language **unify** into one language — no impedance between
"the document" and "the code in the document". (c) Full computation in a document: functions, loops,
conditionals, locally-defined helpers, macro-like reuse — the YAML `units:`/`include:` layer is a weak
subset of `defun`/call.

**Design work.** Specify the UI/scene intrinsic vocabulary + the document-builder in the
`intrinsics_context` (the append target); the same **default-deny/limits sandbox** questions as §4/§7
apply if an s-expr `.ari` is untrusted (the builder intrinsics are a capability the host grants); the
YAML front-end stays the friendly, lintable, schema-validated (§15) surface, with the s-expr dialect as
the powerful, dependency-free one.

---

## 19. `state_exec` program modularity — `include` / `load` a program by URI — *planned*

`state_exec` programs (an `init:` lane, an action, and — with §18 — a whole `.ari` document) want to
reuse other programs. There is no URI-include today. Add the **exact §12 modularization model, lifted
to the `state_exec` layer**, so *any* state_exec consumer (not only Ariadne UI) gets modular programs,
reusing the §13 resolver, the §7.8.3 link "holes", the read-through-link reads, and `apply_chroot`.

Two forms, matching the user's two asks and mirroring `include:` vs `load:`:

**(a) `(include "uri")` — textual include (shared scope).** Resolve the URI through the §13 resolver
(file/state/http/…), parse its s-expressions, and **evaluate them in the CURRENT environment and
chroot, as if the included forms had textually replaced the `(include …)` form**. The included program's
`defun`s, `set`s, and state writes land in the *caller's* scope — a shared library of helpers/constants.
Resolved-URI **cycle guard + depth cap** (as §12.4). This is the state_exec analogue of `include:` (§12):
no fetch isolation, one scope. *(Whether it is a special form evaluated when reached, or a load-time
splice, is an open question — a special form is simpler and lets the URI be computed.)*

**(b) `(load "uri" :as sub :link { name target … })` — scoped load (own sub-tree + holes).** Resolve +
parse, then **evaluate the program chrooted to a sub-tree** (`apply_chroot` to `root_path + "." + sub`),
so its state lives under `…​.<sub>.*` and it **cannot name anything outside** (the default-deny chroot,
§7.8.2). Controlled up-chain reach is via **transparent link "holes"** the `:link` map wires at the
sub-tree boundary (`state::linkTo` + `setLinkWritable`, rw/ro) — the same holes §12's `link:` plants for
a mounted UI fragment, and reads follow them (the read-through-link work). So a loaded sub-program
manages its own subtree and reaches exactly the parent/shared keys it was granted, nothing else. This
is the state_exec analogue of `load:` + `link:`.

**Semantics summary:**

| form | scope | environment | state reach |
|---|---|---|---|
| `(include "uri")` | shared (inline) | the caller's env | the caller's chroot |
| `(load "uri" :as s :link …)` | isolated module | a fresh child env (stdlib only, like the read-lane) | its own `…​.<s>.*` subtree + the declared link holes |

**Why this composes cleanly.** It is the *same* three mechanisms already built for the UI layer —
the §13 resolver, `apply_chroot`, and transparent-link holes with read-through — just exposed as two
`state_exec` forms. So §18's s-expr `.ari` documents, `init:` lanes, and plain state_exec programs all
get file/state/http-served libraries and isolated sub-modules with one design, and an Ariadne
`load:`-ed *UI* fragment and a `(load …)`-ed *program* share one mental model.

**Open questions.** (a) `include`/`load` as special forms (URI computable, evaluated when reached) vs a
load-time pass — lean special form. (b) `load`'s child environment: fresh-stdlib (isolation, matches
the reactive engine) vs inheriting `global_env` — lean fresh + an explicit capability grant. (c) how
`:link` holes are spelled in the s-expr (a keyword-arg map name→target, `/`-absolute or
parent-relative, `ro`/`rw`) — reuse §12's `link:` grammar and its fail-closed/`/`-rejected rules. (d)
the return value of `include`/`load` (nil, or the last form's value) and interaction with the scheduler
(both run to completion within the caller's step/time budget, cycle/depth-guarded).

## 20. Activity components: what a document is running and downloading — *planned*

A document now does a great deal in the background:
- it downloads cities (the nav city documents fetch a 117 MB package), datasets, weights (FLEETS_AND_NIGHT_ROADMAP.md's `policy: trained` fetches `grl-snam-weights`), components and pictures by URL, guests' modules, and a scripting host's packages;
- it runs residents, actions, async calls and guests across its sub-documents (`load:` mounts) and its document group (threaded state_exec, Stage 1b).

What a user sees today is a `progress` key per dataset, and a program sees `ps`. Two shipped components should show all of it. They have the same shape: a tree of the document and its sub-documents, a row per item under each, a filter, and actions.

### 20.1 `processes`: the running DSL processes, by document

- **A row per process:**
  - pid and name (the program: `on_tick`, a button's action, a mount's `init:`);
  - its kind: init, action, resident, async call, child, guest;
  - status: running, waiting (on what: an async call, a message, a lock, the host's next frame), paused, ended;
  - steps and time, last frame and in all;
  - its priority.
- **Grouped by owner.** Under the document, then each `load:` mount (`includes.<as>`) as a subtree. A row's owner is the document or mount whose program started it. A group's header shows where it runs (the frame's thread or the pool) and its use of the per-frame budget (200000 steps, 0.1 s).
- **Guests** (WebAssembly modules, a scripting host's Python programs) appear under their owner with their gas (§8.5 to 8.7, G2).
- **Actions:** kill (the `kill` verb), pause and resume, inspect (the `inspect` verb's view).
- **What it needs:**
  - `ps` today returns pid, name, status, priority, uid and steps. It gains `owner` (the document or mount prefix), `kind`, `waiting_on`, `time_ms` and `parent`.
  - The runtime publishes a snapshot under `sys.activity.processes.*` (with each mount's under its own prefix) at most twice a second. It does so only while a viewer is subscribed, so a document with no panel open pays nothing.
  - **Scope:**
    - a document sees its own processes and its mounts', as `ps` does;
    - a mount sees only its own;
    - the host's view, behind a host grant (`activity: all`, as the network allowlist is granted), sees every document's.

### 20.2 `downloads`: what is being fetched, and for whom

- **A row per transfer:**
  - what: a dataset's name, a package (`cvcpkg://ORG/NAME@VERSION`), a URL or a file;
  - who asked: the document or sub-document, or the host;
  - status: queued, resolving, fetching, checking (sha256), unpacking, decoding, ready (and from where: the network, the cache, a local file), or error (with why);
  - bytes done and total, rate and time left;
  - finished transfers kept for a while (the last 50), then dropped.
- **Actions:** cancel, retry, show the error, clear the finished.
- **One registry per app** (`app.slot<T>()`; no singleton), which every path that fetches reports into:
  - the data store (`data:` blocks and `data-load`), which already tracks status, progress and bytes;
  - cvcpkg resolution and archive downloads, cache hits included;
  - `http(s)` URIs through the HTTP cache (imports, `image:` by URL, fetch);
  - large `http-get` / `http-request` bodies (past a size threshold);
  - weights (fleets' `policy: trained`), guests' modules, a scripting host's runtime package installs, and media files;
  - uploads (`http-upload`, L16), as rows of their own kind.
- **In state:** under `sys.downloads.*` (rows and totals), at the same low rate, only while a viewer is subscribed. The DSL gets `(downloads)` (the rows as dicts), `(download-cancel ID)` and `(download-retry ID)`. A document sees its own transfers and its mounts'; the host's view sees all.
- **The tray** (§5.22 in ARIADNE.md) gets a downloads icon: the count and overall progress while anything is in flight, a click opens the component.
- **In a browser** the page's fetches report progress through the fetch stream's reader, so the gallery shows the same rows.
- **On a relay** a server document's downloads are its operator's (arisrvx), never its clients'.

### 20.3 Phases

| Phase | What | Size |
|---|---|---|
| AC1 | `ps` with `owner`, `kind`, `waiting_on`, `time_ms`, `parent`; the subscribed `sys.activity.processes.*` snapshot; scoping, and the host grant. | M |
| AC2 | The `processes` component (the document → mounts tree, the columns, kill, pause, inspect), in ImGui and the terminal backends. Test: `ari test` on a document with two mounts, each row under its owner, a kill. | M |
| AC3 | The downloads registry (`app.slot`) and its reporters: the data store, cvcpkg, the HTTP cache; `sys.downloads.*`; the verbs. | M |
| AC4 | The `downloads` component and the tray icon. Test: `ari test` loading a `data:` entry from a local server, its row through each status, a cancel, a retry. | M |
| AC5 | The other reporters (weights, guests' modules, package installs, media, uploads) and the browser's fetches. | M |

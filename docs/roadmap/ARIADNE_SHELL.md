# Ariadne shell: one document that hosts other documents

*Draft design, 2026-11-22, with the decisions of 2026-11-23 in section 6. SH0, SH1, SH2, SH4, SH8
and SH11 are built (their "As built" notes below); the rest is not. The section numbers in
[ARIADNE.md](../ARIADNE.md) are cited as §N.*

## 1. Goal

A standard entry document, `cvc://components/shell.ari`, that runs other `.ari` documents as
applications:

- it lists a catalog of applications (first, the examples' `gallery.json`) in its main menu, each
  with its name and its icon, loads one only when the user picks it, runs several at once, and
  closes them to free their memory and compute until they are picked again. It replaces arigl's
  gallery mode, and later the browser gallery;
- it opens any other document too, local or from the network, as a browser opens any page:
  sandboxed by default, with settings that narrow what it accepts (4.12, 4.13);
- they share its menu bar, tray and notification bell;
- each application's scene is drawn either in a window of its own (a viewport) or in the main
  view, chosen per application and switchable while it runs; one application at a time, the
  *front* application, may have the main view;
- an application that asks may take over what only the outermost document gets today (keys,
  the pointer, signals) and add to the shell (its menus, tray, right-click menus and Settings
  window), and may even change the shell's settings, but only what the shell grants it;
- a Processes window lists the DSL processes running in the shell and in each application;
- a link to an `.ari` document, clicked in an application such as nicotina's feed, opens that
  document from the network as an application of its own, once the user has seen what it is and
  what it asks for (4.12).

The first user is one arigl window that can open every libcvc example document. The goal beyond
it is 4.12's golden: applications that travel as links in posts.

**The design follows three rules.**

- **A document runs the same mounted as it does on its own.** Under its mount's sub-prefix (§7.3)
  it finds the keys it would find at its own prefix: its scene's nodes at
  `graphics.root.children.<node>`, its camera at `viewers.main.camera`, and its own state. Most
  of the gaps in section 3 are places where that is not true today.
- **A mounted document gets nothing beyond its own scope unless it asks and the document that
  loads it grants it.** That is how `link:` holes and `functions:` work today (§7.4, §6.6), and
  4.5 extends it to input, signals and the shell's UI.
- **The shell runs in every host:** arigl, `ari`'s terminal backends (FTXUI and tvision) and the
  browser. A feature that needs GL degrades there, or is refused by name, and never stops the shell
  from starting: an application with a scene is refused on a host without `gl.scene`, naming it
  (4.2), unless it lists `gl.scene` as optional and opens without its scene (SH15), and the main
  window shows what the host can draw (4.14). The hosts' capabilities are the
  `requires:` tokens `(has? ...)` answers and `ari info` lists (§5.7); the shell checks them, not
  the host's name.

## 2. What exists

| Piece | Where | What it gives the shell |
|---|---|---|
| `load:`, isolated mounts | §6.3, §7.3, §7.4; `expand_load` in [loader.cpp](../../src/cvc/ariadne/loader.cpp) | A document under `includes.<as>`, default-deny state, `link:` holes, granted functions, its own `init:` and `on_tick:` |
| Loaded documents as applications | §5.25, transfix/libcvc#1241 | A mount with its own `menubar:` is one menu of the outer bar, with Restart and Quit; Windows > Applications ticks it on and off; its tray icons join the outer tray |
| One notification feed per app | §5.24, `cvc/core/notify.h` | Every mount posts to the feed the outer bell shows, named by its `meta.name` |
| `repeat:` on a `load:` | §5.25 | Mount instances counted each frame, but all of one URI |
| arigl's gallery mode | §9, [src/arigl/gallery.h](../../src/arigl/gallery.h), `AppRuntime::set_host_menus` | A Demos menu over a JSON catalog. Picking a document *replaces* the running one: `load()` clears the last scene first |
| Scenes of their own | §5.18, `realize_scenes` in [AriRuntime.cpp](../../src/cvcGL/ariadne/AriRuntime.cpp) | One SceneGraph per `scenes:` entry at `<prefix>.scenes.<id>`, with its own hidden viewport and physics key; viewports mirror it |
| `(ps)`, `(inspect)`, `(kill)` | [STATE_EXEC_DEVELOPER_GUIDE.md](../STATE_EXEC_DEVELOPER_GUIDE.md), `intrinsic_ps` | The scheduler's process rows |
| Quit by scope | `Runtime::Impl::quit_app` in [ariadne.cpp](../../src/cvc/ariadne/ariadne.cpp) | The Runtime already knows each action's scope (`live_actions_`) and each mount's tick |
| `requires:` and `(has? ...)` | §5.7, [requires.h](../../inc/cvc/ariadne/requires.h) | A document lists what it needs, each entry required or `optional: true`, and checks at run time with `(has? NAME)` |
| `link:` holes, `needs:` | §7.4 | Read-only or read-write access to a parent's subtree, granted per name, torn down and planted again at every reconcile |
| The `settings:` widget | §4, `settings_emit.h` | One widget edits every key under one or more state subtrees, each key's editor chosen from its metadata |

## 3. Gaps

1. **`load:` is fixed when the document is parsed.** Its URI is a literal string, and the loader
   expands it before the document runs. There is no way to mount a document at run time, and no
   way to start one quit. A shell that listed every demo as a `load:` would load all of them at
   start and run every `init:`.
2. **A loaded document loses its scene.** `parse_document` (loader.cpp), which parses a mounted
   fragment, reads only `menubar:`, `windows:`, `overlays:` and `root:`. A document's `scene:`,
   `scenes:`, `data:`, `assets:` and `keys:` are read for the outermost document alone
   (`r.scene = parse_scene(...)` in the top-level load). A fragment's are dropped without a
   warning. §11 lists this as "sub-scene mounting not yet parsed". Most example documents are
   scenes, so mounted they show only their windows.
3. **A loaded document gets no input, no signals and no command line.** Its `on_key:`,
   `on_pointer:`, `on_signal:` and `args:` are ignored with a warning (§6.3), and its `keys:` is
   not read. The reason holds for input: a module that saw every key could read what is typed
   into the parent's fields. But there is no way for a parent to hand any of it over, even to a
   document it trusts.
4. **A loaded document cannot add to its parent.** It has its own menu in the bar and its tray
   icons join the tray (§5.25), and that is all. It cannot put an item in the parent's File
   menu, a page in its Settings window, or an item in a right-click menu, and it cannot change
   the parent's settings except through a `link:` hole the parent wrote for it by name. Ariadne
   had no right-click menus at all: ImGui's were used only inside two native widgets (the text
   view's Copy, the transfer function editor). Text has had one since transfix/libcvc#1476
   (Cut, Copy, Paste, ARIADNE.md §5.28), and SH8 lets a document add its own (§5.30).
5. **One main view, one world clock.** An `AriRuntime` has one main view and one `SceneAdapter`,
   and `AppRuntime::load()` clears the last document's scene before realizing the next. A scene's
   world follows `cvc::app::world_clock()`, one per app (`AppRuntime::restart_world` resets it).
6. **A `(ps)` row does not say whose process it is.** It holds `pid`, `name`, `status`,
   `priority`, `uid` and `steps`. Nothing in it names the document or mount the process runs
   for, though the Runtime knows each action's scope.
7. **Views are drawn under the UI, `volren` only in the main view, and volumes barely restyle**
   (§5.18). A window behind a view's window still draws over the view. A `volren` node is left
   out of every view but the main one. A view can scale a `type: volume` node's opacity, at the
   cost of uploading the volume again, and cannot restyle a `volslice` node at all. Scene windows
   need all three fixed (4.4).
8. **The network, its credentials and the end-to-end keys are the host's, not each
   document's**, and a mounted document may call every host verb. Harmless while every document
   is the launcher's own; not once one comes from a link (4.12).
9. **Mounts share their document's frame budget.** In group 0 that is the app's; under
   `isolate_documents` it is the document's group's 200000 steps and 0.1 s (§2.5). Every open
   application competes for it.

## 4. Design

### 4.1 The shell document

`src/cvc/ariadne/components/shell.ari`, installed with the other components and addressed as
`cvc://components/shell.ari`. It takes `--catalog <uri>` (`args:`, §5.6), a catalog in the format
arigl's gallery already reads (`{"demos": [{slug, title, desc, doc}]}`). `arigl --shell` passes
the installed examples catalog, `share/libcvc-examples/gallery.json`.

```yaml
meta: { name: Shell }
args:
  catalog: { type: string, required: true, help: The catalog of documents (gallery.json) }
data:
  catalog: { uri: { arg: catalog }, as: json }   # §5.17; a uri: from an arg is new (SH1)
front: shell.front                               # 4.4: which application owns the main view
menubar:
  - menu: Apps                                   # Open <title>, one item per catalog entry
    items: [...]                                 # the Windows menu, tray and clock come as usual
windows:
  - window: Launcher                             # the catalog as a table, Open buttons
    children: [...]
root:
  - load: cvc://components/dev/processes.ari         # 4.7
    as: processes
  - mounts: shell.apps                           # 4.2: one isolated mount per entry
    allow: { bind: shell.allow }                 # empty: any file or link (4.2, 4.13)
```

The shell is one document. The applications are mounts in it, not documents of their own: they
share its Runtime, its scheduler and its owner.

### 4.2 On-demand mounts: `mounts:`

A new widget, `mounts: <state key>`, holds one mount per child of that key:

```
shell.apps.<as>.uri          the document to mount
shell.apps.<as>.args.<name>  its args: substitutions, as load:'s args: are
shell.apps.<as>.argv         its command line, parsed by its own args: block (4.6)
shell.apps.<as>.grants       what it may take over or add to (4.5)
shell.apps.<as>.view         window (the default) or main: where its scene is drawn (4.4)
shell.apps.<as>.background   run (the default) or hold (4.4)
shell.apps.<as>.budget.*     its budget, when the user changed the default (4.11)
```

- **Mounting.** When a child appears, the Runtime asks its host's loader for the fragment. The
  loader resolves and parses it as `expand_load` does: the same URI resolver, the cycle, depth
  (32) and total (256) guards, the component paths. The fragment is mounted at `includes.<as>`,
  exactly as a static `load:` with `as: <as>` would be: its `init:` run, its `on_tick:` started.
  `AppRuntime` gives the Runtime that loader as a callback, so the loader stays free of state.
- **Closing.** When the child goes, the mount is quit (`quit_app`), its widgets, scene, world,
  datasets and caches come down, and it leaves the tree, so a closed application costs no memory
  or compute beyond its state. Its state stays under `includes.<as>` until the shell drops it, so
  reopening the same id resumes it, as Windows > Applications does today.
- **Caching.** A parsed fragment is kept per URI, args and file stamp. A reload
  (`AriRuntime::reload_if_changed`) parses it again, and a mount whose program did not change
  keeps its resident, as a static `load:` does (§7.4).
- **What may be mounted.** By default, any local file or URL, as a browser opens any page: what
  is not in the catalog runs sandboxed as its own principal (4.12). `allow:` narrows it to URI
  prefixes, literally or from a state key (`allow: { bind: <key> }`), and the shell's *Open: only
  catalog applications* setting (4.13) narrows it to the catalog. A URI outside them is refused,
  and the refusal is posted to the feed. The fragment's `requires:` goes through the scan
  `check_host_requirements` runs over a static load's modules. Where that scan warns, a `mounts:`
  entry is refused instead, with the need named (`gl.scene` under `ari`, say).
- **Grants.** A `mounts:` application gets no `link:` holes and no functions of the shell's.
  What it may reach beyond its own scope is what it asks for and the shell grants (4.5): the
  shell's input, signals, menus, right-click menus and Settings window, and the settings the
  shell shares (4.8). A later version may take `link:` and `functions:` per entry too.
- **Verbs.** `(app-open URI [AS [ARGS]])` writes the entry and returns its id. `(app-close AS)`
  removes it. `(app-view AS window|main)` moves its scene; `main` writes the `front:` key. They
  act on the document that calls them: a mounted application cannot open others unless the shell
  grants it the functions.
- **As built in SH1** (ARIADNE.md §6.8). `Kind::Mounts` reads `mounts:`, `allow:` and a third
  key, `catalog:` (a list, or `{ bind: <key> }`), which names the documents that run as `local`:
  the runtime takes the principal from where the bytes came (4.12), and the slot is where it
  learns which local files are the shell's catalog. An entry's own `catalog` flag does the same
  for that entry: `shell.ari` sets it on what it opens from its catalog, and `catalog:` covers the
  catalog's documents opened any other way (both, at Joe's choice, 2026-11-27). `load_mount` (loader.h) runs `expand_load`
  in a fresh context, stateless; `AppRuntime` hands the Runtime a loader that adds its component
  paths and the `requires:` check (`Runtime::set_mount_loader`). The Runtime keeps each mount in
  a slot by sub-prefix, reconciles the slots at the top of each frame (open, close, parse again)
  and plans the Windows menu over them, so a mount's menu bar, windows and tray icons are an
  application's (4.9: one without a bar gets a menu of Restart, Quit and Close). A mount's
  `state:` is written, its `init:` runs and its `on_tick:` starts as it opens, not when first
  drawn. Closing quits it,
  kills every process under its scope (forks and spawns too) and frees the slot; `ran_inits`
  keeps it, so reopening resumes. The `requires:` check refuses what the static scan would fail
  or warn on: a required entry, a function a program calls, `gl.scene` for a `scene:` on a host
  without one; an optional entry stays a warning. The entry gets `status`, `error`, `principal`
  and `name` back. `(app-open)` without an id takes the URI's file name and returns an entry
  already open on that URI; the verbs read the slot's key when called (it is set with the tree,
  so a resident started before the first frame finds it). The shell (`components/shell.ari`)
  takes `--open` besides `--catalog`, to open entries at start; its Apps menu lists the catalog
  by title through a `menu_item:` label that is an expression. `background` is read since SH3
  (4.4), `view` since SH6 (4.4, *As built in SH6*); `grants` and `argv` are SH7's (4.5, 4.6,
  *As built in SH7*).

### 4.3 Scenes of mounted documents

A mounted document keeps its scene, for `mounts:` and for a static `load:` alike. This closes
the §11 caveat.

- **Loader.** `expand_load` parses the fragment's `scene:`, `scenes:`, `data:`, `assets:` and
  `keys:` and carries them on the mount, as it carries `init:` and `on_tick:` now.
- **Realizing.** `SceneAdapter` gets `realize_mount(id, scene, scenes, sub_prefix)` and
  `clear_mount(id)`. Each mount's scene is a SceneGraph of its own at the mount's sub-prefix, so
  its nodes are at `<sub>.graphics.root.children.<node>` and its physics key is beside them. Its
  `scenes:` are at `<sub>.scenes.<id>`. Its `data:` loads under the sub-prefix. Every relative
  bind in the fragment, widget or scene, resolves as it did when the document ran alone.
- **Drawing.** Each mount's scene has an anchor viewport of its own, as a `scenes:` entry has
  today: the scene's own renderer, with its lights, background and shadow chain. Its scene window
  is that renderer drawing into the window's texture, and the main view, when the application is
  in front, is that renderer drawing into the window's frame (4.4). A `viewport` widget with
  `scene: { mount: <as> }` is a further view of it.
- **As built in SH3** (ARIADNE.md §5.18, §6.3, §6.8). `parse_scene_blocks` (loader.cpp) parses a
  document's and a fragment's scene blocks alike; `expand_load` keeps the fragment's on the mount
  as `Widget::mount_scene` (`MountScene`, mount_scene.h: its `scene`, `scenes`, `data`, the
  load:'s `view` and `in_background`; its `keys:` are its grants', `MountGrants::keys`, SH7), and
  adds its scene window to the fragment's tree: a
  window `ariadne_scene` titled by its name, with one `viewport` (`scene_window: true`,
  `fill: true`), shown while `<sub>.ariadne.scene` is `1`. The Runtime binds the mount's
  datasets at its sub-prefix before its `init:` (a `load:` as it is first drawn, a `mounts:`
  entry as it opens) and lists the mounts with a scene or datasets
  (`Runtime::scene_mounts`: every `load:` not under `repeat:` and every open entry, less the
  quit applications, each with its `hold`). `AppRuntime` realizes each one's scene from that
  list once a frame (`SceneAdapter::realize_mount(id, scene, scenes, sub_prefix)`, the id its
  sub-prefix), takes it down when it leaves the list or is parsed again (`clear_mount`), and
  tells the adapter which worlds hold (`hold_mount`). cvcGL's adapter gives each a SceneGraph at
  the sub-prefix on a viewport of its own, `mount:<sub>`, whose camera is
  `<sub>.viewers.main.camera` (`ViewportManager::addSceneViewport`'s new `viewer`), framed on the
  scene as the main view is; its `scenes:` get theirs (`mount:<sub>|scene.<id>`, state at
  `<sub>.scenes.<id>`). `SceneViews` resolves a viewport's scene by the scope it is drawn in: a
  mounted document's viewports find their mount's scene, `scene: { mount: <as> }` the scene at
  `includes.<as>`, and the scene window's view is the scene's own viewport drawn into the
  window's texture (no mirror). On a host whose adapter draws no mounted scene (`ari`, with none;
  `arigl --terminal`, whose `TerminalScene` draws only its document's own) a `mounts:` entry with a
  scene is refused, named, and a `load:`'s is not drawn, with a warning; its world runs there
  undrawn, on its own clock, as the document's own does. Since SH15 an entry whose document lists
  `gl.scene` as optional is not refused there: it opens without its scene, as a `load:` runs. A
  fragment's `world:` block is kept on
  its mount (`MountScene::world`) and applied to its scene as a document's own is, so its vehicles
  spawn at its sub-prefix. A `load:` under `repeat:` has a scene per instance, each a mount of its
  own at its instance's scope (`ScenePlan::repeat`, counted each frame in `Runtime::scene_mounts`);
  their scene windows are not in the Windows menu and the main view shows none. Its keys came with
  SH7 and the main view with SH6 (4.4).

### 4.4 Where an application's scene is drawn: its window or the main view

Both are supported. An application with a scene opens in a window, and can be promoted to the
main view. Its view is `window` (the default) or `main` (`shell.apps.<as>.view`; `view:` on a
static `load:`), and the user can switch it while it runs: its menu has *Show in the main view*
or *Show in a window*, and `(app-view AS window|main)` does the same from the shell's programs.
At most one application is in the main view at a time, the *front* application; the outermost
document's top-level `front: <state key>` names it. Putting another application in the main view
sends the one there back to its window.

**An application may ask for the main view**, as a desktop application or a game asks to take
over the display. It asks for the token `request.main_view` (4.5), and `(app-request-view
"main")` from its own programs puts the request to the shell. The shell grants it, or puts it to
the user (*FE Lab asks to take over the main view: Allow / Not now*), as its `grants:` and the
user's settings say; a refusal leaves it in its window. The user can always send it back, and
Escape held for a second does so whatever the application binds, so no application can keep the
main view against the user. With `ui.fullscreen` granted as well, `(fullscreen #t)` (§10.7) then
makes the main view cover the screen.

**The same scene, the same camera.** Either way the application's scene is drawn from
`<sub>.viewers.main.camera`, so a switch keeps its view, and a program that steers the camera
(`viewers.main.camera.track.*`, say) works in both. A switch moves where the scene is drawn and
nothing else: the SceneGraph, its world and its bodies stay as they are.

**In a window** (the default):

- The shell gives the application a window titled by its name. The window shows the application's
  scene drawn by that scene's own renderer, from `<sub>.viewers.main.camera`, into a texture the
  window draws as its picture. It is the scene's own view, not a mirror of another one, so it
  draws whatever the main view can: volumes of every kind, shadows focused on its own camera, its
  HUD. The application's own windows float as usual. Maximize (§5.9) fills the screen under the
  menu bar, which looks like the main view without taking it.
- Windows stack over it as they do over any window: one in front covers it, one behind does not
  (*Views drawn into textures*, below).
- Several applications' scenes show side by side, and the main view keeps the shell's own scene
  (or none).
- The camera modes are the main view's (orbit, fly, map, track). Fly's move keys reach the
  application only with `delegate.keys` and the keyboard focus in its window (4.6).
- A `viewport` widget with `scene: { mount: <as> }` is another view of the same scene: the
  Launcher's live thumbnails, or a second angle.

**In the main view:**

- The main view's camera reads and writes the front application's `<sub>.viewers.main.camera`.
  Its background, lights, shadows, chrome and HUD are the front scene's.
- One scene in the main view, never two: the outermost document's `scene:` is not drawn under
  the front application's. When `front:` is empty or absent, the main view draws the outermost
  document's own `scene:`, as today, or what its `main_window:` shows instead: the default main
  window, a picture, a video, a colour or a gradient (4.14).
- **How to draw it** is for a spike in SH6. Since a scene window is its scene's own renderer,
  the natural way is the same here: the main view draws the front scene's SceneGraph from its own
  renderer, into the window's frame instead of a texture, with the main camera controller pointed
  at the front scene's camera keys. The other way is for the main viewport to mirror the front
  scene's anchor viewport (`ViewportManager::addMirrorViewport`), which would bring back the
  mirror limits below.
- **As built in SH6** (ARIADNE.md §5.18, §6.8). The first way. The scene's own viewport
  (`mount:<sub>`, which its scene window draws into a texture) draws into the window's frame
  instead, the whole window, under every window (`SceneAdapter::show_front(id)`;
  `SceneViews::set_front` places it each frame, with or without a widget walk, and counts its
  scene as drawn, so a world held in the background runs while it is in front). The main view's
  interactor hands its pointer, wheel and keys to that viewport's camera
  (`CameraController::setInputTarget`), so the camera the main view steers is
  `<sub>.viewers.main.camera`, the one its window shows, and a switch moves nothing else: the
  same renderer, graph, world, clock and camera, never realized again. The document's own main
  view stops drawing (4.14's `show_main_view(false)`: `main_window_shows_scene()` is false while
  an application is in front), and the default main window draws nothing
  (`ariadne.main_window.shows` is `front`). Picks over the main view (§5.30's right-click menu)
  pick in the front scene, and every pick carries `app`, the application whose scene it is.
  - **Where `front:` is settled.** Each frame, with the gate's refresh (4.14), the Runtime lists
    what the main view can show: the open applications (the document's outermost mounts) whose
    scene this host draws (`gl.scene`). `(app-view AS "main")` on any other throws, naming why
    (it has no scene; the main view needs `gl.scene`); `(app-request-view "main")` is refused;
    a `front:` a program writes anyway is emptied at the next frame and the reason posted.
    `Runtime::front_scope()` is the front application's sub-prefix while it can be shown;
    `AppRuntime` has the adapter draw it once realized and writes its `<sub>.ariadne.scene` as
    `main` (`Runtime::front_scene()`), which hides its scene window and its Windows-menu item
    (both test for `1`); the one there before goes back to `1`.
  - **`view: main`.** On a `load:`, the Runtime puts it in front once, as it is first planned (a
    hot reload leaves it where the user put it). A `mounts:` entry's `view` puts it there when the
    key changes (as it opens, too), and the Runtime writes the key back as the application moves
    (`main` while it is in front, `window` once it was), so a closed one reopened where it was
    goes back there.
  - **The user's choice.** The application menu offers *Show in the main view* or *Show in a
    window* while the document has a `front:` key and the application's scene is drawn (before
    *Permissions...* and Restart); Escape held for a second (`Runtime::post_input`, whoever takes
    the key, the auto-repeat keeping one hold) sends the front application back. Both go through
    the gate's `set_front` as the user's, which no `override` sends back.
  - **Input and Settings.** The front application has the keyboard focus on the main view
    (`ariadne.focus`, 4.6) when the user put it there, and after a press on the main view (spec
    §6.1); the pointer over the main view goes to its `on_pointer:` when it holds
    `delegate.pointer`. `ariadne.scene_focus` names the
    scene arigl's Settings act on: the front application's (or the document's, none in front)
    after a press on the main view, and an application's whose window takes the focus while its
    scene is drawn; opening a menu moves neither. arigl's `scene_settings` (shadows, grid, axes,
    box) draws for that scene (`AriRuntime::focused_scene`), and its Settings items show while
    one has the focus.
  - **Without GL.** On `ari` (FTXUI, tvision) nothing can be in front: an application with a
    scene is refused at mount (4.2), `app-view` and a request name `gl.scene`, a `load:`'s
    `view: main` is warned about, the menu offers no item, and the main window keeps its colour.
  - Not built: the Controls window's camera section still edits the document's camera, not the
    focused scene's; Fly's pointer capture (mouse look) on the front application's camera.

**Either way:**

- arigl's Settings items (shadows, grid, Controls...) act on the scene that has the focus: the
  main view's, or the scene window's. Their `visible_when:` reads that mount's `ariadne.scene`.
- **Background applications run, each at its own rate.** An application's world keeps stepping
  while its scene is drawn nowhere, at its scene's own rate (`scene: clock: hz`), or at the
  shell's rate when it names none. That needs a world clock per scene: today an app has one
  (`cvc::app::world_clock()`, gap 5), so each mount's world gets a clock of its own, which the
  shell's frame drives and which follows the shell's clock for its rate when the scene sets none
  (SH3, with the world-clock API's owners: WORLD-CLOCK-SYNC-ROADMAP.md).
- **Holding them is the user's choice.** The shell's Settings have *Hold background
  applications' worlds* (4.13), off by default, and an application's *Permissions...* can hold
  just that one (`shell.apps.<as>.background: hold`). A held world stops stepping while its scene
  is drawn nowhere (not in the main view, and its window closed or collapsed) and goes on when it
  is drawn again. Its `on_tick:` and actions keep running; Quit is what stops them.
- **As built in SH3.** The world clocks are the app's, by state prefix
  (`cvc/core/scene_clocks.h`: `add_scene_clock`, `remove_scene_clock`, and
  `scene_clock(app, prefix)`, the clock of the scene at a prefix or the nearest one above it,
  else `app.world_clock()`). A mounted scene's clock is made before its world, with its
  `clock: hz` quantum or the quantum of the clock above it, and its scene drives it each frame
  (`RealizedScene::scene_world_clock`, a `SceneClockDriver` and `SceneWorld::build` given that
  clock), so its physics, animations and `<sub>.sim.*` keys are its own; its `scenes:` read it and
  do not drive it. Node types look the clock up by their bind prefix (cvcGL's water, weather,
  L-system, world, swarm and vehicle nodes do, and a `nav_swarm` node's navigator,
  `scene_swarm.cpp`, by its keys). The shell's setting is the slot's
  `in_background:` (`shell.ari` binds it to `shell.settings.hold_background`, with no page for it
  until SH14); an entry's `background` wins over it, and a `load:` takes `in_background:` (its
  `background:` is the backdrop every widget takes). Drawn nowhere means no view of the scene was
  drawn in the last frame's walk (`SceneViews::scene_drawn`): its window closed, collapsed or
  hidden, and no further view drawn. A held world's clock runs no time (`SceneClockDriver::hold`),
  so its bodies and animations stand still.

**Views drawn into textures (SH2).** Today a view (§5.18) is drawn into the window's frame under
all of the UI, and its window gets a hole cut in its background so the view shows through
(`ImGuiBackend::cut_window_background`). ImGui draws every window after the scene, so any window
over the view's rect covers it, whichever of the two is in front: §5.18's "another window behind
the viewport's window still draws over the view". With application windows that is not
acceptable, and the fix is for every view, not only the shell's:

- Each view renders into a texture of its own: a `vtkRenderer` drawing into an FBO-attached
  `vtkTextureObject`, the pattern the ocean's `vtkOpenGLFramebufferObject` passes use, and the
  GPU tier [CVCGL-UI-DSL-ROADMAP.md](CVCGL-UI-DSL-ROADMAP.md) §9.9.13 (b) planned for
  render-to-texture. The texture is the size of the widget's rect.
- The widget draws the texture as an image in its window, so the window stacks, clips and
  scrolls the view as it does any of its content. No hole is cut.
- That also ends two more of §5.18's limits: the view lying under the whole UI, and its opaque
  first frame (the hole came a frame late).
- Input is unchanged: the widget's rect takes the drags, the wheel and the picks.
- The main view is still drawn into the window's own frame, under everything, which is where it
  belongs.

**Volumes in every view (SH4).** Of cvcGL's three volume renderers, two already draw in views:

- `type: volume` (`VolumeNode`, VTK's own GPU raycaster) draws in any renderer, and a view can
  restyle its opacity and move it.
- `volslice` (`VolSliceNode`) sweeps slices of its own for each view, facing that view's camera
  (`VolSliceNode::viewProp(renderer)`). A view can move it but not restyle it.
- `volren` (`VolRenNode`, the `cvc::volren` CPU or CUDA raycaster) does not. It raycasts one
  picture and depth map for one renderer's camera (`m_renderer->GetActiveCamera()` in
  [VolRenNode.cpp](../../src/cvcGL/VolRenNode.cpp)) and draws them on a quad posed across that
  camera's frustum. From another camera the quad would show skewed, so the mirror filter leaves
  the node out (`VolumeKind::raycast` in
  [scene_views.cpp](../../src/cvcGL/ariadne/scene_views.cpp)).
  Nothing in the GPU or in VTK forces this: the node was written for one camera.

Drawing views into textures does not fix `volren` by itself, since its picture belongs to one
camera. Two changes do:

- A scene window is its scene's own renderer, so a `volren` node in an application's scene draws
  there exactly as it draws in the main view today.
- For the other views of a scene (a viewport widget, a thumbnail, a second angle), `VolRenNode`
  raycasts once per renderer that shows it, as `VolSliceNode` sweeps once per view: each with its
  own camera, picture, depth map and quad, and its own job in flight. Each raycasts again only
  when its camera, the node's transform or the settings change, as the one raycast does now.
  `volren.resolution_scale` and the view's `refresh_hz` bound the cost, and on CUDA the views'
  jobs share the device. Its quad's depth test works in a view's texture as it does in the main
  view's frame.

**Restyling volumes in views (SH5).** A view's `override:` (§5.18) restyles a mesh in that view
only. For volumes it does much less today: a `type: volume` node takes `opacity` and `transform`,
a `volslice` node `transform` alone, and a `volren` node is not in the view at all. With several
applications' scenes, thumbnails and second angles on one volume, a view must be able to show it
its own way. An override entry that covers a volume node, of any of the three kinds, takes:

| Field | On a volume |
|---|---|
| `transfer_function` | the view's own transfer function: `preset:` and the `cvc::tf::model` keys, as a volume node's `transfer_function:` takes them (§5.4), or `{ bind: <path> }` to a model in state, so a `tf_editor` can drive one view's look |
| `color` | every colour point replaced by this colour, the opacity kept: the volume in one hue |
| `opacity` | every opacity point scaled, as `type: volume` does today |
| `transform` | as today |

They apply in that order: the view's transfer function (the node's when the entry sets none),
then `color`, then `opacity`. `drawstyle`, `line_width` and `point_size` mean nothing to a
volume, and a view warns once and ignores them. The main view and every other view keep the
node's own look. How each kind does it:

- **`volren`.** Each view already has its own raycast (above), so its job takes the node's
  `volume_settings` with the view's transfer function, colour and opacity applied, and raycasts
  again when the override changes. The volume is the node's; nothing is copied.
- **`volslice`.** A view's actor (`viewProp`) binds a transfer-function texture of its own, built
  from the view's look, and keeps sharing the node's volume texture, the large one. The uniforms
  that differ per view become the view's: the alpha exponent, and the eye and view direction a
  sample shader reads, which a view prop takes from the node's own renderer today
  (`VolSliceNode.h`). So a custom sample shader that lights the volume lights it right in every
  view, restyled or not.
- **`type: volume`.** Today a restyled view gets a second `vtkVolume` with a second
  `vtkSmartVolumeMapper`, which uploads the whole volume to the GPU again, because a GPU volume
  mapper keeps one set of transfer-function tables, for the property it last drew. With several
  restyled views of a large volume that is not acceptable either. The fix is in VTK, patched in
  cvcpkg's recipe, upstream-ready and opt-in: the GPU raycast mapper keeps its
  transfer-function tables per volume property, so one mapper, and one upload of the volume,
  draws every view's property. `color` and `transfer_function` then come with no more cost than
  `opacity`.

**As built in SH5** (ARIADNE.md §5.18, *Volumes in views*). Measured first, on VTK 9.5.0 with
cvcpkg's patches through cvc.7: keeping the tables per property is not enough by itself. The GPU
raycast mapper keeps one record per input (`vtkVolumeInputHelper`: the 3D texture, the tables and
the `vtkVolume` it was made for) and makes a new one whenever another `vtkVolume` draws it, so one
mapper drawn by two volumes uploads the volume at every draw: two renderers of one window, a 256^3
volume, 24 uploads in 12 frames and 25.5 ms a frame, against 3.7 ms for two mappers (Intel Arc,
Windows). It also keeps the shader program built for the first volume when the second needs other
code (shading, a gradient opacity), and draws that one wrong. `vtkVolume::SetProperty` stamps the
property modified, so swapping properties on one volume rebuilds tables and shader at every swap
(no upload). libcvc's moved, unrestyled stand-in, a second `vtkVolume` over the node's mapper, was
the upload-every-draw case.

- **The VTK patch** (cvcpkg `vtk-gpu-volume-transfer-functions-per-property.patch`, vtk
  9.5.0+cvc.8 and the vtk-python recipes; opt-in, written for upstream with its own VTK test):
  `vtkGPUVolumeRayCastMapper::TransferFunctionsPerProperty`, forwarded by `vtkSmartVolumeMapper`.
  On, the record stays whatever volume draws it (one upload), keeps each property's tables, uniform
  names and build time and swaps them in (`vtkVolumeInputHelper::SelectTransferFunctions`), and a
  volume other than the shader's rebuilds the shader source (the window's cache returns the
  compiled program). The same scene: 1 upload, 4.0 ms a frame, each renderer's pixels identical to
  its volume drawn by a mapper of its own.
- **libcvc.** `VolumeLook` (cvcGL) is a view's look on a volume: its transfer function (a
  `cvc::tf::model`), one colour and an opacity scale, applied in that order to a node's tables.
  `scene_views` parses an entry's `transfer_function` (in place, or `{ bind: <key> }` read every
  frame) and hands each kind its look: `VolRenNode::viewProp(view, look)` (the look joins what
  decides whether the view raycasts again), `VolSliceNode::viewProp(view, look)` (a view actor of
  its own with its own `volsliceEye`, `volsliceView`, `volsliceGrowth` and `volsliceAlphaExp` on
  every draw, and a transfer-function texture of its own while restyled; the node now computes the
  eye and view direction for the even sweep too), and the `type: volume` stand-in (a property of
  its own over the node's mapper, with `TransferFunctionsPerProperty` on where the VTK has it,
  CMake `CVC_VTK_HAS_TRANSFER_FUNCTIONS_PER_PROPERTY`; a mapper of its own otherwise).
- **Tests.** `cvcgl_ariadne_volume_restyle` (each kind in each restyled view against a plain view,
  third by third; the main view's pixels equal to the same document's without overrides; one
  upload for three restyled views where the VTK has the patch; a bound transfer function followed;
  a volslice sample shader lit by a view's own eye, drawing what the main view draws from that
  camera) and the `volume_restyle` golden (each kind in the main view and in three views: hot, one
  colour, half the opacity).

### 4.5 Asks and grants

A mounted document asks for what lies beyond its scope in its `requires:` (§5.7), with the tokens
below. The document that loads it grants them with `grants:`. A token holds in the mounted
document only when it asked and was granted, and `(has? NAME)` tells its programs which ones
hold. `check_host_requirements` answers these tokens from the mount's grants, where it answers
the others from the host.

```yaml
# fe_lab.ari asks
requires:
  - delegate.keys                                 # do not mount me without it
  - {name: extend.context_menu, optional: true}   # use it if granted
  - {name: access.settings, optional: true}

# the document that loads it grants
root:
  - load: fe_lab.ari
    grants: [delegate.keys, extend.context_menu]
```

| Token | Granted, the document | Not granted |
|---|---|---|
| `delegate.keys` | has its `on_key:` and `keys:` run for the keys it has focus for (4.6) | they are ignored with a warning, as today |
| `delegate.pointer` | has its `on_pointer:` run for the pointer over the main view while it is in front, and over its own windows | ignored with a warning |
| `delegate.signals` | has its `on_signal:` run for the signals the parent passes on (4.6); a list (`{delegate.signals: [SIGTERM, SIGHUP]}`) limits which | ignored with a warning |
| `extend.menubar` | may add items to the parent's menus (4.7) | its menus stay in its own application menu (§5.25) |
| `extend.tray` | has its tray icons join the parent's tray | its tray icons are not shown |
| `extend.context_menu` | may add items to the right-click menus the parent opens to it (4.7) | its items are not shown |
| `extend.settings` | adds its settings as a page of the parent's Settings window (4.7) | its page is not shown |
| `access.settings` | reads and writes the settings the parent shares (4.8); `access.settings.read` reads only | they are not reachable |
| `request.main_view` | may ask to be shown in the main view (4.4) | it stays in its window |
| `request.main_window` | may ask the user to change the main window's look (a picture, a video, a colour, a gradient, or back to the scene; ARIADNE_SHELL_SH18b.md) | it cannot; `(app-set-main-window)` returns `refused` |
| `request.open` | may ask its shell to open a document as the shell's own application (4.12) | it cannot; nicotina copies the link instead |

- **Asking.** A required token that is not granted refuses the mount, naming it, as a missing
  `requires:` entry fails a load. An optional one warns and leaves `(has? ...)` false. A token
  the document did not ask for is never given, whatever the parent grants.
- **Alone.** The outermost document holds every `delegate.*` and `extend.*` token: what it would
  delegate or extend is its own. So a document that asks for them runs alone as before, its
  contributions going to its own menus, tray, right-click menus and Settings window. It holds no
  `access.*` token, since no one shares settings with it, so `(has? "access.settings")` is false.
- **Granting.** `grants:` goes on a `load:` (a list of tokens) and on a `mounts:` slot, where it
  is the most any of the slot's applications may get. An entry's own `shell.apps.<as>.grants`
  picks from that. A mount grants its own mounts only tokens it holds itself, so a grant never
  widens down the tree. The outermost document grants any token, `request.*` and `access.*`
  included, though it holds none of those itself: it is the one that answers them.
- **The defaults.** With no `grants:`, a mount gets `[extend.tray, extend.settings]`: its tray
  icons, as §5.25 gives a loaded application today, and its own page in the Settings window,
  which edits only its own keys. Its own application menu and its notifications need no token:
  both are its own and named as its own (§5.24, §5.25). The loading document opts out with
  `deny: [extend.tray]` beside or instead of `grants:`, and `grants: []` gives nothing beyond
  the menu and the notifications.
- **Asking the user.** On a `mounts:` slot, `grants: { ask: [...] }` names tokens the shell puts
  to the user when an application that asks for them opens: a dialog that names the application
  and each token in words ("receive keys while it is in front", "change the shell's settings").
  The answer is kept for the run under `shell.grants.<principal>`, and saved with the shell's
  settings when the user ticks *Remember* (4.13).
- **Withdrawing.** Windows > Applications > *<name>* > *Permissions...* lists the tokens the
  application asked for and the ones it holds, and the user can withdraw one. A withdrawn token
  comes off at the next frame: input stops reaching the application, its contributions leave the
  shell's menus and windows, and its settings holes are not planted at the next reconcile, which
  plants every hole afresh (§7.4).

### 4.6 Input, signals and the command line

- **Keys.** The parent's `keys:` bindings match first, and a key one of them binds never reaches
  a mounted document. The parent's `on_key:` sees every key, as today. A key then goes to at most
  one mounted document holding `delegate.keys`: the focused application (spec §6.1), on a window
  or on the main view. Whatever the user puts in front has the focus; an application's own
  request takes it only as spec §6.1 rule 2 allows, and otherwise asks for attention; what goes
  passes the focus on (*The focus*, below). No mounted document gets a key while a text field
  outside it has the keyboard, which keeps the reason §6.3 gives, or while a modal prompt that is
  not its own shows. The shell binds no Ctrl+Tab of its own (*As built in SH7*); ImGui's own
  Ctrl+Tab moves between windows (*The focus*, below), and from the keyboard the Windows menu's
  items and *Main view* move the focus.
- **An application's key bindings** live at `<sub>.keys.<id>`, its own. The Controls window lists
  them under the application's name, after the parent's, and marks a key the parent's shadows.
- **Pointer.** Events over the main view go to the front application's `on_pointer:`, and events
  over an application's window to its own, when it holds `delegate.pointer`. The parent's
  `on_pointer:` sees them first.
- **Signals.** The outermost document's `on_signal:` still takes a signal over (§5.3). Without
  one, the shell passes signals on to the applications holding `delegate.signals`: an interrupt
  (Ctrl-C, SIGINT) to the application that has the focus, and a request to end (SIGTERM, SIGHUP)
  to every one, so each can save, before the shell quits. With one, the shell's handler passes a
  signal on itself with `(app-signal AS NAME)`. The terminal loop's force-quit on three Ctrl-Cs
  within two seconds (§5.3) stays, so no application can trap the user there; a GL window's close
  button stays the shell's.
- **The command line** needs no token, since the parent chooses what to pass. A `load:` takes
  `argv: [...]`, a `mounts:` entry `shell.apps.<as>.argv`. The mounted document's `args:` is
  parsed against it as a top-level document's is (§5.6), and `argv` and `args.*` are published
  under the sub-prefix before its `init:` runs. With no `argv`, its defaults are published. A
  parse error, or a missing `required:` argument, refuses the mount and posts the usage to the
  feed, where a top-level document would print it and exit 2.

**As built in SH7** (4.5 and 4.6; ARIADNE.md §5.6, §5.7, §6.3, §6.8, §13).

- **Tokens.** [`grants.h`](../../inc/cvc/ariadne/grants.h) holds the table (each with a meaning
  for authors and words for the sheet SH14 shows) and the arithmetic, as pure functions: a
  `grants:` list is read into a `GrantSet` (`GrantBuilder`: a token, or `{delegate.signals: [...]}`
  and `{net.origin: [...]}`), bounded by what the granter holds (`bound_grants`), and what a
  document holds is what it asked for and was granted (`hold_grants`: the `MountGrants` a mount
  carries, `Widget::grants`). `requires:` entries take `origins:` for `net.origin`. The loader
  works out a `load:`'s grants as it opens the fragment (before its own `load:`s, which grant out
  of it), the Runtime a `mounts:` entry's (`MountRequest::grants` and `held_by`, its slot's
  `grants:` picked by the entry's own `grants`). `check_host_requirements` and the mount's check
  answer the tokens from those grants: a required token not granted fails a `load:` (the
  document's load) or refuses a `mounts:` entry, named ("it requires what it is not granted:
  delegate.keys"). The entry gets `holds` and `net_origins` back.
- **`(has? NAME)`** answers a token per mount: a program's context takes what its mount holds on
  the host thread when it is made (its spawned children keep it), the mount's `init:` likewise,
  and the read lane answers for the scope it reads, once a frame per scope. The document's own
  scope answers as it would alone.
- **Differences from the design above.** An optional token not granted does not warn: the
  document copes by design, `(has? ...)` tells it, and a warning in the shell's feed for every
  optional ask would be noise (it would also fail `ari test --mounted` where `ari test` passes).
  The defaults (`extend.tray`, `extend.settings`) hold without being asked for: every loaded
  application has had its tray icons, and asking would break every document that loads one. Of
  the extend tokens only `extend.tray` is enforced (a loaded application's tray icons join the
  tray only while it holds it); `extend.menubar`, `extend.context_menu`, `extend.settings`,
  `access.*` and `request.*` are answered by `(has? ...)` and checked at mount, and do nothing
  more until SH9, SH6 and SH14. `grants: { ask: [...] }` warns and grants the defaults (SH9).
  (SH9 has since built `extend.menubar`, `extend.context_menu`, `access.*` and the ask: *As built
  in SH9*, after 4.8.)
  `Ctrl+Tab` is not bound: a `keys:` binding has no modifiers yet, so the shell cannot bind it;
  `(app-focus AS)` moves the focus, and the document reads it at `ariadne.focus`.
- **Input.** `post_input` queues what a mount may take (only while a known mount holds
  `delegate.keys` or `delegate.pointer`), and the drain routes it after the document's bindings
  (`route_mount_input`), each as an action in the mount's scope with `event` bound: a key to the
  focused application (its `on_key:`, its `keys:` bindings at `<sub>.keys.<id>`, seeded as it
  opens), its release where its press went; none while a text field outside it holds the keyboard
  or the Keys window waits. The backend says where the keyboard and the pointer are
  (`Backend::window_focused`, `window_hovered`, `item_has_keyboard`, `reports_focus`), and ImGui
  and the terminal backends answer them alike: on FTXUI the focus is in the window holding the
  focused widget, else the one last clicked or raised, the pointer over the window at its cell; on
  tvision the desktop's current window and the frontmost under the pointer
  (`FtxuiBackend::set_window_focus`). `InputEvent::ui` marks what the host's UI took: arigl posts
  what ImGui wants, and `ari` what FTXUI or tvision used (`FtxuiBackend::post_taken`), marked, in
  place of dropping it, so a focused application's window gets its keys while the document's own
  handlers still never see them. Over the main view, since SH6, the pointer goes to the front
  application, and a press there gives it the focus (4.4, *As built in SH6*).
- **Signals.** Without an `on_signal:` of the shell's own, `post_signal` passes an interrupt
  (SIGINT, SIGQUIT) to the focused application, which takes it over (it returns true, so the host
  does not end), and a request to end to every application holding `delegate.signals` for it,
  queued for the next drain, which the hosts run before they end (it returns false). A shell with
  one passes signals on itself with `(app-signal AS NAME)`. `(app-focus)` and `(app-signal)` are
  the document's own (a mount's programs get a `PermissionError`) and are taken by the next drain.
- **Argv.** The loader parses a fragment's `args:` against the argv passed (`MountCommandLine`,
  `Widget::command_line`) before anything of it is built; the Runtime publishes it at the
  sub-prefix before the `init:` runs (a static `load:` as the walk first meets it). A `mounts:`
  entry's refusal carries the usage; a `load:`'s is a load warning, and the load is left out. A
  module with a command line of its own gets no `args` or `argv` hole. Its datasets whose `uri:`
  is `{ arg: <name> }` take its own arguments (the loader, `resolve_mount_arg_data`): a relative
  value the argv passes resolves in the directory of the document that passes it, a default in
  the module's own, and a sandboxed module's is checked as any URI its `data:` names.
- **`net.origin`.** An origin is read as the network policy reads one
  (`cvc::net::parse_origin_spec`, which SH11's net host reads `net_origins` with), and kept in its
  form (`Origin::str()`): one it would refuse (a path after it, not http(s)) is refused at grant
  time, with its reason, since the net host would otherwise fail every request of the mount
  without a word. The origins a mount holds are on its slot (`MountState::net_origins`, the
  entry's `net_origins`), worked out with its principal before any of its programs is built, a
  `remote:` principal's own origin left out (it reaches that anyway). `open_mount` records them
  with its principal (`ScopePrincipal::net_origins`, SH11's), where the net host reads them; a
  hot reload that changes them records the new list, for the programs built from then on.
- **Tests.** `ariadne_grants_test` (the arithmetic, the loader, the Runtime: a refused mount, keys
  to the focused application only and none while the shell's field has the keyboard, a parent's
  binding keeping its key, the focus following the focused window, SIGTERM to every granted
  application and SIGINT to the focused one, a signal list, `app-signal`, argv and a bad one's
  usage in the feed, `has?` per mount, origins, a static `load:` taking keys, the tray gate, one
  document's tests alone and mounted, and two apps side by side). `ari test --mounted` runs a
  document as a shell's application; `ari_grants_alone` and `ari_grants_mounted` run
  `src/ari/tests/grants_component.ari` both ways.

**The focus (SH20; decided by Joe, 2026-12-25).** "In general, whatever is in front should get
input focus. Use the same rules as traditional window managers for this." Spec §6.1 is the rule;
[ARIADNE_SHELL_SH20.md](ARIADNE_SHELL_SH20.md) is the design and names the sources.

| Spec §6.1 | The rule | The window managers it copies |
|---|---|---|
| The stack | main view, windows, the reader's sheet and questions, modal prompts, menus | EWMH's stacking order (DESKTOP at the bottom); Win32's topmost band |
| Rule 1 | the user's act gives the focus: in front, on the main view; raised, in its windows | EWMH `_NET_ACTIVE_WINDOW` from a pager (source 2); Win32's foreground on a click or Alt+Tab; the Dock |
| Rule 2 | an application's own request takes it only after its own input or the user's none; else attention | KWin's `allowWindowActivation` and `demandAttention`; Mutter's user-time check |
| Rule 3 | a click focuses what it lands on; a press on the main view focuses it; the host's UI takes none | click to focus and raise (Win32 `MA_ACTIVATE`, KWin, Metacity); docks never focused |
| Rule 4 | what goes passes the focus to the one that had it before | Mutter's and KWin's most recently used window; Windows' next in the z-order |
| Rule 5 | a modal prompt holds the focus and gives it back as it closes | Mutter's and KWin's modal transient; Win32's disabled owner; macOS sheets |
| Rule 6 | the host's window losing the system's focus lets every key go | X11 `FocusOut` |

- **What the reader writes.** `ariadne.focus` (the focused application's scope, `""` for the
  document), `ariadne.focus_on` (`main`, `window` or `none`), `<sub>.ariadne.focused` in each
  document's own scope (`1` while it is the focused application; in the shell's, while no
  application is), and `ariadne.apps.<key>.attention` while an application waits for the focus its
  own request, raise or new window did not take (its menu is marked meanwhile).
- **The Windows menu's *Main view*** gives the main view the focus, for the front application or
  the document.
- **Keyboard.** ImGui's Ctrl+Tab (Cmd+Tab on a Mac) moves the focus between windows as a click
  does: the backend reports the new window. The main view is reached with *Main view* or a press
  on it.
- **arigl's camera.** The main view's camera takes keys only while the main view has the focus,
  for the application it shows or the document, and no modal prompt shows
  (`ImGuiOverlay::setKeyGate`, `Runtime::main_view_has_keys`): it steers a front application's
  scene only while that application has the focus on the main view, and the shell's own scene only
  while the shell has it there.

### 4.7 Adding to the shell: menus, right-click menus, Settings

A document says what it adds to the document that loads it in a new top-level block,
`contributes:`. Each part needs its token. Alone, the document adds the same things to its own
menus and windows.

```yaml
contributes:
  menus:                                # extend.menubar
    File:
      - { item: Export STL..., on: (export-stl) }
  context_menus:                        # extend.context_menu
    scene:                              # the right-click menu over an application's scene
      - item: Smooth this mesh
        on: (smooth-mesh (get-attr event "node"))
  settings:                             # extend.settings
    - { page: FE Lab, root: settings }  # its own subtree, as a settings: widget's root
```

- **Whose code runs.** A contributed item runs in the contributing document's scope, with its
  functions, as an application's menu does today (§5.25). It never runs in the parent's.
- **Who added it.** A contributed item carries the application's name: in a menu it goes after
  the parent's own items, under a separator and the name; in the Settings window its page is
  titled by it. An application cannot pass its item off as one of the shell's.
- **Menus** are matched by title. An item for a menu the parent has not got goes in the
  application's own menu.
- **Tray icons** stay where they are written today, as `tray_icon:` entries in the document's
  `menubar:` (§5.22). They join the parent's tray only with `extend.tray`.
- **Settings pages.** The parent's Settings window is a `settings:` widget (§4). Each granted
  page adds its `root:`, resolved in the contributing document's scope, as one more group titled
  by the page. The keys are the application's own, so a page grants nothing over the parent's
  state. 4.14 settles the details: the shell places the pages with `app_settings:`, a page may be
  widgets of the application's own (`children:`) instead of a `root:`, and a `main_window` page
  shows only while its application is in front.

**Right-click menus** do not exist yet (gap 4), so they come first, as an Ariadne feature of
their own:

- `context_menu:` on a window, a group, a `viewport`, or the document's top level (the main view)
  holds items as a menu's `items:` do. A right-click opens it, and so do a long press on a touch
  screen and the Menu key or Shift+F10, which is how the terminal backends open it.
- Its items get an `event` dict: where it was opened and the widget's id, and over a scene view
  the fields a `viewport` with `input: pick` writes (§5.18: `node`, `hit`, `x`, `y`, `z`, a
  slice's voxel), plus the node's `tags`, which a pick does not carry today. An item's
  `visible_when:` may read `event`, so an item shows only over the nodes it acts on.
- `context_menu: { id: <name>, items: [...] }` opens the menu to granted documents, which add to
  it with `contributes: context_menus: <name>`. A menu without an `id` takes items from no one.
  The shell names two: `scene`, over an application's scene wherever it is drawn (the main view
  or its window), and `app`, an application's row in the Launcher.
  An item added to `scene` gets the pick as values in `event`: it learns which node was clicked,
  and gains no access to the parent's state.
- A new `requires:` token, `ui.context_menu`, says whether the backend opens them. ImGui opens
  them on a right-click (`BeginPopupContextItem`, as the text view's Copy uses
  `BeginPopupContextWindow`), FTXUI and tvision on the key.
- Built in SH8 as ARIADNE.md §5.30, in the one context menu transfix/libcvc#1476 gave every
  backend (§5.28): a widget's own entries (a field's Cut, Copy, Paste) first, then under a rule
  the innermost `context_menu:` around it, whose items alone are the menu over anything without
  entries of its own. In ImGui a right-drag over such a thing (a pan in a view, the main view's
  camera) opens nothing; tvision shows the menu as a popup of its own, so a short window does not
  cut it off. `contributes:` came with SH9 (*As built in SH9*, after 4.8).

**Menus by id, groups and keys (SH19c, designed 2026-12-06; 4.9 *The Apps menu as the
applications' host*).**

- **By id.** A lower-case key under `contributes: menus:` names a menu's `id:`, as
  `context_menus:` already does; any other key is a title, matched as above. The shell gives two
  of its menus ids, `help` and `settings`, so an application adds *About nicotina* to the shell's
  Help without knowing what the shell calls it.

  ```yaml
  contributes:
    menus:
      help:
        - { menu_item: nicotina guide, on: (open-url "https://..."), section: docs, order: 10 }
      settings:
        - { menu_item: Accounts..., on: (state-set "tree.accounts.open" 1), section: accounts }
  ```

- **Grouped per application.** In a menu found by id, each application's items stay together
  under its dimmed name, as title-matched items are today, and the groups come in the order the
  Apps menu lists the applications. Inside a group, items sort by `section:` (as text; items with
  none come first), then `order:` (a number, 0 by default), then as written. Nothing an
  application adds is mixed into another application's group or the shell's own items.
- **Where an item has no home.** With no menu of that id, or without `extend.menubar`, the item
  goes into the application's own submenu (4.9), as a title-matched one does today.
- **A menu item's shortcut, `key:`.** It names an action of its document's `keys:` (ARIADNE.md
  §5.3). The item shows that binding's current key (as the user set it in Controls), and picking
  it runs the item's own `on:`, or the action's when it has none. The key itself runs the action
  as `keys:` already does: only while that application (that instance) has the focus and holds
  `delegate.keys`, and never when the parent binds the key. The shell's reserved keys and the
  backend's (below) win over it: the loader warns, and the item shows the key dimmed.
- **The shell's reserved keys.** `Ctrl+Q` quits the shell, from any application. The backends
  keep their own: F10 (the bar), Alt plus a bar title's letter (tvision), Shift+F10 and the Menu
  key (the right-click menu), and Escape.
- **`ariadne.mounted`.** A document mounted in another (`load:` or `mounts:`) reads `1` at its own
  `ariadne.mounted`, and `0` alone. It is the Runtime's, read-only to programs, so a document can
  hide what the shell already gives it: nicotina's own *Quit* while it is mounted, for one.

### 4.8 Changing the shell's settings: `shares:` and `access.settings`

The shell names the settings an application may change in a new top-level block, `shares:`:

```yaml
shares:
  settings:
    theme: shell.settings.theme
    bell: ariadne.tray.bell
    menu_collapse: shell.settings.menu_collapse
```

- An application holding `access.settings` finds each at `host.settings.<name>` in its own scope:
  a read-write `link:` hole the runtime plants, exactly like one a parent writes by hand (§7.4).
  With `access.settings.read` the holes are read-only.
- A grant may narrow the names: `grants: [{access.settings: [theme]}]`.
- The shell's keys outside `shares:` stay out of reach. A hole grants a subtree (§7.4), so the
  shell shares leaves or small subtrees, never its whole state.
- The shell's Settings window edits the same keys, so a change an application makes shows there
  at once, and the user can put it back.

**As built in SH9** (4.5's asking and withdrawing, 4.7's menus and right-click menus, 4.8;
ARIADNE.md §5.7, §5.30, §6.3, §6.8).

- **`contributes:`** is parsed on a document and on a fragment (`parse_contributes`, loader.cpp)
  into `Widget::contributes`, a `Contributions` of `menus` and `context_menus` (each a
  `ContributedMenu`: a title or id, and its items, parsed as a menu's `items:`), on the root and
  on each mount wrapper. Its `settings:` warns until SH18 adds its pages there. The Runtime lists
  every mount that contributes, in tree order (`WindowsMenuPlan::contributors`, each with its
  scope and the scope of the document that loads it).
- **Menus.** A menu straight in a bar, the document's own or an application's own bar drawn in its
  application menu, takes after its own items each contributor's items for its title: the mounts
  loaded in the scope it is drawn in that run and hold `extend.menubar`, each under a separator
  and its name (a menu item drawn disabled, so it never runs), drawn in its own scope with its own
  functions, so an item runs there and never in the parent's. Alone, the document's own items
  join its own menus, with no name; a title its bars have not got becomes a menu of its first bar,
  after its own. A title the parent has not got, and every title without `extend.menubar`, is a
  submenu of the application's own menu, after its bar's entries.
- **Right-click menus.** A menu with an id takes what the documents loaded in its scope add
  under that id, holding `extend.context_menu`, after its own items, under a separator and the
  name, with `event` bound as for its own. `scene` is the shell's: the scene window SH3's loader
  builds for a mount now has `context_menu: { id: scene }` on its view, which takes what that
  application adds to `scene`; the main view's menu takes what the document itself adds to
  `scene` (the front application's is SH6's) and opens on those alone. A menu now opens only when
  it has items, its own or added, so a `context_menu:` with none opens nothing.
- **`shares:`** (`parse_shares`) on a document or a fragment is `Widget::shares`. A mount holding
  `access.settings` for a name gets `host.settings.<name>` planted as a writable transparent link
  to the key, resolved in the scope of the document that loads it; `access.settings.read` plants
  it read-only (a write lands on the mount's own node). The holes are worked out each frame as the
  walk meets the mount, and before a `mounts:` entry's `init:`: when what it holds or what is
  shared changes, the old ones are cut and the new ones planted, so a withdrawn token takes them at
  the next frame. Refused, with a warning: a name that is not `[A-Za-z0-9_-]`, a key that is empty,
  app-root-absolute or an expression, a name given twice, and an entry at or above the key the
  document's `main_window:` reads `override` from (its `bind:` and `.override`, 4.14; no `bind:`,
  nothing to guard).
- **`grants:`** take `{access.settings: [theme]}` and `{access.settings.read: [...]}`, each its own
  list of names. The outermost document passes on every token it grants, `access.*` and
  `request.*` included, since it is the one that answers them (SH7 passed on only what it held
  alone, so no document could hold `access.settings`; SH18 makes the same change); a mount passes
  on only what it holds, and a document alone still holds no `access.*` token.
- **Asking.** On a `mounts:` slot, `grants: { grant: [...], ask: [...] }` (`grant:` absent: the
  defaults) adds `GrantSet::ask`. An asked token the document asks for is `asking`
  (`MountGrants::asking`) until the user answers, and a required one is `waiting`: the entry is
  held back, not refused, at status `asking`, with what it waits for in its entry's `asking`. The
  dialog (a window the Runtime draws, so every backend has it) puts one application at a time to
  the user: its name, each token in its words (`GrantToken::words`), *Remember*, *Allow* and
  *Deny*. Answers are kept for the run under `<prefix>.ariadne.grants.<key>`, `allowed` and
  `denied` (comma-separated tokens) and `remember`, the key as `ariadne.apps` names the
  application. An allowed token opens the entry again with it, resumed (its `init:` not run
  again); a denied required one refuses it, naming the token; a denied optional one leaves it as it
  is.
- **Withdrawing.** *Permissions...* is in each application's own menu, before Restart, Quit and
  Close. Its window lists, in the table's order, each token the application asked for and each it
  holds, as checkboxes; one it asked for that its slot neither grants nor asks the user for is
  shown, not offered. Unticking writes the token to `denied`, and at the next frame
  (`refresh_withdrawals`) `grants_of` answers with it taken off (`withdraw_tokens`): `(has? ...)`
  in reactive expressions and in programs started from then on, its input and signals (`on_key:`,
  `keys:`, `on_pointer:` and `on_signal:` go with their tokens), its contributed items, its
  settings holes, its tray icons, and its `net.origin` origins as its principal records them. Its
  `on_tick:` starts again, so its `(has? ...)` reads the new grants. Ticked again, a withdrawn
  token comes back at the next frame; an asked token it does not hold is allowed, and the entry
  opens again with it.
- **The mirror** `ariadne.apps.<key>` has `asked` (the grant tokens of its `requires:`) and
  `grants` (what it holds now), comma-separated.
- **Differences from the design above.** Answers are kept per application, by its key, not
  under `shell.grants.<principal>`: every catalog document runs as the `local` principal, so an
  answer per principal would give one application's ask to all of them (Joe, 2026-11-28).
  *Permissions...* is in the application's own menu (4.9), not a submenu of Windows >
  Applications (4.5), whose rows stay toggles. *Remember* is kept with the answers; SH16 saves
  them. A program already running keeps the grants it started with (its `on_tick:` is restarted).
  An asked item is a bare token (no list), and a `load:` asks no one (it warns). FTXUI now draws a
  menu item inside `begin_disabled` dimmed, never focused or run, and its hosted menu and
  right-click models mark it `disabled` for tvision.

### 4.9 The application list

The shell adds to §5.25's applications:

- every `mounts:` entry is an application, with or without a `menubar:` of its own (§5.25 makes
  one only of a mount with a bar). One without a bar gets a menu with its commands alone;
- the menu of the application that has the focus first among the applications, marked;
- *Show in the main view* or *Show in a window* (4.4), *Permissions...* (4.5) and, for a
  `mounts:` application, *Close* beside Quit and Restart;
- a mirror of the application list in the state tree, under the outermost document's prefix:
  `ariadne.apps.<as>.{name, scope, running, front, asked, grants}`, as the feed mirrors itself to
  `notify.*`. The Launcher, the Permissions window and the Processes view read it from there.

**The Apps menu** replaces arigl's Demos menu (gallery mode, §9) and lists two kinds of
application, each with its icon and its name:

- **The catalog's**, the shell's own list (4.1): every entry is listed from the start, and none is
  loaded until the user picks it. Picking a running one brings it to the front. Its menu has
  *Close*, which frees it (4.2), and the entry stays in the list, ready to load again.
- **Opened from elsewhere**: a link from a nicotina post, a file the user opened, a document
  another application asked for (`request.open`). They are listed under a separator while they
  run, and they load and close the same way. They are not in the catalog and need not be, and
  closing one takes it off the menu.

**Application icons.** A document names its icon at several sizes in `meta.icons:`, as a web
page names its favicons:

```yaml
meta:
  name: FE Lab
  icons:
    - { src: icons/fe-16.png, size: 16 }
    - { src: icons/fe-32.png, size: 32 }
    - { src: icons/fe-128.png, size: 128 }
```

- `src` is relative to the document, and a pack (4.12) carries the files, so the shell reads an
  application's icons without running any of it, from the catalog's documents and through
  `(app-info URI)` for the rest.
- The document hosting it chooses how to show an icon and at what size. The shell takes the
  smallest icon at least as large as it needs (the menu's line height times the display's scale,
  or a Launcher tile) and scales it down to fit; when none is that large, it scales up the
  largest. A document with no icons gets one drawn from its name's first letter.
- A menu item takes `icon:` for this (new; a button takes one today, §5.27). A backend that
  draws no pictures (`button.icon` false: the terminals without kitty or Sixel) shows the name
  alone.

**As built in SH10** (ARIADNE.md §6.8 *Icons*, §9 *The shell, in place of the gallery*).

- `arigl --shell [catalog]` (`stage_shell` in arigl's main.cpp) runs `components/shell.ari`,
  found through the component search list, on the catalog named, else `CVC_ARIGL_GALLERY`'s, else
  `<prefix>/share/libcvc-examples/gallery.json`; what follows the catalog is the shell's. Natively,
  `CVC_ARIGL_GALLERY` turns `run` and `snapshot` of a document into the shell on that catalog with
  `--open <the document's slug>` (`gallery::slug_of`), or its absolute path when the catalog does not
  list it. The Demos menu is gone natively; the browser keeps it (below).
- `meta.icons` is `Meta::icons`. `read_app_info` (loader.h) parses a document's `meta:` and
  nothing else, its icons made URIs against its directory, and the document's own `(app-info
  URI)` returns it as a dict (a mounted document's programs get a `PermissionError`; a URL gets
  `{ok: #f}` until SH13 fetches documents).
- A menu item's `icon:` is a picture (`Widget::button_icon`, as a button's) or an icon set
  (`Widget::menu_icons`: a list, or `{ bind: KEY }` read from `KEY.<n>.{src, size}`).
  `choose_icon` (app_icons.h) picks the size for `Backend::menu_icon_px` (ImGui: the font size
  times the framebuffer scale), the image cache scales it, and `Backend::menu_item_with` draws it
  with a `MenuItemLook` (icon, or the letter of `icon_letter`). The capability is its own,
  `menu.icon` (ImGui only), rather than `button.icon`: a backend may draw a picture on a button and
  none in a menu. ImGui draws it in `MenuItemEx`'s icon column, held open by spaces a line wide,
  and a letter on a tile coloured by the letter.
- The shell writes each catalog entry's set at `shell.catalog.<i>.icons` from `(app-info)` as it
  reads the catalog (an entry with no title takes the document's `meta.name`), and lists the open
  applications that are not the catalog's at `shell.others.<k>.{id, uri, title, icons}`, refreshed
  twice a second, under a separator shown only while there are any. `--open` takes a document's
  absolute path or a URI beside slugs. Picking an open entry calls `(app-focus AS)`, which now
  also raises that application's open windows.
- Not built: the Launcher window's icons (its rows are text); `(app-info)` for a document from
  the network (SH13); catalog entries that are programs (the old Demos menu started them natively;
  the shell lists documents only).
- **The browser gallery** still runs the Demos menu (arigl-web, `CVC_ARIGL_GALLERY=/gallery.json`
  and `?doc=<name>`). Moving it to the shell takes: `components/shell.ari` embedded in arigl-web's
  component directory (it is a `cvc://` component already, so `CVC_ARIGL_COMPONENT_DIR` holds it
  once the web build copies `components/` there); `stage_shell` enabled under `__EMSCRIPTEN__`
  with `?doc=` mapped to `--open <slug>`; the catalog's documents and their icons fetched into
  MEMFS before the shell indexes them (each a URL the page's document set already stages, or a
  `doc_fetch` per entry when it is picked, since `(app-info)` reads only local files); the
  `show_in_url` update moved to the shell's front application; and the gallery page's demo picker
  pointed at the shell's Apps menu. Each mounted scene draws in a scene window (SH3), so a page
  that opens one document should give it the main view (SH6).

### The Apps menu as the applications' host (SH19, designed 2026-12-06)

**Why.** Every application, nested ones included, is a title of its own in the bar (§5.25). In
sublevels' shell (cy-pca/sublevels#138) the bar reads `Apps | Settings | sublevels | Hub admin |
nicotina | tx.wtf | ... | Windows`: it grows with each site nicotina signs in to and with the
hub's admin console, each nested application stands beside its owner rather than inside it, and
one application shows in three places (Apps to launch it, its own title for its items and
commands, *Windows > Applications* to quit it). Joe's ask: applications listed under Apps, each
with an expandable menu of what its parts supply. The options weighed (one submenu per
application, the front application's menus swapping into the bar, shared menus with
contributions) are in transfix/libcvc#1732; the choice is the first, with menus by id (4.7)
beside it.

**What the bar becomes.** `shell.ari` sets `app_menus: Apps`, and its bar reads

```
Apps  Settings  Help  Windows                                      [tray]
Apps      Launcher..., Processes..., —, sublevels ▸, nicotina ▸, —, (opened from elsewhere) ▸
          sublevels ▸  Hub ▸ ..., Views ▸ ..., Hub admin ▸ ..., —, Bring to front, Permissions...,
                       Restart sublevels, Quit sublevels, Close sublevels
          nicotina ▸   Sign in to another site, Sign out of every site, —,
                       tx.wtf ▸ (Home ... Sign out, —, Restart tx.wtf, Quit tx.wtf),
                       thistledown ▸ ..., —, Bring to front, Permissions..., Restart nicotina,
                       Quit nicotina, Close nicotina
Settings  Shell settings..., then arigl's host items (Controls..., Show clock, ...), then the
          applications' contributed items by id, grouped
Help      the applications' contributed items by id, grouped
Windows   the shell's windows, then a group per application
```

**Placement, `app_menus:`.** A top-level key of the outermost document, like `windows_menu:`:

- `bar` (the default): each top-level application is a title of the bar, after the document's
  menus, as today. Nesting (below) applies here too, so a nested application is no longer a title
  of its own.
- `false`: no application menus (their commands are still in *Windows > Applications*).
- a title (`Apps`): the applications are submenus of that menu of the document's bar, which is
  made after the bar's menus when the bar has none. They go where its `- app_menus` entry stands,
  else after its items.
- In that menu, `app_menu:` places one application by its mount id, `app: <id>`, a key or an
  expression (`shell.catalog.{i}.id`). While it runs it is that application's submenu, titled by
  the item's label and drawn with its `icon:`; while it does not, it is a plain item running the
  item's `on:` (the catalog's *open*). `- app_menus` then lists only the applications no
  `app_menu:` above it placed. `shell.ari`'s catalog rows become `app_menu:` rows, so the catalog keeps its
  order and its icons, and an open entry is reached in one step.

**Nesting.** An application whose scope lies inside another's is drawn inside its parent's
submenu, never at the top, in every placement, `bar` included. A repeated mount's instances are
its parent's too, shaped by the `load:`'s new `menu:` key:

- `submenu` (the default): a submenu per instance, titled by its name;
- `inline`: the instance's entries straight in the parent's submenu (for a mount that only ever
  has one instance);
- `none`: no menu (a component whose menus its host draws itself). The instance's windows stay in
  the Windows menu.

**Names** are unique among siblings, not across the tree: two sites under nicotina are
`tx.wtf` and `tx.wtf 2`, and a `tx.wtf` under another parent keeps its name. `ariadne.apps.*`
keeps its keys (by scope) and adds `.parent` (the parent application's key, `""` at the top).

**An application's submenu**, in this order:

1. its menu marked `role: app` (`- menu: nicotina` with `role: app`), its items spliced in, so
   there is no `nicotina ▸ nicotina ▸`. Only `role: app` splices: a menu titled like its
   application is an ordinary submenu. Alone, a `role: app` menu is an ordinary menu of its bar.
2. its other bar entries, as submenus, in the order written;
3. the menus it contributes that have no home (4.7), as today;
4. its nested applications and instances, in tree and instance order;
5. a separator, then the commands: *Bring to front* (raises its windows; `(app-focus)`), *Show in
   the main view* or *Show in a window* (4.4), its badge (4.12), *Permissions...*, *Restart*,
   *Quit*, and *Close* for a `mounts:` entry. An instance has no *Close* (it closes with its
   parent's repeat).

`visible_when:` and `enabled_when:` work on everything in it as today, evaluated in the
application's scope, so sublevels' admin item reads `me.admin` in its own state.

**Quit from inside an application.** A mounted document's `on: quit` and `(quit)` quit that
application, the innermost one around the action's scope, as its *Quit* command does; they never
close the shell. The exit code is dropped. Before SH19 they reached the host's `quit` handler,
`AppRuntime::request_close`, which ended the whole shell (checked on master ae7c6fa86: the bare
event passes `bare_event_allowed` for a `local` principal and runs the handler `register_quit`
installs).

**The Windows menu** (ARIADNE.md §5.9) lists the outer document's windows first, then a group per
running application, in the Apps menu's order, under a dimmed header with its name. A nested
application's or an instance's group is headed by its path (`nicotina › tx.wtf`), in place of
today's "tx.wtf: Sign in" prefix. *Windows > Applications* is left out when `app_menus` names a
menu, since the Apps menu holds the same thing; it stays in `bar` mode.

**The shell's own menus.** The shell owns Settings and Help, and no File or Edit:

- **Settings** (`id: settings`) holds *Shell settings...* (the Apps menu's *Settings...* moves
  here). A host's own Settings menu (arigl's: Controls..., Show clock, ...) joins it by title, as
  `add_host_menus` merges a host menu into a document menu of the same title today, so there is
  one Settings.
- **Help** (`id: help`) holds what the applications add to `help` (4.7), grouped per application.

**Backends.**

- **ImGui** (arigl, arigl-web) cascades submenus with `BeginMenu` already.
- **tvision** builds a `TSubMenu` per submenu already (`menu_items_of` recurses), and fewer bar
  titles mean fewer Alt-letter clashes.
- **FTXUI** draws a submenu today as an always-open list under a "Title ▸" header. SH19b makes
  it cascade: in a dropdown, Right or Enter on a submenu opens it as a popup beside its item, Left
  or Escape closes it, as the right-click menu's depth (`ctx_depth`) already does. A narrow
  terminal opens it over its parent, left-aligned.

**Compatibility.** `menubar:` is still the declaration; an application changes nothing to be
hosted. Without `app_menus:` a document's bar is today's, except that nested applications nest.
Title-matched `contributes: menus:` keeps working. sublevels and nicotina need no change; they
can bump `min_libcvc` to take `role: app`, `menu:`, `key:` and `ariadne.mounted`.

**As built in SH19a** (ARIADNE.md §5.25): `WindowsMenuPlan::App::parent`, worked out each frame
by `plan_frame_apps` (the innermost other application whose scope holds its scope), names made
unique among siblings there; `emit_app_menus` pushes the top-level applications, and `app_menu`
draws one: `emit_app_bar` (the `role: app` menu's items spliced first, `Widget::app_role`, then the
bar's other entries), its contributed menus, `push_app_menus` for its children, then under a
separator `app_commands`, which starts with *Bring to front* (the `front:` event: its open windows
raised, and the focus when it takes input). A mounted document's bare `quit` event is turned into
its innermost application's quit in `drain_begin`, and its `(quit)` into `Runtime::quit_mounted`,
taken in `take_app_requests`. `ariadne.apps.<key>.parent` is mirrored.

**As built in SH19b** (ARIADNE.md §5.9, §5.25): `Kind::AppMenus` (the top-level setting, read by
`plan_windows_menu` into `WindowsMenuPlan::app_menus`, and the `- app_menus` entry) and
`Kind::AppMenu` (`app_menu:`, its mount id in `bind`); `emit_app_menus` draws nothing in the bar
for a title, makes the menu after the bar's menus when the bar has none, and otherwise the
document's menu of that title draws them (`emit_hosted_apps`) after its items or at its entry,
leaving out the ones a row placed this frame (`apps_placed_`). A row's icon goes through
`Backend::begin_menu_with` (ImGui: `BeginMenuEx`'s icon column, as `menu_item_with` uses
`MenuItemEx`'s). `Widget::mount_menu` is a `load:`'s `menu:`. `emit_windows_menu_items` groups by
`innermost_app`, with `RepeatedWindow::own_title` for an instance's windows. FTXUI's
`Frame::Type::SubMenu`, `open_subs` and `flush_sub_popups` cascade a dropdown's submenus.
`shell.ari` sets `app_menus: Apps`, writes each catalog entry's mount id at
`shell.catalog.<i>.id` for its `app_menu:` row, lists the applications from elsewhere as rows too,
and has a Settings menu holding *Shell settings...* (arigl's host Settings joins it by title).
`apps/counter.ari`'s menu is `role: app`. Not done: the arigl-web smoke's click through Apps ›
app › item (the page drives no ImGui menu yet); `cvcgl_ariadne_shell_apps` does it natively
(Apps › Clip planes › Close).

**As built in SH19c** (ARIADNE.md §5.3, §5.25, §6.3): `menu_contributions(title, id)` matches a
contributed menu's key against a menu's `id:` when the key is an id (`is_menu_id`), and the plan
keeps the bar's ids (`root_bar_menu_ids_`) so `parent_has_menu` knows the item's home; the loader
sorts a contributed menu's items by `Widget::menu_group` (`section:`) and `menu_order`
(`order:`). `group:` was the design's name, but a map with a `group:` key is a group widget, so
the key is `section:`. A menu item's `key:` is `Widget::key_action`; `menu_item_action` finds the
binding (the document's `key_bindings_`, a mount's `MountGrants::declared_keys`, kept whether or
not it holds `delegate.keys`), reads its key, and hands it to the backend in
`MenuItemLook::shortcut` (`shortcut_shadowed` from `key_bound_above` and `reserved_key`); ImGui
draws it in `MenuItemEx`'s shortcut column, FTXUI right-aligned, tvision as a `TMenuItem`'s
parameter text. `publish_command_line` writes `ariadne.mounted` and warns for each shadowed key;
`mirror_apps` writes the document's `0`. `shell.ari` has a Help menu (`id: help`) with *Keys...*
(the Controls window) and binds Ctrl+Q to quit.

**Later (SH19d, optional).** `app_menus: { in: Apps, front: bar }` adds the front application's
submenu as one more bar title, marked, and the application with the focus is listed first and
marked in Apps (4.9's first list).

**Tests.**

- `ari snapshot` goldens of the bar line, FTXUI and tvision: `shell.ari` on a catalog with two
  applications, one of them a repeated mount, reads `Apps  Settings  Help  Windows` and its tray;
  `apps_demo.ari` (no `app_menus:`) reads today's line.
- `ariadne_runtime_test`, on the recording backend's menu tree: Apps ▸ app ▸ instance ▸ item; a
  nested application under its parent (in `bar` mode too); `role: app` spliced and a same-titled
  menu not; the commands last; names unique among siblings; `menu: inline` and `none`;
  `app_menu:` placing a catalog entry, and its plain item while closed; `visible_when` hiding an
  item; a withdrawn `extend.menubar` moving items; a `help` item grouped and sorted; `key:` shown,
  live only while focused, a reserved key warned and dimmed; `ariadne.mounted`; a mounted
  document's `on: quit` quitting it alone; the grouped Windows menu without *Applications*.
- `ari_run_shell_ftxui` and `ari_run_shell_tvision` (tmux): F10, Apps, an application, an item
  runs; on FTXUI the submenu opens beside its item.
- The arigl-web smoke: the shell with two catalog applications, a click on Apps › app › item
  changes its state, and a window raised from its application's group in Windows.

### 4.10 The Processes view

- **Rows say whose process it is.** `(ps)` and `(inspect)` rows get `scope`: the process's chroot
  relative to its owning document's prefix. It is `""` for the document's own programs and
  `includes.fe` for a mount's. Runtime-started processes already carry their scope
  (`live_actions_`, the mounts' ticks). `process_info` gets it from the process's context. The
  threaded plan's published rows (state-exec-perf S2-Q9) carry it too.
- **`components/dev/processes.ari`** is a window with a table: application (its `scope` looked up in
  `ariadne.apps`), pid, name, status, steps, what it waits on, memory, and a Kill button. Its
  `on_tick:` polls `(ps)` twice a second into its own state, with a cap on the rows. The outermost
  document's rows are named by its `meta.name`. Since SDK-7 and the table's `fill:` it is one
  `type: table` that fills the window: a click on a header sorts the rows by that column (before
  the cap), a click on a row selects it by its pid, and its right-click menu has Kill as well as
  the row's button; a window with a size of its own shows the rows that fit and counts the rest.
  Each row's cpu column is its share of the time since the last poll that the scheduler ran it
  (from `(inspect)`'s `elapsed_time`), and its steps carry an SI suffix (`243k`).
- **What it sees.** It runs on its document's scheduler, so it lists that document's processes,
  every mount's included. Since the threaded plan's S2b a process sees only its owner's, in group
  0 too; the shell's mounts share the shell's owner, so the view keeps them. Another document's
  processes in another execution group come in with S2c, which merges the owner's rows across
  groups.
- **As built in SH0.** `execute_options::owner_root` and `process::owner_root` hold the owner's
  root; `process_scope` writes `scope` from it and the chroot, which the Runtime now records in
  `process::root_path` for every process it starts. Spawned and forked children keep both, the
  cluster's process rows carry `scope`, and `state_value_codec` carries the owner root. The mirror
  has `name`, `scope` and `running` (`front` comes with SH6, `asked` and `grants` came with SH9); its key
  is the scope without its `includes` segments, joined by `_` (`fe`, a repeated mount's `cam_0`),
  and the document's own name is mirrored to `ariadne.name`, from the root widget's `app_name`,
  which the loader sets to `meta.name`. `processes.ari` is a component like the others in
  ARIADNE.md §6.5: a document imports it, includes the window and calls `(processes-step ROWS)`
  from its `on_tick:`.

### 4.11 Budgets

Every application gets a budget of its own from the first mounts (SH1), so a runaway one cannot
stall the shell, local or not:

- **What it bounds:** the steps and the time its programs may use in a frame, and the memory they
  may hold, as the document's lanes bound one document today (`ariadne.limits.*`), counted over
  every process whose scope is under the mount.
- **Defaults by principal**: generous for the catalog's applications, tighter for a document
  opened from a file or the network (4.12). The numbers are settled in SH1 against the examples:
  none of them may hit its default.
- **The user's control:** each application's *Permissions...* has its budget, kept in
  `shell.apps.<as>.budget.*` and saved with the shell's settings (4.13).
- **When an application reaches it,** its processes wait for the next frame, as a document's do
  when they use up its share, and it is not killed. When it stays at its limit for several
  seconds, the shell posts *FE Lab is using all the time it is allowed*, with *Allow more*,
  *Quit* and *Restart*. The Processes view shows each application's share.

A mount in an execution group of its own comes later; it needs processes that can move between
groups (threaded execution Stage 3).

**As built in SH1** (ARIADNE.md §6.8). The scheduler holds a mount to its budget:
`cvc::state_exec::frame_account` (process.h) is a share of each frame that the processes given it
draw on together (`execute_options::account`; `spawn` and `fork` keep the parent's). The async
scheduler charges each step's steps and seconds to it, ends a run at its limit, and parks a
process whose account is spent as `(await)` parks it, at its next pick or right after the step that
spent it; `wake_awaiting()`, once a frame, starts a new frame on every account it has seen. The
Runtime gives every process whose scope is under a `mounts:` entry that entry's account
(`make_action_context`, so its actions and its `on_tick:` resident). Memory: state_exec's
per-process state-write tracker is not fed by the state verbs, so a mount's memory is its
processes' measured heap shares, which the scheduler now measures for a process whose account
has a memory cap (`process::measures_heap`), without a limit of its own; the Runtime sums them
four times a second into the account, and past the cap the account is spent. The defaults
(`Runtime::default_mount_budget`): `local` 100000 steps, 0.025 s and 256 MB a frame, `file:` and
`remote:` 20000 steps, 0.005 s and 64 MB. Settled against the shipped examples
(`AriadneMounts.TheShippedExamplesKeepWithinTheLocalBudget` mounts every one as a catalog
application with a stub scene adapter): the busiest uses 108 steps and well under a millisecond
in a frame, so the defaults leave room for documents far heavier than the examples while a
runaway mount takes at most a quarter of the pump's 200000 steps and 0.1 s. The notice comes
after 3 seconds held; its click opens a Budgets window (Allow more, which doubles the entry's
`budget.*`, Quit, Restart), since a feed entry has one action. The mirror carries
`ariadne.apps.<id>.budget.*` and `principal`, and `processes.ari` lists each application's
share. A static `load:` still shares its document's budget. SH12 counts a sandboxed mount's state
against its memory cap too (4.12, *As built in SH12*).

### 4.12 Documents from the network: the nicotina golden

**The golden.** cy-pca/nicotina, the TX.WTF client written as `.ari` documents, runs as an
application in the shell. Someone posts a link to an `.ari` document. A reader clicks it in
nicotina's feed. The shell fetches the document over https and runs it as an application of its
own beside nicotina, in a scene window, as a browser opens a page: at once, in a sandbox, with a
badge saying where it comes from and whether it is pinned and signed. It asks the reader only
when the document wants more than the sandbox gives. Applications that travel as links are the
start of a software ecosystem, so the shell treats every such document as code from a stranger,
and the user can narrow what it accepts (4.13). That scenario, run end to end, is this section's
acceptance test (SH15).

**What stands in the way today** (checked in the code):

- **The network, its credentials and the end-to-end keys belong to the host, not to a
  document** (`AppRuntime::enable_net`, §10.3). A credential is found by name, so a document
  fetched from a post and mounted beside nicotina could send
  `(http-request "POST" "https://tx.wtf/..." (dict "auth" "txwtf" ...))` and post as the reader.
  The allowlist is shared the same way: it reaches every origin nicotina may.
- A mounted document may call every host verb and function the host registered (§11: the
  provider registry is process-global). Its `data:` paths and scene sources resolve on the local
  disk, and a `python:` block runs CPython (arix, ariglx).
- Only arigl-web fetches a document set from a URL (`doc_fetch.h`, §9.4). A native host has no
  fetcher for one, and nothing checks what is fetched against a hash or a signature.
- nicotina copies any link it does not know (`open-link` in `nicotina.ari`) and never opens one.

**Principals.** Every mount runs as a principal, and every check below keys on it:

- `local`: a document the shell's launcher or catalog named from the local disk or `cvc://`,
  trusted as documents are today;
- `file:<directory>`: a local file the user opened that is not in the catalog, sandboxed as a
  remote document is, with its own directory in place of an origin;
- `remote:<origin>`: a document fetched from a URL, such as `remote:https://apps.example.org`,
  with its publisher when it is signed (below).

The principal is fixed at mount time from where the bytes came; a document cannot name its own.
The shell says which local files are its catalog's: the slot's `catalog:` lists them, or an
entry's `catalog` flag marks it (as built in SH1, 4.2); neither makes a remote document `local`.
What it loads inherits it: a remote document that `load:`s a file from its own origin runs that
file as the same principal and cannot raise it. Below, a *sandboxed* document is one whose
principal is `file:` or `remote:`.

**What a sandboxed document can reach.** Default-deny, as the relay already runs its clients'
programs (`room-run`: the read lane's builtins and a list of allowed names, `server_document.h`)
and as `LaneProcess::allow` does for any program from outside a document:

| Resource | A sandboxed document by default | With a grant (asked for on the sheet) |
|---|---|---|
| Its own state, widgets, windows and scene | yes, under its mount (§7.3) | |
| Another document's state, the shell's | never | the settings the shell shares (`access.settings`, 4.8) |
| Host verbs and functions | only those marked safe for remote principals: the DSL's own, the state verbs, `notify`, the scene's | each other verb by name (`clipboard-set`, `open-url`, `file-pick`, `http-upload`, ...) |
| The network | its own origin, for its files and its API | more origins it names in `requires:` (`{name: net.origin, origins: [...]}`) |
| Credentials | its own, under its principal: its `txwtf` is not nicotina's | never another principal's |
| End-to-end keys, OIDC sign-in | none | its own, under its principal |
| Local files | a `file:` document its own directory; a `remote:` one none, its relative paths resolving in its fetched set; `file://` refused | a file the user picks (`file-pick`) |
| Persistent storage | its own, per principal, with a quota | |
| `python:` blocks, native extensions | refused: the mount fails | never |
| WebAssembly guests (`wasm:`) | yes, sandboxed, under its budget | |
| CPU and memory | a budget of its own per frame and a memory cap (4.11) | |
| Input, menus, tray, right-click menus, Settings | as 4.5 to 4.7 | the tokens of 4.5 |

**Network, credentials and keys per principal (SH11).** The host checks each request against
the principal of the program that makes it; the program's scope tells the runtime which mount it
runs for. The allowlist is per principal: the launcher's (`--net-allow`, `--net-policy`) for
`local` documents, as today; for a `remote:` one its own origin plus what it was granted; for a
`file:` one only what it was granted.
Credentials are kept as (principal, name, origin, token), and a lookup by name finds only the
caller's principal's; the credential file's lines gain the principal. The end-to-end keys and
OIDC sign-ins are split the same way. A local application can also have a policy and a store of
its own: `shell.apps.<as>.net_policy` and `.credential_store`, as `bin/nicotina` passes
`--net-policy fleet.policy --credential-store nicotina` today. This split is needed as soon as the
shell hosts nicotina beside any other application, remote or not.

*As built in SH11:*

- **Who a program runs as** ([`principal.h`](../../inc/cvc/ariadne/principal.h)): a table per
  app of scope to principal. `open_mount` records a mount's principal there (SH1's
  `mount_principal`, with what the shell's entry gives it) before any of its programs is built.
  `close_mount` drops it once the mount's processes are gone, and so does the Runtime's teardown;
  an entry reopened as a new principal (its catalog flag) is recorded again. A scope under several
  runs as the innermost; a `local` one inside a sandboxed one runs as the sandboxed one. Unrecorded scopes, the shell itself among them, are
  `local`. A remote principal is kept in one spelling, `remote:` and the origin as a policy
  writes it.
- **The verbs** (`enable_net`, [`net_host.h`](../../inc/cvc/ariadne/net_host.h)): each program's
  http verbs, `fetch`, `http-upload`, `ws-*`, `net-*`, `oidc-*`, `e2ee-*` and `open-url` are bound,
  as the program is built, to its principal's network (`net_host_access(app, scope)`, from
  `intrinsics_context::root_path`). `local` gets the launcher's, as before. `remote:<origin>` gets
  its origin and `ScopePrincipal::net_origins`; `file:<dir>` only `net_origins`. That list is
  the input from SH7's `net.origin` grants, which `open_mount` records with the principal.
- **Credentials** ([`credentials.h`](../../inc/cvc/net/credentials.h)): one store, one file, one
  lock, seen through one view per principal (`CredentialStore::for_principal`). Each view has its
  own entries, bindings (the launcher's policy binds only `local`'s names) and renewers. The file's
  lines are `<principal> <name> <origin> <token>`, and a three-word line loads as `local`.
- **End-to-end keys**: `local` uses the launcher's store, a sandboxed principal one of its own
  in memory. **Sign-ins**: kept per owner, with its policy and store; another principal's are not
  posted to the global `oidc#NAME` channel. **WebSockets**: a handle is its opener's.
  **Pictures, video and Save** with `auth:`: fetched as the widget's principal
  (`ImageRequest::scope`, `PlayerSource::scope`, `MediaSave::scope`).
- **A local application's own network**: `shell.apps.<as>.net_policy`, `.credential_store` and
  `.e2ee_store`, read as the mount opens, for a `local` mount only. A sandboxed mount that names one
  is refused. A policy alone gets an in-memory store, so its `credential` lines do not rebind the
  launcher's names. A policy that does not load, or binds an origin it does not allow, refuses the
  mount (`set_principal_check`). `shell.ari` takes them from a catalog entry's `net_policy`,
  `credential_store` and `e2ee_store` (paths relative to the catalog), and opens such an entry
  under its slug with them and its catalog flag written first, so it opens as `local`.
- **A relay per principal** (transfix/libcvc#1683, libcvc 4.0.13; ARIADNE.md §9.8.3). A mounted
  application's `relay:` block is joined as it opens (`Runtime::set_mount_hook`, AppRuntime's
  `add_mount_hook`; `attach_relay`'s pool in
  [`relay_session.h`](../../inc/cvc/ariadne/conference/relay_session.h)). The choice between one
  connection and one per mount follows the credentials: a connection is shared by the
  applications whose principal, principal's network (`net_policy`, `credential_store`), relay,
  room, CA and token or credential are the same. So `local` catalog applications share the
  document's connection, or each other's, and are one participant to the relay (sublevels' hub
  and nicotina under one `txwtf.<host>` sign-in); a local application with a store of its own, or
  another token, has its own; a sandboxed one always has its own, with its principal's
  credentials and allowlist, never the host's flags or `env:`/`file:` secrets. Each
  application's mirrors are linked under its own scope, its `relay.status` is its own, and
  `room-call` finds its connection by the caller's scope (`room_call_client::for_scope`).
  - An application whose block says `relay: { optional: true }` (transfix/libcvc#2031) opens
    whether its relay is there or not. With no URL (and, for a `local` one, no `--relay`), its
    `relay.status` is `none` and nothing is dialed. A relay its join could not reach is dialed
    again from the frames, with `unreachable: …` in its status until it joins. Without the key,
    either one refuses the mount, as before. Its `relay.status` is written as it opens, before
    its `init:`.
- **Left for later**: `data:` entries still read over the launcher's allowlist into the one shared
  store (with SH12/SH13's fetching). Keeping a sandboxed program off the other global `#` channels
  is SH12's.

*As built in SH12* ([`sandbox.h`](../../inc/cvc/ariadne/sandbox.h), ARIADNE.md §10.3 "The
sandbox"). What is enforced, for a mount whose principal is `file:` or `remote:` (and what it
mounts or loads in turn):

- **Host verbs, default deny.** Each program's environment is closed as it is built
  (`Runtime::Impl::sandbox_env`, from `finish_context`, the init lane and a spawned child's): the
  intrinsics are bound again over any provider's, and every host verb or function not on
  `sandbox_safe_verbs()` and not granted is bound to one that raises a `PermissionError` naming it
  and the principal. The safe list: `has?`, `notify`, `notify-clear-all`, `raster-*`, the mount
  verbs (which refuse for a mounted document; `app-request-view` is answered by its
  `request.main_view` token and the override, 4.14), and the network verbs SH11 binds to its
  principal (`http-get`, `http-request`, `fetch`, `ws-*`, `net-allowed?`, `net-auth-*`). An
  async verb's `-async` form is safe, or granted, as its plain form is.
  `(has? NAME)` is false for a denied one. **The list per principal** is `ScopePrincipal::host_verbs`, from the
  entry's `shell.apps.<as>.verbs`, which only the shell's document writes; a required `requires:`
  entry naming a denied verb refuses the mount, an optional one does not. A mount inside a
  sandboxed document gets no verb that document lacks (it writes its own `mounts:` entries). A
  call the static scan sees to a denied verb is not refused at mount: it raises when it runs.
- **Processes.** `(ps)` and `(inspect)` are confined to the processes under its scope (every mount
  shares the Runtime's owner, so the owner rule alone did not); `(kill)`, `(pause)`, `(resume)`,
  `(set-priority pid p)` and `(get-priority pid)` of another's raise (the priority verbs since
  threaded execution's S2c, which made them reach other groups), and of a pid its scheduler does
  not have give `#f` or nil, or raise for one the host's `foreign_pid` names another's (SH17's
  `ari-sandbox`); at most `kSandboxMaxProcesses` (64) live at once.
- **The global `#` channels** (SH11's open item): `channel_policy::sandbox` in state_exec refuses a
  `/`-global and every `#` channel but its own tick and its own async replies, from `msg-send`,
  `msg-recv`, `msg-pending`, `(await)` and `(await-all)`, a forged channel future included; and a
  channel future must name a key under its own root. An async call's reply channel now ends in a
  random part (async_host.cpp), so a program that sees its own reply channels cannot name the next
  one, a local program's included.
- **Files.** The principal is worked out before the loader reads a byte (`MountRequest::principal`,
  `files_root`), and the loader resolves every document, `load:`, `import:` and colour table
  through `sandbox_uri_refusal`: a `file:` document's own directory and below, a `remote:` one's
  origin and fetched set (`files_root`, SH13's), `cvc://` and `cvcpkg://`; `file://`, `state://`,
  another origin and a path outside are refused. A nested mount's URI must pass its sandboxed
  parent's check first. A refused `load:` is an empty group with the reason in its warnings; a
  refused `import:` is skipped with a warning. A granted `(data-load)` is checked as a `data:`
  entry is, for place and format, at the call (a `PermissionError`), and its request is a
  stranger's (`DataSpec::sandbox`), so what is fetched is checked too.
- **Formats.** `sandbox_formats()` is the list above, by extension and the data decoders that may
  read each. Before a sandboxed mount runs anything, its `data:` entries and its scene's files
  (`source: { file }`, an SDF's mesh, a material's texture, an asset's source), its own and its
  `load:`s', are checked for place and format; one off the list, or a dataset made by a generator,
  refuses the mount, named. A mesh source that is the built-in Stanford bunny (`stanford.bunny`,
  any `.bunny` path with no scheme: `sandbox_builtin_mesh`) is not a file and is not checked; the
  shipped bunny documents and the scene_windows golden's volume window use it. A picture or a
  video is checked as it is fetched (`media.cpp`: the image cache and `fetch_bytes`, so the FFmpeg
  player too): its URI and extension, then its bytes' signature (PNG, JPEG, MP4) before a decoder
  sees them; a refusal fails the widget and is posted once.
- **`python:`** in any fragment of a sandboxed mount refuses it (the loader), on every host.
- **Budgets.** SH1's defaults already were tighter for `file:` and `remote:` (20000 steps,
  0.005 s, 64 MB a frame, against 100000, 0.025 s, 256 MB). SH12 makes the memory cap hold a
  sandboxed mount's state too: its subtree is weighed once a second (`sandbox_state_bytes`: names,
  values and 256 bytes a node, links not followed, past 20000 nodes over any cap) and added to its
  processes' heap.

Not enforced yet:

- `data:` https entries still go through the launcher's allowlist into the one shared store, and a
  `remote:` document has no local files until SH13's fetcher sets `files_root` (SH13).
- The read lane's functions (a widget's reactive expressions) are not filtered: they are the pure
  `kReadLaneBuiltins`, which reach only the state its widgets may already bind.
- A static `load:` refused by the sandbox leaves an empty group rather than refusing the mount.
- A sandboxed mount's datasets are not counted against its memory (they live in the shared store),
  and a process parked over its cap keeps what it holds until the user quits it.
- Everything runs in the shell's process: a reader's memory bug is still the shell's (SH17).

*As built in the SH12 follow-up* (2026-11-30; SH17-Q14; the escapes the SH17 design's survey found
in the code, each now with a test in `ariadne_sandbox_test` that failed before it):

- **The app root.** A sandboxed document names nothing at the app root (`/`), which holds the
  shell's keys: a widget's bind there stays in its own scope, as its programs' keys do
  (`Runtime::Impl::resolve_at`; the refusal posted once); a `state:` seed or a `load:`'s `link:`
  target there is left out, named, by the loader (`sandbox_root_refusal`), and `seed_state` and
  `wire_holes` skip one wherever it came from; a scene node's bind there (`visible:`, an opacity,
  a clip's offset, `source: { data }`, a `repeat:` key, a custom node's settings, the clock's keys)
  refuses the mount; and a `/` lock key raises for a sandboxed program, strict or not
  (`check_global` reads `channel_policy::sandbox`).
- **What a native reader is handed.** A `.glb` read from memory resolves no external texture, and
  a stranger's model (`model_read_options::untrusted`: a sandboxed dataset's, and a sandboxed
  scene's models, which `SceneNode::sandbox` marks) reads no texture file at all and decodes an
  embedded one only as PNG or JPEG by its bytes, never by its format hint. A sandboxed dataset
  (`DataSpec::sandbox`, part of its store key) is checked again once fetched: an archive or a
  compressed file is not unpacked, and each file is checked by the name it arrived under (a
  redirect's, an archive's). A heightfield's DEM is one of the scene's files. `mesh_lab`'s and
  `fe_lab`'s `source.file`, which the document's programs may write, is checked as it is read.
  A sandboxed node's relative file is its own directory's or nothing: it never falls back to the
  working directory as a trusted node's does (`resolve_node_file`'s `sandboxed`), and an SDF's
  mesh is read as a stranger's too. An MP4 is an ISO base media file of a video brand, so an AVIF or
  HEIC picture no longer passes as one, and arigl-web's player checks a sandboxed video's URI and
  format and its local bytes' signature (`make_browser_player`).
- **Its lifecycle.** Quit stops the children its programs spawned or forked, as Close did; a
  sandboxed mount's `init:` runs within its memory cap. Still open (the libcvc workstream): a closed
  mount's datasets stay bound in the shared store, which has no unbind; the init lane runs on the
  host thread with no owner and no account of its own, so a sandboxed `init:` can still hold the
  shell's frame for up to its 5 s (SH17c runs it in the child).

*A link through a read-only hole* (2026-12-08; found by reading the code for SH17's links inside
the mount, `ARIADNE_SHELL_SH17.md` 5.4). A `load:` inside a sandboxed document that linked what it
loads read-write to the document's read-only settings hole (`link: {s: {to: host.settings.theme,
mode: rw}}`) wrote the shell's setting in process: a write through a writable transparent link
followed the whole chain of links, whatever each link on it allowed. A write through a chain now
lands on its terminal only when every link on the chain writes through, and is refused at the
first that does not, a read-only or an opaque link (`state::resolveWriteLink`, a
`read_only_error` naming it): on the link, below it, atomically, as data, as a tree, or as a
widget's seed. Out of process the shell's gate already refused it where the write lands; one
whose chain passes a read-only link and ends inside the mount, which it took, is refused there
too (`MountWriteGate::check_apply`, "a write through a read-only link"). A write straight on a
read-only hole still stays on the hole. Tests: `ariadne_sandbox_test`'s
`ALinkThroughAReadOnlyHoleDoesNotWriteItsTarget` (failed before), its out-of-process twin in
`ariadne_sandbox_programs_test`, and `state_writable_link_test`'s chains past a read-only and an
opaque link.

**Untrusted bytes in native readers.** A sandboxed document's datasets, scene sources, pictures
and videos are a stranger's bytes handed to native readers: VTK's, the mesh and image decoders,
the media player. Those are not memory-safe. So a sandboxed document may load only the formats
the shipped documents already load, and anything else is refused with a notification:

- documents: `.ari` and `.aria` (below);
- pictures: PNG and JPEG;
- models: glTF (`.glb`), OFF, and PLY and STL (added 2026-12-21 for ariadne-components' earth,
  whose globe and sphere are PLY files: each names no other file and is read from its bytes as a
  stranger's, as a `.glb` is). Not `.obj`, `.gltf`, `.dae` or `.fbx`: each can name another file
  (an `.obj` its `.mtl`), which Assimp's read from memory still opens from the disk, wherever the
  name points (its `MemoryIOSystem` hands any name but its own to the file system);
- volumes: RawIV and MRC;
- contours (`.contour`, `.ser`, `.cvcc`) and VolumeGridRover point classes (`.vgr`);
- JSON, a heightfield's `terrain.json` among it, and PDB molecules (`.pdb`, and PDBx/mmCIF's
  `.cif` and `.mmcif`);
- video: MP4;
- cvcpkg data packages, which the registry's SHA-256 checks (§5.17).

These readers are fuzzed in the order of their exposure: the media player (FFmpeg) first, then
the image decoders, the glTF and mesh readers, the volume readers, the YAML parser and the zip
reader. Running each sandboxed principal out of the process is the strong answer (SH17). The
browser host, arigl-web, has the browser's sandbox around all of it already.

*As built in SH12*, the fuzzing started: `src/cvc/tests/fuzz/` holds one libFuzzer harness per
reader, in that order: `fuzz_media_ffmpeg` (FFmpeg from memory as the player opens it, its seed a
fragmented MP4 its own encoder makes), `fuzz_image_decode` (`decode_image` and
`decode_image_animation`), `fuzz_data_model` (the data store's mesh decoder: `.glb`, and since
2026-12-21 `.ply` and `.stl`, through the in-memory model reader, `.off` through libcvc's),
`fuzz_data_volume` (RawIV and MRC through the volume decoder), `fuzz_ari_yaml` (yaml-cpp and the loader, `load_string`) and `fuzz_archive`
(`cvc::archive::unpack`, which SH13's strict `.aria` reader builds on). Each makes its own seeds
in code. Built with `CVC_FUZZ_LIBFUZZER=ON` (clang) each is a libFuzzer target with
AddressSanitizer; otherwise each links a small deterministic mutator, and ctest runs a smoke pass
of 200 mutations (`fuzz_<name>_smoke`, label `fuzz`) on every platform. The FFmpeg harness is
behind `CVC_FUZZ_FFMPEG=ON` until a build with FFmpeg's headers has compiled it. What has run: the
five others' smoke passes on Windows (MSVC Release, 300 mutations each, no crash). Not yet: a
long libFuzzer campaign with sanitizers, a CI job that runs one, and the FFmpeg harness compiled.

**Links and fetching (SH13).**

- **Recognising an Ariadne link.** The media type the server sends decides first:
  `application/vnd.cvc.ari+yaml` for a document and `application/vnd.cvc.aria+zip` for an
  archive (the names are settled in SH13, section 6). When the type is generic
  (`application/octet-stream`, `text/plain`, or none), the path's extension decides: `.ari` or
  `.aria`. `(app-open URL)` makes the decision itself, so the application that asks need not
  know (below). `http://` is accepted for `localhost` only, for tests. Other sources come through
  the same fetcher later: `cvcpkg://` (a registry package, checked against the registry's SHA-256
  as a `data:` package is, §5.17) and a relay's world pack (OW5k).
- **A post's application attachment.** Ideally a post says what it links to: an attachment with
  the URL, the pin and the publisher, and the shell's badge and sheet show them. That is a TX.WTF
  change (its post model and API). A naked link in a post's text works too: it opens with a
  warning that it is unpinned, or unsigned.
- **A pin.** A fragment pins the content: `https://apps.example.org/orrery/main.ari#sha256=<hex>`,
  the hash of an `.ari` file, or of an `.aria`'s manifest. A fragment never reaches the server,
  so the link works in any client, and the shell refuses bytes that do not match.
- **Fetching a single `.ari`.** The shell fetches it with `doc_fetch` (§9.4), which arigl-web uses
  today: the document and every file it names relative to itself, from its own origin only. The
  files go in a cache directory per principal and content hash and run from there, as an
  installed set does. The native fetcher is new; the browser keeps its own. A pin on the main
  document does not cover the files it names; an archive does.
- **`.aria` archives.** A zip archive of the original `.ari`, the documents and data it refers to,
  and a manifest, `aria.manifest`, that describes them: the format's version, the entry
  document, the entry's `meta` (name, version, icons), and every file's path, size and SHA-256
  (the fields of OW5k's world-pack index, transfix/libcvc#1470, so one checker serves both). A
  pin and a signature cover the manifest, and the manifest covers every file, so compressing the
  archive again changes neither. `ari pack DIR` writes one. Zip readers are a classic place for
  attacks, so the shell's is strict:
  - the archive holds exactly the manifest's files, the manifest and the signature, nothing else;
  - no absolute path, `..` segment, link, duplicate name, or entry outside the central directory;
  - each file's size is checked before it is inflated and its hash after;
  - the total inflated size and the number of files are capped.
- **Signatures.** An `.aria` may carry `aria.sig`: an Ed25519 signature over the manifest's bytes
  and the id of the key that made it. The key is a signing key of the publisher's own, published
  on their TX.WTF account beside the end-to-end identity key that accounts already publish
  (`identity_key_ed25519` in `GET /e2ee/keys/{username}`, §10.8), never that key itself, so the
  two uses stay apart. The shell shows a verified publisher only when the key is bound to the
  account. A signature by a key the account has rotated out opens with a warning label, *signed
  with a retired key*; the rest of what rotation means is still to be agreed (section 6). An
  unsigned document opens, marked *unsigned*, unless the user turned on *Refuse unsigned
  documents* (4.13).
- **Updates.** A pinned link always runs the same bytes. An unpinned one is fetched again when
  it is opened; if it changed and asks for more than before, the sheet asks again.
- **The cache** is content-addressed, so a pack posted twice is fetched once. It has a size cap,
  and the Launcher lists what it holds.

*As built in SH13* (ARIADNE.md §9.4 "Packed" and "From a link"):

- **Recognising** ([`doc_link.h`](../../inc/cvc/ariadne/doc_link.h), `link_kind`): the two media
  types above decide first; `application/octet-stream`, `binary/octet-stream`, `text/plain` or no
  type leave it to the extension, as does a YAML type for an `.ari` and a zip type for an `.aria`
  (servers that map the extensions to those). Anything else is `other`, and nothing is opened.
- **Fetching** natively: a `mounts:` entry whose `uri` is `https://...` (or `http://` to
  localhost) goes to `AppRuntime::load_link_mount`, which fetches it on a thread of its own and
  returns `pending` until it lands; the Runtime shows the entry as `fetching` and asks again each
  frame, so the shell's frame never waits on the network. It needs the host's network on (`--net`)
  and reaches the link's own origin only (`http_doc_fetcher`: a policy of that one origin,
  redirects included), whatever the launcher's allowlist says: the shell's `allow:` and settings
  (SH14) are what narrow which links open. The entry keeps its `https://` URI, so the Runtime's
  principal for it stays `remote:<origin>`; the files load from the cache, recorded as
  `ScopePrincipal::files_root` for SH12's sandbox. A pinned link already in the cache opens at
  once, its pin checked again (an `.ari`'s bytes; an `.aria`'s manifest, its signature and each
  file's size), with nothing fetched. `<entry>.source.*` carries the kind, URL, pin, SHA-256,
  signature, signer, publisher and whether it came from the cache, for SH14's badge.
- **The cache** (`DocCache`): `<root>/<principal>/<sha256>/`, the SHA-256 of the `.ari` or of the
  `.aria` manifest. A set is written into a fresh directory and renamed into place, so another
  process never reads half of one. An unpinned `.ari` whose imports changed under the same main
  document replaces its set. 1 GiB by default, the sets used longest ago going first;
  `DocCache::list` is what a Launcher lists (the Launcher's page itself is SH14's).
- **`.aria`** ([`aria.h`](../../inc/cvc/ariadne/aria.h)): `aria.manifest` is text, `aria 1`, then
  `entry`, `name`, `version`, `description`, `publisher` and `icon <size> <path>` items, then one
  world-pack index line per file (`parse_world_pack_line`, `world_pack_entry_matches`, shared with
  `world_pack.h`). The reader's rules are the four above, made exact: no directory, special file,
  name a Windows disk cannot hold, two names told apart only by case, encryption, data
  descriptor, zip64 or archive comment, and every local header must agree with its directory
  entry. `ari pack DIR [--sign KEYFILE] [--publisher NAME]`, `ari pack --new-key KEYFILE`, `ari
  pack --check FILE.aria [--pin SHA256]`.
- **Signatures**: `aria.sig` holds `key <hex>` (the signing key's Ed25519 public key, which is its
  id) and `signature <hex>` over `cvc-aria-manifest/v1`, a zero byte and the manifest's bytes. The
  publisher is the manifest's `publisher` line, so the pin and the signature cover it too. The
  outcome is `unsigned`, `verified` (a key the publisher's account lists), `retired` (one it lists
  as rotated out), `unbound` (a valid signature no account lists, or no publisher named), `wrong`
  (refused) or `unchecked` (a build without OpenSSL's Ed25519). The accounts' lists come through
  `AppRuntime::set_publisher_keys`; fetching them from TX.WTF is the attachment's server change
  (section 6, item 3).
- **Not yet:** the browser's mounts of a link (arigl-web still fetches only its page's document,
  §9.4); `cvcpkg://` and a relay's world pack through the same fetcher.

**Opening, and the sheet (SH14).** By default the shell opens a document from a file or the
network as a browser opens a page: at once, sandboxed as above, with its badge, without asking.
It shows a sheet first, before the document runs any program, its `init:` included, only:

- when the document asks for more than the sandbox and the defaults give: a token, a host verb,
  another network origin;
- when the user turned on *Ask before opening documents from files or the network* (4.13).

A pinned link whose bytes do not match is refused outright, with no sheet to answer. The sheet is
the shell's own window, drawn at the top of the stack (SH2 makes that hold), so no application can
draw over it or imitate it. It shows:

- the document's `meta.name` and description, marked as the document's own words;
- where it comes from: the origin, and whether the link pinned it;
- who published it: the verified publisher, or *unsigned*;
- who asked to open it: "posted by @user, opened from nicotina", from the request (below);
- what it asks for, in words: each token beyond the default, each host verb, each network origin,
  and its size;
- *Allow*; *Open without them*, when everything it asks for beyond the defaults is optional;
  *Cancel*; and for a signed document *Always trust this publisher*, which keeps the answer with
  the shell's settings (4.13), so that the sheet comes back only when the asks grow.

A running remote application carries a badge the shell draws in its window's title and in its
menu: its origin and how far it is trusted (pinned, signed, unsigned). *Permissions...* (4.5)
lists what it holds. Close ends it. Its state and storage stay under its principal until the user
clears them.

**Opening from inside an application: `request.open` (SH14).** nicotina must not mount the
document itself: a mount of nicotina's would be its child, inside its scope. It asks the shell:

- A new token, `request.open`, lets a document ask its shell to open a document as the shell's
  own application. With it, `(app-open URI (dict "from" TEXT))` from a mounted document is not a
  mount. It is a request to the nearest enclosing document with a `mounts:` slot, which applies
  its own `allow:` and settings and opens the document as above, naming the requester on its
  badge and on any sheet ("opened from nicotina"). The new application is the requester's
  sibling: neither reaches the other's state.
- `app-open` is an async call (§10): it holds the calling program until the shell knows what the
  URI is (its media type, then its extension), and returns `{opened kind error front}`. `kind` is
  `ari`, `aria` or `other`; for `other` nothing is opened, so the requester treats the link as it
  would any other. That way nicotina need not guess from the URL.
- An application already open on the URI is the answer, and it comes to the front, as
  *Windows › its group › a window* does: the keys go to it, and its open windows are raised.
  `front` says so, and is true only when its windows were raised. So a "go there" button does
  what it says whether or not the other application was open. A sheet or prompt the user is
  answering keeps the keys: the match is raised behind it, where the host can raise a window
  without the focus (transfix/libcvc#2029).
- Without the token, or with no enclosing `mounts:` slot (nicotina run on its own),
  `(has? "request.open")` is false, and nicotina copies the link as it does today. So nicotina
  runs the same in the shell and outside it.
- The shell takes a request only within a second of the requester's own input (a click or a key
  in its window, or a link it drew), as a browser allows a pop-up, and drops it otherwise. The
  second counts to when `app-open` is called, not to when it returns.
- `(app-info URI)`, under the same token, has the shell fetch a document's metadata without
  running anything: `{kind name description icons origin pinned publisher size}`, or why it
  could not.

*As built in SH14* (ARIADNE.md §6.8 "Opening documents from files and the network"):

- **Who opens this way.** A `mounts:` slot opts in with `opening: { bind: <key> }` (the shell's is
  `shell.settings.opening`), whose literal fields (`open: any | catalog`, `ask`,
  `refuse_unsigned`) are the defaults for the leaves the subtree does not hold
  (`MountsSpec::opening`, an `OpeningSpec`). Its entries whose principal is `file:` or `remote:`
  open by it (`MountSlot::opening`); the catalog's (`local`) never see a sheet or a badge. A slot
  without `opening:` opens as SH1 to SH13 built it, so every document and test that mounts a file
  from its own directory runs as before.
- **Before a byte is read**, *only catalog applications* refuses the entry, named ("it is not one
  of this shell's catalog applications"). Answers kept under the entry's id for another URI (the
  sheet's `consent`, below) are cleared, so a different document at the same id is asked afresh.
- **Once it is read and before any of it runs** (`Runtime::Impl::open_by_opening`, called where
  SH9 holds a `waiting` entry back), *Refuse unsigned documents* refuses one whose signature is
  not `verified`, `retired` or `unbound` (an `.ari`, a local file, an unsigned `.aria`, or
  `unchecked` on a build without Ed25519). Then the sheet's asks are worked out: the tokens its
  slot puts to the user that it asks for (SH9's `asking`, optional ones included), and the host
  verbs it names in `requires:` that a sandboxed document may not call (not on the safe list, not
  in the entry's `verbs`), each with no answer yet; `net.origin` lists the origins it names. With
  none, and *Ask before opening* off (or the user let this URI open before), it opens at once. A
  publisher on the trusted list (its name when the signature is `verified`, or its key when
  `verified` or `unbound`) whose recorded asks cover these is answered as before and opens without
  the sheet; asks that grew bring the sheet back. Otherwise the entry is held: status `asking`,
  no wrapper, nothing run (its `init:` included), `asking` listing the tokens and `verb:<name>`.
- **The sheet** is a window the Runtime draws (`emit_sheet_window`, id `_opening_sheet`) after
  every other, raised when a new document asks, one document at a time, built from text and
  buttons, so ImGui, FTXUI and tvision draw it alike. It says, in order: the document's name and
  description, marked *In its own words*; where it comes from (the origin and whether its link
  pinned it, or the file's directory); who published it (*Published by: alice (verified)*, *Signed
  with a retired key*, *Signed, but no account lists its key*, *Unsigned: no one vouches for it*);
  who asked to open it (*Opened from Feed: posted by @bob*, from the entry's `requested_by` and
  `from`); what it asks for (each token in SH7's words, each verb as *call (notify-list)*, each
  required one marked *it does not open without this*), or that it asks for nothing beyond the
  sandbox; and its size (the fetched set's files, or the files it parsed). Buttons: *Allow*,
  *Open without them* (only when everything it asks for is optional), *Cancel*, and for a signed
  one whose slot binds its settings *Always trust this publisher*. Allow and Open without them
  write the answers where SH9 keeps them (`ariadne.grants.<id>.allowed` and `denied`, a verb as
  `verb:<name>`) and `consent` (the URI let open); the entry opens again with them at the next
  reconcile, resumed, and an allowed verb joins its principal's `host_verbs`. Cancel removes the
  entry: nothing of it ran, and nothing opens. Always trust this publisher allows and appends
  `trusted.<n>.{publisher, key, asks, name}` to the slot's settings. SH9's ask dialog leaves an
  entry the sheet holds to it.
- **The badge** (`sheet_badge`): its host (or *a file in <dir>*), *pinned* or *unpinned* for a
  link, *signed by alice* / *signed with a retired key* / *signed, its publisher not verified* /
  *unsigned*, and *opened from <requester>*. Written to the entry's `badge`, appended to the title
  of each of its windows (`Plain [a file in C:/apps, unsigned]`, the title only: the window's
  identity stays its id), and drawn as a disabled first line of its application menu, so the
  document can neither write nor hide it.
- **`request.open`**: a mounted document's `(app-open URI [OPTS])` and `(app-info URI)` are async
  verbs of their own (`bind_open_verbs`, bound in every group as `file-pick` is), which the
  document's own synchronous ones are not: `(app-open URI [AS [ARGS]])` still writes an entry and
  returns its id. Without the token both raise a `PermissionError` naming it, as before. Each
  frame the Runtime puts in a gate (`OpenGate`, per Runtime) which applications hold the token,
  the slot their requests go to (the first `mounts:` slot of the nearest document around them)
  and where their relative URIs resolve; and each action the user's input starts in an
  application (a click, a key, a field's edit, a link it drew, a key routed to it; not a hover, a
  pointer leaving, or a host's or a test's program) stamps that application's last input. At the
  call, on the program's thread, a request more than `OpenGate::kInputWindow` (1 s) after its own
  input is answered `{opened #f, error "dropped: ..."}`; a URI that is not a link must be one the
  requester may read itself (`sandbox_uri_refusal`: a `file:` requester its own directory, a
  `remote:` one nothing local), so a page cannot open the user's files. The frame answers the
  rest (`pump_open_requests`): a link through the host's prober (`Runtime::set_link_prober`;
  AppRuntime's `probe_link` starts or reads the very fetch an entry for the link makes, so the
  entry written next opens from it, fetched once), a local document by its extension. `kind` is
  `ari`, `aria` or `other`; for `other`, or an error, nothing is written. Otherwise the entry goes
  in the requester's slot with `requested_by` (its name) and `from` (the request's text), or the
  one already open on that URI is the answer, and it opens beside the requester (`includes.<id>`
  of the same document) through that slot's `allow:`, `opening:` and sheet. `app-info` returns
  `{ok kind name description icons origin pinned publisher signature size error}`, reading the
  fetched set's `meta:` and running nothing; it is not held to the input rule.
- **An application already open** (transfix/libcvc#2029). When the requester's slot has an entry
  on the URI already and its application is running, `pump_open_requests` brings it forward
  through `Runtime::Impl::bring_to_front`, which the Windows menu's *Bring to front* (4.9, SH19)
  now calls too. The focus goes to it (`ariadne.focus`; its keys, when it holds
  `delegate.keys`), each of its open windows has its `tree.<id>.raise` written, and the answer is
  `{opened #t kind "ari" error "" front #t}` (for an `.ari`). `front` is #t only when windows were
  raised. When none was, the answer is `{opened #t ... front #f error "not raised: ..."}`, with
  the reason:
  - a sheet or prompt is showing and the host cannot raise a window behind one (below);
  - none of its windows is open;
  - or the host draws no windows.
  Every other answer has `front #f` too:
  - a new entry: the shell writes it and raises nothing, and it opens as any entry does, after its
    sheet when it asks for more;
  - an entry whose application is not running (quit with its *Quit*, held on its sheet,
    refused);
  - a dropped request: the input rule is checked at the call, before any match is looked for;
  - and an error.
  Only the requester's own slot is searched, so a request raises nothing outside it.
- **Behind a sheet or prompt.** While one shows (`prompt_showing`: the sheet, SH9's or SH18b's
  ask, a §5.32 dialog, the file picker, or a document's modal window), the match is raised behind
  it. The focus does not move, and its windows' raise keys are kept in `raise_behind_`.
  - At the next frame each of those windows is drawn after `Backend::raise_next_window` (new): to
    the front without the focus. A backend that can do this says so with
    `Capabilities::raise_behind`. ImGui (arigl, arigl-web) brings the window to the display front
    with no `SetNextWindowFocus`. FTXUI (`ari`) raises it in its stack and leaves `focus_win`.
  - The sheet or the ask showing is raised again in the same frame, after every document window.
    A dialog, the file picker and a modal window go over the rest every frame, as before.
  - A raise behind that the frame does not draw is dropped then, so it never takes the focus
    later.
  - tvision (FTXUI's hosted mode) hears only of a raise with the focus (`HostedWindow::raise`,
    answered with `select()`), so it has no `raise_behind`. While a sheet or prompt shows, the
    match stays where it is there, and the answer has `front #f` and its reason.
- **The shell** (`components/shell.ari`): its slot grants `request.open` beside
  `request.main_view` (each only lets an application *ask*; the shell answers each request), asks
  the user for `delegate.keys`, `delegate.pointer`, `extend.menubar`, `extend.context_menu` and
  `net.origin` (a catalog application in SH9's dialog, a document from a file or a link on its
  sheet), and has `opening: { bind: shell.settings.opening }`. Its Settings window has an *Opening
  documents* page (4.13).
- **Hosts.** The sheet, the badge and the settings page are widgets every backend draws, and the
  logic is the Runtime's, so `ari` (FTXUI, and tvision through FTXUI's hosted mode) opens,
  asks and refuses as arigl does. In the browser (arigl-web), by design (no browser build was run
  for SH14): the sheet, the badge and the settings are the same Runtime code; there are no signals
  to pass on; credentials and end-to-end keys live in memory only, per principal; and a mount
  opens only what the page's own fetched set holds (its document set in MEMFS), since the browser
  fetches no link for a `mounts:` entry yet (SH13's *Not yet*). So `request.open` there opens a
  document of that set, and a link is not opened until the browser's mounts of a link are built.
- **Differences from the design above.** `(has? "request.open")` answered from the grants alone: a
  document that held the token through a `load:` with no `mounts:` slot around it got an error
  from `app-open` ("there is no mounts: slot around it"), not a false `has?` (SH15 made it the
  design's: *As built in SH15*). *Always trust this
  publisher* is kept with the shell's settings for the run; the sheet has no *Remember* (SH16 saves
  the trusted list and the answers). SH18's *ask* answer to `(app-request-view "main")` is still a
  notification, not the sheet. The Launcher's cache page (`DocCache::list`) is not built.
- **Tests.** `ariadne_opening_test`: the loader's `opening:`; a document that asks for nothing
  opens with no sheet and its badge in its window's title; one that asks shows the sheet before
  its `init:` runs, and Allow opens it holding what it asked for; a host verb on the sheet, allowed
  by name; Cancel removes the entry and runs nothing; Open without them; *Ask before opening*;
  *Refuse unsigned* and *only catalog applications* each refuse; a slot without `opening:` opens
  as before; `request.open` opens the requester's sibling, named on its badge, neither reaching
  the other's state; a request with no input before it, or with its input over a second before
  the call, is dropped; a non-document comes back `other`; `app-info`; no token is a
  `PermissionError`; an application already open in the slot comes to the front with `front` true
  (a new entry answers `front` false, and one with every window closed `front` false with its
  reason), not for a request with no input in the last second, not for one open in another slot,
  and behind the sheet or a prompt without the keys, or not at all, `front` false, on a host that
  cannot raise behind one; on FTXUI it is raised behind the sheet, which keeps the focus, and on
  tvision it is not raised and the answer says so (`cvcgl_imgui_app_open_front` does ImGui's, and
  `cvcgl_imgui_windows_menu` and `ariadne_ftxui_test` each backend's raise without the focus); a
  file outside a sandboxed requester's reach is refused; a trusted publisher
  opens without the sheet until its asks grow; a requested link is fetched once and opens as its
  origin's principal; two apps keep their own settings, sheets and input; and the real
  `shell.ari` in FTXUI (the sheet answered with a click, the settings page) and tvision's framed
  sheet. `ariadne_sandbox_test` checks `app-open` and `app-info` on the safe list.

**nicotina's part** (cy-pca/nicotina, once SH14 is in):

- `open-link` sends a link it does not follow itself (not a profile, hashtag or post of its own
  site) to `(app-open href (dict "from" <the post's URL and author>))` when
  `(has? "request.open")`, and copies it when the answer's `kind` is `other`, or without the
  token, as now.
- `nicotina.ari` asks for `{name: request.open, optional: true}`. The shell's entry for nicotina
  grants it, with nicotina's `fleet.policy` and credential store as its own (SH11).
- A post's application attachment (above), once TX.WTF has one, shows as a chip: the
  application's icon, name and publisher, and whether it is pinned and signed. A plain link may
  show one too, from `(app-info href)`.

**The golden test (SH15)**, one form in each repository:

- **libcvc**, `shell_remote_golden`: a local https server, with a test certificate, serves two
  signed `.aria` archives (a document with a scene, an import and a dataset; one asks for nothing
  beyond the defaults, the other for `delegate.keys`). A fixture feed document stands in for
  nicotina: posts whose links' `on_link` calls `(app-open ...)`. The shell runs the feed with
  `request.open` granted. It checks that:
  - a click on the first opens it at once, with no sheet, as the feed's sibling, principal
    `remote:https://localhost:<port>`, its scene window drawn (an image golden) and its badge
    saying *pinned, signed*; the second shows the sheet first, which the test answers;
  - it cannot read the feed's state or the shell's; its `(http-get ... (dict "auth" "txwtf"))`
    finds no credential while the feed's still works; a request to any origin but its own is
    refused;
  - a busy loop in it keeps to its budget, the shell's frame time holds, and the shell posts its
    notice;
  - an archive served as `application/octet-stream` is still recognised by its `.aria` extension,
    and a link to a plain page comes back as `kind` `other`;
  - each of these is refused: a tampered file under a pinned link; an archive with a `..` path, a
    duplicate entry, or more inflated bytes than its manifest says; a `python:` block; a format
    off the list (with a notification); an unsigned archive while *Refuse unsigned documents* is
    on;
  - an unsigned archive opens marked *unsigned* while that setting is off, and one signed with a
    retired key opens with its warning label;
  - a `request.open` with no click before it is dropped;
  - Close takes it away, and a second click opens it from the cache.
- **nicotina**, `tests/shell.sh`: nicotina runs inside `shell.ari` against `stub_txwtf.py`, with
  a post linking to the same pack, and the test checks the same opening and the same credential
  isolation through nicotina's own card.

*As built in SH15* (the libcvc part; nicotina's is in cy-pca/nicotina, below):

- **`shell_remote_golden`** ([`shell_remote_golden_test.cpp`](../../src/cvc/tests/shell_remote_golden_test.cpp)),
  one test per item of the list above, each on two hosts: `runtime`, the Runtime with a backend
  that draws nothing and logs what it would (a host that draws scenes, as arigl does), and
  `terminal`, FTXUI as `ari` draws it, clicked where its screen shows the text. Both run the real
  `components/shell.ari`, whose catalog opens the feed as a `local` application with a network
  policy and a credential store of its own, as `bin/nicotina` runs nicotina; the feed signs in
  (`capture_auth`) and its posts' links call nicotina's `open-link` from `on_link:`. Two more:
  two apps open the same link each from its own fetch and cache, and only a client that trusts the
  test's authority reaches the site.
- **The fixtures** ([`shell_remote_fixture.h`](../../src/cvc/tests/shell_remote_fixture.h)): the
  applications (`main.ari` with a scene, `lib/panel.ari` imported, `data/sun.off` a dataset its
  scene draws), packed and signed with SH13's `pack_aria` and a key made in the test, and
  alice's account listing it and a key she retired (`set_publisher_keys`); the hostile archives
  built byte by byte with SH13's raw zip writer, now shared (`aria_test_zip.h`); the site; the
  feed; the catalog.
- **https** ([`local_https_server.h`](../../src/cvc/tests/local_https_server.h)): the
  localhost server's certificate is made as the test runs, an authority of its own and a server
  certificate it signed for `localhost`, 127.0.0.1 and ::1, held in memory. The app's client
  trusts that authority through `cvc::net::make_http_client({ca_pem})` (new: `HttpClientOptions`,
  libcurl's `CURLOPT_CAINFO_BLOB`; ARIADNE.md §10.3), so the principal is
  `remote:https://localhost:<port>`. A build without libssl skips the golden.
- **`request.open` with no slot around.** It now holds only where there is a `mounts:` slot
  around the holder to open a document in (`grant_holds`, `held_at`), as designed above.
  nicotina's `main.ari` loads `nicotina.ari` and grants it the token; on its own `main.ari` is the
  outermost document, which grants any token, so `nicotina.ari`'s `(has? "request.open")` was
  true there, and a click would fetch the link only to be told there was no slot. Now it is false,
  `app-open` raises naming the token, and nicotina copies the link as before; in the shell the part
  holds it and its request opens beside the application
  (`AriadneOpeningRequest.ALoadedPartHoldsRequestOpenOnlyWithASlotAroundToOpenIn`).
- **`ari snapshot --click TEXT`** (repeatable; `host_cli.h`): after its frames, a click where each
  TEXT is drawn, the left button pressed and released as a terminal reports it, then the wait for
  what it started; a TEXT no frame shows fails the snapshot. A document that answers only the
  user's own input (`request.open`) can be tested without a terminal: nicotina's `tests/shell.sh`
  uses it (`ari_snapshot_click`).
- **What `snapshot` waits for** (`AppRuntime::idle`, `settle_and_render`): a dataset loading
  too (`DataStore::loading`), and after the frame it draws, any work that frame started (a mount
  opening, an open request answered, the opened document's datasets and `init:`). Before, a
  snapshot of the shell could end before its catalog (a `data:` entry) had loaded, or before an
  opened archive's dataset had (`AriadneData.AHostIsNotIdleWhileALoadRuns`).
- **Without GL.** A `mounts:` entry whose document lists `{name: gl.scene, optional: true}` now
  opens on a host that draws no scene (`ari`), without its scene, as a `load:` runs there (4.3);
  one that does not say so is refused as before (`AriadneMounts.AnOptionalSceneOpensWithoutIt...`).
  The golden's applications list it, so every non-image check holds on the terminal too.
  `ari_run_shell_remote_ftxui` and `_tvision` (`src/ari/tests/shell_remote_tmux_test.sh`, Linux,
  where tmux is) run `ari run --net shell.ari` in tmux against an archive `ari pack` signed,
  served over http from localhost: a click opens it at once with its badge in its title, its
  dataset loaded; a page comes back as `other` and the feed copies it.
- **The image** (`cvcgl_shell_remote_golden`, cvcGL): the real shell in arigl's runtime,
  offscreen; the test clicks the feed's link with ImGui's own pointer, and the opened
  application's scene window is compared with `src/cvcGL/test/golden/shell_remote.png` (made
  under Mesa llvmpipe), within `cvcgl_ari_golden`'s tolerance. Only the window's work area is
  compared: its title carries the badge, whose origin has the server's port.
- **What the list became in the code.** An archive the strict reader refuses (a tampered file
  under a pin, a `..` path, a duplicate entry, a stream that inflates past the manifest's size)
  is refused when the shell looks at the link, so `app-open` answers the feed `{opened #f, kind
  aria, error}` and writes no entry; a document refused once its archive is open (a `python:`
  block, a format off the list, unsigned while *Refuse unsigned documents* is on) gets a
  `refused` entry and the shell's *Not opened* notification, which names the format. The busy
  loop is the application's own `on_tick:`; the notice is 4.11's ("... is using all the time it
  is allowed"). Close is the application menu's *Close <name>*.
- **Not done:** the attachment chip (it waits for TX.WTF's attachment, section 6); a refusal of
  the first kind is told to the requester only, not posted by the shell.

### 4.13 The shell's settings, and where they are kept

The shell's Settings window has a page of its own:

| Setting | Default | What it does |
|---|---|---|
| *Hold background applications' worlds* | off | a world stops stepping while its scene is drawn nowhere (4.4) |
| *Open* | any file or link | or *only catalog applications* (4.2, 4.12) |
| *Ask before opening documents from files or the network* | off | the sheet comes before every sandboxed document, not only one that asks for more (4.12) |
| *Refuse unsigned documents* | off | an unsigned document from a file or the network is not opened (4.12) |
| *Main window* | a 3D scene | or a picture, a video, a colour, or a gradient at an angle (4.14) |
| *Applications may take over the main window* | ask me | or always, or never (4.4, 4.14) |
| *FPS* | off | the main view's frame rate in the main window's top-right corner (4.14) |
| Trusted publishers | none | the publishers the user chose to always trust, each removable (4.12) |
| Each application's *Permissions...* | its defaults | its grants, its budget, and holding its world (4.4, 4.5, 4.11) |
| Each application's own page | while it runs | the settings it adds when it loads (4.14) |

The settings live in the shell's state (`shell.settings.*`) for the run.

*As built in SH14*: `shell.ari`'s Settings window (Apps > Settings...) is the page, every row a
widget each backend draws, and each choice of a few values a combo box, one line of the page (radios
until TH5, when the page had grown to some 1400 px):

- *Main window* and *May take over the main window* (`shell.settings.main_window.*`, SH18);
  *Pause applications whose scene is not shown* (`shell.settings.hold_background`, SH3), the row
  above as *Hold background applications' worlds*;
- **Opening documents**: *Open* (`shell.settings.opening.open`: `any`, Any file or link, or
  `catalog`, Only catalog applications), *Ask before opening documents from files or the network*
  (`.ask`), *Refuse unsigned documents* (`.refuse_unsigned`), and *Trusted publishers*: each
  `.trusted.<i>` by its `name` with a Remove button (`shell-untrust`, which moves the later ones up;
  the count is `shell.trusted`, refreshed twice a second), or a line saying there are none. The
  slot's `opening: { bind: shell.settings.opening }` reads them each time a document opens, so a
  change applies from the next one; one already open stays open;
- each application's *Permissions...* stays in its own menu (SH9), and its own pages are listed
  below (`app_settings:`, SH18).

Nothing is written to disk: a restart starts from the defaults until SH16 saves `shell.settings`.

Saving them across runs (SH16):

- **Natively**, a file in the user's config directory beside the credential store (§10.3):
  `$XDG_CONFIG_HOME/cvc/shell/<shell's name>.settings`, or `~/.config/cvc/shell/...`, and
  `%LOCALAPPDATA%\cvc\shell\...` on Windows. It holds trust decisions, so it is written as the
  credential file is: owner-only, replaced whole, and refused when another user owns it or others
  can write it.
- **In the browser**, the wasm file system lives in memory and goes with the page, so the file is
  kept in the browser's storage for the page's origin. Cookies would persist too, but a cookie
  rides along with every request to the origin and holds 4 KB, so the shell uses IndexedDB
  (Emscripten's IDBFS mounts it as a directory) or `localStorage`. Either lasts as long as the
  user keeps the site's data.
- An application's own storage (per principal, 4.12) is kept the same way, under its principal.

**As built in SH16** (ARIADNE.md §5.31, *Kept across runs*;
[`saved_settings.h`](../../inc/cvc/ariadne/saved_settings.h)).

- **What a document keeps.** A top-level `saved:` names the keys whose leaves outlive the run (a
  key or a list; the outermost document's names its own file's, a `mounts:` entry's its record's,
  below, and a `load:` module's warns). `shell.ari` has
  `saved: [shell.settings]`, so every setting under it is kept: the main window and the override
  (SH18), *Pause applications whose scene is not shown* (SH3), and SH14's settings and trusted
  publishers, which SH14 keeps under `shell.settings` too (see *The split with SH14* below). With
  `saved:`, each application the document's `mounts:` open has a record, found again by its
  principal and its document's URI made absolute (never by its id: another document opened under
  the same id gets nothing). The record holds its answers while *Remember* is ticked
  (every leaf under `<prefix>.ariadne.grants.<key>`: allowed, denied, remember, and SH14's
  `consent` beside them), its budget
  (`shell.apps.<as>.budget.*`, 4.11), the values its `contributes: settings:` pages bind or edit
  (4.14), relative to its scope, and the leaves under its own `saved:` keys (below).
  *Permissions...* gained the same *Remember* box as the asking dialog, writing the same key, so a
  withdrawal is kept the same way.
- **An application's own keys** (transfix/libcvc#2030). A `mounts:` entry's document may have a
  `saved:` of its own, as it would run alone: the loader carries it on the entry's wrapper
  (`Widget::saved`, a `load:` module's warns as before), the Runtime hands it to AppRuntime with
  the record's other keys (`Runtime::KeptApp::saved`, under its scope), and its leaves are kept in
  the record's `leaves`, relative to its scope. They go back only in the call made the first time
  it opens in a run, after its `state:` seeds and before its `init:` (made now for an application
  with neither, when it has `saved:` keys), over its seeds, and only under the keys its `saved:`
  names then, whatever the record says. The outermost document's leaves never hold them, so the
  shell's own settings stay its own, and they are kept up to `kSavedAppMax` (256 KB, keys and
  values together; past it the last that fit stay, with a warning once), so a mounted application,
  a sandboxed one included, cannot grow the file past `kSavedTextMax` and stop the shell's own
  from being written. `(has? "saved.mounted")` holds while the outermost document's
  settings are kept (a store, and a `saved:` block it could read), so an application can tell its
  user whether what it keeps will last (the sublevels hub client's favorites, which it said lasted
  only until it closed).
- **The format.** One JSON text per document (`cvc-saved-settings/1`): `leaves` (relative key to
  value) and `apps` (principal, uri, answers, budget, values, leaves), keys sorted, so the same
  settings write the same text. Reading it back takes only keys that are plain state paths and
  string values, and the runtime writes back only leaves under the document's `saved:` keys, an
  application's values only under its own scope, and an application's own leaves only under its
  `saved:` keys, whatever the file says. A record's `leaves` came in #2030 in the same format: a
  file without them reads as before, and a libcvc before #2030 reads a file with them, leaving them
  out.
- **Natively**, `file_settings_store`: `<config dir>/shell/<meta.name>.settings`, the config dir
  being the credential store's (`%LOCALAPPDATA%\cvc` on Windows, else `$XDG_CONFIG_HOME/cvc` or
  `~/.config/cvc`). It is written through the credential store's own writer
  (`src/cvc/net/private_file`: a temporary file beside it, 0600 and synced on POSIX, renamed over
  it), and checked before it is read by a new `private_file::check_writable_by_owner_only`: on POSIX
  its owner is the user and neither group nor others may write it; on Windows its owner is the
  user (or the Administrators group or SYSTEM, which own what an elevated process makes) and no
  allow entry in its access list gives write access to anyone else. A refused file is neither read
  nor written over, and the load says why. (The credential store's own check, which also refuses
  a file others can read, is unchanged; the settings hold no secret.)
- **In the browser**, `browser_settings_store`: the page's `localStorage`, key
  `cvc.settings.<meta.name>`, for the page's origin. `localStorage` rather than IDBFS: the text is a
  few kilobytes and is read once before `init:`, and `localStorage` is synchronous, where IDBFS needs
  an asynchronous `syncfs` before the document could load (decision 5 below, settled). The C++ side
  allocates the buffer the text is copied into, so no build has to export `_malloc`.
- **When.** `AppRuntime::set_settings_store` turns it on; `ari run` and `arigl` (window and
  terminal) do, with `--settings-dir DIR` to move the file and `--no-saved-settings` to keep
  nothing; `snapshot`, `check` and `test` never do, so their pictures do not depend on a user's
  settings. `load()` writes the kept leaves back after `state:` and before `init:`, over the
  seeds; a key the host set before the load (`--set`) keeps its value. Each application's record
  goes back through `Runtime::set_app_opening` as its entry opens, before its answers are read (so
  it opens holding what was allowed and the sheet does not ask again), and again after its
  `state:` seeds and before its `init:` (its values over its seeds). What changed is written,
  whole, at most four times a second from `drain()` and when the runtime goes;
  `AppRuntime::save_settings()` writes at once. Nothing is a static: each AppRuntime keeps its own
  store and text, and two apps in one process keep apart (tested).
- **The split with SH14** (agreed with the SH14 session when both started, 2026-11-30): SH16 owns
  the persistence (the format, the stores, load and save, the ownership checks) and keeps whatever
  is under `shell.settings` and the answer, budget and page subtrees that exist; SH14 owns its new
  settings (*Open*, *Ask before opening documents*, *Refuse unsigned documents*) and the trusted
  publishers, and writes them under `shell.settings`, so they are kept with no further work. SH14's
  sheet writes its answers and `consent` to the same answers key (it has no *Remember* of its own;
  the asking dialog's and *Permissions...*'s decide whether they are kept). Merged (SH14 first), an
  entry opens in this order in `open_mount`: SH14 clears the `allowed`, `denied` and `consent` that
  another document left at the id, keeping its *Remember*; then SH16's `set_app_opening` puts back
  this document's own record (a *Remember* alone does not count as this run's answers, so it does
  not stop them); then the request is built, holding them. SH14's rebuild of the request after its
  clear went, as the request is now built once, after both.
- **Differences from the design above.** An application's "own storage" is its settings pages'
  values: there is no other per-principal storage yet. Trusted publishers are kept as SH14 writes
  them under `shell.settings`. The browser test is node's Web Storage, not a browser: two node
  processes on one `--localstorage-file` stand for two loads of the page.
- **Tests.** `ariadne_saved_settings_test`: the format and what it refuses to read back; the file
  owner-only and replaced whole; a file others can write refused and not written over (POSIX
  modes; on Windows an access-list entry for Everyone); the settings surviving a restart (back
  before `init:`, over a seed, `--set` winning, nothing outside `saved:` written back); a drain
  writing what changed; nothing kept without `saved:`; an application's answers, budget and values
  coming back as it opens (it opens holding the remembered token), not for another document at
  the same id, its own coming back when it takes an id from another document in a slot with
  `opening:` (after SH14's clear), and its answers dropped when *Remember* is unticked; an
  application's own `saved:` keys (#2030) kept in its record and back over its seeds before its
  `init:`, a key outside them (or a tampered record's) not written back and dropped, the cap
  keeping what fit last while the shell's own are still written, another
  document at its id getting none, the outer document's leaves holding none and the tree holding
  each only under its scope, an application with neither `state:` nor `init:`, `saved.mounted`
  with and without a store and a `saved:` block, and the same document alone keeping its keys in
  its own leaves as before; two apps keeping apart; the
  real `shell.ari`'s settings across a restart; the flags. `ariadne_saved_settings_web_test`
  (Emscripten, ci.yml's wasm-guests job): the store is `localStorage`, and a second node process on
  the same `--localstorage-file` reads back what the first kept, before `init:`, a mounted
  application's own keys too. `ari_run_saved_mounted` (Linux, tmux): the issue's `child.ari` run
  alone and mounted under `outer.ari`, each `ari run --settings-dir` twice.

### 4.14 Application settings: the main window, taking it over, and applications' own pages

Joe's ask (2026-11-27): the shell has settings where the user sets options for the whole
application. At a baseline:

- **the default main window** shows one of a 3D scene (the default), a picture (a desktop
  background), a video, a flat colour, or a gradient between colours at an angle; a picture or a
  video fills, fits, stretches, tiles or is centred;
- **the user decides whether an application may take over the main window**;
- **an application gets an entry point for adding its own options when it loads**, above all one
  that takes over the main window.

*The main window* is what the user sees behind every window: the GL window's whole area under the
menu bar, which today is always the main view (the outermost document's `scene:`). The *default
main window* is what it shows while no application has taken it over (`front:` empty, 4.4).

**Where the settings live.** In the outermost document's state, as every shell setting is (4.13):
`shell.settings.main_window.*` in `shell.ari`, for the run, and saved across runs with the rest of
`shell.settings` by SH16. The subtree is the whole of it: no copy is kept anywhere else, the
runtime reads it each frame from the state tree, and a change shows at the next frame. Saving the
subtree's leaves and writing them back restores the main window exactly.

A document names the subtree in a new top-level block, `main_window:`. Its literal fields are the
defaults for leaves the subtree does not hold, so `shell.ari` needs no `init:` to seed them:

```yaml
main_window:
  bind: shell.settings.main_window      # read from here each frame
  show: scene                           # the defaults, for leaves the subtree does not hold
  override: ask
```

| Leaf | Values | Default |
|---|---|---|
| `show` | `scene`, `image`, `video`, `color`, `gradient` | `scene` |
| `image.src` | a URI (§5.11), a local path, or a published image's name | none |
| `image.fit` | `cover` (*Fill*: aspect kept, cropped), `contain` (*Fit*: all of it, the colour around it), `fill` (*Stretch*; `stretch` is accepted), `tile` (its own size, repeated from the top left), `center` (its own size, centred) | `cover` |
| `video.src`, `video.fit` | a video URI (§5.13) or a local path; `fit` as `image.fit` | none, `cover` |
| `video.loop`, `video.muted` | `1` / `0` | `1`, `1` |
| `color` | a colour as §5.26 writes one (`r,g,b`, `#rrggbb`) | `0.09,0.10,0.12` |
| `gradient.colors.<i>` | colour `i`, from 0, as many as are set in a row | `#2b3a55`, `#0b0f18` |
| `gradient.at.<i>` | where colour `i` sits along the gradient, 0..1 | spread evenly |
| `gradient.angle` | degrees, as CSS's `linear-gradient` takes them: 0 runs from bottom to top, 90 from left to right | 180 |
| `override` | `never`, `ask`, `always` | `ask` |
| `fps` | `1` / `0`: the main view's frame rate in the top-right corner (below) | `0` |

- **Literal.** A document without settings writes the fields in the block itself (`show: gradient`,
  `gradient: { angle: 135, colors: ["#2b3a55", "#0b0f18"] }`) and leaves out `bind:`.
- **Only the outermost document's.** The main window is the shell's; a mounted document's
  `main_window:` is ignored with a warning. An application changes what the main window shows
  only by taking it over (below).
- **Who may change them.** The user, in the shell's Settings window (its *Main window* page), and
  the shell's own programs. An application only through `shares:` and `access.settings` (4.8), and
  only what the shell shares: a theme application might be shared `show`, `color` and `gradient`.
  `override` is never shared: it is the user's answer to applications, so SH9's `shares:` refuses
  an entry at or above the key `main_window:` reads `override` from. *Agreed, not built yet*:
  [ARIADNE_SHELL_SH18b.md](ARIADNE_SHELL_SH18b.md) adds the user's own permission, an application
  holding `request.main_window` asking with `(app-set-main-window LOOK)` and the user answering,
  remembered per application, shown and revoked in *Permissions...*.
- **A canvas** (*designed, not built*): [ARIADNE_CANVAS.md](ARIADNE_CANVAS.md) section 5 adds a
  sixth kind, `show: canvas`, a display list the outermost document keeps in its state and draws
  behind every window, with pointer handlers of its own; SH18b's LOOK refuses it, and an
  application shows one only by taking over the main view.
- **Themes** (*designed, not built*): [ARIADNE_THEMES.md](ARIADNE_THEMES.md) adds an *Appearance*
  section above this one (a theme's colours, style and fonts, dark, light or following the system)
  and `show: theme`, the chosen theme's own look for the main window; SH18b's LOOK refuses it too.
- **The frame rate** (Joe, 2026-12-26: an *FPS* checkbox in the shell's display settings, and the
  live frame rate of the main rendering in the top right, in a monospace font). `fps` is the
  user's, as `override` and `change` are: the Settings window has it as *FPS* with the main
  window's options, it is kept across runs with the rest of `shell.settings`, it is no literal
  field of the block, and a LOOK cannot name it. While it is on, the backend draws the main view's
  frame rate (` 60.0 fps`) at the main window's top right, below the menu bar: over the main
  window and the main view, under every window and menu, taking no input.
  - *What it measures.* The host's frame clock, `Runtime::frame_clock`: the steady clock read at
    the top of each `render()`, which a host calls once for each frame it draws (arigl and the
    browser builds from the main render window's ImGui pass, so once a main-view frame; the
    terminals once a repaint), or the time the host pinned (`set_frame_clock`: `ari snapshot`, and
    AriRuntime's fixed clock, which then read their nominal rate). Never a document's ticks or its
    world's steps. Frames are counted over a quarter of a second, and each count is blended into
    the shown number with a quarter-second time constant (`FrameRateMeter`, `frame_rate.h`), so it
    changes four times a second without flickering; a frame a second or more late is shown as it
    is, and a clock that goes back starts the count afresh. It is measured whether or not it is
    shown, so it is right as soon as it is turned on.
  - *Where.* ImGui (arigl, arigl-web, ariglx-web) draws it on the background draw list, on a plate
    of the window colour, in the monospace font's regular face (`ImGuiOverlay::monoFont(io, 0)`,
    ARIADNE_THEMES.md 3.5: the system's, else Liberation Mono, else the bundled DejaVu Sans Mono;
    a context without it draws the current font with each character in a cell as wide as its
    widest digit). FTXUI draws it in the cells at the right end of the row
    below the menu bar, cleared to the terminal's own colours; tvision at the right end of its
    desktop's top row. A terminal's frame is a repaint, at most `RunOptions::fps` a second (20 by
    default), so that is the most it reads, and less shows the terminal falling behind.
  - *The mirror.* `ariadne.main_window.fps` holds the number (one decimal, as text) while it is
    shown, and is empty otherwise. Only the Runtime writes it: a value written there by anything
    else is put back at the next frame.

**How each kind is drawn.** The Runtime reads the block once a frame, before the menu bar, into a
pure description (`MainWindow`, in a new `main_window.h`), resolves its picture, and hands the
backend `Backend::draw_main_window(...)` ahead of every window:

- **`scene`** draws nothing: the main view draws the document's `scene:` as today, with its own
  `scene: background:`. `shell.ari` gets a small scene of its own (a ground and a sky gradient), so
  the default main window is a 3D scene and not an empty view. On a host without a scene (`ari`),
  `scene` shows `color`.
- **Every other kind covers the main view**, so the host stops drawing it: `AppRuntime` tells the
  scene adapter (`SceneAdapter::show_main_view(bool)`), and cvcGL turns the main renderer's drawing
  and its camera input off. The scene stays realized and its world runs on; other views of it
  still draw. The document's right-click menu over the main view (§5.30) still opens.
- **`color`** fills the area. It is also what shows around a `contain`ed or `center`ed picture,
  through a picture's transparent pixels, while a picture loads, when it failed, and where a host
  plays no video.
- **`gradient`** is CSS's linear gradient: a line through the centre at `angle`, as long as the
  area's corners need (|W sin a| + |H cos a|), so the first colour reaches one corner and the last
  the opposite one; between the colours it blends in sRGB. ImGui draws one band per pair of
  neighbouring colours, each a polygon clipped to the area with a colour at each vertex, which is
  exact for a linear blend.
- **`image`** loads through the Runtime's picture cache as a `background:`'s does (§5.11, §5.12),
  fetched as the outermost document's principal (`local` for the shell), and is drawn as that
  picture's published texture. `tile` and `center` draw it at one picture pixel per display pixel.
  `tile` draws a quad per tile, so it does not depend on the texture's wrap mode. An animated GIF
  or WebP moves.
- **`video`** plays on a player of its own, as a video `background:` does (§5.13): silent and
  looping unless the leaves say otherwise, its newest frame published as an image and drawn as
  `image` is, with `video.fit`. It plays only while it is shown, and pauses while an application
  has taken over the main window.
- **Where.** ImGui draws it on the background draw list (`ImGui::GetBackgroundDrawList()`), under
  every window, as `room_view` draws its overlay. The browser builds draw it the same way, and play
  the video with the browser's player. FTXUI draws it behind everything, where its host background
  (`set_background`) goes, and tvision, an FTXUI backend in hosted mode, draws it as its desktop.

**On a host without GL** (rule 3 in section 1). The Runtime asks the host's capabilities before it
draws, and what the host cannot draw falls back to the colour, so the shell never fails over a
setting. Nothing is refused: the main window is the shell's own, and a setting written on one host
is read on every other.

| Kind | arigl, the browser | `ari` (FTXUI, tvision) | Falls back, when |
|---|---|---|---|
| `scene` | the main view | not drawn | the colour, without `gl.scene` |
| `video` | its frames | not drawn | the colour, on a terminal (`term`), and while no player plays it |
| `image` | real pixels | real pixels on a kitty, Sixel or iTerm terminal (`raster.bitmap`), half-blocks on any other colour terminal | the colour, without `raster.bitmap` or `ui.color` |
| `gradient` | exact bands | each half-block cell its place's blend | the colour, without `ui.color` |
| `color` | the colour | the colour in every cell | nothing drawn, without `ui.color` (a mono terminal) |

- **What is drawn is mirrored** to `ariadne.main_window.shows` (`scene`, `image`, `video`, `color`,
  `gradient`, `none`, or empty without a block), so the Settings page can say *This host cannot
  show that here: it shows the colour instead*, and keep the user's choice for the hosts that can.
  How the picture or video is doing is mirrored to `ariadne.main_window.status` (`loading`,
  `ready`, `failed`) and `.error`, so the page says *The picture could not be shown* and why.
- **A link the user types goes past the allowlist** (Joe, 2026-12-09: "Yes, unless policy
  forbids"), as an address bar's does: what the user committed in the page's field, or what the
  saved settings brought back, is fetched from any origin, with no credential. An application's
  fetches, and a value a program wrote into the leaf, keep to the allowlist. The operator keeps
  the user's links to it with a policy line, `user-links allowlist` (docs/ARIADNE.md §10.3). With
  the network off nothing is fetched. In the browser a server that does not send CORS headers
  cannot be read by the page; a host whose policy names the hub's media relay
  (`media-relay URL NAME`, docs/ARIADNE.md §10.3; SH18b §8) gets those through the hub.
- **The Settings page and the applications' pages are widgets every backend has** (a radio, a
  combo, a text field, a checkbox, a colour field, a slider, and `app_settings:`'s sections, a rule
  and a title where there is no collapsing header), so they work in FTXUI and tvision as in arigl.
- **Tested without GL** in `ari`'s backends and on the AppRuntime stand-in: the fallback for each
  kind, FTXUI's cells for a colour, a gradient and a picture, tvision's desktop, and the real
  `shell.ari` in FTXUI with its Settings window and an application's page.

**Taking over the main window.** The setting is the one 4.13 listed as *Applications may ask for
the main view*. It works inside the grants model, without widening it:

- **The grant says who may ask; the setting says how the user answers.** An application asks only
  if it holds `request.main_view`: it asked in its `requires:`, and the document that loads it
  granted it (`grants:` on the `load:` or the slot, 4.5). `override` decides the answer to each
  request. Neither widens the other: `always` gives nothing to an application without the token,
  and the token gives nothing while `override` is `never`.
- **Asking.** `(app-request-view "main")` from the application's programs returns `granted`,
  `asked` or `refused`. `(app-request-view "window")` gives the main window back, and is always
  granted. The grant is read when the request is made: one withdrawn while the application runs
  refuses its next request, and an application a request put in front goes back.
  - Without the token: `refused`.
  - `never`: `refused`, with nothing posted.
  - `always`: `granted`. The application becomes the front application (the document's `front:`
    key, 4.4).
  - `ask`: the shell asks the user with a notification, *FE Lab asks to take over the main window*,
    whose action is *Allow*, and the call returns `asked`. Allow makes it the front application.
    The answer is kept for the run, so its later requests are granted at once. A second request
    while one is waiting posts nothing more. Dismissed, it stays where it is, and may ask again.
    SH14's sheet replaces the notification and adds *Remember*, which SH16 saves under the
    application's principal. (SH14 built the sheet for opening documents; this answer is still
    the notification.)
- **The user is never gated.** The shell's own `(app-view AS main)` and an application menu's
  *Show in the main view* are the user's choice, whatever `override` says.
- **Changing the setting.** Set to `never`, an application that took the main window by request
  goes back to its window at the next frame; one the user put there stays. `ask` and `always`
  change nothing until the next request.
- **The mirror.** `ariadne.apps.<key>.front` and `ariadne.apps.<key>.main_view` (`asked`,
  `allowed`, `refused` or empty) let the Launcher and the Permissions window show it.
  `ariadne.apps.<key>.attention` is `1` while an application waits for the focus that its own
  request, a raise of its window or its new window did not take (spec §6.1, rule 2).
- **How the work splits with SH6.** SH18 builds the gate: `front:`, `(app-request-view)`,
  `(app-view)`, the answer to each request and the mirror, which 4.4 designed and SH6 listed.
  SH6 draws the front application's scene in the main view, its menu's *Show in the main view*
  and *Show in a window*, the scene window hidden while it is in front, and Escape held, and
  reads `front:` as SH18 writes it, adding to the gate what can be shown (4.4, *As built in
  SH6*): only an application whose scene this host draws can be in front.
- **What it overrides.** While an application is in front, the default main window is not drawn:
  the main view draws the front application's scene (4.4, SH6), and `ariadne.main_window.shows`
  is `front`. When `front:` is empty again, the default comes back.

**Applications' own settings.** The entry point is 4.7's `contributes: settings:`, read with the
document when it loads, under the token `extend.settings`, which every mount holds by default
(4.5; the loading document opts out with `deny: [extend.settings]`):

```yaml
contributes:
  settings:
    - page: Racer                      # its title; the application's name when left out
      section: main_window             # or applications (the default)
      children:                        # widgets of its own, in its scope
        - combo: Camera
          bind: settings.camera
          options: [chase, cockpit, orbit]
        - checkbox: Show the HUD
          bind: settings.hud
    - page: Tuning
      root: settings.tuning            # or a settings: widget over a subtree of its own
```

- **A page** is either `children:`, widgets of the application's own, or `root:`, a subtree of its
  own state edited as a `settings:` widget edits one (§4). Either way it is bound, and its handlers
  run, in the application's scope with its functions, as a contributed menu item is (4.7). It
  reaches only the application's own keys: the page grants nothing over the shell's state.
- **Where it shows.** The shell places the pages with a new widget, `app_settings:`, in its
  Settings window. `app_settings: { section: applications }` lists every running application's
  pages of that section, and `section: main_window` lists the pages of the application in front.
  So an application that has taken over the main window has its options beside the main window's,
  and they leave with it. Each page is a collapsing group titled by the application's name and the
  page's, in the order the applications opened, after the shell's own settings, so a page cannot
  pass itself off as the shell's.
- **When it loads.** A mount's pages are listed from the frame it opens: a `mounts:` entry as it
  opens, a static `load:` as the walk first meets it.
- **When it unloads.** The pages go at the next frame after the application is closed or quit, or
  loses `extend.settings` (4.5's *Withdrawing*). A hot reload that drops a page drops it. The
  values stay where they are, in the application's own state under `includes.<as>`, which a closed
  application keeps for the run (4.2), so reopening it shows them again. SH16 saves them with the
  application's own storage, under its principal (4.13), and writes them back before its `init:`
  when it next opens.
- **Alone.** A document running on its own may place `app_settings:` in its own windows, where it
  lists its own pages, so the same page serves both ways (as 4.7's *Alone*).
- **How the work split with SH9.** SH18 built `contributes:`'s `settings:` part, `app_settings:`
  and `extend.settings`'s effect; SH9 (4.7, 4.8, *As built in SH9*) built `contributes:`'s `menus:`
  and `context_menus:`, `shares:`, `access.settings`, `grants: { ask }` and *Permissions...*, and
  the rule that `shares:` refuses the key `override` is read from. 4.13's settings, and SH16's saving of them, are unchanged:
  *Main window* and *Applications may take over the main window* are two rows of that page.

**As built in SH18** (ARIADNE.md §5.31).

- **The description.** [`main_window.h`](../../inc/cvc/ariadne/main_window.h): `MainWindow`, its
  leaves (`main_window_leaves`, `main_window_from_leaves`, `read_main_window`, `write_main_window`)
  and its geometry, pure: CSS's stop placement (`gradient_stops`), the gradient line
  (`gradient_param`), the bands as convex polygons with a colour at each vertex
  (`gradient_polygons`), and a picture's quads for each fit (`image_quads`). The loader keeps the
  block as `MainWindowSpec` (its `bind` and the literal fields as leaves) on the root
  (`Widget::main_window`), and `front:` as `Widget::front`.
- **Drawing.** `Runtime::Impl::emit_main_window`, once a frame before the menu bar, reads the
  description, falls back to the colour for what the backend's capabilities cannot draw (mirrored to
  `ariadne.main_window.shows`), and hands `Backend::draw_main_window` the look and its picture,
  resolved through the picture cache or a player slot of its own as a `background:`'s is. FTXUI
  composes it for the screen's raster (`compose_main_window`, in ftxui_backend.cpp) and draws it as
  its backdrop in place of `set_background`'s picture, half-blocks or pixels; tvision inherits it as
  its desktop. ImGui draws it on the
  background draw list: the colour, then the picture's quads (tile one per tile; the picture's
  texture made smooth when scaled), or the bands as fans of shaded triangles. `AppRuntime` asks
  `Runtime::main_window_shows_scene()` at each drain, before the frame draws, and tells the adapter
  (`SceneAdapter::show_main_view`); cvcGL's turns the main renderer's drawing off
  (`vtkRenderer::SetDraw`) and the camera's pointer (`CameraController::setPointerEnabled`, new;
  keys still reach it).
- **The gate.** `(app-request-view)` and `(app-view)` are bound with the mounts verbs. The gate's
  state (`MainViewGate`: the block and `front:` as resolved, which application a request put in
  front, each application's ask) is shared with the verbs, which run on the programs' threads, and
  refreshed each frame. One function writes `front:`, `set_front(gate, app, id, by_request)`
  (`give_back_front` takes an application out), so SH6's menu items and Escape count as the user's
  choice through it. The *Allow* notice's click is an application event (`mainview:<scope>`).
  `quit_app` (so Close and Restart too) empties `front:` when it names the application. The mirror
  has `ariadne.apps.<id>.front` and `.main_view`.
- **Pages.** The loader keeps `contributes:` as `Widget::contributes` (`Contributions`: its
  `settings:` pages, each page's body a group of its widgets or one `settings:` widget over its
  `root:`, and the `menus:` and `context_menus:` SH9 fills), on the root and on a mount wrapper;
  `plan_windows_menu` lists the mounts that contribute (`contributors`, each with the prefix of the
  document that loads it), and `app_settings:`
  (`Kind::AppSettings`) draws them under `Backend::begin_section` (ImGui's collapsing header), each
  in its application's scope (`push_scope`), the `mounts:` entries in the order they opened
  (`MountSlot::opened`).
- **Differences from the design above.** `shell.ari`'s 3D scene is the host's own stage (arigl's
  grid and axes, kept by a document with a `main_window:` and no `scene:`), not a scene of its own:
  a `scene:` in `shell.ari` makes `ari` warn that it is ignored. `shares:` is not built, so nothing
  yet refuses sharing `override` (SH9). *Remember* and the sheet are SH14 and SH16's. The Settings
  page notes when the host shows the colour in place of what was chosen.
- **Grants.** The gate and the pages ask SH7's `grant_holds` for `request.main_view` and
  `extend.settings`. `shell.ari`'s `mounts:` slot grants `request.main_view` beside the two
  defaults, so its applications that ask for it may ask, and the override setting answers. For
  that, the outermost document now passes on every token it grants (`bound_grants` with no
  parent): as SH7 built it, it passed on only what it held alone, so no document could ever hold a
  `request.*` or `access.*` token. The verbs run on the programs' threads, which cannot walk the
  mounts, so each frame `refresh_view_grants` puts whether each application holds
  `request.main_view` in the gate (`MainViewGate::holds`), after the mounts are reconciled (SH9's
  withdrawals with them); a request reads it then. The cost is a lookup per open application a
  frame, and the map is written only when an answer changes. The
  Settings page also carries SH3's `shell.settings.hold_background` (*Pause applications whose
  scene is not shown*).
- **Tests.** `ariadne_main_window_test` (the leaves and their round trip through the state tree and
  to another app, the geometry, each kind handed to the backend, the gate, the mirror, the pages and
  their order; without GL: each kind's fallback, FTXUI's cells, tvision's desktop, the real
  `shell.ari` in FTXUI with its Settings window and an application's page),
  `cvcgl_ariadne_main_window` (each kind in ImGui's pixels, the main view off under them).

## 5. Phases

Each phase is one PR with tests. SH0, SH2, SH4 and SH8 do not depend on the others and can go
first or in parallel; SH5 builds on SH4 for `volren`. SH3's scene windows need SH2: they do not
ship drawn under the UI.

| Phase | Content | Tests |
|---|---|---|
| SH0 | `scope` on `(ps)` and `(inspect)` rows; the `ariadne.apps.*` mirror; `components/dev/processes.ari` | runtime: a mount's resident is listed with its scope; Kill from the view; `ari test` on the component |
| SH1 | `mounts:` and the verbs, `allow:`, the `requires:` check at mount; a `data:` entry's `uri: { arg }`; a budget per mount with defaults by principal and the shell's notice (4.11); `shell.ari` with a catalog of the example documents without scenes (`tray_demo`, `json_feed`, `apps/counter`) | runtime and loader: open, close (its memory freed), reopen with state kept, hot reload, refused URI, unmet `requires:`; a busy mount held to its budget while the others run; a tmux run on FTXUI |
| SH2 | Views drawn into textures (4.4): every `viewport` renders into a texture of its own and draws it as an image in its window; no background hole. A cvcGL change every view gains from | goldens of a window over a view and a view's window over another window, each stacking right; a scrolled and a clipped view; the first frame drawn; picks still land |
| SH3 | Scenes of mounted documents, for `load:` and `mounts:`: `realize_mount`, `clear_mount`, `viewport scene: { mount }`; the scene window (`view: window`), its scene's own renderer into a texture; a world clock per scene, at its `clock: hz` or the shell's rate; background worlds running, held by the setting or per application | loader: a fragment's scene is parsed; AriRuntime: two mounts' scenes realized apart, binds resolve under the sub-prefix; two worlds side by side step at their own rates, and one without a rate at the shell's; a held world is not stepped while its window is closed; a golden of two applications' scene windows overlapping, one with a `volren` node |
| SH4 | `volren` in every view (4.4): a raycast per renderer that shows the node, each with its own camera, picture, depth map and quad | `cvcgl_ariadne` goldens of one `volren` node in the main view and two viewports from other cameras, depth-tested against geometry in each; a view that does not change does not raycast again |
| SH5 | Restyling volumes in views (4.4): `transfer_function`, `color` and `opacity` overrides on `volren`, `volslice` and `type: volume` nodes; a `volslice` view prop's own transfer-function texture and per-view uniforms; the VTK patch (cvcpkg recipe, opt-in) that keeps a GPU volume mapper's transfer-function tables per property | goldens of each kind in the main view and in three views (another preset, one colour, half opacity), the main view unchanged; a `type: volume` node restyled in two views uploads its volume once; a `volslice` sample shader lit right in a view |
| SH6 | `view: main` and `front:`: the main view draws the front application's scene; promotion and demotion; `request.main_view` and `(app-request-view "main")`, granted, asked or refused per the setting; Escape held sends it back; Settings follow the focused scene | switch to the main view and back, camera and world kept; the one in the main view goes back to its window when another takes it; a request without the token, or refused, leaves it in its window; golden |
| SH7 | Asks and grants (4.5): the tokens in `requires:`, `grants:` on `load:` and `mounts:`, the default; keys, pointer and signals to granted applications; `argv:` (4.6) | loader and runtime: a required token not granted refuses the mount; a key reaches only the focused granted application, and none while a parent's field has the keyboard; SIGTERM reaches every granted application; `argv` parsed, a bad one refused with the usage posted; one document's `ari test` alone and mounted |
| SH8 | Right-click menus (4.7): `context_menu:`, its `id:`, the `event` dict and the pick over a view, `ui.context_menu`; ImGui, FTXUI and tvision | runtime: an item runs with its `event`; an ImGui golden of an open menu; a tmux run on FTXUI |
| SH9 | `contributes:` (menus, right-click menus, Settings pages) with their tokens; `shares:` and `access.settings`; `grants: { ask }` and Permissions... | an item added to File runs in the application's scope; a withdrawn token takes its items away at the next frame; `access.settings` writes the shell's key and `access.settings.read` cannot; a document alone adds the same items to its own menus |
| SH10 | The shell replaces arigl's gallery mode: `arigl --shell [catalog]`, and `CVC_ARIGL_GALLERY` opening the shell on its catalog; the Apps menu, catalog entries loaded when picked, applications opened from elsewhere under a separator; `meta.icons` and a menu item's `icon:` (4.9). The browser gallery follows | an arigl smoke test that opens three examples from the Apps menu, closes one and opens it again; a golden of the menu with icons; FTXUI shows names alone |
| SH11 | The network, credentials, end-to-end keys and OIDC sign-ins per principal (4.12); an application's own `net_policy` and `credential_store` | a credential captured by one mount is not found from another; each mount's allowlist holds; the credential file's new lines; nicotina in the shell still signs in and posts |
| SH12 | The sandbox for `file:` and `remote:` principals (4.12): host verbs default-deny, with a list per principal; `python:` and local files outside its own refused; the formats the shipped documents load and no others; tighter budget defaults and a memory cap (4.11); the readers' fuzzing started in the order of 4.12 | runtime: each refusal, named; a busy sandboxed mount keeps to its budget and the shell's frame holds |
| SH13 | Fetching into the shell (4.12): recognising a link by media type, then extension; `doc_fetch` natively into a cache per principal and hash; `#sha256=` pins; `.aria` archives (`aria.manifest` with the world-pack index's fields, the strict zip reader, `ari pack`); `aria.sig` signatures with a signing key of the publisher's own | a pinned set verifies and a tampered file is refused; each zip rule refuses its case; a signature verifies, or is reported missing, wrong or by a retired key; a second open comes from the cache |
| SH14 | Opening (4.12): a slot's `opening:`; at once in the sandbox, the sheet (the Runtime's window: tokens the slot asks, host verbs, origins) only for asks beyond it or when the setting asks; the badge in its windows' titles and its menu; trusted publishers; `request.open`'s async `app-open` (`{opened kind error}`) and `app-info`, taken only within a second of the requester's own input; the shell's settings page (4.13), kept for the run. Built (*As built in SH14*, 4.12) | a document that asks for nothing opens with no sheet; one that asks shows it before any program runs; Cancel runs nothing; *Refuse unsigned* and *only catalog applications* refuse; a request with no input before it is dropped; the opened application is the requester's sibling (`ariadne_opening_test`, with FTXUI and tvision) |
| SH15 | The golden (4.12): `shell_remote_golden` in libcvc; `open-link` and `tests/shell.sh` in cy-pca/nicotina. Built (*As built in SH15*, 4.12) | the checks 4.12 lists, in both repositories |
| SH16 | The shell's settings saved across runs (4.13): a document's top-level `saved:` (`shell.ari`: `saved: [shell.settings]`); the owner-only file natively (the credential store's writer, refused when another user owns it or others can write it, on POSIX and Windows), the page's `localStorage` in the browser; with them each application's record under its principal and document: remembered answers (*Remember* in the asking dialog and *Permissions...*), its budget, its settings pages' values; `ari run` and `arigl` keep them (`--no-saved-settings`, `--settings-dir`) | settings survive a restart, back before `init:`; a file another user can write is refused and not written over; an application's record comes back as it opens, and not for another document at its id; two apps keep apart; the browser keeps them across a reload (two node processes on one `--localstorage-file`) |
| SH17 | Sandboxed applications out of the process: each application of a `remote:` (or `file:`) principal, that is each top-level mount, in a process of its own, talking to the shell over a state transport. Its DSL processes start there when the mount opens; they are not moved there (decision 13 as amended, SH17-Q1). state_exec's migration (pause, serialize, send, resume; STATE_EXEC_DEVELOPER_GUIDE.md section 9) is used only to move an application already running in the shell out (SH17f). Design: [ARIADNE_SHELL_SH17.md](ARIADNE_SHELL_SH17.md) (phases SH17a-SH17g; its decisions approved by Joe 2026-11-30). SH17a (`ari-sandbox`, its launcher and its life; the slot's `processes:`) is built (that doc's 5.1), and SH17b (the pipe's `Frame` wire, `state_transport_pipe`, the application's state across it through the `mount_write_gate`; without protobuf, in process and *not isolated*) (5.2) | set by its design (that doc's section 5) |
| SH18 | Application settings (4.14): `main_window:` and `MainWindow` (scene, image, video, colour, gradient; cover, contain, fill, tile, centre), `Backend::draw_main_window` (ImGui, the terminals), `SceneAdapter::show_main_view`; `front:`, `(app-request-view)` and the `override` gate (never, ask, always); `contributes: settings:` and `app_settings:`; `shell.ari`'s *Main window* page and its own scene | runtime: the settings round-trip through the state tree (written, read back, copied leaf by leaf to a fresh app, read the same), the literal block's defaults under a bound subtree, a mounted document's block ignored; each kind handed to the backend as written, the picture once loaded, the video's frame; the gate: no token refused, `never` refused, `always` granted, `ask` posts once and Allow grants, `never` sends a requested front application back and leaves one the user put there; an application's page listed while it runs, in its scope, in `main_window` only while it is in front, and gone after Close, Quit and a withdrawn `extend.settings`, its values kept for reopening; cvcGL: each kind's pixels in the main window (a colour, a gradient at 0, 90 and 135 degrees, a picture in each fit, a video frame), the main view not drawn under them; without GL: each kind's fallback on a terminal and none without colour, FTXUI's cells and tvision's desktop for each kind it draws, the real `shell.ari` in FTXUI with its Settings window and an application's page |
| SH18b | An application changes the main window's look with the user's permission ([ARIADNE_SHELL_SH18b.md](ARIADNE_SHELL_SH18b.md), designed 2026-12-08, agreed with Joe 2026-12-09): `request.main_window`, `(app-set-main-window LOOK)`, the *May change the main window* setting, the question in SH9's asking dialog, the answer under the application's answers key (SH16 keeps it), *Permissions...*'s row, *Put back* | set by that doc's section 7 |
| SH19 | The Apps menu as the applications' host (4.9, *The Apps menu as the applications' host*; 4.7, *Menus by id*). SH19a: nesting by parent application in every placement, names unique among siblings, `role: app` spliced, the commands last, a mounted document's `quit` quitting it alone. SH19b: `app_menus:`, `app_menu:` and `- app_menus`; `shell.ari`'s Apps-hosted menus and its Settings menu; the Windows menu grouped per application, *Applications* dropped under `app_menus`; a `load:`'s `menu:`; FTXUI's cascading submenus. SH19c: `contributes: menus:` by id with `section:` and `order:`; `shell.ari`'s Help; a menu item's `key:` and the reserved keys; `ariadne.mounted`. SH19d (optional, later): the front application's title | set by 4.9's *Tests*: bar-line goldens in FTXUI and tvision with and without `app_menus`; `ariadne_runtime_test` on the menu tree; the shell's tmux runs through Apps › app › item; the arigl-web smoke |
| SH20 | The focus follows the front ([ARIADNE_SHELL_SH20.md](ARIADNE_SHELL_SH20.md), designed 2026-12-25 from Joe's decision that day, by the rules of traditional window managers): whatever the user puts in front takes the focus at once; an application's own request takes it only as that doc's F2 allows and otherwise asks for attention (`ariadne.apps.<key>.attention`); a click focuses what it lands on, the main view included; what goes passes the focus on; a modal prompt holds it; `ariadne.focus_on`, `ariadne.focused` and the Runtime's accessors; held keys and arigl's camera follow the focus; the spec's new §6.1. SH20b, on CV6 once it has merged master: the focus for a canvas in front, tested on a terminal too, and Escape held from a terminal's own keys | set by that doc's sections 5.5 and 5.6, and SH20b's by its 5.8 |

SH11 comes before SH12 to SH15, and before the shell hosts nicotina beside any other
application. SH13 needs SH1; SH14 needs SH7 and SH13; SH15 needs all of them and SH3. SH16 can
follow SH14 at any time. SH17 is on the roadmap: the in-process sandbox is enough to ship the
golden natively (decision 13). SH18 needs SH7 (`request.main_view`, `extend.settings`); it takes
`front:` and `(app-request-view)` from SH6's list and the `settings:` part of SH9's
`contributes:`, so SH6 builds on its gate and SH9 on its pages. SH16 saves what SH18 adds. SH19 needs SH9 (`contributes:`) and SH10 (the Apps menu); its parts
go in order, SH19a, SH19b, SH19c, each a PR of its own.

The closed `.ari` schema (transfix/libcvc#1464, open) learns the new keys (`mounts:`, `front:`,
`grants:`, `argv:`, `contributes:`, `shares:`, `context_menu:`, and the `net.origin` form of a
`requires:` entry; SH19's `app_menus:`, `app_menu:`, a menu's `role:`, a `load:`'s `menu:`, a
menu item's `key:`, and `section:` and `order:` on a contributed item) in the phase that adds each.

## 6. Decisions and open questions

**Decided (Joe, 2026-11-23):**

1. Background applications' worlds run by default, each at its own rate, or at the shell's when
   it names none. A setting holds them (4.4, 4.13).
2. The shell replaces arigl's gallery mode, and later the browser gallery. The catalog is listed
   in the main menu with icons and loaded when picked; applications opened from elsewhere load
   the same way without being in the catalog. Documents name icons at several sizes (4.9).
3. Any local or remote document may be opened by default, sandboxed, as a browser opens a page;
   settings narrow it to the catalog or ask first (4.2, 4.12, 4.13).
4. A scene opens in a window by default. An application may ask for the main view, and the user
   or the outer document grants it or not (4.4).
5. Every application gets a budget from the start, with defaults by principal and a setting per
   application (4.11).
6. Sensible default grants (the tray, its own Settings page) with an opt-out for the outer
   document (4.5).
7. Grant answers are kept for the run, and saved with the shell's settings: a file natively,
   browser storage in wasm (4.13).
8. Contributed menu items go under the application's name, after a separator (4.7).
9. A link is recognised by its media type, then its extension. The archive is `.aria`: a zip of
   the `.ari`, what it refers to, and a manifest. TX.WTF posts should carry an application
   attachment with the pin and the publisher; a naked link opens with a warning (4.12).
10. Signing keys are kept apart from the end-to-end identity keys. A package signed by a
    rotated-out key opens with a warning label (4.12).
11. Unsigned documents open, marked *unsigned*; a setting refuses them (4.12, 4.13).
12. Sandboxed documents may load the formats the shipped documents already load (4.12).
13. The in-process sandbox is enough to ship the golden natively. Out-of-process principals are on
    the roadmap (SH17). *Amended (Joe, 2026-11-30, SH17-Q1):* this said SH17 is built on
    state_exec's process migration and the arisrv state_exec work. Instead, each sandboxed
    application's programs start in its own process when its mount opens, and migration is used
    only to move an application already running in the shell out (SH17f;
    [ARIADNE_SHELL_SH17.md](ARIADNE_SHELL_SH17.md) 4.1).

**Asked (Joe, 2026-11-27):**

14. The shell has application settings. The default main window shows a 3D scene (the default), a
    picture, a video, a flat colour or a gradient at an angle; a picture or a video fills, fits,
    stretches, tiles or is centred (4.14).
15. The user sets whether an application may take over the main window (4.14).
16. An application adds its own options when it loads, above all one that takes over the main
    window (4.14).

**Decided (Joe, 2026-12-06, SH19; 4.7, 4.9):**

17. A nested application (a mount inside an application, a repeated mount's instances) is drawn
    inside its parent's submenu, in today's `bar` placement too.
18. No top-level title for the front application for now; it is SH19d, optional.
19. An application's menu is spliced into its submenu only when it is marked `role: app`, never
    by its title alone.
20. *Windows > Applications* goes when Apps hosts the applications. The Windows menu is grouped
    per application.
21. The shell owns Settings and Help, and no File or Edit. arigl's host Settings merges into the
    shell's Settings by title.
22. Menu items show their shortcuts. The shell reserves Ctrl+Q everywhere. An application's item
    key is live only while that application has the focus; the shell's and the backend's
    reserved keys win, with a warning.
23. A mounted application's Quit quits that application, never the shell.
24. Whatever the user puts in front takes the input focus, by the rules of traditional window
    managers; an application's own request takes it only as they allow, and otherwise asks for
    attention (Joe, 2026-12-25; spec §6.1; 4.6 *The focus*).

**Still open:**

1. Key rotation: what a rotation means for packs already signed and posted, how a publisher
   retires a key, and what *signed with a retired key* lets the user do. *SH13's working choice,
   for Joe to confirm:* a retired key still verifies and is reported `retired` (opens with the
   label); nothing in a pack dates its signature, so one signed after the key was retired looks
   the same as one signed before; a key the account no longer lists at all is `unbound` (signed,
   publisher not verified), which is how a compromised key is withdrawn. How a publisher retires
   a key is the account's API (TX.WTF), and what the label lets the user do is SH14's sheet.
2. The media types' names (`application/vnd.cvc.ari+yaml`, `application/vnd.cvc.aria+zip`), and
   whether to register them. *SH13 uses these names* (`kAriMediaType`, `kAriaMediaType`) and
   registers nothing; a server that sends a YAML or zip type, or a generic one, still works by
   the extension.
3. The shape of TX.WTF's application attachment, and where its server change is made.
4. ~~The default budget numbers per principal~~: settled in SH1 (4.11, *As built in SH1*).
5. ~~In the browser, IndexedDB or `localStorage` for the saved settings~~: `localStorage`, settled in SH16 (4.13, *As built in SH16*).
6. Whether the main window's 3D scene may be another document's scene, a live wallpaper mounted
   without its windows (it would need SH6's main view), and whether a video main window may play
   its sound (it is muted by default; 4.14).

## 7. Not in scope

- Several outermost documents, each its own Runtime, in one window. The shell is one document
  with mounts.
- Relay and conference documents as applications. They need a `relay:` block and the host verbs
  of an `AppRuntime` of their own.
- Scenes in the terminal hosts. `ari`'s backends draw no scene, so there the shell runs documents
  without scenes; `arigl --terminal` draws its document's own scene (§9.2) but no mounted one, so
  it refuses a `mounts:` entry with a scene as `ari` does (`SceneAdapter::draws_mounts`).
- Out-of-process principals in the first version. They are on the roadmap as SH17, with a design
  of their own; the in-process sandbox and the format list come first.

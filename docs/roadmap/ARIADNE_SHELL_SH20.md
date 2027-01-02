# Ariadne shell SH20: the focus follows the front

*Design, 2026-12-25, at master 5084da758, from Joe's decision of that day (section 1). SH20 is built
in transfix/libcvc#2134, in section 5's order; section 9 says what the build found that this design
got wrong or left out, and the places it changes point there. It adds a section 6.1 to the spec,
amends the spec's §8.3, §8.4, §10.3 and §11.7 and the guide, and amends sections 4.4, 4.6, 4.14 and
6 of [ARIADNE_SHELL.md](ARIADNE_SHELL.md) ("the shell doc"), whose terms it uses: the *main view* is
what shows behind every window, and the *front application* is the one the document's `front:` key
names, shown there. Its rules keep their ids, F0 to F8, so that other documents can cite them
([ARIADNE_CANVAS_CV10.md](ARIADNE_CANVAS_CV10.md) does). Citations are `rev:path:line`: `master` is
5084da758, and `cv6` is 3667be5c4, the head of origin/ariadne/canvas-cv6 (CV6 of
[ARIADNE_CANVAS.md](ARIADNE_CANVAS.md), not merged). After a full citation, a bare line number in
the same paragraph or item is in the same file; in an item with no full citation, it is in the file
the item or its heading names, else in master:src/cvc/ariadne/ariadne.cpp. Implementers re-check
each before editing. Section 8 says where each finding of the design's review is resolved.*

## 1. The decision

The review of the Tierwall design (CV10) found four problems with a mounted game in front of the
shell:

1. CV6 did not record a front mounted application's canvas picture load state.
   transfix/libcvc#2086 fixes it.
2. A mounted Tierwall needs a permission to ask to go in front itself (`request.main_view`,
   optional; the user puts it there without one) and one for keyboard input (`delegate.keys`),
   which the sample document did not ask for.
3. Whether it is "in front" reads differently standalone and mounted, and the arena host needs a
   public accessor for it.
4. Going in front does not give it the keyboard focus.

Joe (2026-12-25): "fix all these. In general, whatever is in front should get input focus. Use the
same rules as traditional window managers for this".

Points 1 and 2 are CV6's and CV10's. This design is the general rule that points 3 and 4 need: the
focus model of a click-to-focus window manager, applied to Ariadne's main view, windows and
prompts. Each rule in section 3 names the window managers it copies. For point 4, whatever the user
puts in front takes the focus at once (F1). For point 3, every document reads its focus from one
leaf in its own scope, `ariadne.focused`, the same whether it runs alone or in the shell, and hosts
get public accessors for the focus (F8); whether it is in front needs no new accessor, since
`Runtime::front_scope()` is public already (master:inc/cvc/ariadne/ariadne.h:511-515; CV10 5.4).

## 2. What master does today

### 2.1 The model

- There is one slot, `Impl::focused_app_`, the application keys go to, `""` for none
  (master:src/cvc/ariadne/ariadne.cpp:4407-4411). It is mirrored to `ariadne.focus` in the
  document's scope as the application's scope relative to the document (13266-13275). The main
  view has no state of its own: it "has" the focus only in that no reported window does
  (13229-13242).
- Only windows that `emit_node`'s window case draws (master:src/cvc/ariadne/ariadne.cpp:6153) can
  report the focus: `note_window`'s one caller is 6253, and it records a scope, not a window
  (4422-4427). The §5.32 dialogs and the file picker raise themselves with the focus
  (master:src/cvc/ariadne/dialogs.cpp:48-50, master:src/cvc/ariadne/file_picker.cpp:410-412), and
  the Runtime never sees it.
- The spec has no rule for the focus. It only refers to "the application that has the focus"
  (master:docs/ARIADNE_SPEC.md:880-885, 995-997, 5148), and its §13 lists nothing as unspecified
  (6195-6197).

### 2.2 How the focus is given

- **A window that reports it.** `end_frame_focus` moves `focused_app_` to the reported window's
  application whenever the reported window changes, and to `""` when the focus leaves every window
  (master:src/cvc/ariadne/ariadne.cpp:13229-13233). The backend's side is `reports_focus`,
  `window_focused`, `focus_next_window` and `raise_next_window`
  (master:inc/cvc/ariadne/backend.h:805-825). ImGui
  (master:src/cvcGL/ariadne/ImGuiBackend.cpp:2222), FTXUI
  (master:src/cvc/ariadne/ftxui_backend.cpp:3702-3707) and tvision, through hosted FTXUI
  (master:src/cvc/ariadne/tvision_backend.cpp:503-516), report it.
- **A press on the main view.** `note_main_view_input` sets `main_click_` for any
  `MouseButtonDown` not marked `ui`, whatever the button, as the press is posted
  (master:src/cvc/ariadne/ariadne.cpp:14271-14283). `end_frame_focus` then gives the front
  application the focus, but only if no window reported the focus in the same frame (13240).
- **`(app-focus AS)`.** Queued (14696-14706), and applied at the next drain with the application's
  open windows raised (13471-13479).
- **Bring to front, and `app-open` matching an application already open.** Both go through
  `bring_to_front` (14881-14908; 15009-15010; 13056-13073), which sets `focused_app_` unless it
  raises behind a prompt (`prompt_showing`, 14910-14915; `raise_behind_`).
- **A `tree.<id>.raise` that any program writes.** `emit_node`'s window case turns it into
  `focus_next_window` (6194-6245), whoever wrote it and whatever shows.

### 2.3 How it is lost

- `close_mount` clears `focused_app_` to `""` (master:src/cvc/ariadne/ariadne.cpp:10214-10216).
  `quit_app` only releases the front (9451-9519, `release_front` at 9471), and `stop_sandboxed`
  calls `quit_app` (10448-10449). A quit keeps the slot's wrapper, so `grants_of` stays non-null
  and `ariadne.focus` most likely keeps naming the quit application (13264-13265; inferred from
  reading, not run). Its keys stop, because routing checks `app_running` (13373).
- A focused window that closes has no successor. FTXUI keeps `focus_win` naming it
  (master:src/cvc/ariadne/ftxui_backend.cpp:2729, 3704-3707), so no window reports the focus and
  `focused_app_` goes to `""`.
- Any frame in which a menu or a panel of the host's takes ImGui's focus takes the focus off every
  application (master:src/cvc/ariadne/ariadne.cpp:13229-13233), and
  master:src/cvc/tests/ariadne_grants_test.cpp:841-843 asserts it.
- When the host's window loses the system's focus, `post_focus_lost` only empties the held-key list
  (master:src/cvc/ariadne/ariadne.cpp:18329-18336), and no host calls it (its one caller is
  master:src/cvc/tests/ariadne_canvas_test.cpp:843).

### 2.4 Going in front never moves the focus

`set_front` only writes the `front:` key (master:src/cvc/ariadne/ariadne.cpp:2004-2009). None of
the ways in front touches `focused_app_`: the notice's *Allow* (14976-14990), *Show in the main
view* (14991-15001), `(app-view)` (14526-14553), a granted request (2039-2041), a `load:`'s
`view: main` and an entry's `view` (14200-14210). The front application gets the keys only after a
later press on the main view (13235-13242), and CV6 keeps that for a front canvas
(cv6:src/cvc/ariadne/ariadne.cpp:13239-13242). A scene application put in front even loses the keys
it had: its focused scene window is hidden while its scene is in the main view
(master:src/cvc/ariadne/loader.cpp:5283-5287;
master:src/cvc/ariadne/app_runtime.cpp:2671-2691), and `end_frame_focus` then sets `""`. Leaving
the front is no better: `escape_hold` only empties `front:`
(master:src/cvc/ariadne/ariadne.cpp:14256-14269), so an application sent back keeps the keys with
nothing of it focused.

### 2.5 The gaps

- **An application's own request.** A granted `(app-request-view "main")` neither takes nor
  protects the focus (master:src/cvc/ariadne/ariadne.cpp:2021-2058). There is no attention state:
  `mirror_apps` writes `front` and `main_view` (9237-9240) and no attention leaf (9148-9266).
- **Prompts.** Routing has no prompt check (13341-13404), so a key reaches the focused application
  under a message box; `(app-focus)` moves the focus over a prompt (13471-13479); and a raise any
  program writes takes the focus over one (6194-6245). A `modal:` window takes the focus as it
  opens, whatever application owns it (6234-6241). Only `app-open`'s match goes behind (13063).
- **Keys the host's UI took.** Routing sends `ui`-marked keys to `focused_app_` even after its
  window lost the backend focus (master:src/cvc/ariadne/ariadne.cpp:13369-13387), although
  master:inc/cvc/ariadne/input.h:44-49 says such a key reaches the application only while it "has
  the focus or the window".
- **Held keys and the camera.** `write_frame_clock` writes the same held list into the document and
  every ticking mount, whatever the focus or `delegate.keys`
  (master:src/cvc/ariadne/ariadne.cpp:17811-17854; master:docs/ARIADNE_SPEC.md:970-974). In arigl
  the main view's camera takes keys whatever the focus
  (master:src/cvcGL/ariadne/AriRuntime.cpp:187-209; master:src/cvcGL/ImGuiOverlay.cpp:1097-1110).
- **Nothing tells an application whether it has the focus**, and there is no keyboard route back
  to the main view.
- **Terminals** post each key's press and release together
  (master:src/cvc/ariadne/ftxui_backend.cpp:6495-6511), so `escape_down_` is false again before any
  frame, and Escape held cannot fire from a real terminal key
  (master:src/cvc/ariadne/ariadne.cpp:14271-14280; read, not run). On master nothing can be in
  front on a terminal (master:docs/roadmap/ARIADNE_SHELL.md:350-352), so this matters only with
  CV6, whose terminal test posts a bare `KeyDown`
  (cv6:src/cvc/tests/ariadne_main_window_test.cpp:2014-2020).

## 3. The rules

Ariadne's focus is click-to-focus with a raise on click, as Windows', Mutter's and KWin's defaults
are. There is no focus-follows-mouse. Each rule gives the rule, the window managers it copies, and
what changes from master. Spec §6.1's rules 1 to 6 (section 4.1) are F1 to F6; F7 is in its §8.3,
and F8 is its *What the reader writes*.

### F0. The model

**Rule.** A running document has one keyboard focus. It is on one of its windows or on the main
view, never on both; while an application with no window open holds it (F1), it is on no window. The
*focused application* is the mounted application whose window has the focus, the one that holds it
on no window (F1), or, while the main view has it, the front application. It is the document itself
(`""`) for the document's own windows, for the reader's prompts, and for the main view with nothing
in front. The main view may also have the focus with no application: after `(app-focus "")`, and
when F2 or F4 leaves the focus there while the front application waits for attention. The front
application then gets no keys until the user's next act.

The stack, from the bottom:

- the main view, as EWMH's desktop layer is;
- windows, in the backend's order;
- *keep-above windows*: the reader's opening sheet and its ask (a token, or an application's request
  to change the main window's look, SH18b). They stay over every window and take the focus as they
  open, but block nothing: a click elsewhere moves the focus, and the reader lifts them back over
  the window that took it;
- *modal prompts*: a §5.32 dialog (`message_box:`, `file_dialog:`, `(message-box)`,
  `(file-dialog)`), the file picker, and a window with `modal: true`. Each holds the focus while it
  shows (F5);
- menus, the bell's notices and the host's own panels (arigl's Controls, its scene settings), which
  never take the focus (the Notifications window is a window of the document's, focused as any
  window is).

While one of the reader's prompts has the focus (the sheet, the ask, a dialog, the file picker),
the focused application is the document, `""`, for keep-above and modal prompts alike. While a
`modal:` window has it, the focused application is that window's document.

**Window managers.** EWMH 9.10's stacking order: DESKTOP windows at the bottom, transients kept over
their parent. Win32's topmost band, which stays over the active window. Metacity's click mode keeps
"the window on top is focused". Activation raises on Windows and in KWin's `activateWindow`. EWMH's
DOCK windows, which Metacity does not focus on ordinary clicks.

**From master.** One slot and no state for the main view (2.1). SH20 adds where the focus is
(`focus_on_`: main, window or none), the window the Runtime treats as focused, and a focus history
(F4). Dialogs and the file picker become visible to the focus rules through `modal_active()`
(master:src/cvc/ariadne/ariadne.cpp:2439, computed at 8325-8335), not through `note_window`.

### F1. The user's act gives the focus

**Rule.** An application the user puts in front takes the focus on the main view, and the backend
is told that no window keeps it. These acts count:

- the application menu's *Show in the main view*;
- *Allow* on the notice that asks;
- the document's own choices, which are the user's because the document is the window manager:
  `(app-view AS "main")`, a value its programs write to `front:`, a `load:`'s `view: main` and a
  `mounts:` entry's `view`.

An application the user raises takes the focus in its windows, which come forward, the last one
raised holding it. These acts count: *Bring to front*, a window picked in the Windows menu, *Show
in a window*, `(app-view AS "window")`, an entry's `view: window`, and `(app-focus AS)`. An
application in front with no window open takes the focus on the main view instead. One neither in
front nor with a window open takes it on no window, as a macOS application with no window open is
active: keys go to it, and no window keeps the backend focus. A new item at the top of the Windows
menu, *Main view*, gives the main view the focus: the front application, or the document with
nothing in front. It is reachable from the keyboard, as every menu is: F10 is the key the
backends keep for the menu bar (master:src/cvc/ariadne/ariadne.cpp:1972-1980). While a modal
prompt shows, F5 keeps each of these acts for later.

`app-open` naming an application already open is not one of these acts: it is the requesting
application's request (F2, F5).

**Window managers.** EWMH 3.8 `_NET_ACTIVE_WINDOW` with source indication 2 (9.11), "pagers and
other Clients that represent direct user actions", which KWin's `RootInfo::changeActiveWindow`
honours as a forced activation. On Windows the user sets the foreground window by a click or
Alt+Tab, and the system puts the active window at the top of the z-order. KWin's `activateWindow`
always raises. The macOS Dock and *Bring All to Front* activate the application and bring its
windows forward. *Show Desktop* (Win+D, Ctrl+Alt+D) gives the desktop the focus from the keyboard.

**From master.** Going in front never moves the focus (2.4). Bring to front and `(app-focus)`
already give it (master:src/cvc/ariadne/ariadne.cpp:14881-14908, 13471-13479). *Show in a window*
only gives the main view back (14991-15001). Nothing gives the main view the focus from the
keyboard.

### F2. An application's own request does not take the focus

**Rule.** A `(app-request-view "main")` granted without the user (`override` is `always`, or the
user allowed an earlier request in the run) puts the application in front. It takes the focus as
well only if one of these holds:

- (a) it has the focus already;
- (b) the user's own input to it came within the last second (`OpenGate::kInputWindow`, the window
  `request.open` uses);
- (c) the user has given nothing any input since it opened (its launch is the user's latest act);
- (d) the main view had the focus with nothing in front.

Otherwise the focus stays where it was, and the application asks for attention:
`ariadne.apps.<key>.attention` is `1` and its menu is marked, until it gets the focus, leaves the
front or quits. If the application it displaced held the focus on the main view, that one keeps the
focus in its windows (F4); with no window of its own, the main view keeps the focus with no
application (F0) until the user's next act. Under `override: ask`, the user's *Allow* is F1.

The same test applies to a mounted application's own windows (a `load:` with no `menubar:` of its
own is part of the application that loads it here, whether or not it holds `delegate.keys`: section
9, finding 7). While it has no focus and fails the test, as each window opens (one already showing
stays as it is: section 9, finding 6):

- a raise of one of its windows (`tree.<id>.raise` in its scope, whoever writes it, or a maximize,
  which brings the window forward) lifts the window without the focus;
- a window it opens opens without the focus;
- a `modal:` window it opens is held, neither drawn nor blocking anything, until it gets the focus
  (F5);

and each asks for attention. Raises the Runtime writes itself are exempt: `bring_to_front`, the
Windows menu, `(app-focus)`, F4's successor and F5's restore; so is its scene window coming back,
which asks for none (section 9, finding 9). The reader records their paths, as it
records `raise_behind_`. The document's own windows are exempt too, because the document is the
window manager. A document should therefore give an application the focus with `(app-focus AS)`,
not by writing the application's raise keys.

`app-open`'s match is the requester's request. It already needs the requester's own input within
the second (master:src/cvc/ariadne/ariadne.cpp:13146-13148), so it takes the focus as today; behind
a keep-above window or a modal prompt it is raised without the focus, and never kept for later
(F5).

**Window managers.** KWin's `X11Window::allowWindowActivation` allows an activation when the
requester belongs to the active window's application, when there is no active window or the
desktop is active, or when the request is no older than the active window's last user time; when it
refuses, it calls `restackWindowUnderActive` and `demandAttention`. Mutter's
`intervening_user_event_occurred` compares the startup or user time with the focus window's last
input, and `meta_window_activate_full` sets demands-attention on a stale request; both apply
focus-stealing prevention to windows as they are mapped, as well as to activations. Windows lets
`SetForegroundWindow` through only when the caller is the foreground process, received the last
input event, or there is no foreground window, and otherwise flashes the taskbar button
(`FlashWindowEx`). macOS has `requestUserAttention`, and its cooperative activation is "a request
instead of a command". EWMH 5.7 defines `_NET_WM_STATE_DEMANDS_ATTENTION`.

**From master.** `request_main_view` grants with `set_front` and nothing else
(master:src/cvc/ariadne/ariadne.cpp:2021-2058, the grant at 2039-2041). There is no attention state
(9148-9266). A program's raise takes the focus at once (6194-6245). Sandboxed applications cannot
write raise keys (master:src/cvc/tests/ariadne_sandbox_replica_test.cpp:932-937) but can open
windows (926-931). The shell's default `override` is `ask`
(master:src/cvc/ariadne/components/shell.ari:85-91).

### F3. A click focuses what it lands on

**Rule.** A press on a window focuses and raises that window; the backends do this already. A press
on the main view puts the focus on the main view: a press with any button, over no window, that the
host's UI did not take. It does so whatever window reported the focus that frame. The front
application gets the focus, or the document with nothing in front, and the backend is told to drop
its window focus. Presses are taken in the order they were posted: of a press on the main view and
a press on a window, the later one wins, and keys posted after a press on the main view go to the
focus it gave. The main view is not raised: windows stay over it. The press is still input: it
reaches the front application's `on_pointer:` and main canvas, and the document's `on_pointer:`.

A press or a focus change that the host's UI took moves no focus: a menu, the menu bar, a
notification, or a panel of the host's. While the window the Runtime treats as focused is still
drawn and only the host's UI took the backend focus, its application keeps the focus. A key the
host's UI took (typed into a field of a host panel, say) reaches an application only while one of
that application's own windows has the backend focus. A host that reports by itself that its focus
went to no window by the user's act (hosted FTXUI, when its host says so) counts as a press on the
main view, unless the main view has the focus already.

**Window managers.** Click-to-focus with raise on click: Win32 `WM_MOUSEACTIVATE`'s default
`MA_ACTIVATE`, which activates and passes the click on; KWin's "Activate, raise and pass click";
Metacity's and Mutter's raise on click. Metacity focuses the desktop only on an explicit act such
as clicking it. Docks and panels are not focused by ordinary clicks (Metacity; EWMH DOCK). In
Win32's topmost band, a topmost window stays over the active window, which is not raised over it.

**From master.** `note_main_view_input` marks a press at post time
(master:src/cvc/ariadne/ariadne.cpp:14271-14283), and `end_frame_focus` gives the front the focus
only if no window reported it in the same frame (13240). ImGui may clear its focused window only at
`EndFrame`, after that frame's `IsWindowFocused` calls (unconfirmed, section 6), so the press can be
lost. Any frame in which the focus leaves every reported window takes it off every application,
for a menu too (13229-13233). FTXUI sets `focus_win` to `""` on a click outside every window and
posts the click unmarked (master:src/cvc/ariadne/ftxui_backend.cpp:2727-2735, 2793-2795). Routing
sends `ui`-marked keys to `focused_app_` whatever window has the backend focus
(master:src/cvc/ariadne/ariadne.cpp:13369-13387).

### F4. What goes passes the focus on

**Rule.** The reader keeps a focus history: the windows (by their raise key), the main view, and an
application holding the focus on no window (F1), most recently focused first. A window enters it at
the tail when it is first drawn, so a window that never had the focus comes after every one that
did. It starts with the main view, for no application, which has the focus at start (section 9,
finding 1).

- (a) When the focused window closes or stops being drawn, the first entry of the history that is
  still there gets the focus: a window drawn in the last frame, of an application that is running;
  an application that held the focus on no window, while it runs, which holds it so again; or the
  main view, which goes as in F3 (to the front application, or to no application while the front
  application waits for attention).
- (b) When the application that has the focus on the main view leaves the front, its windows come
  forward with the focus, its scene's window included as it comes back, as a window leaving full
  screen keeps the focus. This covers every way of leaving: Escape held, *Show in a window*,
  `(app-request-view "window")`, `override` set to `never`, a withdrawn grant, and another
  application put in front by a request. With no window of its own, it passes the focus on as in
  (a).
- (c) An application that quits, closes, stops (its sandbox process exits) or is unmounted passes
  the focus on as in (a), with itself and the applications nested in it left out, the main view they
  held included. `ariadne.focus` never names an application that is not running.

When the user puts another application in front, F1 for that application wins.

A frame in which a picture or a video shown full screen (`fullscreen: true` on an `image:` or
`video:`) replaces the walk (master:src/cvc/ariadne/ariadne.cpp:8339-8340) draws no windows. It does
not count as a window going, and it does not change the history: the focus stays with the
application whose picture is full screen, as a window leaving full screen keeps the focus (in ImGui,
section 9, finding 10). A reload needs no such rule: the frame in which it swaps the tree
(8264-8293) draws the new tree's windows (8372), so a focused window that the new tree drops is
gone, as in (a), and one it keeps keeps the focus.

**Window managers.** Mutter's `focus_ancestor_or_mru_window` and KWin's `activateNextWindow`: the
transient's parent, then the most recently used window. Windows activates the next window in the
z-order when the active one is destroyed or hidden, its owner first, as Raymond Chen describes;
under click-to-raise that is the most recently used one. Metacity's click mode focuses "the window
on top". Leaving full screen keeps the focus in every window manager (general knowledge, not from a
fetched source).

**From master.** No successor exists (2.3). `escape_hold` leaves an application it sends back with
the keys and nothing focused (master:src/cvc/ariadne/ariadne.cpp:14256-14269). A scene application
put in front loses the keys (2.4).

### F5. A modal prompt holds the focus

**Rule.** A modal prompt takes the focus as it opens. While one shows:

- no application receives a key or an interrupt, except the application whose own `modal:` window
  is the top prompt, which is the focused application then;
- activating that application focuses its modal window;
- a raise brings its window forward behind the prompt, without the focus (`raise_next_window`);
- no act moves the focus: each user act of F1 is kept, and so is an application's own raise that
  F2 lets take the focus, the last one winning.

When the last modal prompt closes, the act kept takes effect. With none, the focus goes back to what
had it before the prompt opened, the head of F4's history, moved as F4b moves it when its
application left the front meanwhile; if that is gone, it passes on as in F4a. Escape held still
sends the front application back while a prompt shows: the escape hatch is never gated.

The keep-above windows (the sheet, the ask) are not modal: F1 to F4 apply while they show, and the
reader lifts them back over a window that takes the focus. Only `app-open`'s match is raised behind
them, and behind a modal prompt, without the focus. It is the requester's request (F2), so it is
never kept for later, as spec §11.7 already says
(master:docs/ARIADNE_SPEC.md:5174-5178).

**Window managers.** Mutter's `meta_window_focus` and KWin's `findModal` send the focus to the modal
transient. On Windows the owner of a modal dialog is disabled, a click on it activates the dialog,
and when the dialog goes the owner is activated again. macOS's `beginSheet` makes the sheet key and
blocks events to its parent; a modal panel of an application that is not active is not brought
forward, and the application's Dock icon bounces instead.

**From master.** `prompt_showing` covers the sheet, the ask, a dialog, the file picker and
`modal_top_` (master:src/cvc/ariadne/ariadne.cpp:14910-14915), but only `app-open`'s match uses it
(13063). `modal_active()` covers only `modal_runtime_` and `modal_top_` (2439), and
`modal_blocked` never blocks for the sheet or the ask (16850-16861). The gaps are in 2.5.

### F6. The host's window, terminals and the browser

**Rule.** When the host's own window loses the system's focus (SDL's focus lost in arigl; a blurred
or hidden page in arigl-web; a terminal's focus-out report), no focus moves inside the document.
Every held key is let go: the document's `on_key:` and the application that received each key's
press receive its release, and a hold of Escape ends. Otherwise the same rules apply on every host.
A host that reports no key release (a terminal) posts each key as a press and a release together;
there, Escape held is read from Escape's own auto-repeat, which SH20b builds (5.8). arigl and
arigl-web report the loss since CV10's BK2; a terminal does not yet (section 9, finding 4).

**Window managers.** X11 sends `FocusOut` and then `KeymapNotify`, and a client lets its keys go on
`FocusOut`; the window manager's focus inside its screen does not change while another program has
the system's focus. X11 without detectable auto-repeat delivers a held key as release and press
pairs, which clients tell from taps by their timing (general knowledge, not from a fetched source).

**From master.** `post_focus_lost` only empties the held list; it leaves `keys_down_`,
`escape_down_` and the document's `on_key:` alone, and no host calls it (2.3). arigl-web focuses its
canvas on a click and has no blur or `visibilitychange` handler
(master:src/arigl/web/arigl-web.js:24). Terminals: 2.5.

### F7. Held keys and the main view's camera follow the focus

**Rule.** One test says whether a mounted application takes keys now: it has the focus, holds
`delegate.keys`, no modal prompt but its own shows, and no text field outside it has the keyboard.
Key routing and the held list both use it. In a mount's scope, `ariadne.input.keys` is written the
list held at the moment the test starts to pass, then each change while it passes, and `[]` once
when it stops. The document's own scope gets every key, as now. In arigl, the main view's camera
takes keys only while the main view has the focus and no modal prompt shows: the front
application's scene while that application has it, the document's own scene while the document
has it.

**Window managers.** X11 and Wayland deliver key events only to the focused client, and Wayland has
no global key snooping. X11 sends `KeymapNotify` right after `FocusIn`, so a client learns the keys
held as it gains the focus. On Windows, keyboard input goes to the active window's focus window.

**From master.** `write_frame_clock` writes the same list into the document and every ticking
mount, and only on a frame the list changes
(master:src/cvc/ariadne/ariadne.cpp:17811-17854, `keys_moved` at 17821-17823). CV10 had left this
out of its scope (its section 16, a line this change removes). No `.ari` in the tree reads
`ariadne.input.keys` (git grep). The camera: 2.5.

### F8. What the reader writes, and what a program reads

**Rule.**

- In the document's scope: `ariadne.focus`, the focused application's scope relative to the
  document, or `""` (as now); and `ariadne.focus_on`, `main`, `window` or `none` (F1's application
  with no window).
- In every document's own scope, the outermost document's and each running mounted document's:
  `ariadne.focused`, `1` while that document is the focused application and `0` otherwise. In the
  outermost document's scope, `1` means that no application has the focus. A program reads the
  same leaf whether its document runs alone or in the shell, which answers the focus half of
  point 3 of the decision.
- In the application mirror: `ariadne.apps.<key>.attention`, `1` or `0`. `<key>` is the
  application's key in the mirror, as `app_key` makes it: its scope without the `includes`
  segments, joined by `_` (master:src/cvc/ariadne/ariadne.cpp:9124-9141).

Each is written when it changes. The Runtime gains public accessors for hosts: `focus()` (the
focused application's sub-prefix, `""` for the document), `focus_on_main()`, `has_focus(scope)`,
and `main_view_has_keys()` (F7's camera test). `Runtime::front_scope()` is public already
(master:inc/cvc/ariadne/ariadne.h:511-515).

**Window managers.** EWMH 3.8's root property `_NET_ACTIVE_WINDOW`, which the window manager writes
and clients read. EWMH 5.7's `_NET_WM_STATE_FOCUSED`, which tells a window it is focused and which
clients treat as read-only; and `_NET_WM_STATE_DEMANDS_ATTENTION`, which the window manager clears
once the window gets attention.

**From master.** Only `ariadne.focus` is written (master:src/cvc/ariadne/ariadne.cpp:13266-13275).
Nothing tells an application whether it has the focus, and there is no attention leaf (9148-9266).

## 4. Spec text

This text lands with the code, in the SH20 PR, not before. Normative text names no C++ type. "The
guide" is [ARIADNE.md](../ARIADNE.md).

### 4.1 Spec §6.1, new, after §6 *Frames* (master:docs/ARIADNE_SPEC.md:586-611), before §7

> ### 6.1 The focus
>
> A running document has one keyboard focus. It is on one of the document's windows or on the main
> view, never on both; while an application with no window open holds it (rule 1), it is on no
> window. The *focused application* is the mounted application (§4.4) whose window has the focus,
> the application that holds it on no window (rule 1), or, while the main view has it, the *front
> application* (`front:`, §8.4). It is the document itself for the document's own windows, for the
> reader's own prompts, and for the main view with nothing in front. The main view may also have the
> focus with no application: after `(app-focus "")` (§11.7), and when rule 2 or 4 leaves the focus
> there while the front application waits for attention. A mounted document receives key-downs
> (`keys:`, `on_key:`) and interrupts (`on_signal:`) only while its application is the focused one
> (§8.3); a key-up goes where its key-down went. The document's own `on_key:` sees every key.
>
> **The stack**, from the bottom:
>
> - the main view;
> - windows, in the backend's order;
> - the reader's sheet and its question about an asked token (§4.4) or about an application's
>   request to change what the main window shows. They stay above every window and take the focus as
>   they open, but block nothing: a click elsewhere moves the focus, and the reader keeps them above
>   the window that takes it;
> - the *modal prompts*: a modal window (`modal:`, §10.3), a `message_box:` or `file_dialog:`
>   (§10.3) or the verbs that open one (§11.7), and the reader's file picker;
> - menus, notices and the host's own panels, which never take the focus.
>
> The focus moves as in a click-to-focus window manager:
>
> 1. **The user's act gives the focus.** An application the user puts in front takes the focus on
>    the main view, and no window keeps it. These acts count: the application menu's *Show in the
>    main view*; *Allow* on the notice that asks; and the document's own choices, which are the
>    user's because the document is the window manager: `(app-view AS "main")`, a value its
>    programs write to `front:`, a `load:`'s `view: main` and a `mounts:` entry's `view`. An
>    application the user raises takes the focus in its windows, which come forward, the last one
>    raised holding it. These acts count: *Bring to front*, a window picked in the Windows menu,
>    *Show in a window*, `(app-view AS "window")`, an entry's `view: window`, and `(app-focus AS)`.
>    An application in front with no window open takes the focus on the main view instead; one
>    neither in front nor with a window open takes it on no window. The Windows menu's *Main view*
>    gives the main view the focus.
> 2. **An application's own request does not take the focus.** A `(app-request-view "main")`
>    granted without the user (the `override` is `always`, or the user allowed an earlier request in
>    the run) puts the application in front. It takes the focus as well only if it has the focus
>    already, the user's own input to it came within the last second, the user has given no input
>    to anything since it opened, or the main view had the focus with nothing in front. Otherwise
>    the focus stays where it was, and the application asks for attention: the reader writes
>    `ariadne.apps.<key>.attention` as `1` (`<key>` is the application's key in the reader's
>    application mirror, guide §5.25) and marks its menu, until it gets the focus, leaves the front
>    or quits. The same holds for a mounted application's own windows. While it has no focus and
>    none of these holds, a window of its own that is raised (`tree.<id>.raise`, whoever writes it,
>    or a maximize) comes forward without the focus, a window it opens opens without it, and a modal
>    window it opens is held, neither drawn nor blocking, until it gets the focus; each asks for
>    attention. An application that such a request displaces from the main view keeps the focus, if
>    it had it, in its windows (rule 4).
> 3. **A click focuses what it lands on.** A press on a window focuses and raises that window. A
>    press on the main view, with any button, over no window, that the host's UI did not take, puts
>    the focus on the main view, whatever window held it: the front application gets it, or the
>    document with nothing in front. The main view is not raised; windows stay over it. Of a press
>    on the main view and a press on a window, the later one wins. The press is still input: it
>    reaches the front application's `on_pointer:` and main canvas, and the document's
>    `on_pointer:`. A press the host's UI took (a menu, the menu bar, a notification, a panel of the
>    host's) moves no focus, and a key it took reaches an application only while one of that
>    application's windows has the focus.
> 4. **What goes passes the focus on.** The reader orders the windows, the main view and each
>    application that held the focus on no window (rule 1) by when they last had the focus, a window
>    that never had it after those that did. When the focused window closes or stops being drawn,
>    the first in that order that is still there gets the focus: a window still drawn, of an
>    application still running; an application still running, again on no window; or the main view,
>    as by a press (rule 3) but for no application while the front application waits for attention.
>    When the application that has the focus on the main view leaves the front, by Escape held,
>    *Show in a window*, `(app-request-view "window")`, an `override` set to `never`, a withdrawn
>    grant or another application put in front by a request, its windows come forward with the
>    focus, its scene's window as it comes back, as a window leaving full screen keeps the focus;
>    with none, it passes the focus on as a closed window does. An application that quits, closes,
>    stops or is unmounted passes the focus on in the same way, itself and the applications in it
>    left out, the main view they held included. `ariadne.focus` never names an application that is
>    not running. A frame that shows a picture or a video full screen instead of the windows
>    (`fullscreen:`, §10.3) moves no focus.
> 5. **A modal prompt holds the focus.** A modal prompt takes the focus as it opens. While one
>    shows, no application receives a key or an interrupt, except the application whose own modal
>    window is the top prompt, which is the focused application then; the user raising that
>    application (rule 1) focuses its modal window. A raise brings a window forward behind the
>    prompt, without the focus. The user's other acts of rule 1 are kept, and so is an
>    application's own raise that rule 2 lets take the focus, the last one winning. When the last
>    modal prompt closes, the act kept takes effect; with none, the focus goes back to what had it
>    before the prompt opened, moved by rule 4 if its application left the front meanwhile, or
>    passes on by rule 4 if that has gone. Escape held still sends the front application back while
>    a prompt shows. `app-open` naming an application already open is its requester's request: it
>    is raised behind a sheet, a question or a modal prompt without the focus, and is not kept for
>    later (§11.7).
> 6. **The host's window.** When the host's own window loses the system's focus, or a browser page
>    is hidden, no focus moves inside the document. Every held key is let go: the document's
>    `on_key:` and the application that received each key's press receive its release, and a hold
>    of Escape ends.
>
> **What the reader writes.** In the document's scope, `ariadne.focus` holds the focused
> application's scope relative to the document (`includes.<as>`), or `""` for the document, and
> `ariadne.focus_on` is `main`, `window` or `none` (rule 1's application with no window open). In
> every document's own scope, the outermost document's and each running mounted document's,
> `ariadne.focused` is `1` while that document is the focused application and `0` otherwise; in the
> outermost document's scope, `1` means that no application has the focus. While one of the
> reader's prompts has the focus, `ariadne.focus` is `""`; while a modal window has it, the
> window's document is focused. Each leaf is written when it changes.
>
> **Order.** A change of focus that a verb makes takes effect before the next drain routes keys
> (§6); one that a menu item makes takes effect by the end of the frame after the click, once that
> frame's drain has routed the keys posted before it. A press on the main view moves the focus
> before the keys posted after it are routed; a press on a window moves it by the end of that frame.

### 4.2 Spec §8.3, `keys:`, the fragment paragraph (master:docs/ARIADNE_SPEC.md:880-885), replaced

> A fragment's `keys:` are read only when its mount holds `delegate.keys` (§11.9). They are then its
> own: its bindings' keys are at `keys.<id>` in its mount's scope, written there only where unset,
> and a key-down that matches queues the action's `on:` in that scope. A key-down reaches a
> fragment only while its application has the focus (§6.1), no modal prompt but its own shows, no
> text field outside it has the keyboard, and no binding of the document, or of a mount around it,
> has the key. A key the host's UI took reaches it only while one of its own windows has the focus.
> Without the token they warn and are ignored. **Guide:** §5.3, §6.3.

### 4.3 Spec §8.3, `on_key:`, the `ariadne.input.keys` item (970-974), replaced

> - `ariadne.input.keys` holds the keys held now, by the names `on_key:` gets, in the order they
>   went down, as a JSON list (`["Left","Space"]`, `[]` for none) that `(json-parse ...)` reads. It
>   is written when it changes, whether or not there is an `on_key:`. The document's scope always
>   has it. A ticking mount's scope has it only while its application has the focus (§6.1), holds
>   `delegate.keys`, no modal prompt but its own shows and no text field outside it has the keyboard
>   (`keys:` above, without its bindings' check): it is written the keys held as that starts, and
>   `[]` once as it stops. A key the host's UI took is not held, and a repeat is not a second key.
>   When the host says its window lost the focus, every key is let go (§6.1, rule 6).

### 4.4 Spec §8.3, `on_signal:`, the passing-on sentence (995-997), replaced

> A document with no `on_signal:` of its own passes on each signal the host receives: an interrupt
> (`SIGINT`, `SIGQUIT`) to the application that has the focus (§6.1), and to none while a modal
> prompt that is not its own shows; any other signal to every application.

### 4.5 Spec §8.4, `windows:`, its third sentence (1099-1101), replaced

> A window with no `pos:` is placed in a column, in document order; which window is in front is the
> backend's. A click, the Windows menu or `tree.<id>.raise` raises one and gives it the focus
> (§6.1): a `tree.<id>.raise` of a mounted application's window, whoever writes it, gives the focus
> only as §6.1 rule 2 allows (a document gives the focus with `(app-focus AS)`), and while a modal
> prompt shows, a raised window comes forward behind it without the focus.

### 4.6 Spec §8.4, `front:` (1238-1244), its body replaced

> The state key that names the application in the main view (its mount id), empty for none. It is
> written by a granted `(app-request-view "main")`, by `(app-view ...)`, by the application menu's
> *Show in the main view* and *Show in a window*, by a `load:`'s `view: main` and a `mounts:`
> entry's `view`, and emptied by Escape held for a second. It names only an open application whose
> scene the host draws: any other is emptied at the next frame, the reason posted. That application,
> the *front application*, has its scene drawn in the main view, in place of the document's and of
> the main window. It takes the focus on the main view when the user put it there, and when its own
> request did, only as §6.1 rule 2 allows. When it leaves with the focus on the main view, its
> windows take it (§6.1, rule 4). Only the outermost document's counts. **Guide:** §5.31, §6.8.

SH20b adds "or that has a main canvas" to the third sentence and "or its main canvas" to the
fourth, as CV6's design describes (cv6:docs/roadmap/ARIADNE_CANVAS.md:513-514); CV6's spec leaves
`front:` as master's (5.8).

### 4.7 Spec §10.3, `window:`, the *Raise* and `modal:` items (3161-3166), replaced

The review called these §10.2's; they are in §10.3, under `window:`
(master:docs/ARIADNE_SPEC.md:3129).

> - **Raise.** A `1` written to `tree.<id>.raise` brings the window to the front, once, with the
>   focus (§6.1); the reader empties the key. A raise of a mounted application's window, whoever
>   writes it, gives the focus only as §6.1 rule 2 allows (a document gives the focus with
>   `(app-focus AS)`), and while a modal prompt shows the window comes forward behind it.
> - **`modal:`** (default false): while the window is open, every other window of the document, its
>   menu bar and its main view are drawn disabled, and the window comes to the front with the focus
>   the frame it opens (§6.1, rule 5). A mounted application's comes only when that application has
>   the focus or §6.1 rule 2 allows; until then it is held, not drawn. Of several open, the one
>   opened last takes the input. One of the Runtime's dialogs (`message_box:`, `file_dialog:`) is
>   over it.

### 4.8 Spec §11.7, three rows of the application verbs (5146-5148), replaced

> | Verb | Arguments | Result | Errors | Needs |
> |---|---|---|---|---|
> | `app-request-view` | `"main"` or `"window"` | `"granted"`, `"asked"` or `"refused"`; a grant puts it in front, with the focus only as §6.1 rule 2 allows | | `request.main_view` for `"main"`, from a mount; sandbox-safe |
> | `app-view` | as, `"main"` or `"window"` | true; at the next drain the application takes the focus, on the main view for `"main"` and in its windows for `"window"` (§6.1, rules 1 and 4) | no `front:` key; `"main"` for an application with no scene, or on a host without `gl.scene` (`RuntimeError`) | sandbox-safe |
> | `app-focus` | as, `""` for none | true; at the next drain the application takes the focus and its open windows come forward (§6.1, rule 1); `""` gives the main view the focus with no application. While a modal prompt shows, the windows come forward behind it and the focus moves when it closes, unless the application owns the top modal window, which then takes the focus (§6.1, rule 5) | `as` not an id | |

The `app-open` paragraph (5172-5182) and the `message-box` and `file-dialog` item (5246-5248) stay
as they are: the first already says the match is raised behind a prompt and the focus does not
move, and the second already calls the dialogs modal.

### 4.9 The shell doc

- **4.4, *Input and Settings*, its first sentence (master:docs/roadmap/ARIADNE_SHELL.md:342-344).**
  "The front application has the keyboard focus on the main view (`ariadne.focus`, 4.6) when the
  user put it there, and after a press on the main view (spec §6.1); the pointer over the main view
  goes to its `on_pointer:` when it holds `delegate.pointer`."
- **4.6, *Keys* (573-579).** "The parent's `keys:` bindings match first, and a key one of them binds
  never reaches a mounted document. The parent's `on_key:` sees every key, as today. A key then goes
  to at most one mounted document holding `delegate.keys`: the focused application (spec §6.1), on a
  window or on the main view. Whatever the user puts in front has the focus; an application's own
  request takes it only as spec §6.1 rule 2 allows, and otherwise asks for attention; what goes
  passes the focus on (*The focus*, below). No mounted document gets a key while a text field
  outside it has the keyboard, which keeps the reason §6.3 gives, or while a modal prompt that is
  not its own shows. The shell binds no Ctrl+Tab of its own (*As built in SH7*); ImGui's own
  Ctrl+Tab moves between windows (*The focus*, below), and from the keyboard the Windows menu's
  items and *Main view* move the focus." This drops the claim that Ctrl+Tab moves the focus, which
  *As built in SH7* (628-629) already contradicts.
- **4.6, new, after *As built in SH7*: *The focus (SH20; decided by Joe, 2026-12-25)*.** Joe's
  words; spec §6.1's six rules as a table with the window manager each copies (section 3 here);
  `ariadne.focus_on`, `<sub>.ariadne.focused` and `ariadne.apps.<key>.attention`; the Windows
  menu's *Main view*; ImGui's Ctrl+Tab (Cmd+Tab on a Mac) moves the focus between windows as a
  click does (master:src/cvcGL/ImGuiOverlay.cpp:1161-1165), and the main view is reached with *Main
  view* or a press on it; in arigl the main view's camera steers a front application's scene only
  while that application has the focus on the main view, and the shell's own scene only while the
  shell has it there.
- **4.14, *The mirror* (2197-2198).** The placeholder becomes `<key>`, as the guide's §5.25 writes
  it, and the item adds "`ariadne.apps.<key>.attention` is `1` while an application waits for the
  focus that its own request, a raise of its window or its new window did not take (spec §6.1,
  rule 2)".
- **4.14, *Changing the setting* (2194-2196)** stays: *Allow* still records that a request put the
  application in front, so `never` still sends it back (5.3).
- **§6, a new decision 24.** "Whatever the user puts in front takes the input focus, by the rules of
  traditional window managers; an application's own request takes it only as they allow, and
  otherwise asks for attention (Joe, 2026-12-25; spec §6.1; 4.6 *The focus*)."

### 4.10 The guide

- §6.8, *Input and signals* (master:docs/ARIADNE.md:8938-8963): its focus sub-item (8945-8949)
  becomes spec §6.1's six rules in brief, with `ariadne.focus_on`, `ariadne.focused` and the
  attention leaf; its paragraph on what a host's UI takes (8960-8962) says that a key the host's UI
  took reaches an application only while one of that application's windows has the focus.
- *The main view*'s focus paragraph (9226-9230): the user putting an application in front gives it
  the focus; a request granted without the user takes it only as spec §6.1 rule 2 allows, and
  otherwise asks for attention.

### 4.11 ARIADNE_CANVAS.md

The as-built paragraph "13.6 is in the Runtime", on `ariadne.input.keys`, gets a pointer to F7
now, in the PR that adds this design (master:docs/roadmap/ARIADNE_CANVAS.md:785-793). 5.2's
paragraph on a canvas in front is SH20b's (5.8). ARIADNE_CANVAS_CV10.md is CV10's own (section 7).

## 5. Building it

### 5.1 The base: master, not CV6

SH20 is one PR on origin/master, not stacked on CV6. Its rules reuse pieces that exist only on
master, from transfix/libcvc#2042 (shell doc 4.12, for transfix/libcvc#2029): `prompt_showing`
(master:src/cvc/ariadne/ariadne.cpp:14910-14915), `bring_to_front`'s behind mode and
`raise_behind_` (14881-14908), `Backend::raise_next_window` and `Capabilities::raise_behind`
(master:inc/cvc/ariadne/backend.h:821-825, 601). CV6 branches from e5d72e602 (CV2,
transfix/libcvc#2041) and has none of them. Stacking on it would mean rebuilding them, or merging
master into another session's open stack (#2083, #2085, #2086). SH20b, small, follows on CV6 once
it has merged master (5.8).

### 5.2 The seam: `front_shown()`

CV6's own change to the focus path is one substitution, `front_shown()` for `front_scene()`, at six
lines. SH20 adds the same seam on master, beside `front_scene`'s declaration
(master:src/cvc/ariadne/ariadne.cpp:4290-4293):

```cpp
std::string front_shown() const { return front_scene(); }
```

It then makes the same substitution at four of the six, master 12388, 13239, 13392 and 14264, which
are cv6:src/cvc/ariadne/ariadne.cpp:12410, 13239, 13392 and 14403, so CV6's merge of master sees
identical lines there. It leaves out the other two, `app_commands`' `in_front` (master 9418, cv6
9452) and `main_window_shows_scene`'s test (master 18048, cv6 18215). On master they would change
nothing, since the seam returns `front_scene()`, and no rule here reads either. CV6 also changed
the line beside each, `app_commands`' condition (cv6 9451) and `main_window_shows_scene`'s comment
(cv6 18216), so a substitution there conflicts with CV6's change; left alone, both places merge to
CV6's lines, its own substitution included. A trial `git merge-file` (base e5d72e602, ours
3667be5c4, theirs master with the seam and the six substitutions) conflicted at cv6 4308-4311, 9451
and 18216; with the four, only on the seam's body (keep CV6's, at cv6 4308-4311). The trial merged
the seam and the substitutions only: SH20's rewrite of `end_frame_focus` conflicts there as well
(keep SH20's, which calls `front_shown()` already). The rules key on `front_scope()`, which CV6's
`settle_front` extends to applications with a main canvas (cv6 14296-14318), so a canvas
application in front gets every rule with no more code.

### 5.3 Changes, file by file

**inc/cvc/ariadne/backend.h** (the focus API at master:inc/cvc/ariadne/backend.h:805-825;
`MenuItemLook` at 628-640). Three virtuals, each with a default that does nothing:

- `focus_main_view()`: from the next frame no window has the keyboard focus, until a window takes
  it (a click, `focus_next_window`).
- `focus_no_window()`: an application holds the focus on no window (F1): as `focus_main_view()`,
  and no field of the main view's own keeps it either. Its default calls `focus_main_view()`
  (section 9, finding 14).
- `main_view_focused()`: true once after the host moved its focus to no window by the user's act
  (hosted FTXUI's host saying so). Read once a frame.
- `next_window_unfocused()`: the next window begun does not take the focus as it appears.

`MenuItemLook` gains `bool attention = false`, drawn as a mark beside the label and never in it.
`reports_focus`'s comment changes: a frame in which no window reports the focus no longer takes it
off every application. There is no `focus_top_window`: the Runtime picks the successor from its
history (F4) and raises it with `focus_next_window`.

**inc/cvc/ariadne/input.h** (44-49). The `ui` comment says that such a key reaches only the
application whose window has the backend focus. (`paired` is SH20b's.)

**inc/cvc/ariadne/ariadne.h.** `Runtime::focus()`, `focus_on_main()`, `has_focus(scope)` and
`main_view_has_keys()`, the last an atomic read that is safe from VTK's observer. `front_scene`'s
comment (516-519) says keys over the main view go to it only while it has the focus;
`post_focus_lost`'s (273-275) says it releases the document's and the applications' held keys.

**The main-view gate** (master:src/cvc/ariadne/ariadne.cpp:1870-1915, 2004-2058).

- `MainViewGate` gains `FrontBy last_by` (`User`, `Request`) and `std::uint64_t serial`.
- `set_front(g, app, id, bool by_request, FrontBy by)` bumps the serial and records `by` when `id`
  is not empty, and keeps `by_request` as now. Who passes what:
  - the grant (2040): `(true, Request)`;
  - *Allow* (14987): `(true, User)`, so an `override` set to `never` still sends back what a
    request put there and the user allowed (shell doc 2194-2196);
  - *Show in the main view* (14999), `(app-view "main")` (14548), and a `load:`'s or an entry's
    `view: main` (14208): `(false, User)`.
- Emptying needs no cause: F4b treats every way of leaving alike. `give_back_front` keeps its
  signature, and so do its callers: `override` `never` (13812), `release_front` (13859),
  `refresh_view_grants` on a withdrawn grant (13928), an entry's `view: window` (14202),
  `escape_hold` (14268), `(app-request-view "window")` (14520), `(app-view "window")` (14550) and
  *Show in a window* (14997); and `settle_front`'s emptying of a front it cannot show (14231-14241).
- A `front:` that a program writes straight into the key bumps no serial; the Runtime counts it as
  `User`.

**Impl state** (4290-4310, 4407-4432):

- `focus_on_` (`Main`, `Window` or `None`; `Main` at start) and `focus_window_` (the backend id and
  raise path of the window the Runtime treats as focused; none unless `Window`; for a window the
  Runtime raised before it was ever drawn, the backend id is filled in by `note_window` as it is
  drawn);
- `focus_history_` (F4: window entries by raise path, backend id and application, `Main` with the
  application that had the focus there, and `None` with its application, which `activate_app`'s
  no-window branch pushes; most recent first, at most 32; it starts with `Main` for no
  application, section 9, finding 1), and `frame_windows_` (the backend ids
  drawn this frame). `note_window(b, backend_id, raise_path)` records both, and fills in
  `focus_window_`'s backend id by its raise path (its caller is 6253; `backend_id` is at 6250,
  `raise_path` at 6194);
- `pending_` (F5's kept act: `Main(sub)`, `App(sub)`, or `Window(path)` for a raise the raise edge
  kept) and `modal_was_`;
- `last_front_` and `last_front_serial_`; `attention_` (a set of sub-prefixes); `runtime_raises_`
  (F2's exempt raise paths, each with the frames it has waited to be drawn: section 9, finding 2);
- `input_serial_` (atomic; `post_input` bumps it for every `KeyDown` and `MouseButtonDown`, `ui` or
  not), `last_main_press_` and `last_ui_press_` (serials), `main_press_handled_` (a serial), and
  `opened_serial_` (a sub-prefix to `input_serial_` when it opened, recorded where its command line
  is published as it opens or restarts: the calls of `publish_command_line`,
  master:src/cvc/ariadne/ariadne.cpp:13191, at 5413, 9543 and 10148, not the one at 11899, which
  reloads a running application's source);
- `main_keys_` (`std::atomic<bool>`, F7's camera test), and `mount_keys_text_` (the list last
  written into each mount);
- the `front_shown()` seam (5.2).

**`emit_ask_window`** (12330-12363) and **`emit_look_ask`** (12369-12433), which share the window
`kAskWindowId` (4383), write its raise once as a new application starts asking, for a token or for
the main window's look, keeping the sub-prefix it last raised for, as `emit_sheet_window` does for
the sheet with `sheet_shown_` (12883-12887), so the ask takes the focus as it opens on every
backend (F0).

**New Impl functions:**

- `modal_owner()`: the document of the top `modal:` window (`modal_top_`'s `@<prefix>`, 2435),
  `""` for one of the document's own, a dialog or the file picker.
- `activate_main(sub)`: with a modal prompt showing, keep `Main(sub)` in `pending_`. Otherwise
  `focus_on_ = Main`, `focused_app_ = sub`, clear `focus_window_`, `backend->focus_main_view()`,
  erase `sub` from `attention_`, `scene_focus_ = sub` when its scene is drawn, and push `Main` (with
  `sub`) on the history.
- `activate_app(sub)`: with a modal prompt showing, if `sub` owns the top modal window, write that
  window's raise key (entered in `runtime_raises_`), so it takes the backend focus; otherwise lift
  its windows (`bring_to_front(sub, true)`) and keep `App(sub)` in `pending_`. With none showing,
  `bring_to_front(sub, false)`, each raise path entered in `runtime_raises_`, plus the scene
  window's raise (`resolve_bind(sub, "tree.ariadne_scene.raise")`, `kSceneWindowId` at
  master:inc/cvc/ariadne/mount_scene.h:46) when its scene shows as a window or is coming back to
  one. It sets `focus_on_ = Window`, `focus_window_` to the last window it raised that was drawn
  last frame (or the scene window coming back; section 9, finding 2) and
  `focused_app_ = sub`, pushes that window on the history and erases `sub` from `attention_`. With
  the sheet or the ask showing, it also lifts that over the windows it raised, its raise path in
  `raise_behind_` so it takes no focus, as `bring_to_front`'s behind mode does (14903-14906). With
  nothing raised, `activate_main(sub)` when `sub` is the front, else `focus_on_ = None` with
  `focused_app_ = sub`, `backend->focus_no_window()` (section 9, finding 14), `sub` erased from
  `attention_` and `None` (with `sub`) pushed on the history.
- `may_take_focus(sub)`: F2's four conditions, from `OpenGate::input` and
  `OpenGate::kInputWindow` (master:src/cvc/ariadne/ariadne.cpp:1932-1958, 1947, 1957),
  `opened_serial_[sub] == input_serial_`, and `focus_on_ == Main` with `focused_app_` and
  `last_front_` empty.
- `pass_focus_on(gone)`: walk the history from its head, skipping every entry of `gone` or nested in
  it (none when `gone` is empty; when `gone` quits, closes, stops or is unmounted, a `Main` entry of
  its too, but not when it only leaves the front), every window not drawn last frame and every
  application not running. A window entry gets its raise key written (exempt) and becomes
  `focus_window_`, with `focus_on_ = Window` and `focused_app_` its application, which leaves
  `attention_`, and the sheet or the ask showing is lifted over it as `activate_app` lifts it; a
  `None` entry sets `focus_on_ = None` and `focused_app_` to its application and calls
  `backend->focus_no_window()` (`activate_main` instead, when that application is the front); `Main`
  calls `activate_main` for the front application, or for none while it is in `attention_`. With
  nothing left, `activate_main` likewise. Called after `release_front` and the process's close,
  never before.
- `follow_front()`: compare `front_scope()` and the gate's serial with `last_front_` and
  `last_front_serial_`. A new, non-empty front `X` by `User` (the gate's `last_by`, or any new front
  whose serial did not change: a program's write) calls `activate_main(X)`; by `Request`,
  `activate_main(X)` when `may_take_focus(X)`, else `X` enters `attention_`. When the old front held
  the focus on the main view and no activation took it, F4b: `activate_app(old)` if it has a window
  to come forward, else `pass_focus_on(old)`. An emptied front runs only F4b. The front's old
  application leaves `attention_`. `take_app_requests` and `end_frame_focus` (step 2) call it; a
  call that finds the same front and serial does nothing. A call that finds a new serial while
  `front_scope()` is still empty because the application the `front:` key names is not yet
  showable (a grant for one opened in the same frame, 14145-14155) leaves `last_front_serial_` as
  it was, so that application is read with its cause when it shows. A new serial with the same
  non-empty front is that application put in front again (`(app-view AS "main")` while another
  window has the focus, say), and it activates as a new front does, by its cause.
- `takes_keys_now(sub)`: F7's test. `focused_app_ == sub`, it holds `delegate.keys` and is running,
  `!modal_active() || modal_owner() == sub`, and `keyboard_scope_` is empty or under `sub`.

**`end_frame_focus`** (13223-13277), rewritten in this order:

1. Hover and keyboard scopes as now. In a frame the fullscreen view replaced the walk (8340), skip
   step 6 and keep `frame_windows_` as it was. A reload's frame is not skipped: it draws the new
   tree's windows (8372).
2. `follow_front()`.
3. While `modal_active()`: `focused_app_ = modal_owner()`, `focus_on_ = Window`; presses move
   nothing and are marked handled (`main_press_handled_` set to the newest press); go to step 8.
   When it was active last frame and is not now: apply `pending_`, else restore the history's head
   as recorded, or `pass_focus_on("")` when it is gone. A window or a `None` entry is restored as
   `pass_focus_on` does. A `Main` entry is restored by `activate_main` of the application it
   recorded, `""` included, unless it recorded an application that left the front while the prompt
   showed: then by F4b for that application (`activate_app` when it has a window to come forward,
   else `pass_focus_on` it). A front set while the prompt showed is in `pending_` when the user's
   act or F2 gave it the focus, and in `attention_` otherwise, so the restore never hands the main
   view to it.
4. A press on the main view newer than `main_press_handled_`, not handled by routing, and with no
   press the host took posted after it (routing's condition): `activate_main(front_shown())` and
   mark it handled. A `main_view_focused()` report counts as one, unless `focus_on_` is `Main`
   already.
5. With a backend that reports the focus (`reports_focus()`, as at 13230), the reported window `R`:
   take it when `R` is not `focus_window_` (none while `Main`), and either a press the host took was
   posted this frame, after the last main-view press, or `R` differs from last frame's report and no
   press on the main view was posted this frame after the last press the host took. Not in a frame
   in which a raise with the focus that the Runtime wrote is still waiting to be drawn (three
   frames at most: section 9, finding 2), nor in one
   in which this `end_frame_focus` called `focus_main_view()` (`activate_main`, or a move to no
   window): the backend drops its window focus only from the next frame. Taking it sets
   `focus_on_ = Window`, `focus_window_ = R`, `focused_app_ = app_of(R)`, pushes `R` on the history,
   clears its application's attention, and moves `scene_focus_` as now (13243-13246), to the
   window's own mount (section 9, finding 7). While the sheet or the ask shows and `R` is not it,
   the sheet or the ask is lifted back over `R` (its raise path into `raise_behind_`).
6. With `focus_on_` `Window` and no window taken in step 5: while `focus_window_` is still drawn,
   nothing changes (F3: the host's UI took the focus, or the backend reports none); once it is not
   drawn and no raise of it that the Runtime wrote is still waiting, `pass_focus_on("")` (F4a). With
   `focus_on_` `Main` or `None` there is no `focus_window_`, and this step does nothing. A backend
   that reports no focus skips step 5, so the focus stays where the Runtime put it (5.6's kept
   tests) and leaves a window only by F4a.
7. `focused_app_` not running (a quit keeps `grants_of`, 13264-13265): `pass_focus_on` it.
8. `main_keys_ = !modal_active() && focus_on_ == Main && focused_app_ == front_shown()`.
9. Write `ariadne.focus` (as now), `ariadne.focus_on`, and `ariadne.focused` in the document's and
   each running mounted document's scope, each on change. A drain whose verbs and commands moved
   the focus writes them too (section 9, finding 3).

**`route_mount_input`** (13341-13404). Walk the events in order, as now. An unmarked
`MouseButtonDown` with no window under the pointer (`hover_scope_` empty), newer than
`main_press_handled_` and with no press the host took posted after it:
`activate_main(front_shown())` at once and mark it handled (while `modal_active()` it is only
marked handled, moving nothing), so the keys after it in the batch go to the new focus. A key-down
goes to `focused_app_` only when `takes_keys_now` holds, as well as the binding check, and a `ui`
key only when `focus_on_` is `Window` and the window the backend reports is `focus_window_`, of
that application. Key-ups still follow `keys_down_`. The pointer target uses `front_shown()`
(seam).

**`signal_mounts`** (13419-13436). An interrupt goes to `focused_app_` only when
`!modal_active() || modal_owner() == focused_app_` (13423-13424).

**`take_app_requests`** (13438-13483). It first calls `follow_front()`, so that a front a verb or
a request set after the last frame's `end_frame_focus` (a host may pump programs then) takes the
focus before this drain routes keys, as spec §6.1's *Order* says. `(app-focus AS)` calls
`activate_app(sub)` in place of setting `focused_app_` and writing raise keys inline
(13471-13479); `(app-focus "")` calls `activate_main("")`. The requests gain a queued
`(app-view AS "window")`, applied the same way: the verb (14526-14553) runs on a program thread and
cannot call `activate_app` itself.

**`pump_open_requests`** (13056-13073). The match calls `activate_app(sub)` when not behind and
`bring_to_front(sub, true)` behind, as now; `front` is true when a window was raised
(`activate_app` returns how many it raised, as `bring_to_front` does). `bring_to_front` no longer
sets `focused_app_` (14882-14883); `activate_app` does.

**The application commands** (`builtin_event`, 14976-15010). *Allow* (`mainview`) and *Show in the
main view* (`view-main`) only set the front, with their causes; `follow_front` activates. *Show in a
window* (`view-window`) gives the front back, then `activate_app(scope)`. *Bring to front*
(`front`) calls `activate_app(scope)`. An entry's `view: window` in `settle_front` (14200-14210)
queues `activate_app` for its application.

**The raise edge in `emit_node`'s window case** (6153, 6190-6253):

- While `modal_active()`, a raise on a window that is not itself a modal prompt becomes a lift
  (`raise_next_window`). The raises the Runtime makes for the user's acts are lifts already
  (`activate_app` puts them in `raise_behind_`, consumed at 6199-6202), so what reaches here is
  a program's raise or F4's successor. It is kept in `pending_`, as `Window(path)`, only when the
  Runtime wrote it (`runtime_raises_`), the window is the document's own, or its application passes
  `may_take_focus`; otherwise the application enters `attention_`, as below. When the prompt
  closes, a kept `Window(path)` has its raise key written again, exempt, and takes the focus as a
  window entry of `pass_focus_on` does.
- A raise read from `tree.<id>.raise` whose path is not in `runtime_raises_`, or the maximize raise
  (6230-6231), on a window of a mounted application that is not focused and fails
  `may_take_focus`, becomes a lift, and the application enters `attention_`. So does a window's
  first frame, with `b.next_window_unfocused()` before its `begin_window`.
- A `modal:` window of such an application is not drawn and not counted in `modal_now_`, so it
  blocks nothing (6234-6241, and `modal_top_` at 8325-8335), until the application gets the focus.
- Raises written while the sheet or the ask shows, by the user's act, keep the focus: the frame then
  lifts the sheet or the ask over them (`activate_app` for the Runtime's raises; step 5 for a
  click).

**Leaving and quitting** (`quit_app` 9451-9519, `close_mount` 10182-10249, `stop_sandboxed`
10435-10462). Each calls `pass_focus_on(sub)` after `release_front` and the process's close, when
the focus was under `sub`; `close_mount` no longer only clears `focused_app_` to `""`
(10214-10216). Each erases `sub`'s `attention_` and `opened_serial_`.

**The menus.** `mirror_apps` (9148-9266) writes `ariadne.apps.<key>.attention` beside `front` and
`main_view` (9237-9240). `app_menu` (9330-9347) begins an application in `attention_` with
`begin_menu_with`, its look's `attention` set, even without an icon, so the label and its identity
stay as they are. `emit_windows_menu_items` (8840) gains *Main view* first, so both the Windows menu
(8836) and a document menu that merges its items (7095-7098) list it; it queues a built-in event
that calls `activate_main(front_shown())`. A window picked there has its raise key (written at 8849)
entered in `runtime_raises_`, as F2 exempts it, and takes the focus as a window entry of
`pass_focus_on` does. `app_commands`' `in_front` (9418) keeps `front_scene()`; CV6's merge brings
its `front_shown()` there (5.2).

**Escape and the main view's input** (`escape_hold` 14256-14269, `note_main_view_input`
14271-14283). `note_main_view_input` records the press's serial in `last_main_press_` (unmarked,
no window hovered) or `last_ui_press_` (marked). `escape_hold` reads `front_shown()` (seam) and
gives back as now; `follow_front` does the rest.

**`post_input` and `post_focus_lost`** (18299-18336). `post_input` bumps `input_serial_`.
`post_focus_lost` posts, through `post_input`, a `KeyUp` for every key in `keys_held_` (the
document's `on_key:` sees it, and routing passes it on through `keys_down_`) and a `ui`-marked
`KeyUp` for every key of `keys_down_` the document never saw. It clears `escape_down_` and
`escape_since_`, and empties the held list as now. It leaves `pointer_app_`: the release of a
button held as the window loses the focus is the application's the button went down over, where the
host hears of it (spec 8.3, `on_pointer:`; it was cleared until CV10's BK2 gave the call its first
host). A browser page hears nothing of a button let go over another tab, so there the drag lasts
until the next click. It runs on the host thread, outside a pump, as `post_input` does.

**`write_frame_clock`** (17811-17854). For each ticking mount the text it should hold is
`keys_held_text_` while `takes_keys_now(sub)`, else `[]`; it is written when it differs from
`mount_keys_text_[sub]`, which starts as `[]`, as `keys_held_text_` does (3226), so a mount that
never takes keys is never written (test 25). The function also runs on a frame the focus moved, not
only when the list did (17821-17825). The document's scope is unchanged.

**The other seam line.** `emit_look_ask` (12388) uses `front_shown()`. `main_window_shows_scene`
(18048) keeps `front_scene()`, as `app_commands` does (5.2).

**src/cvcGL/ImGuiOverlay.cpp, its header, src/arigl/main.cpp.**
`ImGuiOverlay::setKeyGate(std::function<bool()>)`: VTK key events are swallowed when
`io.WantCaptureKeyboard` or the gate says the keys are elsewhere
(master:src/cvcGL/ImGuiOverlay.cpp:1097-1110), and that rising edge releases the camera's held keys
as now (1101-1104). arigl's main installs `!rt.app_runtime().runtime().main_view_has_keys()`
beside its input pump (master:src/arigl/main.cpp:2644-2665).

### 5.4 Backends

- **ImGui (arigl, arigl-web).** It reports the focus from `IsWindowFocused`
  (master:src/cvcGL/ariadne/ImGuiBackend.cpp:2222). `focus_main_view()` sets a flag, and the next
  `begin_frame` (4895), inside ImGui's frame and before any `Begin`, calls
  `ImGui::FocusWindow(nullptr)` unless a modal shade is up (the shade, `kModalShade`, at 63 and
  1632-1634). `next_window_unfocused()` adds `ImGuiWindowFlags_NoFocusOnAppearing` to the next
  `Begin`, as the shade already does. `main_view_focused()` stays false: a click on the void
  reaches the Runtime as an unmarked press, because arigl marks only what ImGui wants
  (master:src/arigl/main.cpp:2660-2663). `MenuItemLook::attention` draws a dot after the label, in
  the menu's shortcut column. ImGui's Ctrl+Tab windowing
  (master:src/cvcGL/ImGuiOverlay.cpp:1161-1165) moves the focus as a click does: the backend
  reports the new window. arigl's own panels are host UI and take no focus. arigl-web is the same
  backend and main; since CV10's BK2 its page's blur and `visibilitychange` reach `post_focus_lost`
  through SDL's focus events, and SH20 makes that call release the applications' keys too.
- **FTXUI (ari).** It reports `focus_win` (master:src/cvc/ariadne/ftxui_backend.cpp:1459, 2729,
  3629, 3702-3707). A click outside every window already clears it and reaches the document unmarked
  (2793-2795). `focus_main_view()`, unhosted, clears `focus_win` and calls `set_focus("")`, which
  blurs and commits the focused field (1954-1964), a window's field only (section 9, finding 14);
  `focus_no_window()` blurs any field first. Hosted, it asks the host (`take_main_view_focus()`). A
  `focus_win` naming a window not drawn this frame is cleared at the frame's end, so the Runtime's
  successor takes over. `main_view_focused()` is true once after the host's
  `set_window_focus("", ...)` replaces a window that was drawn in the last frame (6149-6152); a `""`
  that follows the focused window's close is not one, and F4a's successor takes over, nor is the
  host's answer to the Runtime's own ask (section 9, finding 8).
  FTXUI gets its own `begin_menu_with`, which draws the attention mark after the title in the bar
  and the cascade, outside the title it keys open menus by (its `##` handling is partial,
  5027-5028). `next_window_unfocused()` does nothing: a window FTXUI opens takes no focus.
- **tvision (hosting FTXUI).** It reports `desk->current`
  (master:src/cvc/ariadne/tvision_backend.cpp:503-516). A `main_focus` flag, set by
  `take_main_view_focus()` and by a press its background took (483-500, 589-598), makes `tell_focus`
  report no window; tvision selecting a window (a click it used, `hw.raise`'s `select()` at 566-567)
  clears it, but its reselection as a sync destroys the current window does not (section 9, finding
  11), and a press counts only when the App is the top view (finding 12), and reaches the Runtime
  whatever tvision reported before (finding 15). Hosted `raise_next_window` still does nothing
  (`raise_behind` is false, master:src/cvc/ariadne/ftxui_backend.cpp:3020), so a raise behind a
  prompt leaves the window where it is, as transfix/libcvc#2042 already says. The attention mark is
  FTXUI's, in tvision's menu bar.
- **Terminals.** On master nothing can be in front on one (shell doc 350-352), so F1's main-view
  half, F4b and F7's camera do not arise there; F3 to F6 apply as on any host. CV6 brings a canvas
  in front to terminals, and SH20b its tests (5.8).

### 5.5 Tests, new

`ariadne_main_view_test.cpp` (`AriadneMainView`; `RecordingBackend`, 5.7):

1. `ShowInTheMainViewGivesItTheFocus`: scene applications `a` and `b` with `delegate.keys` and
   `on_key:`, `b`'s window focused by a click (a `ui` press, as arigl posts one); *Show in the main
   view* on `a`. `ariadne.focus` is `includes.a`, `ariadne.focus_on` `main`, `focus_main_view`
   logged, and a key reaches `a`'s `on_key:`. Fails before: the focus stays `includes.b`.
2. `TheShellsAppViewGivesItTheFocus`: `(app-view "a" "main")` from the shell, no window focused:
   `includes.a` and `main` with no press. Fails before: `""` until a press.
3. `AllowOnTheNoticeGivesItTheFocus`: `override` `ask`; `a` asks; the notice's `mainview` event:
   `includes.a`. Then `override` set to `never` sends it back to its window, which keeps the focus.
4. `ARequestGrantedWithoutTheUserAsksForAttention`: `override` `always`; `b`'s window focused; a key
   posted after `a` opened; `a` has had no input of its own; `a` asks. The front is `a`, the focus
   `includes.b`, `ariadne.apps.a.attention` `1`, `includes.a.ariadne.focused` `0`, and the
   attention mark drawn on `a`'s menu. Then an unmarked press on the main view: `includes.a`,
   attention `0`.
5. `ARequestRightAfterItsOwnInputTakesTheFocus`: `override` `always`; a click on a button in `a`'s
   window runs its program, then a click on `b`'s window focuses `b`, and `a` asks within the
   second of its own input: `includes.a` and `main`.
6. `EscapeHeldKeepsTheFocusInItsWindow`: `a` in front with the focus, Escape held for a second: the
   front empty, `focus_next_window` logged on `a`'s scene window as it is drawn again, `includes.a`,
   `window`. Then `a` in front again, Escape down, `Runtime::post_focus_lost()`, and 1.1 s of frames
   on the frame clock: the front is still `a`.
7. `ShowInAWindowKeepsTheFocusInItsWindow`: the same through *Show in a window* and through
   `(app-view "a" "window")`: `includes.a`, `window`.
8. `QuitInFrontPassesTheFocusOn`: `b`'s window focused, then `a` put in front, then *Quit* on `a`:
   `includes.b`, and no frame after the *Quit* names `includes.a`.
9. `APressOnTheMainViewWinsOverAStaleWindowFocus`: `a` in front; `b`'s window still reports the
   focus in the frame an unmarked press is posted: `includes.a`, `focus_main_view` logged. Fails
   before: `main_click_ && !frame_focus_` keeps `includes.b` (13240).
10. `APressAndAClickInOneFrameTheLaterWins`: an unmarked press then a `ui` press with `b`'s window
    reported, in one frame: `includes.b`; the other order: `includes.a`.
11. `AClickBackOnTheSameWindowTakesTheFocusFromTheMainView`: `b`'s window focused, a press on the
    main view, then a click on `b`'s window again: `includes.b`.
12. `AnActivationWhileAModalPromptShowsWaitsForIt`: the shell's `(message-box ...)`, then
    `(app-view "a" "main")`: `ariadne.focus` `""` while it shows; answered (5.7), `includes.a` and
    `main`.
13. `AModalPromptGivesTheFocusBackWhenItCloses`: `b`'s window focused; a message box, answered:
    `includes.b` again, its window raised with `focus_next_window`.
14. `AnApplicationsOwnRaiseAsksForAttention`: `b` focused; a key posted after `a` opened; `a`'s
    program writes its own window's raise key, with no input of `a`'s: `raise_next_window` (a lift)
    logged on it, the focus `includes.b`, `a`'s attention `1`. The shell's `(app-focus "a")` then
    gives it the focus.
15. `AModalWindowOfAnApplicationWithoutTheFocusWaits`: the same for a `modal:` window of `a`'s: not
    drawn, `b`'s window not disabled; `(app-focus "a")` draws it, with the focus.
16. `AppFocusEmptyHoldsTheMainViewForNoApplication`: `a` in front with the focus;
    `(app-focus "")`: `ariadne.focus` `""`, `main`, the shell's `ariadne.focused` `1`, and no key
    reaches `a`.
17. `TheMainViewItemGivesItTheFocus`: `a` in front, `b`'s window focused; Windows > *Main view*:
    `includes.a`, `main`.
18. `APictureFullScreenKeepsItsApplicationsFocus`: `b`'s window focused; a picture of `b`'s
    (`fullscreen: true`) shown full screen, then closed: `includes.b` throughout.

`ariadne_grants_test.cpp` (`AriadneGrantsRuntime`; `FocusBackend`, 5.7):

19. `AMenuTakesNoFocus`: `a`'s window focused; the backend then reports no window while `a`'s is
    still drawn, with no press: `includes.a`, an unmarked key reaches `a`, a `ui` key does not.
    Fails before: `""` (13229-13233).
20. `NoKeyReachesAnApplicationWhileAModalPromptShows`: `a` focused; the shell's message box; key W
    and `SIGINT`; answered; key E: `a` gets E alone, and no signal. Fails before: it gets W.
21. `TheOwnerOfTheTopModalWindowGetsTheKeys`: `a`'s own `modal:` window open, `a` focused: a key
    reaches `a`; `(app-focus "a")` logs `focus_next_window` on the modal window.
22. `AppFocusBehindAModalPromptWaitsForIt`: with a message box up, `(app-focus "b")`:
    `raise_next_window` logged, not `focus_next_window`, the focus unchanged; answered,
    `includes.b`. Fails before: `(app-focus)` moves the focus at once (13471-13479).
23. `AQuitApplicationIsNotFocused`: the focused `a` quits from its own program, no other window
    open: `""`. Fails before: `includes.a` (inferred, 2.3).
24. `FocusLostReleasesHeldKeys`: `a` focused; W down reaches `a`'s and the shell's `on_key:`;
    `Runtime::post_focus_lost()`: both see W's `key_up`. Fails before: neither sees it
    (18329-18336).

`ariadne_canvas_test.cpp` (`AriadneGameClock`):

25. `AMountSeesHeldKeysOnlyWithTheFocus`: two ticking mounts with `delegate.keys`; `a` focused;
    Left held: `a`'s `ariadne.input.keys` `["Left"]`, `b`'s not written. With Left still held,
    `(app-focus "b")`: `b`'s `["Left"]` at once, `a`'s `[]` once. A message box: `b`'s `[]`.
    Fails before: both written alike, and nothing on a focus change (17821-17853).

`ariadne_opening_test.cpp` (`AriadneOpeningRequest`):

26. `AClickWhileTheSheetShowsMovesTheFocus`: `LogBackend` reporting the focus (5.7); the sheet up;
    a click on the feed's window: the feed focused, and the sheet lifted over it (`lift:` logged for
    the sheet's window).

`ariadne_ftxui_test.cpp` (FTXUI and tvision):

27. `AriadneFtxuiShell.TheFocusedWindowClosedPassesTheFocusOn`: Alpha's and Beta's windows; click
    Beta's, then Alpha's; Alpha's program closes its window: `includes.b`. Fails before: `""`.
28. `AriadneFtxuiShell.HostedAMainViewPressAsksTheHostToSelectNoWindow`: hosted; a press over no
    window: `take_main_view_focus()` true once, and the focus stays on the main view after the
    host's `set_window_focus("", ...)`.
29. `AriadneFtxuiShell.TheAttentionMarkIsDrawnBesideTheName`: an application in attention: the mark
    beside its name in the bar's cascade, its menu still opening by the same title.
30. A tvision case: a press on the bare desktop after a click on a window: `ariadne.focus` `""`.
    This settles whether tvision changes `desk->current` there (section 6).

Sandbox (`ariadne_sandbox_process_test.cpp`):

31. `FocusedIsReadInTheChild`: a sandboxed application's program reads its own `ariadne.focused`
    in its process: `1` after the shell's `(app-focus)`, `0` after the focus moves. This confirms
    that the shell's write crosses into the child's copy (section 6).

cvcGL, with real ImGui:

32. `cvcgl_imgui_windows_menu`, new cases: after `focus_main_view` no Ariadne window reports the
    focus the next frame, and a click on a window takes it again; a right-click on the void is a
    press on the main view; a focused window closing passes the focus to the previous one; a scene
    window coming back takes the focus only when the Runtime raises it; two clicks in one frame,
    the later wins; a click in the menu bar or on the bell's notice, and a menu closing, move no
    focus; *Main view*.
33. `cvcgl_ariadne_main_view`, new case: `a` in front, `b`'s window clicked: W does not move `a`'s
    camera; a press on the main view, then W moves it; a message box up: W does not.
34. `cvcgl_imgui_overlay_keys`, new case: the key gate swallows keys and releases the camera's held
    keys on its rising edge.

### 5.6 Tests whose expectations change

- `AriadneGrantsRuntime.TheFocusFollowsTheFocusedWindow`
  (master:src/cvc/tests/ariadne_grants_test.cpp:823-843): with the two `Taker` windows told apart by
  backend id (5.7), it focuses `a`'s window alone (829) and expects `includes.a` (832), and the
  comment at 823-825 goes; the header comment at 807-808 becomes "an application's window, or the
  shell's own window or a press on the main view, which take it off every application"; where it
  clears `focused` ("the main view has it", 841) it also posts an unmarked `MouseButtonDown`, since
  the focus leaving every window without a press no longer moves it (F3). It still expects `""`
  there; the lines after are unchanged.
- `AriadneMainView.APressOnTheMainViewFocusesTheFrontApplication`
  (master:src/cvc/tests/ariadne_main_view_test.cpp:565): right after `(app-view "a" "main")`,
  `ariadne.scene_focus` and `ariadne.focus` are `includes.a`, not `""` (F1). After the `ui` press
  with no window reported (577-582), `ariadne.focus` stays `includes.b`, a new assertion (F3).
- `AriadneOpeningTerminal.InFtxuiTheMatchIsRaisedBehindTheSheetWhichKeepsTheFocus`
  (master:src/cvc/tests/ariadne_opening_test.cpp:1323-1329): the test writes `tree.Feed.raise` in
  the feed's scope, which is the feed's own raise. F2 lifts it without the focus unless the feed's
  last press was within the second, which depends on the test's timing. The test gives the feed
  the focus with the shell's `(app-focus "feed")` instead, run as a `LaneProcess` as 884-888 do;
  it still expects `be.focused` to be `Feed`. The sheet is then lifted back over the feed (F0), so
  the test's next press, on *Open it soon* (1330), must find that button still in view; if the
  sheet covers it, the test moves the sheet first.
- `AriadneOpeningRequest.WithAPromptShowingTheMatchIsRaisedBehindIt`
  (master:src/cvc/tests/ariadne_opening_test.cpp:896): `ariadne.focus` is `""` while the message box
  shows (F0), and `focus` again after the answer (F5); the raised windows (894-895) are unchanged.
- Kept as they are, by design: `HostedTheHostSaysWhichWindowHasTheFocusAndThePointer`
  (master:src/cvc/tests/ariadne_ftxui_test.cpp:5394, 5400-5402), because a press over a hovered
  window is not a press on the main view (F3) and the host's "no window" counts as one
  (`main_view_focused`); `AKeyReachesOnlyTheFocusedGrantedApplication` and
  `TwoAppsKeepTheirOwnFocusAndInput` (master:src/cvc/tests/ariadne_grants_test.cpp:758-805,
  1235-1256), on a backend that reports no focus; the other opening tests that read `focus_of`
  (master:src/cvc/tests/ariadne_opening_test.cpp:738-868): those at 826-868 take their reference
  with the sheet already up, and those at 738-822 show no sheet or prompt.

### 5.7 The harness

- `RecordingBackend` (master:src/cvc/tests/ariadne_main_view_test.cpp:42-109) and `FocusBackend`
  (master:src/cvc/tests/ariadne_grants_test.cpp:46-116) log `focus_next_window`,
  `raise_next_window`, `focus_main_view` and `next_window_unfocused` by window. `focus_main_view`
  clears the window they report as focused, and `focus_next_window` makes the next window begun the
  one they report as focused. `FocusBackend` also matches `focused` against begin_window's backend
  id (`taker@<sub-prefix>`), so a test can focus `a`'s `Taker` window alone.
- Both gain a press-by-label hook in `button()` (main_view 94, grants 100), as the opening test's
  `LogBackend` has (`click`, master:src/cvc/tests/ariadne_opening_test.cpp:98-104), so a test can
  answer a message box.
- Both draw `begin_menu_with`'s look, so a test can see the attention mark.
- `LogBackend` (master:src/cvc/tests/ariadne_opening_test.cpp:52-158) gains `reports_focus()`, off
  by default, and a `focused` title it reports as `FocusBackend` does, and logs `focus_main_view`;
  test 26 turns it on, so the opening tests 5.6 keeps are unchanged.

### 5.8 SH20b, on CV6

A small PR on ariadne/canvas-cv6 once CV6 has merged master:

- the seam resolved to CV6's body and `end_frame_focus` to SH20's; `app_commands` and
  `main_window_shows_scene` merge to CV6's lines without a conflict (cv6 9451-9452, 18215-18216),
  since SH20 leaves them alone (5.2);
- step 8's camera test also requires that a scene shows in the main view (`front_canvas()` empty,
  cv6:src/cvc/ariadne/ariadne.cpp:14279-14282), so a front canvas application's keys never steer a
  camera;
- Escape held on a terminal: `InputEvent::paired`, a release a host posts together with its press
  because it reports no key-up. FTXUI's `input_events` marks it
  (master:src/cvc/ariadne/ftxui_backend.cpp:6495-6511). `note_main_view_input` ignores a paired
  release of Escape, and a hold lasts while presses keep coming: the first two within 0.8 s, then
  each within 0.15 s of the last, for a second on the frame clock. `post_focus_lost` resets it;
- tests: `MainWindowFrontCanvas.PuttingItInFrontGivesItTheKeys` (FTXUI; the shell's
  `(app-view "desk" "main")` gives the desk's `on_key:` a typed key);
  `MainWindowFrontCanvas.EscapeHeldFromTheTerminalsOwnKeysPutsItBack` (Escape through `be.deliver`
  at 30 Hz for 1.1 s; CV6's own test posts a bare `KeyDown`,
  cv6:src/cvc/tests/ariadne_main_window_test.cpp:2014-2020);
  `AriadneFtxuiShell.EscapeHeldAsRawBytes` (raw `"\x1b"` bytes at 30 Hz through FTXUI's own input
  parser, which `be.deliver` skips; it records whether the parser turns repeated ESC into
  `Event::Escape`, which the backend maps at master:src/cvc/ariadne/ftxui_backend.cpp:6248);
  `AriadneMainView.EscapeHeldInATerminalIsItsAutoRepeat` (paired presses every 0.05 s for 1.1 s
  send it back; taps 0.4 s apart for 2 s do not);
  `SandboxCanvas.ItsMainCanvasInFrontGetsTheKeysInItsProcess`;
- docs: ARIADNE_CANVAS.md 5.2 (cv6:docs/roadmap/ARIADNE_CANVAS.md:507-516) says a canvas
  application in front takes the focus by spec §6.1; the shell doc's 4.4 *Without GL*
  (cv6:docs/roadmap/ARIADNE_SHELL.md:350-352) no longer says nothing can be in front; the spec's
  `front:` gains its canvas clauses (4.6).

## 6. Risks, and what is unconfirmed

Nothing was built or run. Every claim about master and CV6 is from reading the code at 5084da758
and 3667be5c4; the inferred ones are marked.

- **ImGui is not in the tree.** Unconfirmed: that `FocusWindow(nullptr)` from `begin_frame` holds
  until the next click; that a click on the void clears the focused window only at `EndFrame`, and
  for which buttons; that ImGui focuses a window of its own choosing when the focused one goes;
  that a window takes the focus as it appears; and where ImGui puts its focus after a click in the
  menu bar or on the bell's notice, and when a menu closes. F3's ordering rule and step 5's "not
  while a Runtime raise or a move off every window waits" make the rules hold whichever way each
  goes. Test 32 runs each case with real ImGui; if a window coming back still steals the focus,
  its `Begin` takes `NoFocusOnAppearing` always and the Runtime raises it. The build answered the
  menu case: section 9, finding 5.
- **tvision.** Unconfirmed: whether a click on the bare desktop changes `desk->current` when
  `hosted_root()` is false, and whether tvision selects the next window when the current one is
  destroyed. The `main_focus` flag and the Runtime's own successor cover both; test 30.
- **FTXUI and a held Escape.** Its parser may read repeated ESC bytes as one event that is not
  `Event::Escape`. This matters only for SH20b, whose raw-byte test records it; if it coalesces,
  SH20b reads the coalesced form too.
- **The sandbox's copy.** That the shell's writes of `<sub>.ariadne.focused` reach a sandboxed
  application's copy is inferred: the child is refused writes to the shell's `ariadne.*` keys
  (master:src/cvc/tests/ariadne_sandbox_replica_test.cpp:305-321), and the shell writes
  `ariadne.scene` the same way. Test 31. The leaf is written only on change.
- **Behaviour users will notice in arigl.** Every document's camera, a standalone one's included, no
  longer flies while a window has the focus, one of the document's own included (a click on one of
  its windows is enough); a press on the main view or *Main view* gives it back. A front
  application's camera moves only while it has the focus on the main view.
- **F7 narrows `ariadne.input.keys` in mounts.** A mount that reads it without `delegate.keys`, or
  without the focus, sees `[]`. No `.ari` in the tree reads it, but a document outside the tree
  could. It reverses CV10's out-of-scope line, which CV10's writer removes.
- **F2's condition (c)**, no input since it opened, lets an application the user left alone take
  the focus by a request much later. KWin and Mutter behave the same (no newer user time). A time
  limit can follow if it bites.
- **`bring_to_front` raises all of an application's windows** when the focus goes back to it, where
  a window manager raises one. Their order among themselves is kept.
- **Keys after a click on a window in the same batch** go where the focus was when the drain routed
  them, as on master: the window's report arrives at the frame's end. A press on the main view has
  no such delay (step 4, routing).
- **Merging into CV6** conflicts on the seam's body and on `end_frame_focus` (5.2). The trial merge
  covered the seam and its substitutions, not the rest of SH20; two substitutions are left out so
  that it does not conflict beside CV6's own lines (5.2). SH20b re-runs CV6's front-canvas and
  sandbox-canvas tests. CV6's head moved during the research (aeb39138e to 3667be5c4); a later push
  is unread.
- **Two precedents are general knowledge**, not from a fetched source: that leaving full screen
  keeps the focus (F4) and X11's non-detectable auto-repeat pairs (F6). Mutter adding a new window
  to the tail of its most-recently-used list (F4's history) is also from memory.

## 7. Effect on CV10 (Tierwall)

ARIADNE_CANVAS_CV10.md is updated by its own writer; this design settles its question, not its
text. Its Q16 (in its section 14), the focus when a mounted Tierwall goes in front, is settled by
Joe's rule: a Tierwall the user puts in front (*Show in the main view*, *Allow*, the shell's
`(app-view)`) has the keys at once, with no click (F1); one put there by its own request granted
without the user takes them only under F2's conditions, and otherwise asks for attention until a
press on the main view gives them (F2, F3). Its section 5.4 cites the rest: held keys follow the
focus (F7), Escape held keeps Tierwall's focus in its windows (F4), `post_focus_lost` lets each
application's keys go (F6), and its arena host reads `ariadne.input.on` in its own scope, the same
standalone and mounted, which the Runtime works out from the focus and more (ARIADNE_CANVAS_CV10.md,
*As built, BK3b*).

## 8. Resolved in review

An adversarial check of the first draft found 22 problems (verdict: sound with fixes). Each is
resolved here:

1. The sheet and the ask are not modal: split into keep-above windows and modal prompts (F0, F5;
   spec §6.1's stack and rule 5); the code uses `modal_active()`, not `prompt_showing`, in routing,
   `emit_node`'s window case, `take_app_requests` and `signal_mounts` (5.3).
2. The focus goes back to what had it before a prompt: F4's history and F5's restore;
   `ariadne.focus` is `""` for any reader's prompt and the owner for a `modal:` window (F0). The
   check's cleaner option, the history, is taken in place of a saved record.
3. The modal exception: the owner of the top `modal:` window is focused and activating it focuses
   that window (F5); a `modal:` window of an application without the focus is held, with attention
   (F2; 5.3, the raise edge).
4. `by_request` is kept apart from the cause: `set_front(..., by_request, by)`, *Allow* is
   `(true, User)`, and `refresh_view_grants`' give-back is listed (5.3); the line numbers are
   corrected (2039-2041, 14231-14241). Emptying takes no cause at all, since F4b treats every way
   of leaving alike.
5. An emptied front only passes the focus on (F4b, `follow_front`); `(app-view AS "window")` is
   queued to the host thread and an entry's `view: window` is treated the same (5.3); test 7.
6. A quitting application, and the main view it held, are left out of its own successor:
   `pass_focus_on(gone)`, called after `release_front` (5.3); test 8 checks no frame names it. The
   backend's `focus_top_window` is dropped, so ImGui picks nothing from stale windows.
7. Event order: presses carry serials, the later wins, and a press is handled once, by routing or
   by `end_frame_focus` (F3, 5.3); test 10.
8. `focus_window_` is cleared by `activate_main`, and a report is compared with the Runtime's
   focused window, none while `Main` (5.3); test 11.
9. Every changed expectation is listed (5.6). The ftxui test at
   master:src/cvc/tests/ariadne_ftxui_test.cpp:5400-5402 is kept through `main_view_focused()`,
   implemented by hosted FTXUI only (ImGui's and unhosted FTXUI's void clicks already arrive as
   unmarked presses); 5394 is kept by F3's "over no window".
10. `ariadne.input.keys` in a mount is written as the focus arrives and `[]` as it leaves, by one
    test, `takes_keys_now`, shared with routing (F7, 5.3); test 25.
11. The camera test is false under a modal prompt, computed once a frame into an atomic (F7, 5.3
    step 8); test 33.
12. `post_focus_lost` ends a hold of Escape and releases keys to the document's `on_key:` as well
    (F6, spec rule 6, 5.3); test 24.
13. An application's own raise, a window it opens, and its `modal:` window are under F2's test,
    with the Runtime's own raises exempt (F2, 5.3); the opening test it breaks is listed (5.6);
    test 14.
14. *Main view* in the Windows menu gives the main view the focus from the keyboard (F1); the
    shell doc's 4.6 notes ImGui's Ctrl+Tab (4.9).
15. `app-open`'s match is the requester's request, raised behind without the focus and never kept
    (F2, F5); spec 5172-5182 stays (4.8).
16. The terminal Escape heuristic and `paired` move to SH20b, with a raw-byte FTXUI test (5.8,
    section 6).
17. Fullscreen frames move no focus and keep the history (F4, 5.3 step 1); test 18. A reload needs
    no such rule, since the frame that swaps the tree draws the new tree's windows (F4).
18. The attention mark goes through `MenuItemLook` and `begin_menu_with`, never into the label;
    FTXUI gets its own `begin_menu_with` (5.3, 5.4); test 29.
19. Both test backends' `button()` gain a press-by-label hook (5.7).
20. `(app-focus "")` gives the main view the focus with no application (F0; §11.7's row, 4.8);
    test 16.
21. One placeholder, `<key>`, in the spec and the shell doc (F8, 4.1, 4.9); *Raise* and `modal:`
    gain the focus (4.7: they are §10.3's, not §10.2's); CANVAS's as-built note on 13.6 points at
    F7 (4.11); rule 3 says "a press the host's UI took" (4.1).
22. What could not be confirmed is in section 6, each with its test: the ImGui cases (32), the
    tvision desktop (30), FTXUI's raw Escape (SH20b), and the child's `ariadne.focused` (31).

## 9. Found in the build

The build (transfix/libcvc#2134) found five places where this design was wrong or silent (1-5), and
its review found eight more (6-13). A check of those fixes found two more (14, 15) and corrected 7,
8, 10 and 13; a second check corrected 7, 10 and 14 again, and a third 7 once more. Each was fixed
in the code to the rules of section 3, and the places above that they change point here. Where the
design was silent (6-8, 14, 15), the fix follows its evident intent.

1. **The focus history starts with the main view.** 5.3's Impl state did not say what
   `focus_history_` holds at start. Empty, it never holds the focus every document starts with, the
   main view for no application, while `note_window` adds each window drawn to its tail (F4). A
   prompt that closed before anything else had the focus then restored the first window drawn,
   which never had it (F5; opening's prompt test failed this way). The history starts with `Main`
   for no application, as F4's rule implies: a window drawn and never focused comes after it.
2. **A raise of a window that is not drawn takes no focus.** The Runtime writes raise keys for an
   application's windows (`bring_to_front`, from `activate_app`), and a window can be open but not
   drawn: hidden by its `visible_when:`, or a `modal:` window held by F2. Step 5 waited for every
   such raise to be drawn, so one that never was held the focus where it was forever. Now
   `bring_to_front` still writes every raise key, so the window comes forward when it is next
   drawn, but enters it in `runtime_raises_` and counts it as the window that takes the focus only
   when it was drawn last frame, or is the scene window coming back. `app_has_window` counts only
   windows drawn last frame. A raise in `runtime_raises_` that is still not drawn stops holding
   steps 5 and 6 after three frames.
3. **The focus leaves are also written after a drain that moved the focus.** Step 9 writes them at
   the frame's end, but a drain's verbs and commands (a quit, `(app-focus)`) move the focus before
   the frame's end, and `write_frame_clock` writes the held keys for the focus as the drain left it
   (F7). So `drain_begin` writes `ariadne.focus`, `ariadne.focus_on` and `ariadne.focused` after its
   events, before the frame clock, when the drain moved the focus. Only then: writing them on every
   drain recreated a document subtree that a program had deleted (a runtime test of `sp.doc` caught
   it).
4. **No host reported that its window lost the system's focus.** F6's first case names SDL's focus
   lost in arigl, but when SH20 was built neither `SdlWindow` nor `SdlInput` handled SDL's focus
   events, and no host called `Runtime::post_focus_lost()`. As 5.3 says, the build makes that call
   release the keys to the document and the applications (test 24 calls it directly). CV10's BK2
   wires arigl's SDL window and arigl-web's page to it (`SdlInput`'s `FocusLost`); a terminal's
   focus-out report is still to do.
5. **ImGui keeps its own keyboard focus on its menu bar after a menu closes.** Section 6 left open
   where ImGui puts its focus after a click in the menu bar. With real ImGui (test 32), after a
   menu opens and closes, ImGui's `NavWindow` stays on `##MainMenuBar`, not on the window that had
   it, and master's ImGui does the same. The Runtime's focus does not move: the menu bar is host UI,
   so F3's "a press the host's UI took moves nothing" keeps it on the window. Test 32 checks the
   Runtime's focus and accepts either `NavWindow`.
6. **F2 holds a window as it opens.** F2 says an application's window opens unfocused, and its
   modal window waits until it has the focus, but not whether that is decided once or every frame.
   Decided every frame, another application's prompt, which takes the focus, hid a modal window
   that was already showing and set attention on its application. F2 applies as a window opens: a
   window drawn in the last whole frame is showing, and is neither held back nor marked.
7. **A `load:` with no menu is part of the one that loads it.** F2 counts the focus and the input
   per application, and `app_of` returns the innermost `load:` as well as a `mounts:` entry. So a
   component's modal window, opened by its own application's program while that application had
   the focus, never showed, and its plain window asked for attention; on master both opened with
   the focus. A `load:` with a `menubar:` of its own is an application (guide §5.25, as the Windows
   menu lists it). Any other is part of the application or document that loads it for F2: its
   input, whether its window may take the focus as it opens, and its attention mark are that one's,
   the nearest with a menu that can show the mark (`attention_app_of`). The keys are another
   matter: one that holds `delegate.keys` takes them while its window has the focus, since keys go
   to the focused application (ARIADNE_SHELL.md 4.6), so the focus and its place in the history are
   its own; one that holds none counts as its loader's there too (`focus_app_of`). Either way a
   click on its window clears its loader's mark. The Settings' scene (`ariadne.scene_focus`) stays
   the scene whose window took the focus (5.3 step 5): a click on a `load:`'s scene window gives
   the Settings that `load:`'s scene, not its loader's. `FocusWin` carries the window's own mount
   (`own`, `app_of`) for it next to its application. A request for the main view (`follow_front`)
   goes by the same application, for `may_take_focus` and for the mark: a document's own `load:`
   with no `menubar:` asks as the document, which may always take the focus, so its request is
   never held and marks nothing. Marked under its own scope, it would keep a mark that no taking
   of the focus clears, and a later pass-on to the main view would give it to no application.
8. **The host's answer to the Runtime's own ask is no press.** Hosted in tvision, FTXUI answers
   `focus_main_view` by reporting no window (`set_window_focus("")`) after a window was drawn, and
   F3 read that as a press on the main view: `(app-focus)` of an application with no window open
   ended on `main`, not `none`. The answer due after the Runtime's own ask is not the user's
   (`main_answer_due`), and a hosted `focus_main_view` blurs FTXUI's focused field in a window, as
   it does unhosted, so typing no longer reaches it (a field of the main view's own keeps it: 14).
9. **The scene window coming back asks for no attention.** When an application leaves the main
   view (F4b), its scene window comes back, and F2 counted it as a window the application opens:
   with another application focused, it asked for attention that nothing cleared. The scene window
   is the Runtime's: it comes back unfocused when its application is held back, and never marks it.
10. **ImGui's windows coming back after the full-screen view.** ImGui focuses each window that
    reappears, so after the full-screen view the last one drawn had ImGui's focus, against F4. In
    the first frame after it, the window with the Runtime's focus is raised and the others are
    begun unfocused; with the focus not on a window, the backend is told `focus_main_view` again.
    The window raised with the focus lifts the sheet and the ask back over it, as taking the focus
    does (F0); lifted, they are begun unfocused too, or ImGui would give them the focus as they
    reappear.
11. **tvision's own reselection is not the user's pick.** 5.4 counted a close's reselection among
    what clears `main_focus`. When a sync destroys the current window, tvision selects another;
    clearing the flag then reported that window, and F4a's pass-on to the main view ended on it.
    The reselection keeps `main_focus` until the Runtime raises the window it passes the focus to.
12. **A press on a tvision menu's box is the menu's.** A click on a menu's, the tray's or a context
    menu's item over the bare desktop reached `App::getEvent` as a press on the desktop. A press
    counts as the desktop's only when the App is the top view (`TopView()`): a menu's loop
    (`execView`) puts its box in front while it runs.
13. **The tmux test starts from the main view.** On tvision a window opens selected, so test 30's
    click on its window proved nothing. The test presses the bare desktop first, then clicks the
    window, and adds a menu's item over the desktop (12) and the focused window closing (11).
    Before its first press it waits for the focus the document starts with (tvision: the window it
    selects as it inserts it; FTXUI: the main view): a press before tvision's first report of that
    window raced it.
14. **The main view's own field keeps the focus.** Item 8's blur took the focus from a field drawn
    outside every window too. On tvision such a field is on the desktop's background view; a press
    on it gives the main view the focus (F3), and `focus_main_view`, answering that press, blurred
    the field just clicked, so keys reached no field. Giving the main view the focus blurs a
    window's field only; a field of the main view's own keeps it. Giving an application the focus
    on no window (F1: `activate_app` with no window of its own, `pass_focus_on` to a `None` entry,
    and the re-tell after the full-screen view with the focus on none) is another call,
    `focus_no_window()`, which blurs every field, the main view's own too, so the keys go to that
    application. Its default calls `focus_main_view()`.
15. **The host says when its main view is pressed.** F3's press on the main view reached the
    Runtime only as the host's move from a drawn window to none. On tvision a press on the bare
    desktop feeds nothing to the document, so once the host had reported no window already (an
    application given the focus with no window of its own, F1), no press could take the focus to the
    main view. tvision tells the backend of every press on its desktop (`main_view_pressed`),
    whatever it reported before.

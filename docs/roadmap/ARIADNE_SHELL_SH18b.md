# Ariadne shell SH18b: an application changes the main window, with the user's permission

*Design, 2026-12-08, at master 4816d219b. Nothing here is built. It amends section 4.14 of
[ARIADNE_SHELL.md](ARIADNE_SHELL.md) ("the shell doc"), which it follows in its terms: the *main
window* is what shows behind every window, the *default main window* what it shows while no
application has taken it over, and its *look* is every leaf of `shell.settings.main_window` but
`override`: `show`, `image.*`, `video.*`, `color`, `gradient.*`. The open questions are section 8;
Joe answers them before any of it is built.*

## 1. Why

Joe (2026-12-08): "We also need a way for sub applications to have authorization to change the
background image or video."

Today an application changes the look only through `shares:` and `access.settings` (shell doc 4.8,
4.14, *Who may change them*). That is the document author's decision: the shell's author shares
`show` or `color`, a slot grants `access.settings`, and the application writes the key whenever it
likes. The user is never asked and never told. What Joe asks for is the user's decision: a
wallpaper or photo application's *Set as background*, a slideshow, a theme application, each asking
the user before the look changes, as an application asks before it takes over the main window
(4.14, *Taking over the main window*).

`shares:` stays as it is: an author who trusts an application can still share the keys and skip
the question.

## 2. What the application declares and calls

**A token.** `request.main_window`, beside `request.main_view` and `request.open` in 4.5's table:

| Token | Granted, the document | Not granted |
|---|---|---|
| `request.main_window` | may ask the user to change the main window's look (a picture, a video, a colour, a gradient, or back to the scene) | it cannot; `(app-set-main-window)` returns `refused` |

Its words in the asking dialog and *Permissions...* (`GrantToken::words`): "change the picture,
video or colour behind your windows". The application asks for it in `requires:` (usually
`{name: request.main_window, optional: true}`), and the document that loads it grants it, as any
token (4.5). `shell.ari`'s `mounts:` slot grants it beside `request.main_view` and `request.open`,
so a catalog application that asks for it may ask, and the user answers. As with the main view,
**the grant says who may ask; the user says yes or no.** Neither widens the other.

**A verb.** From the application's own programs:

```
(app-set-main-window LOOK)   ask to change the main window's look to LOOK, a dict of its leaves:
                             granted (changed now), asked (the user is asked; changed if they
                             allow it) or refused. (app-set-main-window) with no LOOK asks for
                             nothing and answers whether a request would be granted, asked or
                             refused now.
```

```
(app-set-main-window (dict "show" "image"
                           "image.src" "https://photos.example.com/today.jpg"
                           "image.fit" "cover"))
```

LOOK's keys are the leaves of 4.14's table, read by `main_window_from_leaves`, and a leaf it leaves
out keeps the user's value. Before anyone is asked, the request is **refused, with nothing posted
and the reason warned once in the application's scope**, when:

- the application does not hold `request.main_window`, or the setting is `never` (section 3);
- LOOK names `override`, or any key that is not a leaf of the look, or a value that does not parse;
- a source (`image.src`, `video.src`) is one the application could not read itself: a `file:` URI
  outside its own directory, an origin its principal may not reach, or anything SH12's sandbox
  refuses it (`sandbox_media_refusal`, the principal's allowlist). The shell fetches the source
  later as its own (section 5), so it must never fetch for an application what the application
  could not fetch;
- a source is a published image's name or a `state://` URI: both go with the application, and the
  change outlives it (section 4).

The mirror gains `ariadne.apps.<id>.main_window` (`asked`, `allowed`, `refused` or empty), as
`.main_view` has, for the Launcher and *Permissions...*.

## 3. What the user sees

**A setting.** The shell's Settings window gets a second row under *Applications*, beside *May take
over the main window*:

| Setting | Values | Default |
|---|---|---|
| *May change the main window* (`shell.settings.main_window.change`) | `never`, `ask`, `always` | `ask` |

`always` grants every request of an application that holds the token; `never` refuses them all.
SH9's `shares:` refusal grows to cover it: `change`, like `override`, is the user's answer to
applications, so no `shares:` entry may name it or a key above it.

**The question.** Under `ask`, an application whose answer is not yet *allowed* gets `asked`, and
the shell puts the question to the user with SH9's asking dialog (the Runtime's window every
backend draws), one application at a time:

> **Racer** asks to change the picture behind your windows
> to *a picture from photos.example.com* (cover)
> [preview]
> [ ] Remember   [Allow] [Don't allow]

- What it shows: the application's name as `ariadne.apps` names it; the kind (*a picture*, *a
  video, muted*, *a colour*, *a gradient*, *the 3D scene*); where the source is from (its host, *a
  file in <dir>*, *a file of Racer's*); and a preview: the picture, the video's first frame, the
  colour or the gradient, drawn small through the same cache and player the main window uses.
- When it opens: at once when the request comes within a second of the application's own input
  (a click or a key in its window, as `request.open` counts it: the user just pressed *Set as
  background*). Otherwise the shell posts a notification instead, *Racer asks to change the main
  window. Click to answer.*, whose click opens the dialog. A request from an application the user
  is not using never puts a window in front of them.
- While one waits: a later request from the same application replaces the waiting look (the
  latest wins) and posts nothing more. *Don't allow*, or a dismissed notification, leaves the look
  as it was; the application may ask again.
- *Allow* changes the look and records the answer for the run (section 4); with *Remember* ticked,
  SH16 keeps it.

`always`, and an answer already *allowed*, change the look at once with no question, and post a
notification *Racer changed the main window. Click to put it back.*, so a change is never silent.

## 4. The answer, the change, and putting it back

**Where the answer is kept.** With the application's other answers, under
`<prefix>.ariadne.grants.<key>` (SH9; `<key>` as `ariadne.apps` names it): a new leaf
`main_window`, `allowed` or `denied`. SH16 already saves every leaf under that key in the
application's record while `remember` is set, and puts it back when the same document opens again
under its principal, so a remembered answer needs no new saving. Kept per application, never per
principal: every catalog document runs as `local` (SH9's *Differences*).

**Where it is shown and revoked.**

- *Permissions...* (in the application's own menu) lists `request.main_window` with the other
  tokens, as a checkbox (unticked, the token is withdrawn: its next request is refused and a
  waiting question goes), and under it a row *Change the main window*: *Ask each time*, *Allowed*,
  *Not allowed*, which writes the same `main_window` leaf. Its *Remember* box is the one it has.
- The Settings window's Main window page says when the look was last set by an application:
  *Set by Racer. [Put back]*.
- The setting (section 3) turns every application off at once.

**Where the change goes.** Into the user's own settings, as if the user had picked it on the page:
the shell writes LOOK's leaves under `shell.settings.main_window`, so the Settings page shows them
at once, SH16 keeps them across runs, and the user changes them there as any other. This is what
*Set as background* does on every desktop: the picture stays after the photo viewer closes. Beside
the leaves the shell writes `set_by` (the application's name) and keeps the look as it was before
the change in `shell.settings.main_window.previous.*`, which *Put back* writes back and removes.
Closing or quitting the application changes nothing; withdrawing its token changes nothing already
made. (Q1 asks whether a change should instead last only while the application runs.)

**How often.** At most one change a second is applied per application; requests in between are
held and the latest is applied at the end of the second. A look that flashes is not a look.

## 5. Its source: checked as the application, fetched as the shell

The application's own reach decides what it may ask for (section 2). Once the user allows it, the
picture or video is the user's setting, and it is fetched as the shell's is (4.14: as the
outermost document's principal, `local` for the shell), so it still shows after the application
closes and after a restart. The dialog names where it comes from, so the user knows what they
allow. On a host with the network off, a link shows the colour, and the page says why (the status
and error the Settings page shows since the fix for Joe's report, `ariadne.main_window.status` and
`.error`).

A video an application asks for is muted: LOOK's `video.muted` is ignored and written as `1`. The
user may unmute it on the Settings page. (Q4.)

## 6. Taking over the main window is apart from this

- **Two different things.** `request.main_view` and `override` (4.14) put an application's own
  scene in the main view, in place of the default main window, while it is in front.
  `request.main_window` and `change` change what the default main window shows, which shows
  whenever no application is in front. Holding one gives nothing of the other.
- **`override` stays the user's alone.** No verb writes it (LOOK naming it is refused), `shares:`
  may not share it (SH9), and the same holds for `change`.
- **While an application is in front**, a change is written and shown when `front:` is empty again
  (4.14, *What it overrides*); the dialog says so (*It shows when Racer leaves the main window*
  when the requester is the one in front).
- **`show: scene`** is the shell's own stage, not the application's scene: an application that
  wants its scene behind every window asks for the main view.

## 7. Building it, and the test plan

**Pieces.** `grants.cpp`: the token and its words. The Runtime: a gate for the look beside
`MainViewGate` (each application's waiting look, its answer, the time of its last change), the verb
bound with the mounts verbs (`app-set-main-window`), the dialog's page in SH9's asking window, the
notification and its event (`mainwindow:<scope>`), the write of the leaves with `set_by` and
`previous`, and the answer leaf under the answers key; `refresh_view_grants` gains the token, so a
withdrawal reads at once. `shell.ari`: the slot grant, the *May change the main window* row, the
*Set by ... Put back* line, and *Permissions...*'s row. SH9's `shares:` refusal covers `change`.
ARIADNE.md: the verb in §5.31 and the token in §6.3. The schema learns nothing new (the verb is a
program's; the leaves are `main_window:`'s).

**Tests** (`ariadne_main_window_test`, beside SH18's gate tests, unless noted):

1. Without the token: `refused`, nothing written, nothing posted; with it under `never`: the same.
2. `always`: `granted`; the leaves written under `shell.settings.main_window`, `set_by` and
   `previous.*` written, the notification posted; *Put back* writes back the previous look exactly
   (compared through `main_window_leaves`) and removes `previous`.
3. `ask`, with the application's input a moment before: the dialog opens at once, naming the
   application, the kind and the host; *Allow* changes the look and records `allowed` for the run,
   so the next request is `granted` with no dialog; *Don't allow* changes nothing and records
   `denied` for the run, so the next request is `refused` (Q2).
4. `ask`, with no input in the last second: a notification and no dialog; its click opens the
   dialog. A second request while one waits posts nothing more, and *Allow* applies the later
   look.
5. *Remember*: the answer kept by SH16 in the application's record and back when the same document
   opens again (its next request `granted` at once); not for another document at the same id
   (`ariadne_saved_settings_test`).
6. *Permissions...*: the token's checkbox and the *Change the main window* row; *Not allowed* and
   a withdrawn token refuse the next request and take a waiting question away; *Ask each time*
   asks again.
7. Refusals before asking, each with nothing posted and nothing written: `override` in LOOK, a key
   that is not a leaf, a value that does not parse, a published name, a `state://` URI, a `file:`
   URI outside a sandboxed application's directory, an origin its principal may not reach
   (`ariadne_net_principal_test`'s servers).
8. Rate: ten requests in one frame under `always` apply one look, the last; the next applies a
   second later.
9. Muted: LOOK's `video.muted: 0` is written as `1`.
10. With an application in front: the change is written, `ariadne.main_window.shows` stays
    `front`, and it is drawn when the application goes back; neither `front:` nor `override`
    changes.
11. `shares:` refuses an entry naming `change` or a key above it (`ariadne_contributes_test`).
12. Without GL: the real `shell.ari` in FTXUI, an application asking with a click before it, the
    dialog drawn and answered with a click, the page's *Set by* line; tvision's framed dialog.
    cvcGL: an allowed picture drawn in the main window's pixels (`cvcgl_ariadne_main_window`).

## 8. Open questions for Joe

The design above takes the recommended answer to each.

- **Q1. Where a change goes.** (a) Into the user's settings, kept across runs, with *Put back*
  (recommended: what *Set as background* means everywhere). (b) Held over the user's look only
  while the application runs, gone when it closes. (c) Both, the application choosing per request
  (`"while_open" #t`).
- **Q2. What an answer covers.** (a) *Allow* holds for the run, as the main view's answer does, and
  *Remember* keeps it; *Don't allow* holds for the run too, so a refused application cannot ask
  again until the user changes it in *Permissions...* (recommended). (b) Each request asks, unless
  *Remember* is ticked. (c) As (a), but *Don't allow* only answers this request (as a dismissed
  main-view notice does today).
- **Q3. A setting for every application.** (a) *May change the main window: Never, Ask me, Always*
  beside *May take over the main window* (recommended). (b) Only the per-application answers.
- **Q4. Sound.** (a) An application's video is always muted; the user unmutes it on the page
  (recommended). (b) It may ask for sound, and the dialog says *a video, with sound*.
- **Q5. The dialog only after the application's own input.** (a) At once when the request follows
  its input within a second, a notification otherwise (recommended). (b) Always the dialog. (c)
  Always a notification first, as the main view's ask is today.
- **Q6. Later, or now: looks an application offers.** A declarative `contributes: main_window:`
  could list an application's looks as choices on the Settings page, which the user picks with no
  question at all. Recommended: later, not part of SH18b.

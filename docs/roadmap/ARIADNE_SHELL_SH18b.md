# Ariadne shell SH18b: an application changes the main window, with the user's permission

*Design, 2026-12-08, at master 4816d219b; sections 8 and 9 added 2026-12-09 from Joe's answers on
the main-window bug. **Agreed 2026-12-09**: Joe took the recommended answer to every question
(section 10). Nothing here is built yet; section 11 is the order it is built in. It amends section
4.14 of [ARIADNE_SHELL.md](ARIADNE_SHELL.md) ("the shell doc"), which it follows in its terms: the
*main window* is what shows behind every window, the *default main window* what it shows while no
application has taken it over, and its *look* is every leaf of `shell.settings.main_window` but
`override`: `show`, `image.*`, `video.*`, `color`, `gradient.*`.*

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
made. (Q1: a change lasts across runs, not only while the application runs.)

**How often.** At most one change a second is applied per application; requests in between are
held and the latest is applied at the end of the second. A look that flashes is not a look.

## 5. Its source: checked as the application, fetched as the shell

The application's own reach decides what it may ask for (section 2). Once the user allows it, the
picture or video is the user's setting, and it is fetched as the shell's is (4.14: as the
outermost document's principal, `local` for the shell), so it still shows after the application
closes and after a restart. A private file (9.2) is fetched with the credential it names, as the
principal that holds it, the application's; that too outlives the application (section 11). The
dialog names where it comes from, so the user knows what they allow. On a host with the network
off, a link shows the colour, and the page says why (the status and error the Settings page shows
since the fix for Joe's report, `ariadne.main_window.status` and `.error`).

The same fix lets a link the *user* types go past the allowlist (shell doc 4.14, *A link the user
types goes past the allowlist*). A look an application set is not the user's typing: the shell
fetches its source on the allowlist, as it fetches anything a program wrote (Q12). In the browser,
section 8's relay reaches what the allowlist or CORS keeps out.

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

## 8. The browser: pictures and videos it cannot read, through the hub

*Added 2026-12-09, from Joe's answers on the main-window bug.* In arigl-web a picture is fetched by
the page (`fetch()`) and uploaded as a texture, and a video plays in a `<video>` element whose
frames are read back. The browser lets neither happen for another origin unless that server sends
CORS headers for the page's origin, and most of the web's pictures and videos do not. Joe ruled
out drawing them as DOM elements behind the canvas ("it should be through the hub relay"): the
renderer must get real pixels, as a texture.

**What the user's links already do** (the main-window fix, transfix/libcvc#1809): a link
the user types on the Settings page is fetched past the page's allowlist, with no credential, unless
the operator's policy says `user-links allowlist`. That reaches every server that sends CORS
headers. This section is for the rest.

### 8.1 The relay: an HTTP endpoint on the hub, not relay-ws streams

Two ways were weighed. **Recommended: a plain HTTP fetch endpoint on the hub's own origin**
(sublevels' FastAPI service, behind the same Apache that serves the page and proxies `/relay-ws`).

| | HTTP endpoint on the hub | relay-ws byte streams (RELAY_STREAMS.md X8) |
|---|---|---|
| Who fetches | the hub's API process | the relay (arisrvx), as a new stream opener |
| Fits as built | a route beside the API's others | X8 streams go from one participant to another; the relay opening one is new, and room-call results stop at 1 MiB |
| A video in the page | `<video src>` on the page's origin: streamed, seekable (Range), frames readable | the whole file buffered in the page first, or a MediaSource player that libcvc does not have |
| A picture | the image cache's ordinary GET | bytes reassembled from stream frames |
| Load | Apache and the API, with HTTP caching | the room's connection, beside its poses, audio and chat |
| X9's end-to-end encryption | does not apply: the hub must read what it fetches | does not apply, for the same reason |
| Sign-in | a token check, then a ticket (below) | the relay join's identity |

**Tickets.** A `<video>` element cannot send `Authorization`, and the page keeps its TX.WTF sign-in
in memory only (no cookie; sublevels' `client/web/build.sh`). So a fetch is two requests:

1. `POST /media/ticket` with `{"url": "<the link>"}` and `Authorization: Bearer <TX.WTF token>`:
   the hub checks the token as its authenticate hook does (sublevels IDENTITY.md §3) and the URL
   (8.2), and answers `{"src": "/media/fetch/<ticket>", "expires": <unix>}`. The ticket is an
   HMAC, under a key of the hub's, of the account, the URL and the expiry (10 minutes). The hub
   keeps no table.
2. `GET /media/fetch/<ticket>`, with no header: the hub fetches the URL and streams the reply back,
   with `Range` passed through. The image cache and the `<video>` element read it as any
   same-origin URL.

The leaf keeps the user's own link. A ticket is asked for at each fetch and never saved, so a
restart, or a ticket that expired, only asks again.

### 8.2 Its limits: not an open proxy

- **Signed-in users only** (Joe). A guest gets 401, and the page says *Sign in to show pictures
  from other sites*.
- **One ticket, one URL, one account, ten minutes.** Nothing else fetches: no query parameter
  takes a URL.
- **Rates, per account:** 10 tickets a minute, 2 fetches at once, 1 GiB an hour. Over a rate the
  answer is 429, with `Retry-After`.
- **Sizes:** a picture stops at 16 MiB (libcvc's own cap for a file it reads), a video at 256 MiB.
  A reply over its cap is cut off, and the transfer ends with an error.
- **What it passes:** what the first bytes say (PNG, JPEG, GIF, WebP, MP4, WebM), not the server's
  `Content-Type`; anything else gets 415. The hub's reply sets the sniffed type,
  `X-Content-Type-Options: nosniff`, `Content-Security-Policy: sandbox; default-src 'none'`,
  `Cache-Control: private, max-age=3600`, and passes `Content-Length`, `Content-Range`, `ETag` and
  `Last-Modified` from upstream, nothing else.
- **Where it goes:** `http` and `https` only, ports 80 and 443 only. The hub resolves the host,
  refuses loopback, private (RFC 1918, fc00::/7), link-local, multicast and its own addresses, and
  connects to the address it checked (no second lookup, so DNS rebinding gains nothing). It
  follows at most 3 redirects, each checked the same way. It never forwards a cookie or a
  credential, and sends its own `User-Agent`.
- **The operator's switches** (the hub's settings, in the admin console): `media_relay` on or off
  (default on once built), and every number above. The log keeps the account, the host, the bytes
  and the outcome, for abuse; the path only as a hash.

### 8.3 Which links go through it

A host learns its relay from the operator's policy file, which already holds the page's `allow` and
`credential` lines:

```text
media-relay https://thistledown.sublevels.net/media/ txwtf.thistledown.sublevels.net
```

It names the relay's base URL and the credential it is sent with. The relay's origin must be
allowed and the credential bound to it, as for a `credential` line. In the browser, with a relay
named, a user's link to an origin that is neither the page's own nor on the allowlist goes through
the relay. A direct fetch of one that is on the allowlist and fails as CORS failures do (a network
error with no status) is tried once more through it. Natively nothing goes through it: there is no
CORS to get around, and a user's link goes straight to its server. The relay's refusals (401, 413,
415, 429) reach `ariadne.main_window.error` in words.

### 8.4 Which repository does what

| Repository | Its part |
|---|---|
| libcvc | the `media-relay` policy line (`cvc::net::NetPolicy`); the routing rule (8.3) in the image cache and the browser player; the ticket step (`host_get` with the credential, then the plain GET); the error words. Tests: a LocalHttpServer playing the hub (the ticket carries the credential, the GET carries none, the leaf keeps the link) and one playing a site without CORS; the arigl-web smoke with both. |
| sublevels (hub) | `POST /media/ticket` and `GET /media/fetch/<ticket>` in the FastAPI service, the limits and switches (8.2), Apache's `/media/` proxy rule (docs/DEPLOY.md), and `client/web/build.sh` writing the `media-relay` line into `app.policy`. Tests for each limit: a private address, a rebinding name, a redirect to one, an oversized reply, a wrong type, a guest, the rates. |
| nicotina | nothing for the relay. |
| txwtf | nothing: the hub checks tokens through its existing hook. |

## 9. Choosing one of the user's TX.WTF attachments

*Added 2026-12-09.* Joe: the main window "should allow selecting nicotina/txwtf user attachment
media". nicotina is the TX.WTF client the sublevels page mounts beside the hub's own application.
TX.WTF already has what a picker needs: `GET /social/files/search` lists the signed-in user's own
files by `mime_type_prefix` (`image/`, `video/`), tags and name, a page at a time; and
`GET /social/files/{id}/content` serves one file's bytes, to its owner with their token, and
without a token only a file marked public and global.

### 9.1 The flow

1. In nicotina's settings page (4.14, *Applications' settings pages*, under the shell's Settings
   window), a section **Main window** has *Use one of my pictures or videos...*. With no sign-in it
   says *Sign in to TX.WTF to choose one of your pictures*.
2. Its click opens nicotina's picker window: the user's pictures and videos from
   `/social/files/search`, newest first, a page at a time, each drawn small through the image cache
   (a video by its name, with a play mark), with a Pictures / Videos switch and a search field.
3. Choosing one calls SH18b's verb from nicotina's own program:

   ```lisp
   (app-set-main-window
     (dict "show" "image"
           "image.src" "https://thistledown.sublevels.net/social/files/812/content"
           "image.auth" "txwtf.thistledown.sublevels.net"
           "image.fit" "cover"))
   ```

4. The click was nicotina's own input a moment before, so the asking dialog opens at once
   (section 3): *TX.WTF asks to change the picture behind your windows, to a picture from
   thistledown.sublevels.net*, with its preview. *Allow* writes the look into the user's
   settings with `set_by` and `previous`, as every granted change does (section 4). *Remember*
   lets the next choice go through with no question.
5. nicotina needs `request.main_window` in its `requires:` (optional: true); `shell.ari`'s
   `mounts:` slot grants it (section 2).

### 9.2 What libcvc needs for it

- **The look's `image.auth` and `video.auth`**: the name of a credential the shell fetches the
  source with, only to an origin the credential is bound to, as an `image:`'s `auth:` is (§5.11).
  A private file needs the user's own token. The application may set it only when its principal
  holds that credential for the source's origin. Otherwise the request is refused before anyone is
  asked (a new line in section 2's list). The dialog says *using your TX.WTF sign-in*.
- In the browser the sign-in lives in the page's memory, so after a reload a private picture shows
  the colour until the user signs in again, and the page says so. A link of the file's own, from
  TX.WTF, is not part of the first cut (Q10).
- A granted look is the application's, not the user's typing: its source keeps to the allowlist
  and never goes past it as a typed link does (Q12). On the sublevels page the TX.WTF instance is
  the page's own origin, so it is reached anyway; on another deployment its origin needs an `allow`
  line, or TX.WTF's CORS list naming the page.

### 9.3 Which repository does what

| Repository | Its part |
|---|---|
| libcvc | SH18b itself (sections 2 to 7); `image.auth` and `video.auth` in the look, the main window's fetch with them, and the refusal; the dialog's *using your sign-in* line. |
| nicotina | the picker: a component with the settings-page section and the picker window, its `requires:` line, and the call. Tests against a stub of `/social/files/search` (pages, the Pictures / Videos switch, no sign-in), and the look the call sends. |
| txwtf | nothing (Q10). A link of a file's own that the owner can revoke would be a later change. |
| sublevels | nothing beyond the grant `shell.ari`'s slot already gives. |

## 10. Decisions

Joe, 2026-12-09: "Take all recommended". Each question below was put to him with options; the
answer is the one he took, and the design above is written to it.

- **Q1. Where a change goes: into the user's settings**, kept across runs, with *Put back* (what
  *Set as background* means everywhere). Not held only while the application runs, and the
  application does not choose per request.
- **Q2. What an answer covers: the run.** *Allow* holds for the run, as the main view's answer
  does, and *Remember* keeps it. *Don't allow* holds for the run too, so a refused application
  cannot ask again until the user changes it in *Permissions...*.
- **Q3. A setting for every application: yes.** *May change the main window: Never, Ask me,
  Always*, beside *May take over the main window*, as well as the per-application answers.
- **Q4. Sound: always muted.** An application's video is muted; the user unmutes it on the page.
- **Q5. When the dialog opens: after the application's own input.** At once when the request
  follows its input within a second; a notification otherwise, whose click opens the dialog.
- **Q6. Looks an application offers: later.** A declarative `contributes: main_window:` (choices on
  the Settings page, picked with no question) is not part of SH18b.
- **Q7. The relay's transport: an HTTP endpoint on the hub** with a ticket per link (section 8.1):
  a `<video>` element and the image cache read it as any same-origin URL, streamed and seekable.
  Not relay-ws byte streams.
- **Q8. Which links go through the relay** (section 8.3): in the browser, a user's link to an origin
  that is neither the page's nor on the allowlist, and an allowed one that fails as CORS failures
  do. Not links an application set.
- **Q9. The relay's limits, as written** (section 8.2): signed-in users only; tickets of ten
  minutes, one URL each; 10 tickets a minute, 2 fetches at once and 1 GiB an hour per account;
  pictures to 16 MiB, videos to 256 MiB; PNG, JPEG, GIF, WebP, MP4 and WebM by their bytes; ports
  80 and 443; no private, loopback or link-local address; 3 redirects. Each is a hub setting the
  operator can change.
- **Q10. A private attachment: `image.auth` and `video.auth`** (section 9.2). The shell fetches it
  with the user's TX.WTF sign-in; in the browser it shows the colour after a reload until the user
  signs in again. No TX.WTF change for the first cut.
- **Q11. Where the picker lives: nicotina's own settings page**, a *Main window* section (section
  9.1). Not an entry applications contribute to on the shell's page.
- **Q12. A look an application set is not the user's link.** Once the user allows it, its source is
  still fetched on the allowlist, and the relay covers the browser.

## 11. Building it: three libcvc PRs, then the hub and nicotina

Each libcvc piece is its own PR, after the main-window fix (transfix/libcvc#1809) and this design
(transfix/libcvc#1806) merge, in this order:

1. **SH18b-1, the grant** (sections 2 to 7): `request.main_window`, `(app-set-main-window LOOK)`
   and its answers, *May change the main window*, the asking dialog and notification, the answer
   under the application's answers key, *Permissions...*'s row, `set_by`, `previous` and *Put back*,
   the rate and the mute. Section 7's tests. *Built*: the gate lives beside SH18's in the Runtime
   (`MainViewGate::looks`), written by the frame (`refresh_look_gate`). *Put back* on the page is
   the document's own verb, `(app-put-back-main-window)`. A leaf the user changes on the page after
   an application's change makes the look theirs again (`set_by` and `previous` go), and while
   `set_by` stands a saved look's link is not the user's (Q12, across runs too).
2. **SH18b-2, a look's credential** (section 9.2): `image.auth` and `video.auth`, the main window's
   fetch with them, the refusal when the application's principal does not hold that credential for
   the source's origin, and the dialog's *using your TX.WTF sign-in*. Built on SH18b-1. *Built*:
   LOOK names the source a credential goes with (an http(s) one), and the check is the
   application's principal's store (`CredentialStore::has(name, origin)`). The dialog says
   *using your sign-in to <host>*. A source in LOOK without a credential, or one the user types,
   drops the one before.
   - **Fetched as the application's principal.** The main window fetches a private source as the
     principal whose credential it names, the application's that set it, not the shell's. The two
     differ when the catalog entry gives the application a network of its own (`net_policy`,
     `credential_store`), as bin/nicotina does. The first build fetched with the shell's store, so
     nicotina's picker (cy-pca/nicotina#87) was allowed, then showed *it needs your sign-in*.
   - **Where the principal is kept.** Beside each credential the shell writes
     `<kind>.fetched_as.*`: the application's principal, plus its own `net_policy` and
     `credential_store`, or a sandboxed one's granted `net_origins`. The Runtime records that
     principal at the look's own scope (`<bind>.image`, `<bind>.video`), where no program runs, as
     it records a mount's at the mount's scope. It fetches the picture there, and hands the
     video's player that scope. The saved settings keep `fetched_as`, so the look is still fetched
     with the application's store after it closes and after a restart.
   - **From its own process.** An application in a process of its own, started there or moved
     there (SH17f), is sandboxed. Only a local application has a store of its own, so its
     credentials are in the shell's store under its own principal (`file:` or `remote:`), for the
     origins it was granted. It asks with a call the shell runs at its scope
     (ARIADNE_SHELL_SH17.md 4.5). The principal read there is the one the shell recorded when it
     mounted the application, and a move leaves it, so the look records the same `fetched_as`
     (ariadne_sandbox_move_test).
   - **It goes with the credential, not with `set_by`.**
     - A source the user types drops both.
     - Put back writes back `previous.*`'s, which is none for the user's own look.
     - A leaf the user changes on the page (the fit, say) clears `set_by` but keeps both: the
       source is still the application's.
     - A look no application set (the document's own, or one kept from before this) is fetched
       as the shell's.
   - **Until it can fetch, nothing is fetched**: the colour shows and the page's error says why.
     That is when the principal holds no token (it needs the sign-in), or when its network cannot
     be had (a policy file that no longer loads).
3. **SH18b-3, the relay's client** (section 8.3): the `media-relay` policy line, the routing rule
   in the image cache and the browser player, the ticket step, and the relay's refusals in words.
   It needs #1809's user links, not SH18b-1 or -2. *Built* against the hub's endpoints in
   cy-pca/sublevels#191: the routing is in `fetch_bytes`, the cache's started fetches and
   `make_player` (a video waits for its ticket), so it works with every player; it applies where
   the transport keeps the browser's same-origin rule (`HttpClient::keeps_same_origin_rule`),
   which native tests stand in for. A video on an allowed origin that sends no CORS headers is not
   retried through the hub: the page's `<video>` element loads it itself, and only a picture's
   failure can be seen as a CORS one.

What each piece in another repository waits for:

- **nicotina's picker** (section 9) calls `app-set-main-window`, so it needs SH18b-1. A user's
  TX.WTF files are private unless marked public, so it needs SH18b-2 as well to show them. It can
  be written against both once they merge; it ships with a libcvc release that holds both (its
  `min_libcvc`).
- **The hub's relay** (section 8): `POST /media/ticket` and `GET /media/fetch/<ticket>`, their
  limits and Apache's rule need nothing from libcvc; section 8.1 and 8.2 are the contract, and they
  can be built now. `client/web/build.sh` writing the `media-relay` line into `app.policy` waits for
  SH18b-3 in the arigl-web the page serves: before it, a line the host does not know makes the
  whole policy file fail, and arigl stops at start (`arigl: --net-policy: ...`), so the page would
  not load at all.

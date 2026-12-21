# Ariadne themes: colours, style, fonts and the main window's look, chosen in Settings

*Design, 2026-12-20, at master 7fd49aabd. Nothing here is built. Joe settled each question in
section 12 as its recommended answer, (a), on 2026-12-20 ("Take all recommended"), and the design
is written to those answers. Appendix A drafts the theme file's format and appendix B maps each
colour role onto each backend. Citations: spec §N is
[ARIADNE_SPEC.md](../ARIADNE_SPEC.md), guide §N is [ARIADNE.md](../ARIADNE.md), shell 4.N is
[ARIADNE_SHELL.md](ARIADNE_SHELL.md), SH17 4.N is [ARIADNE_SHELL_SH17.md](ARIADNE_SHELL_SH17.md),
SH18b N is [ARIADNE_SHELL_SH18b.md](ARIADNE_SHELL_SH18b.md) and canvas N is
[ARIADNE_CANVAS.md](ARIADNE_CANVAS.md). Paths and line numbers are at 7fd49aabd; implementers
re-check each before editing.*

## 1. Why

Joe asked (2026-12-20) whether the shell can change the UI's colour scheme or style in Settings,
where the backend allows it (window styling, the UI font and so on), and said there should be
themes to choose from, perhaps premade theme packages that bundle all the colours, the style and a
background picture or video.

Today it cannot. The user chooses what the main window shows behind every window (shell 4.14) and,
in a GL host only, the UI's size. Nothing else about how the UI looks is the user's to choose:
ImGui draws its one built-in dark style with one font, the terminals draw fixed colours, and a
document's colours are whatever its author wrote.

This design adds **themes**: data-only packages that name colours by their role (surface, text,
accent, warning and so on), the style's metrics, fonts, a dark and a light variant, and optionally
a look for the main window. The user picks one on a new *Appearance* section of the shell's
Settings, sees it applied at once, overrides single values and resets them. Each backend applies
what it can and says what it cannot, as the *Main window* section already does. Documents may name
roles (`color: accent`) so they follow the theme; colours they spell out stay as written.

**The house rules it follows.**

- **The state tree holds the choice.** The user's theme, mode and overrides live under
  `shell.settings.appearance`, read by the runtime as `main_window:` reads its subtree; what was
  applied is mirrored under `ariadne.appearance`. A theme file is a resource those settings name,
  as `main_window.image.src` names a picture: the runtime decodes it and does not copy it into the
  state tree (4.1 says why).
- **No singletons.** The resolved look lives on the Runtime (one per `cvc::app`) and on each backend
  instance; the theme model is pure functions; the built-in themes are files, read per call. Each
  phase's tests run two apps with different themes.
- **Data, not code.** A theme has no programs, no expressions and no keys in the state tree. It can
  colour, size and set the fonts of what a backend draws, and nothing else (section 10).
- **Nothing changes until the user chooses.** The default theme is today's look on every backend,
  so no existing golden moves in the phases that add the machinery (5.2, 13).

## 2. What exists (checked at 7fd49aabd)

**The main window's look** (SH18 and SH18b, shell 4.14).
[`main_window.h`](../../inc/cvc/ariadne/main_window.h): `show` is `scene`, `image`, `video`,
`color` or `gradient`, read each frame from `shell.settings.main_window.*`. The shell's Settings
window ([`shell.ari`](../../src/cvc/ariadne/components/shell.ari), `window: Settings` at line 412)
opens with a *Main window* section: *Shows*, a picture or a video with *Fit*, *Loop* and *Muted*,
*Colour*, a gradient's *From*, *To* and *Angle*, *Set by ... Put back* (SH18b), then *May take over
the main window* and *May change the main window*. What a host cannot draw it draws as the colour,
mirrors what it drew to `ariadne.main_window.shows`, and the section says "This host cannot show
that here: it shows the colour instead." This design copies that pattern for whatever a backend
cannot honour of a theme.

**Settings shared with applications** (SH9, shell 4.8). A top-level `shares:` names keys that an
application holding `access.settings` finds at `host.settings.<name>`, as a read-write link
(read-only with `access.settings.read`); `grants: [{access.settings: [theme]}]` narrows the names.
`theme: shell.settings.theme` is only the example in 4.8, and 4.14 says "a theme application might
be shared `show`, `color` and `gradient`". No theme key exists. `shell.ari` has no `shares:` block,
and its `mounts:` slot neither grants nor asks for `access.settings` (lines 566-579), so no
application can hold it today. SH9 built `ask:` for bare tokens only: an asked item takes no list
of names. SH18b adds `request.main_window`: an application asks with `(app-set-main-window LOOK)`,
the user answers, and the look goes into the user's settings with *Set by ... Put back*.

**Saved settings** (SH16). `saved: [shell.settings]` in `shell.ari` keeps every leaf under
`shell.settings` in `<config>/cvc/shell/Shell.settings` (owner-only; in a browser, the page's
localStorage), as `cvc-saved-settings/1` JSON, each value up to 64 KiB (`kSavedValueMax`,
[`saved_settings.h`](../../inc/cvc/ariadne/saved_settings.h)). Any key under
`shell.settings.appearance` is therefore kept across runs with no new code. `ari run` and `arigl`
read the same file, so a terminal and a GL window share the shell's settings.

**The UI's size, in GL hosts only.** `ImGuiOverlay::setUiScale` and `setTouchMode`
([`ImGuiOverlay.cpp`](../../src/cvcGL/ImGuiOverlay.cpp) 1254, 1266; a touch device starts at 100 %,
`kTouchUiScale`). `applyScale` (824) re-derives the whole `ImGuiStyle` from a pristine copy taken
once, after `ImGui::StyleColorsDark()` (1084, 1122), because `ScaleAllSizes` multiplies in place and
must never run twice; it also sets `FontScaleMain` and `FontScaleDpi`. The size is state through
cvcGL's `UiSettings` ([`Settings.h`](../../inc/cvc/gl/Settings.h)):
`<scene>.viewers.<viewer>.ui.scale`, beside `touch_mode` and `touch_scroll`. It is not a shell
setting, and a terminal has no such size.

**One style and one font in ImGui.** `StyleColorsDark()` at context creation, and no other style
call. The font comes from `load_ui_font` (428): memory, a path (`setUiFontPath`), `$CVC_UI_FONT`,
a fixed list of system files (DejaVu Sans, Noto Sans, Liberation Sans, Arial Unicode, Helvetica,
Arial, Segoe UI), the bundled DejaVu Sans Mono, then ImGui's ASCII vector face, with DejaVu Sans
Mono's symbols and Twemoji merged under it in FreeType builds. It is chosen once per app, before
the ImGui context exists (`ui_font_settings`), at `FontSizeBase` 16. ImGui 1.92's fonts are dynamic
(baked again at the size drawn), which the UI size already relies on.

**Fixed colours in the backends.**

- **ImGui** ([`ImGuiBackend.cpp`](../../src/cvcGL/ariadne/ImGuiBackend.cpp)) takes nearly every
  colour from ImGui's style (`ImGuiCol_TextLink` for links, 3012), but fixes a few: the tray
  badge's tones (blue, amber and red, `kTone` at 1301) and the dark backdrops behind pictures and
  labels. A layout's `border_color` is pushed over the table's border colours (2278). The chart's
  slots are a light and a dark set, picked by the luminance of `ImGuiCol_WindowBg`
  ([`chart_imgui.cpp`](../../src/cvcGL/ariadne/chart_imgui.cpp) 60-82, `kLight` and `kDark`).
- **FTXUI** ([`ftxui_backend.cpp`](../../src/cvc/ariadne/ftxui_backend.cpp)) draws in the
  terminal's own foreground and background, shows focus and selection `inverted` (26 sites), and
  fixes a few colours: links cyan (424), code runs on the 256-colour greys 23 and 37 (415), the tray
  badge blue, yellow and red (3165), a lit card's `GrayDark` (4248) and the failure notice black on
  yellow (6176). A window's frame is `ROUNDED`, `HEAVY` while it has the focus (3683); a group's
  border is `ROUNDED` in its `border_color` (3863). The colour depth is `Options::palette` (`Auto`,
  `TrueColor`, `Colors256`, `Colors16`) over `Terminal::ColorSupport()`; at `Palette1` (mono)
  pictures are drawn as text.
- **tvision** ([`tvision_backend.cpp`](../../src/cvc/ariadne/tvision_backend.cpp)): `App` (414)
  subclasses `TApplication` and keeps tvision's own application palette (no `getPalette` override),
  so the desktop, the menus and the window frames are tvision's colours; a content view's
  `getPalette` (888) picks its window's scroller entries; window bodies are FTXUI's cells laid out
  at full colour, which tvision draws as the nearest the terminal has; the tray badge uses fixed
  BIOS colours (853).
- **The pages.** [`arigl-web.css`](../../src/arigl/web/arigl-web.css) fixes `color-scheme: dark` and
  the variables `--bg`, `--fg`, `--dim`, `--line`, `--accent` and `--bad` for the page around the
  canvas (loading, errors). [`ari-web.css`](../../src/ari/web/ari-web.css) does the same for
  `ari.html`, and [`ari-web.js`](../../src/ari/web/ari-web.js) (78) gives xterm.js a theme with one
  colour, `background: '#0f1115'`.

**Colours a document writes** (spec §10.2 `color:`, guide §5.26,
[`color_value.h`](../../inc/cvc/ariadne/color_value.h)). `color:` on a text, a button's or menu
item's label and a radio; `background: { color: }` on a window, an overlay, a group or a panel; a
layout's `border_color`; a chart series' `style` (a line, `c0` to `c7` or `#rrggbb`); a scene
label's colours. A colour is `[r, g, b]`, `#rrggbb`, `#rgb`, `r,g,b`, or `c0` to `c7`, the chart's
eight categorical slots (`kColorSlots`); `""`, `none` and `default` mean the widget's own colour;
any other word warns at load and draws the widget's own colour. So `c0` to `c7` are already names
resolved at draw time, and the reader already has a place for more names. Rich text runs (spec
§10.3 `text:` `runs:`) carry style words, not colours; canvas 13.3 adds `color` to a shape's runs,
and a canvas shape with no colour of its own draws in the text colour (canvas 3.2).

**Something else is already called a theme.** A world theme (`theme:` on a generated world node,
`world.theme`, [`world_theme.h`](../../inc/cvc/world/world_theme.h), guide §5 near line 2688) says
which model assets a generated city builds. Its packages are fetched through the data store when
they are not installed ([`world_model_packages.h`](../../inc/cvc/ariadne/world_model_packages.h)):
natively the whole package, in a browser its `-web` edition. This design's themes are a different
thing, so its code says `ui_theme` and its block `appearance:` (3.1), and it borrows the world
themes' package fetching (7.2).

**Following the system.** Nothing reads the system's light or dark setting. cvcGL links SDL3
(`<SDL3/SDL.h>` in `SdlWindow.h`, `ImGuiBackend.cpp`), which has `SDL_GetSystemTheme()` and the
event `SDL_EVENT_SYSTEM_THEME_CHANGED`.

**What does not exist.** No user choice of colours, style or fonts on any backend; no colour roles;
no theme format; no Appearance section; no light or dark switch; no contrast check anywhere.

## 3. What a theme is

### 3.1 A package of data

A theme is a JSON file, format `cvc-ui-theme/1` (appendix A): `theme.json` in a directory with the
pictures, videos and fonts it names, or a lone `<id>.theme.json` with none. It is JSON as world
themes (`world_theme_from_json`), model assets (`cvc-model-asset/1`) and saved settings
(`cvc-saved-settings/1`) are, and a JSON schema beside `ari.v1.schema.json` describes it. It holds:

- `id` (`[a-z0-9_-]`, at most 64 characters), `name`, `description`, `author`, `license`, and
  `credits` for its media;
- `variants`: `dark`, `light` or both, each a set of colour roles (3.2) with an optional
  `main_window` look (3.7), `terminal` colours (3.8) and `canvas` defaults (3.9);
- `metrics` (3.4) and `fonts` (3.5), shared by the variants unless a variant gives its own;
- `default_variant`, the one shown when the user asks for neither (3.6);
- optionally `imgui`, a table of exact `ImGuiCol_` colours that win over the roles' mapping for an
  author who wants ImGui exactly so (5.2).

Nothing in it runs: no programs, no expressions (a value that starts with `(` is refused, unlike a
document's `color:`), and no state keys. Its C++ name is `ui_theme`
(`inc/cvc/ariadne/ui_theme.h`), so it is never confused with a world theme.

### 3.2 Colour roles

Colours are named by what they do. A role is a colour, `#rrggbb` or `#rrggbbaa`. A variant must
give four roles, `background`, `surface`, `text` and `accent`, and may give the rest; 3.3 derives
the ones it leaves out.

| Role | What it colours |
|---|---|
| `background` | what lies behind everything: what `show: theme` draws when the theme has no picture (3.7), a terminal's screen under `terminal: theme` (3.8), a page's background |
| `surface` | a window's body |
| `raised` | what sits over a window: the menu bar, menus, right-click menus, popups, tooltips |
| `title`, `title_active` | a window's title bar, and the focused window's |
| `text` | text |
| `muted` | secondary and disabled text, hints, a menu item's shortcut |
| `border` | window and group borders, separators, a table's seams |
| `control` | an input's field, a checkbox's box, a slider's track, a scroll bar's track |
| `accent` | buttons, a slider's grip, a tick, the chosen tab or row, a progress bar |
| `on_accent` | text and marks drawn on a solid `accent` or `focus` |
| `selection` | selected rows and items, and the background of selected text |
| `focus` | the keyboard focus |
| `link` | links in rich text (spec §10.3 `runs:`) |
| `info`, `success`, `warning`, `error` | notices, the tray badge's tones, status dots, the failure notice; `on_info` and the others are the text drawn on them |
| `code` | the background of code runs |
| `scrim` | what dims the rest behind a modal window or a picture shown alone |
| `c0` to `c7` | the chart's categorical slots (spec §10.2), when the theme restates them |

The roles are a closed list in `cvc-ui-theme/1`. A role the reader does not know warns and is
skipped, so a theme written for a later version still loads.

### 3.3 Derived roles

A theme that gives only the four required roles still looks complete, because every other role is
derived from them. So a small theme is easy to write, and one override (the accent, say) carries
through everything built on it.

- Derivation works in OKLab, so a lightness step looks the same in a dark and a light variant. It
  is `ui_theme.cpp`'s own few lines: two 3×3 matrices and a cube root.
- `raised` is `surface` one lightness step toward `text` (0.06 L); `title` is `raised`, and
  `title_active` mixes `title` 35 % toward `accent`; `muted` mixes `text` toward `surface` until
  it is 4.5:1 on `surface` (section 9); `border` is `text` mixed 80 % toward `surface`; `control`
  is `surface` mixed 8 % toward `text`; `selection` is `surface` mixed 35 % toward `accent`; `focus`
  is `accent`; `link` is `accent` stepped in lightness until it is 4.5:1 on `surface`; `on_accent`
  and each `on_<tone>` is black or white, whichever contrasts more; `code` is `control`; `scrim` is
  `background` at 60 % opacity.
- `info` is `accent`; `success`, `warning` and `error` start from fixed hues (green, amber, red) at
  the variant's lightness and are stepped until they read on `surface` (3:1 as a fill, 4.5:1 as
  text).
- Hover and pressed states (ImGui's `*Hovered` and `*Active`) are derived by each backend from the
  role they vary (5.2), not roles of their own.
- `c0` to `c7` default to the slots the chart already uses for the variant (`kDark` or `kLight`).

The derivation's constants belong to `cvc-ui-theme/1`: changing them changes every theme that
relied on them, so it would be a new format version. TH1's tests pin them.

### 3.4 Style metrics

In px at UI size 100 %, each clamped to its range. They are ImGui's; the terminals draw cells, and
only the frame's line style (3.8) means anything there.

| Metric | Range | ImGui |
|---|---|---|
| `window_rounding` | 0 to 16 | `WindowRounding`, `ChildRounding`, `PopupRounding` |
| `control_rounding` | 0 to 12 | `FrameRounding`, `GrabRounding`, `TabRounding`, `ScrollbarRounding` |
| `window_border` | 0 to 3 | `WindowBorderSize`, `ChildBorderSize`, `PopupBorderSize` |
| `control_border` | 0 to 3 | `FrameBorderSize` |
| `window_padding` | [0 to 32, 0 to 32] | `WindowPadding` |
| `control_padding` | [0 to 24, 0 to 16] | `FramePadding` |
| `spacing` | [0 to 24, 0 to 16] | `ItemSpacing` |
| `inner_spacing` | [0 to 16, 0 to 16] | `ItemInnerSpacing` |
| `indent` | 0 to 48 | `IndentSpacing` |
| `scrollbar` | 6 to 32 | `ScrollbarSize` |

A metric a theme leaves out keeps ImGui's default, which is today's value.

### 3.5 Fonts

Two roles, `ui` (everything) and `mono` (code runs, and later a code view), each with `family`,
`size` (px at UI size 100 %; today 16) and `weight` (100 to 900), and optionally `files` (`regular`,
`bold`, `italic`, `bold_italic`) inside the theme's own directory. A family comes from the bundled
faces and the fonts in installed theme packages, or from a font file the user picks as an override
(Q5); system fonts are not looked up by family. A family that cannot be found keeps today's
chain, and the Appearance section says which family was missing. CV9's bold and italic faces
(canvas 13.3, item 4) come from the same family's files. A terminal always draws in its own font,
so the terminals report `fonts: no` (5.1).

### 3.6 Dark, light and the system

`mode` is `dark`, `light` or `system`. A theme with both variants shows the one the mode asks for;
a theme with one variant always shows that one. `system` follows the host's setting (4.4) and,
when the host cannot tell, shows the theme's `default_variant`. The default mode is `dark`, today's
look, until the user chooses (Q2).

### 3.7 The main window's look

A variant may carry `main_window`: the leaves of `shell.settings.main_window` that describe a look
(`show` as `image`, `video`, `color` or `gradient`; `image.src`, `image.fit`; `video.src`,
`video.fit`, `video.loop`, `video.muted`; `color`; `gradient.*`), never `override`, `change` or
`set_by`. A picture's or a video's source is a path inside the theme's directory (section 10).

`main_window` gains a kind (Q4), `show: theme` (beside the canvas's `show: canvas`, canvas 5),
meaning "the theme's look": the current variant's `main_window`, or its `background` colour when
it has none. It is drawn exactly
as the same look written in the user's own leaves would be (SH18's drawing, fallbacks and mirror),
and it follows the theme live: switching between dark and light, or picking another theme,
changes the picture at the next frame. The user's own picture, video, colour and gradient stay in
their leaves underneath, so choosing *A picture* again brings their own picture back. When the user
picks a theme that has a look, the Appearance section offers *Use its background*, which writes
`show: theme`. SH18b's LOOK does not take `theme`: an application's look is its own picture or
colour, and the theme is the user's.

### 3.8 Terminal colours

A variant may carry `terminal`:

- `ansi`: for each role, one of the 16 ANSI colours by name (`black`, `red`, ..., `bright_white`),
  `default` (the terminal's own foreground or background), or an xterm 256-colour index (`"235"`,
  as today's code runs use), which a 16-colour terminal draws as its nearest of the 16. It is what
  every terminal draws under `terminal: own` (Q3), and what a 16-colour terminal draws under
  `theme`. Left out, each role takes the nearest of xterm's 16 default colours in OKLab, except
  `text`, `surface`, `raised` and `background`, which take `default`, so a theme never fights the
  terminal's own colours unless the user asks it to.
- `palette`: 16 colours plus foreground, background and cursor, for a terminal whose own palette
  the shell sets, which today is only xterm.js in `ari.html` (5.3). A real terminal's palette is
  never changed (no OSC 4): some keep the change after the program exits.
- `frame` and `frame_focused`: `rounded`, `light`, `heavy` or `double`, FTXUI's frame styles for a
  window and for the focused window; today's are `rounded` and `heavy`.

### 3.9 Canvas defaults

A variant may carry `canvas`: `ink`, the colour a shape with neither `fill` nor `stroke` draws in
(today the text colour, canvas 3.2), and `paper`, what a `canvas:` widget clears to (today
nothing). Left out, `ink` is `text` and `paper` is transparent. They are read once the canvas
widget exists (CV2), and canvas shapes may also name any role (section 8).

### 3.10 An example

```json
{
  "format": "cvc-ui-theme/1",
  "id": "harbour",
  "name": "Harbour",
  "description": "Slate blues, with a generated coast at dusk behind the windows",
  "author": "libcvc",
  "license": "CC-BY-4.0",
  "default_variant": "dark",
  "metrics": { "window_rounding": 6, "control_rounding": 4, "control_border": 1,
               "control_padding": [8, 5], "spacing": [8, 6] },
  "fonts": { "ui": { "family": "DejaVu Sans", "size": 16 } },
  "variants": {
    "dark": {
      "colors": { "background": "#0b0f18", "surface": "#141b26", "text": "#d8dee9",
                  "accent": "#5aa9e6", "warning": "#e0b050" },
      "main_window": { "show": "image", "image": { "src": "media/coast-dusk.jpg", "fit": "cover" },
                       "color": "#0b0f18" },
      "terminal": { "ansi": { "accent": "bright_blue" } }
    },
    "light": {
      "colors": { "background": "#e9eef4", "surface": "#fbfcfd", "text": "#1d2733",
                  "accent": "#1f6fb2" },
      "main_window": { "show": "image", "image": { "src": "media/coast-noon.jpg", "fit": "cover" },
                       "color": "#e9eef4" }
    }
  }
}
```

## 4. The user's choice in the state tree

### 4.1 The `appearance:` block

A new top-level block, shaped as `main_window:` is:

```yaml
appearance:
  bind: shell.settings.appearance     # read from here
  theme: default                      # the defaults, for leaves the subtree does not hold
  mode: dark
```

- **Only the outermost document's.** The look is the shell's; a mounted document's `appearance:`
  warns and is ignored (Q11).
- **Literal.** A document without settings writes the fields in the block and leaves out `bind:`;
  run alone, that is its look. The user's own choice still wins over it (Q12, section 11).
- **Read when it changes.** The runtime resolves the look again only when the read lane's write
  generation moves under the bound subtree (`written(path)`, as `emit_heatmap` does, canvas 2), when
  the system's mode changes, or when the theme catalogue changes; not every frame.

| Leaf | Values | Default |
|---|---|---|
| `theme` | an installed theme's id | `default` (today's look) |
| `mode` | `dark`, `light`, `system` | `dark` (Q2) |
| `terminal` | `own` (the terminal's colours), `theme` | `own` (Q3) |
| `scale` | the UI's size, 0.5 to 3 (Q1) | the host's own: 1, or `kTouchUiScale` on a touch device |
| `colors.<role>` | an override of one role | none |
| `metrics.<name>` | an override of one metric | none |
| `fonts.<role>.{family, size, weight, file}` | an override of one font | none |

The overrides have the shape of a theme's variant, so *Save as a theme file...* (later) writes them
straight out.

**Why the theme file is not copied into the state tree.** The settings hold what the user chose.
The theme file is a resource that choice names, as `main_window.image.src` names a picture: the
runtime reads it, keeps its parsed form on the Runtime keyed by its id and its file's stamp, and
reads it again when either changes. Copying a whole theme into `shell.settings` would make SH16
save a stale copy of every theme the user ever picked, and would hide a package's update. A
document sees the resolved roles in the mirror (4.3).

### 4.2 Resolving

`resolve_ui_look(theme, variant, overrides, host facts)` is pure and returns a `UiLook`:

1. the variant's roles, and the theme's metrics and fonts (a variant's own win);
2. the user's overrides;
3. derivation (3.3) for every role still empty, so an `accent` override changes `selection`,
   `link`, `focus` and `title_active` too;
4. the contrast floor (section 9): a `text`, `muted` or `link` under 3:1 on `surface` falls back to
   the theme's own value, and the Appearance section says why;
5. the UI's size.

A `UiLook` carries a revision. The Runtime calls `Backend::apply_ui_look(const UiLook &)` when the
revision moves, before any window is drawn that frame; the base class does nothing. A theme that
cannot be used (not installed, malformed, past its caps) resolves as `default`, and the mirror says
why (`status: failed`, `error`): "Harbour is not installed: showing Default."

### 4.3 What it mirrors

Under `<prefix>.ariadne.appearance`, written by the runtime only when something changes:

- `theme` (the id applied), `variant` (`dark` or `light`), `system` (`dark`, `light`, or `""` when
  the host cannot tell), `status` and `error`;
- `themes.<i>.{id, name, description, variants, source, swatch.<role>, thumbnail}`: the installed
  themes, for the Appearance section's list (`source` is `builtin`, `package`, `user` or `available`
  for a package not yet installed, 7.2);
- `roles.<role>`: each resolved colour as `#rrggbb`, so the section, and a document that computes
  colours, can read them;
- `honours.{colors, metrics, fonts, main_window}`: what this host does with them (5.1);
- `contrast.<pair>`: the ratios section 9 checks, for the section's contrast lines.

### 4.4 Following the system

| Host | How it tells | When it changes |
|---|---|---|
| `arigl`, `ariglx` (an SDL3 window) | `SDL_GetSystemTheme()` | `SDL_EVENT_SYSTEM_THEME_CHANGED` |
| `arigl` over a VTK window | the same call where SDL's video is initialised; TH3 checks each platform, and where it is not the host reports `""` | the same event |
| `arigl-web`, `ari.html` | `matchMedia('(prefers-color-scheme: dark)')` | its `change` event |
| `ari` (FTXUI, tvision) | the terminal's background colour by the OSC 11 query, dark under 0.5 L; with no answer within 100 ms, `COLORFGBG`; else `""` | at start only |

A host hands the answer to the Runtime (`AppRuntime::set_system_appearance`), which mirrors it and,
under `mode: system`, resolves again.

## 5. Backends

### 5.1 What each backend honours

`Backend::ui_look_support()` says what a backend does with a look, and the runtime mirrors it to
`ariadne.appearance.honours`. The Appearance section shows a line for each thing this host does not
honour, as the *Main window* section does for its kinds.

| Backend | Colours | Metrics | Fonts | System mode |
|---|---|---|---|---|
| ImGui (`arigl`, `ariglx`, `arigl-web`) | all | all | yes (Q5) | yes |
| FTXUI at truecolour | all under `terminal: theme`; under `own`, the terminal's colours and the `ansi` accents | frame styles | no: the terminal's font | OSC 11 |
| FTXUI at 256 colours | the nearest of 256, checked for contrast (section 9) | frame styles | no | OSC 11 |
| FTXUI at 16 colours | the variant's `ansi` | frame styles | no | OSC 11 |
| FTXUI mono | none: bold, dim, underline and inverse, as today | frame styles | no | no |
| tvision | its application palette from the roles, in full colour, drawn as the nearest the terminal has | none: tvision's frames | no | OSC 11 |
| `ari.html` | as FTXUI, and the terminal's own palette (`terminal.palette`) | frame styles | no | yes |
| the base class, the text form | none | none | no | no |

No capability token is added: a document does not need to know how a theme is drawn, and one that
names roles is drawn correctly on every backend (section 8).

### 5.2 ImGui

`src/cvcGL/ariadne/ui_theme_imgui.cpp` (new) turns a `UiLook` into an `ImGuiStyle`: each
`ImGuiCol_` from its role by appendix B's table, the hovered and pressed shades as lightness steps
of the role they vary, the theme's `imgui` table over that, and the metrics onto the style's
sizes. The table covers every `ImGuiCol_` below `ImGuiCol_COUNT`, and a test fails when an ImGui
update adds one the table lacks.

- **Scaling.** The look's style becomes the overlay's pristine copy: a new
  `ImGuiOverlay::setBaseStyle(const ImGuiStyle &)` replaces `pristineStyle` and resets
  `appliedScale`, so `applyScale` derives the scaled style from it at the next frame. The live style
  is never scaled again in place (2), and touch mode's `TouchExtraPadding` is kept.
- **The UI's size.** A `scale` leaf (Q1) sets the overlay's size through `setUiScale`; with no leaf,
  the host's own size stands, touch mode's included. cvcGL's `ui.scale` key follows it as it
  follows any call.
- **Fixed colours become roles**: the tray badge's tones (`info`, `warning`, `error`), the dark
  backdrops (`scrim`), and the chart's slots (the look's `c0` to `c7`, in place of the `WindowBg`
  luminance test).
- **The `default` theme is ImGui's own.** It is marked `native`: in ImGui its dark variant is
  `StyleColorsDark()` exactly and its light variant `StyleColorsLight()`, with today's metrics and
  font, and only the colours ImGui has no style entry for (the tray's tones, the backdrops) come
  from its roles, which are today's fixed values. A user's override of a role on `default` is
  mapped onto ImGui's own style by appendix B, so it changes only the entries that role names.
  TH3's test compares the style `default` produces with `StyleColorsDark()` field by field.
- **Fonts** (TH7). ImGui 1.92 takes fonts after the first frame when the renderer backend handles
  textures (`ImGuiBackendFlags_RendererHasTextures`, which 1.92's `imgui_impl_opengl3` sets). A
  changed family is added to the atlas and made the default; a changed size is `FontSizeBase`. TH7
  measures a switch and checks it under WebGL2.

### 5.3 The browser

`arigl-web` is ImGui (5.2). Its page gets the look too: when the look changes, the runtime sets the
page's CSS variables through one EM_JS call (`--bg` from `background`, `--fg` from `text`, `--dim`
from `muted`, `--line` from `border`, `--accent` from `accent`, `--bad` from `error`) and its
`color-scheme` from the variant, so the loading screen and the error lines match the UI.

`ari.html` sets xterm.js's own theme (`term.options.theme`: foreground, background, cursor,
selection and the 16 ANSI colours) from the variant's `terminal.palette`, derived from the roles
when the theme gives none. It is the one terminal whose own palette the shell sets, so there
`terminal: own` means the theme's palette, and the FTXUI cells inside it are drawn as in any
terminal (5.4). `ari-web.css` gets the same variables as `arigl-web.css`.

### 5.4 FTXUI

The backend keeps a `TermLook`, the roles as `fx::Color` at the terminal's depth, built in
`apply_ui_look`; the fixed colours of section 2 read it.

- **`terminal: own`** (Q3, the default) is today's look: the terminal's foreground and
  background, focus and selection inverted, and the few fixed colours (links, code runs, the tray's
  tones, the failure notice, a lit card) from the variant's `ansi`. For `default` those are
  today's colours, so its output is today's, byte for byte.
- **`terminal: theme`** paints: a window's body `surface` behind `text`, menus `raised`, the focused
  item `focus` behind `on_accent` in place of inverse, selection `selection`, frames and seams
  `border`, a title `title` or `title_active`, and the main window's backdrop `background` under
  `show: theme`. At truecolour the roles' own colours; at 256 the nearest; at 16 the variant's
  `ansi`. A pair whose two colours become one at that depth (section 9's check) falls back to the
  terminal's own colours and inverse for that pair.
- **Mono** keeps today's attributes; nothing is coloured.
- **Frames** take `frame` and `frame_focused` (3.8) in place of the fixed `ROUNDED` and `HEAVY`.

### 5.5 tvision

`App::getPalette` is overridden. Under `terminal: theme` it returns tvision's application palette
(the `cpAppColor` layout: desktop, menu bar and menus, the window kinds, dialogs, status line)
built from the roles by appendix B as `TColorAttr` in RGB, which tvision draws as the nearest the
terminal has. Under `terminal: own` it returns tvision's own palette, today's look; on a mono
terminal tvision's `apMonochrome` palette. The window bodies are FTXUI's cells (5.4). A change of
look redraws the desktop and the menu bar. Frames, shadows and the window's buttons are tvision's
own: metrics are not honoured.

### 5.6 The text form

A backend with no colour (the base class, `terminal: text`) draws nothing differently. A theme's
fonts and metrics mean nothing there either; the Appearance section says so through `honours`.

## 6. Settings: the Appearance section

A new first section of the shell's Settings window, above *Main window*, every row a widget each
backend draws:

- **Theme.** One row per installed theme, from the mirror's `themes.*`: its name, a strip of
  swatches (`background`, `surface`, `text`, `accent`, `warning`, `error`, each a small group with
  a `background: { color: }`), and a thumbnail of its background picture when it has one. Picking
  a row writes `theme`, and the whole UI takes it at the next frame (Q6). *Revert* returns to
  the theme the section showed when it was opened (kept in `shell.appearance_before`, outside
  `shell.settings`, so it is not saved). A package not yet installed shows *Get* (7.2).
- **Mode.** *Dark*, *Light*, *Follow the system*, shown when the theme has both variants, with "The
  system is dark" (or light) beneath it from the mirror, or "This host cannot tell".
- **UI size** (Q1). A slider from 50 % to 300 %, on hosts that have one (`visible_when` the
  host draws in pixels).
- **In a terminal.** *Use the terminal's colours* or *Use the theme's colours* (`terminal`). It is
  offered on every host, since `ari` and `arigl` share these settings.
- **Use the theme's background** (Q4), shown when the theme has a main-window look and the main
  window does not already show it: it sets `main_window.show` to `theme`.
- **Customise** (a collapsing section). A colour picker for each role a user is likely to change
  (`background`, `surface`, `raised`, `text`, `muted`, `accent`, `selection`, `focus`, `link`,
  `warning`, `error`), each with *Reset*, which deletes its override; sliders for the metrics; the
  fonts' family (a list of the families available) and size; *Reset all*.
- **Contrast.** "Text on windows: 13.2:1" and the other pairs of section 9, from the mirror, each
  marked when it is under its threshold, so a user who overrides a colour sees what it costs.
- **What this host shows.** From `honours`: "This terminal shows 16 colours: the theme's nearest
  ones are used." "A terminal uses its own font: the font settings apply in the graphical shell."
  "This host draws no colour."
- **Applications** (Q9). The running applications that hold `access.settings` for the
  appearance, listed by name from `ariadne.apps.<key>.grants`; *Reset all* puts back the theme's
  own values whoever changed them.
- **Install a theme from a file...** A path field and *Install*, using the file dialog where the
  backend has one (guide §10.8, `file-pick`). It checks the file (section 10) and copies it into
  the user's themes folder (7.3).

The section and the *Main window* section stay separate: one is the UI's look, the other what lies
behind it. `show: theme` is the one link between them.

## 7. Premade themes, and more

### 7.1 Built in

Shipped with libcvc as files under `src/cvc/ariadne/themes/`, installed beside the shell's
components and found as `cvc://themes/<id>/theme.json`, as `cvc://components/shell.ari` is
(spec §4.4); in a browser build they ship in the page's data as the components do. Their ids are
reserved: an installed theme with one is refused.

| Id | Name | Variants | What it is |
|---|---|---|---|
| `default` | Default | dark, light | today's look on every backend (`native`, 5.2) |
| `high_contrast` | High contrast | dark, light | black and white with a yellow (dark) or blue (light) focus, borders 2 px, every text pair 7:1 or more |
| `slate` | Slate | dark, light | cool blue-greys, AA throughout, the same roles on every backend |
| `sand` | Sand | dark, light | warm greys and an orange accent, AA throughout |

So *Dark* and *Light* are the mode of any of them, and *High contrast* is a theme of its own.

### 7.2 Full looks, as packages

A look with a background picture or video ships as a cvcpkg package, `ui-theme-<id>`, installed
to `share/cvc-themes/<id>/` (its `theme.json`, its media and their credits), because media are
too large for libcvc's repository. The shell fetches it through the data store as it fetches a
world theme's model packages (`world_model_packages.h`): natively the whole package with the
network on, in a browser its `-web` edition (a picture at 1920 px across, a shorter video at
720 p). Each package's manifest is also built into libcvc's list of themes (its name, description,
roles and a small thumbnail), so the Appearance section lists it as *available* before it is
installed. Picking one applies its colours at once and its background when the package arrives,
as a generated world shows what is installed while its packages are fetched.

The first three have media that libcvc renders itself (Q7), so their licence is libcvc's own:

- `coast`: a generated world's harbour at dusk (dark) and at noon (light), pictures;
- `molecule`: a TexMol surface of a protein, dark and light, pictures;
- `flyover`: a slow loop over generated terrain rendered by `arigl`, a video in a format the main
  window already plays, with its first frame as a picture for hosts that play no video.

### 7.3 Installing more

Three ways (Q8):

- **A file.** *Install a theme from a file...* (6) checks it (section 10) and copies the file, or
  its directory, into `<config>/cvc/themes/<id>/`. A theme from a loose file carries no fonts
  (Q5); its fonts are left out and the section says so.
- **A package.** `cvcpkg install ui-theme-<id>`, or *Get* on the section; found under the prefix's
  `share/cvc-themes/`.
- **An application** changes the look only through `shares:` (Q9, section 10): it writes
  overrides, not whole themes. An application offering complete themes (`contributes: themes:`)
  is later.

The catalogue is searched in order: `$CVC_THEME_PATH`, the user's themes folder, the installed
packages, the built-ins. The same id found twice: the first wins, except a built-in's id, which no
other may take.

## 8. Documents: semantic colours

Every colour a document writes accepts a role's name (Q10): `color: accent`,
`background: { color: surface }`, a layout's `border_color: border`, a chart series'
`style: warning dashed`, a scene label's colours, and, once they exist, a canvas shape's `fill` and
`stroke` (canvas 3.2) and a run's `color` (canvas 13.3). A role is resolved against the current
look when the widget is drawn, so a change of theme or of mode recolours it at the next frame.
A colour written out (`#d04040`, `c3`, `[1, 0, 0]`) stays as written.

- `color_value.h` gains the role names: `ItemColor` holds a role beside its RGB, and the core
  resolves it from the Runtime's `UiLook` before handing the colour to the backend. A cache keyed
  by colour (the chart's, the heatmap's) adds the look's revision to its key.
- `default` and `none` keep their meaning, the widget's own colour, which is now the theme's.
- No role name is a colour form today, so nothing that reads now changes meaning. An older reader
  warns at the word and draws the widget's own colour: the document still works. A document that
  needs roles sets `meta.min_libcvc` to the release that ships them.
- The outermost document reads the resolved colours at `ariadne.appearance.roles.<role>` (4.3); a
  mounted document needs no more than role names in its colours, and a function to read a role
  from any scope waits for a use.

**Whether a document may ask for a theme** (Q11). Only the outermost document's `appearance:`
sets a look, and its literal fields are defaults that the user's settings win over (4.1, 11). A
mounted document's block warns and is ignored; its windows are drawn in the user's theme and
follow it through roles. Letting an application style its own windows, or ask to change the whole
theme as SH18b's LOOK does, were weighed and left for later (Q11 (b), (c)).

## 9. Accessibility: contrast as tests

Contrast is WCAG 2.2's ratio, (L1 + 0.05) / (L2 + 0.05) of the relative luminances, with a
colour's opacity first composited over the colour behind it. `ui_theme.cpp` computes it; TH1's
tests check every premade theme in every variant.

| Pair | Premade themes (AA) | `high_contrast` (AAA) |
|---|---|---|
| `text` on `surface`, `raised`, `control`, `selection`, `title_active` | 4.5:1 | 7:1 |
| `muted` and `link` on `surface` and `raised` | 4.5:1 | 7:1 |
| `on_accent` on `accent` and `focus`; each `on_<tone>` on its tone | 4.5:1 | 7:1 |
| `info`, `success`, `warning`, `error` as text on `surface` | 4.5:1 | 7:1 |
| `focus` and `accent` against `surface` (WCAG 1.4.11, non-text) | 3:1 | 4.5:1 |
| `control` or `border` against `surface` (an input's edge) | 3:1 | 4.5:1 |
| `c0` to `c7` against `surface` (a chart's lines) | 3:1 | 3:1 |

**Per backend.** The check runs on what each backend draws, not only on the roles: ImGui's
resolved style colours composited over `surface`, and FTXUI's after reduction to 256 and to 16
colours (taking xterm's default values for the 16). A pair that drops under its threshold at a
depth fails that theme's test at that depth. The goldens (TH3, TH4) are a gallery document with
every widget kind once, drawn under each premade theme and variant: ImGui pictures, FTXUI text with
its colours at truecolour, 256, 16 and mono, and tvision snapshots.

**Today's look falls short in places**, worked out by hand from the constants and to be measured
by TH1: ImGui's dark `FrameBg` (`0.16, 0.29, 0.48` at 54 % over `WindowBg` `0.06`) is about 1.4:1
against a window's body, with no frame border, so an input's field barely shows; and the chart's
light yellow slot, `#eda100`, is about 2.2:1 on white. `default` keeps them (Q13): TH1's test
records each as an exception for `default` alone, so its colours and every golden that shows them
stay as they are.

**A user's overrides** are the user's: the section shows their ratios and marks those under
threshold, and refuses nothing, except under the floor of 4.2: a `text`, `muted` or `link` under
3:1 on `surface` is never applied, from any source. That keeps the Settings window readable
whatever a theme, an override or an application does. If it still becomes unusable, `ari` and
`arigl` take `--appearance default` (and the pages `?appearance=default`): the run starts with
`default`, no overrides and `mode: dark`, and saves none of it.

**Motion.** A theme's video follows the page's `prefers-reduced-motion`: under `reduce`,
`show: theme` draws the video's first frame as a picture. Native hosts follow the system's setting
later (13).

## 10. Security

- **Data only** (3.1). The reader takes JSON within caps: a file of at most 256 KiB, at most 64
  roles a variant, strings of at most 1 KiB, a depth of at most 6, every number clamped to its
  range, every colour by `parse_color_text`. An unknown key warns; a value that starts with `(` is
  refused. A fuzz harness, `fuzz_ui_theme`, sits beside `fuzz_canvas_list`
  (`src/cvc/tests/fuzz/`).
- **It reaches nothing but what it styles.** A theme is never loaded as a document. The reader
  produces a `UiTheme` value; nothing reaches the state tree from it but the mirror the runtime
  writes (its name, its swatches, its status). It holds no grant token, opens no connection of its
  own and runs nothing.
- **Media stay inside the theme.** A picture's or video's source is a path relative to the theme's
  directory, normalised, and refused if it leaves the directory (`..`, an absolute path, a drive,
  a link that points out). No `http(s)` source: a theme looks the same offline, and opening
  Settings never makes a request a theme's author can see. The shell decodes the media with the
  decoders that read the user's own main-window picture and video (SH18), under the same caps.
  No application supplies media or fonts: through Q9's `shares:` one writes colours, metrics and
  the mode only, and an out-of-process one's writes cross SH17's gate as any write does (SH17 4.5).
- **Fonts are the risky part.** A font file is parsed in the shell's process by stb_truetype or
  FreeType, and stb_truetype's own header says it is not for untrusted fonts. So fonts (Q5)
  load only from the bundle, an installed cvcpkg package (whose hash cvcpkg checks), or a file the
  user picked as an override; never from a theme installed from a loose file, and never from an
  application.
- **Applications** (Q9). `shell.ari` gains `shares:` entries for colours, metrics and mode
  only:

  ```yaml
  shares:
    settings:
      appearance_colors: shell.settings.appearance.colors
      appearance_metrics: shell.settings.appearance.metrics
      appearance_mode: shell.settings.appearance.mode
  ```

  The slot's `ask:` gains `access.settings`, so an application that asks for it is asked about in
  the user's dialog, never granted it silently. Fonts and media are never shared: an application
  cannot make the shell parse a file. The contrast floor (4.2) holds against its writes. Since
  SH9's `ask:` takes bare tokens, an application allowed `access.settings` would reach any setting
  the shell shares later; TH5 either builds a named ask (`{access.settings: [appearance_colors]}`)
  or keeps `shares:` to these three names, and says which.
- **No document sets the look but the outermost** (Q11).

## 11. Persistence and scope

- **Saved.** SH16 keeps `shell.settings.appearance.*` with the rest of `shell.settings`: the
  theme's id, the mode, the terminal choice, the UI size and the overrides, never a theme's
  contents. A saved id that is no longer installed resolves as `default` with the section's
  notice, and stays saved, so installing it again brings it back.
- **One choice for every host.** `ari` and `arigl` read the same `Shell.settings`, so the theme
  chosen in one shows in the other; `terminal: own` keeps a terminal's colours unless the user
  asks otherwise.
- **Scope** (Q12). The look is the user's everywhere: an `Appearance.settings` record beside the
  shell's, in SH16's store (`<config>/cvc/appearance/`, a browser's localStorage), that every host
  reads at start for every outermost document. The shell's Appearance section edits it; a document
  run alone follows it, its own `appearance:` literal filling only what the user never set. Until
  TH9 builds the record, the choice is the shell's, saved with `shell.settings`.

## 12. Questions, settled

Each question had a recommendation, (a). Joe settled all thirteen as (a) on 2026-12-20 ("Take all
recommended"), and the design above is written to them. The other options stay as the record
of what was weighed.

- **Q1. The UI's size.** (a) The user's alone: the Appearance section's slider on hosts that have
  one, the `scale` leaf saved with the rest; themes carry font sizes and metrics, not a scale, so a
  theme never fights touch mode. (b) A theme may carry a scale too, multiplied by the user's.
  (c) Leave the size where it is: cvcGL's `ui.scale` key, no shell setting.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q2. The default mode.** (a) `dark`: today's look until the user chooses; *Follow the system* is
  one click away. (b) `system` from the start: a user on a light desktop sees the light variant on
  the first run after the update.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q3. Terminals.** (a) `terminal: own` by default: the terminal's own colours, the theme reaching
  a terminal only through its `ansi` accents; *Use the theme's colours* paints with the theme.
  (b) The theme's colours by default wherever the terminal has truecolour or 256 colours.
  (c) Terminals never themed.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q4. The main window.** (a) A new kind, `show: theme`, drawing the theme's look live
  (following the variant), offered as *Use its background* when the theme has one; the user's own
  picture and colour stay underneath. (b) Picking a theme copies its look into
  `shell.settings.main_window`, as an accepted SH18b LOOK is, with *Put back*; switching dark and
  light then rewrites it. (c) Themes carry no main-window look.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q5. Fonts.** (a) Families from the bundled faces and from installed theme packages, plus a
  font file the user picks as an override; a theme from a loose file carries no fonts; no lookup
  of system fonts by family. (b) Also the system's fonts by family (fontconfig on Linux, the Fonts
  registry key on Windows, CoreText on macOS): more choice, a lookup per platform, and a look
  that differs between machines. (c) No font family in themes, only sizes.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q6. Preview.** (a) Picking a theme applies it to the whole UI at once, with *Revert*; each row
  shows swatches and a thumbnail. (b) A preview pane drawn in the candidate theme, applied with
  *Apply*: every backend would have to draw a subtree in a theme of its own.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q7. The full looks' media.** (a) Rendered by libcvc itself (a generated coast, a TexMol
  surface, a flyover of generated terrain), shipped as `ui-theme-*` cvcpkg packages, so the
  licence is libcvc's. (b) CC0 photography and video from elsewhere, with credits in each package.
  (c) No full looks in the first phases.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q8. Installing more.** (a) From a file (checked and copied into the user's themes folder) and
  as cvcpkg packages (`ui-theme-*`, fetched as world model packages are). (b) Also from a link,
  fetched, checked and installed. (c) Packages only.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q9. Theme applications.** (a) Through `shares:` (colours, metrics and mode, never fonts or
  media) under `access.settings`, which the slot asks the user for; *Reset all* puts the theme's
  values back. (b) An SH18b-style verb, `(app-set-appearance CHANGES)` under a new
  `request.appearance`, each change answered by the user, with *Set by ... Put back*. (c) No
  application access for now.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q10. Documents.** (a) Bare role names (`accent`, `warning`) in every colour a document writes,
  resolved when drawn; written colours stay. (b) Prefixed names (`ui.accent`), never mistaken for
  a future colour word. (c) No roles: `c0` to `c7` stay the only names.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q11. A document asking for a theme.** (a) Only the outermost document's `appearance:` sets a
  look, its literal fields being defaults under the user's choice; a mounted document follows the
  theme through roles. (b) Also let an application style its own windows (`appearance:` on its
  windows), which the user may turn off. (c) Also let one ask to change the whole theme, as SH18b's
  LOOK does.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q12. Scope.** (a) User-wide: an `Appearance.settings` record read by every host for every
  outermost document, edited by the shell's section; a document run alone follows it. (b) The
  shell's only, saved with `shell.settings`.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**
- **Q13. Contrast rules.** (a) Every premade theme passes WCAG 2.2 AA (4.5:1 text, 3:1 non-text)
  and `high_contrast` AAA (7:1 text, 4.5:1 non-text), in every variant and at every terminal
  depth; `default` keeps today's colours, its shortfalls (section 9) recorded as exceptions;
  overrides are shown with their ratios and refused only under the 3:1 floor. (b) As (a), but
  `default` is changed to pass, and every golden that shows an input field or a chart moves with
  it. (c) As (a), without the floor.
  **Settled: (a), Joe 2026-12-20: 'Take all recommended'.**

## 13. Phases

Each phase is one PR from master. TH1 stands alone; TH2 needs TH1; TH3, TH4 and TH6 need TH2 and
not each other; TH5 needs TH2 (and shows more once TH3 and TH4 are in); TH7 needs TH3; TH8 needs
TH5; TH9 needs TH5. Every phase runs its tests in two `cvc::app`s with different themes (both
orders, on threads) where it adds state of its own. The spec's and schema's entries move in with
the code that reads them, as canvas 8 explains. The phases follow the settled answers (section 12)
and offer no choice among them; TH1 starts only when Joe says to.

**TH1, the theme model** (GL-free; no UI). `inc/cvc/ariadne/ui_theme.h`,
`src/cvc/ariadne/ui_theme.cpp`: the reader within its caps; roles and their derivation in OKLab;
`resolve_ui_look`; contrast; the terminal mappings (nearest of 256, `ansi` and its derivation,
mono); the four built-in themes under `src/cvc/ariadne/themes/`, installed for `cvc://themes/`; the
theme file's JSON schema. Tests, `ariadne_ui_theme_test.cpp`:

1. Reading: each key of appendix A; an unknown role warns and is skipped; a value starting with `(`
   is refused; each cap (a 257 KiB file, a 65th role, a 2 KiB string, a depth of 7) refused with
   one warning; a built-in's id refused for any other theme.
2. Derivation: a four-role theme gets every role; a table of pinned derived colours for two
   inputs; an `accent` override re-derives `selection`, `link`, `focus` and `title_active`.
3. Contrast: known ratios (black on white 21:1, `#767676` on white 4.54:1, `#777777` on white
   4.48:1).
4. Section 9's table for every built-in, variant and depth (truecolour, 256, 16), with `default`'s
   shortfalls recorded as exceptions for `default` alone (Q13), each with its measured ratio.
5. Resolving: the variant, then the overrides, then derivation, then the floor; a `text` override
   under 3:1 is dropped with a warning.
6. Terminals: nearest-of-256 picks; `ansi` derivation; a pair that collapses at 16 colours falls
   back to the terminal's own colours and inverse.
7. `fuzz_ui_theme` and its ctest smoke pass (`fuzz_ui_theme_smoke`, label `fuzz`), seeded with the
   built-ins.
8. Two apps resolving different themes on two threads.

**TH2, the look in the core.** The `appearance:` block in the loader (top level, the root only; a
fragment's or a mounted document's warns), its schema `$defs/appearance` and the spec's §8.4
entry; resolution on write generations; the mirror; `Backend::apply_ui_look` and
`ui_look_support`; the catalogue (4.3, 7.3) and its fallback; `AppRuntime::set_system_appearance`;
`--appearance default` in `ari` and `arigl`. Tests, `ariadne_appearance_test.cpp`, on a recording
backend:

1. A literal block resolves; bound leaves win over literal fields; a mounted document's block warns
   and changes nothing.
2. `apply_ui_look` is called once a change, not once a frame (a counter); a write under the bound
   subtree resolves again at the next frame, and a write elsewhere does not.
3. `mode: system` follows `set_system_appearance`; `""` takes the theme's `default_variant`.
4. A theme that is not installed resolves as `default`, with `status: failed` and an `error`
   naming it; installing it (the catalogue refreshed) brings it back.
5. The mirror's leaves; the catalogue lists the built-ins and a theme in a temporary user folder.
6. `--appearance default` ignores saved overrides for the run and saves nothing.
7. Two apps with different themes.
8. The schema test (the spec's entry against `$defs`).

**TH3, ImGui and the browser.** `ui_theme_imgui.cpp` (5.2), `ImGuiOverlay::setBaseStyle`, the
`scale` leaf, the fixed colours onto roles, the chart's slots from the look, SDL3's system theme;
in `arigl-web` the page's variables, `color-scheme` and `matchMedia`. Tests:
`cvcgl_imgui_ui_theme.cpp`: `default` dark gives `StyleColorsDark()` field by field, and every
existing `cvcgl_ari_golden` passes unchanged; pixels sampled in a button, a field and a window's
body match their roles under `slate`; applying a look five times at 2× scale gives the sizes of
applying it once; touch mode keeps `TouchExtraPadding`; every `ImGuiCol_` has a row. The golden
`src/cvcGL/test/golden/appearance_gallery.ari` with a picture for each built-in and variant. In the
`arigl-web` lane, `src/arigl/web/test/arigl_web_appearance.mjs` (headless Chrome): the page's
variables follow the look, and an emulated `prefers-color-scheme` (CDP's
`Emulation.setEmulatedMedia`) switches the variant under `mode: system`; the new paths join the
lane's change filter in `ci.yml`.

**TH4, terminals.** FTXUI's `TermLook`, `terminal: own` and `theme`, the depths, the frames;
tvision's `App::getPalette`; `ari.html`'s xterm.js theme; OSC 11 and `COLORFGBG`. Tests: FTXUI's
`render_to_string` of the gallery with its colours at truecolour, 256, 16 and mono, for `default`
under `own` (today's output, byte for byte) and for `high_contrast` and `slate` under `theme`;
tvision's `ari snapshot` of the same; the OSC 11 answer's forms (`rgb:` with 2 and 4 hex digits a
channel) and its timeout; `COLORFGBG`'s forms; in the lane that tests `ari.html`, the terminal's
theme follows the look.

**TH5, the Appearance section.** `shell.ari`'s section (section 6), its `shares:` entries and the
slot's `ask:` (Q9), *Revert*, the contrast and `honours` lines, *Install a theme from a file...*
(a verb only the outermost document may call, `(appearance-install PATH)`). Tests: the shell's
Settings window in `cvcgl_ari_golden` and in an FTXUI snapshot; picking a row writes `theme` and
the look changes at the next frame; *Reset* deletes one override and *Reset all* every one;
*Revert*; an application holding `access.settings` writes `appearance_colors.accent` and the look
follows, and one without it cannot; the floor holds against that application; SH16's round trip
(pick, quit, start in a temporary settings folder: the same look); a saved theme that is no longer
installed shows the section's notice; installing a good file lists it, one whose media leave its
directory is refused, and one with fonts installs without them.

**TH6, documents.** Role names in every colour of section 8 (`color_value.h`, the loader's colour
checks, the chart's `style`, caches keyed by the look's revision), the spec's §10.2 `color:` entry
and the guide's §5.26; canvas shapes take roles if CV2 has landed, else CV2 takes them. Tests: each
place draws its role's colour on the recording backend; a change of theme recolours it at the next
frame without loading anything again; written colours are unchanged; an unknown word still warns;
the chart's cache is drawn again after a change of look; the schema test.

**TH7, fonts** (Q5). The theme's fonts in ImGui at run time, `mono` for code runs, CV9's bold and
italic faces by family, a package's font files, the user's own font file. Tests: a family from a
package is in the atlas after a change; a missing family warns and keeps today's chain; code runs
use `mono` (equal advances); a theme from a loose file loads none of its fonts; the time of a
switch recorded in the PR; `arigl-web` loads a package's font.

**TH8, the main window and the full looks** (Q4, Q7). `show: theme` (`MainWindowShow::Theme`, its
schema value and §8.4's text), *Use its background*, SH18b's LOOK refusing `theme`, reduced motion
in the browser; the `ui-theme-coast`, `-molecule` and `-flyover` packages and the script that
renders their media; fetching through the data store, `-web` editions. Tests, in
`ariadne_main_window_test.cpp`: the leaves' round trip with `theme`; each host draws the theme's
look (the recording backend gets it, FTXUI's backdrop, a terminal's fallback to `background`);
switching the variant changes the picture; a package not yet installed shows the theme's colours at
once and its picture when it arrives (a local package server, as the world model packages' tests
use); an application's LOOK naming `theme` is refused. The golden `appearance_main_window.ari` and
its picture.

**TH9, user-wide** (Q12). The `Appearance.settings` record in SH16's store, read by every host
for every outermost document and written by the shell's section. Tests: two documents run in turn
share the look; a document's literal `appearance:` fills only what the user never set;
`--no-saved-settings` keeps nothing.

**Later, each when asked for.** Following the system's high-contrast and reduced-motion settings
natively; an application's own windows in a theme (Q11 (b)); `request.appearance` (Q9 (b),
Q11 (c)); `contributes: themes:`; *Save as a theme file...*; a theme editor as an example document
using `shares:`; the native window's title bar following the variant (Windows' dark title bar
attribute).

## 14. Not in scope

- Styling the 3D scene (its lighting, its `scene: background:`): the scene is the document's.
- World themes, which keep their name and their `theme:` key.
- Changing a real terminal's palette or font.
- Icon sets, cursors and sounds.
- Styling one subtree differently from the rest (Q11 (b) is the first step toward it).

## Appendix A. `cvc-ui-theme/1` (draft)

| Key | Value | Notes |
|---|---|---|
| `format` | `"cvc-ui-theme/1"` | required |
| `id` | `[a-z0-9_-]`, 1 to 64 | required; a built-in's id is reserved |
| `name`, `description` | text, at most 1 KiB | `name` required |
| `author`, `license` | text | `license` an SPDX id |
| `credits` | a list of `{file, author, license, source}` | one for each media file |
| `native` | `true` | built-ins only: ImGui's and tvision's own looks (5.2, 5.5) |
| `default_variant` | `dark` or `light` | the first variant given, if left out |
| `metrics` | a map of 3.4's metrics | clamped |
| `fonts` | `{ui, mono}`, each `{family, size, weight, files: {regular, bold, italic, bold_italic}}` | `files` paths inside the theme |
| `imgui` | `{colors: {<ImGuiCol name without prefix>: "#rrggbbaa"}}` | over the roles' mapping; unknown names warn |
| `variants.dark`, `variants.light` | maps of the keys below | at least one |
| `.colors` | a map of 3.2's roles to `#rrggbb` or `#rrggbbaa` | `background`, `surface`, `text`, `accent` required |
| `.metrics`, `.fonts` | as above | over the theme's |
| `.main_window` | 3.7's leaves | media paths inside the theme |
| `.terminal` | `{ansi: {<role>: <ANSI name, default, or a 256-colour index>}, palette: {foreground, background, cursor, colors: [16]}, frame, frame_focused}` | 3.8 |
| `.canvas` | `{ink, paper}` | 3.9 |

## Appendix B. Roles onto each backend

ImGui's names are imgui 1.92's, without the `ImGuiCol_` prefix; TH3's table covers every entry
below `ImGuiCol_COUNT`. FTXUI's column is `terminal: theme` (5.4); under `own` only the last rows
are coloured, from `ansi`. tvision's column names groups of its application palette.

| Role | ImGui | FTXUI | tvision | Page CSS |
|---|---|---|---|---|
| `background` | (behind the windows: the main window, 3.7) | the main window's backdrop | desktop | `--bg` |
| `surface` | `WindowBg`, `ChildBg`, `TableRowBg` | a window's body | window interior, dialog background | |
| `raised` | `PopupBg`, `MenuBarBg`, `TableHeaderBg`, `TableRowBgAlt` (a step from `surface`) | menus, the menu bar | menu bar and menus, status line | |
| `title`, `title_active` | `TitleBg`, `TitleBgCollapsed`, `TitleBgActive` | a frame's title | window frame, passive and active | |
| `text` | `Text` | text | normal text in each group | `--fg` |
| `muted` | `TextDisabled` | dim text | disabled items, shortcuts' hints | `--dim` |
| `border` | `Border`, `Separator`, `TableBorderStrong`, `TableBorderLight` | frames, seams | frames' lines where tvision colours them | `--line` |
| `control` | `FrameBg` (+ hovered, active), `ScrollbarBg`, `ScrollbarGrab` (+ hovered, active) | input fields | input lines, scroll bars | |
| `accent` | `Button` (+ hovered, active), `SliderGrab` (+ active), `CheckMark`, `HeaderHovered`, `HeaderActive`, `Tab*`, `ResizeGrip*`, `SeparatorHovered`, `SeparatorActive`, `PlotHistogram*`, `DragDropTarget`, `InputTextCursor` | the chosen item | buttons, the selected menu item, clusters' marks | `--accent` |
| `on_accent` | (`Text` is drawn on buttons: the contrast test uses the composited button) | text on `focus` | button text | |
| `selection` | `TextSelectedBg`, `Header` (a selected row, an open header) | selected items | selected list items | |
| `focus` | `NavCursor`, `NavWindowingHighlight` | the focused item, in place of inverse | the focused control | |
| `link` | `TextLink` | links (cyan today) | links | |
| `info`, `success`, `warning`, `error` | the tray badge's tones, status dots | the tray's tones, the failure notice | the tray badge | `--bad` from `error` |
| `code` | code runs' background | code runs (greys 23 and 37 today) | code runs | |
| `scrim` | `ModalWindowDimBg`, `NavWindowingDimBg`, the backdrops behind pictures | | | |
| `c0` to `c7` | the chart's slots, `PlotLines*` from `c0` | the chart's text form | | |

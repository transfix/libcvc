# The fonts cvcGL's ImGui overlay falls back on

`ImGuiOverlay` draws its UI with a font it resolves when it builds its context (the system's, a
host's or the document's; see `ImGuiOverlay.h`), and code in a monospace font it resolves the
same way. These two fill in what those fonts lack; with cvcpkg's Liberation fonts (below) they are
the whole of the browser builds' fonts, which have no system fonts:

| file | what for | version | sha256 | licence |
|---|---|---|---|---|
| `DejaVuSansMono.ttf` | the browser builds' UI font, and arrows, symbols and box drawing any UI font lacks (`↩ ⇄ ♥ …`) | DejaVu 2.37 (`dejavu-fonts-ttf-2.37.tar.bz2`) | `b4a6c3e4faab8773f4ff761d56451646409f29abedd68f05d38c2df667d3c582` | Bitstream Vera and Arev licences, DejaVu changes public domain: `LICENSE.DejaVu` |
| `Twemoji.Mozilla.ttf` | emoji, in colour (COLR/CPAL, drawn through FreeType) | Mozilla's twemoji-colr v0.7.0 (Twemoji 14) | `6d90152ee0d29e82fe2a87793af5aa4b7ad13e6538360889e141e81ed299ee8e` | the emoji art: CC-BY 4.0, by Twitter, Inc. and other contributors (<https://github.com/twitter/twemoji>); the build: Apache 2.0, Mozilla. `LICENSE.Twemoji.md` |

Sources:

- <https://github.com/dejavu-fonts/dejavu-fonts/releases/tag/version_2_37>
- <https://github.com/mozilla/twemoji-colr/releases/tag/v0.7.0>

They install to `share/libcvc/fonts` with cvcGL. The overlay finds them beside the library or
program that holds cvcGL (`<bin or lib>/../share/libcvc/fonts`), in `CVC_UI_FONT_DIR`, or at the
install's own data directory; the wasm hosts embed them at `/usr/share/libcvc/fonts`. A build tree
gets a copy at `<build>/share/libcvc/fonts`, so its programs find them too.

## Liberation Sans and Liberation Mono

cvcpkg's `liberation-fonts` (Liberation 2.1.5, SIL Open Font Licence 1.1, noarch: its fonts in
`share/fonts/truetype/liberation`, its licence in `share/doc/liberation-fonts`) gives the UI font
where the system has none of its own, the browser's, and the monospace font after the system's:

- the UI font: the system's, else Liberation Sans, else `DejaVuSansMono.ttf`;
- the monospace font, which a rich text's code runs are drawn in: the system's (Consolas, Menlo,
  DejaVu Sans Mono, Liberation Mono, Noto Sans Mono, Courier New), else Liberation Mono, else
  `DejaVuSansMono.ttf`.

They are not in this folder. The `cvcgl` recipe depends on the package, which installs beside
cvcGL, where the overlay finds it (`<bin or lib>/../share/fonts/truetype/liberation`). A build
finds it under `CMAKE_PREFIX_PATH` or `CMAKE_FIND_ROOT_PATH`, at `CVC_LIBERATION_FONT_DIR`, or in
the system's fonts; it copies Liberation Sans' and Liberation Mono's four faces each, and the
licence as `LICENSE.Liberation`, into `<build>/share/libcvc/fonts`, which the wasm hosts embed.
Without the package the fonts above are the whole of it.

## Installed families

A widget's `font:` (ARIADNE_SPEC.md 10.2) names a family: `ui`, `mono`, or one installed here,
in the folders above. A family's regular file is the one named for it with its spaces taken out,
then `-Regular` or nothing: `Liberation Sans` is `LiberationSans-Regular.ttf` and `DejaVu Sans
Mono` is `DejaVuSansMono.ttf` (`.ttf` or `.otf`, any case). Its bold, italic and bold-italic faces
are the files beside it by their usual names (`-Bold`, `-Italic` or `-Oblique`, `-BoldItalic` or
`-BoldOblique`). The overlay loads a family the first time a widget asks for it
(`ImGuiOverlay::familyFont`). System fonts are not looked up by name.
